//===- SEHTerminationHandlerTests.cpp - x64 __finally funclets -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Windows x64 termination handlers: the certified EstablisherFrame that an
/// out-of-line `__finally` callback receives, and the `__finally` bodies the C
/// routes print from it.
///
//===----------------------------------------------------------------------===//

#include "../core/SourceCallExecution.h"
#include "SEHFinallyBodiesDetail.h"
#include "gtest/gtest.h"

#include "neverd/Limits.h"
#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/SEHFrameProof.h"
#include "neverd/ir/low/SEHLocalUnwindProtocol.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/MedNoReturn.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/IR/LLVMContext.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <map>
#include <optional>
#include <regex>
#include <string>
#include <vector>

namespace {

using namespace neverd;

constexpr va_t Entry = 0x140001000;
constexpr va_t Funclet = Entry + 0x80;

/// xcpt4's bar1 as MSVC x64 /O2 compiles it: the parent homes its Counter
/// argument, guards one call, and stores 100 on the normal path; the funclet
/// stores 99 or 100 through the home slot that `[rdx + 0x38]` names.
enum class Shape {
  Plain,
  /// An __except arm nested in the guarded range: the dispatcher resumes it
  /// with the SP of its own scope, which then joins the proof.
  NestedExcept,
  /// `push rax` between the prologue and the protected call.
  MovesSP,
  /// A termination handler that ignores the abnormal flag: it increments the
  /// parent's Counter the same way on either exit.
  Flagless,
  /// `lea rbp, [rsp + 0x20]` after the allocation: the establisher is that
  /// register less its offset, the allocations' stack pointer.
  FrameRegister,
  /// The same with `sub rsp, rcx` behind the prologue, an allocation of a
  /// computed size as `_alloca` makes: the register stays where it was.
  AllocatesBehindTheFrameRegister,
  /// A termination handler that calls a function with a stack argument.
  HandlerPassesAStackArgument,
  /// `test edx,edx; je <ret>` before the prologue: the entry block ends
  /// inside the range the unwind codes describe.
  ShrinkWrapped,
  /// The same test, whose je enters the guarded call with the entry SP.
  ShrinkWrappedIntoScope,
};

struct ParentImage {
  BinaryImage Img;
  ExceptionFunction *Parent = nullptr;
};

void place(std::vector<uint8_t> &Data, size_t At,
           std::initializer_list<uint8_t> Bytes) {
  std::copy(Bytes.begin(), Bytes.end(), Data.begin() + At);
}

UnwindOperation unwindOp(UnwindOperationKind Kind, uint8_t Offset,
                         uint32_t StackOffset = 0, uint8_t Register = 0) {
  UnwindOperation Op;
  Op.Kind = Kind;
  Op.CodeOffset = Offset;
  Op.StackOffset = StackOffset;
  Op.Register = Register;
  return Op;
}

BinaryImage makeTerminationImage(Shape Kind) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  Img.Base = 0x140000000;
  Img.Entry = Entry;
  Segment Text;
  Text.Name = ".text";
  Text.VA = Entry;
  Text.Size = 0xc0;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0xcc);
  auto &D = Text.Data;
  // mov [rsp+0x10],rdx; push rbx; sub rsp,0x20
  place(D, 0x00, {0x48, 0x89, 0x54, 0x24, 0x10, 0x53, 0x48, 0x83, 0xec, 0x20});
  va_t End = Entry + 0x1f;
  ExceptionAddressRange Guarded{Entry + 0x0d, Entry + 0x13};
  const bool ShrinkWrapped =
      Kind == Shape::ShrinkWrapped || Kind == Shape::ShrinkWrappedIntoScope;
  const bool UsesFrameRegister = Kind == Shape::FrameRegister ||
                                 Kind == Shape::AllocatesBehindTheFrameRegister;
  switch (Kind) {
  case Shape::Plain:
  case Shape::HandlerPassesAStackArgument:
    // mov rbx,rdx; call foo; nop; mov dword [rbx],100; add rsp,0x20;
    // pop rbx; ret
    place(D, 0x0a,
          {0x48, 0x8b, 0xda, 0xe8, 0x2e, 0,    0,    0,    0x90, 0xc7, 0x03,
           0x64, 0,    0,    0,    0x48, 0x83, 0xc4, 0x20, 0x5b, 0xc3});
    break;
  case Shape::NestedExcept:
    // mov rbx,rdx; call foo; nop; jmp copy | handler: mov dword [rbx],99;
    // jmp copy | copy: mov dword [rbx],100; add rsp,0x20; pop rbx; ret
    place(D, 0x0a, {0x48, 0x8b, 0xda, 0xe8, 0x2e, 0, 0, 0, 0x90, 0xeb, 0x13});
    place(D, 0x20, {0xc7, 0x03, 0x63, 0, 0, 0, 0xeb, 0x00});
    place(D, 0x28,
          {0xc7, 0x03, 0x64, 0, 0, 0, 0x48, 0x83, 0xc4, 0x20, 0x5b, 0xc3});
    End = Entry + 0x34;
    Guarded = {Entry + 0x0d, Entry + 0x28};
    break;
  case Shape::MovesSP:
    // push rax; mov rbx,rdx; call foo; nop; pop rax; mov dword [rbx],100;
    // add rsp,0x20; pop rbx; ret
    place(D, 0x0a, {0x50, 0x48, 0x8b, 0xda, 0xe8, 0x2d, 0,   0,
                    0,    0x90, 0x58, 0xc7, 0x03, 0x64, 0,   0,
                    0,    0x48, 0x83, 0xc4, 0x20, 0x5b, 0xc3});
    End = Entry + 0x21;
    Guarded = {Entry + 0x0e, Entry + 0x14};
    break;
  case Shape::Flagless:
    // mov rbx,rdx; call foo; nop; mov dword [rbx],7; add rsp,0x20; pop rbx; ret
    place(D, 0x0a,
          {0x48, 0x8b, 0xda, 0xe8, 0x2e, 0,    0,    0,    0x90, 0xc7, 0x03,
           0x07, 0,    0,    0,    0x48, 0x83, 0xc4, 0x20, 0x5b, 0xc3});
    End = Entry + 0x1f;
    Guarded = {Entry + 0x0d, Entry + 0x13};
    break;
  case Shape::ShrinkWrapped:
  case Shape::ShrinkWrappedIntoScope:
    // test edx,edx; je <ret, or the guarded call>; mov [rsp+0x10],rdx;
    // push rbx; sub rsp,0x20; mov rbx,rdx; call foo; nop;
    // mov dword [rbx],100; add rsp,0x20; pop rbx; ret
    place(
        D, 0x00,
        {0x85, 0xd2,
         0x74, static_cast<uint8_t>(Kind == Shape::ShrinkWrapped ? 0x1e : 0x0d),
         0x48, 0x89,
         0x54, 0x24,
         0x10, 0x53,
         0x48, 0x83,
         0xec, 0x20,
         0x48, 0x8b,
         0xda, 0xe8,
         0x2a, 0,
         0,    0,
         0x90, 0xc7,
         0x03, 0x64,
         0,    0,
         0,    0x48,
         0x83, 0xc4,
         0x20, 0x5b,
         0xc3});
    End = Entry + 0x23;
    Guarded = {Entry + 0x11, Entry + 0x17};
    break;
  case Shape::FrameRegister:
    // push rbp in place of push rbx; lea rbp,[rsp+0x20]; call foo; nop;
    // mov rax,[rbp+0x18]; mov dword [rax],100; add rsp,0x20; pop rbp; ret
    place(D, 0x05, {0x55});
    place(D, 0x0a, {0x48, 0x8d, 0x6c, 0x24, 0x20, 0xe8, 0x2c, 0,    0,
                    0,    0x90, 0x48, 0x8b, 0x45, 0x18, 0xc7, 0x00, 0x64,
                    0,    0,    0,    0x48, 0x83, 0xc4, 0x20, 0x5d, 0xc3});
    End = Entry + 0x25;
    Guarded = {Entry + 0x0f, Entry + 0x15};
    break;
  case Shape::AllocatesBehindTheFrameRegister:
    // push rbp in place of push rbx; lea rbp,[rsp+0x20]; sub rsp,rcx;
    // call foo; nop; mov rax,[rbp+0x18]; mov dword [rax],100; lea rsp,[rbp];
    // pop rbp; ret
    place(D, 0x05, {0x55});
    place(D, 0x0a,
          {0x48, 0x8d, 0x6c, 0x24, 0x20, 0x48, 0x29, 0xcc, 0xe8, 0x29,
           0,    0,    0,    0x90, 0x48, 0x8b, 0x45, 0x18, 0xc7, 0x00,
           0x64, 0,    0,    0,    0x48, 0x8d, 0x65, 0x00, 0x5d, 0xc3});
    End = Entry + 0x28;
    Guarded = {Entry + 0x12, Entry + 0x18};
    break;
  }
  // foo: ret
  place(D, 0x40, {0xc3});
  if (Kind == Shape::HandlerPassesAStackArgument) {
    // bar: mov rax,[rsp+0x28]; ret
    place(D, 0x50, {0x48, 0x8b, 0x44, 0x24, 0x28, 0xc3});
    // push rbp; sub rsp,0x30; mov rbp,rdx; test cl,cl; je done;
    // mov rax,[rbp+0x38]; test rax,rax; jne skip; call foo |
    // skip: mov rax,[rbp+0x38]; mov [rsp+0x20],rax; xor r9d,r9d; xor r8d,r8d;
    // xor edx,edx; xor ecx,ecx; call bar | done: add rsp,0x30; pop rbp; ret
    place(D, 0x80, {0x40, 0x55, 0x48, 0x83, 0xec, 0x30, 0x48, 0x8b, 0xea, 0x84,
                    0xc9, 0x74, 0x26, 0x48, 0x8b, 0x45, 0x38, 0x48, 0x85, 0xc0,
                    0x75, 0x05, 0xe8, 0xa5, 0xff, 0xff, 0xff, 0x48, 0x8b, 0x45,
                    0x38, 0x48, 0x89, 0x44, 0x24, 0x20, 0x45, 0x33, 0xc9, 0x45,
                    0x33, 0xc0, 0x33, 0xd2, 0x33, 0xc9, 0xe8, 0x9d, 0xff, 0xff,
                    0xff, 0x48, 0x83, 0xc4, 0x30, 0x5d, 0xc3});
  } else if (Kind == Shape::Flagless)
    // A flag-independent handler: push rbp; sub rsp,0x20; mov rbp,rdx;
    // mov rax,[rbp+0x38]; mov dword [rax],7; add rsp,0x20; pop rbp; ret
    place(D, 0x80, {0x40, 0x55, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b, 0xea,
                    0x48, 0x8b, 0x45, 0x38, 0xc7, 0x00, 0x07, 0,    0,
                    0,    0x48, 0x83, 0xc4, 0x20, 0x5d, 0xc3});
  else
    // The termination handler: push rbp; sub rsp,0x20; mov rbp,rdx;
    // movzx eax,cl; neg eax; sbb ecx,ecx; add ecx,100; mov rax,[rbp+0x38];
    // mov [rax],ecx; add rsp,0x20; pop rbp; ret
    place(D, 0x80,
          {0x40, 0x55, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b, 0xea, 0x0f, 0xb6,
           0xc1, 0xf7, 0xd8, 0x1b, 0xc9, 0x83, 0xc1, 0x64, 0x48, 0x8b, 0x45,
           0x38, 0x89, 0x08, 0x48, 0x83, 0xc4, 0x20, 0x5d, 0xc3});
  Img.Segments.push_back(std::move(Text));
  Section Code;
  Code.Name = ".text";
  Code.VA = Entry;
  Code.Size = 0xc0;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Img.Sections.push_back(std::move(Code));
  Img.Symbols.push_back(Symbol::makeFunc(Entry, End - Entry));
  Img.Symbols.push_back(Symbol::makeFunc(Entry + 0x40, 1));
  if (Kind == Shape::HandlerPassesAStackArgument)
    Img.Symbols.push_back(Symbol::makeFunc(Entry + 0x50, 6));
  Img.Symbols.push_back(Symbol::makeFunc(
      Funclet, Kind == Shape::HandlerPassesAStackArgument ? 0x39 : 0x1f));

  ExceptionFunction Parent;
  Parent.CodeRange = {Entry, End};
  Parent.Encoding = ExceptionEncoding::X64UnwindV1;
  Parent.UnwindVersion = 1;
  Parent.UnwindFlags = 3;
  Parent.PrologueSize = ShrinkWrapped ? 0x0e : 0x0a;
  Parent.Personality = ExceptionPersonality::CSpecificHandler;
  if (UsesFrameRegister) {
    Parent.PrologueSize = 0x0f;
    Parent.FrameRegister = 5;
    Parent.FrameOffset = 0x20;
    Parent.UnwindOperations.push_back(
        unwindOp(UnwindOperationKind::SetFramePointer, 0x0f));
  }
  Parent.UnwindOperations.push_back(unwindOp(
      UnwindOperationKind::AllocateSmall, ShrinkWrapped ? 0x0e : 0x0a, 0x20));
  Parent.UnwindOperations.push_back(
      unwindOp(UnwindOperationKind::PushNonVolatile, ShrinkWrapped ? 0x0a : 6,
               0, UsesFrameRegister ? 5 : 3));
  Parent.SEH.emplace();
  if (Kind == Shape::NestedExcept) {
    SEHScopeRecord Except;
    Except.GuardedRange = {Entry + 0x0d, Entry + 0x13};
    Except.Kind = SEHScopeKind::CatchAll;
    Except.HandlerVA = Entry + 0x20;
    Except.ContinuationVA = Entry + 0x20;
    Parent.SEH->Scopes.push_back(Except);
  }
  SEHScopeRecord Finally;
  Finally.GuardedRange = Guarded;
  Finally.Kind = SEHScopeKind::Finally;
  Finally.FilterOrFinallyVA = Funclet;
  Finally.HandlerVA = Funclet;
  Parent.SEH->Scopes.push_back(Finally);
  Img.ExceptionMetadata.Functions.push_back(std::move(Parent));

  ExceptionFunction Handler;
  const bool PassesArgument = Kind == Shape::HandlerPassesAStackArgument;
  Handler.CodeRange = {Funclet, Funclet + (PassesArgument ? 0x39 : 0x1f)};
  Handler.Encoding = ExceptionEncoding::X64UnwindV1;
  Handler.UnwindVersion = 1;
  Handler.PrologueSize = 6;
  Handler.UnwindOperations.push_back(unwindOp(
      UnwindOperationKind::AllocateSmall, 6, PassesArgument ? 0x30 : 0x20));
  Handler.UnwindOperations.push_back(
      unwindOp(UnwindOperationKind::PushNonVolatile, 2, 0, 5));
  Img.ExceptionMetadata.Functions.push_back(std::move(Handler));
  Img.ExceptionMetadata.rebuildIndex();
  return Img;
}

LowFunc decodeParent(const BinaryImage &Img) {
  Decoder Dec;
  EXPECT_TRUE(Dec.init(Arch::X64));
  return CFGBuilder().build(Img, Dec, Entry, "bar1");
}

std::string
terminationFrameError(const LowFunc &Low, va_t Handler,
                      size_t Work = limits::kMaxSEHEstablisherFrameWork) {
  auto Bytes = proveLowSEHTerminationFrame(Low, Handler,
                                           getTargetRegInfo(Arch::X64), Work);
  if (Bytes)
    return "proved " + std::to_string(*Bytes);
  return llvm::toString(Bytes.takeError());
}

TEST(SEHTerminationFrame, ProloguePushAndAllocationLocateTheEstablisher) {
  // `push rbx; sub rsp, 0x20`: the funclet's `[rdx + 0x38]` is the parent's
  // `[entry SP + 0x10]`, where it homed Counter.
  const BinaryImage Img = makeTerminationImage(Shape::Plain);
  const LowFunc Low = decodeParent(Img);
  size_t Work = limits::kMaxSEHEstablisherFrameWork;
  auto Bytes = proveLowSEHTerminationFrame(Low, Funclet,
                                           getTargetRegInfo(Arch::X64), Work);
  ASSERT_TRUE(bool(Bytes)) << llvm::toString(Bytes.takeError());
  EXPECT_EQ(*Bytes, 0x28u);
  EXPECT_EQ(collectLowSEHTerminationFrames(Low, Arch::X64),
            (std::map<va_t, uint64_t>{{Funclet, 0x28}}));
  // MedIR, and through it both C routes, carry the certified bytes.
  const MedFunc Med =
      LowToMedConverter().convert(Low, Arch::X64, BinaryFormat::COFF);
  EXPECT_EQ(Med.SEHTerminationFrameBytes,
            (std::map<va_t, uint64_t>{{Funclet, 0x28}}));
}

TEST(SEHTerminationFrame, AgreesWithTheInFunctionHandlerFrame) {
  // The __except arm nested in the finally's range is resumed with the SP its
  // own scope establishes; both proofs count the same allocations.
  const BinaryImage Img = makeTerminationImage(Shape::NestedExcept);
  const LowFunc Low = decodeParent(Img);
  EXPECT_EQ(terminationFrameError(Low, Funclet), "proved 40");
  size_t Work = limits::kMaxSEHEstablisherFrameWork;
  auto Except = proveLowSEHEstablisherFrame(Low, Entry + 0x20,
                                            getTargetRegInfo(Arch::X64),
                                            /*OrdinaryEntry=*/false, Work);
  ASSERT_TRUE(bool(Except)) << llvm::toString(Except.takeError());
  EXPECT_EQ(Except->FrameBytes, 0x28u);
}

TEST(SEHTerminationFrame, RejectsAnSPWriteOnThePathIntoTheScope) {
  const BinaryImage Img = makeTerminationImage(Shape::MovesSP);
  const LowFunc Low = decodeParent(Img);
  EXPECT_NE(terminationFrameError(Low, Funclet)
                .find("SP is not stable from prologue through protected scope"),
            std::string::npos)
      << terminationFrameError(Low, Funclet);
  EXPECT_TRUE(collectLowSEHTerminationFrames(Low, Arch::X64).empty());
}

TEST(SEHTerminationFrame, AShrinkWrappedPrologueLocatesTheEstablisher) {
  // The je returns before the frame exists; every path into the guarded call
  // runs the whole prologue, which continues in the block after the entry's.
  const BinaryImage Img = makeTerminationImage(Shape::ShrinkWrapped);
  const LowFunc Low = decodeParent(Img);
  ASSERT_FALSE(Low.Blocks.empty());
  ASSERT_LT(Low.Blocks.front().EndAddr, Entry + 0x0e);
  EXPECT_EQ(terminationFrameError(Low, Funclet), "proved 40");
  EXPECT_EQ(collectLowSEHTerminationFrames(Low, Arch::X64),
            (std::map<va_t, uint64_t>{{Funclet, 0x28}}));
}

TEST(SEHTerminationFrame, RejectsAnEarlyExitIntoTheGuardedCode) {
  const BinaryImage Img = makeTerminationImage(Shape::ShrinkWrappedIntoScope);
  const LowFunc Low = decodeParent(Img);
  EXPECT_NE(
      terminationFrameError(Low, Funclet)
          .find("a path into a protected scope leaves the prologue early"),
      std::string::npos)
      << terminationFrameError(Low, Funclet);
  EXPECT_TRUE(collectLowSEHTerminationFrames(Low, Arch::X64).empty());
}

TEST(SEHTerminationFrame, RejectsUnwindDataTheDecodedPrologueContradicts) {
  BinaryImage Img = makeTerminationImage(Shape::Plain);
  Img.ExceptionMetadata.Functions.front().UnwindOperations.front().StackOffset =
      0x30;
  Img.ExceptionMetadata.rebuildIndex();
  const LowFunc Low = decodeParent(Img);
  EXPECT_NE(terminationFrameError(Low, Funclet)
                .find("decoded prologue disagrees with unwind allocation"),
            std::string::npos)
      << terminationFrameError(Low, Funclet);
}

TEST(SEHTerminationFrame, RejectsAFrameRegisterThePrologueDoesNotSet) {
  // The establisher of a frame-register function is that register less its
  // scaled offset, not the prologue's SP: the decoded prologue must set it.
  BinaryImage Img = makeTerminationImage(Shape::Plain);
  ExceptionFunction &Parent = Img.ExceptionMetadata.Functions.front();
  Parent.FrameRegister = 5;
  Parent.UnwindOperations.insert(
      Parent.UnwindOperations.begin(),
      unwindOp(UnwindOperationKind::SetFramePointer, 0x0a));
  Img.ExceptionMetadata.rebuildIndex();
  const LowFunc Low = decodeParent(Img);
  EXPECT_NE(terminationFrameError(Low, Funclet)
                .find("frame register is not set once by the prologue"),
            std::string::npos)
      << terminationFrameError(Low, Funclet);
}

TEST(SEHTerminationFrame, AFrameRegisterLocatesTheEstablisherBelowItsOffset) {
  // `push rbp; sub rsp, 0x20; lea rbp, [rsp + 0x20]`: rbp less its offset is
  // the stack pointer the allocations leave.
  const LowFunc Low = decodeParent(makeTerminationImage(Shape::FrameRegister));
  EXPECT_EQ(terminationFrameError(Low, Funclet), "proved 40");
}

TEST(SEHTerminationFrame,
     AnAllocationBehindTheFrameRegisterKeepsTheEstablisher) {
  // `lea rbp, [rsp + 0x20]; sub rsp, rcx`: past the prologue the runtime takes
  // the establisher from rbp, which the allocation leaves where it was.
  const LowFunc Low = decodeParent(
      makeTerminationImage(Shape::AllocatesBehindTheFrameRegister));
  EXPECT_EQ(terminationFrameError(Low, Funclet), "proved 40");
  EXPECT_EQ(collectLowSEHTerminationFrames(Low, Arch::X64),
            (std::map<va_t, uint64_t>{{Funclet, 0x28}}));
}

TEST(SEHTerminationFrame, RejectsAHandlerThatTerminatesNoScope) {
  const BinaryImage Img = makeTerminationImage(Shape::Plain);
  const LowFunc Low = decodeParent(Img);
  EXPECT_NE(terminationFrameError(Low, Funclet + 0x10)
                .find("handler terminates no scope of this function"),
            std::string::npos);
  // A block of the parent is no out-of-line callback.
  EXPECT_NE(terminationFrameError(Low, Entry + 0x13)
                .find("unsupported unwind or frame-register contract"),
            std::string::npos);
}

TEST(SEHTerminationFrame, ExhaustedWorkRefuses) {
  const BinaryImage Img = makeTerminationImage(Shape::Plain);
  const LowFunc Low = decodeParent(Img);
  // A tiny budget cannot complete the proof, so it refuses rather than
  // certifying a frame.
  size_t Work = 3;
  auto Bytes = proveLowSEHTerminationFrame(Low, Funclet,
                                           getTargetRegInfo(Arch::X64), Work);
  EXPECT_FALSE(bool(Bytes)) << "proved " << *Bytes;
  if (!Bytes)
    llvm::consumeError(Bytes.takeError());
}

// The whole translation unit as HighC, which runs attachSEHFinallyBodies.
std::string decompileHighC(const BinaryImage &Img) {
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  auto Result = Pipeline().run(Img, Ctx, Opts);
  EXPECT_TRUE(Result.Success) << Result.Error;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions COpts;
  COpts.TheArch = Arch::X64;
  COpts.Format = BinaryFormat::COFF;
  EXPECT_TRUE(HighCEmitter().emit(Result.HighFuncs, OS, COpts));
  OS.flush();
  return Source;
}

/// The LLVM C of \p Img, which leaves out a body its emitter refuses, as a
/// whole unit does.
std::string decompileLLVMC(const BinaryImage &Img) {
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  Opts.LiftMode = Opts.SourceProjection = Opts.OmitRefusedLLVMBodies = true;
  auto Result = Pipeline().run(Img, Ctx, Opts);
  EXPECT_TRUE(Result.Success) << Result.Error;
  if (!Result.LlvmModule)
    return {};
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions COpts;
  COpts.TheArch = Arch::X64;
  COpts.Format = BinaryFormat::COFF;
  std::vector<CEmitterOptions::RefusedDefinition> Refused;
  COpts.RefusedDefinitions = &Refused;
  EXPECT_TRUE(
      LLVMCEmitter().emit(*Result.LlvmModule, OS, COpts, nullptr, &Img));
  OS.flush();
  return Source;
}

/// The definition of the function at \p Address in \p Source.
std::string definitionOf(const std::string &Source, va_t Address) {
  const std::string Marker =
      "sub_" + llvm::utohexstr(Address, /*LowerCase=*/false) + "(";
  for (size_t At = Source.find(Marker); At != std::string::npos;
       At = Source.find(Marker, At + 1)) {
    const size_t Line = Source.find('\n', At);
    if (Line == std::string::npos || Source.compare(Line - 3, 3, ") {") != 0)
      continue;
    const size_t End = Source.find("\n}", Line);
    return Source.substr(At, End == std::string::npos ? End : End + 2 - At);
  }
  return {};
}

// The parent function's text alone (the funclet still prints standalone in a
// whole-unit view).
std::string parentText(const std::string &Source) {
  const std::string Marker = "sub_140001000(";
  const size_t At = Source.find(Marker);
  if (At == std::string::npos)
    return {};
  size_t Brace = Source.find('{', At);
  int Depth = 0;
  for (size_t I = Brace; I < Source.size(); ++I) {
    if (Source[I] == '{')
      ++Depth;
    else if (Source[I] == '}' && --Depth == 0)
      return Source.substr(At, I - At + 1);
  }
  return Source.substr(At);
}

TEST(SEHFinallyBody, GuardsTheAbnormalWorkAndKeepsTheNormalCopy) {
  // bar1's termination handler stores 99 on an unwind and 100 on normal exit.
  // The projected `__finally` runs the abnormal store only while unwinding and
  // keeps the compiler's inline normal-path copy, so it never runs twice.
  const std::string P =
      parentText(decompileHighC(makeTerminationImage(Shape::Plain)));
  ASSERT_FALSE(P.empty());
  EXPECT_NE(P.find("} __finally {"), std::string::npos) << P;
  EXPECT_NE(P.find("/* finally handler @ 0x140001080 */"), std::string::npos)
      << P;
  EXPECT_NE(P.find("if (AbnormalTermination())"), std::string::npos) << P;
  // The abnormal store (99) and the surviving normal-path copy (100), through
  // the homed Counter argument rather than a raw frame slot.
  EXPECT_NE(P.find("= 99"), std::string::npos) << P;
  EXPECT_NE(P.find("= 100"), std::string::npos) << P;
  EXPECT_NE(P.find("arg1"), std::string::npos) << P;
  EXPECT_EQ(P.find("var_"), std::string::npos) << P;
  EXPECT_EQ(P.find("rdx"), std::string::npos) << P;
}

TEST(SEHFinallyBody, TheHandlerReturnsNothing) {
  // The runtime calls a termination handler as a PTERMINATION_HANDLER,
  // which returns nothing, whatever it leaves in RAX: bar1's leaves the
  // Counter pointer there.
  const std::string Source = decompileHighC(makeTerminationImage(Shape::Plain));
  std::string Definition;
  for (size_t At = Source.find("sub_140001080("); At != std::string::npos;
       At = Source.find("sub_140001080(", At + 1)) {
    const size_t Begin = Source.rfind('\n', At) + 1;
    const size_t End = Source.find('\n', At);
    const std::string Line = Source.substr(Begin, End - Begin);
    if (Line.size() > 2 && Line.compare(Line.size() - 2, 2, " {") == 0 &&
        Begin < At)
      Definition = Line;
  }
  ASSERT_FALSE(Definition.empty()) << Source;
  EXPECT_EQ(Definition.rfind("void sub_140001080(", 0), 0u) << Definition;
}

TEST(SEHFinallyBody, FlagIndependentHandlerFillsTheClauseAndDropsTheCopy) {
  // A handler that does not read the abnormal flag runs the same on both
  // exits, so the clause holds the body itself and the inline copy is removed.
  const std::string P =
      parentText(decompileHighC(makeTerminationImage(Shape::Flagless)));
  ASSERT_FALSE(P.empty());
  const size_t Finally = P.find("} __finally {");
  ASSERT_NE(Finally, std::string::npos) << P;
  EXPECT_EQ(P.find("AbnormalTermination"), std::string::npos) << P;
  // The store appears once, inside the finally; the inline normal-path copy
  // was proved equal and removed, so it is not repeated after the try.
  size_t Count = 0;
  for (size_t At = P.find("= 7"); At != std::string::npos;
       At = P.find("= 7", At + 1))
    ++Count;
  EXPECT_EQ(Count, 1u) << P;
  EXPECT_NE(P.find("= 7", Finally), std::string::npos) << P;
}

TEST(SEHFinallyBody, AFrameRegisterParentFillsTheClause) {
  const std::string P =
      parentText(decompileHighC(makeTerminationImage(Shape::FrameRegister)));
  ASSERT_FALSE(P.empty());
  const size_t Finally = P.find("} __finally {");
  ASSERT_NE(Finally, std::string::npos) << P;
  EXPECT_NE(P.find("if (AbnormalTermination())", Finally), std::string::npos)
      << P;
  EXPECT_NE(P.find("= 99", Finally), std::string::npos) << P;
  EXPECT_NE(P.find("= 100", Finally), std::string::npos) << P;
}

TEST(SEHFinallyBody, AFrameRegisterThePrologueDoesNotSetKeepsTheComment) {
  BinaryImage Img = makeTerminationImage(Shape::Plain);
  ExceptionFunction &Parent = Img.ExceptionMetadata.Functions.front();
  Parent.FrameRegister = 5;
  Parent.UnwindOperations.insert(
      Parent.UnwindOperations.begin(),
      unwindOp(UnwindOperationKind::SetFramePointer, 0x0a));
  Img.ExceptionMetadata.rebuildIndex();
  const std::string P = parentText(decompileHighC(Img));
  ASSERT_FALSE(P.empty());
  EXPECT_NE(P.find("/* finally handler @ 0x140001080 */"), std::string::npos)
      << P;
  EXPECT_EQ(P.find("AbnormalTermination"), std::string::npos) << P;
}

/// The stack pointer a handler's prologue leaves, under a name renaming gave
/// it.
MedVar movedStackPointer() {
  MedVar Moved;
  Moved.Kind = MedVar::Reg;
  Moved.TheArch = Arch::X64;
  Moved.Id = 50000;
  Moved.RenameTag = 0;
  Moved.RegOff = getTargetRegInfo(Arch::X64).StackPointer;
  Moved.Size = 8;
  return Moved;
}

HighStmt movesTheStackPointer(const MedVar &Moved) {
  MedVar Incoming = Moved;
  Incoming.Id = 12;
  Incoming.RenameTag = -1;
  HighStmt Move;
  Move.Kind = StmtKind::Assign;
  Move.Addr = Entry + 0x10;
  Move.Dst = HighExpr::makeVar(Moved, NdType::makeInt(8, false));
  Move.Val = HighExpr::makeBinop(
      NdOp::INT_SUB, HighExpr::makeVar(Incoming, NdType::makeInt(8, false)),
      HighExpr::makeConst(0x30, 8));
  return Move;
}

ExprPtr slotAddress(const MedVar &Moved, uint64_t Offset) {
  return HighExpr::makeBinop(
      NdOp::INT_ADD, HighExpr::makeVar(Moved, NdType::makeInt(8, false)),
      HighExpr::makeConst(Offset, 8));
}

TEST(SEHFinallyBody, ANameOfTheMovedStackPointerAddressesTheHandlersFrame) {
  // FsRtlPrivateLock$fin$0 reaches its stack arguments through such a name: the
  // store is a slot of the clause, and nothing is left of the handler's frame.
  const MedVar Moved = movedStackPointer();
  HighStmt Store;
  Store.Kind = StmtKind::Store;
  Store.Addr = Entry + 0x20;
  Store.StoreAddr = slotAddress(Moved, 0x20);
  Store.StoreVal = HighExpr::makeConst(7, 8);
  std::vector<HighStmt> Body = {movesTheStackPointer(Moved), Store};
  ASSERT_TRUE(seh_finally::localizeHandlerFrame(Body, Arch::X64));
  EXPECT_TRUE(Body.empty());

  // Two assignments leave the name no one value to address.
  Body = {movesTheStackPointer(Moved), movesTheStackPointer(Moved), Store};
  ASSERT_TRUE(seh_finally::localizeHandlerFrame(Body, Arch::X64));
  EXPECT_EQ(Body.size(), 3u);
}

TEST(SEHFinallyBody, ARenamedVariableIsNotTheNameItsNumberShares) {
  // The name a nested clause reads does not keep the handler's own alive.
  MedVar Unread = movedStackPointer();
  Unread.RegOff = 0;
  MedVar Read = Unread;
  Read.RenameTag = 1;
  HighStmt Dead;
  Dead.Kind = StmtKind::Assign;
  Dead.Addr = Entry + 0x10;
  Dead.Dst = HighExpr::makeVar(Unread, NdType::makeInt(8, false));
  Dead.Val = HighExpr::makeConst(1, 8);
  HighStmt Live = Dead;
  Live.Dst = HighExpr::makeVar(Read, NdType::makeInt(8, false));
  HighStmt Use;
  Use.Kind = StmtKind::Return;
  Use.Addr = Entry + 0x20;
  Use.RetVal = HighExpr::makeVar(Read, NdType::makeInt(8, false));
  std::vector<HighStmt> Body = {Dead, Live, Use};
  seh_finally::dropUnreadValues(Body);
  ASSERT_EQ(Body.size(), 2u);
  EXPECT_EQ(Body.front().Dst->Var.RenameTag, 1);
}

TEST(SEHFinallyBody, AHandlerPassingAStackArgumentFillsTheClause) {
  // The call holds the argument; what the handler moved its stack pointer for
  // goes with the store, and leaves nothing of its own frame in the clause.
  const std::string P = parentText(
      decompileHighC(makeTerminationImage(Shape::HandlerPassesAStackArgument)));
  ASSERT_FALSE(P.empty());
  const size_t Guard = P.find("if (AbnormalTermination())");
  ASSERT_NE(Guard, std::string::npos) << P;
  const size_t Call = P.find("sub_140001050(", Guard);
  ASSERT_NE(Call, std::string::npos) << P;
  EXPECT_NE(P.find("arg1", Call), std::string::npos) << P;
}

TEST(SEHFinallyBody, AnUncertifiedLocalUnwindStaysBesideTheFilledClause) {
  // A call the protocol cannot certify keeps its runtime form, and it runs the
  // clause as the runtime runs the handler: the clause says what that does.
  BinaryImage Img = makeTerminationImage(Shape::Plain);
  for (Symbol &S : Img.Symbols)
    if (S.Addr == Entry + 0x40) {
      S.Name = "_local_unwind";
      S.Origin = NameOrigin::Stated;
    }
  const std::string P = parentText(decompileHighC(Img));
  ASSERT_FALSE(P.empty());
  const size_t Finally = P.find("} __finally {");
  ASSERT_NE(Finally, std::string::npos) << P;
  EXPECT_LT(P.find("_local_unwind"), Finally) << P;
  EXPECT_NE(P.find("/* finally handler @ 0x140001080 */"), std::string::npos)
      << P;
  EXPECT_NE(P.find("if (AbnormalTermination())", Finally), std::string::npos)
      << P;
}

TEST(SEHFinallyBody, NestedExceptInTheProtectedBodyFillsTheClause) {
  // The finally guards a `__try`/`__except`: the arm rejoins the protected
  // body, and the clause runs the abnormal work once while the copy stays.
  const std::string P =
      parentText(decompileHighC(makeTerminationImage(Shape::NestedExcept)));
  ASSERT_FALSE(P.empty());
  const size_t Finally = P.find("} __finally {");
  ASSERT_NE(Finally, std::string::npos) << P;
  EXPECT_NE(P.find("/* finally handler @ 0x140001080 */"), std::string::npos)
      << P;
  EXPECT_NE(P.find("if (AbnormalTermination())", Finally), std::string::npos)
      << P;
  EXPECT_NE(P.find("__except", 0), std::string::npos) << P;
  EXPECT_LT(P.find("__except", 0), Finally) << P;
}

/// A `return` out of a `__try` guarded by a `__finally`, as MSVC x64 compiles
/// it: the return calls the runtime's local unwind with the frame and the
/// epilogue, which runs the termination handler with the flag set and
/// resumes there.  The parent homes Counter, then
/// `__try { if (Flag) return; foo(); } __finally { ... }`.
enum class LocalUnwindShape {
  /// The handler stores 99 on an unwind and 100 on a normal exit; the normal
  /// path keeps its inline copy (the 100 store).
  Guarded,
  /// The handler ignores the flag: it stores 7 on either exit.
  Flagless,
  /// The handler adds the flag to the counter, so the normal path has no
  /// copy; `__try { foo(); if (Flag) return; }` returns from the end of the
  /// protected body, where the try ends anyway.
  NoCopy,
  /// The handler branches on the flag, a shape the x64 projection keeps out
  /// of line.
  Branchy,
  /// The handler reads R8, the runtime's scratch.
  ReadsAScratchRegister,
  /// The Guarded parent whose `__finally` returns as well: the handler
  /// local-unwinds the parent's frame to the same epilogue.
  ReturningFinally,
};

constexpr va_t LocalUnwindStub = Entry + 0x180;

/// Where the parent's local unwind comes from.
enum class LocalUnwindRoutine {
  /// An import of the runtime.
  Import,
  /// The image's own, as a program with the static runtime holds it: it calls
  /// the unwinder through the import slot.
  OwnThroughASlot,
  /// The image's own, as ntdll and the kernel hold it, beside the unwinder
  /// they export.
  OwnBesideTheUnwinder,
};

constexpr va_t UnwinderSlot = Entry + 0x1000;
constexpr va_t OwnUnwinder = Entry + 0x1c0;

/// Puts a local unwind of the image's own at LocalUnwindStub, whose first 42
/// bytes nothing else holds.
void placeOwnLocalUnwind(BinaryImage &Img, LocalUnwindRoutine Routine) {
  auto &D = Img.Segments.front().Data;
  // mov [rsp+0x10],rdx; mov [rsp+8],rcx; sub rsp,0x28; xor r9d,r9d;
  // xor r8d,r8d; mov rdx,[rsp+0x38]; mov rcx,[rsp+0x30]
  place(D, 0x180, {0x48, 0x89, 0x54, 0x24, 0x10, 0x48, 0x89, 0x4c, 0x24, 0x08,
                   0x48, 0x83, 0xec, 0x28, 0x45, 0x33, 0xc9, 0x45, 0x33, 0xc0,
                   0x48, 0x8b, 0x54, 0x24, 0x38, 0x48, 0x8b, 0x4c, 0x24, 0x30});
  if (Routine == LocalUnwindRoutine::OwnThroughASlot) {
    // call [rip+slot]; nop; add rsp,0x28; ret
    place(D, 0x19e,
          {0xff, 0x15, 0x5c, 0x0e, 0, 0, 0x90, 0x48, 0x83, 0xc4, 0x28, 0xc3});
    Import Unwinder;
    Unwinder.Name = "RtlUnwind";
    Unwinder.Module = "KERNEL32.dll";
    Unwinder.IATAddr = UnwinderSlot;
    Img.Imports.push_back(Unwinder);
  } else {
    // call unwinder; add rsp,0x28; ret
    place(D, 0x19e, {0xe8, 0x1d, 0, 0, 0, 0x48, 0x83, 0xc4, 0x28, 0xc3});
    Export Unwinder;
    Unwinder.Name = "RtlUnwind";
    Unwinder.Addr = OwnUnwinder;
    Img.Exports.push_back(Unwinder);
    D[OwnUnwinder - Entry] = 0xc3;
    Img.Symbols.push_back(Symbol::makeFunc(OwnUnwinder, 1));
  }
  Img.Symbols.push_back(Symbol::makeFunc(LocalUnwindStub, 0x2a));
}

BinaryImage
makeLocalUnwindImage(LocalUnwindShape Kind,
                     LocalUnwindRoutine Routine = LocalUnwindRoutine::Import) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  Img.Base = 0x140000000;
  Img.Entry = Entry;
  Segment Text;
  Text.Name = ".text";
  Text.VA = Entry;
  Text.Size = Routine == LocalUnwindRoutine::Import ? 0x181 : 0x1c1;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0xcc);
  auto &D = Text.Data;
  // mov [rsp+0x10],rdx; push rbx; sub rsp,0x20; mov rbx,rdx
  place(D, 0x00,
        {0x48, 0x89, 0x54, 0x24, 0x10, 0x53, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b,
         0xda});
  va_t End = 0;
  ExceptionAddressRange Guarded;
  if (Kind == LocalUnwindShape::NoCopy) {
    // call foo; test ecx,ecx; jz done; mov rcx,rsp; lea rdx,[done];
    // call _local_unwind; nop | done: add rsp,0x20; pop rbx; ret
    place(D, 0x0d,
          {0xe8, 0x2e, 0,    0,    0,    0x85, 0xc9, 0x74, 0x10, 0x48, 0x8b,
           0xcc, 0x48, 0x8d, 0x15, 0x06, 0,    0,    0,    0xe8, 0x5b, 0x01,
           0,    0,    0x90, 0x48, 0x83, 0xc4, 0x20, 0x5b, 0xc3});
    Guarded = {Entry + 0x0d, Entry + 0x26};
    End = Entry + 0x2c;
  } else {
    // test ecx,ecx; jz work; mov rcx,rsp; lea rdx,[done];
    // call _local_unwind; nop | work: call foo; nop |
    // mov dword [rbx],100 (or 7) | done: add rsp,0x20; pop rbx; ret
    place(D, 0x0d, {0x85, 0xc9, 0x74, 0x10, 0x48, 0x8b, 0xcc, 0x48, 0x8d,
                    0x15, 0x12, 0,    0,    0,    0xe8, 0x60, 0x01, 0,
                    0,    0x90, 0xe8, 0x1a, 0,    0,    0,    0x90});
    place(D, 0x27,
          {0xc7, 0x03,
           Kind == LocalUnwindShape::Flagless ? uint8_t(7) : uint8_t(100), 0, 0,
           0, 0x48, 0x83, 0xc4, 0x20, 0x5b, 0xc3});
    Guarded = {Entry + 0x0d, Entry + 0x27};
    End = Entry + 0x33;
  }
  // foo: ret
  place(D, 0x40, {0xc3});
  switch (Kind) {
  case LocalUnwindShape::Guarded:
    // push rbp; sub rsp,0x20; mov rbp,rdx; movzx eax,cl; neg eax;
    // sbb ecx,ecx; add ecx,100; mov rax,[rbp+0x38]; mov [rax],ecx;
    // add rsp,0x20; pop rbp; ret
    place(D, 0x80,
          {0x40, 0x55, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b, 0xea, 0x0f, 0xb6,
           0xc1, 0xf7, 0xd8, 0x1b, 0xc9, 0x83, 0xc1, 0x64, 0x48, 0x8b, 0x45,
           0x38, 0x89, 0x08, 0x48, 0x83, 0xc4, 0x20, 0x5d, 0xc3});
    break;
  case LocalUnwindShape::Flagless:
    // push rbp; sub rsp,0x20; mov rbp,rdx; mov rax,[rbp+0x38];
    // mov dword [rax],7; add rsp,0x20; pop rbp; ret
    place(D, 0x80, {0x40, 0x55, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b, 0xea,
                    0x48, 0x8b, 0x45, 0x38, 0xc7, 0x00, 0x07, 0,    0,
                    0,    0x48, 0x83, 0xc4, 0x20, 0x5d, 0xc3});
    break;
  case LocalUnwindShape::NoCopy:
    // push rbp; sub rsp,0x20; mov rbp,rdx; movzx eax,cl;
    // mov rdx,[rbp+0x38]; add [rdx],eax; add rsp,0x20; pop rbp; ret
    place(D, 0x80, {0x40, 0x55, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b,
                    0xea, 0x0f, 0xb6, 0xc1, 0x48, 0x8b, 0x55, 0x38,
                    0x01, 0x02, 0x48, 0x83, 0xc4, 0x20, 0x5d, 0xc3});
    break;
  case LocalUnwindShape::Branchy:
    // push rbp; sub rsp,0x20; mov rbp,rdx; test cl,cl; jz done;
    // mov rax,[rbp+0x38]; mov dword [rax],99;
    // done: add rsp,0x20; pop rbp; ret
    place(D, 0x80, {0x40, 0x55, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b, 0xea, 0x84,
                    0xc9, 0x74, 0x0a, 0x48, 0x8b, 0x45, 0x38, 0xc7, 0x00, 0x63,
                    0,    0,    0,    0x48, 0x83, 0xc4, 0x20, 0x5d, 0xc3});
    break;
  case LocalUnwindShape::ReadsAScratchRegister:
    // push rbp; sub rsp,0x20; mov rbp,rdx; mov rax,[rbp+0x38]; mov [rax],r8d;
    // add rsp,0x20; pop rbp; ret
    place(D, 0x80,
          {0x40, 0x55, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b, 0xea, 0x48, 0x8b,
           0x45, 0x38, 0x44, 0x89, 0x00, 0x48, 0x83, 0xc4, 0x20, 0x5d, 0xc3});
    break;
  case LocalUnwindShape::ReturningFinally:
    // push rbp; sub rsp,0x20; mov rbp,rdx; mov rcx,rdx; lea rdx,[done];
    // call _local_unwind; nop; add rsp,0x20; pop rbp; ret
    place(D, 0x80,
          {0x40, 0x55, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b, 0xea, 0x48, 0x8b,
           0xca, 0x48, 0x8d, 0x15, 0x9a, 0xff, 0xff, 0xff, 0xe8, 0xe8, 0,
           0,    0,    0x90, 0x48, 0x83, 0xc4, 0x20, 0x5d, 0xc3});
    break;
  }
  // The local unwind import's stub.
  D[0x180] = 0xc3;
  Section Code;
  Code.Name = ".text";
  Code.VA = Entry;
  Code.Size = Text.Size;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Img.Segments.push_back(std::move(Text));
  Img.Sections.push_back(std::move(Code));
  Img.Symbols.push_back(Symbol::makeFunc(Entry, End - Entry));
  Img.Symbols.push_back(Symbol::makeFunc(Entry + 0x40, 1));
  Img.Symbols.push_back(Symbol::makeFunc(Funclet, 0x20));
  if (Routine == LocalUnwindRoutine::Import) {
    Import LocalUnwind;
    LocalUnwind.Name = "_local_unwind";
    LocalUnwind.Module = "VCRUNTIME140.dll";
    Img.Imports.push_back(LocalUnwind);
    EXPECT_TRUE(Img.recordImportStub(LocalUnwindStub, 0));
  } else {
    placeOwnLocalUnwind(Img, Routine);
  }

  ExceptionFunction Parent;
  Parent.CodeRange = {Entry, End};
  Parent.Encoding = ExceptionEncoding::X64UnwindV1;
  Parent.UnwindVersion = 1;
  Parent.UnwindFlags = 3;
  Parent.PrologueSize = 0x0a;
  Parent.Personality = ExceptionPersonality::CSpecificHandler;
  Parent.UnwindOperations.push_back(
      unwindOp(UnwindOperationKind::AllocateSmall, 0x0a, 0x20));
  Parent.UnwindOperations.push_back(
      unwindOp(UnwindOperationKind::PushNonVolatile, 6, 0, 3));
  Parent.SEH.emplace();
  SEHScopeRecord Finally;
  Finally.GuardedRange = Guarded;
  Finally.Kind = SEHScopeKind::Finally;
  Finally.FilterOrFinallyVA = Funclet;
  Finally.HandlerVA = Funclet;
  Parent.SEH->Scopes.push_back(Finally);
  Img.ExceptionMetadata.Functions.push_back(std::move(Parent));

  ExceptionFunction Handler;
  Handler.CodeRange = {Funclet, Funclet + 0x20};
  Handler.Encoding = ExceptionEncoding::X64UnwindV1;
  Handler.UnwindVersion = 1;
  Handler.PrologueSize = 6;
  Handler.UnwindOperations.push_back(
      unwindOp(UnwindOperationKind::AllocateSmall, 6, 0x20));
  Handler.UnwindOperations.push_back(
      unwindOp(UnwindOperationKind::PushNonVolatile, 2, 0, 5));
  Img.ExceptionMetadata.Functions.push_back(std::move(Handler));
  Img.ExceptionMetadata.rebuildIndex();
  return Img;
}

/// How the saved-frame parent below treats its GS cookie.
enum class CookieShape {
  /// The GS data places the cookie, which the prologue masks with the frame.
  Masked,
  /// The same code without GS data: nothing places the masked frame.
  Undeclared,
  /// The GS data places the cookie, but the prologue stores the frame there
  /// unmasked.
  Unmasked,
};

/// The Guarded shape with a GS cookie and MSVC's saved-frame slot: the
/// prologue saves the frame at [rsp+0x30] and the local unwind reloads it.
/// The parent homes Counter, `__try { if (Flag) return; foo(); }
/// __finally { *Counter = abnormal ? 99 : 100; }`, and checks its cookie at
/// [rsp+0x38] before it returns.
BinaryImage makeCookieImage(CookieShape Kind) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  Img.Base = 0x140000000;
  Img.Entry = Entry;
  Segment Text;
  Text.Name = ".text";
  Text.VA = Entry;
  Text.Size = 0x181;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0xcc);
  auto &D = Text.Data;
  // mov [rsp+0x10],rdx; push rbx; sub rsp,0x40; mov rbx,rdx;
  // mov rax,[cookie]; xor rax,rsp (or mov rax,rsp); mov [rsp+0x38],rax;
  // mov [rsp+0x30],rsp
  place(D, 0x00,
        {0x48, 0x89,
         0x54, 0x24,
         0x10, 0x53,
         0x48, 0x83,
         0xec, 0x40,
         0x48, 0x8b,
         0xda, 0x48,
         0x8b, 0x05,
         0x5c, 0x01,
         0,    0,
         0x48, Kind == CookieShape::Unmasked ? uint8_t(0x8b) : uint8_t(0x33),
         0xc4, 0x48,
         0x89, 0x44,
         0x24, 0x38,
         0x48, 0x89,
         0x64, 0x24,
         0x30});
  // test ecx,ecx; jz work; mov rcx,[rsp+0x30]; lea rdx,[done];
  // call _local_unwind; nop | work: call foo; nop | mov dword [rbx],100 |
  // done: mov rcx,[rsp+0x38]; xor rcx,rsp; call check; add rsp,0x40;
  // pop rbx; ret
  place(D, 0x21,
        {0x85, 0xc9, 0x74, 0x12, 0x48, 0x8b, 0x4c, 0x24, 0x30, 0x48, 0x8d,
         0x15, 0x12, 0,    0,    0,    0xe8, 0x4a, 0x01, 0,    0,    0x90,
         0xe8, 0x24, 0,    0,    0,    0x90, 0xc7, 0x03, 0x64, 0,    0,
         0,    0x48, 0x8b, 0x4c, 0x24, 0x38, 0x48, 0x33, 0xcc, 0xe8, 0x18,
         0,    0,    0,    0x48, 0x83, 0xc4, 0x40, 0x5b, 0xc3});
  // foo: ret | check: ret
  place(D, 0x60, {0xc3});
  place(D, 0x68, {0xc3});
  // The Guarded handler, which finds Counter's home 0x58 above its frame.
  place(D, 0x80,
        {0x40, 0x55, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b, 0xea, 0x0f, 0xb6,
         0xc1, 0xf7, 0xd8, 0x1b, 0xc9, 0x83, 0xc1, 0x64, 0x48, 0x8b, 0x45,
         0x58, 0x89, 0x08, 0x48, 0x83, 0xc4, 0x20, 0x5d, 0xc3});
  // The cookie, then the local unwind import's stub.
  place(D, 0x170, {0x32, 0xa2, 0xdf, 0x2d, 0x99, 0x2b, 0, 0});
  D[0x180] = 0xc3;
  Img.Segments.push_back(std::move(Text));
  Section Code;
  Code.Name = ".text";
  Code.VA = Entry;
  Code.Size = 0x181;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Img.Sections.push_back(std::move(Code));
  Img.Symbols.push_back(Symbol::makeFunc(Entry, 0x56));
  Img.Symbols.push_back(Symbol::makeFunc(Entry + 0x60, 1));
  Img.Symbols.push_back(Symbol::makeFunc(Entry + 0x68, 1));
  Img.Symbols.push_back(Symbol::makeFunc(Funclet, 0x20));
  Import LocalUnwind;
  LocalUnwind.Name = "_local_unwind";
  LocalUnwind.Module = "VCRUNTIME140.dll";
  Img.Imports.push_back(LocalUnwind);
  EXPECT_TRUE(Img.recordImportStub(LocalUnwindStub, 0));

  ExceptionFunction Parent;
  Parent.CodeRange = {Entry, Entry + 0x56};
  Parent.Encoding = ExceptionEncoding::X64UnwindV1;
  Parent.UnwindVersion = 1;
  Parent.UnwindFlags = 3;
  Parent.PrologueSize = 0x0a;
  Parent.Personality = ExceptionPersonality::CSpecificHandler;
  Parent.UnwindOperations.push_back(
      unwindOp(UnwindOperationKind::AllocateSmall, 0x0a, 0x40));
  Parent.UnwindOperations.push_back(
      unwindOp(UnwindOperationKind::PushNonVolatile, 6, 0, 3));
  Parent.SEH.emplace();
  SEHScopeRecord Finally;
  Finally.GuardedRange = {Entry + 0x21, Entry + 0x3d};
  Finally.Kind = SEHScopeKind::Finally;
  Finally.FilterOrFinallyVA = Funclet;
  Finally.HandlerVA = Funclet;
  Parent.SEH->Scopes.push_back(Finally);
  if (Kind != CookieShape::Undeclared) {
    GSCookieInfo Cookie;
    Cookie.ParseStatus = ExceptionParseStatus::Complete;
    Cookie.CookieOffset = 0x38;
    Parent.GSCookie = Cookie;
  }
  Img.ExceptionMetadata.Functions.push_back(std::move(Parent));

  ExceptionFunction Handler;
  Handler.CodeRange = {Funclet, Funclet + 0x20};
  Handler.Encoding = ExceptionEncoding::X64UnwindV1;
  Handler.UnwindVersion = 1;
  Handler.PrologueSize = 6;
  Handler.UnwindOperations.push_back(
      unwindOp(UnwindOperationKind::AllocateSmall, 6, 0x20));
  Handler.UnwindOperations.push_back(
      unwindOp(UnwindOperationKind::PushNonVolatile, 2, 0, 5));
  Img.ExceptionMetadata.Functions.push_back(std::move(Handler));
  Img.ExceptionMetadata.rebuildIndex();
  return Img;
}

/// Who receives the frame in makeSetjmpImage.
enum class FrameTaker {
  /// The runtime's `__intrinsic_setjmpex`.
  Setjmp,
  /// A function of the image that reads it.
  Reader,
  /// A function of the image that reads only the jump buffer, with the frame
  /// in R8: the unread-register proof never covers RDX, which a callee that
  /// leaves it alone would hand back as the high half of a result.
  Ignorer,
};

/// The Guarded shape with MSVC's saved-frame slot, and a setjmp that takes
/// the frame first: `setjmp(Buffer)` passes the jump buffer and the
/// EstablisherFrame, as MSVC x64 calls `__intrinsic_setjmpex`.  \p Taker
/// says what the call enters.
BinaryImage makeSetjmpImage(FrameTaker Taker) {
  const bool Authenticated = Taker == FrameTaker::Setjmp;
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  Img.Base = 0x140000000;
  Img.Entry = Entry;
  Segment Text;
  Text.Name = ".text";
  Text.VA = Entry;
  Text.Size = 0x181;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0xcc);
  auto &D = Text.Data;
  // mov [rsp+0x10],rdx; push rbx; sub rsp,0x40; mov rbx,rdx;
  // mov [rsp+0x30],rsp; mov [rsp+0x28],ecx; lea rcx,[rsp+0x38];
  // mov rdx,rsp; call setjmp; mov ecx,[rsp+0x28]
  place(D, 0x00, {0x48, 0x89, 0x54, 0x24, 0x10, 0x53, 0x48, 0x83, 0xec, 0x40,
                  0x48, 0x8b, 0xda, 0x48, 0x89, 0x64, 0x24, 0x30, 0x89, 0x4c,
                  0x24, 0x28, 0x48, 0x8d, 0x4c, 0x24, 0x38, 0x48, 0x8b, 0xd4,
                  0xe8, 0x55, 0x01, 0,    0,    0x8b, 0x4c, 0x24, 0x28});
  if (Taker != FrameTaker::Setjmp) {
    // call the image's function at 0x68 instead
    D[0x1f] = 0x45;
    D[0x20] = 0;
  }
  if (Taker == FrameTaker::Ignorer) {
    // mov r8,rsp
    D[0x1b] = 0x4c;
    D[0x1d] = 0xc4;
  }
  // test ecx,ecx; jz work; mov rcx,[rsp+0x30]; lea rdx,[done];
  // call _local_unwind; nop | work: call foo; nop | mov dword [rbx],100 |
  // done: add rsp,0x40; pop rbx; ret
  place(D, 0x27, {0x85, 0xc9, 0x74, 0x12, 0x48, 0x8b, 0x4c, 0x24, 0x30, 0x48,
                  0x8d, 0x15, 0x12, 0,    0,    0,    0xe8, 0x44, 0x01, 0,
                  0,    0x90, 0xe8, 0x1e, 0,    0,    0,    0x90, 0xc7, 0x03,
                  0x64, 0,    0,    0,    0x48, 0x83, 0xc4, 0x40, 0x5b, 0xc3});
  // foo: ret | reader: mov rax,rdx; ret (or the ignorer: mov rax,rcx; ret)
  place(D, 0x60, {0xc3});
  place(D, 0x68,
        {0x48, 0x89,
         Taker == FrameTaker::Ignorer ? uint8_t(0xc8) : uint8_t(0xd0), 0xc3});
  // The Guarded handler, which finds Counter's home 0x58 above its frame.
  place(D, 0x80,
        {0x40, 0x55, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b, 0xea, 0x0f, 0xb6,
         0xc1, 0xf7, 0xd8, 0x1b, 0xc9, 0x83, 0xc1, 0x64, 0x48, 0x8b, 0x45,
         0x58, 0x89, 0x08, 0x48, 0x83, 0xc4, 0x20, 0x5d, 0xc3});
  // The setjmp and local unwind imports' stubs.
  D[0x178] = 0xc3;
  D[0x180] = 0xc3;
  Img.Segments.push_back(std::move(Text));
  Section Code;
  Code.Name = ".text";
  Code.VA = Entry;
  Code.Size = 0x181;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Img.Sections.push_back(std::move(Code));
  Img.Symbols.push_back(Symbol::makeFunc(Entry, 0x4f));
  Img.Symbols.push_back(Symbol::makeFunc(Entry + 0x60, 1));
  Img.Symbols.push_back(Symbol::makeFunc(Entry + 0x68, 4));
  Img.Symbols.push_back(Symbol::makeFunc(Funclet, 0x20));
  Import LocalUnwind;
  LocalUnwind.Name = "_local_unwind";
  LocalUnwind.Module = "VCRUNTIME140.dll";
  Img.Imports.push_back(LocalUnwind);
  EXPECT_TRUE(Img.recordImportStub(LocalUnwindStub, 0));
  Import Setjmp;
  Setjmp.Name = "__intrinsic_setjmpex";
  Setjmp.Module = "VCRUNTIME140.dll";
  Img.Imports.push_back(Setjmp);
  EXPECT_TRUE(Img.recordImportStub(Entry + 0x178, 1));

  ExceptionFunction Parent;
  Parent.CodeRange = {Entry, Entry + 0x4f};
  Parent.Encoding = ExceptionEncoding::X64UnwindV1;
  Parent.UnwindVersion = 1;
  Parent.UnwindFlags = 3;
  Parent.PrologueSize = 0x0a;
  Parent.Personality = ExceptionPersonality::CSpecificHandler;
  Parent.UnwindOperations.push_back(
      unwindOp(UnwindOperationKind::AllocateSmall, 0x0a, 0x40));
  Parent.UnwindOperations.push_back(
      unwindOp(UnwindOperationKind::PushNonVolatile, 6, 0, 3));
  Parent.SEH.emplace();
  SEHScopeRecord Finally;
  Finally.GuardedRange = {Entry + 0x27, Entry + 0x43};
  Finally.Kind = SEHScopeKind::Finally;
  Finally.FilterOrFinallyVA = Funclet;
  Finally.HandlerVA = Funclet;
  Parent.SEH->Scopes.push_back(Finally);
  Img.ExceptionMetadata.Functions.push_back(std::move(Parent));

  ExceptionFunction Handler;
  Handler.CodeRange = {Funclet, Funclet + 0x20};
  Handler.Encoding = ExceptionEncoding::X64UnwindV1;
  Handler.UnwindVersion = 1;
  Handler.PrologueSize = 6;
  Handler.UnwindOperations.push_back(
      unwindOp(UnwindOperationKind::AllocateSmall, 6, 0x20));
  Handler.UnwindOperations.push_back(
      unwindOp(UnwindOperationKind::PushNonVolatile, 2, 0, 5));
  Img.ExceptionMetadata.Functions.push_back(std::move(Handler));
  Img.ExceptionMetadata.rebuildIndex();
  return Img;
}

size_t occurrences(const std::string &Text, const std::string &Needle) {
  size_t Count = 0;
  for (size_t At = Text.find(Needle); At != std::string::npos;
       At = Text.find(Needle, At + 1))
    ++Count;
  return Count;
}

/// `__try { if (c) foo(); else bar(); } __except (1) {} return local;`: the
/// handler does nothing, so it is where both calls go on.
BinaryImage makeEmptyHandlerImage() {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  Img.Base = 0x140000000;
  Img.Entry = Entry;
  Segment Text;
  Text.Name = ".text";
  Text.VA = Entry;
  Text.Size = 0x60;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0xcc);
  auto &D = Text.Data;
  // sub rsp,0x38; mov [rsp+0x20],edx; test ecx,ecx; je other;
  // call foo; jmp done | other: call bar | done: nop
  // mov eax,[rsp+0x20]; add rsp,0x38; ret
  place(D, 0x00,
        {0x48, 0x83, 0xec, 0x38, 0x89, 0x54, 0x24, 0x20, 0x85, 0xc9, 0x74, 0x07,
         0xe8, 0x2f, 0,    0,    0,    0xeb, 0x05, 0xe8, 0x38, 0,    0,    0,
         0x90, 0x8b, 0x44, 0x24, 0x20, 0x48, 0x83, 0xc4, 0x38, 0xc3});
  const va_t End = Entry + 0x22;
  // foo: ret; bar: ret
  place(D, 0x40, {0xc3});
  place(D, 0x50, {0xc3});
  Img.Segments.push_back(std::move(Text));
  Section Code;
  Code.Name = ".text";
  Code.VA = Entry;
  Code.Size = 0x60;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Img.Sections.push_back(std::move(Code));
  Img.Symbols.push_back(Symbol::makeFunc(Entry, End - Entry));
  Img.Symbols.push_back(Symbol::makeFunc(Entry + 0x40, 1));
  Img.Symbols.push_back(Symbol::makeFunc(Entry + 0x50, 1));
  ExceptionFunction Parent;
  Parent.CodeRange = {Entry, End};
  Parent.Encoding = ExceptionEncoding::X64UnwindV1;
  Parent.UnwindVersion = 1;
  Parent.UnwindFlags = 1;
  Parent.PrologueSize = 4;
  Parent.Personality = ExceptionPersonality::CSpecificHandler;
  Parent.UnwindOperations.push_back(
      unwindOp(UnwindOperationKind::AllocateSmall, 4, 0x38));
  Parent.SEH.emplace();
  SEHScopeRecord Except;
  Except.GuardedRange = {Entry + 0x0c, Entry + 0x18};
  Except.Kind = SEHScopeKind::CatchAll;
  Except.HandlerVA = Entry + 0x18;
  Except.ContinuationVA = Entry + 0x18;
  Parent.SEH->Scopes.push_back(Except);
  Img.ExceptionMetadata.Functions.push_back(std::move(Parent));
  Img.ExceptionMetadata.rebuildIndex();
  return Img;
}

TEST(SEHTerminationFrame, AHandlerCodeAlsoReachesComputesTheStackPointer) {
  // The dispatcher enters the block without running either predecessor's
  // copies, so what the block reads of the frame starts at the entry SP.
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  auto Result = Pipeline().run(makeEmptyHandlerImage(), Ctx, Opts);
  ASSERT_TRUE(Result.Success) << Result.Error;
  const auto Func = llvm::find_if(
      Result.MedFuncs, [](const MedFunc &F) { return F.Entry == Entry; });
  ASSERT_NE(Func, Result.MedFuncs.end());
  const auto Handler = llvm::find_if(Func->Blocks, [](const MedBlock &B) {
    return B.StartAddr == Entry + 0x18;
  });
  ASSERT_NE(Handler, Func->Blocks.end());
  ASSERT_EQ(Handler->Preds.size(), 2u);
  const uint64_t StackPointer = getTargetRegInfo(Arch::X64).StackPointer;
  const auto IsStackPointer = [&](const MedVar &V) {
    return V.Kind == MedVar::Reg && V.RegOff == StackPointer;
  };
  const auto Frame = llvm::find_if(Handler->Ops, [&](const MedOp &Op) {
    return !Op.Dead && Op.Opcode == NdOp::INT_SUB && IsStackPointer(Op.Output);
  });
  ASSERT_NE(Frame, Handler->Ops.end());
  ASSERT_EQ(Frame->NumInputs, 2u);
  EXPECT_TRUE(IsStackPointer(Frame->Inputs[0]));
  EXPECT_EQ(Frame->Inputs[0].SSAVer, 0);
  ASSERT_TRUE(Frame->Inputs[1].isConst());
  EXPECT_EQ(Frame->Inputs[1].ConstVal, 0x38u);
  // Nothing in the block names a stack pointer another block computed.
  for (const MedOp &Op : Handler->Ops)
    for (unsigned I = 0; !Op.Dead && I < Op.NumInputs; ++I) {
      const MedVar &In = Op.Inputs[I];
      if (!IsStackPointer(In) || &Op == &*Frame)
        continue;
      EXPECT_EQ(In.SSAVer, Frame->Output.SSAVer);
    }
}

TEST(SEHLocalUnwind, AReturnOutOfTheTryRunsTheFilledFinallyOnce) {
  // The local unwind becomes the jump it is. The clause runs the handler's
  // unwind work, as C runs a `__finally` for a return out of its `__try`; the
  // compiler's normal-path copy stays for the normal exit. Each exit runs the
  // handler once: the clause on the return, the copy on the fall-through.
  const std::string Full =
      decompileHighC(makeLocalUnwindImage(LocalUnwindShape::Guarded));
  const std::string P = parentText(Full);
  ASSERT_FALSE(P.empty()) << Full;
  EXPECT_EQ(P.find("_local_unwind"), std::string::npos) << P;
  EXPECT_EQ(P.find("0x14000102D"), std::string::npos) << P;
  EXPECT_EQ(P.find("sub_140001080("), std::string::npos) << P;
  const size_t Try = P.find("__try {");
  const size_t Finally = P.find("} __finally {");
  ASSERT_NE(Try, std::string::npos) << P;
  ASSERT_NE(Finally, std::string::npos) << P;
  const size_t Jump = std::min(P.find("goto ", Try), P.find("return", Try));
  EXPECT_LT(Jump, Finally) << P;
  EXPECT_NE(P.find("if (AbnormalTermination())", Finally), std::string::npos)
      << P;
  EXPECT_EQ(occurrences(P, "= 99"), 1u) << P;
  EXPECT_GT(P.find("= 99"), Finally) << P;
  EXPECT_EQ(occurrences(P, "= 100"), 1u) << P;
  EXPECT_GT(P.find("= 100"), Finally) << P;
}

TEST(SEHLocalUnwind, AFlagIndependentHandlerRunsInTheClauseOnEitherExit) {
  // The clause holds the whole body and the normal-path copy goes: the
  // return and the fall-through each run it once, through the clause.
  const std::string P = parentText(
      decompileHighC(makeLocalUnwindImage(LocalUnwindShape::Flagless)));
  ASSERT_FALSE(P.empty());
  EXPECT_EQ(P.find("_local_unwind"), std::string::npos) << P;
  EXPECT_EQ(P.find("sub_140001080("), std::string::npos) << P;
  const size_t Finally = P.find("} __finally {");
  ASSERT_NE(Finally, std::string::npos) << P;
  EXPECT_EQ(P.find("AbnormalTermination"), std::string::npos) << P;
  EXPECT_EQ(occurrences(P, "= 7"), 1u) << P;
  EXPECT_GT(P.find("= 7"), Finally) << P;
  EXPECT_EQ(P.find("__leave"), std::string::npos) << P;
}

TEST(SEHLocalUnwind, AJumpToWhereTheTryEndsStaysAJump) {
  // The unwind resumes right after the try. Falling through, or `__leave`,
  // would end the try normally and skip the clause; the jump must stay.
  const std::string P = parentText(
      decompileHighC(makeLocalUnwindImage(LocalUnwindShape::NoCopy)));
  ASSERT_FALSE(P.empty());
  EXPECT_EQ(P.find("_local_unwind"), std::string::npos) << P;
  EXPECT_EQ(P.find("sub_140001080("), std::string::npos) << P;
  EXPECT_EQ(P.find("__leave"), std::string::npos) << P;
  const size_t Try = P.find("__try {");
  const size_t Finally = P.find("} __finally {");
  ASSERT_NE(Try, std::string::npos) << P;
  ASSERT_NE(Finally, std::string::npos) << P;
  const size_t Jump = std::min(P.find("goto ", Try), P.find("return", Try));
  EXPECT_LT(Jump, Finally) << P;
  EXPECT_NE(P.find("if (AbnormalTermination())", Finally), std::string::npos)
      << P;
}

TEST(SEHLocalUnwind, ABranchyHandlerFillsTheClause) {
  // The handler's own branch on the flag folds away while unwinding.
  const std::string P = parentText(
      decompileHighC(makeLocalUnwindImage(LocalUnwindShape::Branchy)));
  ASSERT_FALSE(P.empty());
  EXPECT_EQ(P.find("_local_unwind"), std::string::npos) << P;
  EXPECT_EQ(P.find("sub_140001080("), std::string::npos) << P;
  const size_t Finally = P.find("} __finally {");
  ASSERT_NE(Finally, std::string::npos) << P;
  EXPECT_NE(P.find("if (AbnormalTermination())", Finally), std::string::npos)
      << P;
  EXPECT_EQ(occurrences(P, "= 99"), 1u) << P;
  EXPECT_GT(P.find("= 99"), Finally) << P;
}

TEST(SEHLocalUnwind, AnUnfilledFinallyRunsAsAnExplicitHandlerCall) {
  // A handler that reads what the runtime left in a register the clause cannot
  // spell keeps its address comment; the jump then calls the handler itself,
  // as the runtime did, with the abnormal flag set and the frame, so it still
  // runs exactly once.
  const std::string P = parentText(decompileHighC(
      makeLocalUnwindImage(LocalUnwindShape::ReadsAScratchRegister)));
  ASSERT_FALSE(P.empty());
  EXPECT_EQ(P.find("_local_unwind"), std::string::npos) << P;
  EXPECT_EQ(P.find("AbnormalTermination"), std::string::npos) << P;
  EXPECT_EQ(occurrences(P, "sub_140001080(1, "), 1u) << P;
  const size_t Call = P.find("sub_140001080(1, ");
  const size_t Finally = P.find("} __finally {");
  ASSERT_NE(Finally, std::string::npos) << P;
  EXPECT_LT(Call, Finally) << P;
  EXPECT_NE(P.find("/* finally handler @ 0x140001080 */"), std::string::npos)
      << P;
}

TEST(SEHLocalUnwind, AGSCookieMasksTheFrameItsDataPlaces) {
  // The prologue stores the frame XORed with the cookie in the slot the GS
  // data names, and the epilogue XORs it with the frame again before the
  // check: the frame itself reaches no memory and no callee, so the
  // saved-frame slot still certifies and the return becomes its jump.
  const std::string Full = decompileHighC(makeCookieImage(CookieShape::Masked));
  const std::string P = parentText(Full);
  ASSERT_FALSE(P.empty()) << Full;
  EXPECT_EQ(P.find("_local_unwind"), std::string::npos) << P;
  EXPECT_EQ(P.find("sub_140001080("), std::string::npos) << P;
  const size_t Finally = P.find("} __finally {");
  ASSERT_NE(Finally, std::string::npos) << P;
  EXPECT_NE(P.find("if (AbnormalTermination())", Finally), std::string::npos)
      << P;
}

TEST(SEHLocalUnwind, AMaskedFrameNoGSDataPlacesKeepsTheCall) {
  // Without GS data, the masked frame lands in an ordinary slot, where any
  // reader could unmask it: the call keeps its runtime form.
  const std::string P =
      parentText(decompileHighC(makeCookieImage(CookieShape::Undeclared)));
  ASSERT_FALSE(P.empty());
  EXPECT_NE(P.find("_local_unwind"), std::string::npos) << P;
}

TEST(SEHLocalUnwind, AnUnmaskedFrameInTheCookieSlotKeepsTheCall) {
  // The GS data names the slot, but the prologue stores the frame there as
  // it is: the slot is written another way.
  const std::string P =
      parentText(decompileHighC(makeCookieImage(CookieShape::Unmasked)));
  ASSERT_FALSE(P.empty());
  EXPECT_NE(P.find("_local_unwind"), std::string::npos) << P;
}

TEST(SEHLocalUnwind, AnAuthenticatedSetjmpTakesTheFrame) {
  // The runtime's setjmp keeps the frame in the jump buffer, where only
  // longjmp reads it to unwind back here: the saved-frame slot certifies.
  const std::string P =
      parentText(decompileHighC(makeSetjmpImage(FrameTaker::Setjmp)));
  ASSERT_FALSE(P.empty());
  EXPECT_EQ(P.find("_local_unwind"), std::string::npos) << P;
}

TEST(SEHLocalUnwind, AFrameAFunctionOfTheImageReadsKeepsTheCall) {
  // The same frame handed to code of the image that reads it may reach the
  // saved-frame slot: the call keeps its runtime form.
  const std::string P =
      parentText(decompileHighC(makeSetjmpImage(FrameTaker::Reader)));
  ASSERT_FALSE(P.empty());
  EXPECT_NE(P.find("_local_unwind"), std::string::npos) << P;
}

TEST(SEHLocalUnwind, AFrameItsCalleeNeverObservesPassesNothing) {
  // The frame left in R8 for a function of the image whose register
  // summary proves it never observes R8 reaches nothing there.
  const std::string P =
      parentText(decompileHighC(makeSetjmpImage(FrameTaker::Ignorer)));
  ASSERT_FALSE(P.empty());
  EXPECT_EQ(P.find("_local_unwind"), std::string::npos) << P;
}

/// Where the parent and the handlers of makeFrameArrayImage find its array,
/// and the slot that saves its frame.
constexpr uint8_t FrameArrayAt = 0x20, SavedFrameAt = 0x30;

/// The Guarded shape with MSVC's saved-frame slot and an array in the frame.
/// The parent stores one byte at [rsp+Flag+\p From] before its `__try`, which
/// the termination handler \p Handler guards.
BinaryImage makeFrameArrayImage(llvm::ArrayRef<uint8_t> Handler,
                                uint8_t From = FrameArrayAt) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  Img.Base = 0x140000000;
  Img.Entry = Entry;
  Segment Text;
  Text.Name = ".text";
  Text.VA = Entry;
  Text.Size = 0x181;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0xcc);
  auto &D = Text.Data;
  // mov [rsp+0x10],rdx; push rbx; sub rsp,0x40; mov rbx,rdx;
  // mov [rsp+0x30],rsp; mov eax,ecx; mov byte [rsp+rax+From],1;
  // test ecx,ecx; jz work; mov rcx,[rsp+0x30]; lea rdx,[done];
  // call _local_unwind; nop | work: call foo; nop | mov dword [rbx],100 |
  // done: add rsp,0x40; pop rbx; ret
  place(D, 0x00,
        {0x48, 0x89, 0x54, 0x24, 0x10, 0x53, 0x48, 0x83, 0xec, 0x40, 0x48,
         0x89, 0xd3, 0x48, 0x89, 0x64, 0x24, 0x30, 0x89, 0xc8, 0xc6, 0x44,
         0x04, From, 0x01, 0x85, 0xc9, 0x74, 0x12, 0x48, 0x8b, 0x4c, 0x24,
         0x30, 0x48, 0x8d, 0x15, 0x12, 0,    0,    0,    0xe8, 0x52, 0x01,
         0,    0,    0x90, 0xe8, 0x2c, 0,    0,    0,    0x90, 0xc7, 0x03,
         0x64, 0,    0,    0,    0x48, 0x83, 0xc4, 0x40, 0x5b, 0xc3});
  // foo: ret
  D[0x60] = 0xc3;
  // set: mov byte [r8],1; ret
  place(D, 0x70, {0x41, 0xc6, 0x00, 0x01, 0xc3});
  std::copy(Handler.begin(), Handler.end(), D.begin() + (Funclet - Entry));
  // The local unwind import's stub.
  D[0x180] = 0xc3;
  Img.Segments.push_back(std::move(Text));
  Section Code;
  Code.Name = ".text";
  Code.VA = Entry;
  Code.Size = 0x181;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Img.Sections.push_back(std::move(Code));
  Img.Symbols.push_back(Symbol::makeFunc(Entry, 0x41));
  Img.Symbols.push_back(Symbol::makeFunc(Entry + 0x60, 1));
  Img.Symbols.push_back(Symbol::makeFunc(Entry + 0x70, 5));
  Img.Symbols.push_back(Symbol::makeFunc(Funclet, Handler.size()));
  Import LocalUnwind;
  LocalUnwind.Name = "_local_unwind";
  LocalUnwind.Module = "VCRUNTIME140.dll";
  Img.Imports.push_back(LocalUnwind);
  EXPECT_TRUE(Img.recordImportStub(LocalUnwindStub, 0));

  ExceptionFunction Parent;
  Parent.CodeRange = {Entry, Entry + 0x41};
  Parent.Encoding = ExceptionEncoding::X64UnwindV1;
  Parent.UnwindVersion = 1;
  Parent.UnwindFlags = 3;
  Parent.PrologueSize = 0x0a;
  Parent.Personality = ExceptionPersonality::CSpecificHandler;
  Parent.PersonalityVA = Entry + 0x170;
  Parent.UnwindOperations.push_back(
      unwindOp(UnwindOperationKind::AllocateSmall, 0x0a, 0x40));
  Parent.UnwindOperations.push_back(
      unwindOp(UnwindOperationKind::PushNonVolatile, 6, 0, 3));
  Parent.SEH.emplace();
  SEHScopeRecord Finally;
  Finally.GuardedRange = {Entry + 0x19, Entry + 0x35};
  Finally.Kind = SEHScopeKind::Finally;
  Finally.FilterOrFinallyVA = Funclet;
  Finally.HandlerVA = Funclet;
  Parent.SEH->Scopes.push_back(Finally);
  Img.ExceptionMetadata.Functions.push_back(std::move(Parent));

  ExceptionFunction Callback;
  Callback.CodeRange = {Funclet, Funclet + Handler.size()};
  Callback.Encoding = ExceptionEncoding::X64UnwindV1;
  Callback.UnwindVersion = 1;
  Callback.PrologueSize = 5;
  Callback.UnwindOperations.push_back(
      unwindOp(UnwindOperationKind::AllocateSmall, 5, 0x20));
  Callback.UnwindOperations.push_back(
      unwindOp(UnwindOperationKind::PushNonVolatile, 1, 0, 5));
  Img.ExceptionMetadata.Functions.push_back(std::move(Callback));
  Img.ExceptionMetadata.rebuildIndex();
  return Img;
}

/// `for (I = 0; I < 8; ++I) Array[I] ^= 9; *Counter = Array[1];`, whose store
/// indexes from [rbp+\p From].
std::vector<uint8_t> arrayHandler(uint8_t From = FrameArrayAt) {
  // push rbp; sub rsp,0x20; mov rbp,rdx; xor edx,edx; lea r8,[rbp+0x20] |
  // next: mov al,[r8]; xor al,9; mov [rbp+rdx+From],al; inc edx; inc r8;
  // cmp edx,8; jb next | movzx ecx,byte [rbp+0x21]; mov rax,[rbp+0x58];
  // mov [rax],ecx; add rsp,0x20; pop rbp; ret
  return {0x55, 0x48, 0x83, 0xec, 0x20, 0x48, 0x89, 0xd5, 0x31, 0xd2,
          0x4c, 0x8d, 0x45, 0x20, 0x41, 0x8a, 0x00, 0x34, 0x09, 0x88,
          0x44, 0x15, From, 0xff, 0xc2, 0x49, 0xff, 0xc0, 0x83, 0xfa,
          0x08, 0x72, 0xed, 0x0f, 0xb6, 0x4d, 0x21, 0x48, 0x8b, 0x45,
          0x58, 0x89, 0x08, 0x48, 0x83, 0xc4, 0x20, 0x5d, 0xc3};
}

/// A handler that calls set, which writes there, with
/// `&Frame[From + AbnormalTermination()]` in R8.
std::vector<uint8_t> elementHandler(uint8_t From) {
  // push rbp; sub rsp,0x20; mov rbp,rdx; movzx eax,cl;
  // lea r8,[rbp+rax+From]; call set; add rsp,0x20; pop rbp; ret
  return {0x55, 0x48, 0x83, 0xec, 0x20, 0x48, 0x89, 0xd5, 0x0f,
          0xb6, 0xc1, 0x4c, 0x8d, 0x44, 0x05, From, 0xe8, 0xdb,
          0xff, 0xff, 0xff, 0x48, 0x83, 0xc4, 0x20, 0x5d, 0xc3};
}

/// Whether both C views of \p Img print its local unwind as the jump it is.
testing::AssertionResult unwindsAsAJump(const BinaryImage &Img) {
  for (const bool LLVMC : {false, true}) {
    const std::string P =
        definitionOf(LLVMC ? decompileLLVMC(Img) : decompileHighC(Img), Entry);
    if (P.find("__try {") == std::string::npos ||
        P.find("_local_unwind(") != std::string::npos)
      return testing::AssertionFailure()
             << (LLVMC ? "LLVM C" : "HighC") << ":\n"
             << P;
  }
  return testing::AssertionSuccess();
}

/// Whether neither view does: HighC prints the runtime's call, and LLVM C the
/// call or no definition.
testing::AssertionResult unwindsAsACall(const BinaryImage &Img) {
  const std::string High = definitionOf(decompileHighC(Img), Entry);
  if (High.find("_local_unwind(") == std::string::npos)
    return testing::AssertionFailure() << "HighC:\n" << High;
  const std::string P = definitionOf(decompileLLVMC(Img), Entry);
  if (!P.empty() && P.find("_local_unwind(") == std::string::npos)
    return testing::AssertionFailure() << "LLVM C:\n" << P;
  return testing::AssertionSuccess();
}

TEST(SEHLocalUnwind, AnIndexIntoAFrameObjectStaysInThatObject) {
  // The kernel's deferred routines unscramble a key in an array of the frame
  // they unwind.  What indexes one object of the frame reaches no other, and
  // so not the slot that saves the frame.
  EXPECT_TRUE(unwindsAsAJump(makeFrameArrayImage(arrayHandler())));
  EXPECT_TRUE(
      unwindsAsAJump(makeFrameArrayImage(elementHandler(FrameArrayAt))));
}

TEST(SEHLocalUnwind, AnIndexFromTheFrameItselfMayReachItsSlot) {
  // Nothing tells which object a number on top of the frame's own address
  // reaches, and one on top of the slot's reaches the slot.
  for (const uint8_t From : {uint8_t(0), SavedFrameAt}) {
    SCOPED_TRACE(unsigned(From));
    EXPECT_TRUE(unwindsAsACall(makeFrameArrayImage(arrayHandler(), From)));
    EXPECT_TRUE(unwindsAsACall(makeFrameArrayImage(arrayHandler(From))));
    EXPECT_TRUE(unwindsAsACall(makeFrameArrayImage(elementHandler(From))));
  }
  // A number taken from an object's address leaves the object.
  // push rbp; sub rsp,0x20; mov rbp,rdx; movzx edx,cl; lea r8,[rbp+0x20];
  // sub r8,rdx; mov byte [r8],9; add rsp,0x20; pop rbp; ret
  const std::vector<uint8_t> Below = {0x55, 0x48, 0x83, 0xec, 0x20, 0x48, 0x89,
                                      0xd5, 0x0f, 0xb6, 0xd1, 0x4c, 0x8d, 0x45,
                                      0x20, 0x49, 0x29, 0xd0, 0x41, 0xc6, 0x00,
                                      0x09, 0x48, 0x83, 0xc4, 0x20, 0x5d, 0xc3};
  EXPECT_TRUE(unwindsAsACall(makeFrameArrayImage(Below)));
}

TEST(SEHLocalUnwind, AFrameLeftInARegisterIsNoArgumentOfALaterCall) {
  // `if (AbnormalTermination()) foo(); foo(); *Counter = 7;`: the second call
  // finds the frame the runtime passed in RDX on one path, and what the first
  // left there on the other.  The handler gave neither to it.
  // push rbp; sub rsp,0x20; mov rbp,rdx; test cl,cl; jz next; call foo |
  // next: call foo; mov rax,[rbp+0x58]; mov dword [rax],7; add rsp,0x20;
  // pop rbp; ret
  const std::vector<uint8_t> Leaves = {
      0x55, 0x48, 0x83, 0xec, 0x20, 0x48, 0x89, 0xd5, 0x84, 0xc9,
      0x74, 0x05, 0xe8, 0xcf, 0xff, 0xff, 0xff, 0xe8, 0xca, 0xff,
      0xff, 0xff, 0x48, 0x8b, 0x45, 0x58, 0xc7, 0x00, 0x07, 0,
      0,    0,    0x48, 0x83, 0xc4, 0x20, 0x5d, 0xc3};
  EXPECT_TRUE(unwindsAsAJump(makeFrameArrayImage(Leaves)));
  // The same with `mov rdx,rbp` before the first call, which passes the frame.
  const std::vector<uint8_t> Passes = {
      0x55, 0x48, 0x83, 0xec, 0x20, 0x48, 0x89, 0xd5, 0x84, 0xc9, 0x74,
      0x08, 0x48, 0x89, 0xea, 0xe8, 0xcc, 0xff, 0xff, 0xff, 0xe8, 0xc7,
      0xff, 0xff, 0xff, 0x48, 0x8b, 0x45, 0x58, 0xc7, 0x00, 0x07, 0,
      0,    0,    0x48, 0x83, 0xc4, 0x20, 0x5d, 0xc3};
  EXPECT_TRUE(unwindsAsACall(makeFrameArrayImage(Passes)));
}

/// The parent of makeFrameArrayImage that returns 5 past its `__try` and 7
/// where it leaves that itself. Its handler unwinds to the first `return`, on
/// every way out of it with \p Always and else only where `*Counter` is not
/// zero.
BinaryImage makeResumedImage(bool Always) {
  // push rbp; sub rsp,0x20; mov rbp,rdx; mov rax,[rbp+0x58];
  // cmp dword [rax],0; jz out (or nop); mov rcx,[rbp+0x30]; lea rdx,[done];
  // call _local_unwind; nop | out: add rsp,0x20; pop rbp; ret
  std::vector<uint8_t> Handler = {
      0x55, 0x48, 0x83, 0xec, 0x20, 0x48, 0x89, 0xd5, 0x48, 0x8b,
      0x45, 0x58, 0x83, 0x38, 0x00, 0x74, 0x11, 0x48, 0x8b, 0x4d,
      0x30, 0x48, 0x8d, 0x15, 0x9f, 0xff, 0xff, 0xff, 0xe8, 0xdf,
      0,    0,    0,    0x90, 0x48, 0x83, 0xc4, 0x20, 0x5d, 0xc3};
  if (Always)
    Handler[0x0f] = Handler[0x10] = 0x90;
  BinaryImage Img = makeFrameArrayImage(Handler);
  auto &D = Img.Segments.front().Data;
  // The parent's own unwind goes to `left`.
  D[0x25] = 0x18;
  // mov eax,5; nop | left: mov eax,7; add rsp,0x40; pop rbx; ret
  place(D, 0x35, {0xb8, 5, 0, 0, 0, 0x90});
  place(D, 0x41, {0xb8, 7, 0, 0, 0, 0x48, 0x83, 0xc4, 0x40, 0x5b, 0xc3});
  Img.Symbols.front().Size = 0x4c;
  Img.ExceptionMetadata.Functions.front().CodeRange.End = Entry + 0x4c;
  Img.ExceptionMetadata.rebuildIndex();
  return Img;
}

TEST(SEHLocalUnwind, AFinallyThatUnwindsToTheTargetLandsThereAsAJump) {
  // Only the parent's own exit names its epilogue in the Guarded shape, so the
  // exit owns it and no proof over the decoded CFG takes it as an independent
  // entry.  A `__finally` that returns too local-unwinds to the same epilogue
  // from the handler: its call becomes the jump, and names no entry either.
  for (const LocalUnwindShape Kind :
       {LocalUnwindShape::Guarded, LocalUnwindShape::ReturningFinally}) {
    llvm::LLVMContext Ctx;
    PipelineOptions Opts;
    Opts.EmitDumpOutput = false;
    const BinaryImage Img = makeLocalUnwindImage(Kind);
    auto Result = Pipeline().run(Img, Ctx, Opts);
    ASSERT_TRUE(Result.Success) << Result.Error;
    const auto Parent = llvm::find_if(
        Result.HighFuncs, [](const HighFunc &F) { return F.Entry == Entry; });
    ASSERT_NE(Parent, Result.HighFuncs.end());
    ASSERT_EQ(Parent->SEHLocalUnwindExits.size(), 1u);
    EXPECT_EQ(Parent->SEHLocalUnwindExits.front().Target, Entry + 0x2d);
    EXPECT_TRUE(Parent->SEHLocalUnwindExits.front().OwnsTarget);
  }
  const std::string P = parentText(
      decompileHighC(makeLocalUnwindImage(LocalUnwindShape::ReturningFinally)));
  ASSERT_FALSE(P.empty());
  EXPECT_EQ(P.find("_local_unwind"), std::string::npos) << P;
  const size_t Finally = P.find("} __finally {");
  ASSERT_NE(Finally, std::string::npos) << P;
  const bool Leaves = P.find("goto ", Finally) != std::string::npos ||
                      P.find("return", Finally) != std::string::npos;
  EXPECT_TRUE(Leaves) << P;
}

TEST(SEHLocalUnwind, TheImagesOwnRoutineUnwindsAsTheImportedOneDoes) {
  // ntdll, the kernel, the C runtimes and a program linked with the static
  // runtime each hold the routine, here without a name for it. Its call is the
  // same jump out of the try, in the parent and in a handler.
  for (const LocalUnwindShape Kind :
       {LocalUnwindShape::Guarded, LocalUnwindShape::NoCopy,
        LocalUnwindShape::ReadsAScratchRegister,
        LocalUnwindShape::ReturningFinally}) {
    const std::string Imported =
        parentText(decompileHighC(makeLocalUnwindImage(Kind)));
    ASSERT_FALSE(Imported.empty());
    for (const LocalUnwindRoutine Routine :
         {LocalUnwindRoutine::OwnThroughASlot,
          LocalUnwindRoutine::OwnBesideTheUnwinder}) {
      const BinaryImage Img = makeLocalUnwindImage(Kind, Routine);
      EXPECT_TRUE(isLowSEHLocalUnwindCallee(Img, LocalUnwindStub));
      const std::string Own = parentText(decompileHighC(Img));
      EXPECT_EQ(Own.find("sub_140001180("), std::string::npos) << Own;
      EXPECT_EQ(Own, Imported);
    }
  }
}

TEST(SEHLocalUnwind, AHandlerThatUnwindsGoesOnInItsParent) {
  // The routine never comes back to its call. It goes on in the frame the
  // call names, though, which is that of the handler's caller: the parent's
  // block does not end at its call of the handler.
  const BinaryImage Img =
      makeLocalUnwindImage(LocalUnwindShape::ReturningFinally);
  for (const va_t Routine : {LocalUnwindStub, Entry + 0x40}) {
    SCOPED_TRACE(Routine);
    const auto Calls = [](va_t At, va_t Target) {
      MedOp Call;
      Call.Opcode = NdOp::CALL;
      Call.addInput(MedVar::makeConst(Target, 8));
      MedBlock Block;
      Block.Id = 0;
      Block.StartAddr = At;
      Block.Ops.push_back(std::move(Call));
      MedFunc Func;
      Func.Entry = At;
      Func.Blocks.push_back(std::move(Block));
      return Func;
    };
    std::vector<MedFunc> Functions = {Calls(Funclet, Routine),
                                      Calls(Entry, Funclet)};
    Functions[0].Blocks[0].Ops[0].DoesNotReturn = true;
    MedOp Return;
    Return.Opcode = NdOp::RETURN;
    Functions[1].Blocks[0].Ops.push_back(Return);
    propagateInternalNoReturn(Functions, Arch::X64, {}, {}, &Img);
    const bool Ends = Routine != LocalUnwindStub;
    EXPECT_EQ(Functions[0].DoesNotReturn, Ends);
    EXPECT_EQ(Functions[1].Blocks[0].Ops[0].DoesNotReturn, Ends);
  }
}

/// `Kept = 5; __try { Result = foo(); } __finally { if (abnormal) goto Place; }
/// Kept = 9; Place: return Result * 100 + Kept;` with Kept in RBX. \p Twice
/// repeats the `__try` with 6 in Kept, under the same handler.
BinaryImage makeKeptRegisterImage(bool Twice) {
  // push rbp; sub rsp,0x20; mov rbp,rdx; mov rcx,rdx; lea rdx,[Place];
  // call _local_unwind; nop; add rsp,0x20; pop rbp; ret
  BinaryImage Img = makeFrameArrayImage(
      {0x55, 0x48, 0x83, 0xec, 0x20, 0x48, 0x89, 0xd5, 0x48, 0x89,
       0xd1, 0x48, 0x8d, 0x15, 0x83, 0xff, 0xff, 0xff, 0xe8, 0xe9,
       0,    0,    0,    0x90, 0x48, 0x83, 0xc4, 0x20, 0x5d, 0xc3});
  auto &D = Img.Segments.front().Data;
  std::fill(D.begin(), D.begin() + 0x41, 0xcc);
  // push rbx; sub rsp,0x40; mov ebx,5; call foo; nop
  place(D, 0x00,
        {0x53, 0x48, 0x83, 0xec, 0x40, 0xbb, 5, 0, 0, 0, 0xe8, 0x51, 0, 0, 0,
         0x90});
  size_t At = 0x10;
  if (Twice) {
    // mov ebx,6; call foo; nop
    place(D, At, {0xbb, 6, 0, 0, 0, 0xe8, 0x46, 0, 0, 0, 0x90});
    At += 11;
    D[0x8e] = 0x8e;
  }
  // mov ebx,9 | Place: imul eax,eax,100; add eax,ebx; add rsp,0x40; pop rbx;
  // ret
  place(D, At,
        {0xbb, 9, 0, 0, 0, 0x6b, 0xc0, 0x64, 0x01, 0xd8, 0x48, 0x83, 0xc4, 0x40,
         0x5b, 0xc3});
  At += 16;
  Img.Symbols.front().Size = At;
  // foo: mov eax,2; ret
  place(D, 0x60, {0xb8, 2, 0, 0, 0, 0xc3});
  Img.Symbols[1].Size = 6;
  ExceptionFunction &EH = Img.ExceptionMetadata.Functions.front();
  EH.CodeRange.End = Entry + At;
  EH.PrologueSize = EH.UnwindOperations[0].CodeOffset = 5;
  EH.UnwindOperations[1].CodeOffset = 1;
  EH.SEH->Scopes.front().GuardedRange = {Entry + 0x0a, Entry + 0x10};
  if (Twice) {
    EH.SEH->Scopes.push_back(EH.SEH->Scopes.front());
    EH.SEH->Scopes.back().GuardedRange = {Entry + 0x15, Entry + 0x1b};
  }
  Img.ExceptionMetadata.rebuildIndex();
  return Img;
}

/// What the copies of \p F take \p V from.
MedVar sourceIn(const MedFunc &F, MedVar V) {
  for (unsigned Step = 0; Step != 16 && V.Id >= 0; ++Step) {
    const MedOp *Copy = nullptr;
    for (const MedBlock &Block : F.Blocks)
      for (const MedOp &Op : Block.Ops)
        if (Op.Opcode == NdOp::COPY && Op.Output.Id == V.Id &&
            Op.Output.SSAVer == V.SSAVer)
          Copy = &Op;
    if (!Copy)
      break;
    V = Copy->Inputs[0];
  }
  return V;
}

/// The number \p V holds over the copies of \p F.
std::optional<uint64_t> numberIn(const MedFunc &F, const MedVar &V) {
  const MedVar Source = sourceIn(F, V);
  return Source.isConst() ? std::optional(Source.ConstVal) : std::nullopt;
}

// The runtime's way into the code a handler's local unwind resumes is one of
// its own beside the function's. It brings the null result the routine passes
// on and, in a register that calls preserve, what the scope the handler ended
// had in it. Where the scopes that lead there differ, no number is known.
TEST(SEHLocalUnwind, TheRuntimeBringsRegistersOfItsOwnWhereItResumes) {
  for (const bool Twice : {false, true}) {
    SCOPED_TRACE(Twice);
    llvm::LLVMContext Ctx;
    PipelineOptions Opts;
    Opts.EmitDumpOutput = false;
    auto Result = Pipeline().run(makeKeptRegisterImage(Twice), Ctx, Opts);
    ASSERT_TRUE(Result.Success) << Result.Error;
    const auto Parent = llvm::find_if(
        Result.MedFuncs, [](const MedFunc &F) { return F.Entry == Entry; });
    ASSERT_NE(Parent, Result.MedFuncs.end());
    const auto Place = llvm::find_if(Parent->Blocks, [&](const MedBlock &B) {
      return B.StartAddr == Entry + (Twice ? 0x20 : 0x15);
    });
    ASSERT_NE(Place, Parent->Blocks.end());
    ASSERT_EQ(Place->Preds.size(), 2u);
    std::map<uint64_t, MedVar> Own, Brought;
    for (const PhiNode &Phi : Place->Phis)
      for (const auto &[Pred, Arg] : Phi.Args)
        (Parent->Blocks.at(Pred).Role == MedBlockRole::HandlerResume
             ? Brought
             : Own)[Phi.Output.RegOff] = Arg;
    ASSERT_TRUE(Brought.count(x86reg::RAX));
    ASSERT_TRUE(Brought.count(x86reg::RBX));
    EXPECT_EQ(numberIn(*Parent, Brought[x86reg::RAX]), 0u);
    EXPECT_EQ(numberIn(*Parent, Own[x86reg::RBX]), 9u);
    if (Twice)
      EXPECT_EQ(sourceIn(*Parent, Brought[x86reg::RBX]).Kind,
                MedVar::Unspecified);
    else
      EXPECT_EQ(numberIn(*Parent, Brought[x86reg::RBX]), 5u);
  }
}

/// What each jump of LLVM C's \p Text by which the runtime resumes a function
/// leads to: the statements there, up to the first that leaves them.
std::vector<std::string> resumedBlocks(const std::string &Text) {
  std::vector<std::string> Blocks;
  const std::regex Back("if \\(__neverd_seh_resume[^)]*\\) goto (L_\\w+);");
  for (std::sregex_iterator It(Text.begin(), Text.end(), Back), End; It != End;
       ++It) {
    const size_t At = Text.find("\n" + (*It)[1].str() + ":\n");
    const size_t Leaves = std::min(Text.find("goto ", At), Text.size());
    Blocks.push_back(At == std::string::npos ? std::string()
                                             : Text.substr(At, Leaves - At));
  }
  return Blocks;
}

/// What HighC's \p Text runs in a `__finally` clause before it has the
/// runtime resume the function.
std::string resumingClause(const std::string &Text) {
  const size_t Resume = Text.find("__neverd_seh_resume = 1;");
  const size_t Clause = Text.rfind("} __finally {", Resume);
  return Resume == std::string::npos || Clause == std::string::npos
             ? std::string()
             : Text.substr(Clause, Resume - Clause);
}

// The handler enters at the stack adjustment, which disappears before the
// return is simplified. The parent assigns 5 before that entry. The handler
// supplies 0 to the same return without passing through the assignment.
TEST(SEHLocalUnwind, TheStrippedEpilogueStillJoinsBothResults) {
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  auto Result = Pipeline().run(makeResumedImage(/*Always=*/false), Ctx, Opts);
  ASSERT_TRUE(Result.Success) << Result.Error;
  const auto Parent = llvm::find_if(
      Result.HighFuncs, [](const HighFunc &F) { return F.Entry == Entry; });
  ASSERT_NE(Parent, Result.HighFuncs.end());
  const auto &Body = Parent->Body;
  const auto Exit = llvm::find_if(Body, [](const HighStmt &S) {
    return S.Kind == StmtKind::Return && S.Addr == Entry + 0x40;
  });
  ASSERT_NE(Exit, Body.end());
  ASSERT_TRUE(Exit->RetVal);
  std::map<va_t, uint64_t> Results;
  for (const HighStmt &S : Body)
    if (S.Kind == StmtKind::Assign && S.Dst && S.Val &&
        S.Dst->structuralEq(*Exit->RetVal) && S.Val->Kind == ExprKind::Const)
      Results[S.Addr] = S.Val->ConstVal;
  const va_t FromHandler = sehResumeEntry(Entry + 0x3b);
  ASSERT_TRUE(Results.count(FromHandler));
  EXPECT_EQ(Results.at(FromHandler), 0u);
  ASSERT_TRUE(Results.count(Entry + 0x35));
  EXPECT_EQ(Results.at(Entry + 0x35), 5u);
}

// The runtime goes on where a local unwind ends with a null result, whichever
// way printed C says that a handler resumes its parent: what the result
// register held is gone.
TEST(SEHLocalUnwind, AParentItsHandlerResumesFindsANullResult) {
  for (const bool Always : {false, true}) {
    SCOPED_TRACE(Always);
    const BinaryImage Img = makeResumedImage(Always);
    const std::string L = definitionOf(decompileLLVMC(Img), Entry);
    EXPECT_EQ(L.find("neverd.seh: not lowered"), std::string::npos) << L;
    EXPECT_EQ(L.find("__builtin_trap()"), std::string::npos) << L;
    const std::vector<std::string> Blocks = resumedBlocks(L);
    EXPECT_FALSE(Blocks.empty()) << L;
    for (const std::string &Block : Blocks) {
      EXPECT_NE(Block.find(" = 0;\n"), std::string::npos) << L;
      EXPECT_EQ(Block.find(" = 5;\n"), std::string::npos) << L;
    }
    EXPECT_EQ(L.find("resumes here */") != std::string::npos, Always) << L;
    EXPECT_NE(L.find(" = 5;\n"), std::string::npos) << L;
    EXPECT_NE(L.find(" = 7;\n"), std::string::npos) << L;

    const std::string H = definitionOf(decompileHighC(Img), Entry);
    EXPECT_EQ(H.find("__builtin_trap()"), std::string::npos) << H;
    std::smatch Set;
    const std::string Clause = resumingClause(H);
    ASSERT_TRUE(std::regex_search(Clause, Set, std::regex("(\\w+) = 0;\n")))
        << H;
    const size_t Normal = H.find(Set[1].str() + " = 5;\n");
    ASSERT_NE(Normal, std::string::npos) << H;
    EXPECT_LT(H.find(Clause), Normal) << H;
    EXPECT_NE(H.find("return " + Set[1].str() + ";\n", Normal),
              std::string::npos)
        << H;
  }
}

// So does a register calls preserve, with what the scope the handler ended had
// in it.  Two scopes that leave different numbers there leave none a reader
// may take.
TEST(SEHLocalUnwind, AParentItsHandlerResumesFindsItsRegisters) {
  for (const bool Twice : {false, true}) {
    SCOPED_TRACE(Twice);
    const BinaryImage Img = makeKeptRegisterImage(Twice);
    const std::string L = definitionOf(decompileLLVMC(Img), Entry);
    const std::string H = definitionOf(decompileHighC(Img), Entry);
    const std::vector<std::string> Blocks = resumedBlocks(L);
    EXPECT_FALSE(Blocks.empty()) << L;
    // The result is 0 * 100 + 5 there.
    for (const std::string &Block : Blocks)
      EXPECT_EQ(Block.find(" = 5;\n") != std::string::npos, !Twice) << L;
    const std::string Clause = resumingClause(H);
    EXPECT_NE(Clause.find(" = 0;\n"), std::string::npos) << H;
    EXPECT_EQ(Clause.find(" = 5;\n") != std::string::npos, !Twice) << H;
    for (const std::string *Text : {&L, &H})
      EXPECT_EQ(Text->find("__builtin_trap()") != std::string::npos, Twice)
          << *Text;
  }
}

// `__try { foo(); return 0; } __finally { return 0; }`, as the kernel's
// KiVerifyXcpt15 has it: one range that ends where the parent leaves it. The
// `__finally` jumps out all the same, for which a C compiler for Windows has
// no `goto`.
TEST(SEHLocalUnwind, AFinallyWhoseHandlerAlwaysResumesLeavesByATransfer) {
  BinaryImage Img = makeResumedImage(/*Always=*/true);
  // call foo; mov rcx,[rsp+0x30]; lea rdx,[done]; call _local_unwind; nops
  place(Img.Segments.front().Data, 0x19,
        {0xe8, 0x42, 0,    0,    0,    0x48, 0x8b, 0x4c, 0x24, 0x30,
         0x48, 0x8d, 0x15, 0x11, 0,    0,    0,    0xe8, 0x51, 0x01,
         0,    0,    0x90, 0x90, 0x90, 0x90, 0x90, 0x90});
  const std::string P = definitionOf(decompileLLVMC(Img), Entry);
  EXPECT_EQ(occurrences(P, "} __finally {"), 1u) << P;
  EXPECT_EQ(P.find("neverd.seh: not lowered"), std::string::npos) << P;
  const size_t Finally = P.find("} __finally {");
  const size_t Restore = P.find("__neverd_seh_restore(", Finally);
  const size_t Jump = P.find("resumes here */", Finally);
  ASSERT_NE(Restore, std::string::npos) << P;
  ASSERT_NE(Jump, std::string::npos) << P;
  EXPECT_LT(Restore, P.rfind("#else", Jump)) << P;
}

TEST(SEHLocalUnwind, OnlyTheRoutinesCodeMakesItTheImagesOwn) {
  using R = LocalUnwindRoutine;
  const auto Enters = [](R Routine, const auto &Change) {
    BinaryImage Img = makeLocalUnwindImage(LocalUnwindShape::Guarded, Routine);
    Change(Img, Img.Segments.front().Data);
    return isLowSEHLocalUnwindCallee(Img, LocalUnwindStub);
  };
  for (const R Routine : {R::OwnThroughASlot, R::OwnBesideTheUnwinder}) {
    EXPECT_TRUE(Enters(Routine, [](auto &, auto &) {}));
    // A return value or an exception record, or the arguments swapped.
    EXPECT_FALSE(Enters(Routine, [](auto &, auto &D) { D[0x190] = 0xc0; }));
    EXPECT_FALSE(Enters(Routine, [](auto &, auto &D) { D[0x193] = 0xc9; }));
    EXPECT_FALSE(Enters(Routine, [](auto &, auto &D) { D[0x198] = 0x30; }));
    // Another callee.
    EXPECT_FALSE(Enters(Routine, [](auto &, auto &D) { D[0x1a0] ^= 8; }));
    // A symbol of the name says nothing about the code it names.
    EXPECT_FALSE(Enters(Routine, [](auto &Img, auto &D) {
      D[0x190] = 0xc0;
      Img.Symbols.back().Name = "_local_unwind";
      Img.Symbols.back().Origin = NameOrigin::Stated;
    }));
  }
  // An unwinder of another name or from another module is not the system's.
  EXPECT_FALSE(Enters(R::OwnThroughASlot, [](auto &Img, auto &) {
    Img.Imports.back().Name = "RtlUnwindEx";
  }));
  EXPECT_FALSE(Enters(R::OwnThroughASlot, [](auto &Img, auto &) {
    Img.Imports.back().Module = "application.dll";
  }));
  EXPECT_FALSE(Enters(R::OwnBesideTheUnwinder, [](auto &Img, auto &) {
    Img.Exports.back().Name = "UnwindAll";
  }));

  // An import of the routine counts from the modules that export it alone.
  for (const auto &[Module, Known] :
       {std::pair{"ntoskrnl.exe", true}, std::pair{"NTDLL.DLL", true},
        std::pair{"api-ms-win-crt-private-l1-1-0.dll", true},
        std::pair{"application.dll", false}}) {
    BinaryImage Img = makeLocalUnwindImage(LocalUnwindShape::Guarded);
    Img.Imports.front().Module = Module;
    EXPECT_EQ(isLowSEHLocalUnwindCallee(Img, LocalUnwindStub), Known) << Module;
  }
}

constexpr va_t FilterCallback = Entry + 0x80;

/// An `__except` whose filter MSVC x64 compiles as a callback.
enum class FilterShape {
  /// `/O2`: reads the Counter whose pointer the parent homed, through its
  /// EstablisherFrame: `__except (*Counter)`.
  ReadsTheHomedArgument,
  /// `/O0` with an `int` argument the parent homes four bytes of, which the
  /// callback reads through its EstablisherFrame: `__except (q)`.
  ReadsTheHomedInt,
  /// The same with the protected range writing a byte of the home, so the
  /// callback no longer reads the argument there.
  RewritesTheHomedInt,
  /// Tests the exception code alone.
  TestsTheCode,
  /// Decides one constant.
  Constant,
  /// `/O0`: keeps the exception pointers, the code and the decision in
  /// temporaries of the parent's frame that nothing else touches.
  TemporariesInTheParentsFrame,
  /// The same, with the parent reading the decision's slot after the try.
  ParentReadsATemporary,
  /// Decides what a call returns, kept in that slot and read back from it.
  ACallsValueInATemporaryTheParentReads,
  /// The same through a temporary nothing else touches.
  ACallsValueInATemporary,
  /// The same with another call between the temporary's write and its read.
  ACallBetweenATemporaryAndItsRead,
  /// A call's value in a temporary, beside the frame the parent keeps in a
  /// word nothing reads, as MSVC does for `_local_unwind`.
  ACallsValueBesideAKeptFrame,
  /// The same, with the parent passing the kept frame on through memory.
  ACallsValueBesideAFrameThatLeaves,
  /// Hands the address of the homed Counter in its EstablisherFrame to a
  /// function that reads it: `__except (look(&Counter))`.
  HandsItsFrameOn,
};

BinaryImage makeFilterImage(FilterShape Kind) {
  const bool ParentReads =
      Kind == FilterShape::ParentReadsATemporary ||
      Kind == FilterShape::ACallsValueInATemporaryTheParentReads;
  const bool KeepsItsFrame =
      Kind == FilterShape::ACallsValueBesideAKeptFrame ||
      Kind == FilterShape::ACallsValueBesideAFrameThatLeaves;
  const bool Temporaries =
      ParentReads || KeepsItsFrame ||
      Kind == FilterShape::TemporariesInTheParentsFrame ||
      Kind == FilterShape::ACallsValueInATemporary ||
      Kind == FilterShape::ACallBetweenATemporaryAndItsRead;
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  Img.Base = 0x140000000;
  Img.Entry = Entry;
  Segment Text;
  Text.Name = ".text";
  Text.VA = Entry;
  Text.Size = 0xc0;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0xcc);
  auto &D = Text.Data;
  const uint8_t Allocation = Temporaries ? 0x30 : 0x20;
  // mov [rsp+0x10],rdx; push rbx; sub rsp,N; mov rbx,rdx; call foo; nop;
  // jmp done | handler: mov dword [rbx],99 | done:
  place(D, 0x00, {0x48,       0x89, 0x54, 0x24, 0x10, 0x53, 0x48, 0x83, 0xec,
                  Allocation, 0x48, 0x8b, 0xda, 0xe8, 0x2e, 0,    0,    0,
                  0x90,       0xeb, 0x06, 0xc7, 0x03, 0x63, 0,    0,    0});
  // An `int` homes edx alone: the same store with REX.W clear.
  if (Kind == FilterShape::ReadsTheHomedInt ||
      Kind == FilterShape::RewritesTheHomedInt)
    D[0] = 0x40;
  // mov byte [rsp+0x38],2 in place of the protected call.
  if (Kind == FilterShape::RewritesTheHomedInt)
    place(D, 0x0d, {0xc6, 0x44, 0x24, 0x38, 0x02});
  size_t Done = 0x1b;
  if (ParentReads) {
    // mov eax,[rsp+0x2c]; mov [rbx],eax: the decision's slot.
    place(D, Done, {0x8b, 0x44, 0x24, 0x2c, 0x89, 0x03});
    Done += 6;
  }
  if (KeepsItsFrame) {
    // mov [rsp+0x20],rsp: the frame the parent keeps.
    place(D, Done, {0x48, 0x89, 0x64, 0x24, 0x20});
    Done += 5;
  }
  if (Kind == FilterShape::ACallsValueBesideAFrameThatLeaves) {
    // mov rax,[rsp+0x20]; mov [rbx],rax
    place(D, Done, {0x48, 0x8b, 0x44, 0x24, 0x20, 0x48, 0x89, 0x03});
    Done += 8;
  }
  // add rsp,N; pop rbx; ret
  place(D, Done, {0x48, 0x83, 0xc4, Allocation, 0x5b, 0xc3});
  const va_t End = Entry + Done + 6;
  // foo: ret
  place(D, 0x40, {0xc3});
  // decide: mov eax,1; ret
  place(D, 0x48, {0xb8, 0x01, 0, 0, 0, 0xc3});
  size_t Length = 0;
  bool Leaf = false;
  switch (Kind) {
  case FilterShape::ReadsTheHomedArgument:
    // push rbp; sub rsp,0x20; mov rbp,rdx; mov rax,[rbp+0x38]; mov eax,[rax];
    // add rsp,0x20; pop rbp; ret
    place(D, 0x80,
          {0x40, 0x55, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b, 0xea, 0x48, 0x8b,
           0x45, 0x38, 0x8b, 0x00, 0x48, 0x83, 0xc4, 0x20, 0x5d, 0xc3});
    Length = 0x15;
    break;
  case FilterShape::ReadsTheHomedInt:
  case FilterShape::RewritesTheHomedInt:
    // push rbp; sub rsp,0x20; mov rbp,rdx; mov eax,[rbp+0x38]; nop x3;
    // add rsp,0x20; pop rbp; ret
    place(D, 0x80,
          {0x40, 0x55, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b, 0xea, 0x8b, 0x45,
           0x38, 0x90, 0x90, 0x90, 0x48, 0x83, 0xc4, 0x20, 0x5d, 0xc3});
    Length = 0x15;
    break;
  case FilterShape::TestsTheCode:
    // mov rax,[rcx]; cmp dword [rax],0xC0000005; sete al; movzx eax,al; ret
    place(D, 0x80,
          {0x48, 0x8b, 0x01, 0x81, 0x38, 0x05, 0, 0, 0xc0, 0x0f, 0x94, 0xc0,
           0x0f, 0xb6, 0xc0, 0xc3});
    Length = 0x10;
    Leaf = true;
    break;
  case FilterShape::Constant:
    // mov eax,1; ret
    place(D, 0x80, {0xb8, 0x01, 0, 0, 0, 0xc3});
    Length = 6;
    Leaf = true;
    break;
  case FilterShape::TemporariesInTheParentsFrame:
  case FilterShape::ParentReadsATemporary:
    // push rbp; sub rsp,0x20; mov rbp,rdx; mov [rbp+0x20],rcx;
    // mov rax,[rbp+0x20]; mov rax,[rax]; mov eax,[rax]; mov [rbp+0x28],eax;
    // cmp dword [rbp+0x28],0xC0000005; jne zero; mov dword [rbp+0x2c],1;
    // jmp out | zero: mov dword [rbp+0x2c],0 | out: mov eax,[rbp+0x2c];
    // add rsp,0x20; pop rbp; ret
    place(D, 0x80, {0x40, 0x55, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b, 0xea, 0x48,
                    0x89, 0x4d, 0x20, 0x48, 0x8b, 0x45, 0x20, 0x48, 0x8b, 0x00,
                    0x8b, 0x00, 0x89, 0x45, 0x28, 0x81, 0x7d, 0x28, 0x05, 0,
                    0,    0xc0, 0x75, 0x09, 0xc7, 0x45, 0x2c, 0x01, 0,    0,
                    0,    0xeb, 0x07, 0xc7, 0x45, 0x2c, 0,    0,    0,    0,
                    0x8b, 0x45, 0x2c, 0x48, 0x83, 0xc4, 0x20, 0x5d, 0xc3});
    Length = 0x3b;
    break;
  case FilterShape::ACallsValueInATemporaryTheParentReads:
  case FilterShape::ACallsValueInATemporary:
  case FilterShape::ACallsValueBesideAKeptFrame:
  case FilterShape::ACallsValueBesideAFrameThatLeaves:
    // push rbp; sub rsp,0x20; mov rbp,rdx; call decide; mov [rbp+0x2c],eax;
    // mov eax,[rbp+0x2c]; add rsp,0x20; pop rbp; ret
    place(D, 0x80, {0x40, 0x55, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b, 0xea,
                    0xe8, 0xba, 0xff, 0xff, 0xff, 0x89, 0x45, 0x2c, 0x8b,
                    0x45, 0x2c, 0x48, 0x83, 0xc4, 0x20, 0x5d, 0xc3});
    Length = 0x1a;
    break;
  case FilterShape::ACallBetweenATemporaryAndItsRead:
    // push rbp; sub rsp,0x20; mov rbp,rdx; call decide; mov [rbp+0x2c],eax;
    // call foo; mov eax,[rbp+0x2c]; add rsp,0x20; pop rbp; ret
    place(D, 0x80,
          {0x40, 0x55, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b, 0xea, 0xe8, 0xba,
           0xff, 0xff, 0xff, 0x89, 0x45, 0x2c, 0xe8, 0xaa, 0xff, 0xff, 0xff,
           0x8b, 0x45, 0x2c, 0x48, 0x83, 0xc4, 0x20, 0x5d, 0xc3});
    Length = 0x1f;
    break;
  case FilterShape::HandsItsFrameOn:
    // look: mov rax,[rcx]; mov eax,[rax]; ret
    place(D, 0x50, {0x48, 0x8b, 0x01, 0x8b, 0x00, 0xc3});
    // sub rsp,0x28; lea rcx,[rdx+0x38]; call look; add rsp,0x28; ret
    place(D, 0x80,
          {0x48, 0x83, 0xec, 0x28, 0x48, 0x8d, 0x4a, 0x38, 0xe8, 0xc3, 0xff,
           0xff, 0xff, 0x48, 0x83, 0xc4, 0x28, 0xc3});
    Length = 0x12;
    break;
  }
  Img.Segments.push_back(std::move(Text));
  Section Code;
  Code.Name = ".text";
  Code.VA = Entry;
  Code.Size = 0xc0;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Img.Sections.push_back(std::move(Code));
  Img.Symbols.push_back(Symbol::makeFunc(Entry, End - Entry));
  Img.Symbols.push_back(Symbol::makeFunc(Entry + 0x40, 1));
  Img.Symbols.push_back(Symbol::makeFunc(Entry + 0x48, 6));
  if (Kind == FilterShape::HandsItsFrameOn)
    Img.Symbols.push_back(Symbol::makeFunc(Entry + 0x50, 6));
  Img.Symbols.push_back(Symbol::makeFunc(FilterCallback, Length));

  ExceptionFunction Parent;
  Parent.CodeRange = {Entry, End};
  Parent.Encoding = ExceptionEncoding::X64UnwindV1;
  Parent.UnwindVersion = 1;
  Parent.UnwindFlags = 3;
  Parent.PrologueSize = 0x0a;
  Parent.Personality = ExceptionPersonality::CSpecificHandler;
  Parent.UnwindOperations.push_back(
      unwindOp(UnwindOperationKind::AllocateSmall, 0x0a, Allocation));
  Parent.UnwindOperations.push_back(
      unwindOp(UnwindOperationKind::PushNonVolatile, 6, 0, 3));
  Parent.SEH.emplace();
  SEHScopeRecord Except;
  Except.GuardedRange = {Entry + 0x0d, Entry + 0x13};
  Except.Kind = SEHScopeKind::Filter;
  Except.FilterOrFinallyVA = FilterCallback;
  Except.HandlerVA = Entry + 0x15;
  Except.ContinuationVA = Entry + 0x15;
  Parent.SEH->Scopes.push_back(Except);
  Img.ExceptionMetadata.Functions.push_back(std::move(Parent));
  if (!Leaf) {
    ExceptionFunction Callback;
    Callback.CodeRange = {FilterCallback, FilterCallback + Length};
    Callback.Encoding = ExceptionEncoding::X64UnwindV1;
    Callback.UnwindVersion = 1;
    if (Kind == FilterShape::HandsItsFrameOn) {
      Callback.PrologueSize = 4;
      Callback.UnwindOperations.push_back(
          unwindOp(UnwindOperationKind::AllocateSmall, 4, 0x28));
    } else {
      Callback.PrologueSize = 6;
      Callback.UnwindOperations.push_back(
          unwindOp(UnwindOperationKind::AllocateSmall, 6, 0x20));
      Callback.UnwindOperations.push_back(
          unwindOp(UnwindOperationKind::PushNonVolatile, 2, 0, 5));
    }
    Img.ExceptionMetadata.Functions.push_back(std::move(Callback));
  }
  Img.ExceptionMetadata.rebuildIndex();
  return Img;
}

/// \p Img with the personality routine LLVM C needs to lower its scopes.
BinaryImage withPersonality(BinaryImage Img) {
  Img.ExceptionMetadata.Functions.front().PersonalityVA = Entry + 0xb0;
  Img.ExceptionMetadata.rebuildIndex();
  return Img;
}

/// \p Img with a frame register in its unwind data that its prologue never
/// sets: the function has no establisher frame the proof can certify.
BinaryImage withUnknownFrame(BinaryImage Img) {
  ExceptionFunction &Parent = Img.ExceptionMetadata.Functions.front();
  Parent.FrameRegister = 5;
  Parent.UnwindOperations.insert(
      Parent.UnwindOperations.begin(),
      unwindOp(UnwindOperationKind::SetFramePointer, 0x0a));
  Img.ExceptionMetadata.rebuildIndex();
  return Img;
}

/// The expression of the parent's `__except`.
std::string exceptExpression(const std::string &P) {
  const std::string Open = "} __except (";
  const size_t At = P.find(Open);
  if (At == std::string::npos)
    return {};
  const size_t From = At + Open.size();
  const size_t To = P.find(") {\n", From);
  return To == std::string::npos ? std::string() : P.substr(From, To - From);
}

TEST(SEHTerminationFrame, AFilterCallbackTakesTheSameEstablisher) {
  // The dispatcher passes a filter the frame it passes a termination handler.
  const LowFunc Low =
      decodeParent(makeFilterImage(FilterShape::ReadsTheHomedArgument));
  EXPECT_EQ(terminationFrameError(Low, FilterCallback), "proved 40");
  EXPECT_EQ(collectLowSEHTerminationFrames(Low, Arch::X64),
            (std::map<va_t, uint64_t>{{FilterCallback, 0x28}}));
  EXPECT_EQ(collectLowSEHHomedArguments(Low, Arch::X64),
            (std::map<int64_t, SEHHomedArgument>{{0x10, {1, 8}}}));
}

TEST(SEHTerminationFrame, AnIntHomesFourBytesOfItsRegister) {
  // `mov dword [rsp+0x10],edx` homes the low four bytes of the argument.
  const LowFunc Low =
      decodeParent(makeFilterImage(FilterShape::ReadsTheHomedInt));
  EXPECT_EQ(collectLowSEHHomedArguments(Low, Arch::X64),
            (std::map<int64_t, SEHHomedArgument>{{0x10, {1, 4}}}));
}

TEST(SEHFilterValue, AFilterReadingTheHomedArgumentIsItsExpression) {
  // The callback reaches the Counter pointer the parent homed through its
  // EstablisherFrame: the expression reads the parent's argument.
  const std::string P = parentText(
      decompileHighC(makeFilterImage(FilterShape::ReadsTheHomedArgument)));
  const std::string E = exceptExpression(P);
  ASSERT_FALSE(E.empty()) << P;
  EXPECT_EQ(E.find("sub_"), std::string::npos) << P;
  EXPECT_EQ(E.find("GetExceptionInformation"), std::string::npos) << P;
  EXPECT_NE(E.find("arg1"), std::string::npos) << P;
  EXPECT_EQ(E.find("var_"), std::string::npos) << P;
}

TEST(SEHFilterValue, AFilterReadingAHomedIntIsItsExpression) {
  // The four bytes the parent homed are its argument's low bytes, which the
  // expression reads where the callback read the slot.
  const std::string P = parentText(
      decompileHighC(makeFilterImage(FilterShape::ReadsTheHomedInt)));
  const std::string E = exceptExpression(P);
  ASSERT_FALSE(E.empty()) << P;
  EXPECT_EQ(E.find("sub_"), std::string::npos) << P;
  EXPECT_EQ(E.find("GetExceptionInformation"), std::string::npos) << P;
  EXPECT_NE(E.find("arg1"), std::string::npos) << P;
  EXPECT_EQ(E.find("var_"), std::string::npos) << P;
}

TEST(SEHFilterValue, AHomeTheTryRewritesIsNotTheArgument) {
  // The protected range writes a byte of the home, so what the callback
  // reads there is no longer the argument the prologue saved.
  const LowFunc Low =
      decodeParent(makeFilterImage(FilterShape::RewritesTheHomedInt));
  EXPECT_TRUE(collectLowSEHHomedArguments(Low, Arch::X64).empty());
  const std::string P = parentText(
      decompileHighC(makeFilterImage(FilterShape::RewritesTheHomedInt)));
  const std::string E = exceptExpression(P);
  ASSERT_FALSE(E.empty()) << P;
  EXPECT_EQ(E.find("arg1"), std::string::npos) << P;
}

TEST(SEHFilterValue, AFilterTestingTheCodeSaysGetExceptionCode) {
  const std::string P =
      parentText(decompileHighC(makeFilterImage(FilterShape::TestsTheCode)));
  EXPECT_EQ(exceptExpression(P), "GetExceptionCode() == 0xC0000005") << P;
}

TEST(SEHFilterValue, AConstantFilterNamesItsDisposition) {
  const std::string P =
      parentText(decompileHighC(makeFilterImage(FilterShape::Constant)));
  EXPECT_EQ(exceptExpression(P), "EXCEPTION_EXECUTE_HANDLER") << P;
}

TEST(SEHFilterValue, TemporariesNothingElseTouchesGo) {
  // The /O0 callback keeps what it computes in its parent's frame; nothing of
  // the parent touches those words, so only the decision is left.
  const std::string P = parentText(decompileHighC(
      makeFilterImage(FilterShape::TemporariesInTheParentsFrame)));
  const std::string E = exceptExpression(P);
  ASSERT_FALSE(E.empty()) << P;
  EXPECT_NE(E.find("GetExceptionCode()"), std::string::npos) << P;
  EXPECT_NE(E.find("0xC0000005"), std::string::npos) << P;
  EXPECT_NE(E.find("EXCEPTION_EXECUTE_HANDLER"), std::string::npos) << P;
  EXPECT_NE(E.find("EXCEPTION_CONTINUE_SEARCH"), std::string::npos) << P;
  EXPECT_EQ(E.find(" = "), std::string::npos) << P;
  EXPECT_EQ(E.find("sub_"), std::string::npos) << P;
}

TEST(SEHFilterValue, ATemporaryTheParentReadsStays) {
  // The parent reads the decision's slot after the try: the callback's writes
  // to it stay in the expression, and only those.
  const std::string P = parentText(
      decompileHighC(makeFilterImage(FilterShape::ParentReadsATemporary)));
  const std::string E = exceptExpression(P);
  ASSERT_FALSE(E.empty()) << P;
  EXPECT_NE(E.find("GetExceptionCode()"), std::string::npos) << P;
  EXPECT_NE(E.find(" = 1"), std::string::npos) << P;
  EXPECT_NE(E.find(" = 0"), std::string::npos) << P;
  EXPECT_EQ(E.find("GetExceptionInformation"), std::string::npos) << P;
  EXPECT_EQ(E.find("sub_"), std::string::npos) << P;
}

TEST(SEHFilterValue, AWriteKeepsItsCallAndTheReadReadsTheSlot) {
  // The callback keeps what a call returned in the slot the parent reads,
  // then returns the slot: the call runs once, in the write.
  const std::string P = parentText(decompileHighC(
      makeFilterImage(FilterShape::ACallsValueInATemporaryTheParentReads)));
  const std::string E = exceptExpression(P);
  ASSERT_FALSE(E.empty()) << P;
  const size_t Call = E.find("sub_140001048()");
  ASSERT_NE(Call, std::string::npos) << P;
  EXPECT_EQ(E.find("sub_140001048()", Call + 1), std::string::npos) << P;
  EXPECT_NE(E.find(" = "), std::string::npos) << P;
}

TEST(SEHFilterValue, ATemporaryNothingElseTouchesCarriesTheCallOnce) {
  const std::string P = parentText(
      decompileHighC(makeFilterImage(FilterShape::ACallsValueInATemporary)));
  const std::string E = exceptExpression(P);
  ASSERT_FALSE(E.empty()) << P;
  const size_t Call = E.find("sub_140001048()");
  ASSERT_NE(Call, std::string::npos) << P;
  EXPECT_EQ(E.find("sub_140001048()", Call + 1), std::string::npos) << P;
  EXPECT_EQ(E.find(" = "), std::string::npos) << P;
  EXPECT_EQ(E.find("sub_140001080"), std::string::npos) << P;
}

TEST(SEHFilterValue, ACallBetweenATemporaryAndItsReadRunsInOrder) {
  // decide() runs before foo(): its value cannot wait in the temporary for
  // the read after foo(), so the callback keeps its call.
  const std::string P = parentText(decompileHighC(
      makeFilterImage(FilterShape::ACallBetweenATemporaryAndItsRead)));
  const std::string E = exceptExpression(P);
  ASSERT_FALSE(E.empty()) << P;
  const size_t Decide = E.find("sub_140001048()");
  const size_t Effect = E.find("sub_140001040()");
  if (Effect != std::string::npos) {
    ASSERT_NE(Decide, std::string::npos) << P;
    EXPECT_LT(Decide, Effect) << P;
  }
  EXPECT_NE(E.find("sub_140001080("), std::string::npos) << P;
}

TEST(SEHFilterValue, AFrameKeptInAWordNothingReadsLetsTheTemporaryGo) {
  // The address the parent keeps goes nowhere, so the callback's temporary
  // is its own and carries the call once.
  const std::string P = parentText(decompileHighC(
      makeFilterImage(FilterShape::ACallsValueBesideAKeptFrame)));
  const std::string E = exceptExpression(P);
  ASSERT_FALSE(E.empty()) << P;
  const size_t Call = E.find("sub_140001048()");
  ASSERT_NE(Call, std::string::npos) << P;
  EXPECT_EQ(E.find("sub_140001048()", Call + 1), std::string::npos) << P;
  EXPECT_EQ(E.find(" = "), std::string::npos) << P;
  EXPECT_EQ(E.find("sub_140001080"), std::string::npos) << P;
}

TEST(SEHFilterValue, AKeptFrameThatLeavesKeepsTheTemporary) {
  // The parent reads the kept frame back and stores it where anything may
  // reach the temporary through it: the write stays, and C cannot read the
  // temporary back, so the callback keeps its call.
  const std::string P = parentText(decompileHighC(
      makeFilterImage(FilterShape::ACallsValueBesideAFrameThatLeaves)));
  const std::string E = exceptExpression(P);
  ASSERT_FALSE(E.empty()) << P;
  EXPECT_NE(E.find("sub_140001080("), std::string::npos) << P;
}

// --- A function the processor enters ---

/// The handler of a processor exception: `push rbp; sub rsp,0x28;
/// movaps [rsp+0x10],xmm0; movaps xmm1,[rsp+0x10]; add rsp,0x28; pop rbp;
/// add rsp,8; iretq`, below a machine frame with or without an error code.
BinaryImage makeExceptionEntryImage(bool ErrorCode) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  Img.Base = 0x140000000;
  Img.Entry = Entry;
  Segment Text;
  Text.Name = ".text";
  Text.VA = Entry;
  Text.Size = 0x40;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0xcc);
  place(Text.Data, 0x00, {0x55, 0x48, 0x83, 0xec, 0x28, 0x0f, 0x29, 0x44, 0x24,
                          0x10, 0x0f, 0x28, 0x4c, 0x24, 0x10, 0x48, 0x83, 0xc4,
                          0x28, 0x5d, 0x48, 0x83, 0xc4, 0x08, 0x48, 0xcf});
  Img.Segments.push_back(std::move(Text));
  Section Code;
  Code.Name = ".text";
  Code.VA = Entry;
  Code.Size = 0x40;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Img.Sections.push_back(std::move(Code));
  Img.Symbols.push_back(Symbol::makeFunc(Entry, 0x1a));
  ExceptionFunction Handler;
  Handler.CodeRange = {Entry, Entry + 0x1a};
  Handler.Encoding = ExceptionEncoding::X64UnwindV1;
  Handler.UnwindVersion = 1;
  Handler.PrologueSize = 5;
  Handler.UnwindOperations.push_back(
      unwindOp(UnwindOperationKind::AllocateSmall, 5, 0x28));
  Handler.UnwindOperations.push_back(
      unwindOp(UnwindOperationKind::PushNonVolatile, 1, 0, 5));
  UnwindOperation Machine = unwindOp(UnwindOperationKind::PushMachineFrame, 0);
  Machine.OpInfo = ErrorCode;
  Handler.UnwindOperations.push_back(Machine);
  Img.ExceptionMetadata.Functions.push_back(std::move(Handler));
  Img.ExceptionMetadata.rebuildIndex();
  return Img;
}

TEST(ExceptionEntry, AnErrorCodeLeavesTheStackAligned) {
  // Below the error code the stack pointer is 16-byte aligned, so the vector
  // save 0x20 bytes under it after `push rbp; sub rsp,0x28` is aligned too:
  // neither view may stop there.  The same code entered without the code
  // really is misaligned, as it would be behind a call.
  for (const bool ErrorCode : {true, false}) {
    SCOPED_TRACE(ErrorCode ? "error code" : "no error code");
    const BinaryImage Img = makeExceptionEntryImage(ErrorCode);
    const std::string High = parentText(decompileHighC(Img));
    ASSERT_FALSE(High.empty());
    EXPECT_EQ(occurrences(High, "& 15) != 0)"), ErrorCode ? 0u : 2u) << High;
    EXPECT_NE(High.find("neverd_interrupt_return("), std::string::npos) << High;
    const std::string LLVM = definitionOf(decompileLLVMC(Img), Entry);
    ASSERT_FALSE(LLVM.empty());
    EXPECT_EQ(LLVM.find("neverd_interrupt_return(") != std::string::npos,
              ErrorCode)
        << LLVM;
    EXPECT_EQ(LLVM.find("__builtin_trap()") != std::string::npos, !ErrorCode)
        << LLVM;
  }
  // The handler returns to what the processor pushed above the error code,
  // which it reads where the stack holds it. None of it is a parameter.
  const std::string High =
      parentText(decompileHighC(makeExceptionEntryImage(true)));
  EXPECT_NE(High.find("neverd_interrupt_return(var_8, "
                      "(int64_t)(uint16_t)var_10, var_18, var_20, "
                      "(int64_t)(uint16_t)var_28);"),
            std::string::npos)
      << High;
  for (const char *Word : {"8", "10", "18", "20", "28"})
    EXPECT_NE(High.find(std::string("    var_") + Word + " = *(uint64_t *)"),
              std::string::npos)
        << Word << High;
}

// --- What the processor pushed below that function ---

enum class EntryFrameShape {
  /// Reads CS, SS and RSP, sets the carry in RFLAGS and steps RIP over two
  /// bytes: every word of the frame, two of them written.
  Plain,
  /// The same above an error code, which it stores on the interrupted stack.
  ErrorCode,
  /// Steps RIP first, as `int 29h`'s handler steps it back, so the record
  /// declares the frame after that instruction.
  StepsFirst,
  /// Hands the frame's address to a routine that does what Plain does.
  HandsOn,
  /// Hands it to a routine it does not come back from.
  HandsOnForGood,
  /// Hands on the frame with the two words a stub pushed below it before it
  /// jumped here, which the record declares with the frame.
  HandsOnAStubsWords,
  /// Goes back to the interrupted stack and stores through RCX there.
  LeavesTheStack,
  /// Stores the interrupted address through RCX and returns there.
  ReadsTheAddress,
  /// Pushes a frame of its own, as a system service stub does, and reads a
  /// home slot its caller left unset.
  BuildsItsOwn,
};

constexpr va_t FrameRoutine = Entry + 0x40;

BinaryImage makeEntryFrameImage(EntryFrameShape Kind) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  Img.Base = 0x140000000;
  Img.Entry = Entry;
  Segment Text;
  Text.Name = ".text";
  Text.VA = Entry;
  Text.Size = 0x80;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0xcc);
  uint32_t Size = 0;
  uint8_t Allocated = 4, Declared = 0;
  switch (Kind) {
  case EntryFrameShape::Plain:
    Size = 0x2f;
    place(Text.Data, 0x00,
          {0x48, 0x83, 0xec, 0x28,       // sub rsp, 28h
           0x0f, 0xb7, 0x44, 0x24, 0x30, // movzx eax, word [rsp+30h]
           0x83, 0xe0, 0x03,             // and eax, 3
           0x83, 0xf8, 0x03,             // cmp eax, 3
           0x75, 0x05,                   // jne ring0
           0x83, 0x4c, 0x24, 0x38, 0x01, // or dword [rsp+38h], 1
           0x0f, 0xb7, 0x4c, 0x24, 0x48, // ring0: movzx ecx, word [rsp+48h]
           0x48, 0x8b, 0x54, 0x24, 0x40, // mov rdx, [rsp+40h]
           0x48, 0x89, 0x0a,             // mov [rdx], rcx
           0x48, 0x83, 0x44, 0x24, 0x28, 0x02, // add qword [rsp+28h], 2
           0x48, 0x83, 0xc4, 0x28,             // add rsp, 28h
           0x48, 0xcf});                       // iretq
    break;
  case EntryFrameShape::ErrorCode:
    Size = 0x38;
    place(Text.Data, 0x00,
          {0x48, 0x83, 0xec, 0x28,       // sub rsp, 28h
           0x0f, 0xb7, 0x44, 0x24, 0x38, // movzx eax, word [rsp+38h]
           0x83, 0xe0, 0x03,             // and eax, 3
           0x83, 0xf8, 0x03,             // cmp eax, 3
           0x75, 0x05,                   // jne ring0
           0x83, 0x4c, 0x24, 0x40, 0x01, // or dword [rsp+40h], 1
           0x0f, 0xb7, 0x4c, 0x24, 0x50, // ring0: movzx ecx, word [rsp+50h]
           0x48, 0x8b, 0x54, 0x24, 0x48, // mov rdx, [rsp+48h]
           0x48, 0x89, 0x0a,             // mov [rdx], rcx
           0x48, 0x8b, 0x4c, 0x24, 0x28, // mov rcx, [rsp+28h]
           0x48, 0x89, 0x4a, 0x08,       // mov [rdx+8], rcx
           0x48, 0x83, 0x44, 0x24, 0x30, 0x02, // add qword [rsp+30h], 2
           0x48, 0x83, 0xc4, 0x30,             // add rsp, 30h
           0x48, 0xcf});                       // iretq
    break;
  case EntryFrameShape::StepsFirst:
    Size = 0x2e;
    Declared = 5;
    Allocated = 9;
    place(Text.Data, 0x00,
          {0x48, 0x83, 0x04, 0x24, 0x02, // add qword [rsp], 2
           0x48, 0x83, 0xec, 0x28,       // sub rsp, 28h
           0x0f, 0xb7, 0x44, 0x24, 0x30, // movzx eax, word [rsp+30h]
           0x83, 0xe0, 0x03,             // and eax, 3
           0x83, 0xf8, 0x03,             // cmp eax, 3
           0x75, 0x05,                   // jne ring0
           0x83, 0x4c, 0x24, 0x38, 0x01, // or dword [rsp+38h], 1
           0x0f, 0xb7, 0x4c, 0x24, 0x48, // ring0: movzx ecx, word [rsp+48h]
           0x48, 0x8b, 0x54, 0x24, 0x40, // mov rdx, [rsp+40h]
           0x48, 0x89, 0x0a,             // mov [rdx], rcx
           0x48, 0x83, 0xc4, 0x28,       // add rsp, 28h
           0x48, 0xcf});                 // iretq
    break;
  case EntryFrameShape::HandsOn:
    Size = 0x14;
    place(Text.Data, 0x00, {0x48, 0x83, 0xec, 0x28,       // sub rsp, 28h
                            0x48, 0x8d, 0x4c, 0x24, 0x28, // lea rcx, [rsp+28h]
                            0xe8, 0x32, 0x00, 0x00, 0x00, // call FrameRoutine
                            0x48, 0x83, 0xc4, 0x28,       // add rsp, 28h
                            0x48, 0xcf});                 // iretq
    place(Text.Data, FrameRoutine - Entry,
          {0x0f, 0xb7, 0x41, 0x08, // movzx eax, word [rcx+8]
           0x83, 0xe0, 0x03,       // and eax, 3
           0x83, 0xf8, 0x03,       // cmp eax, 3
           0x75, 0x04,             // jne ring0
           0x83, 0x49, 0x10, 0x01, // or dword [rcx+10h], 1
           0x0f, 0xb7, 0x41, 0x20, // ring0: movzx eax, word [rcx+20h]
           0x48, 0x8b, 0x51, 0x18, // mov rdx, [rcx+18h]
           0x48, 0x89, 0x02,       // mov [rdx], rax
           0x48, 0x83, 0x01, 0x02, // add qword [rcx], 2
           0xc3});                 // ret
    break;
  case EntryFrameShape::HandsOnForGood:
    Size = 0x10;
    place(Text.Data, 0x00,
          {0x48, 0x83, 0xec, 0x28,       // sub rsp, 28h
           0x48, 0x8d, 0x4c, 0x24, 0x28, // lea rcx, [rsp+28h]
           0xe8, 0x32, 0x00, 0x00, 0x00, // call FrameRoutine
           0x0f, 0x0b});                 // ud2
    place(Text.Data, FrameRoutine - Entry,
          {0x48, 0x8b, 0x41, 0x20, // mov rax, [rcx+20h]
           0x48, 0x8b, 0x51, 0x18, // mov rdx, [rcx+18h]
           0x48, 0x89, 0x02,       // mov [rdx], rax
           0xc3});                 // ret
    break;
  case EntryFrameShape::HandsOnAStubsWords:
    Size = 0x14;
    place(Text.Data, 0x00, {0x48, 0x83, 0xec, 0x28,       // sub rsp, 28h
                            0x48, 0x8d, 0x4c, 0x24, 0x28, // lea rcx, [rsp+28h]
                            0xe8, 0x32, 0x00, 0x00, 0x00, // call FrameRoutine
                            0x48, 0x83, 0xc4, 0x38,       // add rsp, 38h
                            0x48, 0xcf});                 // iretq
    place(Text.Data, FrameRoutine - Entry,
          {0x0f, 0xb7, 0x41, 0x18,       // movzx eax, word [rcx+18h]
           0x83, 0xe0, 0x03,             // and eax, 3
           0x83, 0xf8, 0x03,             // cmp eax, 3
           0x75, 0x04,                   // jne ring0
           0x83, 0x49, 0x20, 0x01,       // or dword [rcx+20h], 1
           0x0f, 0xb7, 0x41, 0x30,       // ring0: movzx eax, word [rcx+30h]
           0x48, 0x8b, 0x51, 0x28,       // mov rdx, [rcx+28h]
           0x48, 0x89, 0x02,             // mov [rdx], rax
           0x48, 0x8b, 0x41, 0x08,       // mov rax, [rcx+8]
           0x48, 0x89, 0x42, 0x08,       // mov [rdx+8], rax
           0x48, 0x83, 0x41, 0x10, 0x02, // add qword [rcx+10h], 2
           0xc3});                       // ret
    break;
  case EntryFrameShape::LeavesTheStack:
    Size = 0x0c;
    Allocated = 0;
    place(Text.Data, 0x00,
          {0x48, 0x8b, 0x64, 0x24, 0x18,       // mov rsp, [rsp+18h]
           0xc7, 0x01, 0x01, 0x00, 0x00, 0x00, // mov [rcx], 1
           0xc3});                             // ret
    break;
  case EntryFrameShape::ReadsTheAddress:
    Size = 0x09;
    Allocated = 0;
    place(Text.Data, 0x00,
          {0x48, 0x8b, 0x04, 0x24, // mov rax, [rsp]
           0x48, 0x89, 0x01,       // mov [rcx], rax
           0x48, 0xcf});           // iretq
    break;
  case EntryFrameShape::BuildsItsOwn:
    Allocated = 0;
    Size = 0x19;
    Declared = 0x0c;
    place(Text.Data, 0x00, {0x48, 0x89, 0xe0,             // mov rax, rsp
                            0x48, 0x83, 0xec, 0x10,       // sub rsp, 10h
                            0x50,                         // push rax
                            0x9c,                         // pushfq
                            0x6a, 0x10,                   // push 10h
                            0x51,                         // push rcx
                            0x48, 0x8b, 0x54, 0x24, 0x38, // mov rdx, [rsp+38h]
                            0x48, 0x89, 0x11,             // mov [rcx], rdx
                            0x48, 0x83, 0xc4, 0x30,       // add rsp, 30h
                            0xc3});                       // ret
    break;
  }
  Img.Segments.push_back(std::move(Text));
  Section Code;
  Code.Name = ".text";
  Code.VA = Entry;
  Code.Size = 0x80;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Img.Sections.push_back(std::move(Code));
  Img.Symbols.push_back(Symbol::makeFunc(Entry, Size));
  if (Kind == EntryFrameShape::HandsOn)
    Img.Symbols.push_back(Symbol::makeFunc(FrameRoutine, 0x20));
  if (Kind == EntryFrameShape::HandsOnForGood)
    Img.Symbols.push_back(Symbol::makeFunc(FrameRoutine, 0x0c));
  if (Kind == EntryFrameShape::HandsOnAStubsWords)
    Img.Symbols.push_back(Symbol::makeFunc(FrameRoutine, 0x29));
  ExceptionFunction Handler;
  Handler.CodeRange = {Entry, Entry + Size};
  Handler.Encoding = ExceptionEncoding::X64UnwindV1;
  Handler.UnwindVersion = 1;
  Handler.PrologueSize = std::max(Allocated, Declared);
  if (Allocated)
    Handler.UnwindOperations.push_back(
        unwindOp(UnwindOperationKind::AllocateSmall, Allocated, 0x28));
  if (Kind == EntryFrameShape::HandsOnAStubsWords)
    Handler.UnwindOperations.push_back(
        unwindOp(UnwindOperationKind::AllocateSmall, 0, 0x10));
  UnwindOperation Machine =
      unwindOp(UnwindOperationKind::PushMachineFrame, Declared);
  Machine.OpInfo = Kind == EntryFrameShape::ErrorCode;
  Handler.UnwindOperations.push_back(Machine);
  Img.ExceptionMetadata.Functions.push_back(std::move(Handler));
  Img.ExceptionMetadata.rebuildIndex();
  return Img;
}

/// Interrupts itself as the processor does and enters the handler at the C
/// function `sub_140001000`: the frame holds this code's own selectors, flags
/// with the carry clear, and a stack with two words for the handler to fill.
/// The handler returns past the `ud2` it interrupts, with the carry set.
constexpr const char *InterruptDriver = R"(
__attribute__((naked, noreturn)) void
neverd_interrupt_return(uint64_t Ip, uint64_t Cs, uint64_t Flags, uint64_t Sp,
                        uint64_t Ss) {
  __asm__("pushq %r8\n\tpushq %rcx\n\tpushq %rdx\n\tpushq %rsi\n\t"
          "pushq %rdi\n\tiretq");
}
__attribute__((naked, noinline)) static uint64_t interrupted(uint64_t *Seen) {
  __asm__("pushq %rbx\n\tpushq %rbp\n\tpushq %r12\n\tpushq %r13\n\t"
          "pushq %r14\n\tpushq %r15\n\tpushq %rdi\n\tpushq $0\n\tpushq $0\n\t"
          "movq %rsp, %rax\n\tandq $-16, %rsp\n\t"
          ERROR_ALIGN
          "movl %ss, %ecx\n\tpushq %rcx\n\tpushq %rax\n\tclc\n\tpushfq\n\t"
          "movl %cs, %ecx\n\tpushq %rcx\n\tleaq 1f(%rip), %rcx\n\tpushq %rcx\n\t"
          ERROR_PUSH
          "jmp sub_140001000\n"
          "1:\tud2\n\t"
          "setc %al\n\tmovzbl %al, %eax\n\tpopq %rcx\n\tpopq %rdx\n\t"
          "popq %rdi\n\tmovq %rcx, (%rdi)\n\tmovq %rdx, 8(%rdi)\n\t"
          "popq %r15\n\tpopq %r14\n\tpopq %r13\n\tpopq %r12\n\tpopq %rbp\n\t"
          "popq %rbx\n\tretq");
}
int main(void) {
  uint64_t Seen[2] = {0, 0};
  uint32_t Selector;
  if (interrupted(Seen) != 1)
    return 1;
  __asm__("movl %%ss, %0" : "=r"(Selector));
  if (Seen[0] != Selector)
    return 2;
  return Seen[1] == ERROR_CODE ? 0 : 3;
}
)";

TEST(ExceptionEntry, TheProcessorsWordsAreReadFromTheStack) {
  // Where a call leaves its return address and the home slots of four
  // registers, which the callee may use as it likes, the processor pushed RIP,
  // CS, RFLAGS, RSP and SS.  Both views printed the last four as variables
  // nothing sets; the LLVM route folded the tests of them away.
  for (const EntryFrameShape Kind :
       {EntryFrameShape::Plain, EntryFrameShape::ErrorCode,
        EntryFrameShape::StepsFirst, EntryFrameShape::HandsOn,
        EntryFrameShape::HandsOnAStubsWords}) {
    SCOPED_TRACE(static_cast<int>(Kind));
    const BinaryImage Img = makeEntryFrameImage(Kind);
    for (const bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      const std::string Source =
          LLVM ? decompileLLVMC(Img) : decompileHighC(Img);
      const std::string Text = definitionOf(Source, Entry);
      ASSERT_FALSE(Text.empty()) << Source;
      EXPECT_NE(Text.find("llvm.addressofreturnaddress"), std::string::npos)
          << Text;
      // Win64 passes a fifth argument where SS stands above an error code.
      EXPECT_EQ(Text.substr(0, Text.find('\n')).find("arg4"), std::string::npos)
          << Text;
      EXPECT_NE(Text.find("neverd_interrupt_return("), std::string::npos)
          << Text;
#if defined(__linux__) && defined(__x86_64__)
      const bool ErrorCode = Kind == EntryFrameShape::ErrorCode;
      const bool Stub = Kind == EntryFrameShape::HandsOnAStubsWords;
      const std::string Defines =
          std::string("#define ERROR_ALIGN \"") +
          (ErrorCode ? "subq $8, %rsp\\n\\t" : "") +
          "\"\n#define ERROR_PUSH \"" +
          (ErrorCode || Stub ? "pushq $0x1234\\n\\t" : "") +
          (Stub ? "pushq $0x5678\\n\\t" : "") + "\"\n#define ERROR_CODE " +
          (ErrorCode || Stub ? "0x1234" : "0") + "\n";
      source_call_execution_test::compileAndRun(Source + Defines +
                                                InterruptDriver);
#endif
    }
  }
}

TEST(ExceptionEntry, ARecordReadWithAlignedAccessesIsWhatTheStackHolds) {
  // The kernel's processor startup stub begins `mov rdi, rsp` and reads the
  // block it was entered on with movaps.  Behind a call each of those would
  // fault, and both views stopped at the first; the words a call would leave
  // unset are the block's.
  BinaryImage Img = makeExceptionEntryImage(false);
  place(Img.Segments[0].Data, 0x00,
        {0x48, 0x89, 0xe7,       // mov rdi, rsp
         0x0f, 0x28, 0x47, 0x40, // movaps xmm0, [rdi+40h]
         0x48, 0x8b, 0x4f, 0x08, // mov rcx, [rdi+8]
         0x0f, 0x11, 0x01,       // movups [rcx], xmm0
         0x0f, 0x0b,             // ud2
         0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc});
  Img.ExceptionMetadata.Functions[0].UnwindOperations.clear();
  Img.ExceptionMetadata.Functions[0].PrologueSize = 0;
  Img.ExceptionMetadata.rebuildIndex();
  for (const std::string &Source : {decompileHighC(Img), decompileLLVMC(Img)}) {
    const std::string Text = definitionOf(Source, Entry);
    ASSERT_FALSE(Text.empty()) << Source;
    EXPECT_EQ(Text.find("& 15) != 0)"), std::string::npos) << Text;
    EXPECT_NE(Text.find("llvm.addressofreturnaddress"), std::string::npos)
        << Text;
    EXPECT_LE(occurrences(Text, "__builtin_trap()"), 1u) << Text;
  }
}

TEST(ExceptionEntry, ARoutineHandedTheFrameFindsAllOfIt) {
  // The handler reads none of the words itself, so only the address it hands
  // on says that its frame holds them.
  const BinaryImage Img = makeEntryFrameImage(EntryFrameShape::HandsOnForGood);
  const std::string High = definitionOf(decompileHighC(Img), Entry);
  for (const char *Word : {"0", "8", "10", "18", "20"})
    EXPECT_NE(High.find(std::string("stack_storage.var_") + Word +
                        " = *(uint64_t *)"),
              std::string::npos)
        << Word << High;
  const std::string LLVM = definitionOf(decompileLLVMC(Img), Entry);
  EXPECT_NE(LLVM.find("llvm.addressofreturnaddress"), std::string::npos)
      << LLVM;
}

TEST(ExceptionEntry, WhatAStubLaidOutIsCopiedWhole) {
  // Two pushes of a stub and the machine frame, 38h bytes in all, reach the
  // routine: one copy says so better than a statement for each word.
  const BinaryImage Img =
      makeEntryFrameImage(EntryFrameShape::HandsOnAStubsWords);
  const std::string High = definitionOf(decompileHighC(Img), Entry);
  EXPECT_EQ(occurrences(High, "__neverd_entry_sp()"), 1u) << High;
  EXPECT_NE(High.find("__builtin_memcpy("), std::string::npos) << High;
  EXPECT_NE(High.find("(uint64_t)0x38);"), std::string::npos) << High;
  const std::string LLVM = definitionOf(decompileLLVMC(Img), Entry);
  EXPECT_EQ(occurrences(LLVM, "memcpy("), 1u) << LLVM;
}

TEST(ExceptionEntry, AWordNothingPrintedReadsNamesNoStack) {
  // `mov rsp, [rsp+18h]` goes back to the interrupted stack. No C statement
  // reads the stack pointer after it, so none needs the word either.
  const BinaryImage Img = makeEntryFrameImage(EntryFrameShape::LeavesTheStack);
  const std::string High = definitionOf(decompileHighC(Img), Entry);
  EXPECT_NE(High.find("*(uint32_t *)arg0 = 1;"), std::string::npos) << High;
  EXPECT_EQ(High.find("entry_sp"), std::string::npos) << High;
  EXPECT_EQ(High.find("noinline"), std::string::npos) << High;
}

TEST(ExceptionEntry, TheInterruptedAddressHasANameOfItsOwn) {
  // Nothing changes the word a call would leave as the return address, so C's
  // name for that serves both reads of it, and the frame holds no copy.
  const BinaryImage Img = makeEntryFrameImage(EntryFrameShape::ReadsTheAddress);
  for (const std::string &Source : {decompileHighC(Img), decompileLLVMC(Img)}) {
    const std::string Text = definitionOf(Source, Entry);
    ASSERT_FALSE(Text.empty()) << Source;
    EXPECT_NE(Text.find("__builtin_return_address(0)"), std::string::npos)
        << Text;
    EXPECT_EQ(Text.find("var_0"), std::string::npos) << Text;
  }
}

TEST(ExceptionEntry, NoCallerPassesAMachineFrame) {
  // SS stands above an error code where Win64 passes a fifth argument.
  const BinaryImage Img = makeEntryFrameImage(EntryFrameShape::ErrorCode);
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  auto Result = Pipeline().run(Img, Ctx, Opts);
  ASSERT_TRUE(Result.Success) << Result.Error;
  const auto Summary = Result.CallEntryStackArgs.find(Entry);
  if (Summary != Result.CallEntryStackArgs.end())
    EXPECT_EQ(Summary->second, 0);
  ASSERT_EQ(Result.MedFuncs.size(), 1u);
  EXPECT_LE(Result.MedFuncs[0].Params.size(), 4u);
}

TEST(ExceptionEntry, AStubThatPushesTheFrameIsCalled) {
  // `mov rax, rsp; sub rsp, 10h; push rax; pushfq; ...`: the record declares
  // the machine frame once the function has built it, below the return address
  // and home slots of an ordinary call.
  const BinaryImage Img = makeEntryFrameImage(EntryFrameShape::BuildsItsOwn);
  for (const std::string &Source : {decompileHighC(Img), decompileLLVMC(Img)}) {
    const std::string Text = definitionOf(Source, Entry);
    ASSERT_FALSE(Text.empty()) << Source;
    EXPECT_EQ(Text.find("addressofreturnaddress"), std::string::npos) << Text;
  }
}

// --- The frame a callback takes ---

TEST(SEHCallbackFrame, AFilterThatHandsItsFrameOnTakesIt) {
  // The filter reads nothing through its EstablisherFrame itself: it passes
  // the address of the homed Counter there to a function that does.  Both
  // views call it with the frame their parent's storage stands for, 0x38
  // bytes below that home.
  const BinaryImage Img =
      withPersonality(makeFilterImage(FilterShape::HandsItsFrameOn));
  const std::string High = parentText(decompileHighC(Img));
  EXPECT_NE(exceptExpression(High).find("sub_140001080("), std::string::npos)
      << High;
  EXPECT_NE(exceptExpression(High).find(", (frame_base - 40))"),
            std::string::npos)
      << High;
  EXPECT_NE(High.find("stack_storage.var_10 = "), std::string::npos) << High;
  const std::string LLVM = definitionOf(decompileLLVMC(Img), Entry);
  EXPECT_NE(LLVM.find("__except (sub_140001080(GetExceptionInformation(), "
                      "(void *)((char *)&frame0 + 16))) {"),
            std::string::npos)
      << LLVM;
  EXPECT_NE(LLVM.find("*(uint64_t *)((char*)&frame0 + 72) = "),
            std::string::npos)
      << LLVM;
  EXPECT_EQ(LLVM.find("seh_parent_frame"), std::string::npos) << LLVM;
}

TEST(SEHCallbackFrame, AFilterThatReadsItsFrameTakesItInLLVMC) {
  const std::string LLVM =
      definitionOf(decompileLLVMC(withPersonality(
                       makeFilterImage(FilterShape::ReadsTheHomedArgument))),
                   Entry);
  EXPECT_NE(LLVM.find("__except (sub_140001080(GetExceptionInformation(), "
                      "(void *)((char *)&frame0 + 16))) {"),
            std::string::npos)
      << LLVM;
  EXPECT_EQ(LLVM.find("seh_parent_frame"), std::string::npos) << LLVM;
}

TEST(SEHCallbackFrame, ACallbackWhoseFrameIsNotKnownIsNotGivenAnother) {
  // The unwind data names a frame register the prologue never sets, so no
  // frame is certified, and the termination handler reads the Counter
  // through the one it takes.  Neither view calls it with a frame of the
  // compiler's making: HighC does not compile, and LLVM C prints no __try.
  const BinaryImage Img =
      withPersonality(withUnknownFrame(makeTerminationImage(Shape::Plain)));
  const std::string High = parentText(decompileHighC(Img));
  EXPECT_NE(High.find("#error \"the termination handler has no form in this "
                      "function\"\n"),
            std::string::npos)
      << High;
  const std::string LLVM = definitionOf(decompileLLVMC(Img), Entry);
  ASSERT_FALSE(LLVM.empty());
  EXPECT_NE(LLVM.find("neverd.seh: not lowered"), std::string::npos) << LLVM;
  EXPECT_EQ(LLVM.find("__try {"), std::string::npos) << LLVM;
  EXPECT_EQ(LLVM.find("sub_140001080("), std::string::npos) << LLVM;
  // With its frame the same handler is called in its `__finally`.
  const std::string Known = definitionOf(
      decompileLLVMC(withPersonality(makeTerminationImage(Shape::Plain))),
      Entry);
  EXPECT_NE(Known.find("__finally {"), std::string::npos) << Known;
  EXPECT_EQ(Known.find("neverd.seh: not lowered"), std::string::npos) << Known;
  EXPECT_EQ(Known.find("seh_parent_frame"), std::string::npos) << Known;
}

TEST(SEHCallbackFrame, AViewOfOneFunctionCallsItsFilterWithTheFrame) {
  // A view of one function prints no filter beside it.  It still passes the
  // filter the frame it reads, and keeps the store the filter reads there,
  // where it knows the filter's form; without that it can only pass the
  // exception pointers.
  const BinaryImage Img = makeFilterImage(FilterShape::HandsItsFrameOn);
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  auto Result = Pipeline().run(Img, Ctx, Opts);
  ASSERT_TRUE(Result.Success) << Result.Error;
  std::vector<HighFunc> View;
  const HighFunc *Filter = nullptr;
  for (const HighFunc &Func : Result.HighFuncs) {
    if (Func.Entry == Entry)
      View.push_back(Func);
    if (Func.Entry == FilterCallback)
      Filter = &Func;
  }
  ASSERT_EQ(View.size(), 1u);
  ASSERT_NE(Filter, nullptr);
  const auto Parent = [&](bool KnowsTheFilter) {
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    CEmitterOptions COpts;
    COpts.TheArch = Arch::X64;
    COpts.Format = BinaryFormat::COFF;
    if (KnowsTheFilter)
      COpts.KnownCallees.push_back(Filter);
    EXPECT_TRUE(HighCEmitter().emit(View, OS, COpts));
    OS.flush();
    return parentText(Source);
  };
  const std::string Known = Parent(true);
  EXPECT_NE(exceptExpression(Known).find(", (frame_base - 40))"),
            std::string::npos)
      << Known;
  EXPECT_NE(Known.find("stack_storage.var_10 = "), std::string::npos) << Known;
  EXPECT_EQ(Known.find("#error"), std::string::npos) << Known;
  const std::string Unknown = Parent(false);
  EXPECT_NE(exceptExpression(Unknown).find("(GetExceptionInformation())"),
            std::string::npos)
      << Unknown;
  EXPECT_EQ(exceptExpression(Unknown).find("frame_base"), std::string::npos)
      << Unknown;
}

TEST(SEHCallbackFrame, AFilterTakingAFrameTheFunctionHasNotDoesNotCompile) {
  // HighC calls a filter of the unit with what its definition takes.  One
  // that takes the frame of a function without a certified frame would be
  // called without it.
  const BinaryImage Img = makeFilterImage(FilterShape::HandsItsFrameOn);
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  auto Result = Pipeline().run(Img, Ctx, Opts);
  ASSERT_TRUE(Result.Success) << Result.Error;
  const auto Parent = [&] {
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    CEmitterOptions COpts;
    COpts.TheArch = Arch::X64;
    COpts.Format = BinaryFormat::COFF;
    EXPECT_TRUE(HighCEmitter().emit(Result.HighFuncs, OS, COpts));
    OS.flush();
    return parentText(Source);
  };
  const std::string Refusal =
      "#error \"the exception filter's frame has no form in this function\"\n";
  const std::string Known = Parent();
  EXPECT_NE(exceptExpression(Known).find(", (frame_base - 40))"),
            std::string::npos)
      << Known;
  EXPECT_EQ(Known.find(Refusal), std::string::npos) << Known;
  for (HighFunc &Func : Result.HighFuncs)
    Func.SEHTerminationFrameBytes.clear();
  const std::string Unknown = Parent();
  EXPECT_EQ(exceptExpression(Unknown).find("frame_base"), std::string::npos)
      << Unknown;
  const size_t At = Unknown.find(Refusal);
  ASSERT_NE(At, std::string::npos) << Unknown;
  // The line stands before the clause it refuses.
  EXPECT_EQ(Unknown.compare(At + Refusal.size(), 16, "    } __except ("), 0)
      << Unknown;
}

/// A loop that calls, inside a `__try`, a function whose address it keeps in
/// RSI. The scope's handler puts another one there when \p Changes.
BinaryImage makeGuardedLoopImage(bool Changes) {
  constexpr va_t Callee = Entry + 0x60, Other = Entry + 0x70;
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  Img.Base = 0x140000000;
  Img.Entry = Entry;
  Segment Text;
  Text.Name = ".text";
  Text.VA = Entry;
  Text.Size = 0xc0;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0xcc);
  // push rsi; push rbx; sub rsp,0x28; lea rsi,[rip+Callee]; mov ebx,3
  place(Text.Data, 0x00,
        {0x56, 0x53, 0x48, 0x83, 0xec, 0x28, 0x48, 0x8d, 0x35, 0x53, 0, 0, 0,
         0xbb, 0x03, 0, 0, 0});
  // loop: mov ecx,ebx; call rsi; nop; jmp next | handler: lea rsi,[rip+Other],
  // or a seven-byte nop | next: dec ebx; jne loop; add rsp,0x28; pop rbx;
  // pop rsi; ret
  place(Text.Data, 0x12, {0x8b, 0xcb, 0xff, 0xd6, 0x90, 0xeb, 0x07});
  if (Changes)
    place(Text.Data, 0x19, {0x48, 0x8d, 0x35, 0x50, 0, 0, 0});
  else
    place(Text.Data, 0x19, {0x0f, 0x1f, 0x80, 0, 0, 0, 0});
  place(Text.Data, 0x20,
        {0xff, 0xcb, 0x75, 0xee, 0x48, 0x83, 0xc4, 0x28, 0x5b, 0x5e, 0xc3});
  // lea eax,[rcx+1]; ret | lea eax,[rcx+2]; ret
  place(Text.Data, 0x60, {0x8d, 0x41, 0x01, 0xc3});
  place(Text.Data, 0x70, {0x8d, 0x41, 0x02, 0xc3});
  place(Text.Data, 0xb0, {0xc3});
  Img.Segments.push_back(std::move(Text));
  Section Code;
  Code.Name = ".text";
  Code.VA = Entry;
  Code.Size = 0xc0;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Img.Sections.push_back(std::move(Code));
  constexpr va_t End = Entry + 0x2b;
  Img.Symbols.push_back(Symbol::makeFunc(Entry, End - Entry));
  Img.Symbols.push_back(Symbol::makeFunc(Callee, 4));
  Img.Symbols.push_back(Symbol::makeFunc(Other, 4));
  ExceptionFunction Parent;
  Parent.CodeRange = {Entry, End};
  Parent.Encoding = ExceptionEncoding::X64UnwindV1;
  Parent.UnwindVersion = 1;
  Parent.UnwindFlags = 3;
  Parent.PrologueSize = 6;
  Parent.Personality = ExceptionPersonality::CSpecificHandler;
  Parent.UnwindOperations.push_back(
      unwindOp(UnwindOperationKind::AllocateSmall, 6, 0x28));
  Parent.UnwindOperations.push_back(
      unwindOp(UnwindOperationKind::PushNonVolatile, 2, 0, 3));
  Parent.UnwindOperations.push_back(
      unwindOp(UnwindOperationKind::PushNonVolatile, 1, 0, 6));
  Parent.SEH.emplace();
  SEHScopeRecord Except;
  Except.GuardedRange = {Entry + 0x14, Entry + 0x17};
  Except.Kind = SEHScopeKind::CatchAll;
  Except.HandlerVA = Except.ContinuationVA = Entry + 0x19;
  Parent.SEH->Scopes.push_back(Except);
  Img.ExceptionMetadata.Functions.push_back(std::move(Parent));
  return withPersonality(std::move(Img));
}

TEST(SEHGuardedLoop, AFunctionPointerKeptAcrossItStaysThatFunction) {
  // RSI comes back to the loop's head by two ways, from the guarded call and
  // from the scope's handler, and is the callee's address on both.
  const std::string Kept =
      parentText(decompileLLVMC(makeGuardedLoopImage(/*Changes=*/false)));
  EXPECT_NE(Kept.find("__except"), std::string::npos) << Kept;
  EXPECT_NE(Kept.find("sub_140001060"), std::string::npos) << Kept;
  // After a handler that sets another one, the call is not to the first alone.
  const std::string Changed =
      parentText(decompileLLVMC(makeGuardedLoopImage(/*Changes=*/true)));
  EXPECT_EQ(Changed.find("sub_140001060") == std::string::npos,
            Changed.find("sub_140001070") == std::string::npos)
      << Changed;
}

} // namespace

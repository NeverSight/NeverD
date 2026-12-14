//===- ARMSEHFinallyBodyTests.cpp - ARM __finally funclets ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// ARM and AArch64 termination handlers read the parent's callee-saved
/// registers, which the unwinder restores to their values where the exception
/// struck: the values buildSsa proves for the protected ranges, and the
/// `__finally` bodies HighC prints from them.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/FuncDetector.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/lift/ARM/ARMRegs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <cstring>
#include <regex>
#include <string>
#include <vector>

namespace {

using namespace neverd;

constexpr va_t Entry = 0x140001000;
constexpr va_t Callee = Entry + 0x40;
constexpr va_t Funclet = Entry + 0x80;
constexpr va_t OuterFunclet = Entry + 0x90;
constexpr va_t Forwarded = Entry + 0x50;

enum class Parent {
  /// `x19 = sp + 0x10` before the range, which only calls foo.
  FrameAddress,
  /// The range also covers `x19 = sp + 0x10`: where the exception struck
  /// decides x19.
  WrittenInRange,
  /// `x19 = x0` and `x20 = 5` before the range; both are read after it.
  ArgumentAndConstant,
  /// x1, an argument register the parent writes before it reads, joins 1 and
  /// 2 at a PHI that x19 copies before the range.
  JoinedArgumentRegister,
  /// The finally range nested in an __except range.
  NestedInExcept,
  /// The finally range nested in another finally range, whose handler stores
  /// 7 through x19 while unwinding.
  NestedInFinally,
  /// xcpt4's bar1 at /O0: the frame the prologue leaves, which the handler
  /// takes as its establisher frame, holds the homed Counter pointer.
  EstablisherFrame,
  /// The same code under unwind codes that claim a larger frame.
  EstablisherFrameMismatch,
  /// clang-cl's shape: `sub sp,sp,#0x30; stp x29,x30,[sp,#0x10];
  /// add x29,sp,#0x10`, so the frame pointer is 0x10 above the stack pointer.
  FramePointerAboveTheStack,
  /// xcpt4's nested handler at /O2: the range runs past the epilogue that a
  /// branch around the `__try` skips to.
  RangeRunsPastTheEpilogue,
  /// `x29 = sp` under a 0x20-byte frame, and x19, saved, set to `sp + 0x18`
  /// before the range, which only calls foo: x19 is 0x18 above the frame
  /// pointer.
  FramePointerAndBase,
  /// The same, which then calls the handler itself with 0.
  FramePointerAndBaseCallsTheHandler,
  /// `x29 = sp` under a 0x20-byte frame, then `x19 = x0` and `x20 = 5`,
  /// both saved, before the range.
  FramePointerArgumentAndConstant,
  /// FramePointerAndBase without `mov x29,sp`: x29 is saved, not set, so it
  /// holds the caller's value throughout the range.
  BaseWithoutFramePointer,
};

enum class Handler {
  /// `if (abnormal) *(int *)x19 = 99`.
  StoresThroughX19,
  /// `if (abnormal) *(int *)x20 = 99`; the parent never sets x20.
  StoresThroughX20,
  /// `if (abnormal) *(int *)(x19 + 4) = 99`.
  StoresFourAboveX19,
  /// `if (abnormal) **(int **)(x1 + 0x18) = 99`, through the establisher
  /// frame.
  StoresThroughTheFrame,
  /// Only `b forwarded`, whose code reads x0 and x1: a shared helper, which a
  /// parent with no frame pointer has no value for in x1.
  TailCallsWithItsArguments,
  /// Only `ret`.
  DoesNothing,
};

constexpr uint32_t Ret = 0xd65f03c0;

BinaryImage makeImage(Parent P, Handler H) {
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  Img.Base = 0x140000000;
  Img.Entry = Entry;
  std::vector<uint32_t> Words(0xa0 / 4, 0xd503201f); // nop
  std::vector<uint32_t> Body;
  ExceptionAddressRange Finally{Entry + 0x0c, Entry + 0x10};
  switch (P) {
  case Parent::FrameAddress:
  case Parent::WrittenInRange:
    // stp x19,x30,[sp,#-0x20]!; add x19,sp,#0x10; str wzr,[x19]; bl foo;
    // ldr w0,[x19]; ldp x19,x30,[sp],#0x20; ret
    Body = {0xa9be7bf3, 0x910043f3, 0xb900027f, 0x9400000d,
            0xb9400260, 0xa8c27bf3, Ret};
    if (P == Parent::WrittenInRange)
      Finally = {Entry + 0x04, Entry + 0x10};
    break;
  case Parent::ArgumentAndConstant:
    // stp x19,x30,[sp,#-0x20]!; mov x19,x0; mov x20,#5; bl foo;
    // add x0,x19,x20; ldp x19,x30,[sp],#0x20; ret
    Body = {0xa9be7bf3, 0xaa0003f3, 0xd28000b4, 0x9400000d,
            0x8b140260, 0xa8c27bf3, Ret};
    break;
  case Parent::NestedInExcept:
    // stp x19,x30,[sp,#-0x20]!; add x19,sp,#0x10; str wzr,[x19]; bl foo;
    // nop; b done | handler: str wzr,[x19] | done: ldr w0,[x19];
    // ldp x19,x30,[sp],#0x20; ret
    Body = {0xa9be7bf3, 0x910043f3, 0xb900027f, 0x9400000d, 0xd503201f,
            0x14000002, 0xb900027f, 0xb9400260, 0xa8c27bf3, Ret};
    break;
  case Parent::JoinedArgumentRegister:
    // stp x19,x30,[sp,#-0x20]!; cbz x0,two; mov x1,#1; b join |
    // two: mov x1,#2 | join: mov x19,x1; bl foo; mov x0,x19;
    // ldp x19,x30,[sp],#0x20; ret
    Body = {0xa9be7bf3, 0xb4000060, 0xd2800021, 0x14000002, 0xd2800041,
            0xaa0103f3, 0x9400000a, 0xaa1303e0, 0xa8c27bf3, Ret};
    Finally = {Entry + 0x18, Entry + 0x1c};
    break;
  case Parent::FramePointerAndBase:
    // stp x29,x30,[sp,#-0x20]!; mov x29,sp; str x19,[sp,#0x10];
    // add x19,sp,#0x18; str wzr,[x19]; bl foo; ldr w0,[x19];
    // ldr x19,[sp,#0x10]; ldp x29,x30,[sp],#0x20; ret
    Body = {0xa9be7bfd, 0x910003fd, 0xf9000bf3, 0x910063f3, 0xb900027f,
            0x9400000b, 0xb9400260, 0xf9400bf3, 0xa8c27bfd, Ret};
    Finally = {Entry + 0x14, Entry + 0x18};
    break;
  case Parent::BaseWithoutFramePointer:
    // stp x29,x30,[sp,#-0x20]!; str x19,[sp,#0x10]; add x19,sp,#0x18;
    // str wzr,[x19]; bl foo; ldr w0,[x19]; ldr x19,[sp,#0x10];
    // ldp x29,x30,[sp],#0x20; ret
    Body = {0xa9be7bfd, 0xf9000bf3, 0x910063f3, 0xb900027f, 0x9400000c,
            0xb9400260, 0xf9400bf3, 0xa8c27bfd, Ret};
    Finally = {Entry + 0x10, Entry + 0x14};
    break;
  case Parent::FramePointerArgumentAndConstant:
    // stp x29,x30,[sp,#-0x20]!; mov x29,sp; stp x19,x20,[sp,#0x10];
    // mov x19,x0; mov x20,#5; bl foo; add x0,x19,x20;
    // ldp x19,x20,[sp,#0x10]; ldp x29,x30,[sp],#0x20; ret
    Body = {0xa9be7bfd, 0x910003fd, 0xa90153f3, 0xaa0003f3, 0xd28000b4,
            0x9400000b, 0x8b140260, 0xa94153f3, 0xa8c27bfd, Ret};
    Finally = {Entry + 0x14, Entry + 0x18};
    break;
  case Parent::FramePointerAndBaseCallsTheHandler:
    // The same with `mov w0,#0; bl handler` before `ldr w0,[x19]`.
    Body = {0xa9be7bfd, 0x910003fd, 0xf9000bf3, 0x910063f3,
            0xb900027f, 0x9400000b, 0x52800000, 0x94000019,
            0xb9400260, 0xf9400bf3, 0xa8c27bfd, Ret};
    Finally = {Entry + 0x14, Entry + 0x18};
    break;
  case Parent::RangeRunsPastTheEpilogue:
    // stp x29,x30,[sp,#-0x10]!; cbnz w0,tail; ldr w8,[x19]; add w8,w8,#3;
    // str w8,[x19] | tail: ldp x29,x30,[sp],#0x10; ret
    Body = {0xa9bf7bfd, 0x35000080, 0xb9400268, 0x11000d08,
            0xb9000268, 0xa8c17bfd, Ret};
    Finally = {Entry + 0x08, Entry + 0x1c};
    break;
  case Parent::FramePointerAboveTheStack:
    // sub sp,sp,#0x30; stp x29,x30,[sp,#0x10]; add x29,sp,#0x10;
    // stur x1,[x29,#-8]; bl foo; ldur x8,[x29,#-8]; mov w9,#100;
    // str w9,[x8]; ldp x29,x30,[sp,#0x10]; add sp,sp,#0x30; ret
    Body = {0xd100c3ff, 0xa9017bfd, 0x910043fd, 0xf81f83a1,
            0x9400000c, 0xf85f83a8, 0x52800c89, 0xb9000109,
            0xa9417bfd, 0x9100c3ff, Ret};
    Finally = {Entry + 0x10, Entry + 0x14};
    break;
  case Parent::NestedInFinally:
    // stp x19,x30,[sp,#-0x20]!; add x19,sp,#0x10; str wzr,[x19]; bl foo;
    // nop; ldr w0,[x19]; ldp x19,x30,[sp],#0x20; ret
    Body = {0xa9be7bf3, 0x910043f3, 0xb900027f, 0x9400000d,
            0xd503201f, 0xb9400260, 0xa8c27bf3, Ret};
    break;
  case Parent::EstablisherFrame:
  case Parent::EstablisherFrameMismatch:
    // stp x29,x30,[sp,#-0x20]!; mov x29,sp; str x1,[sp,#0x18]; bl foo;
    // ldr x8,[sp,#0x18]; mov w9,#100; str w9,[x8]; ldp x29,x30,[sp],#0x20;
    // ret
    Body = {0xa9be7bfd, 0x910003fd, 0xf9000fe1, 0x9400000d, 0xf9400fe8,
            0x52800c89, 0xb9000109, 0xa8c27bfd, Ret};
    break;
  }
  std::copy(Body.begin(), Body.end(), Words.begin());
  const va_t End = Entry + Body.size() * 4;
  Words[(Callee - Entry) / 4] = Ret;
  // cbz w0,done; mov w8,#99; str w8,[x19 or x20] | done: ret
  // str w8,[x19], str w8,[x20] or str w8,[x19,#4]
  const uint32_t Store = H == Handler::StoresThroughX19     ? 0xb9000268
                         : H == Handler::StoresFourAboveX19 ? 0xb9000668
                                                            : 0xb9000288;
  std::vector<uint32_t> HandlerCode = {0x34000060, 0x52800c68, Store, Ret};
  // ldr x8,[x1,#0x18]; cbz w0,done; mov w9,#99; str w9,[x8] | done: ret
  if (H == Handler::StoresThroughTheFrame)
    HandlerCode = {0xf9400c28, 0x34000060, 0x52800c69, 0xb9000109, Ret};
  // add x0,x0,x1; ret
  const uint32_t ForwardedCode[] = {0x8b010000, Ret};
  std::copy(std::begin(ForwardedCode), std::end(ForwardedCode),
            Words.begin() + (Forwarded - Entry) / 4);
  if (H == Handler::DoesNothing)
    HandlerCode = {Ret};
  // b forwarded
  if (H == Handler::TailCallsWithItsArguments)
    HandlerCode = {
        0x14000000u |
        ((static_cast<uint32_t>(Forwarded - Funclet) / 4) & 0x03ffffffu)};
  std::copy(HandlerCode.begin(), HandlerCode.end(),
            Words.begin() + (Funclet - Entry) / 4);
  // cbz w0,done; mov w8,#7; str w8,[x19] | done: ret
  const uint32_t OuterCode[] = {0x34000060, 0x528000e8, 0xb9000268, Ret};
  std::copy(std::begin(OuterCode), std::end(OuterCode),
            Words.begin() + (OuterFunclet - Entry) / 4);

  Segment Text;
  Text.Name = ".text";
  Text.VA = Entry;
  Text.Size = Words.size() * 4;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.resize(Text.Size);
  std::memcpy(Text.Data.data(), Words.data(), Text.Size);
  Img.Segments.push_back(std::move(Text));
  Section Code;
  Code.Name = ".text";
  Code.VA = Entry;
  Code.Size = Words.size() * 4;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Img.Sections.push_back(std::move(Code));
  Img.Symbols.push_back(Symbol::makeFunc(Entry, End - Entry));
  Img.Symbols.push_back(Symbol::makeFunc(Callee, 4));
  Img.Symbols.push_back(Symbol::makeFunc(Forwarded, 8));
  Img.Symbols.push_back(Symbol::makeFunc(Funclet, 0x10));
  Img.Symbols.push_back(Symbol::makeFunc(OuterFunclet, 0x10));

  ExceptionFunction EH;
  EH.CodeRange = {Entry, End};
  EH.Encoding = ExceptionEncoding::ARM64Unpacked;
  EH.Personality = ExceptionPersonality::CSpecificHandler;
  if (P == Parent::FramePointerAboveTheStack) {
    // add_fp #0x10; save_fplr #0x10; alloc_s #0x30; end
    UnwindOperation AddFP;
    AddFP.Kind = UnwindOperationKind::AddFramePointer;
    AddFP.Register = 29;
    AddFP.StackOffset = 0x10;
    AddFP.RegisterClass = UnwindRegisterClass::GeneralPurpose;
    UnwindOperation Save;
    Save.Kind = UnwindOperationKind::SaveRegisterPair;
    Save.StackOffset = 0x10;
    Save.Register = 29;
    Save.RegisterClass = UnwindRegisterClass::GeneralPurpose;
    Save.RegisterMask = (1u << 29) | (1u << 30);
    UnwindOperation Alloc;
    Alloc.Kind = UnwindOperationKind::AllocateStack;
    Alloc.StackOffset = 0x30;
    UnwindOperation Done;
    Done.Kind = UnwindOperationKind::End;
    EH.UnwindOperations = {AddFP, Save, Alloc, Done};
  }
  if (P == Parent::EstablisherFrame || P == Parent::EstablisherFrameMismatch) {
    // save_fplr_x #0x20 (or #0x30); set_fp; end
    UnwindOperation Save;
    Save.Kind = UnwindOperationKind::SaveRegisterPairPreIndexed;
    Save.StackOffset = P == Parent::EstablisherFrame ? 0x20 : 0x30;
    Save.Register = 29;
    Save.RegisterClass = UnwindRegisterClass::GeneralPurpose;
    Save.RegisterMask = (1u << 29) | (1u << 30);
    UnwindOperation SetFP;
    SetFP.Kind = UnwindOperationKind::SetFramePointer;
    SetFP.Register = 29;
    SetFP.RegisterClass = UnwindRegisterClass::GeneralPurpose;
    UnwindOperation Done;
    Done.Kind = UnwindOperationKind::End;
    EH.UnwindOperations = {SetFP, Save, Done};
  }
  EH.SEH.emplace();
  SEHScopeRecord Scope;
  Scope.GuardedRange = Finally;
  Scope.Kind = SEHScopeKind::Finally;
  Scope.FilterOrFinallyVA = Funclet;
  Scope.HandlerVA = Funclet;
  EH.SEH->Scopes.push_back(Scope);
  if (P == Parent::NestedInFinally) {
    SEHScopeRecord Outer;
    Outer.GuardedRange = {Entry + 0x0c, Entry + 0x14};
    Outer.Kind = SEHScopeKind::Finally;
    Outer.FilterOrFinallyVA = OuterFunclet;
    Outer.HandlerVA = OuterFunclet;
    EH.SEH->Scopes.push_back(Outer);
  }
  if (P == Parent::NestedInExcept) {
    SEHScopeRecord Except;
    Except.GuardedRange = {Entry + 0x0c, Entry + 0x14};
    Except.Kind = SEHScopeKind::CatchAll;
    Except.HandlerVA = Entry + 0x18;
    Except.ContinuationVA = Entry + 0x18;
    EH.SEH->Scopes.push_back(Except);
  }
  Img.ExceptionMetadata.Functions.push_back(std::move(EH));
  Img.ExceptionMetadata.rebuildIndex();
  return Img;
}

MedFunc convertParent(const BinaryImage &Img) {
  Decoder Dec;
  EXPECT_TRUE(Dec.init(Arch::AArch64));
  auto Low = CFGBuilder().build(Img, Dec, Img.Entry, "aarch64_finally_parent");
  return LowToMedConverter().convert(Low, Arch::AArch64, BinaryFormat::COFF);
}

const SEHFuncletRegisterValue *registerValue(const MedFunc &Med,
                                             uint64_t RegOff) {
  auto Registers = Med.SEHFuncletRegisters.find(Funclet);
  if (Registers == Med.SEHFuncletRegisters.end())
    return nullptr;
  auto It = Registers->second.find(RegOff);
  return It == Registers->second.end() ? nullptr : &It->second;
}

// The whole translation unit as HighC, which runs attachSEHFinallyBodies.
std::string decompileHighC(const BinaryImage &Img) {
  const Arch TargetArch = Img.Arch;
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  auto Result = Pipeline().run(Img, Ctx, Opts);
  EXPECT_TRUE(Result.Success) << Result.Error;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions COpts;
  COpts.TheArch = TargetArch;
  COpts.Format = BinaryFormat::COFF;
  EXPECT_TRUE(HighCEmitter().emit(Result.HighFuncs, OS, COpts));
  OS.flush();
  return Source;
}

std::string parentText(const std::string &Source,
                       const std::string &Marker = "sub_140001000(") {
  const size_t At = Source.find(Marker);
  if (At == std::string::npos)
    return {};
  const size_t Brace = Source.find('{', At);
  int Depth = 0;
  for (size_t I = Brace; I < Source.size(); ++I) {
    if (Source[I] == '{')
      ++Depth;
    else if (Source[I] == '}' && --Depth == 0)
      return Source.substr(At, I - At + 1);
  }
  return Source.substr(At);
}

TEST(ARMSEHFinallyRegisters, AFrameAddressSetBeforeTheRangeIsPublished) {
  // x19 = entry SP - 0x20 + 0x10 throughout the range: the handler's x19.
  const MedFunc Med =
      convertParent(makeImage(Parent::FrameAddress, Handler::StoresThroughX19));
  const SEHFuncletRegisterValue *X19 = registerValue(Med, a64reg::X19);
  ASSERT_NE(X19, nullptr);
  EXPECT_EQ(X19->ValueKind, SEHFuncletRegisterValue::Kind::EntryStackOffset);
  EXPECT_EQ(X19->Offset, -0x10);
  // The parent never names x20.
  EXPECT_EQ(registerValue(Med, a64reg::X20), nullptr);
}

TEST(ARMSEHFinallyRegisters, ARegisterWrittenInTheRangeIsNotPublished) {
  const MedFunc Med = convertParent(
      makeImage(Parent::WrittenInRange, Handler::StoresThroughX19));
  EXPECT_EQ(registerValue(Med, a64reg::X19), nullptr);
}

TEST(ARMSEHFinallyRegisters, AnIncomingArgumentAndAConstantArePublished) {
  const MedFunc Med = convertParent(
      makeImage(Parent::ArgumentAndConstant, Handler::StoresThroughX19));
  const SEHFuncletRegisterValue *X19 = registerValue(Med, a64reg::X19);
  ASSERT_NE(X19, nullptr);
  EXPECT_EQ(X19->ValueKind, SEHFuncletRegisterValue::Kind::EntryArgument);
  EXPECT_EQ(X19->RegOff, a64reg::X0);
  const SEHFuncletRegisterValue *X20 = registerValue(Med, a64reg::X20);
  ASSERT_NE(X20, nullptr);
  EXPECT_EQ(X20->ValueKind, SEHFuncletRegisterValue::Kind::Constant);
  EXPECT_EQ(X20->Value, 5u);
}

/// The local the parent's `str wzr,[x19]` clears, as HighC names it.
std::string clearedLocal(const std::string &P) {
  std::smatch M;
  static const std::regex Clear(R"(([A-Za-z_][A-Za-z0-9_.]*) = 0;)");
  return std::regex_search(P, M, Clear) ? M[1].str() : std::string();
}

TEST(ARMSEHFinallyBody, GuardsTheUnwindWorkThroughTheParentFrame) {
  // The handler stores 99 through x19 while unwinding. The clause stores it
  // to the local the parent's x19 addresses, under AbnormalTermination().
  const std::string P = parentText(decompileHighC(
      makeImage(Parent::FrameAddress, Handler::StoresThroughX19)));
  ASSERT_FALSE(P.empty());
  EXPECT_NE(P.find("} __finally {"), std::string::npos) << P;
  EXPECT_NE(P.find("/* finally handler @ 0x140001080 */"), std::string::npos)
      << P;
  EXPECT_NE(P.find("if (AbnormalTermination())"), std::string::npos) << P;
  const std::string Local = clearedLocal(P);
  ASSERT_FALSE(Local.empty()) << P;
  EXPECT_NE(P.find(Local + " = 99;"), std::string::npos) << P;
  EXPECT_EQ(P.find("unknown"), std::string::npos) << P;
}

TEST(ARMSEHFinallyBody, AParameterHeldInARegisterIsTheParameter) {
  // x19 holds the incoming x0: the handler's store goes through the
  // parent's parameter.
  const std::string P = parentText(decompileHighC(
      makeImage(Parent::ArgumentAndConstant, Handler::StoresThroughX19)));
  ASSERT_FALSE(P.empty());
  const size_t Guard = P.find("if (AbnormalTermination())");
  ASSERT_NE(Guard, std::string::npos) << P;
  EXPECT_TRUE(std::regex_search(P.substr(Guard),
                                std::regex(R"(\*\([^;]*\)arg0 = 99;)")))
      << P;
  EXPECT_EQ(P.find("unknown"), std::string::npos) << P;
}

TEST(ARMSEHFinallyBody, AFinallyNestedInAnExceptIsFilled) {
  const std::string P = parentText(decompileHighC(
      makeImage(Parent::NestedInExcept, Handler::StoresThroughX19)));
  ASSERT_FALSE(P.empty());
  EXPECT_NE(P.find("__except"), std::string::npos) << P;
  EXPECT_NE(P.find("if (AbnormalTermination())"), std::string::npos) << P;
  const std::string Local = clearedLocal(P);
  ASSERT_FALSE(Local.empty()) << P;
  EXPECT_NE(P.find(Local + " = 99;"), std::string::npos) << P;
}

TEST(ARMSEHFinallyBody, AFinallyAroundAnotherFinallyIsFilled) {
  // An inner __try/__finally resumes nowhere: the outer clause runs after it
  // on either exit, as C runs them.
  const std::string P = parentText(decompileHighC(
      makeImage(Parent::NestedInFinally, Handler::StoresThroughX19)));
  ASSERT_FALSE(P.empty());
  const std::string Local = clearedLocal(P);
  ASSERT_FALSE(Local.empty()) << P;
  EXPECT_NE(P.find(Local + " = 99;"), std::string::npos) << P;
  EXPECT_NE(P.find(Local + " = 7;"), std::string::npos) << P;
  const size_t First = P.find("if (AbnormalTermination())");
  ASSERT_NE(First, std::string::npos) << P;
  EXPECT_NE(P.find("if (AbnormalTermination())", First + 1), std::string::npos)
      << P;
}

TEST(ARMSEHFinallyBody, ARegisterWrittenInTheRangeKeepsTheComment) {
  const std::string P = parentText(decompileHighC(
      makeImage(Parent::WrittenInRange, Handler::StoresThroughX19)));
  ASSERT_FALSE(P.empty());
  EXPECT_NE(P.find("/* finally handler @ 0x140001080 */"), std::string::npos)
      << P;
  EXPECT_EQ(P.find("AbnormalTermination"), std::string::npos) << P;
}

TEST(ARMSEHFinallyBody, ARegisterTheParentNeverSetKeepsTheComment) {
  const std::string P = parentText(decompileHighC(
      makeImage(Parent::FrameAddress, Handler::StoresThroughX20)));
  ASSERT_FALSE(P.empty());
  EXPECT_NE(P.find("/* finally handler @ 0x140001080 */"), std::string::npos)
      << P;
  EXPECT_EQ(P.find("AbnormalTermination"), std::string::npos) << P;
}

TEST(ARMSEHFinallyRegisters, AJoinIsNotTheIncomingArgument) {
  // Version 0 of x1 may be the PHI that joins its two definitions rather
  // than the incoming argument: x19, its copy, has no stable value.
  const MedFunc Med = convertParent(
      makeImage(Parent::JoinedArgumentRegister, Handler::StoresThroughX19));
  EXPECT_EQ(registerValue(Med, a64reg::X19), nullptr);
}

TEST(ARMSEHFinallyRegisters, TheEstablisherFrameIsTheFrameTheUnwindCodesGive) {
  // The range runs on entry SP - 0x20, which the prologue's unwind codes
  // allocate: the stack pointer is published as the establisher frame.
  const MedFunc Med = convertParent(
      makeImage(Parent::EstablisherFrame, Handler::StoresThroughTheFrame));
  const SEHFuncletRegisterValue *Frame = registerValue(Med, a64reg::SP);
  ASSERT_NE(Frame, nullptr);
  EXPECT_EQ(Frame->ValueKind, SEHFuncletRegisterValue::Kind::EntryStackOffset);
  EXPECT_EQ(Frame->Offset, -0x20);
  // Unwind codes that claim another frame leave the frame unknown.
  EXPECT_EQ(
      registerValue(convertParent(makeImage(Parent::EstablisherFrameMismatch,
                                            Handler::StoresThroughTheFrame)),
                    a64reg::SP),
      nullptr);
}

TEST(ARMSEHFinallyRegisters, AFrameWhoseFramePointerIsNotItsStackPointer) {
  // The unwind codes allocate exactly the range's 0x30, but x29 sits 0x10
  // above sp: the two readings of the establisher frame disagree.
  const MedFunc Med = convertParent(makeImage(Parent::FramePointerAboveTheStack,
                                              Handler::StoresThroughTheFrame));
  EXPECT_EQ(registerValue(Med, a64reg::SP), nullptr);
}

TEST(ARMSEHFinallyBody, StoresThroughTheEstablisherFrame) {
  // bar1 at /O0: the handler reaches the homed Counter pointer through its
  // establisher frame, the parent's frame.
  const std::string P = parentText(decompileHighC(
      makeImage(Parent::EstablisherFrame, Handler::StoresThroughTheFrame)));
  ASSERT_FALSE(P.empty());
  const size_t Guard = P.find("if (AbnormalTermination())");
  ASSERT_NE(Guard, std::string::npos) << P;
  // The parent homes the pointer at entry SP - 8; the clause reads it there.
  const std::string Clause = P.substr(Guard);
  EXPECT_NE(Clause.find("var_m8"), std::string::npos) << P;
  EXPECT_NE(Clause.find("= 99;"), std::string::npos) << P;
  EXPECT_EQ(P.find("unknown"), std::string::npos) << P;
}

TEST(ARMSEHFinallyBody, AHandlersX1IsTheFramePointerWhateverTheCodesGive) {
  // The runtime passes the parent's frame pointer in x1, which the parent sets
  // itself: unwind codes that give another allocation do not move it.
  const std::string P = parentText(decompileHighC(makeImage(
      Parent::EstablisherFrameMismatch, Handler::StoresThroughTheFrame)));
  ASSERT_FALSE(P.empty());
  const size_t Guard = P.find("if (AbnormalTermination())");
  ASSERT_NE(Guard, std::string::npos) << P;
  EXPECT_NE(P.find("var_m8", Guard), std::string::npos) << P;
  EXPECT_NE(P.find("= 99;", Guard), std::string::npos) << P;
}

TEST(ARMSEHFinallyBody, ARangeRunningPastTheEpilogueStillStructures) {
  // The epilogue restores what nothing reads, and the branch enters the range
  // only there: the `__try` holds what can raise.
  const std::string P = parentText(decompileHighC(
      makeImage(Parent::RangeRunsPastTheEpilogue, Handler::DoesNothing)));
  ASSERT_FALSE(P.empty());
  EXPECT_EQ(P.find("unstructured"), std::string::npos) << P;
  const size_t Branch = P.find("if (");
  const size_t Try = P.find("__try {");
  const size_t Clause = P.find("} __finally {");
  ASSERT_NE(Branch, std::string::npos) << P;
  ASSERT_NE(Try, std::string::npos) << P;
  ASSERT_NE(Clause, std::string::npos) << P;
  EXPECT_LT(Branch, Try) << P;
  EXPECT_NE(P.substr(Try, Clause - Try).find("+ 3"), std::string::npos) << P;
}

TEST(ARMSEHFinallyBody, AFrameTheParentCannotNameIsAnUnknownCallArgument) {
  // The clause holds the handler's call; only the value in x1 is unknown.
  const std::string P = parentText(decompileHighC(
      makeImage(Parent::FrameAddress, Handler::TailCallsWithItsArguments)));
  ASSERT_FALSE(P.empty());
  const size_t Guard = P.find("if (AbnormalTermination())");
  ASSERT_NE(Guard, std::string::npos) << P;
  const size_t Call = P.find("sub_140001050(", Guard);
  ASSERT_NE(Call, std::string::npos) << P;
  // The real argument survives; reading the unknown frame must trap before
  // the callee can receive a fabricated zero.
  EXPECT_EQ(P.find("sub_140001050(1, (__builtin_trap(), 0 "
                   "/* no recovered semantics at 0x140001080 */));",
                   Call),
            Call)
      << P;
}

constexpr va_t ThumbEntry = 0x401000;
constexpr va_t ThumbFunclet = ThumbEntry + 0x40;

/// xcpt4's bar1 shape as MSVC ARM compiles it: r4 addresses the parent's
/// local, and a frameless Thumb leaf handler with no unwind record of its
/// own stores through r4 while unwinding.
BinaryImage makeThumbImage() {
  BinaryImage Img;
  Img.Arch = Arch::ARM;
  Img.Bits = Bitness::Bits32;
  Img.Mode = InstructionMode::Thumb;
  Img.Format = BinaryFormat::COFF;
  Img.Base = 0x400000;
  Img.Entry = ThumbEntry;
  std::vector<uint16_t> Halves(0x50 / 2, 0xbf00); // nop
  // push {r4,lr}; sub sp,#8; add r4,sp,#4; movs r0,#0; str r0,[r4]; nop;
  // ldr r0,[r4]; add sp,#8; pop {r4,pc}
  const uint16_t Parent[] = {0xb510, 0xb082, 0xac01, 0x2000, 0x6020,
                             0xbf00, 0x6820, 0xb002, 0xbd10};
  std::copy(std::begin(Parent), std::end(Parent), Halves.begin());
  // cbz r0,done; movs r1,#99; str r1,[r4] | done: bx lr
  const uint16_t HandlerCode[] = {0xb108, 0x2163, 0x6021, 0x4770};
  std::copy(std::begin(HandlerCode), std::end(HandlerCode),
            Halves.begin() + (ThumbFunclet - ThumbEntry) / 2);
  const va_t End = ThumbEntry + sizeof(Parent);

  Segment Text;
  Text.Name = ".text";
  Text.VA = ThumbEntry;
  Text.Size = Halves.size() * 2;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.resize(Text.Size);
  std::memcpy(Text.Data.data(), Halves.data(), Text.Size);
  Img.Segments.push_back(std::move(Text));
  Section Code;
  Code.Name = ".text";
  Code.VA = ThumbEntry;
  Code.Size = Halves.size() * 2;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Img.Sections.push_back(std::move(Code));
  Img.Symbols.push_back(Symbol::makeFunc(ThumbEntry, End - ThumbEntry));

  ExceptionFunction EH;
  EH.CodeRange = {ThumbEntry, End};
  EH.Encoding = ExceptionEncoding::ARM32Unpacked;
  EH.Personality = ExceptionPersonality::CSpecificHandler;
  EH.SEH.emplace();
  SEHScopeRecord Scope;
  Scope.GuardedRange = {ThumbEntry + 0x08, ThumbEntry + 0x0c};
  Scope.Kind = SEHScopeKind::Finally;
  Scope.FilterOrFinallyVA = ThumbFunclet;
  Scope.HandlerVA = ThumbFunclet;
  EH.SEH->Scopes.push_back(Scope);
  Img.ExceptionMetadata.Functions.push_back(std::move(EH));
  Img.ExceptionMetadata.rebuildIndex();
  return Img;
}

TEST(ARMSEHFinallyRegisters, AThumbLeafHandlerIsAFunctionAndReadsTheFrame) {
  const BinaryImage Img = makeThumbImage();
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::ARM, InstructionMode::Thumb));
  // Only the scope table names the handler.
  const auto Functions = FuncDetector().detect(Img, Dec);
  EXPECT_TRUE(llvm::any_of(
      Functions, [](const auto &F) { return F.first == ThumbFunclet; }));
  auto Low = CFGBuilder().build(Img, Dec, Img.Entry, "thumb_finally_parent");
  const MedFunc Med =
      LowToMedConverter().convert(Low, Arch::ARM, BinaryFormat::COFF);
  auto Registers = Med.SEHFuncletRegisters.find(ThumbFunclet);
  ASSERT_NE(Registers, Med.SEHFuncletRegisters.end());
  auto R4 = Registers->second.find(armreg::R4);
  ASSERT_NE(R4, Registers->second.end());
  EXPECT_EQ(R4->second.ValueKind,
            SEHFuncletRegisterValue::Kind::EntryStackOffset);
  EXPECT_EQ(R4->second.Offset, -0xc);
}

/// The same parent with its scope an `__except` whose filter, a frameless
/// Thumb leaf no unwind record covers either, decides to handle everything:
/// `movs r0,#1; bx lr`.  Its arm is the code after the protected range.
BinaryImage makeThumbFilterImage() {
  BinaryImage Img = makeThumbImage();
  const uint16_t FilterCode[] = {0x2001, 0x4770};
  std::memcpy(Img.Segments.front().Data.data() + (ThumbFunclet - ThumbEntry),
              FilterCode, sizeof(FilterCode));
  SEHScopeRecord &Scope =
      Img.ExceptionMetadata.Functions.front().SEH->Scopes.front();
  Scope.Kind = SEHScopeKind::Filter;
  Scope.HandlerVA = ThumbEntry + 0x0c;
  Scope.ContinuationVA = ThumbEntry + 0x0c;
  Img.ExceptionMetadata.rebuildIndex();
  return Img;
}

TEST(ARMSEHFilterValue, AThumbLeafFilterIsAFunctionAndFolds) {
  const BinaryImage Img = makeThumbFilterImage();
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::ARM, InstructionMode::Thumb));
  // Only the scope table names the filter, and the unit holds it, so its
  // value is the `__except` expression rather than a call of a function the
  // unit never defines.
  const auto Functions = FuncDetector().detect(Img, Dec);
  EXPECT_TRUE(llvm::any_of(
      Functions, [](const auto &F) { return F.first == ThumbFunclet; }));
  const std::string Source = decompileHighC(Img);
  const std::string P = parentText(Source, "sub_401000(");
  EXPECT_NE(P.find("} __except (EXCEPTION_EXECUTE_HANDLER) {"),
            std::string::npos)
      << Source;
  EXPECT_EQ(P.find("sub_401040("), std::string::npos) << Source;
  EXPECT_NE(Source.find("int32_t sub_401040(void) {"), std::string::npos)
      << Source;
}

/// bar1 at /O0 with its scope an `__except` whose filter callback reads the
/// Counter the parent homed, through the frame in x1:
/// `ldr x8,[x1,#0x18]; ldr w0,[x8]; ret`.  Its arm is the code after the call.
BinaryImage makeFilterImage() {
  BinaryImage Img = makeImage(Parent::EstablisherFrame, Handler::DoesNothing);
  const uint32_t FilterCode[] = {0xf9400c28, 0xb9400100, Ret};
  std::memcpy(Img.Segments.front().Data.data() + (Funclet - Entry), FilterCode,
              sizeof(FilterCode));
  SEHScopeRecord &Scope =
      Img.ExceptionMetadata.Functions.front().SEH->Scopes.front();
  Scope.Kind = SEHScopeKind::Filter;
  Scope.HandlerVA = Entry + 0x10;
  Scope.ContinuationVA = Entry + 0x10;
  Img.ExceptionMetadata.rebuildIndex();
  return Img;
}

TEST(ARMSEHFilterValue, LaterFilterObservesBothPathsOutOfAnEarlierTry) {
  for (bool ChangesFrame : {false, true}) {
    SCOPED_TRACE(ChangesFrame);
    BinaryImage Img = makeFilterImage();
    // After the first call, skip the except arm. The arm either preserves
    // X29 or adds 16 to SP into X29. Only the second filter reads X29.
    // b join | handler: nop or add x29,sp,#16 | join: bl foo
    const uint32_t Join[] = {
        0x14000002, ChangesFrame ? 0x910043fdu : 0xd503201fu, 0x9400000a};
    std::memcpy(Img.Segments.front().Data.data() + 0x10, Join, sizeof(Join));
    auto &Scopes = Img.ExceptionMetadata.Functions.front().SEH->Scopes;
    SEHScopeRecord First;
    First.Kind = SEHScopeKind::CatchAll;
    First.GuardedRange = {Entry + 0x0c, Entry + 0x10};
    First.HandlerVA = First.ContinuationVA = Entry + 0x14;
    Scopes.front().GuardedRange = {Entry + 0x18, Entry + 0x1c};
    Scopes.front().HandlerVA = Scopes.front().ContinuationVA = Entry + 0x1c;
    Scopes.insert(Scopes.begin(), First);
    Img.ExceptionMetadata.rebuildIndex();

    const MedFunc Med = convertParent(Img);
    const auto *FP = registerValue(Med, a64reg::X29);
    if (ChangesFrame) {
      EXPECT_EQ(FP, nullptr);
    } else {
      ASSERT_NE(FP, nullptr);
      EXPECT_EQ(FP->ValueKind, SEHFuncletRegisterValue::Kind::EntryStackOffset);
      EXPECT_EQ(FP->Offset, -0x20);
    }
  }
}

TEST(ARMSEHFilterValue, AFilterCallbackSeesTheParentsFramePointer) {
  // `__C_specific_handler` restores the parent's callee-saved registers for a
  // filter and passes it the frame pointer: the parent's map holds both.
  const MedFunc Med = convertParent(makeFilterImage());
  const SEHFuncletRegisterValue *FP = registerValue(Med, a64reg::X29);
  ASSERT_NE(FP, nullptr);
  EXPECT_EQ(FP->ValueKind, SEHFuncletRegisterValue::Kind::EntryStackOffset);
  EXPECT_EQ(FP->Offset, -0x20);
}

TEST(ARMSEHFilterValue, AFilterReadingTheFrameIsItsExpression) {
  // The expression reads the homed pointer where the parent keeps it.
  const std::string P = parentText(decompileHighC(makeFilterImage()));
  const std::string Open = "} __except (";
  const size_t At = P.find(Open);
  ASSERT_NE(At, std::string::npos) << P;
  const size_t To = P.find(") {\n", At);
  ASSERT_NE(To, std::string::npos) << P;
  const std::string E = P.substr(At + Open.size(), To - At - Open.size());
  EXPECT_NE(E.find("var_m8"), std::string::npos) << P;
  EXPECT_EQ(E.find("sub_"), std::string::npos) << P;
  EXPECT_EQ(E.find("unknown"), std::string::npos) << P;
}

/// The function at \p At as the unit prints it alone, from its entry comment
/// to the brace that closes its body.
std::string functionText(const std::string &Source, va_t At) {
  const size_t Start =
      Source.find("/* neverd.entry: 0x" + llvm::utohexstr(At) + " */");
  if (Start == std::string::npos)
    return {};
  const size_t Open = Source.find(") {\n", Start);
  if (Open == std::string::npos)
    return {};
  int Depth = 0;
  for (size_t I = Open + 2; I < Source.size(); ++I) {
    if (Source[I] == '{')
      ++Depth;
    else if (Source[I] == '}' && --Depth == 0)
      return Source.substr(Start, I - Start + 1);
  }
  return {};
}

TEST(ARMSEHCallbackFrame, ACallbackAloneReadsItsParentThroughItsFrame) {
  // x29 is entry SP - 0x20 and x19 entry SP - 8 throughout the range.  The
  // runtime passes the handler the parent's x29 in x1, so the x19 it reads
  // is x1 + 0x18, which it now takes.
  const std::string Source = decompileHighC(
      makeImage(Parent::FramePointerAndBase, Handler::StoresThroughX19));
  const std::string F = functionText(Source, Funclet);
  ASSERT_FALSE(F.empty()) << Source;
  EXPECT_TRUE(std::regex_search(
      F, std::regex(R"(sub_140001080\(\w+ arg0, \w+\*? arg1\))")))
      << F;
  EXPECT_TRUE(std::regex_search(F, std::regex(R"(\(arg1 \+ 0x18\) = 99;)")))
      << F;
  EXPECT_EQ(F.find("__builtin_trap"), std::string::npos) << F;
  // The parent's clause still stores through the parent's own local.
  const std::string P = parentText(Source);
  const std::string Local = clearedLocal(P);
  ASSERT_FALSE(Local.empty()) << P;
  EXPECT_NE(P.find(Local + " = 99;"), std::string::npos) << P;
}

TEST(ARMSEHCallbackFrame, AnOffsetFromTheParentsRegisterFoldsIntoItsDistance) {
  // `[x19, #4]` is x1 + 0x18 + 4.
  const std::string F =
      functionText(decompileHighC(makeImage(Parent::FramePointerAndBase,
                                            Handler::StoresFourAboveX19)),
                   Funclet);
  ASSERT_FALSE(F.empty());
  EXPECT_TRUE(std::regex_search(
      F, std::regex(R"(\((arg1|\(uintptr_t\)\(arg1\)) \+ 0x1C\) = 99;)")))
      << F;
  EXPECT_EQ(F.find("__builtin_trap"), std::string::npos) << F;
}

TEST(ARMSEHCallbackFrame, WithoutAFramePointerOnlyTheProvenX19IsNamed) {
  // Neither parent sets X29. The saved caller X29 cannot locate X19.
  // The source callback must take the inherited register explicitly.
  for (Parent P : {Parent::FrameAddress, Parent::BaseWithoutFramePointer,
                   Parent::WrittenInRange}) {
    SCOPED_TRACE(static_cast<int>(P));
    const std::string F = functionText(
        decompileHighC(makeImage(P, Handler::StoresThroughX19)), Funclet);
    ASSERT_FALSE(F.empty());
    EXPECT_EQ(F.find("arg1"), std::string::npos) << F;
    if (P == Parent::WrittenInRange) {
      EXPECT_EQ(F.find("parent_X19"), std::string::npos) << F;
      EXPECT_NE(F.find("__builtin_trap"), std::string::npos) << F;
      continue;
    }
    EXPECT_NE(F.find("parent_X19"), std::string::npos) << F;
    EXPECT_NE(F.find("parent_X19 = 99;"), std::string::npos) << F;
    EXPECT_EQ(F.find("__builtin_trap"), std::string::npos) << F;
  }
}

TEST(ARMSEHCallbackFrame, ACallbackAloneReadsTheConstantItsParentKeeps) {
  // x20 holds 5 throughout the range: the handler stores through 5, and
  // takes no frame it does not read.
  const std::string F = functionText(
      decompileHighC(makeImage(Parent::FramePointerArgumentAndConstant,
                               Handler::StoresThroughX20)),
      Funclet);
  ASSERT_FALSE(F.empty());
  EXPECT_EQ(F.find("__builtin_trap"), std::string::npos) << F;
  EXPECT_NE(F.find("= 99;"), std::string::npos) << F;
  EXPECT_EQ(F.find("arg1"), std::string::npos) << F;
}

TEST(ARMSEHCallbackFrame, ACallbackAloneKeepsItsParentsArgumentUnknown) {
  // x19 holds the parent's incoming x0, which nothing the runtime passes the
  // handler says.
  const std::string F = functionText(
      decompileHighC(makeImage(Parent::FramePointerArgumentAndConstant,
                               Handler::StoresThroughX19)),
      Funclet);
  ASSERT_FALSE(F.empty());
  EXPECT_NE(F.find("__builtin_trap"), std::string::npos) << F;
  EXPECT_EQ(F.find("arg1"), std::string::npos) << F;
}

TEST(ARMSEHCallbackFrame, ACallbackTheParentCallsKeepsItsArguments) {
  // The parent also calls the handler, with one argument: what its call
  // leaves in x1 is no frame.
  const std::string Source = decompileHighC(makeImage(
      Parent::FramePointerAndBaseCallsTheHandler, Handler::StoresThroughX19));
  const std::string F = functionText(Source, Funclet);
  ASSERT_FALSE(F.empty()) << Source;
  EXPECT_EQ(F.find("arg1"), std::string::npos) << F;
  EXPECT_NE(F.find("__builtin_trap"), std::string::npos) << F;
  EXPECT_TRUE(std::regex_search(parentText(Source),
                                std::regex(R"(sub_140001080\([^,()]*\);)")))
      << Source;
}

TEST(ARMSEHCallbackFrame, AThumbCallbackReadsTheProvenParentSlot) {
  // The parent pushed two words, allocated eight bytes and set r4 to
  // sp + 4. The source callback receives the parent's entry SP explicitly.
  BinaryImage Image = makeThumbImage();
  const std::string F = functionText(decompileHighC(Image), ThumbFunclet);
  ASSERT_FALSE(F.empty());
  EXPECT_NE(F.find("arg1 - 0xC"), std::string::npos) << F;
  EXPECT_NE(F.find("= 99;"), std::string::npos) << F;
  EXPECT_EQ(F.find("__builtin_trap"), std::string::npos) << F;

  // Replace add r4, sp, #4 with mov r4, r0. An incoming value supplies
  // no distance from the frame and must still fail closed.
  const uint16_t FromArgument = 0x4604;
  std::memcpy(Image.Segments.front().Data.data() + 4, &FromArgument,
              sizeof(FromArgument));
  const std::string Unknown = functionText(decompileHighC(Image), ThumbFunclet);
  ASSERT_FALSE(Unknown.empty());
  EXPECT_EQ(Unknown.find("arg1"), std::string::npos) << Unknown;
  EXPECT_NE(Unknown.find("__builtin_trap"), std::string::npos) << Unknown;
}

/// makeThumbImage's parent with a handler that has a frame of its own and
/// reads the parent's slot through r7, as xcpt4's MSVC ARM filters do:
/// `push {r4,lr}; ldr r3,[r7,#0x10]; movs r2,#99; str r2,[r3];
/// pop {r4,pc}`.  With \p ThroughR11 it reads `ldr.w r3,[r11,#-8]` instead,
/// and an unwind record of its own covers it.
BinaryImage makeThumbFramedHandlerImage(bool ThroughR11) {
  BinaryImage Img = makeThumbImage();
  const std::vector<uint16_t> Code =
      ThroughR11
          ? std::vector<uint16_t>{0xb510, 0xf85b, 0x3c08,
                                  0x2263, 0x601a, 0xbd10}
          : std::vector<uint16_t>{0xb510, 0x693b, 0x2263, 0x601a, 0xbd10};
  std::memcpy(Img.Segments.front().Data.data() + (ThumbFunclet - ThumbEntry),
              Code.data(), Code.size() * sizeof(uint16_t));
  if (ThroughR11) {
    ExceptionFunction Own;
    Own.CodeRange = {ThumbFunclet,
                     ThumbFunclet + Code.size() * sizeof(uint16_t)};
    Own.Encoding = ExceptionEncoding::ARM32Unpacked;
    Img.ExceptionMetadata.Functions.push_back(std::move(Own));
    Img.ExceptionMetadata.rebuildIndex();
  }
  return Img;
}

TEST(ARMSEHCallbackFrame, ACallbackAloneNamesNoSlotOfItsOwnThroughR7) {
  // r7 holds the parent's value, which the runtime restores: `[r7, #0x10]`
  // is no local of the handler's own, which nothing would assign.
  const std::string F = functionText(
      decompileHighC(makeThumbFramedHandlerImage(false)), ThumbFunclet);
  ASSERT_FALSE(F.empty());
  EXPECT_EQ(F.find("var_10"), std::string::npos) << F;
  EXPECT_NE(F.find("__builtin_trap"), std::string::npos) << F;
}

TEST(ARMSEHCallbackFrame, ACallbackAloneNamesNoSlotOfItsOwnThroughR11) {
  // The same through the frame pointer, in a handler with an unwind record.
  const std::string F = functionText(
      decompileHighC(makeThumbFramedHandlerImage(true)), ThumbFunclet);
  ASSERT_FALSE(F.empty());
  EXPECT_EQ(F.find("var_m8"), std::string::npos) << F;
  EXPECT_NE(F.find("__builtin_trap"), std::string::npos) << F;
}

TEST(ARMSEHFinallyBody, AThumbHandlerFillsTheClause) {
  const std::string P =
      parentText(decompileHighC(makeThumbImage()), "sub_401000(");
  ASSERT_FALSE(P.empty());
  EXPECT_NE(P.find("/* finally handler @ 0x401040 */"), std::string::npos) << P;
  EXPECT_NE(P.find("if (AbnormalTermination())"), std::string::npos) << P;
  const std::string Local = clearedLocal(P);
  ASSERT_FALSE(Local.empty()) << P;
  EXPECT_NE(P.find(Local + " = 99;"), std::string::npos) << P;
  EXPECT_EQ(P.find("unknown"), std::string::npos) << P;
}

} // namespace

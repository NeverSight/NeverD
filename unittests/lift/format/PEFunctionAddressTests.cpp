//===- PEFunctionAddressTests.cpp - Address-taken PE leaf entries
//----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Instruction boundaries and callable ownership for x64 PE/ELF code addresses.
//===----------------------------------------------------------------------===//

#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/FuncDetector.h"
#include "neverd/loader/FunctionDiscovery.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/Parallel.h"

#include "llvm/ADT/ScopeExit.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;

namespace {

BinaryImage peImage(size_t Size = 512) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  Img.Base = 0x401000;
  Img.Entry = Img.Base + 0x100;
  Segment Text;
  Text.VA = Img.Base;
  Text.Size = Size;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Size, 0xcc);
  Img.Segments.push_back(std::move(Text));
  Section Code;
  Code.Name = ".text";
  Code.VA = Img.Base;
  Code.Size = Size;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Img.Sections.push_back(std::move(Code));
  return Img;
}

void addressInsn(BinaryImage &Img, va_t Source, va_t Target) {
  auto *Bytes = Img.Segments[0].Data.data() + (Source - Img.Base);
  Bytes[0] = 0x48;
  Bytes[1] = 0x8d;
  Bytes[2] = 0x05; // lea rax, [rip+disp32]
  writeLE<int32_t>(Bytes + 3, static_cast<int32_t>(Target - (Source + 7)));
  Bytes[7] = 0xc3;
}

bool hasEntry(const std::vector<std::pair<va_t, std::string>> &Functions,
              va_t Address) {
  return std::any_of(Functions.begin(), Functions.end(),
                     [&](const auto &F) { return F.first == Address; });
}

TEST(X64FunctionAddresses, RelocatedNeighbourDoesNotExtendAnUnsizedLeaf) {
  auto Img = peImage();
  const va_t Next = Img.Entry + 0x10;
  // A compact .pdata index only bounds the search. Neither leaf has a row.
  Img.COFFPDataRecords.push_back({0x140, 0x150, 0x2000, 0x3000});
  auto *Code = Img.Segments.front().Data.data() + (Img.Entry - Img.Base);
  const uint8_t Integer[] = {0x48, 0x8b, 0x41, 0x18,
                             0xc3}; // mov rax,[rcx+24]; ret
  const uint8_t Floating[] = {0xf3, 0x0f, 0x10, 0x41, 0x20, 0xc3};
  std::copy(std::begin(Integer), std::end(Integer), Code);
  std::copy(std::begin(Floating), std::end(Floating), Code + 0x10);

  Segment Data;
  Data.VA = Img.Base + 0x1000;
  Data.Flags = SegmentFlags::Readable;
  Data.Size = sizeof(uint64_t);
  Data.Data.resize(Data.Size);
  writeLE<uint64_t>(Data.Data.data(), Next);
  Img.CodePtrRelocSlots.insert(Data.VA);
  Img.Segments.push_back(std::move(Data));

  Decoder Dec;
  ASSERT_TRUE(Dec.init(Img));
  auto HasNext = [&](va_t Start) {
    const LowFunc Func = CFGBuilder().build(Img, Dec, Start);
    return std::any_of(Func.Blocks.begin(), Func.Blocks.end(),
                       [&](const LowBlock &B) { return B.StartAddr == Next; });
  };
  EXPECT_FALSE(HasNext(Img.Entry));
  EXPECT_TRUE(HasNext(Next));

  // A precise owner changes the data pointer into a valid interior root.
  Img.KnownCodeRanges.emplace_back(Img.Entry, Next + sizeof(Floating));
  EXPECT_TRUE(HasNext(Img.Entry));
  Img.KnownCodeRanges.clear();

  // A real branch and a local address reference remain independent evidence.
  Code = Img.Segments.front().Data.data() + (Img.Entry - Img.Base);
  Code[0] = 0x74; // je Next
  Code[1] = 0x0e;
  Code[2] = 0xc3;
  EXPECT_TRUE(HasNext(Img.Entry));
  addressInsn(Img, Img.Entry, Next);
  EXPECT_TRUE(HasNext(Img.Entry));
}

TEST(X64FunctionAddresses, TakingADeclaredDispatchAddressPreservesItsEntry) {
  // A named function still has to decode. Taking its address in another
  // function cannot turn its indirect exit into a failed candidate probe.
  const auto Detect = [](bool Named, bool Referenced, bool Malformed) {
    auto Img = peImage();
    const va_t Target = Img.Base + 0x20;
    if (Referenced)
      addressInsn(Img, Img.Entry, Target);
    else
      Img.Segments.front().Data[Img.Entry - Img.Base] = 0xc3;
    auto *Body = Img.Segments.front().Data.data() + (Target - Img.Base);
    Body[0] = Malformed ? 0x0f : 0xff;
    Body[1] = Malformed ? 0x04 : 0xe0; // jmp rax
    Symbol Sym = Symbol::makeFunc(Target);
    Sym.IsBoundaryGuess = true;
    if (Named) {
      Sym.Name = "forward";
      Sym.Origin = NameOrigin::Stated;
    }
    Img.Symbols.push_back(std::move(Sym));
    Decoder Dec;
    if (!Dec.init(Img)) {
      ADD_FAILURE() << "decoder initialization";
      return false;
    }
    return hasEntry(FuncDetector().detect(Img, Dec), Target);
  };
  EXPECT_TRUE(Detect(true, false, false));
  EXPECT_TRUE(Detect(true, true, false));
  EXPECT_FALSE(Detect(false, true, false));
  EXPECT_FALSE(Detect(true, true, true));
}

TEST(X64FunctionAddresses, ALeafCallbackCanFollowTheFrameThatPassesIt) {
  enum class Case {
    Argument,
    Copy,
    NoRange,
    Partial,
    Handler,
    HandlerData,
    DeadCode,
    CutCall,
    Inside,
    NotAnArgument,
    Replaced,
    Truncated,
    OwnJump,
    IndirectJump,
    NoExit,
    Data,
    Continuation
  };
  for (Case Shape :
       {Case::Argument, Case::Copy, Case::NoRange, Case::Partial, Case::Handler,
        Case::HandlerData, Case::DeadCode, Case::CutCall, Case::Inside,
        Case::NotAnArgument, Case::Replaced, Case::Truncated, Case::OwnJump,
        Case::IndirectJump, Case::NoExit, Case::Data, Case::Continuation}) {
    SCOPED_TRACE(static_cast<int>(Shape));
    auto Img = peImage();
    const va_t Target = Img.Entry + 0x40;
    const va_t Callee = Img.Entry + 0x80;
    auto *Code = Img.Segments.front().Data.data() + (Img.Entry - Img.Base);
    // The next known entry is Callee. Target has no prologue or unwind row.
    const uint8_t Frame[] = {0x48, 0x83, 0xec, 0x28}; // sub rsp,40
    std::copy(std::begin(Frame), std::end(Frame), Code);
    if (Shape == Case::DeadCode)
      Code[0] = 0xc3;
    addressInsn(Img, Img.Entry + 4, Target);
    Code[6] = Shape == Case::Argument ? 0x0d : 0x05; // rcx or rax
    const uint8_t Call[] = {
        0x48, 0x89, 0xc1,            // mov rcx,rax
        0x31, 0xd2,                  // xor edx,edx
        0xe8, 0,    0,    0,    0,   // call Callee
        0x48, 0x83, 0xc4, 0x28, 0xc3 // add rsp,40; ret
    };
    std::copy(std::begin(Call), std::end(Call), Code + 11);
    writeLE<int32_t>(Code + 17, int32_t(Callee - (Img.Entry + 21)));
    if (Shape == Case::Argument)
      std::fill_n(Code + 11, 3, 0x90);
    if (Shape == Case::NotAnArgument)
      Code[13] = 0xc0; // mov rax,rax
    if (Shape == Case::Replaced)
      Code[15] = 0xc9; // xor ecx,ecx
    if (Shape == Case::Truncated)
      Code[11] = 0x90; // mov ecx,eax
    if (Shape == Case::OwnJump || Shape == Case::IndirectJump) {
      Code[25] = Shape == Case::OwnJump ? 0xeb : 0xff;
      Code[26] = Shape == Case::OwnJump ? 0x40 - 27 : 0xe0;
    }
    Code[Callee - Img.Entry] = 0xc3;
    auto *Leaf = Code + (Target - Img.Entry);
    Leaf[0] = 0x31;
    Leaf[1] = 0xc0;
    Leaf[2] = Shape == Case::NoExit ? 0x0f : 0xc3;
    Leaf[3] = 0x04;
    if (Shape == Case::Data)
      Img.DataInCode.insert(Target);
    if (Shape == Case::Continuation)
      Img.ContinuationCodeStarts.insert(Target);
    if (Shape != Case::NoRange) {
      auto &F = Img.ExceptionMetadata.Functions.emplace_back();
      F.Encoding = ExceptionEncoding::X64UnwindV1;
      const bool Jump = Shape == Case::OwnJump || Shape == Case::IndirectJump;
      F.CodeRange = {Img.Entry, Shape == Case::Inside
                                    ? Target + 3
                                    : Img.Entry + (Jump ? 27 : 26)};
      if (Shape == Case::Partial)
        F.ParseStatus = ExceptionParseStatus::Partial;
      if (Shape == Case::Handler)
        F.UnwindFlags = 1;
      if (Shape == Case::HandlerData)
        F.HandlerDataVA = Img.Base + 0x4000;
      if (Shape == Case::CutCall)
        F.CodeRange.End = Img.Entry + 20;
      Img.ExceptionMetadata.rebuildIndex();
    }
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Img));
    EXPECT_EQ(hasEntry(FuncDetector().detect(Img, Dec), Target),
              Shape == Case::Argument || Shape == Case::Copy);
  }
}

TEST(X64FunctionAddresses, TheCalleeCallsThroughTheOutgoingStackWord) {
  enum Change {
    Fifth,
    Sixth,
    ProtectedCaller,
    WrongWord,
    Home,
    Unaligned,
    Partial,
    Overwrite,
    OtherSource,
    StoreThroughAlias,
    OffsetChanged,
    ShortCall,
    NoCall,
    UnknownHandler,
    Continuation,
    Incomplete,
    NoReturn,
    TooSmall,
    BadPush,
    BadAlloc,
    Index,
    Address32,
    SegmentOverride,
    CutScope,
    Count
  };
  for (int I = Fifth; I != Count; ++I) {
    const auto Edit = static_cast<Change>(I);
    SCOPED_TRACE(Edit);
    auto Img = peImage();
    const va_t Target = Img.Entry + 0x40;
    const va_t Callee = Img.Entry + 0x80;
    auto *Code = Img.Segments.front().Data.data() + (Img.Entry - Img.Base);
    const uint8_t Frame[] = {0x48, 0x83, 0xec, 0x38}; // sub rsp,56
    std::copy(std::begin(Frame), std::end(Frame), Code);
    addressInsn(Img, Img.Entry + 4, Target);
    uint8_t Send[] = {
        0x48, 0x89, 0x44, 0x24, 32,  // mov [rsp+32],rax
        0xb8, 1,    0,    0,    0,   // mov eax,1
        0xe8, 0,    0,    0,    0,   // call Callee
        0x48, 0x83, 0xc4, 0x38, 0xc3 // add rsp,56; ret
    };
    if (Edit == Sixth)
      Send[4] = 40;
    if (Edit == Home)
      Send[4] = 24;
    if (Edit == Unaligned)
      Send[4] = 33;
    if (Edit == Partial)
      Send[0] = 0x90; // mov [rsp+32],eax
    if (Edit == OtherSource)
      Send[2] = 0x54; // mov [rsp+32],rdx
    if (Edit == Overwrite) {
      const uint8_t Byte[] = {0xc6, 0x44, 0x24, 39, 0};
      std::copy(std::begin(Byte), std::end(Byte), Send + 5);
    }
    writeLE<int32_t>(Send + 11, int32_t(Callee - (Img.Entry + 26)));
    std::copy(std::begin(Send), std::end(Send), Code + 11);
    auto *Leaf = Code + (Target - Img.Entry);
    Leaf[0] = 0x31;
    Leaf[1] = 0xc0;
    Leaf[2] = Edit == NoReturn ? 0xcc : 0xc3;
    // The return PC, a saved register and 32 local bytes separate the two
    // RSP values. The caller's fifth argument is now at RSP+80.
    uint8_t Receive[] = {
        0x53,                              // push rbx
        0x48, 0x83, 0xec, 32,              // sub rsp,32
        0x48, 0x89, 0x4c, 0x24, 8,         // mov [rsp+8],rcx
        0xff, 0x54, 0x24, 80,              // call [rsp+80]
        0x48, 0x83, 0xc4, 32,   0x5b, 0xc3 // add rsp,32; pop rbx; ret
    };
    if (Edit == Sixth || Edit == WrongWord)
      Receive[13] = 88;
    if (Edit == Home || Edit == Unaligned)
      Receive[13] = Send[4] + 48;
    if (Edit == StoreThroughAlias)
      Receive[9] = 79;
    if (Edit == OffsetChanged)
      Receive[4] = 48;
    if (Edit == NoCall)
      Receive[11] = 0x64; // jmp [rsp+80]
    if (Edit == Index)
      Receive[12] = 0x44; // call [rsp+rax*2+80]
    if (Edit == Address32 || Edit == SegmentOverride) {
      std::fill_n(Receive + 5, 4, 0x90);
      Receive[9] = Edit == Address32 ? 0x67 : 0x65;
    }
    std::copy(std::begin(Receive), std::end(Receive),
              Code + (Callee - Img.Entry));
    auto &F = Img.ExceptionMetadata.Functions.emplace_back();
    F.Encoding = ExceptionEncoding::X64UnwindV1;
    F.CodeRange = {Img.Entry, Img.Entry + 11 + sizeof(Send)};
    F.PrologueSize = sizeof(Frame);
    auto &Space = F.UnwindOperations.emplace_back();
    Space.Kind = UnwindOperationKind::AllocateSmall;
    Space.StackOffset = Edit == TooSmall ? 32 : 56;
    Space.CodeOffset = F.PrologueSize;
    if (Edit == ProtectedCaller || Edit == Continuation ||
        Edit == UnknownHandler || Edit == CutScope) {
      F.UnwindFlags = 3;
      F.Personality = Edit == UnknownHandler
                          ? ExceptionPersonality::Unknown
                          : ExceptionPersonality::CSpecificHandler;
      F.PersonalityVA = Callee + 32;
      F.HandlerDataVA = Img.Base + 0x4000;
      auto &Scope = F.SEH.emplace().Scopes.emplace_back();
      Scope.GuardedRange = {Img.Entry + 21, Img.Entry + 26};
      Scope.FilterOrFinallyVA = Callee + 48;
      Scope.HandlerVA = Edit == Continuation ? Target : Img.Entry + 26;
      Scope.ContinuationVA = Scope.HandlerVA;
      if (Edit == CutScope)
        Scope.GuardedRange.End = Target;
    }
    auto &G = Img.ExceptionMetadata.Functions.emplace_back();
    G.Encoding = ExceptionEncoding::X64UnwindV1;
    G.CodeRange = {Callee, Callee + (Edit == ShortCall ? 13 : sizeof(Receive))};
    G.PrologueSize = 5;
    auto &Alloc = G.UnwindOperations.emplace_back();
    Alloc.Kind = UnwindOperationKind::AllocateSmall;
    Alloc.StackOffset = Edit == BadAlloc ? 40 : 32;
    Alloc.CodeOffset = 5;
    auto &Push = G.UnwindOperations.emplace_back();
    Push.Kind = UnwindOperationKind::PushNonVolatile;
    Push.CodeOffset = 1;
    Push.Register = Edit == BadPush ? 7 : 3;
    if (Edit == Incomplete)
      G.ParseStatus = ExceptionParseStatus::Partial;
    Img.ExceptionMetadata.rebuildIndex();
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Img));
    EXPECT_EQ(hasEntry(FuncDetector().detect(Img, Dec), Target),
              Edit == Fifth || Edit == Sixth || Edit == ProtectedCaller);
  }
}

TEST(X64FunctionAddresses, AGuardedCallKeepsThePointerLoadedFromTheStack) {
  enum Change {
    Checked,
    Copied,
    Straight,
    Clobber,
    LowByte,
    Truncate,
    WrongSlot,
    WrongTest,
    PartialTest,
    WrongJump,
    Backward,
    Intervening,
    ClippedCall,
    WrongTarget,
    Count
  };
  for (int I = Checked; I != Count; ++I) {
    const auto Edit = static_cast<Change>(I);
    SCOPED_TRACE(Edit);
    auto Img = peImage();
    const va_t Target = Img.Entry + 0x40;
    const va_t Callee = Img.Entry + 0x80;
    auto *Code = Img.Segments.front().Data.data() + (Img.Entry - Img.Base);
    const auto Frame = [&](va_t Entry, size_t Length) {
      auto &F = Img.ExceptionMetadata.Functions.emplace_back();
      F.Encoding = ExceptionEncoding::X64UnwindV1;
      F.CodeRange = {Entry, Entry + Length};
      F.PrologueSize = 4;
      auto &Alloc = F.UnwindOperations.emplace_back();
      Alloc.Kind = UnwindOperationKind::AllocateSmall;
      Alloc.CodeOffset = F.PrologueSize;
      Alloc.StackOffset = 40;
    };
    uint8_t Send[] = {
        0x48, 0x83, 0xec, 40,              // sub rsp,40
        0x48, 0x8d, 0x05, 0,    0,   0, 0, // lea rax,[rip+...]
        0x48, 0x89, 0x44, 0x24, 32,        // mov [rsp+32],rax
        0xe8, 0,    0,    0,    0,         // call Callee
        0x48, 0x83, 0xc4, 40,   0xc3       // add rsp,40; ret
    };
    writeLE<int32_t>(Send + 7, int32_t(Target - (Img.Entry + 11)));
    writeLE<int32_t>(Send + 17, int32_t(Callee - (Img.Entry + 21)));
    std::copy(std::begin(Send), std::end(Send), Code);
    Frame(Img.Entry, sizeof(Send));
    const uint8_t Leaf[] = {0x89, 0xc8, 0xc3}; // mov eax,ecx; ret
    std::copy(std::begin(Leaf), std::end(Leaf), Code + (Target - Img.Entry));
    uint8_t Receive[] = {
        0x48, 0x83, 0xec, 40,        // sub rsp,40
        0x48, 0x8b, 0x44, 0x24, 80,  // mov rax,[rsp+80]
        0x48, 0x85, 0xc0,            // test rax,rax
        0x74, 9,                     // je done
        0x49, 0x89, 0xc3,            // mov r11,rax
        0x48, 0x89, 0xc8,            // mov rax,rcx
        0x41, 0xff, 0xd3,            // call r11
        0x48, 0x83, 0xc4, 40,   0xc3 // done: add rsp,40; ret
    };
    if (Edit == Checked) {
      std::fill_n(Receive + 14, 7, 0x90);
      Receive[22] = 0xd0; // call rax
    }
    if (Edit == Straight)
      std::fill_n(Receive + 9, 5, 0x90);
    if (Edit == Clobber) {
      Receive[17] = 0x49;
      Receive[19] = 0xcb; // mov r11,rcx
    }
    if (Edit == LowByte) {
      Receive[17] = 0x41;
      Receive[18] = 0xb3;
      Receive[19] = 0; // mov r11b,0
    }
    if (Edit == Truncate)
      Receive[14] = 0x41; // mov r11d,eax
    if (Edit == WrongSlot)
      Receive[8] = 88;
    if (Edit == WrongTest)
      Receive[11] = 0xc9; // test rcx,rcx
    if (Edit == PartialTest)
      Receive[9] = 0x90; // test eax,eax
    if (Edit == WrongJump)
      Receive[12] = 0x75; // jne done
    if (Edit == Backward)
      Receive[13] = uint8_t(-10);
    if (Edit == Intervening)
      Receive[13] = 3;
    if (Edit == ClippedCall)
      Receive[13] = 8;
    if (Edit == WrongTarget)
      Receive[22] = 0xd2; // call r10
    std::copy(std::begin(Receive), std::end(Receive),
              Code + (Callee - Img.Entry));
    Frame(Callee, sizeof(Receive));
    Img.ExceptionMetadata.rebuildIndex();
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Img));
    EXPECT_EQ(hasEntry(FuncDetector().detect(Img, Dec), Target),
              Edit == Checked || Edit == Copied || Edit == Straight);
  }
}

TEST(X64FunctionAddresses, RequiresPointerInstructionOwnershipAndCallableExit) {
  enum class Shape {
    Before,
    After,
    ExtendedRegister,
    ExtraPrefix,
    OwnLabel,
    KnownInterior,
    Continuation,
    DataTarget,
    NonExecutableTarget,
    NonExecutableSource,
    TruncatedSource,
    EmbeddedInstruction,
    NarrowDestination,
    NarrowAddress,
    InvalidBody,
    TrapBody,
    CycleBody,
    IndirectOnlyBody,
    ELF,
    MachO,
    Raw,
    Relocatable
  };
  const auto PreviousWorkers = workerThreadOverride().load();
  setWorkerThreadCount(1);
  auto RestoreWorkers =
      llvm::scope_exit([&] { setWorkerThreadCount(PreviousWorkers); });
  for (BinaryFormat Format : {BinaryFormat::COFF, BinaryFormat::ELF})
    for (Shape Form : {Shape::Before,
                       Shape::After,
                       Shape::ExtendedRegister,
                       Shape::ExtraPrefix,
                       Shape::OwnLabel,
                       Shape::KnownInterior,
                       Shape::Continuation,
                       Shape::DataTarget,
                       Shape::NonExecutableTarget,
                       Shape::NonExecutableSource,
                       Shape::TruncatedSource,
                       Shape::EmbeddedInstruction,
                       Shape::NarrowDestination,
                       Shape::NarrowAddress,
                       Shape::InvalidBody,
                       Shape::TrapBody,
                       Shape::CycleBody,
                       Shape::IndirectOnlyBody,
                       Shape::ELF,
                       Shape::MachO,
                       Shape::Raw,
                       Shape::Relocatable}) {
      SCOPED_TRACE(static_cast<unsigned>(Form));
      SCOPED_TRACE(static_cast<unsigned>(Format));
      BinaryImage Img = peImage();
      Img.Format = Format;
      const va_t Source = Img.Entry;
      va_t Target = Img.Base + 0x20;
      if (Form == Shape::After) {
        Target = Img.Base + 0x180;
        Img.Symbols.push_back(Symbol::makeFunc(Img.Base + 0x140, 1));
        Img.Segments[0].Data[0x140] = 0xc3;
      } else if (Form == Shape::OwnLabel) {
        Target = Source + 8;
      }
      addressInsn(Img, Source, Target);
      auto *Body = Img.Segments[0].Data.data() + (Target - Img.Base);
      Body[0] = 0x31; // xor eax,eax; ret: a stackless leaf with no prologue
      Body[1] = 0xc0;
      Body[2] = 0xc3;
      auto *Code = Img.Segments[0].Data.data() + (Source - Img.Base);
      switch (Form) {
      case Shape::ExtendedRegister:
        Code[0] = 0x4c; // lea r8,[rip+disp32]
        break;
      case Shape::ExtraPrefix:
        addressInsn(Img, Source + 1, Target);
        Code[0] = 0x66;
        break;
      case Shape::KnownInterior:
        Img.KnownCodeRanges = {{Target - 16, Target + 16}};
        break;
      case Shape::Continuation:
        Img.ContinuationCodeStarts.insert(Target);
        break;
      case Shape::DataTarget:
        Img.DataInCode.insert(Target);
        break;
      case Shape::NonExecutableTarget:
      case Shape::NonExecutableSource: {
        Section Data;
        Data.Name = ".data";
        Data.VA = Form == Shape::NonExecutableTarget ? Target : Source;
        Data.Size = 8;
        Data.Flags = SegmentFlags::Readable;
        Img.Sections.insert(Img.Sections.begin(), std::move(Data));
        break;
      }
      case Shape::TruncatedSource:
        Img.Sections[0].Size = Source - Img.Base + 6;
        break;
      case Shape::EmbeddedInstruction:
        // The apparent LEA is inside movabs's immediate, not an instruction.
        addressInsn(Img, Source + 2, Target);
        Code[0] = 0x48;
        Code[1] = 0xb8;
        Code[10] = 0xc3;
        break;
      case Shape::NarrowDestination:
        Code[0] = 0x8d; // lea eax, [rip+disp32]
        Code[1] = 0x05;
        writeLE<int32_t>(Code + 2, static_cast<int32_t>(Target - (Source + 6)));
        Code[6] = 0xc3;
        break;
      case Shape::NarrowAddress:
        addressInsn(Img, Source + 1, Target);
        Code[0] = 0x67; // lea rax, [eip+disp32]
        break;
      case Shape::InvalidBody:
        Body[0] = 0x0f;
        Body[1] = 0x04;
        break;
      case Shape::TrapBody:
        Body[0] = 0xcc;
        break;
      case Shape::CycleBody:
        Body[0] = 0xeb;
        Body[1] = 0xfe;
        break;
      case Shape::IndirectOnlyBody:
        Body[0] = 0xff;
        Body[1] = 0xe0; // jmp rax: no independently known callable exit
        break;
      case Shape::ELF:
        Img.Format = BinaryFormat::ELF;
        break;
      case Shape::MachO:
        Img.Format = BinaryFormat::MachO;
        break;
      case Shape::Raw:
        Img.Format = BinaryFormat::Raw;
        break;
      case Shape::Relocatable:
        Img.IsRelocatable = true;
        break;
      default:
        break;
      }
      Decoder Dec;
      ASSERT_TRUE(Dec.init(Img));
      const auto Functions = FuncDetector().detect(Img, Dec);
      EXPECT_EQ(hasEntry(Functions, Target),
                Form == Shape::Before || Form == Shape::After ||
                    Form == Shape::ExtendedRegister || Form == Shape::Raw ||
                    Form == Shape::ELF);
    }
}

// MSVC's `__debugbreak()` in a leaf callback leaves one `int3` that a
// conditional branch jumps over, and the padding scan guesses a function
// start past it. The callback, whose address a `lea` takes, reaches its own
// return there: it is an entry, and the guess inside it is none.
TEST(X64FunctionAddresses, AForwarderThroughAWritableWordIsACallback) {
  // `jmp [pointer]` is all of a function that tail-calls through a pointer
  // the program sets.  Taking its address then names a function.  A word the
  // loader binds, one in code or in constants, and an indexed table say
  // nothing about where the jump goes, or are described by other evidence.
  enum class Word { Written, Constant, Code, Imported, Indexed, Outside };
  const auto Detect = [](Word Kind) {
    BinaryImage Img = peImage();
    const va_t Target = Img.Base + 0x20;
    const va_t Slot = Kind == Word::Code      ? Img.Base + 0x180
                      : Kind == Word::Outside ? Img.Base + 0x9000
                                              : Img.Base + 0x1000;
    const SegmentFlags DataFlags =
        Kind == Word::Constant
            ? SegmentFlags::Readable
            : SegmentFlags::Readable | SegmentFlags::Writable;
    Segment Data;
    Data.VA = Img.Base + 0x1000;
    Data.Size = 0x40;
    Data.Flags = DataFlags;
    Data.Data.assign(0x40, 0);
    Img.Segments.push_back(std::move(Data));
    Section Named;
    Named.Name = ".data";
    Named.VA = Img.Base + 0x1000;
    Named.Size = 0x40;
    Named.Flags = DataFlags;
    Img.Sections.push_back(std::move(Named));
    if (Kind == Word::Imported)
      Img.Imports.push_back({"extern", "bound", 0, Slot});
    addressInsn(Img, Img.Entry, Target);
    auto *Body = Img.Segments.front().Data.data() + (Target - Img.Base);
    if (Kind == Word::Indexed) {
      const uint8_t Table[] = {0xff, 0x24, 0xc5}; // jmp [rax*8+disp32]
      std::copy(std::begin(Table), std::end(Table), Body);
      writeLE<int32_t>(Body + 3, static_cast<int32_t>(Slot));
    } else {
      Body[0] = 0xff;
      Body[1] = 0x25; // jmp [rip+disp32]
      writeLE<int32_t>(Body + 2, static_cast<int32_t>(Slot - (Target + 6)));
    }
    Decoder Dec;
    if (!Dec.init(Img)) {
      ADD_FAILURE() << "decoder initialization";
      return false;
    }
    return hasEntry(FuncDetector().detect(Img, Dec), Target);
  };
  EXPECT_TRUE(Detect(Word::Written));
  EXPECT_FALSE(Detect(Word::Constant));
  EXPECT_FALSE(Detect(Word::Code));
  EXPECT_FALSE(Detect(Word::Imported));
  EXPECT_FALSE(Detect(Word::Indexed));
  EXPECT_FALSE(Detect(Word::Outside));
}

TEST(X64FunctionAddresses, ADebugBreakInACallbackIsNoFunctionBoundary) {
  const auto PreviousWorkers = workerThreadOverride().load();
  auto RestoreWorkers =
      llvm::scope_exit([&] { setWorkerThreadCount(PreviousWorkers); });
  for (unsigned Workers : {1u, 4u}) {
    SCOPED_TRACE(Workers);
    setWorkerThreadCount(Workers);
    auto Img = peImage();
    const va_t Target = Img.Base + 0x20;
    addressInsn(Img, Img.Entry, Target);
    const uint8_t Body[] = {
        0x0f, 0xb6, 0x05, 0x40, 0, 0, 0, // movzx eax, byte [rip+0x40]
        0x85, 0xc0,                      // test eax, eax
        0x74, 0x01,                      // je +1, over the break
        0xcc,                            // int3
        0x48, 0x8b, 0x05, 0x30, 0, 0, 0, // mov rax, [rip+0x30]
        0x48, 0x6b, 0x00, 0x2b,          // imul rax, [rax], 0x2b
        0xc3};                           // ret
    std::copy(std::begin(Body), std::end(Body),
              Img.Segments[0].Data.begin() + (Target - Img.Base));
    scanPaddingBoundaries(Img);
    const va_t PastBreak = Target + 12;
    ASSERT_TRUE(Img.boundaryGuessFunctionStarts().count(PastBreak));
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Img));
    const auto Functions = FuncDetector().detect(Img, Dec);
    EXPECT_TRUE(hasEntry(Functions, Target));
    EXPECT_FALSE(hasEntry(Functions, PastBreak));
  }
}

TEST(ELFFunctionAddresses, AddressTakenBodyOwnsPaddingAndDataPointerGuesses) {
  const auto PreviousWorkers = workerThreadOverride().load();
  auto RestoreWorkers =
      llvm::scope_exit([&] { setWorkerThreadCount(PreviousWorkers); });
  for (unsigned Workers : {1u, 4u}) {
    SCOPED_TRACE(Workers);
    setWorkerThreadCount(Workers);
    auto Img = peImage();
    Img.Format = BinaryFormat::ELF;
    const va_t Target = Img.Base + 0x20;
    addressInsn(Img, Img.Entry, Target);
    // An original assembly fixture: the callable entry has no conventional
    // prologue or unwind row. Operand bytes are not INT3 padding.
    const uint8_t Body[] = {0xf3, 0x0f, 0x1e, 0xfa, // endbr64
                            0x50,                   // push rax
                            0x48, 0xb8, 0xcd, 0xcc, 0xcc, 0xcc, 0xcc,
                            0xcc, 0xcc, 0xcc, 0x48, 0xf7, 0xe2, // mul rdx
                            0x48, 0x83, 0xe0, 7,                // and rax,7
                            0x58, 0xc3};                        // pop rax; ret
    std::copy(std::begin(Body), std::end(Body),
              Img.Segments[0].Data.begin() + 0x20);
    scanPaddingBoundaries(Img);
    auto Guess = Symbol::makeFunc(Target + 18);
    Guess.IsBoundaryGuess = true; // An unrelocated data word names this row.
    Img.Symbols.push_back(Guess);
    const auto Guesses = Img.boundaryGuessFunctionStarts();
    ASSERT_TRUE(Guesses.count(Target + 15));
    ASSERT_TRUE(Guesses.count(Target + 18));
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Img));
    const auto Functions = FuncDetector().detect(Img, Dec);
    EXPECT_TRUE(hasEntry(Functions, Target));
    EXPECT_FALSE(hasEntry(Functions, Target + 15));
    EXPECT_FALSE(hasEntry(Functions, Target + 18));
    EXPECT_EQ(FuncDetector().detect(Img, Dec), Functions);
  }
}

TEST(X64FunctionAddresses, ReferencedIBTEntryCanOutgrowTheCandidateProbe) {
  for (BinaryFormat Format : {BinaryFormat::COFF, BinaryFormat::ELF})
    for (unsigned Shape = 0; Shape != 9; ++Shape) {
      SCOPED_TRACE(Shape);
      SCOPED_TRACE(static_cast<unsigned>(Format));
      auto Img = peImage(1024);
      Img.Format = Format;
      Img.Entry = Img.Base + 0x300;
      const va_t Target = Img.Base + 0x20;
      addressInsn(Img, Img.Entry, Target);
      auto &Code = Img.Segments[0].Data;
      const uint8_t Marker[] = {0xf3, 0x0f, 0x1e, 0xfa};
      std::copy(std::begin(Marker), std::end(Marker), Code.begin() + 0x20);
      // A complete body beyond the bounded candidate probe. Discovery must
      // retain the external reference plus entry marker for the formal audit.
      std::fill(Code.begin() + 0x24, Code.begin() + 0x180, 0x90);
      Code[0x180] = 0xc3;
      switch (Shape) {
      case 1:
        Code[0x20] = 0x90; // no marker
        Code[0x21] = Code[0x22] = Code[0x23] = 0x90;
        break;
      case 2:
        Code[0x23] = 0xfb; // ENDBR32 does not mark a 64-bit entry
        break;
      case 3:
        Code[0x24] = 0x0f;
        Code[0x25] = 0x04; // marker cannot override a definite decode failure
        break;
      case 4:
        Img.KnownCodeRanges = {{Target - 8, Target + 8}};
        break;
      case 5:
        Img.DataInCode.insert(Target);
        break;
      case 6:
        Img.ContinuationCodeStarts.insert(Target);
        break;
      case 7:
      case 8:
        if (Shape == 8) {
          auto Guess = Symbol::makeFunc(Target);
          Guess.IsBoundaryGuess = true;
          Img.Symbols.push_back(Guess);
        }
        Img.Entry = Img.Base + 8;
        addressInsn(Img, Img.Entry, Target); // the namer's own possible label
        addressInsn(Img, Img.Base + 0x300, Img.Base + 8);
        break;
      }
      Decoder Dec;
      ASSERT_TRUE(Dec.init(Img));
      EXPECT_EQ(hasEntry(FuncDetector().detect(Img, Dec), Target), Shape == 0);
    }
}

TEST(X64FunctionAddresses,
     InteriorRefutationPreservesIndependentEntryEvidence) {
  for (BinaryFormat Format : {BinaryFormat::COFF, BinaryFormat::ELF})
    for (unsigned Evidence = 0; Evidence != 5; ++Evidence) {
      SCOPED_TRACE(static_cast<unsigned>(Format));
      SCOPED_TRACE(Evidence);
      auto Img = peImage();
      Img.Format = Format;
      auto &Code = Img.Segments[0].Data;
      const va_t Interior = Img.Entry + 10;
      // movabs rax,imm64; xor eax,eax; ret. A padding guess starts exactly
      // where the image entry falls through, without being a separate call.
      Code[0x100] = 0x48;
      Code[0x101] = 0xb8;
      Code[0x102] = 0xcd;
      Code[0x10a] = 0x31;
      Code[0x10b] = 0xc0;
      Code[0x10c] = 0xc3;
      scanPaddingBoundaries(Img);
      ASSERT_TRUE(Img.boundaryGuessFunctionStarts().count(Interior));
      switch (Evidence) {
      case 1:
        Img.Symbols.push_back(Symbol::makeFunc(Interior, 3));
        break;
      case 2:
        Code[0x20] = 0xe8;
        writeLE<int32_t>(Code.data() + 0x21, Interior - (Img.Base + 0x25));
        Code[0x25] = 0xc3;
        break;
      case 3:
        addressInsn(Img, Img.Base + 0x20, Interior);
        Img.Symbols.push_back(Symbol::makeFunc(Img.Base + 0x20, 8));
        break;
      case 4:
        Code[0x20] = 0xc3;
        writeLE<uint64_t>(Code.data() + 0x40, Interior);
        Img.CodePtrRelocSlots.insert(Img.Base + 0x40);
        Img.DataInCode.insert(Img.Base + 0x40);
        break;
      }
      Decoder Dec;
      ASSERT_TRUE(Dec.init(Img));
      const auto Found = FuncDetector().detect(Img, Dec);
      EXPECT_EQ(hasEntry(Found, Interior), Evidence != 0);
      EXPECT_EQ(FuncDetector().detect(Img, Dec), Found);
    }
}

TEST(X64FunctionAddresses, UnprovedControlFlowCannotRefuteAnEntry) {
  for (BinaryFormat Format : {BinaryFormat::COFF, BinaryFormat::ELF})
    for (unsigned Transfer = 0; Transfer != 4; ++Transfer) {
      SCOPED_TRACE(static_cast<unsigned>(Format));
      SCOPED_TRACE(Transfer);
      auto Img = peImage();
      Img.Format = Format;
      auto &Code = Img.Segments[0].Data;
      const va_t Target = Img.Entry + 10;
      Code[0x10a] = 0x31;
      Code[0x10b] = 0xc0;
      Code[0x10c] = 0xc3;
      auto Guess = Symbol::makeFunc(Target);
      Guess.IsBoundaryGuess = true;
      Img.Symbols.push_back(Guess);
      switch (Transfer) {
      case 0:
        Code[0x100] = 0xeb;
        Code[0x101] = 8; // a possible tail jump
        break;
      case 1:
        std::fill(Code.begin() + 0x100, Code.begin() + 0x105, 0x90);
        Code[0x105] = 0xe8;
        writeLE<int32_t>(Code.data() + 0x106, (Img.Base + 0x20) - Target);
        Code[0x20] = 0xc3; // the caller's return behavior is not a proof
        break;
      case 2:
        Code[0x100] = 0xc3; // the guess is unreachable from this entry
        break;
      case 3:
        Code[0x100] = 0xff;
        Code[0x101] = 0xe0; // unresolved computed branch
        break;
      }
      Decoder Dec;
      ASSERT_TRUE(Dec.init(Img));
      EXPECT_TRUE(hasEntry(FuncDetector().detect(Img, Dec), Target));
    }
}

TEST(X64FunctionAddresses, PieceBoundariesAndCancellationPreserveOneSweep) {
  const auto PreviousWorkers = workerThreadOverride().load();
  auto RestoreWorkers =
      llvm::scope_exit([&] { setWorkerThreadCount(PreviousWorkers); });
  for (BinaryFormat Format : {BinaryFormat::COFF, BinaryFormat::ELF}) {
    SCOPED_TRACE(static_cast<unsigned>(Format));
    constexpr size_t TextSize = 512 * 1024;
    BinaryImage Original = peImage(TextSize);
    Original.Format = Format;
    Original.Segments[0].Data[0x100] = 0xc3;
    std::vector<va_t> Expected, Embedded;
    for (size_t Boundary = 16 * 1024; Boundary < TextSize;
         Boundary += 16 * 1024) {
      const va_t Source = Original.Base + Boundary;
      const va_t Fake = Original.Base + 0x200 + Embedded.size() * 8;
      const va_t Real = Original.Base + 0x400 + Expected.size() * 8;
      Embedded.push_back(Fake);
      Expected.push_back(Real);
      Original.Segments[0].Data[Fake - Original.Base] = 0xc3;
      Original.Segments[0].Data[Real - Original.Base] = 0xc3;
      // Every nominal piece boundary lands in a movabs immediate spelling LEA.
      // Joining must discard that independent piece's false instruction.
      addressInsn(Original, Source, Fake);
      auto *At = Original.Segments[0].Data.data() + Boundary;
      At[-2] = 0x48;
      At[-1] = 0xb8;
      At[8] = 0xc3;
      addressInsn(Original, Source + 16, Real);
      Original.Symbols.push_back(Symbol::makeFunc(Source - 2, 11));
      Original.Symbols.push_back(Symbol::makeFunc(Source + 16, 8));
      // A nested sweep ending inside an instruction may not fabricate a LEA.
      Original.KnownCodeRanges.emplace_back(Source - 2, Source + 5);
    }
    std::vector<std::pair<va_t, std::string>> Baseline;
    for (unsigned Workers : {1u, 2u, 4u, 16u}) {
      SCOPED_TRACE(Workers);
      setWorkerThreadCount(Workers);
      auto Img = Original;
      Decoder Dec;
      ASSERT_TRUE(Dec.init(Img));
      Dec.setDetail(false);
      Dec.setText(false);
      FuncDetector Detector;
      std::atomic<unsigned> Checks{0};
      EXPECT_FALSE(Detector.detect(Img, Dec,
                                   [&] { return Checks.fetch_add(1) >= 512; }));
      EXPECT_TRUE(Img.VerifiedFunctionEntries.empty());
      EXPECT_FALSE(Dec.detailEnabled());
      EXPECT_FALSE(Dec.textEnabled());
      const auto Functions = Detector.detect(Img, Dec);
      for (va_t Target : Expected)
        EXPECT_TRUE(hasEntry(Functions, Target));
      for (va_t Target : Embedded)
        EXPECT_FALSE(hasEntry(Functions, Target));
      if (Workers == 1)
        Baseline = Functions;
      else
        EXPECT_EQ(Functions, Baseline);
    }
  }
}

} // namespace

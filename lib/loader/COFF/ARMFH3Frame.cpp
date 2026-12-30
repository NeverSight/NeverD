//===- ARMFH3Frame.cpp - Microsoft ARM C++ frames -------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A catch may access the body of its parent's frame through a nonvolatile
/// register. Relate the entry instruction, unwind codes and FH3 records
/// before projecting that register into a callback argument.
//===----------------------------------------------------------------------===//

#include "neverd/loader/COFF/ARMFH3Frame.h"

#include "neverd/Limits.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/COFFUnwindARM.h"
#include "neverd/loader/COFF/MsvcCxxStates.h"
#include "neverd/loader/COFF/RTTI.h"
#include "neverd/loader/COFF/RuntimeProviders.h"
#include "neverd/loader/DirectBranch.h"
#include "neverd/object/COFFThumbMove.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/BranchEncoding.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <set>
#include <vector>

namespace neverd::coff_loader {

// A lookup by containing range may pick the smaller of two records at
// the same address. Neither is authoritative for a direct catch return.
const ExceptionFunction *armFH3Entry(const ExceptionInfo &Table, va_t Entry) {
  const auto &Index = Table.FunctionIndex;
  const auto &Functions = Table.Functions;
  if (Index.size() != Functions.size())
    return nullptr;
  auto It = std::partition_point(Index.begin(), Index.end(), [&](size_t I) {
    return I < Functions.size() && Functions[I].CodeRange.Begin < Entry;
  });
  if (It == Index.end() || *It >= Functions.size())
    return nullptr;
  const auto &Found = Functions[*It++];
  if (Found.CodeRange.Begin != Entry ||
      (It != Index.end() &&
       (*It >= Functions.size() || Functions[*It].CodeRange.Begin == Entry)))
    return nullptr;
  return &Found;
}

const ExceptionFunction *armFH3Catch(const BinaryImage &Image,
                                     const ExceptionFunction &Parent,
                                     va_t Entry) {
  const auto Encoding = Image.Arch == Arch::ARM
                            ? ExceptionEncoding::ARM32Unpacked
                            : ExceptionEncoding::ARM64Unpacked;
  const auto *Handler = armFH3Entry(Image.ExceptionMetadata, Entry);
  if ((Image.Arch != Arch::AArch64 && Image.Arch != Arch::ARM) ||
      Parent.Encoding != Encoding || !Parent.Cxx ||
      !Parent.Cxx->NativeFuncInfoVA ||
      Parent.Cxx->NativeEncoding != CxxExceptionInfo::Encoding::FH3 ||
      !Handler || Handler->CodeRange.End <= Entry ||
      Handler->Kind != RuntimeFunctionKind::Primary ||
      Handler->Personality != ExceptionPersonality::CxxFrameHandler3 ||
      Handler->Encoding != Encoding || Handler->GSCookie ||
      Handler->ParseStatus != ExceptionParseStatus::Complete || !Handler->Cxx ||
      Handler->Cxx->NativeEncoding != CxxExceptionInfo::Encoding::FH3 ||
      !Handler->Cxx->IsCatchFunclet || Handler->Cxx->HasDynamicStackAlignment ||
      Handler->Cxx->NativeFuncInfoVA != Parent.Cxx->NativeFuncInfoVA ||
      Handler->Cxx->MaxState != Parent.Cxx->MaxState ||
      Handler->Cxx->TryBlocks != Parent.Cxx->TryBlocks ||
      Handler->Cxx->UnwindMap != Parent.Cxx->UnwindMap ||
      Handler->Cxx->IPMap != Parent.Cxx->IPMap ||
      msvcCxxPart(*Parent.Cxx, Entry).Role != MsvcCxxRole::CatchBlock ||
      Image.functionHasBytePatch(Entry) ||
      Image.hasBytePatchIn(Entry, Handler->CodeRange.End - Entry))
    return nullptr;
  return Handler;
}

const ExceptionFunction *armFH3Parent(const BinaryImage &Image,
                                      const ExceptionFunction &Catch) {
  if ((Image.Arch != Arch::AArch64 && Image.Arch != Arch::ARM) ||
      !Image.isCOFF() || Image.IsRelocatable || !Catch.Cxx ||
      !Catch.Cxx->IsCatchFunclet || Catch.Cxx->IPMap.empty() ||
      Catch.Kind != RuntimeFunctionKind::Primary || Catch.GSCookie ||
      Catch.ParseStatus != ExceptionParseStatus::Complete)
    return nullptr;
  const auto &Table = Image.ExceptionMetadata;
  const auto *Parent = Table.findFunction(Catch.Cxx->IPMap.front().IP);
  if (!Parent || armFH3Entry(Table, Parent->CodeRange.Begin) != Parent ||
      Parent->Kind != RuntimeFunctionKind::Primary ||
      Parent->Encoding != Catch.Encoding ||
      Parent->ParseStatus != ExceptionParseStatus::Complete ||
      !msvcSourceCxxPersonality(Parent->Personality) || !Parent->Cxx ||
      Parent->Cxx->IsCatchFunclet)
    return nullptr;
  const auto *Child = armFH3Catch(Image, *Parent, Catch.CodeRange.Begin);
  if (!Child || Child->CodeRange.End != Catch.CodeRange.End ||
      Child->Personality != Catch.Personality ||
      Child->Encoding != Catch.Encoding || *Child->Cxx != *Catch.Cxx)
    return nullptr;
  return Parent;
}

std::optional<ThumbFH3Frame> thumbFH3Frame(const BinaryImage &Image,
                                           const ExceptionFunction &Parent) {
  const auto Begin = Parent.CodeRange.Begin;
  const auto End = Parent.CodeRange.End;
  const bool Guard = Parent.GSCookie.has_value();
  const auto Expected = Guard ? ExceptionPersonality::GSHandlerCheckEH
                              : ExceptionPersonality::CxxFrameHandler3;
  if (Image.Arch != Arch::ARM || !Image.isCOFF() || Image.IsRelocatable ||
      Image.Bits != Bitness::Bits32 || Begin >= End || End > UINT32_MAX ||
      (Begin & 1) || (End & 1) || !Parent.Cxx || Parent.Cxx->IsCatchFunclet ||
      Parent.Kind != RuntimeFunctionKind::Primary ||
      Parent.Encoding != ExceptionEncoding::ARM32Unpacked ||
      Parent.ParseStatus != ExceptionParseStatus::Complete ||
      Parent.Personality != Expected || !Parent.FragmentRanges.empty() ||
      !Parent.Cxx->NativeFuncInfoVA || Parent.Cxx->HasDynamicStackAlignment ||
      Parent.Cxx->NativeEncoding != CxxExceptionInfo::Encoding::FH3 ||
      !Parent.Cxx->hasValidStateGraph() || Parent.Cxx->IPMap.empty() ||
      Parent.Cxx->IPMap.front().IP != Begin ||
      Parent.Cxx->IPMap.front().State != -1 ||
      Image.instructionModeAt(Begin) != InstructionMode::Thumb ||
      !Image.isCodeRange(Begin, End - Begin) ||
      Image.hasBytePatchIn(Begin, End - Begin) ||
      Image.functionHasBytePatch(Begin))
    return {};
  const auto *Body = Image.readVA(Begin, End - Begin);
  constexpr unsigned Word = sizeof(uint32_t);
  constexpr unsigned Half = sizeof(uint16_t);
  const auto Prologue = Parent.PrologueSize;
  if (!Body || !Prologue || (Prologue & 1) || Prologue > End - Begin ||
      End - Begin - Prologue < 2 * Word)
    return {};

  size_t At = 0;
  const auto Take = [&](uint16_t Insn) {
    if (At >= Prologue || readLE<uint16_t>(Body + At) != Insn)
      return false;
    At += Half;
    return true;
  };
  const bool Homes = Take(0xb403); // PUSH {R0,R1}
  const bool FP = Take(0xe92d);
  if (FP ? !Take(0x4880) || !Take(0xf10d) || !Take(0x0b04) : !Take(0xb580))
    return {};
  const va_t Save = Guard ? Begin + At : 0;
  if (Guard)
    At += Word; // The low-level cookie proof checks both BL targets.
  if (At + 2 * Half != Prologue)
    return {};
  const uint16_t Sub = readLE<uint16_t>(Body + At);
  if ((Sub & 0xff80) != 0xb080 || !(Sub & 0x7f) ||
      readLE<uint16_t>(Body + At + Half) != 0x466f)
    return {};
  const auto Locals = (Sub & 0x7f) * Word;
  const auto Size =
      thumbR7FrameBytes(Parent, Locals, FP ? 0x4880u : 0x4080u, Homes);
  if (!Size)
    return {};
  const unsigned Stack = *Size;

  // MSVC initializes the pair of unwind state words to -2. Their address
  // is stated relative to incoming SP in FuncInfo, and relative to R7 here.
  if (readLE<uint32_t>(Body + Prologue) != 0x0301f06f)
    return {};
  size_t Store = Prologue + Word;
  // A constructor's arguments may be prepared between MVN and STRD.
  // ADDS R0,R7,#imm3 and MOVS R1,#imm8 preserve R3, R7 and memory.
  if (Parent.Cxx->TryBlocks.empty() &&
      (readLE<uint16_t>(Body + Store) & 0xfe3f) == 0x1c38 &&
      (readLE<uint16_t>(Body + Store + Half) & 0xff00) == 0x2100)
    Store += Word;
  if (Store + Word > End - Begin)
    return {};
  const unsigned State = Body[Store + 2] * Word;
  if ((readLE<uint32_t>(Body + Store) & 0xff00ffff) != 0x3300e9c7 ||
      State + 2 * Word > Locals ||
      int64_t(State) - Stack != Parent.Cxx->UnwindHelpOffset)
    return {};
  const auto Suffix = (FP ? Word : Half) + (Homes ? Word : 0);
  const auto ExitBytes = Suffix + Half + (Guard ? Word : 0);
  if (End - Begin - Store - Word < ExitBytes)
    return {};
  const auto *Pop = Body + (End - Begin) - Suffix;
  if (readLE<uint16_t>(Body + (End - Begin) - ExitBytes) != (Sub ^ 0x80) ||
      (Homes && readLE<uint32_t>(Pop + Suffix - Word) != 0xfb0cf85d) ||
      (FP ? readLE<uint32_t>(Pop) != (Homes ? 0x0880e8bd : 0x8880e8bd)
          : readLE<uint16_t>(Pop) != (Homes ? 0xbc80 : 0xbd80)))
    return {};
  if (Guard &&
      int64_t(Parent.GSCookie->CookieOffset) != int64_t(Locals) - Stack)
    return {};
  return ThumbFH3Frame{
      Stack,           Locals,      Save, Guard ? End - Suffix - Word : 0,
      End - ExitBytes, End - Suffix};
}

namespace {

// The cleanup and the throwing call both pass a local object in R0.
// The offset is relative to R7 and may not point at saved registers.
std::optional<va_t> objectArgument(const BinaryImage &Image, va_t At,
                                   const ThumbFH3Frame &Frame) {
  const auto *Bytes = Image.readVA(At, sizeof(uint32_t));
  if (!Bytes)
    return {};
  const auto First = readLE<uint16_t>(Bytes);
  unsigned Offset = 0;
  if (First == 0xf117 && Bytes[3] == 0) { // ADDS.W R0,R7,#imm8
    Offset = Bytes[2];
    At += sizeof(uint32_t);
  } else {
    if ((First & 0xfe3f) == 0x1c38) // ADDS R0,R7,#imm3
      Offset = (First >> 6) & 7;
    else if (First != 0x4638) // MOV R0,R7
      return {};
    At += sizeof(uint16_t);
  }
  if (Offset % sizeof(uint32_t) || Offset + sizeof(uint32_t) > Frame.LocalBytes)
    return {};
  return At;
}

std::optional<va_t> branchTarget(const BinaryImage &Image, va_t At, bool Link) {
  constexpr auto Size = branch::ThumbWideInstructionBytes;
  const auto *Bytes = Image.readVA(At, Size);
  if (!Bytes)
    return {};
  const auto B = decodeDirectBranch(Arch::ARM, InstructionMode::Thumb, Bytes,
                                    Size, At, {.Jumps = !Link, .Calls = Link});
  return B && B->TargetIsThumb ? B->target() : std::nullopt;
}

bool thumbCleanup(const BinaryImage &Image, va_t Entry,
                  const ThumbFH3Frame &Frame) {
  const auto *Code = Image.readVA(Entry, sizeof(uint16_t));
  if (!Code)
    return false;
  const bool SavesLR = readLE<uint16_t>(Code) == 0xb510;
  const auto Branch = objectArgument(Image, Entry + (SavesLR ? 2 : 0), Frame);
  if (!Branch)
    return false;
  const auto Target = branchTarget(Image, *Branch, SavesLR);
  const auto After = *Branch + branch::ThumbWideInstructionBytes;
  const auto Bytes = After + (SavesLR ? 2 : 0) - Entry;
  const auto *Owner = Image.ExceptionMetadata.findFunction(Entry);
  if (!Target || (*Target >= Entry && *Target < Entry + Bytes) ||
      !Image.isCodeRange(*Target, sizeof(uint16_t)) ||
      !Image.isCodeRange(Entry, Bytes) || Image.hasBytePatchIn(Entry, Bytes) ||
      (Owner &&
       (Owner->CodeRange.Begin != Entry || Owner->CodeRange.size() != Bytes)))
    return false;
  if (!SavesLR)
    return true;
  const auto *Pop = Image.readVA(After, sizeof(uint16_t));
  return Pop && readLE<uint16_t>(Pop) == 0xbd10;
}

bool throwThunk(const BinaryImage &Image, va_t Entry) {
  constexpr auto Size = COFFThumbMove::Size + sizeof(uint32_t);
  const auto *Code = Image.readVA(Entry, Size);
  if (!Code || !Image.isCodeRange(Entry, Size) ||
      Image.hasBytePatchIn(Entry, Size) ||
      readLE<uint32_t>(Code + COFFThumbMove::Size) != 0xf000f8dc)
    return false;
  const auto Slot = COFFThumbMove::read(Code);
  if (!Slot || Slot->Register != 12)
    return false;
  const auto *I = Image.findImportAt(Slot->Value);
  return I && !I->IsDelayImport && I->IATAddr == Slot->Value &&
         I->Name == "_CxxThrowException" &&
         isX86CxxExceptionProvider(I->Module) &&
         Image.isValidImportStorageSlot(Slot->Value, I->Name) &&
         !Image.ConflictingImportStorageSlots.count(Slot->Value) &&
         !Image.hasBytePatchIn(Slot->Value, sizeof(uint32_t));
}

// A halfword-aligned label can still cut a wide Thumb instruction in two.
// Only a resume also has to exclude an inherited IT condition.
bool wholeThumbInstructions(const uint8_t *Code, size_t Size, bool Resume) {
  if (Size % sizeof(uint16_t))
    return false;
  for (size_t I = 0; I < Size;) {
    const auto Insn = readLE<uint16_t>(Code + I);
    if (Resume && (Insn & 0xff00) == 0xbf00 && (Insn & 0xf)) // IT
      return false;
    I += (Insn >> 11) >= 0x1d ? sizeof(uint32_t) : sizeof(uint16_t);
    if (I > Size)
      return false;
  }
  return true;
}

// The IP map is shared by the parent and its catches. Walk their disjoint
// instruction streams and the sorted state changes once. MSVC may write a
// final state at a range's exclusive end, including just before a literal
// pool. It establishes no executable entry there.
bool stateBoundaries(const BinaryImage &Image, const CxxExceptionInfo &Info,
                     std::vector<ExceptionAddressRange> &Ranges) {
  std::sort(Ranges.begin(), Ranges.end(),
            [](const auto &L, const auto &R) { return L.Begin < R.Begin; });
  size_t Remaining = limits::kMaxSEHEstablisherFrameWork;
  auto IP = Info.IPMap.begin();
  va_t PreviousEnd = 0;
  for (const auto &Range : Ranges) {
    if (Range.Begin < PreviousEnd || (Range.End & 1))
      return false;
    PreviousEnd = Range.End;
    va_t From = Range.Begin;
    const auto *Code = Image.readVA(From, Range.size());
    if (!Code)
      return false;
    for (; IP != Info.IPMap.end() && IP->IP <= Range.End; ++IP) {
      if (IP->IP < From || (IP->IP - From) / sizeof(uint16_t) > Remaining)
        return false;
      const size_t Span = IP->IP - From;
      Remaining -= Span / sizeof(uint16_t);
      if (!wholeThumbInstructions(Code + (From - Range.Begin), Span,
                                  /*Resume=*/false))
        return false;
      From = IP->IP;
    }
  }
  return IP == Info.IPMap.end();
}

} // namespace

std::optional<ThumbFH3Frame>
thumbFH3SourceFrame(const BinaryImage &Image, const ExceptionFunction &Parent) {
  const auto Frame = thumbFH3Frame(Image, Parent);
  if (!Frame)
    return {};
  const auto &Info = *Parent.Cxx;
  if (Info.hasExceptionSpecification())
    return {};
  if (!Info.TryBlocks.empty() &&
      (Info.TryBlocks.back().TryLow != 0 ||
       uint32_t(Info.TryBlocks.back().CatchHigh) + 1 != Info.MaxState))
    return {};
  using Kind = CxxUnwindAction::ActionKind;
  const auto Plain = [&](int32_t State) {
    const auto &A = Info.UnwindMap[State];
    return A.Kind == Kind::None && !A.ActionVA;
  };
  constexpr auto Word = sizeof(uint32_t);
  const auto Code = [&](va_t VA) {
    return VA && VA <= UINT32_MAX && !(VA & 1) &&
           Image.instructionModeAt(VA) == InstructionMode::Thumb &&
           Image.isCodeRange(VA, sizeof(uint16_t)) &&
           !Image.functionHasBytePatch(VA);
  };
  std::set<va_t> Funclets;
  for (const auto &A : Info.UnwindMap) {
    if (A.Kind == Kind::None && !A.ActionVA)
      continue;
    if (A.Kind != Kind::Direct || !Code(A.ActionVA) ||
        !thumbCleanup(Image, A.ActionVA, *Frame))
      return {};
    Funclets.insert(A.ActionVA);
  }

  // A cleanup-only function has neither catch callbacks nor continuation
  // roots. All its state transitions must belong to the parent.
  if (Info.TryBlocks.empty() && Funclets.empty())
    return {};
  std::vector<ExceptionAddressRange> Ranges{Parent.CodeRange};

  // Each armFH3Catch compares the shared state table. Bound the combined
  // work, including records duplicated across separated catches.
  size_t Remaining = limits::kMaxSEHEstablisherFrameWork;
  const auto Size =
      Info.UnwindMap.size() + Info.IPMap.size() + Info.TryBlocks.size();
  const CxxTryBlock *Inner = nullptr;
  for (const auto &Try : Info.TryBlocks) {
    if (Try.Handlers.size() != 1 || !Plain(Try.TryLow) ||
        !Plain(Try.TryHigh + 1) ||
        Info.UnwindMap[Try.TryLow].ToState !=
            Info.UnwindMap[Try.TryHigh + 1].ToState ||
        Size > Remaining)
      return {};
    Remaining -= Size;
    if (Inner) {
      // Adjacent levels can nest in the protected body or in its catch.
      const bool InCatch = Inner->TryLow > Try.TryHigh;
      const int32_t Base = InCatch ? Try.TryHigh + 1 : Try.TryLow;
      if (Inner->TryLow <= Base ||
          Inner->CatchHigh != (InCatch ? Try.CatchHigh : Try.TryHigh) ||
          Info.UnwindMap[Inner->TryLow].ToState < Base)
        return {};
    }
    Inner = &Try;
    const auto &H = Try.Handlers.front();
    const auto *Child = armFH3Catch(Image, Parent, H.HandlerVA);
    if (!Child || !Code(H.HandlerVA) || !Funclets.insert(H.HandlerVA).second ||
        H.ParentFrameOffset || !H.ContinuationVAs.empty() ||
        !Image.isCodeRange(H.HandlerVA, Child->CodeRange.size()))
      return {};
    Ranges.push_back(Child->CodeRange);
    if (!H.TypeDescriptorVA) {
      if (H.Adjectives != MsvcCatchAllAdjective || H.CatchObjectOffset)
        return {};
      continue;
    }
    // A reference stores one pointer. A by-value catch would need a
    // separate proof of its object size and copy operation.
    constexpr uint32_t Reference = 0x8;
    if (!(H.Adjectives & Reference) || (H.Adjectives & ~MsvcHandlerQualifiers))
      return {};
    if (!H.CatchObjectOffset)
      continue;
    const int64_t Slot = H.CatchObjectOffset;
    const int64_t FromR7 = Frame->StackBytes + Slot;
    const int64_t State = Info.UnwindHelpOffset;
    if (Slot % int64_t(Word) || FromR7 < 0 ||
        FromR7 + int64_t(Word) > Frame->LocalBytes ||
        (Slot < State + int64_t(2 * Word) && State < Slot + int64_t(Word)))
      return {};
  }
  if (!stateBoundaries(Image, Info, Ranges))
    return {};
  return Frame;
}

bool thumbFH3Continuation(const BinaryImage &Image,
                          const ExceptionFunction &Owner,
                          const ExceptionFunction &Source, va_t Target) {
  const auto *Parent = armFH3Parent(Image, Source);
  if (!Parent || !thumbFH3SourceFrame(Image, *Parent) || !Owner.Cxx ||
      Target <= Owner.CodeRange.Begin || Target >= Owner.CodeRange.End ||
      (Target & 1) || Target - Owner.CodeRange.Begin < Owner.PrologueSize ||
      Owner.Cxx->NativeFuncInfoVA != Parent->Cxx->NativeFuncInfoVA)
    return false;

  // A tagged address in a relocation can still name the second half of
  // an instruction. Walk only this bounded, contiguous Thumb function.
  const auto Size = Target - Owner.CodeRange.Begin;
  if (Size / sizeof(uint16_t) > limits::kMaxSEHEstablisherFrameWork)
    return false;
  const auto *Code = Image.readVA(Owner.CodeRange.Begin, Size);
  if (!Code || !wholeThumbInstructions(Code, Size, /*Resume=*/true))
    return false;

  const CxxTryBlock *At = nullptr;
  va_t Expected = Parent->CodeRange.Begin;
  for (const auto &Try : Parent->Cxx->TryBlocks) {
    if (Try.Handlers.front().HandlerVA == Source.CodeRange.Begin)
      At = &Try;
    else if (At && At->TryLow > Try.TryHigh && At->TryLow <= Try.CatchHigh) {
      Expected = Try.Handlers.front().HandlerVA;
      break;
    }
  }
  if (!At || Expected != Owner.CodeRange.Begin ||
      msvcCxxStateAt(*Owner.Cxx, Target) >= At->TryLow)
    return false;
  if (Expected == Parent->CodeRange.Begin)
    return !Owner.Cxx->IsCatchFunclet &&
           Target - Expected >= Owner.PrologueSize + 2 * sizeof(uint32_t);
  // The catch owns a single saved register pair on its private stack.
  // It still refers to parent locals through the inherited R7.
  return armFH3Parent(Image, Owner) == Parent &&
         readLE<uint16_t>(Code) == 0xb510;
}

std::vector<va_t> thumbFH3LeafCallbacks(const BinaryImage &Image,
                                        const ExceptionFunction &Parent) {
  const auto Frame = thumbFH3SourceFrame(Image, Parent);
  if (!Frame)
    return {};
  std::vector<va_t> Leaves;
  for (const auto &A : Parent.Cxx->UnwindMap)
    if (A.Kind == CxxUnwindAction::ActionKind::Direct &&
        !Image.ExceptionMetadata.findFunction(A.ActionVA))
      Leaves.push_back(A.ActionVA);

  // A destructor can be just BX LR and have no pdata or ordinary caller.
  // Admit it only from a materialized ThrowInfo passed in R1 by a catch.
  const auto &Parts = Image.InstructionPageAddressFragments;
  size_t Remaining = limits::kMaxSEHEstablisherFrameWork;
  for (const auto &Try : Parent.Cxx->TryBlocks) {
    const va_t Start = Try.Handlers.front().HandlerVA;
    const auto *Child = armFH3Entry(Image.ExceptionMetadata, Start);
    if (!Child)
      return {};
    for (auto It = Parts.lower_bound(Start + COFFThumbMove::TopOffset);
         It != Parts.end() && It->first < Child->CodeRange.End; ++It) {
      if (!Remaining)
        return {};
      --Remaining;
      const va_t At = It->first - COFFThumbMove::TopOffset;
      const auto *Code = Image.readVA(At, COFFThumbMove::Size);
      const auto Move = Code ? COFFThumbMove::read(Code) : std::nullopt;
      if (!Move || Move->Register != 1 || Move->Value != It->second.TargetVA)
        continue;
      const auto Call = objectArgument(Image, At + COFFThumbMove::Size, *Frame);
      if (!Call ||
          *Call + branch::ThumbWideInstructionBytes > Child->CodeRange.End)
        continue;
      const auto Thunk = branchTarget(Image, *Call, true);
      if (!Thunk || !throwThunk(Image, *Thunk))
        continue;
      const auto Info = readMsvcThrowInfo(Image, Move->Value);
      if (!Info || !Info->Destructor ||
          Image.ExceptionMetadata.findFunction(Info->Destructor))
        continue;
      const auto *Body = Image.readVA(Info->Destructor, sizeof(uint16_t));
      if (Body && readLE<uint16_t>(Body) == 0x4770)
        Leaves.push_back(Info->Destructor);
    }
  }
  return Leaves;
}

} // namespace neverd::coff_loader

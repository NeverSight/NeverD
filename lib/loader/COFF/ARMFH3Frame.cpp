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
#include "neverd/loader/COFF/MsvcCxxStates.h"
#include "neverd/support/BinaryEncoding.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>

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
  using Kind = UnwindOperationKind;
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

  // The unwinder works back from MOV R7,SP. Recover the inverse of each
  // instruction, including the optional call that pushes one cookie word.
  const auto &Ops = Parent.UnwindOperations;
  size_t I = 0;
  const auto Step = [&](Kind K, unsigned Bytes, unsigned Stack = 0,
                        unsigned Mask = 0) {
    if (I == Ops.size())
      return false;
    const auto &Op = Ops[I++];
    return Op.Kind == K && Op.InstructionSize == Bytes &&
           Op.StackOffset == Stack &&
           (!Mask || (Op.RegisterClass == UnwindRegisterClass::GeneralPurpose &&
                      Op.RegisterMask == Mask));
  };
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
  const unsigned Saved = (FP ? 3u : 2u) * Word;
  const unsigned Stack =
      Locals + Saved + (Homes ? 2 * Word : 0) + (Guard ? Word : 0);
  if (Stack > limits::kMaxFrameSize || Stack % (2 * Word) ||
      !Step(Kind::SetStackPointerFromRegister, Half, 0, 1u << 7) ||
      !Step(Kind::AllocateStack, Half, Locals) ||
      (Guard && !Step(Kind::AllocateStack, Word, Word)) ||
      (FP && !Step(Kind::Nop, Word)) ||
      !Step(Kind::SaveRegisterPairPreIndexed, FP ? Word : Half, Saved,
            FP ? 0x4880u : 0x4080u) ||
      (Homes && !Step(Kind::AllocateStack, Half, 2 * Word)) ||
      !Step(Kind::End, 0))
    return {};

  // MSVC initializes the pair of unwind state words to -2. Their address
  // is stated relative to incoming SP in FuncInfo, and relative to R7 here.
  const auto *Init = Body + Prologue;
  const unsigned State = Init[6] * Word;
  if (readLE<uint32_t>(Init) != 0x0301f06f ||
      (readLE<uint32_t>(Init + Word) & 0xff00ffff) != 0x3300e9c7 ||
      State + 2 * Word > Locals ||
      int64_t(State) - Stack != Parent.Cxx->UnwindHelpOffset)
    return {};
  const auto Suffix = (FP ? Word : Half) + (Homes ? Word : 0);
  const auto ExitBytes = Suffix + Half + (Guard ? Word : 0);
  if (End - Begin - Prologue - 2 * Word < ExitBytes)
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
  return ThumbFH3Frame{Stack, Locals, Save, Guard ? End - Suffix - Word : 0};
}

} // namespace neverd::coff_loader

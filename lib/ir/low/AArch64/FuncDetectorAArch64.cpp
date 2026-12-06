//===- FuncDetectorAArch64.cpp - AArch64 function-entry scanning ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// AArch64 direct-call (BL) discovery, and the entries of functions packed
/// with no padding between them.  Instructions are fixed 4-byte width and
/// 4-byte aligned, so each word is classified with a mask+shift instead of a
/// full decoder walk.  The BL encoding is shared with AArch64Lifter.
///
//===----------------------------------------------------------------------===//

#include "../FuncDetectorDetail.h"

#include "neverd/decode/AArch64/AArch64FastClassify.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/low/InternalNoReturn.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/BranchEncoding.h"
#include "neverd/support/ProloguePatterns.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <bit>
#include <limits>
#include <optional>

namespace neverd {
namespace func_detect_detail {

namespace {

constexpr va_t TargetGroupWords = std::numeric_limits<uint64_t>::digits;

std::optional<uint32_t> wordAt(const BinaryImage &Img, va_t Addr) {
  if (!Img.hasExecutableCodeOwnerRange(Addr, 4))
    return std::nullopt;
  const uint8_t *Bytes = Img.readVA(Addr, 4);
  if (!Bytes)
    return std::nullopt;
  return readLE<uint32_t>(Bytes);
}

} // namespace

void AArch64EntryScan::recordConditionalTarget(va_t Target) {
  const va_t Word = Target / branch::A64InstructionBytes;
  ConditionalTargets[Word / TargetGroupWords] |= uint64_t{1}
                                                 << (Word % TargetGroupWords);
}

va_t AArch64EntryScan::lastConditionalTarget(va_t Marker) const {
  constexpr va_t WordBytes = branch::A64InstructionBytes;
  const va_t Word = Marker / WordBytes;
  const va_t FirstWord =
      Word - std::min<va_t>(Word, limits::ir::kAArch64EntryFillerWords - 1);
  va_t Group = Word / TargetGroupWords;
  const uint64_t ThroughMarker =
      ~uint64_t{0} >> (TargetGroupWords - 1 - Word % TargetGroupWords);
  uint64_t Targets = ConditionalTargets.lookup(Group) & ThroughMarker;
  while (Targets == 0 && Group > FirstWord / TargetGroupWords)
    Targets = ConditionalTargets.lookup(--Group);
  return Targets ? (Group * TargetGroupWords + std::bit_width(Targets) - 1) *
                       WordBytes
                 : 0;
}

bool aarch64MarkedEntryAfterFunctionEnd(const BinaryImage &Img, va_t Addr,
                                        const InternalNoReturnIndex &NoReturn,
                                        va_t LastConditionalTarget) {
  const auto Marker = wordAt(Img, Addr);
  if (!Marker || !isFunctionEntryMarkerWordAArch64(*Marker))
    return false;
  // Any terminator after the last incoming branch suffices. Check the cheap
  // instruction boundaries before proving that a preceding call cannot
  // return. A previous prologue closes this marker's search window.
  llvm::SmallVector<va_t, 4> Calls;
  for (va_t Before = Addr;
       Before >= 4 && Before > LastConditionalTarget &&
       Addr - Before < 4 * limits::ir::kAArch64EntryFillerWords;) {
    Before -= 4;
    const auto Word = wordAt(Img, Before);
    if (!Word || isAArch64BlockEndWord(*Word))
      return true;
    if (isFunctionEntryMarkerWordAArch64(*Word))
      break;
    const va_t Callee = a64fast::directCallTarget(*Word, Before);
    if (Callee != InvalidVA)
      Calls.push_back(Callee);
  }
  return llvm::any_of(Calls, [&](va_t Callee) {
    return NoReturn.mayNeverReturn(Callee) && NoReturn.neverReturns(Callee, 0);
  });
}

void scanSegmentCallsAArch64(const BinaryImage &Img, const Segment *Seg,
                             va_t Start, va_t End, AArch64EntryScan &Entries,
                             const Cancellation *Control) {
  va_t Cur = (Start + 3) & ~static_cast<va_t>(3);
  const uint8_t *Data = Seg->Data.data();
  const size_t DataSize = Seg->Data.size();
  // A binary file's or a PE's executable bytes can hold constants, as a
  // kernel Image's one executable section holds its read-only data: a word
  // there that reads as BL names no function.  A page of them, read as
  // instructions, holds unallocated encodings or small constants (UDF #imm);
  // zero is padding.  Other formats' sections keep code apart, and their
  // headers, which share a page with the code, hold small constants too.
  const bool MayHoldData =
      Img.Format == BinaryFormat::Raw || Img.Format == BinaryFormat::COFF;
  const CodeInterval Ownership = codeIntervalAround(Img, Cur);
  va_t ClassifiedPage = InvalidVA;
  bool DataPage = false;
  const auto InDataPage = [&](va_t Addr) {
    const va_t Page =
        Addr & ~static_cast<va_t>(limits::support::kAArch64PageBytes - 1);
    if (Page != ClassifiedPage) {
      ClassifiedPage = Page;
      const va_t From = std::max(Page, Seg->VA);
      const size_t Offset = static_cast<size_t>(From - Seg->VA);
      const size_t Size =
          std::min<size_t>(limits::support::kAArch64PageBytes - (From - Page),
                           DataSize - Offset);
      DataPage = isAArch64DataPage(Data + Offset, Size);
    }
    return DataPage;
  };

  for (; Cur <= End && End - Cur >= 4; Cur += 4) {
    func_detect_detail::checkCancellation(Control);
    size_t Off = static_cast<size_t>(Cur - Seg->VA);
    if (Off + 4 > DataSize)
      break;
    const uint32_t Word = readLE<uint32_t>(Data + Off);
    const va_t Tgt = a64fast::directCallTarget(Word, Cur);
    const auto Displacement = branch::a64ConditionalBranchDisplacement(Word);
    const bool Forward =
        Displacement && *Displacement > 0 &&
        static_cast<uint64_t>(*Displacement) <= InvalidVA - Cur;
    const bool Marker = isFunctionEntryMarkerWordAArch64(Word);
    // Only these words contribute entry evidence. Check the ownership of
    // every contributing instruction, including all four bytes of a marker.
    if ((Tgt == InvalidVA && !Forward && !Marker) ||
        (!Ownership.contains(Cur, 4) &&
         !Img.hasExecutableCodeOwnerRange(Cur, 4)))
      continue;
    if (Tgt != InvalidVA && !Entries.DirectTargets.contains(Tgt) &&
        (Ownership.contains(Tgt, 1) || Img.hasExecutableCodeOwnerAt(Tgt)) &&
        !(MayHoldData && InDataPage(Cur)))
      Entries.DirectTargets.insert(Tgt);
    // Targets from every scan chunk participate before any marker is
    // admitted, including branches into filler before a distant prologue.
    if (Forward)
      Entries.recordConditionalTarget(Cur + *Displacement);
    if (Marker)
      Entries.EntryCandidates.push_back(Cur);
  }
}

} // namespace func_detect_detail
} // namespace neverd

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
#include "AArch64EntryMasks.h"
#include "CarryDispatch.h"

#include "neverd/decode/AArch64/AArch64FastClassify.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/low/AArch64LinuxAlternative.h"
#include "neverd/ir/low/FuncDetector.h"
#include "neverd/ir/low/InternalNoReturn.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/support/AArch64Literal.h"
#include "neverd/support/BTFTable.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/BranchEncoding.h"
#include "neverd/support/ISAEncoding.h"
#include "neverd/support/ProloguePatterns.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <bit>
#include <iterator>
#include <limits>
#include <optional>
#include <vector>

namespace neverd {
namespace func_detect_detail {

namespace {

constexpr va_t TargetGroupWords = std::numeric_limits<uint64_t>::digits;
constexpr uint32_t JumpLanding = 0xd503249f; // BTI J, not a call landing pad

std::optional<uint32_t> wordAt(const BinaryImage &Img, va_t Addr) {
  if (!Img.hasExecutableCodeOwnerRange(Addr, 4))
    return std::nullopt;
  const uint8_t *Bytes = Img.readVA(Addr, 4);
  if (!Bytes)
    return std::nullopt;
  return readLE<uint32_t>(Bytes);
}

// An indexed kernel can leave entire regions out of kallsyms. A frame
// save adjacent to a link-register return has a real boundary even there.
// A zero (UDF), a trap or a branch need not end the preceding function.
bool followsLinkReturn(const BinaryImage &Img, va_t Address) {
  constexpr auto Size = branch::A64InstructionBytes;
  if (Address < Size ||
      !Img.hasExecutableCodeOwnerRange(Address - Size, 2 * Size))
    return false;
  const uint8_t *Bytes = Img.readVA(Address - Size, 2 * Size);
  if (!Bytes)
    return false;
  const uint32_t Word = readLE<uint32_t>(Bytes);
  return Word == 0xD65F03C0 ||                     // ret x30
         Word == 0xD65F0BFF || Word == 0xD65F0FFF; // retaa / retab
}

// A switch arm can sign LR just around its final lookup. Prove that the
// lookup consumes a temporary produced on this arm, and that this is a
// shared join or the fallthrough of a range check back into the function.
// A jump table can be much larger than the ordinary prologue lookback.
bool switchLookupPAC(const BinaryImage &Img, va_t Begin, va_t Marker,
                     va_t Limit, uint32_t PAC) {
  constexpr unsigned Before = 6 * 4, After = 5 * 4;
  if ((PAC != 0xd503233f && PAC != 0xd503237f) || Marker - Begin < Before ||
      Limit - Marker < After ||
      !Img.hasExecutableCodeOwnerRange(Marker - Before, Before + After))
    return false;
  const auto *Code = Img.readVA(Marker - Before, Before + After);
  if (!Code)
    return false;
  const auto word = [&](int I) {
    return readLE<uint32_t>(Code + Before + I * 4);
  };
  if (word(2) != (PAC | 0x80)) // matching AUTIASP / AUTIBSP
    return false;
  const bool Guard = branch::A64ConditionalBranch.matches(word(-1));
  const int Arm = Guard ? -4 : word(-1) == JumpLanding ? -3 : -2;
  if (word(Arm) != JumpLanding)
    return false;
  const uint32_t Produce = word(Arm + 1);
  const unsigned Reg = Produce & 31;
  if (Reg < 8 || Reg > 17)
    return false;
  if (Guard) {
    // SUB Wt, Wn, #base; CMP Wt, #count; B.HS earlier-return
    const auto D = branch::a64ConditionalBranchDisplacement(word(-1));
    if (!D || (word(-1) & 31) != 2 || *D >= -12 ||
        uint64_t(-*D) > Marker - 4 - Begin ||
        (Produce & 0xff800000) != 0x51000000 ||
        (word(-2) & 0xff8003ff) != (0x7100001f | Reg << 5))
      return false;
  } else {
    // Two adjacent BTI J arms select different offsets or indices. One
    // branches to the lookup, the other falls through to the same PC.
    const uint32_t Mask =
        (Produce & 0xffc00000) == 0x91000000   ? 0xffc003ff // ADD Xd, Xn, #imm
        : (Produce & 0xff800000) == 0x52800000 ? 0xffe0001f // MOVZ Wd, #imm
                                               : 0;
    const uint32_t Other = word(Arm - 2);
    if (!Mask || word(Arm - 3) != JumpLanding || Produce == Other ||
        ((Produce ^ Other) & Mask) ||
        word(Arm - 1) != (branch::A64Branch.Match | 3u))
      return false;
  }
  const auto Data = Img.DataInCode.lower_bound(Marker - Before);
  if (Data != Img.DataInCode.end() && *Data < Marker + After)
    return false;
  // LDR Xt, [Xtemp] or ADRP+ADD and a temporary-indexed ADD/LDR.
  const auto Access = word(1);
  if ((Access & 0xffc003e0) == (0xf9400000 | Reg << 5))
    return true;
  const unsigned Page = Access & 31;
  const auto Use = word(4);
  return (Access & aarch64::kADRP_Mask) == aarch64::kADRP_Op && Page != 31 &&
         Page != Reg &&
         (word(3) & 0xffc003ff) == (0x91000000 | Page << 5 | Page) &&
         ((Use >> 5) & 31) == Page && ((Use >> 16) & 31) == Reg &&
         ((Use & 0xffe00000) == 0x8b000000 || (Use & 0xffe00c00) == 0xb8600800);
}

// A shrink-wrapped PAC can follow an early exit test, even if the
// preceding function ends close enough to satisfy the marker scan. Require
// a local path from an actual text label, not just a gap in kallsyms:
// entire nVHE and EFI routines can be missing from the embedded names.
va_t kernelMarkerEntry(const BinaryImage &Img, va_t Marker, uint32_t MarkerWord,
                       const AArch64EntryScan *Scan, bool RecoverPrefix) {
  const auto &Kernel = *Img.AArch64LinuxKernel;
  const auto &Starts = Kernel.EmbeddedTextStarts;
  const auto Next = llvm::lower_bound(Starts, Marker);
  if ((Next != Starts.end() && *Next == Marker) ||
      Kernel.LinkerAddresses.contains(Marker) ||
      (Scan && Scan->DirectTargets.contains(Marker)))
    return Marker;

  // Zero padding or a call to a no-return helper alone cannot establish
  // an unlabelled frame save. A return followed by another frame can,
  // even in code omitted from kallsyms. Keep the chance to attribute a
  // later save to its labelled fallthrough prefix.
  va_t Standalone = Marker;
  if (RecoverPrefix && !Starts.empty() && isAArch64FramePushWord(MarkerWord)) {
    if (Next != Starts.end() && *Next - Marker == 4)
      return InvalidVA;
    if (!followsLinkReturn(Img, Marker))
      Standalone = InvalidVA;
  }
  va_t Begin = Next == Starts.begin() ? InvalidVA : *std::prev(Next);
  // EFI stub functions may be absent from kallsyms. A direct callee
  // can start with a guard (optionally after loading the tested value)
  // and branch over the frame setup to a frame-free return.
  bool CalledGuard = false;
  if (Scan && Marker >= 4 && Begin != Marker - 4) {
    for (unsigned Offset : {4u, 8u}) {
      if (Offset > Marker || Begin == Marker - Offset)
        break;
      if (Scan->DirectTargets.contains(Marker - Offset)) {
        Begin = Marker - Offset;
        CalledGuard = true;
        break;
      }
    }
  }
  if (Begin == InvalidVA)
    return Standalone;
  if (Scan && !CalledGuard && Next != Starts.end() &&
      switchLookupPAC(Img, Begin, Marker, *Next, MarkerWord))
    return InvalidVA;
  const auto Size = Marker - Begin;
  if (Size % 4 || Size >= 4 * limits::ir::kAArch64EntryFillerWords ||
      !Img.hasExecutableCodeOwnerRange(Begin, Size + 4) ||
      Kernel.isReplacementStorage(Begin))
    return Standalone;
  const auto *Bytes = Img.readVA(Begin, Size);
  if (!Bytes)
    return Standalone;
  if (const auto Data = Img.DataInCode.lower_bound(Begin);
      Data != Img.DataInCode.end() && *Data < Marker)
    return Standalone;
  if (CalledGuard) {
    const auto Delta = branch::a64ConditionalBranchDisplacement(
        readLE<uint32_t>(Bytes + Size - 4));
    if (!Delta || *Delta <= 4 ||
        (Next != Starts.end() && uint64_t(*Delta) >= *Next - (Marker - 4)))
      return Standalone;
  }
  // BTI j is an indirect jump landing pad, not a separate call entry.
  if (readLE<uint32_t>(Bytes + Size - 4) == JumpLanding)
    return InvalidVA;
  bool Conditional = false;
  va_t Forward = Begin;
  for (va_t At = Begin; At < Marker; At += 4) {
    const uint32_t Word = readLE<uint32_t>(Bytes + (At - Begin));
    if (const auto Delta = branch::a64ConditionalBranchDisplacement(Word)) {
      Conditional = true;
      if (*Delta > 0 && uint64_t(*Delta) < Marker - At)
        Forward = At + uint64_t(*Delta);
    } else if (branch::A64Branch.matches(Word)) {
      // A tail B can name the next routine. Require a sibling arm
      // branching across the marker into the same labelled region.
      if (Forward <= At || branch::a64BranchTarget(Word, At) != Marker ||
          Next == Starts.end())
        return Standalone;
      const auto Across = branch::a64ConditionalBranchDisplacement(
          readLE<uint32_t>(Bytes + (Forward - Begin)));
      if (Across && *Across > 0 && uint64_t(*Across) > Marker - Forward &&
          uint64_t(*Across) < *Next - Forward)
        return InvalidVA;
      return Standalone;
    } else if (isAArch64BlockEndWord(Word) || isAArch64CallWord(Word) ||
               isAArch64UnallocatedWord(Word)) {
      return Standalone;
    } else if (isFunctionEntryMarkerWordAArch64(Word)) {
      // A landing pad owns its prefix. Still follow the local tests
      // after it: their sibling arms can share this very marker.
      RecoverPrefix = false;
    }
  }
  if (RecoverPrefix && !CalledGuard && MarkerWord != aarch64::kBTI_C)
    return Begin;
  return Conditional ? InvalidVA : Standalone;
}

// An EFI mapping can put constants and real trampolines in executable
// .text. A data word can look like BL, or like a forward CBZ into a real
// prologue. Require a data object covering the word within proved bounds.
// Replacement storage is data. Its live edges are recorded at the patch site.
bool kernelTransferSite(const AArch64LinuxKernelMetadata &Kernel, va_t At,
                        bool Data) {
  const auto within = [At](const auto &Range) {
    return At >= Range.first && At < Range.second && Range.second - At >= 4;
  };
  if (!Data && (within(Kernel.ReadOnlyData) || within(Kernel.UnnamedHypROData)))
    if (const auto Object = Kernel.embeddedDataAt(At))
      Data = Object->second - (At - Object->first) >= 4;
  return !Data;
}

// An enum value inside BTF can itself encode PACIASP or BTI. In a
// mixed mapping the read-only range alone is not enough: require one
// complete, packed BTF container occupying exactly one data object.
bool embeddedBTFMarker(const BinaryImage &Img, va_t At) {
  const auto &K = *Img.AArch64LinuxKernel;
  const auto [Begin, End] = K.ReadOnlyData;
  if (At < Begin || At >= End)
    return false;
  const auto Span = K.embeddedDataAt(At);
  if (!Span || Span->first < Begin || Span->second > End - Span->first ||
      Span->second - (At - Span->first) < 4 ||
      Img.hasBytePatchIn(Span->first, Span->second) ||
      K.isReplacementStorage(At))
    return false;
  const auto *Bytes = Img.readVA(Span->first, Span->second);
  if (!Bytes)
    return false;
  return btf::isPackedTable({Bytes, Span->second});
}

// Flat Images can put the last instructions and kallsyms on the same
// page. A live patch record witnesses the original instruction range,
// not adjacent BL-shaped constants, local labels or the continuation.
bool originalAlternativeCall(const BinaryImage &Img, va_t At, va_t Target) {
  const auto &Alts = Img.AArch64LinuxKernel->Alternatives;
  const auto Next = llvm::upper_bound(
      Alts, At, [](va_t PC, const auto &Alt) { return PC < Alt.Site; });
  if (Next == Alts.begin())
    return false;
  const auto &Alt = *std::prev(Next);
  return At < Alt.continuation() && Target - Alt.Site > Alt.Size &&
         !Img.DataInCode.contains(Target) &&
         aarch64LinuxAlternativeIsCurrent(Img, Alt);
}

// Linux uses BL for return-stack maintenance without calling a function.
// Ignore just that edge: a real call elsewhere still supplies its target.
bool kernelCallEvidence(const BinaryImage &Img, va_t At, va_t Target) {
  const auto &Kernel = *Img.AArch64LinuxKernel;
  if (Target - At == 4) {
    // A chain of BL .+4, with LR saved outside the chain.
    constexpr uint32_t LinkNext = 0x94000001;
    if ((At >= 4 && wordAt(Img, At - 4) == LinkNext) ||
        wordAt(Img, Target) == LinkNext)
      return Kernel.hasEmbeddedTextStart(Target);
  } else if (Target - At == 8 && wordAt(Img, At + 4) == 0x14000000 &&
             wordAt(Img, Target) == 0xd538203e &&
             wordAt(Img, Target + 4) == 0xd65f03c0) {
    // Terminal link: BL 2f; B .; 2: MRS X30, TTBR1_EL1; RET.
    // The longer vector sequence requires its own patch and label proof.
    return Kernel.hasEmbeddedTextStart(Target);
  }
  return true;
}

} // namespace

void AArch64EntryScan::recordConditionalTarget(va_t Target) {
  const va_t Word = Target / branch::A64InstructionBytes;
  ConditionalTargets[Word / TargetGroupWords] |= uint64_t{1}
                                                 << (Word % TargetGroupWords);
}

// The loader has already relocated the branch and excluded internal labels.
// Merge this evidence once, before classifying markers across scan chunks.
void AArch64EntryScan::recordReplacementTargets(const BinaryImage &Img) {
  const auto &Kernel = *Img.AArch64LinuxKernel;
  for (const auto &Edge : Kernel.ReplacementTransfers) {
    const auto Alts = aarch64LinuxAlternativesFrom(Img, Edge.Site);
    if (Alts.empty() || Alts.front().Site != Edge.Site ||
        !aarch64LinuxAlternativeIsCurrent(Img, Alts.front()))
      continue;
    const auto &Alt = Alts.front();
    if (Edge.IsCall) {
      // The replacement's end label names the original continuation,
      // not a separately called function.
      if (Edge.Target != Alt.continuation() &&
          !Img.DataInCode.contains(Edge.Target) &&
          Img.hasExecutableCodeOwnerRange(Edge.Target, 4) &&
          kernelCallEvidence(Img, Edge.Instruction, Edge.Target))
        DirectTargets.insert(Edge.Target);
    } else if (Edge.Target > Edge.Instruction) {
      const auto *Code = Kernel.replacementBytes(Alt).data();
      const auto Word = readLE<uint32_t>(Code + (Edge.Instruction - Edge.Site));
      if (branch::a64ConditionalBranchDisplacement(Word))
        recordConditionalTarget(Edge.Target);
    }
  }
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

va_t aarch64EntryAtMarker(const BinaryImage &Img, va_t Addr,
                          const InternalNoReturnIndex &NoReturn,
                          const AArch64EntryScan *Scan, bool RecoverPrefix) {
  const auto Marker = wordAt(Img, Addr);
  if (!Marker || !isFunctionEntryMarkerWordAArch64(*Marker))
    return InvalidVA;
  va_t Start = Addr;
  if (Img.AArch64LinuxKernel) {
    if (embeddedBTFMarker(Img, Addr))
      return InvalidVA;
    Start = kernelMarkerEntry(Img, Addr, *Marker, Scan, RecoverPrefix);
    if (Start == InvalidVA)
      return InvalidVA;
  }
  va_t LastConditionalTarget = Scan ? Scan->lastConditionalTarget(Addr) : 0;
  // A shrink-wrapped PAC or frame push can follow a conditional fast
  // exit. Never borrow a terminator from *before* the enclosing text
  // label as evidence for that interior marker. A genuine terminator
  // after the label still works in regions omitted from kallsyms.
  if (const auto *Kernel = Img.AArch64LinuxKernel.get()) {
    if (Img.BytePatchRanges.empty() &&
        llvm::binary_search(Kernel->EmbeddedSwitchMarkers, Addr))
      return InvalidVA;
    const auto &Starts = Kernel->EmbeddedTextStarts;
    const auto It = llvm::lower_bound(Starts, Addr);
    // A lone marker falls straight into the next label. It cannot by
    // itself establish a separate body in an otherwise unlabelled gap.
    // Direct call targets and named entries have independent evidence.
    if (Start == Addr && It != Starts.end() && *It - Addr == 4)
      return InvalidVA;
    if (Start == Addr && It != Starts.begin() &&
        (It == Starts.end() || *It != Addr))
      LastConditionalTarget = std::max(LastConditionalTarget, *std::prev(It));
  }
  // Any terminator after the last incoming branch suffices. Check the cheap
  // instruction boundaries before proving that a preceding call cannot
  // return. A previous prologue closes this marker's search window.
  llvm::SmallVector<va_t, 4> Calls;
  for (va_t Before = Addr;
       Before >= 4 && Before > LastConditionalTarget &&
       Addr - Before < 4 * limits::ir::kAArch64EntryFillerWords;) {
    Before -= 4;
    const auto Word = wordAt(Img, Before);
    // A BR immediately before BTI c can dispatch backwards through
    // inline code slots. A call into the fragment is independent evidence.
    if (Word && (*Word == aarch64::kBR_X16 || *Word == aarch64::kBR_X17) &&
        Scan && Addr - Before == 4 && *Marker == aarch64::kBTI_C) {
      if (const auto D = aarch64::carryDispatch(Img, Before)) {
        for (va_t PC = D->Detached; PC <= D->Anchor; PC += 4)
          if (Scan->DirectTargets.contains(PC))
            return Start;
        return InvalidVA;
      }
    }
    // An initially taken static key is a conditional branch. The linear
    // arm just scanned and the patched branch can join at a PAC, even
    // when a weak definition has lost its kallsyms name. A return or a
    // different terminator in the arm would already have stopped us.
    if (Word && Img.AArch64LinuxKernel && Scan && Calls.empty() &&
        (*Marker == 0xd503233f || *Marker == 0xd503237f) &&
        branch::A64Branch.matches(*Word) &&
        !Scan->DirectTargets.contains(Addr) &&
        !Img.AArch64LinuxKernel->hasEmbeddedTextStart(Addr)) {
      const auto Target = branch::a64BranchTarget(*Word, Before);
      if (Target &&
          (*Target == Addr ||
           (*Target == Addr - 4 && wordAt(Img, *Target) == JumpLanding &&
            !Img.AArch64LinuxKernel->hasEmbeddedTextStart(*Target)))) {
        const auto Labels = aarch64LinuxJumpLabelsFrom(Img, Before);
        if (!Labels.empty() && Labels.front().Site == Before &&
            Labels.front().Target == *Target &&
            aarch64LinuxJumpLabelIsCurrent(Img, Labels.front()))
          return InvalidVA;
      }
    }
    if (!Word || isAArch64BlockEndWord(*Word))
      return Start;
    if (isFunctionEntryMarkerWordAArch64(*Word))
      break;
    const va_t Callee = a64fast::directCallTarget(*Word, Before);
    if (Callee != InvalidVA)
      Calls.push_back(Callee);
  }
  // Linux can pack alternative replacements after RET. The run can
  // exceed the lookback or itself contain a PAC marker. Only the end
  // of this storage at a confirmed text start is a boundary; neither
  // an unlabelled marker nor a local conditional target suffices.
  if (const auto *Kernel = Img.AArch64LinuxKernel.get();
      Kernel && Addr >= 4 && LastConditionalTarget < Addr &&
      Kernel->isReplacementStorage(Addr - 4) &&
      Kernel->hasEmbeddedTextStart(Addr))
    return Start;
  const bool AfterCall = llvm::any_of(Calls, [&](va_t Callee) {
    return NoReturn.mayNeverReturn(Callee) && NoReturn.neverReturns(Callee, 0);
  });
  return AfterCall ? Start : InvalidVA;
}

// The exception trampoline links to a label in its own vector.
// The link points at a self-loop and the continuation reads TTBR1_EL1
// into x30. Only ignore this BL as evidence for a separate entry.
struct VectorPatches {
  va_t Base = InvalidVA;
  std::optional<std::vector<AArch64LinuxPhysicalPatch>> Sites;
};

static bool isVectorLink(const BinaryImage &Img, va_t At, VectorPatches &Seen) {
  const auto *Kernel = Img.AArch64LinuxKernel.get();
  if (!Kernel || Img.IsRelocatable || !Img.BytePatchRanges.empty() ||
      (Img.Format != BinaryFormat::Raw && Img.Format != BinaryFormat::COFF))
    return false;
  const auto *Code = Img.readVA(At, 16);
  if (!Code || readLE<uint32_t>(Code + 4) != 0x14000000u ||
      readLE<uint32_t>(Code + 8) != 0xd538203eu ||
      readLE<uint32_t>(Code + 12) != 0x91400bdeu)
    return false;
  const auto &Starts = Kernel->EmbeddedTextStarts;
  const auto End = llvm::upper_bound(Starts, At);
  if (End == Starts.begin() || End == Starts.end() || *End - At < 16)
    return false;
  const auto Base = *std::prev(End);
  const auto Length = At + 16 - Base;
  if (!Kernel->supportsTextLabel(Base, "tramp_vectors", Length) ||
      !Kernel->supportsTextLabel(Base, "__entry_tramp_text_start", Length))
    return false;
  // The control-flow index omits patches to system and arithmetic
  // instructions. Read the physical records once per vector table in
  // this scan and check all four instructions, including the ADD.
  if (Seen.Base != Base) {
    Seen.Base = Base;
    Seen.Sites = aarch64LinuxPhysicalPatches(Img, Base, *End);
  }
  if (!Seen.Sites || llvm::any_of(*Seen.Sites, [&](const auto &Patch) {
        return Patch.Site < At + 16 && Patch.Site + Patch.Size > At;
      }))
    return false;
  const auto &Keys = Kernel->JumpLabels;
  const auto Key = llvm::lower_bound(
      Keys, At, [](const auto &K, va_t PC) { return K.Site < PC; });
  const auto Data = Img.DataInCode.lower_bound(At);
  return (Key == Keys.end() || Key->Site >= At + 16) &&
         (Data == Img.DataInCode.end() || *Data >= At + 16) &&
         Img.hasExecutableCodeOwnerRange(At, 16) &&
         !Img.hasUnappliedCodeRelocation(At, 16);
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

  // Forward branches usually land in the same scan range. Accumulate
  // each group locally before merging it once into the worker's map.
  // An edge can cross a worker boundary or the end of the mapping.
  constexpr va_t WordBytes = branch::A64InstructionBytes;
  constexpr va_t GroupBytes = WordBytes * TargetGroupWords;
  const va_t First = Cur / GroupBytes;
  std::vector<uint64_t> Pending;
  if (Img.AArch64LinuxKernel && Cur < End)
    Pending.resize(std::min<va_t>(DataSize, End - Cur) / GroupBytes + 1);
  const auto Record = [&](va_t Target) {
    const auto I = Target / GroupBytes - First;
    if (I < Pending.size())
      Pending[I] |= uint64_t{1} << (Target / WordBytes % TargetGroupWords);
    else
      Entries.recordConditionalTarget(Target);
  };

  const auto Owned = [&](va_t At) {
    return Ownership.contains(At, WordBytes) ||
           Img.hasExecutableCodeOwnerRange(At, WordBytes);
  };
  // Embedded read-only objects can encode calls or branches. Do not
  // suppress independent prologues in nested executable mappings.
  const auto *Kernel = Img.AArch64LinuxKernel.get();
  const auto TransferSite = [&](va_t At) {
    return !Kernel || kernelTransferSite(*Kernel, At,
                                         !Img.BytePatchRanges.empty() &&
                                             Img.DataInCode.count(At));
  };
  VectorPatches Vectors;
  const auto Call = [&](va_t At, uint32_t Word) {
    if (Word == 0x94000002u && isVectorLink(Img, At, Vectors))
      return;
    const va_t Target = a64fast::directCallTarget(Word, At);
    if (Target != InvalidVA && !Entries.DirectTargets.contains(Target) &&
        Owned(At) &&
        (Ownership.contains(Target, 1) ||
         Img.hasExecutableCodeOwnerAt(Target)) &&
        (!MayHoldData || !InDataPage(At) ||
         (Kernel && originalAlternativeCall(Img, At, Target))) &&
        TransferSite(At) && (!Kernel || kernelCallEvidence(Img, At, Target)))
      Entries.DirectTargets.insert(Target);
  };
  const auto Forward = [&](va_t At, int64_t Disp) {
    if (Disp > 0 && static_cast<uint64_t>(Disp) <= InvalidVA - At &&
        Owned(At) && TransferSite(At))
      Record(At + Disp);
  };
  const auto Marker = [&](va_t At) {
    // Leave the decision on a frame save to kernelMarkerEntry: a
    // labelled prefix may own the save without an adjacent return.
    if (Owned(At))
      Entries.EntryCandidates.push_back(At);
  };

  // Data and instruction addresses advance together through a scan.
  // Filter KCFI preambles even when their bits encode a call or branch.
  const auto DataEnd = Img.DataInCode.end();
  auto NextData = Img.AArch64LinuxKernel && Img.BytePatchRanges.empty()
                      ? Img.DataInCode.lower_bound(Cur)
                      : DataEnd;
  // Classify only complete, mapped groups. Keep each collection in
  // address order and let the scalar loop handle a short tail.
  if (!Pending.empty() && Cur >= Seg->VA && Cur - Seg->VA < DataSize) {
    const size_t Offset = Cur - Seg->VA;
    llvm::ArrayRef<uint8_t> Bytes(Data + Offset,
                                  std::min<va_t>(End - Cur, DataSize - Offset));
    AArch64EntryMasks Masks;
    constexpr size_t GroupSize = AArch64EntryMasks::Words * WordBytes;
    while (Bytes.size() >= GroupSize) {
      const size_t Count = scanAArch64EntryMasks(Bytes, Masks);
      if (!Count)
        break;
      for (size_t B = 0; B < Count; ++B) {
        // Check once per word before publishing this group's hits to
        // the worker. Cancellation discards the entire worker result.
        if (Control)
          for (size_t I = 0; I != AArch64EntryMasks::Words; ++I)
            Control->check();
        const auto Group = Cur + B * GroupSize;
        while (NextData != DataEnd && *NextData < Group + GroupSize) {
          const auto I = (*NextData++ - Group) / WordBytes;
          const auto Keep = ~(uint64_t{1} << I);
          Masks.Calls[B] &= Keep;
          Masks.Forward[B] &= Keep;
          Masks.Markers[B] &= Keep;
        }
        const auto ForEach = [&](uint64_t Bits, auto Visit) {
          for (; Bits; Bits &= Bits - 1)
            Visit(B * GroupSize + std::countr_zero(Bits) * WordBytes);
        };
        ForEach(Masks.Calls[B], [&](size_t I) {
          Call(Cur + I, readLE<uint32_t>(Bytes.data() + I));
        });
        ForEach(Masks.Forward[B], [&](size_t I) {
          const auto Word = readLE<uint32_t>(Bytes.data() + I);
          if (const auto Disp = branch::a64ConditionalBranchDisplacement(Word))
            Forward(Cur + I, *Disp);
        });
        ForEach(Masks.Markers[B], [&](size_t I) { Marker(Cur + I); });
      }
      Cur += Count * GroupSize;
      Bytes = Bytes.drop_front(Count * GroupSize);
    }
  }

  for (; Cur <= End && End - Cur >= 4; Cur += 4) {
    func_detect_detail::checkCancellation(Control);
    size_t Off = static_cast<size_t>(Cur - Seg->VA);
    if (Off + 4 > DataSize)
      break;
    if (NextData != DataEnd && *NextData < Cur + WordBytes) {
      do {
        ++NextData;
      } while (NextData != DataEnd && *NextData < Cur + WordBytes);
      continue;
    }
    const uint32_t Word = readLE<uint32_t>(Data + Off);
    // BL, conditional branches, PAC and BTI share the branch/system
    // class. A frame push is the only other possible entry marker.
    if (!aarch64::isBranchOrSystem(Word) && !isAArch64FramePushWord(Word))
      continue;
    if (branch::A64BranchLink.matches(Word))
      Call(Cur, Word);
    else if (const auto Disp = branch::a64ConditionalBranchDisplacement(Word))
      Forward(Cur, *Disp);
    else if (isFunctionEntryMarkerWordAArch64(Word))
      Marker(Cur);
  }

  if (Pending.empty())
    return;
  const auto Count = llvm::count_if(Pending, [](uint64_t M) { return M != 0; });
  Entries.ConditionalTargets.reserve(Entries.ConditionalTargets.size() + Count);
  for (size_t I = 0; I < Pending.size(); ++I)
    if (Pending[I])
      Entries.ConditionalTargets[First + I] |= Pending[I];
}

} // namespace func_detect_detail

namespace {

struct CallbackArgument {
  va_t Target;
  size_t Length;
};

bool writablePointer(const BinaryImage &Img, va_t Base, uint64_t Offset) {
  constexpr auto Width = sizeof(uint64_t);
  if (InvalidVA - Base < Offset + Width - 1)
    return false;
  const va_t Slot = Base + Offset;
  const Section *S = Img.getSectionFor(Slot);
  return S && !S->isExecutable() && S->isWritable() &&
         S->contains(Slot + Width - 1) && Img.readVA(Slot, Width);
}

// A linked Windows ARM64 leaf may have no unwind entry, even when a
// different function passes its address as a callback. Only inspect the
// selected callers' unwind ranges. The page base by itself names no code.
std::optional<CallbackArgument> callbackArgument(const BinaryImage &Img,
                                                 const uint8_t *P, va_t PC,
                                                 size_t Left) {
  using namespace aarch64;
  const uint32_t Page = readLE<uint32_t>(P);
  if ((Page & kADRP_Mask) != kADRP_Op || (Page & kRdMask) == kRdMask)
    return std::nullopt;
  const uint32_t Add = readLE<uint32_t>(P + 4);
  // ADD X0, Xpage, #offset, with neither a shifted offset nor a W write.
  if ((Add & ~branch::A64AddImm12.mask()) !=
      (0x91000000u | ((Page & kRdMask) << 5)))
    return std::nullopt;
  const va_t Target =
      *decodePCRelativeAddress(Page, PC) + branch::A64AddImm12.extract(Add);
  const uint32_t Next = readLE<uint32_t>(P + 8);
  if (branch::A64BranchLink.matches(Next))
    return CallbackArgument{Target, 12};
  // For a register call the entry may be loaded after the argument.
  // Follow only the exact page/load/call chain, never a clobber of X0.
  size_t At = 8;
  unsigned Reg = 0;
  bool ExactSlot = false;
  if ((Next & kADRP_Mask) == kADRP_Op) {
    Reg = Next & kRdMask;
    if (!Reg || Reg == kRdMask || Left < 20)
      return std::nullopt;
    At += 4;
    // A caller can keep the address of the pointer slot across calls:
    // ADRP Xp; ADD Xs, Xp, #offset; LDR Xt, [Xs]; BLR Xt. Neither
    // address calculation nor the load may overwrite the argument.
    const auto Slot = readLE<uint32_t>(P + At);
    if ((Slot & ~(branch::A64AddImm12.mask() | kRdMask)) ==
        (0x91000000u | (Reg << 5))) {
      const auto Offset = branch::A64AddImm12.extract(Slot);
      Reg = Slot & kRdMask;
      if (!Reg || Reg == kRdMask || Left < 24 || Offset % sizeof(uint64_t) ||
          Img.hasBytePatchIn(PC, 24) ||
          !writablePointer(Img, *decodePCRelativeAddress(Next, PC + 8), Offset))
        return std::nullopt;
      ExactSlot = true;
      At += 4;
    }
  }
  const uint32_t Load = readLE<uint32_t>(P + At);
  if ((Load & 0xFFC00000u) == 0xF9400000u) {
    if (Left - At < 8 || (Reg && ((Load >> 5) & kRdMask) != Reg) ||
        (ExactSlot && branch::A64AddImm12.extract(Load)))
      return std::nullopt;
    Reg = Load & kRdMask;
    if (!Reg || Reg == kRdMask)
      return std::nullopt;
    At += 4;
  } else if (Reg) {
    return std::nullopt;
  }
  const uint32_t Call = readLE<uint32_t>(P + At);
  const unsigned Callee = (Call >> 5) & kRdMask;
  if ((Call & 0xFFFFFC1Fu) != 0xD63F0000u || !Callee || Callee == kRdMask ||
      (Reg && Callee != Reg))
    return std::nullopt;
  return CallbackArgument{Target, At + 4};
}

bool overlapsData(const BinaryImage &Img, va_t Start, size_t Length) {
  const auto It = Img.DataInCode.lower_bound(Start);
  return It != Img.DataInCode.end() && *It - Start < Length;
}

// A leaf which tail-calls a writable function pointer has no RET. The
// load must use the page base and the branch must use the loaded pointer.
bool isPointerTail(const BinaryImage &Img, va_t Start) {
  using namespace aarch64;
  const auto *P = Img.readVA(Start, 12);
  if (!P || !Img.hasExecutableCodeOwnerRange(Start, 12) ||
      overlapsData(Img, Start, 12))
    return false;
  const uint32_t Page = readLE<uint32_t>(P);
  const unsigned Reg = Page & kRdMask;
  const uint32_t Load = readLE<uint32_t>(P + 4);
  const unsigned Loaded = Load & kRdMask;
  if (Reg == kRdMask || Loaded == kRdMask || (Page & kADRP_Mask) != kADRP_Op ||
      (Load & ~branch::A64AddImm12.mask()) !=
          (0xF9400000u | (Reg << 5) | Loaded) ||
      readLE<uint32_t>(P + 8) != (0xD61F0000u | (Loaded << 5)))
    return false;
  const va_t Base = *decodePCRelativeAddress(Page, Start);
  return writablePointer(Img, Base,
                         branch::A64AddImm12.extract(Load) * sizeof(uint64_t));
}

} // namespace

void FuncDetector::addWindowsArm64Callbacks(
    const BinaryImage &Img, Decoder &Dec,
    std::vector<std::pair<va_t, std::string>> &Functions) {
  if (Img.Arch != Arch::AArch64 || Img.Format != BinaryFormat::COFF ||
      Img.IsRelocatable)
    return;
  FuncDetector Probe;
  for (const auto &Function : Functions)
    Probe.Entries.insert(Function.first);
  std::set<va_t> Targets;
  for (const auto &EH : Img.ExceptionMetadata.Functions) {
    const va_t Entry = EH.CodeRange.Begin;
    if (EH.ParseStatus != ExceptionParseStatus::Complete ||
        EH.Kind != RuntimeFunctionKind::Primary || !EH.CodeRange.isValid() ||
        !Probe.Entries.count(Entry))
      continue;
    const auto Size = EH.CodeRange.size();
    const uint8_t *P = Img.readVA(Entry, Size);
    if (!P || !Img.hasExecutableCodeOwnerRange(Entry, Size))
      continue;
    for (size_t I = 0; Size - I >= 12; I += 4) {
      const auto Arg = callbackArgument(Img, P + I, Entry + I, Size - I);
      if (!Arg || overlapsData(Img, Entry + I, Arg->Length))
        continue;
      const va_t Target = Arg->Target;
      if (Target < 4 || Probe.Entries.count(Target) || Targets.count(Target) ||
          !Img.isFunctionEntryCandidateAt(Target) ||
          Img.ExceptionMetadata.findFunction(Target) ||
          !Img.hasExecutableCodeOwnerRange(Target - 4, 8) ||
          overlapsData(Img, Target - 4, 8))
        continue;
      // A branch to an internal label is not proof of a new entry.
      const auto *Before = Img.readVA(Target - 4, 4);
      if (!Before)
        continue;
      const uint32_t Word = readLE<uint32_t>(Before);
      if ((Word >> 16) == 0 || Word == 0xD65F03C0u) // UDF or RET X30
        Targets.insert(Target);
    }
  }
  const auto OriginalSize = Functions.size();
  std::vector<LowOp> ProbeOps;
  for (va_t Target : Targets)
    if (isPointerTail(Img, Target) ||
        Probe.verifyFunctionDecode(Img, Dec, ProbeOps, Target, false, true))
      Functions.emplace_back(Target, Img.getFunctionNameAt(Target));
  if (OriginalSize != Functions.size())
    llvm::stable_sort(Functions, [](const auto &A, const auto &B) {
      return A.first < B.first;
    });
}

} // namespace neverd

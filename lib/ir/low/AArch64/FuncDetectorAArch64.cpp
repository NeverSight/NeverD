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

#include "neverd/decode/AArch64/AArch64FastClassify.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/low/FuncDetector.h"
#include "neverd/ir/low/InternalNoReturn.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/FunctionDiscovery.h"
#include "neverd/support/AArch64Literal.h"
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
  // A shrink-wrapped PAC or frame push can follow a conditional fast
  // exit. Never borrow a terminator from *before* the enclosing text
  // label as evidence for that interior marker. A genuine terminator
  // after the label still works in regions omitted from kallsyms.
  if (const auto *Kernel = Img.AArch64LinuxKernel.get()) {
    if (Img.BytePatchRanges.empty() &&
        llvm::binary_search(Kernel->EmbeddedSwitchMarkers, Addr))
      return false;
    const auto &Starts = Kernel->EmbeddedTextStarts;
    const auto It = llvm::lower_bound(Starts, Addr);
    // A lone marker falls straight into the next label. It cannot by
    // itself establish a separate body in an otherwise unlabelled gap.
    // Direct call targets and named entries have independent evidence.
    if (It != Starts.end() && *It - Addr == 4)
      return false;
    if (It != Starts.begin() && (It == Starts.end() || *It != Addr))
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

va_t aarch64KernelMarkerStart(const BinaryImage &Img, va_t Addr) {
  const auto &Kernel = *Img.AArch64LinuxKernel;
  const auto &Starts = Kernel.EmbeddedTextStarts;
  const auto It = llvm::lower_bound(Starts, Addr);
  if (It == Starts.begin() || (It != Starts.end() && *It == Addr) ||
      Kernel.LinkerAddresses.contains(Addr))
    return Addr;

  const auto Marker = wordAt(Img, Addr);
  if (!Marker || *Marker == 0xD503245F) // bti c
    return Addr;
  // A lone frame save cannot establish a body before the very next
  // label. Direct calls and independently labelled entries keep priority.
  if (It != Starts.end() && *It - Addr == 4 && isAArch64FramePushWord(*Marker))
    return InvalidVA;

  // The return address save may follow argument setup, an early test
  // or the two NOPs reserved by ftrace. Use only a text label in this
  // marker's own fallthrough. Whole regions (EFI stubs and nVHE code)
  // can be missing from kallsyms, so a gap alone proves nothing.
  const va_t Start = *std::prev(It);
  const uint64_t Size = Addr - Start;
  if (Size % 4 || Size >= 4 * limits::ir::kAArch64EntryFillerWords ||
      !Img.hasExecutableCodeOwnerRange(Start, Size + 4))
    return Addr;
  const uint8_t *Bytes = Img.readVA(Start, Size);
  if (!Bytes)
    return Addr;
  for (uint64_t Off = 0; Off < Size; Off += 4) {
    const uint32_t Word = readLE<uint32_t>(Bytes + Off);
    if (isAArch64BlockEndWord(Word) || isAArch64CallWord(Word) ||
        isFunctionEntryMarkerWordAArch64(Word))
      return Addr;
  }
  return Start;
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
  VectorPatches Vectors;
  const auto Call = [&](va_t At, uint32_t Word) {
    if (Word == 0x94000002u && isVectorLink(Img, At, Vectors))
      return;
    const va_t Target = a64fast::directCallTarget(Word, At);
    if (Target != InvalidVA && !Entries.DirectTargets.contains(Target) &&
        Owned(At) &&
        (Ownership.contains(Target, 1) ||
         Img.hasExecutableCodeOwnerAt(Target)) &&
        !(MayHoldData && InDataPage(At)))
      Entries.DirectTargets.insert(Target);
  };
  const auto Forward = [&](va_t At, int64_t Disp) {
    if (Disp > 0 && static_cast<uint64_t>(Disp) <= InvalidVA - At && Owned(At))
      Record(At + Disp);
  };
  const auto Marker = [&](va_t At, uint32_t Word) {
    // An unindexed frame save needs an adjacent link return. Direct calls
    // and BTI/PAC markers keep their independent evidence in either scan.
    if (Owned(At) &&
        (!isAArch64FramePushWord(Word) || matchesKernelTextStart(Img, At) ||
         followsLinkReturn(Img, At)))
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
        ForEach(Masks.Markers[B], [&](size_t I) {
          Marker(Cur + I, readLE<uint32_t>(Bytes.data() + I));
        });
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
      Marker(Cur, Word);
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

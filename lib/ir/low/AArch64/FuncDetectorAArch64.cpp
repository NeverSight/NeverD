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
#include "neverd/ir/low/FuncDetector.h"
#include "neverd/ir/low/InternalNoReturn.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/FunctionDiscovery.h"
#include "neverd/support/AArch64Literal.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/BranchEncoding.h"
#include "neverd/support/ProloguePatterns.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <bit>
#include <iterator>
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
    // A frame save after zero padding is the same weak evidence the
    // loader checked. Do not reintroduce a rejected interior prologue.
    // Keep independent BL targets above and BTI/PAC markers here.
    if (Marker &&
        (!isAArch64FramePushWord(Word) || matchesKernelTextStart(Img, Cur) ||
         followsLinkReturn(Img, Cur)))
      Entries.EntryCandidates.push_back(Cur);
  }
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

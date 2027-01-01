//===- AArch64LinuxFrames.cpp - Kernel frames and CFI bounds
//----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "AArch64LinuxFrames.h"

#include "DWARF/EHFrameDetail.h"

#include "neverd/support/AArch64Literal.h"
#include "neverd/support/ISAEncoding.h"

#include "llvm/ADT/StringExtras.h"

#include <iterator>

namespace neverd::linux_arm64 {

// Clang emits a table of B instructions, optionally with BTI c before
// each one. The linker may align the end well beyond the last slot. Prove
// the run from both linker bounds and its bytes, never from a suffix or
// the distance to the next symbol.
CFIJumpSlots readCFIJumpSlots(const BinaryImage &Image,
                              const AArch64LinuxKernelMetadata &Metadata,
                              va_t Start, va_t End) {
  if (!Start || Start >= End || End == InvalidVA || (Start | End) % 4 ||
      Metadata.isReplacementStorage(Start) ||
      kernelTextSize(Metadata, Start, End - Start) != End - Start ||
      Metadata.mayPatchInstructions(Image, Start, End))
    return {};
  const auto Jump =
      llvm::lower_bound(Metadata.JumpLabels, Start,
                        [](const auto &J, va_t VA) { return J.Site < VA; });
  if (Jump != Metadata.JumpLabels.end() && Jump->Site < End)
    return {};
  const auto *Bytes = fileBytes(Image, Start, End - Start, true);
  if (!Bytes)
    return {};
  const unsigned Width = readLE<uint32_t>(Bytes) == aarch64::kBTI_C ? 8 : 4;
  CFIJumpSlots Slots;
  Slots.Start = Start;
  Slots.End = End;
  Slots.Width = Width;
  for (va_t PC = Start; PC < End; PC += Width) {
    const auto *Slot = Bytes + (PC - Start);
    const uint32_t First = readLE<uint32_t>(Slot);
    if (!First) {
      if (!llvm::all_of(llvm::ArrayRef(Slot, End - PC),
                        [](uint8_t B) { return B == 0; }))
        return {};
      Slots.End = PC;
      break;
    }
    if (End - PC < Width || (Width == 8 && First != aarch64::kBTI_C))
      return {};
    const uint32_t Word = Width == 4 ? First : readLE<uint32_t>(Slot + 4);
    if (!branch::A64Branch.matches(Word))
      return {};
    const auto Target = branch::a64BranchTarget(Word, PC + Width - 4);
    if (!Target || (*Target >= Start && *Target < End) ||
        Metadata.isReplacementStorage(*Target))
      return {};
    const auto *Entry = fileBytes(Image, *Target, 4, true);
    if (!Entry)
      return {};
    if (Image.Format != BinaryFormat::ELF) {
      const auto W = readLE<uint32_t>(Entry);
      // An isolated slot has the same destination as a whole-image run.
      // In particular a PAC/BTI landing pad can be absent from the
      // selected function set, even when the linear scan would find it.
      if (!isAArch64UnallocatedWord(W) && W >> 16)
        Slots.Targets.insert(*Target);
    }
  }
  return Slots;
}

// A sanitizer handler needs all three inputs; a format entry also forwards
// an unknown register and stack suffix. A B (optionally after BTI) creates
// neither a new signature nor a return. Require slot and body to agree.
void CFIJumpSlots::bindCallback(const BinaryImage &Image,
                                AArch64LinuxKernelMetadata &Kernel, va_t Slot,
                                llvm::StringRef Name) const {
  using ABI = AArch64LinuxRoutineABI;
  if (!Name.consume_back(".cfi_jt"))
    return;
  const auto Expected = cfiCallbackABI(Name);
  if (!Expected || Kernel.mayPatchInstructions(Image, Slot, Slot + Width))
    return;
  const va_t PC = Slot + Width - 4;
  const auto Word = readLE<uint32_t>(fileBytes(Image, PC, 4, true));
  const auto Target = *branch::a64BranchTarget(Word, PC);
  const auto Body = Kernel.RoutineABIs.find(Target);
  if (Body != Kernel.RoutineABIs.end() &&
      (Body->second == Expected ||
       (Expected == ABI::TCPTasklet && Body->second == ABI::TCPTaskletData)))
    Kernel.RoutineABIs.try_emplace(Slot, Body->second);
}

// A jump-table alias can inherit the size of the whole group, even at
// its last slot. Type-id markers denote addresses, not byte-sized functions.
// Keep the labels and let actual function aliases name the slots.
void publishELFCFIJumpSlots(BinaryImage &Image,
                            AArch64LinuxKernelMetadata &Kernel,
                            const CFIJumpSlots &Slots) {
  if (Slots.Start == Slots.End)
    return;
  std::vector<bool> Named((Slots.End - Slots.Start) / Slots.Width);
  for (auto &Sym : Image.Symbols) {
    if (!Sym.IsFunc || !Slots.contains(Sym.Addr))
      continue;
    if (Sym.Origin == NameOrigin::Stated) {
      if (Sym.Size == 1 && Sym.Name.starts_with("__typeid__") &&
          Sym.Name.ends_with("_global_addr")) {
        Sym.IsFunc = false;
        Sym.Size = 0;
        continue;
      }
      Sym.Size = Slots.Width;
      Slots.bindCallback(Image, Kernel, Sym.Addr, Sym.Name);
    }
    Named[(Sym.Addr - Slots.Start) / Slots.Width] = true;
  }
  // Some vmlinux builds discard individual local symbols. Only complete
  // branches in the proved run can fill those holes, not linker padding.
  for (size_t I = 0; I < Named.size(); ++I)
    if (!Named[I])
      Image.Symbols.push_back(
          Symbol::makeFunc(Slots.Start + I * Slots.Width, Slots.Width));
}

// A static-key test can skip a leaf return and enter a shrink-wrapped
// slow path. Require both slow outcomes to rejoin the original return:
// a jump-table edge by itself could just as well be a sibling call.
std::optional<va_t> staticKeyExit(const BinaryImage &Image,
                                  const AArch64LinuxJumpLabel &Jump, va_t Begin,
                                  va_t Limit) {
  const va_t Site = Jump.Site;
  if (Jump.InitiallyTaken || (Site != Begin && Site - Begin != 4) ||
      Site >= Limit || Limit - Site < 28 || Jump.Target != Site + 12)
    return std::nullopt;
  const auto *Bytes = fileBytes(Image, Begin, Limit - Begin, true);
  if (!Bytes)
    return std::nullopt;
  const auto word = [&](va_t PC) {
    return readLE<uint32_t>(Bytes + (PC - Begin));
  };
  // The static key can land on a jump-only BTI pad before PACIASP.
  // A call-compatible pad could introduce an independent entry.
  const va_t Sign = Jump.Target + (word(Jump.Target) == 0xd503249f ? 4 : 0);
  if ((Site != Begin && word(Begin) != aarch64::kBTI_C) ||
      word(Site + 4) != 0x2a1f03e0 || // mov w0, wzr
      word(Site + 8) != 0xd65f03c0 || // ret
      word(Sign) != 0xd503233f)       // paciasp
    return std::nullopt;
  for (va_t PC = Sign + 4; PC <= Limit - 8; PC += 4) {
    const auto Word = word(PC);
    if (isAArch64CallWord(Word))
      continue;
    if (const auto Delta = branch::a64ConditionalBranchDisplacement(Word)) {
      if (word(PC - 4) == 0xd50323bf && // autiasp
          relativeAddress(PC, *Delta) == Site + 4 &&
          branch::A64Branch.matches(word(PC + 4)) &&
          branch::a64BranchTarget(word(PC + 4), PC + 4) == Site + 8)
        return PC + 8;
      break;
    }
    if (hasControlTransfer(Word) || isAArch64UnallocatedWord(Word))
      break;
  }
  return std::nullopt;
}

// Flat Images have no section directory. Newer kernels retain the frame
// headers for shadow-call-stack patching. Only a frame starting at the
// same text symbol supplies an extent; a frame alone may be a cold part
// or cover an entire CFI jump table. Do not interpret the unwind program.
FrameRanges readKernelFrames(BinaryImage &Image,
                             const linux_arm64::KernelSymbols &Symbols) {
  const auto [Begin, End] = Symbols.EHFrame;
  if (Begin >= End)
    return {};
  const auto *Bytes = fileBytes(Image, Begin, End - Begin);
  if (!Bytes || (Begin | End) % 4)
    return {};
  auto Headers = dwarf_eh::detail::parseFrameHeaders(
      Image, {Bytes, static_cast<size_t>(End - Begin), Begin}, {});
  if (Headers.ParseStatus != ExceptionParseStatus::Complete) {
    Image.addLoadDiagnostic("linux.arm64.invalid_eh_frame",
                            "Incomplete embedded .eh_frame headers");
    return {};
  }
  FrameRanges Ranges;
  Ranges.reserve(Headers.FDEs.size());
  for (const auto &Frame : Headers.FDEs) {
    const va_t PC = Frame.InitialLocation, Size = Frame.AddressRange;
    if (!Size || (PC | Size) % 4 || Size >= InvalidVA - PC ||
        (PC < End && PC + Size > Begin) || !fileBytes(Image, PC, Size, true))
      continue;
    Ranges.emplace_back(PC, PC + Size);
  }
  llvm::sort(Ranges);
  // Ambiguous and nested frames cannot prove an independent entry.
  va_t Limit = 0;
  auto Out = Ranges.begin();
  for (auto It = Ranges.begin(); It != Ranges.end(); ++It) {
    if (It->first >= Limit &&
        (std::next(It) == Ranges.end() || std::next(It)->first >= It->second))
      *Out++ = *It;
    Limit = std::max(Limit, It->second);
  }
  Ranges.erase(Out, Ranges.end());
  return Ranges;
}

// nVHE leaf functions can start with a capability test rather than a
// prologue. Both the taken and patched paths must remain in this symbol.
bool nvheBranchEntry(const AArch64LinuxKernelMetadata &Metadata, va_t Begin,
                     va_t End) {
  const auto Before = [](const auto &Row, va_t PC) { return Row.Site < PC; };
  const auto Inside = [&](va_t Target) {
    return Target > Begin + 4 && Target < End;
  };
  const auto &Alts = Metadata.Alternatives;
  const auto Alt = std::lower_bound(Alts.begin(), Alts.end(), Begin, Before);
  if (Alt != Alts.end() && Alt->Site == Begin)
    return Alt->ReplacementNops && Inside(Alt->DirectTarget);
  const auto &Jumps = Metadata.JumpLabels;
  const auto Jump = std::lower_bound(Jumps.begin(), Jumps.end(), Begin, Before);
  return Jump != Jumps.end() && Jump->Site == Begin && Jump->InitiallyTaken &&
         Inside(Jump->Target);
}

// A flat kernel may have neither FDEs nor entry markers for its assembly
// helpers. A text name alone does not distinguish a split label. Require a
// closed predecessor, an isolated return and no escape into adjacent text.
// Replacement storage is not part of either body.
std::optional<va_t> closedReturnEnd(const BinaryImage &Image,
                                    const AArch64LinuxKernelMetadata &Metadata,
                                    const PatchRanges &PatchWords, va_t Begin,
                                    va_t Limit, bool Hyp,
                                    llvm::function_ref<bool()> HasTypeSuffix) {
  if (Begin < 4 || Limit % 4 || Limit - Begin < 8)
    return std::nullopt;
  const auto returns = [](uint32_t Word) {
    return Word == 0xd65f03c0 || Word == 0xd65f0bff || Word == 0xd65f0fff;
  };
  const auto *Bytes = fileBytes(Image, Begin - 4, Limit - Begin + 4, true);
  if (!Bytes)
    return std::nullopt;
  const auto word = [&](va_t At) {
    return readLE<uint32_t>(Bytes + (At - (Begin - 4)));
  };
  const bool AfterStorage = Metadata.isReplacementStorage(Begin - 4);
  if (!AfterStorage && !returns(word(Begin - 4))) {
    // A preceding KCFI word must already have been authenticated.
    if (!Hyp || Begin < 8 || !Image.DataInCode.contains(Begin - 4))
      return std::nullopt;
    const auto *Before = fileBytes(Image, Begin - 8, 4, true);
    if (!Before || !returns(readLE<uint32_t>(Before)))
      return std::nullopt;
  }
  va_t End = Limit;
  while (End > Begin && !word(End - 4))
    End -= 4;
  if (End == Limit && !returns(word(End - 4)) && Hyp &&
      returns(word(End - 8)) && HasTypeSuffix())
    End -= 4;
  if (End - Begin < 8 || !returns(word(End - 4)) ||
      hasPatch(PatchWords, Begin - 4, Begin) ||
      hasPatch(PatchWords, End - 4, Limit))
    return std::nullopt;
  if (const auto It = Image.DataInCode.lower_bound(Begin);
      It != Image.DataInCode.end() && *It < End)
    return std::nullopt;
  const auto inside = [&](va_t PC) { return Begin <= PC && PC < End; };
  if (!AfterStorage && !Metadata.EmbeddedTextStarts.empty()) {
    // A conditional jump over an early return can reach a second result
    // block with a global label. It is not a separate callable routine.
    const va_t Prev = Metadata.EmbeddedTextStarts.back();
    if (const auto *Prior = fileBytes(Image, Prev, Begin - Prev, true))
      for (va_t At = Prev; At < Begin - 4; At += 4) {
        const auto W = readLE<uint32_t>(Prior + (At - Prev));
        if (const auto D = branch::a64ConditionalBranchDisplacement(W))
          if (const auto Target = relativeAddress(At, *D);
              Target && inside(*Target))
            return std::nullopt;
      }
  }
  llvm::SmallDenseSet<va_t, 8> Targets;
  for (va_t At = Begin; At < End - 4; At += 4) {
    const auto W = word(At);
    if (isAArch64UnallocatedWord(W) || isFunctionEntryMarkerWordAArch64(W) ||
        W == aarch64::kBTI_JC)
      return std::nullopt;
    if (isAArch64CallWord(W))
      continue;
    if (const auto D = branchDisplacement(W)) {
      const auto Target = relativeAddress(At, *D);
      if (!Target || !inside(*Target))
        return std::nullopt;
      if (*Target > At)
        Targets.insert(*Target);
    } else if (!returns(W) && hasControlTransfer(W)) {
      return std::nullopt;
    }
    if (isAArch64BlockEndWord(W) && !Targets.contains(At + 4))
      return std::nullopt;
  }
  if (llvm::any_of(Metadata.exceptionSitesIn(Begin, End),
                   [&](const auto &Site) { return !inside(Site.Fixup); }))
    return std::nullopt;
  const auto before = [](const auto &Site, va_t PC) { return Site.Site < PC; };
  const auto &Transfers = Metadata.ReplacementTransfers;
  for (auto It = llvm::lower_bound(Transfers, Begin, before);
       It != Transfers.end() && It->Site < End; ++It)
    if (!It->IsCall && !inside(It->Target))
      return std::nullopt;
  const auto &Jumps = Metadata.JumpLabels;
  for (auto It = llvm::lower_bound(Jumps, Begin, before);
       It != Jumps.end() && It->Site < End; ++It)
    if (!inside(It->Target))
      return std::nullopt;
  return End;
}

// nVHE is linked separately, without unwind tables. Its local callbacks
// often have neither a landing pad nor a caller visible in the main kernel.
// A KCFI type can occur before the first *framed* example of that type.
// Merge the two ordered streams once, without expanding the kallsyms names.
// Both functions need distinct names and unambiguous frames, with no other
// label, patch or replacement storage in the four-byte gap.
llvm::DenseSet<uint64_t>
recordFrameTypes(BinaryImage &Image, const linux_arm64::KernelSymbols &Symbols,
                 const AArch64LinuxKernelMetadata &Metadata,
                 const PatchRanges &PatchWords, const FrameRanges &Frames) {
  llvm::DenseSet<uint64_t> Types;
  if (!Symbols.HasCFIFailureHandler || Frames.size() < 2)
    return Types;
  auto Frame = Frames.begin();
  auto Storage = Metadata.ReplacementRanges.begin();
  auto Patch = PatchWords.begin();
  va_t PreviousEnd = InvalidVA, PreviousLabelEnd = InvalidVA;
  Symbols.forEachAddress([&](va_t Begin, va_t End,
                             linux_arm64::KernelAddressKind Kind,
                             llvm::ArrayRef<uint8_t>) {
    if (Kind != linux_arm64::KernelAddressKind::Text &&
        Kind != linux_arm64::KernelAddressKind::LocalText)
      return;
    while (Frame != Frames.end() && Frame->first < Begin)
      ++Frame;
    if (Frame == Frames.end() || Frame->first != Begin || Frame->second > End ||
        Image.isFunctionContinuationAt(Begin))
      return;
    while (Storage != Metadata.ReplacementRanges.end() &&
           Storage->second <= Begin)
      ++Storage;
    if (Storage != Metadata.ReplacementRanges.end() &&
        Storage->first < Frame->second)
      return;
    // Linkers can place a run of replacement instructions immediately
    // after an FDE. Only exact coverage of the intervening bytes counts.
    if (PreviousLabelEnd == Begin && Begin >= 4) {
      const auto Prefix = Begin - 4;
      const auto Before = Storage == Metadata.ReplacementRanges.begin()
                              ? nullptr
                              : &*std::prev(Storage);
      const bool Adjacent =
          PreviousEnd == Prefix ||
          (Before && Before->first == PreviousEnd && Before->second == Prefix);
      while (Patch != PatchWords.end() && Patch->second <= Prefix)
        ++Patch;
      if (Adjacent && (!Before || Before->second <= Prefix) &&
          (Patch == PatchWords.end() || Patch->first >= Begin)) {
        if (const auto *Gap = fileBytes(Image, Prefix, 4, true)) {
          Types.insert(readLE<uint32_t>(Gap));
          Image.DataInCode.emplace_hint(Image.DataInCode.end(), Prefix);
        }
      }
    }
    PreviousEnd = Frame->second;
    PreviousLabelEnd = End;
  });
  return Types;
}

static bool closedKernelExit(const BinaryImage &Image,
                             const AArch64LinuxKernelMetadata &Metadata,
                             va_t PC, uint32_t Word) {
  return branch::A64Branch.matches(Word) || Word == 0xd65f03c0 ||
         Word == 0xd65f0bff || Word == 0xd65f0fff ||
         (Word == BugInstruction && Metadata.isFatalBugAt(PC, Image));
}

// Ordinary leaves cannot branch. A shrink-wrapped function can branch
// around PACIASP: require an authenticated return and keep every direct
// non-call transfer within its own frame. Calls must leave the entire run.
static bool typedFrameBody(const uint8_t *Code, va_t Start, va_t Stop,
                           va_t Limit, va_t End, bool RequirePAC) {
  const auto word = [&](va_t PC) {
    return readLE<uint32_t>(Code + (PC - Start));
  };
  bool Branch = false, Signed = false, Returned = false;
  for (va_t PC = Start; PC < Stop; PC += 4) {
    const auto W = word(PC);
    if (W == 0xd503233f)
      Signed = true;
    if (W == 0xd65f03c0 && Signed && word(PC - 4) == 0xd50323bf)
      Returned = true;
    if (const auto D = branchDisplacement(W)) {
      const auto Target = relativeAddress(PC, *D);
      if (!Target)
        return false;
      if (branch::A64BranchLink.matches(W)) {
        if (Limit <= *Target && *Target < End)
          return false;
      } else if (*Target < Start || *Target >= Stop)
        return false;
      Branch = true;
    } else if (isAArch64UnallocatedWord(W)) {
      return false;
    } else if (PC + 4 < Stop && hasControlTransfer(W)) {
      if (W != BugInstruction && W != 0xd65f03c0)
        return false;
      Branch = true;
    }
  }
  if (Returned)
    return true;
  if (RequirePAC)
    return false;
  if (!Branch)
    return word(Stop - 4) == 0xd65f03c0;
  // Default weak stop/idle implementations park on B . or YIELD; B .-4.
  const va_t Loop = Start + (word(Start) == aarch64::kBTI_C ? 4 : 0);
  return (Stop - Loop == 4 || (Stop - Loop == 8 && word(Loop) == 0xd503203f)) &&
         branch::A64Branch.matches(word(Stop - 4)) &&
         branch::a64BranchTarget(word(Stop - 4), Stop - 4) == Loop;
}

// The linker can discard a weak name and retain its body. A detached
// FDE can also be a cold fragment: require a witnessed type prefix on
// each body after the entry anchor, a closed predecessor and a named
// frame at the far end. Do not transplant the strong definition's ABI.
void publishTypedFrames(BinaryImage &Image, const KernelSymbols &Symbols,
                        const AArch64LinuxKernelMetadata &Metadata,
                        const PatchRanges &PatchWords,
                        const llvm::DenseSet<uint64_t> &Types,
                        FrameRanges::const_iterator Left,
                        FrameRanges::const_iterator Last, va_t End) {
  const auto [Begin, Limit] = *Left;
  const auto First = std::next(Left);
  if (First == Last || First->second > End || First->first - Limit < 4)
    return;
  const auto Prefix = First->first - 4;
  if (Prefix != Limit) {
    const auto Storage = llvm::lower_bound(
        Metadata.ReplacementRanges, Limit,
        [](const auto &Span, va_t PC) { return Span.first < PC; });
    if (Storage == Metadata.ReplacementRanges.end() ||
        *Storage != std::pair{Limit, Prefix})
      return;
  }
  if (hasPatch(Metadata.ReplacementRanges, Prefix, End) ||
      hasPatch(PatchWords, Limit - 4, Limit))
    return;
  const auto *Code = fileBytes(Image, Begin, End - Begin, true);
  if (!Code)
    return;
  const auto word = [&](va_t PC) {
    return readLE<uint32_t>(Code + (PC - Begin));
  };
  const auto closed = [&](va_t PC) {
    const auto W = word(PC);
    // Clang trap and Linux UBSAN trap encodings at an exact FDE end.
    // In particular, a resumable BUG-table WARN is not a closed end.
    if (closedKernelExit(Image, Metadata, PC, W) || W == 0xd4200020 ||
        (W & ~(0xffu << 5)) == (0xd4200000u | (0x5500u << 5)))
      return true;
    if (!branch::A64BranchLink.matches(W))
      return false;
    const auto Target = branch::a64BranchTarget(W, PC);
    if (!Target)
      return false;
    const auto Routine = Metadata.RoutineABIs.find(*Target);
    return Routine != Metadata.RoutineABIs.end() &&
           aarch64LinuxNoReturnRoutine(Routine->second);
  };
  if (!closed(Limit - 4))
    return;
  // A signed function at the exact start of the first FDE can anchor
  // *another*, independently typed frame. Its unknown prefix is neither
  // proof of a type nor known data. Do not consume it.
  const bool SignedAnchor = !Types.contains(word(Prefix));
  if (SignedAnchor &&
      (word(First->first) != 0xd503233f || std::next(First) == Last ||
       std::next(First)->first >= End || hasControlTransfer(word(Prefix))))
    return;
  auto Hint = Image.DataInCode.lower_bound(Prefix);
  if (Hint != Image.DataInCode.end() && *Hint < End)
    return;
  const auto Before = [](const auto &Site, va_t PC) { return Site.Site < PC; };
  auto Alt = llvm::lower_bound(Metadata.Alternatives, Prefix, Before);
  auto Key = llvm::lower_bound(Metadata.JumpLabels, Begin, Before);
  auto Right = Left;
  va_t Gap = Prefix;
  for (; Right != Last && Right->first < End; ++Right) {
    const auto [Start, Stop] = *Right;
    if (Stop > End)
      return;
    // Both runtime paths must stay in the frame, including static keys
    // in the predecessor.
    const auto local = [&](va_t Site, va_t Target) {
      return Site >= Start && Site + 4 < Stop && Target >= Start &&
             Target < Stop;
    };
    while (Key != Metadata.JumpLabels.end() && Key->Site < Stop) {
      if (!local(Key->Site, Key->Target))
        return;
      ++Key;
    }
    if (Right == Left)
      continue;
    while (Alt != Metadata.Alternatives.end() && Alt->Site < Stop) {
      // Only a decoded B/NOP pair has a DirectTarget. A straight-line
      // replacement (e.g. DAIF to ICC_PMR_EL1) must fit in the body,
      // strictly before the independently verified terminal word.
      if (Alt->StraightLine ? Alt->Site < Start || Alt->continuation() >= Stop
                            : !local(Alt->Site, Alt->DirectTarget))
        return;
      ++Alt;
    }
    if (Start - Gap != 4 || !word(Gap) ||
        (Right != First && !Types.contains(word(Gap))) ||
        hasPatch(PatchWords, Gap, Start) ||
        hasPatch(PatchWords, Stop - 4, Stop) ||
        Image.isFunctionContinuationAt(Start) || !closed(Stop - 4))
      return;
    if (!typedFrameBody(Code + (Start - Begin), Start, Stop, Limit, End,
                        Right == First && SignedAnchor))
      return;
    Gap = Stop;
  }
  if (Right == Last || Right->first != End || End - Gap > 4 ||
      (Key != Metadata.JumpLabels.end() && Key->Site < End) ||
      (Alt != Metadata.Alternatives.end() && Alt->Site < End) ||
      hasPatch(PatchWords, Gap, End) ||
      hasTailReference(Metadata, Code, Begin, Limit, End,
                       /*LocalJumpSitesVerified=*/true))
    return;
  const auto Next = Symbols.textSymbolAtOrBefore(End);
  if (!Next || Next->Addr != End)
    return;
  for (auto It = First; It != Right; ++It) {
    if (It != First || !SignedAnchor)
      Hint = std::next(Image.DataInCode.emplace_hint(Hint, It->first - 4));
    Image.Symbols.push_back(
        Symbol::makeFunc(It->first, It->second - It->first));
  }
  // The named successor need not have a prefix. Never claim an
  // unrecognised gap word as data or extend the last leaf across it.
  if (Gap < End && Types.contains(word(Gap)))
    Image.DataInCode.emplace_hint(Hint, Gap);
}

HypText readHypText(const BinaryImage &Image,
                    const linux_arm64::KernelSymbols &Symbols,
                    const AArch64LinuxKernelMetadata &Metadata, va_t Begin,
                    va_t End) {
  va_t Start = InvalidVA, Rel = InvalidVA, RelEnd = 0;
  for (const auto &[VA, Name] : Symbols.LinkerAddresses) {
    if (Name == "__kvm_nvhe___hyp_section_.hyp.text")
      Start = VA;
    else if (Name == "__hyp_reloc_begin")
      Rel = VA;
    else if (Name == "__hyp_reloc_end")
      RelEnd = VA;
  }
  if (Start < Begin || Start >= End || (Start | End) % 4)
    return {};
  const auto *Code = fileBytes(Image, Start, End - Start, true);
  if (!Code)
    return {};
  HypText Hyp;
  Hyp.Start = Start;
  Hyp.End = End;
  Hyp.Refs.resize((End - Start) / 4);
  auto Storage = Metadata.ReplacementRanges.begin();
  for (va_t PC = Start; PC < End; PC += 4) {
    while (Storage != Metadata.ReplacementRanges.end() && Storage->second <= PC)
      ++Storage;
    if (Storage != Metadata.ReplacementRanges.end() && PC >= Storage->first)
      continue;
    const auto *At = Code + (PC - Start);
    const auto Word = readLE<uint32_t>(At);
    if (auto D = branchDisplacement(Word)) {
      if (auto Target = relativeAddress(PC, *D))
        Hyp.mark(*Target, branch::A64BranchLink.matches(Word)
                              ? HypText::Entry
                              : HypText::Branch);
    } else if ((Word & aarch64::kADRP_Mask) == aarch64::kADRP_Op &&
               (Word & 31) != 31 && End - PC >= 8) {
      // Address of a local callback. An ADRP without the matching low
      // twelve bits is not a reference to a particular entry.
      const auto Add = readLE<uint32_t>(At + 4);
      if ((Add & ~(branch::A64AddImm12.mask() | 31u)) ==
              (0x91000000u | (Word & 31) << 5) &&
          (Add & 31) != 31)
        Hyp.mark(*aarch64::decodePCRelativeAddress(Word, PC) +
                     branch::A64AddImm12.extract(Add),
                 HypText::Entry);
    }
  }
  // A .hyp.reloc PREL32 points to a slot containing the linked VA, not
  // directly to a handler. Only pointers back into .hyp.text are evidence.
  if (Rel < RelEnd && (Rel | RelEnd) % 4 == 0)
    if (const auto *Records = fileBytes(Image, Rel, RelEnd - Rel))
      for (va_t At = Rel; At < RelEnd; At += 4) {
        const auto Field =
            relativeAddress(At, readLE<int32_t>(Records + (At - Rel)));
        const auto *Slot =
            Field && *Field % 8 == 0 ? fileBytes(Image, *Field, 8) : nullptr;
        if (!Slot)
          continue;
        const va_t VA = readLE<uint64_t>(Slot);
        if (VA >= Symbols.LinkText && VA - Symbols.LinkText < End - Image.Base)
          Hyp.mark(Image.Base + (VA - Symbols.LinkText), HypText::Entry);
      }
  return Hyp;
}

// A local name alone may be a secondary label in assembly. Demand a
// reference, an entry marker or an independently delimited public body.
std::optional<va_t> hypEntryEnd(const BinaryImage &Image,
                                const AArch64LinuxKernelMetadata &Metadata,
                                const PatchRanges &PatchWords,
                                const HypText &Text, bool Local, va_t Begin,
                                va_t Limit,
                                llvm::function_ref<bool()> HasTypeSuffix) {
  if (!Text.contains(Begin) || Limit > Text.End || Limit % 4 ||
      Limit - Begin < 4)
    return std::nullopt;
  const auto *Code = fileBytes(Image, Begin, Limit - Begin, true);
  if (!Code)
    return std::nullopt;
  const auto First = readLE<uint32_t>(Code);
  if (First == aarch64::kBTI_JC || First == 0xd503249f ||
      Image.DataInCode.contains(Begin))
    return std::nullopt;
  if (!(Text.at(Begin) & HypText::Entry) &&
      !isFunctionEntryMarkerWordAArch64(First)) {
    if (Local || Begin - Text.Start < 4)
      return std::nullopt;
    const va_t Prior = Begin - (Text.Typed ? 8 : 4);
    const auto *Previous = fileBytes(Image, Prior, 4, true);
    if (!Previous || (Text.at(Begin) & HypText::Branch))
      return std::nullopt;
    const auto Word = readLE<uint32_t>(Previous);
    if (!closedKernelExit(Image, Metadata, Prior, Word) &&
        !Metadata.isReplacementStorage(Prior) && Word != aarch64::kNop)
      return std::nullopt;
  }
  if (HasTypeSuffix())
    return Limit - 4;
  const auto Last = readLE<uint32_t>(Code + (Limit - Begin - 4));
  if (!closedKernelExit(Image, Metadata, Limit - 4, Last) ||
      hasPatch(PatchWords, Limit - 4, Limit))
    return std::nullopt;
  return Limit;
}

// Position-independent early-boot C can be linked without frame records.
// A prefixed $d/$x mapping pair marks the transition from one word of data
// to a separately named routine. Some builds discard the mapping names:
// require independently proved type words in a run of PI functions instead.
std::optional<va_t> piEntryEnd(const BinaryImage &Image,
                               const linux_arm64::KernelSymbols &Symbols,
                               const AArch64LinuxKernelMetadata &Metadata,
                               const llvm::DenseSet<uint64_t> &TypeWords,
                               const PatchRanges &PatchWords,
                               llvm::ArrayRef<uint8_t> Group, va_t Begin,
                               va_t End, bool Mapping) {
  if (Begin < 8 || End % 4 || End - Begin < 8 || End > InvalidVA - 4)
    return std::nullopt;
  const auto *Code = fileBytes(Image, Begin - 8, End - (Begin - 8), true);
  const auto terminates = [](uint32_t W) {
    return W == 0xd65f03c0 || branch::A64Branch.matches(W);
  };
  if (!Code || !terminates(readLE<uint32_t>(Code)))
    return std::nullopt;
  if (!Mapping && !TypeWords.contains(readLE<uint32_t>(Code + 4)))
    return std::nullopt;
  const auto pi = [](llvm::StringRef Name) {
    return Name.consume_front("__pi_") && !Name.empty() &&
           !Name.contains('$') && !Name.contains('.');
  };
  if (!pi(Symbols.entryName(Group)) || hasPatch(PatchWords, Begin - 4, End) ||
      Metadata.isReplacementStorage(Begin - 4))
    return std::nullopt;
  const auto Next = Symbols.textSymbolAtOrBefore(End, true);
  if (!Next)
    return std::nullopt;
  if (Mapping) {
    const auto Prior = Symbols.textSymbolAtOrBefore(Begin - 4, true);
    const auto dataMarker = [](llvm::StringRef Name) {
      return Name.consume_front("__pi_$d") &&
             (Name.empty() || (Name.consume_front(".") && !Name.empty() &&
                               llvm::all_of(Name, llvm::isDigit)));
    };
    // A fresh $x after a branch can begin an inline WARN continuation,
    // not the next function. A $d used as a branch target is not padding.
    if (!Prior || !dataMarker(Prior->Name) || !Symbols.piMappingPair(Group) ||
        !(pi(Next->Name) ||
          (dataMarker(Next->Name) &&
           !hasTailReference(Metadata, Code + 8, Begin, End, End + 4))))
      return std::nullopt;
  } else {
    const auto Prev = Symbols.textSymbolAtOrBefore(Begin - 4);
    if (!Prev || !pi(Prev->Name) || !pi(Next->Name))
      return std::nullopt;
  }
  const uint32_t Last = readLE<uint32_t>(Code + (End - Begin) + 4);
  if (terminates(Last))
    return End;
  if (Mapping || !TypeWords.contains(Last) ||
      !terminates(readLE<uint32_t>(Code + (End - Begin))) ||
      hasTailReference(Metadata, Code + 8, Begin, End - 4, End))
    return std::nullopt;
  return End - 4;
}

// A switch default can point directly at the following type. Transfer
// only a physical extent: neither the ABI nor the hash proves reachability.
bool guardedHypEnd(const BinaryImage &Image, const KernelSymbols &Symbols,
                   const AArch64LinuxKernelMetadata &Metadata,
                   const HypText &Hyp, const FrameRanges &Frames,
                   const llvm::DenseSet<uint64_t> &TypeWords,
                   const Symbol &Owner, va_t End) {
  const va_t Begin = Owner.Addr;
  if (!Hyp.Typed || !Hyp.contains(Begin) || !Hyp.contains(End) ||
      End - Begin < 12 || End % 4 || Hyp.at(End - 4) != HypText::Branch)
    return false;
  llvm::StringRef Name = Owner.Name;
  if (!Name.consume_front("__kvm_nvhe_"))
    return false;
  const auto Size = End - Begin - 4;
  const auto stable = [&](va_t PC) {
    const auto Jump =
        llvm::lower_bound(Metadata.JumpLabels, PC,
                          [](const auto &J, va_t A) { return J.Site < A; });
    const va_t Limit = PC + Size + 4;
    return (Jump == Metadata.JumpLabels.end() || Jump->Site >= Limit) &&
           !Metadata.mayPatchInstructions(Image, PC, Limit) &&
           Metadata.exceptionSitesIn(PC, Limit).empty();
  };
  const auto *A = fileBytes(Image, Begin, Size + 8, true);
  if (!A || !TypeWords.contains(readLE<uint32_t>(A + Size)) ||
      !isFunctionEntryMarkerWordAArch64(readLE<uint32_t>(A + Size + 4)) ||
      !closedKernelExit(Image, Metadata, End - 8,
                        readLE<uint32_t>(A + Size - 4)) ||
      !stable(Begin))
    return false;
  const auto Next = Symbols.textSymbolAtOrBefore(End);
  if (!Next || Next->Addr != End ||
      !llvm::StringRef(Next->Name).starts_with("__kvm_nvhe_"))
    return false;
  uint64_t Guard = 0;
  for (; Guard < Size; Guard += 4) {
    const auto Word = readLE<uint32_t>(A + Guard);
    if (branch::A64ConditionalBranch.matches(Word) && (Word & 31) == 8 &&
        branch::a64ConditionalBranchDisplacement(Word) ==
            static_cast<int64_t>(Size - Guard))
      break;
  }
  if (Guard == Size || Hyp.at(Begin + Guard))
    return false;
  // AND Wd,Wn,#(2^k-1); CMP Wd,#(2^k-1); B.HI. Admit only a
  // non-replicated low mask representable in the unshifted comparison.
  if (Guard >= 8 && !Hyp.at(Begin + Guard - 4)) {
    const auto And = readLE<uint32_t>(A + Guard - 8);
    const auto Cmp = readLE<uint32_t>(A + Guard - 4);
    const auto Rd = And & 31;
    const auto Bits = ((And >> 10) & 63) + 1;
    if ((And & 0xffff0000u) == 0x12000000u && Rd != 31 && Bits <= 12 &&
        Cmp == (0x7100001fu | (Rd << 5) | (((1u << Bits) - 1) << 10)))
      return true;
  }
  // In a loop the mask may be in another block. A separately linked
  // host copy can still supply a frame. Require a unique, matching
  // body and a type witnessed between two independent host frames.
  const KernelRoutine *Host = nullptr;
  for (const auto &R : Symbols.Routines)
    if (R.Name == Name) {
      if (Host)
        return false;
      Host = &R;
    }
  if (!Host || Host->Size != Size + 4 || Hyp.contains(Host->Entry))
    return false;
  const va_t Prefix = Host->Entry + Size;
  if (!Image.DataInCode.contains(Prefix) ||
      !llvm::binary_search(Frames, std::pair{Host->Entry, Prefix}) ||
      !stable(Host->Entry))
    return false;
  const auto *B = fileBytes(Image, Host->Entry, Host->Size, true);
  if (!B || readLE<uint32_t>(A + Size) != readLE<uint32_t>(B + Size))
    return false;
  for (uint64_t I = 0; I < Size; I += 4) {
    const auto Word = readLE<uint32_t>(A + I);
    const auto Peer = readLE<uint32_t>(B + I);
    // The two address materializations can refer to different copies
    // of a table. Only their page and low twelve bits can differ.
    if ((Word & aarch64::kADRP_Mask) == aarch64::kADRP_Op &&
        (Word & 31) != 31 && Size - I >= 8) {
      const auto Rd = Word & 31;
      const auto Add = 0x91000000u | (Rd << 5) | Rd;
      const auto Mask = ~branch::A64AddImm12.mask();
      if ((Peer & (aarch64::kADRP_Mask | 31)) == (aarch64::kADRP_Op | Rd) &&
          (readLE<uint32_t>(A + I + 4) & Mask) == Add &&
          (readLE<uint32_t>(B + I + 4) & Mask) == Add) {
        I += 4;
        continue;
      }
    }
    if (Word != Peer)
      return false;
  }
  return true;
}

// A four-byte range preceding a symbol is not a type merely because its
// contents occur in a known KCFI slot. Require a closed predecessor and a
// separate entry. Check local targets, patches and fixups before shrinking.
bool kernelTypeWord(const BinaryImage &Image,
                    const linux_arm64::KernelSymbols &Symbols,
                    const AArch64LinuxKernelMetadata &Metadata,
                    const llvm::DenseSet<uint64_t> &TypeWords,
                    const PatchRanges &PatchWords, const HypText &Hyp,
                    bool NVHE, bool FollowingFrame, va_t Begin, va_t End) {
  if (TypeWords.empty() || End % 4 || End - Begin < 8 || End > InvalidVA - 4)
    return false;
  const auto *Code = fileBytes(Image, Begin, End - Begin + 4, true);
  if (!Code)
    return false;
  const auto word = [&](va_t PC) {
    return readLE<uint32_t>(Code + (PC - Begin));
  };
  const va_t Gap = End - 4;
  const auto Tag = word(Gap);
  const bool Known = TypeWords.contains(Tag);
  const bool Marker = isFunctionEntryMarkerWordAArch64(word(End));
  if (!NVHE && (!Known || !Marker || word(Gap - 4) != 0xd65f03c0 ||
                !isFunctionEntryMarkerWordAArch64(word(Begin))))
    return false;
  const bool Typed =
      NVHE && Hyp.Typed && Hyp.contains(Begin) && Hyp.contains(End);
  if (!Tag || Tag == aarch64::kNop || isFunctionEntryMarkerWordAArch64(Tag) ||
      !closedKernelExit(Image, Metadata, Gap - 4, word(Gap - 4)) ||
      Metadata.isReplacementStorage(End) ||
      hasPatch(PatchWords, Gap - 4, End) || Hyp.at(Gap))
    return false;
  // A hash can decode as a branch. A branch to real code, an indirect
  // transfer or a trap cannot establish the presence of a new type.
  // The register-branch encoding fixes bits 20:16 to 11111. Don't
  // mistake reserved encodings in that major group for real branches.
  if (isAArch64BlockEndWord(Tag) || branchDisplacement(Tag) ||
      (Tag & 0xfe1f0000u) == 0xd61f0000u) {
    const auto D = branchDisplacement(Tag);
    if ((!Typed && !(FollowingFrame && Known)) || !D)
      return false;
    if (branch::A64BranchOrLink.matches(Tag))
      if (auto Dest = relativeAddress(Gap, *D);
          Dest && fileBytes(Image, *Dest, 4, true))
        return false;
  }
  if (!Known && !Typed) {
    // Without the section anchor, require a known prefix immediately
    // before the current function. Never chain unproven hashes.
    const auto *Prior =
        Begin >= 8 ? fileBytes(Image, Begin - 8, 8, true) : nullptr;
    if (!Prior ||
        !closedKernelExit(Image, Metadata, Begin - 8,
                          readLE<uint32_t>(Prior)) ||
        !TypeWords.contains(readLE<uint32_t>(Prior + 4)) ||
        hasControlTransfer(readLE<uint32_t>(Prior + 4)) ||
        hasPatch(PatchWords, Begin - 8, Begin) ||
        Metadata.isReplacementStorage(Begin - 4) ||
        Metadata.isReplacementStorage(Begin - 8))
      return false;
    const auto Prev = Symbols.textSymbolAtOrBefore(Begin - 4);
    if (!Prev || Prev->Addr > Begin - 8 || Prev->Size != Begin - Prev->Addr ||
        !llvm::StringRef(Prev->Name).starts_with("__kvm_nvhe_"))
      return false;
  }
  const auto Next = Symbols.textSymbolAtOrBefore(End);
  if (!Next || Next->Addr != End ||
      llvm::StringRef(Next->Name).starts_with("__kvm_nvhe_") != NVHE)
    return false;
  if (!Marker &&
      !(Typed && ((Hyp.at(End) & HypText::Entry) ||
                  !Symbols.textSymbolAtOrBefore(End, true))) &&
      (!branch::A64Branch.matches(word(End)) || Next->Size > InvalidVA - End ||
       !nvheBranchEntry(Metadata, End,
                        End + kernelTextSize(Metadata, End, Next->Size))))
    return false;
  for (va_t PC = Begin; PC < Gap; PC += 4) {
    const auto Word = word(PC);
    if (const auto Delta = branchDisplacement(Word);
        Delta && relativeAddress(PC, *Delta) == Gap)
      return false;
    if (!Known && !(Typed && (Hyp.at(End) & HypText::Entry)) &&
        (Word & 0xfe000000u) == 0xd6000000u && !isAArch64CallWord(Word) &&
        (Word & 0xfffffc1f) != 0xd65f0000 && Word != 0xd65f0bff &&
        Word != 0xd65f0fff)
      return false;
  }
  const auto reaches = [&](const auto &Sites, auto Target) {
    auto It = llvm::lower_bound(
        Sites, Begin, [](const auto &Site, va_t PC) { return Site.Site < PC; });
    for (; It != Sites.end() && It->Site < End; ++It)
      if (It->Site >= Gap - 4 || (*It).*Target == Gap)
        return true;
    return false;
  };
  return !reaches(Metadata.JumpLabels, &AArch64LinuxJumpLabel::Target) &&
         !reaches(Metadata.Alternatives,
                  &AArch64LinuxAlternative::DirectTarget) &&
         !reaches(Metadata.ReplacementTransfers,
                  &AArch64LinuxAlternativeTransfer::Target) &&
         !llvm::any_of(Metadata.exceptionSitesIn(Begin, End),
                       [&](const auto &Site) {
                         return Site.Fixup == Gap || Site.PC == Gap;
                       });
}

void publishAlternativeEntries(
    BinaryImage &Image, const linux_arm64::KernelSymbols &Symbols,
    const AArch64LinuxKernelMetadata &Metadata,
    llvm::DenseMap<va_t, size_t> &Published,
    llvm::SmallVectorImpl<std::pair<size_t, size_t>> &Aliases) {
  const auto publish = [&](const Symbol &Sym) {
    if (Metadata.RoutineABIs.contains(Sym.Addr) ||
        Metadata.isReplacementStorage(Sym.Addr))
      return;
    // A no-return declaration has no RoutineABI. Do not publish a
    // duplicate with a stale kallsyms extent when its FDE is applied;
    // retain distinct alias names at the same entry.
    if (const auto It = Published.find(Sym.Addr);
        It != Published.end() && Image.Symbols[It->second].Name == Sym.Name)
      return;
    const auto *Bytes = fileBytes(Image, Sym.Addr, 4, true);
    if (!Bytes)
      return;
    const uint32_t Word = readLE<uint32_t>(Bytes);
    if (!isFunctionEntryMarkerWordAArch64(Word) && Word != aarch64::kBTI_JC)
      return;
    const auto Size = kernelTextSize(Metadata, Sym.Addr, Sym.Size);
    const auto [It, Inserted] =
        Published.try_emplace(Sym.Addr, Image.Symbols.size());
    if (!Inserted) {
      if (Image.Symbols[It->second].Size == Size)
        Aliases.emplace_back(It->second, Image.Symbols.size());
      It->second = Image.Symbols.size();
    }
    Image.addSymbol(Sym.Name, Sym.Addr,
                    fileBytes(Image, Sym.Addr, Size, true) ? Size : 0, true);
  };
  std::optional<Symbol> Owner;
  for (const auto &Alt : Metadata.Alternatives) {
    if (!Owner || Alt.Site - Owner->Addr >= Owner->Size) {
      Owner = Symbols.textSymbolAtOrBefore(Alt.Site);
      if (Owner)
        publish(*Owner);
    }
    const auto publishTarget = [&](va_t Address) {
      if (Owner && Address - Owner->Addr < Owner->Size)
        return;
      if (const auto Target = Symbols.textSymbolAtOrBefore(Address);
          Target && Target->Addr == Address)
        publish(*Target);
    };
    if (Alt.DirectTarget != InvalidVA) {
      publishTarget(Alt.DirectTarget);
      continue;
    }
    const auto *Original = fileBytes(Image, Alt.Site, Alt.Size, true);
    const auto publishBranchTargets = [&](llvm::ArrayRef<uint8_t> Bytes) {
      for (size_t I = 0; I < Bytes.size(); I += 4)
        if (const auto Delta = branchDisplacement(readLE<uint32_t>(&Bytes[I])))
          if (const auto Address = relativeAddress(Alt.Site + I, *Delta))
            publishTarget(*Address);
    };
    publishBranchTargets(llvm::ArrayRef(Original, Alt.Size));
    for (const auto &Transfer : Metadata.replacementTransfersAt(Alt.Site))
      publishTarget(Transfer.Target);
  }
}

} // namespace neverd::linux_arm64

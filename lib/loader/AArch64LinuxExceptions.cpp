//===- AArch64LinuxExceptions.cpp - Linked arm64 Linux fault sites --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "AArch64LinuxKernelInternal.h"

#include "neverd/support/AArch64Literal.h"
#include "neverd/support/ProloguePatterns.h"

#include "llvm/ADT/DenseSet.h"

#include <algorithm>

namespace neverd {
namespace linux_arm64 {

// entry.S:sdei_handler_exit selects a conduit with X2. Both B . loops
// really park; a successful COMPLETE_AND_RESUME instead resumes at X1.
std::optional<AArch64LinuxRoutineABI>
firmwareEntryABI(const BinaryImage &Image,
                 const AArch64LinuxKernelMetadata &Metadata,
                 const PatchRanges &PatchWords, llvm::StringRef Name,
                 va_t Entry, uint64_t Size) {
  using ABI = AArch64LinuxRoutineABI;
  if (!Size || ((Entry | Size) & 3) || Size > InvalidVA - Entry ||
      kernelTextSize(Metadata, Entry, Size) != Size)
    return std::nullopt;
  const auto *Code = fileBytes(Image, Entry, Size, true);
  if (!Code)
    return std::nullopt;
  const auto word = [&](uint64_t I) { return readLE<uint32_t>(Code + 4 * I); };
  const uint64_t N = Size / 4;
  const auto sdeiExit = [&](uint64_t I) {
    return word(I) == 0xf100045f && word(I + 1) == 0x54000061 && // CMP; B.NE
           word(I + 2) == 0xd4000003 && word(I + 3) == 0x14000000 &&
           word(I + 4) == 0xd4000002 && word(I + 5) == 0x14000000;
  };
  if (Name == "__sdei_handler_abort") {
    // MOV_Q X0, SDEI_EVENT_COMPLETE_AND_RESUME (0xc4000026);
    // ADR X1, local RET; LDR_L X2, sdei_exit_mode. Neither SP nor LR
    // is modified before the firmware transfer. A different FID, resume
    // register, target or patched arm cannot establish this contract.
    if (N == 13 && word(0) == 0xd2c00000 && word(1) == 0xf2b88000 &&
        word(2) == 0xf28004c0 && (word(3) & 0x9f00001f) == 0x10000001 &&
        aarch64::decodePCRelativeAddress(word(3), Entry + 12) ==
            Entry + Size - 4 &&
        (word(4) & 0x9f00001f) == 0x90000002 &&
        (word(5) & 0xffc003ff) == 0xf9400042 && sdeiExit(6) &&
        word(12) == 0xd65f03c0 && !hasPatch(PatchWords, Entry, Entry + Size))
      return ABI::SDEICompleteResume;
    return std::nullopt;
  }
  if (Name == "__sdei_asm_entry_trampoline") {
    // Map the kernel via TTBR1, save the mapping flag and dispatch through
    // the literal address of __sdei_asm_handler, not the next trampoline.
    if (N >= 6 && word(0) == 0xd5382024 &&
        (word(1) & 0xfff8001f) == 0xb6800004 &&
        branch::a64ConditionalBranchDisplacement(word(1)) ==
            static_cast<int64_t>(Size - 16) &&
        (word(N - 3) & 0xffc003ff) == 0xf9000024 &&
        (word(N - 2) & 0xff00001f) == 0x58000004 && word(N - 1) == 0xd61f0080)
      return ABI::MachineContinuation;
  } else if (Name == "__sdei_asm_exit_trampoline") {
    if (N >= 10 && (word(0) & 0xffc003ff) == 0xf9400084 &&
        (word(1) & 0xff00001f) == 0xb5000004 &&
        branch::a64ConditionalBranchDisplacement(word(1)) ==
            static_cast<int64_t>(Size - 28) &&
        word(2) == 0xd5382024 && word(N - 7) == 0xd5182024 && sdeiExit(N - 6))
      return ABI::MachineContinuation;
  } else if (Name == "__sdei_asm_handler") {
    // The saved LR/SP pair crosses a call running on a different stack.
    // With KPTI the entire six-word exit can be patched to NOPs, falling
    // through to the trampoline address in X5.
    if (N < 26 || word(0) != 0xa9100c22 || word(14) != 0x910003e4 ||
        word(15) != 0xa90f103e)
      return std::nullopt;
    // These registers are part of the interrupted context. In particular
    // saving X8 does not make it incoming indirect result storage.
    for (unsigned Reg = 4; Reg <= 28; Reg += 2)
      if (word(Reg / 2 - 1) != (0xa9000020 | Reg << 15 | (Reg + 1) << 10 | Reg))
        return std::nullopt;
    const bool Trampoline = word(N - 1) == 0xd61f00a0;
    const auto Exit = N - (Trampoline ? 10 : 6);
    if (!sdeiExit(Exit))
      return std::nullopt;
    if (Trampoline) {
      // readAlternatives removed overlapping selectors. Starting inside
      // another selector does not establish a patch at the exit itself.
      const auto Site = Entry + Exit * 4;
      const auto Alt =
          llvm::lower_bound(Metadata.Alternatives, Site,
                            [](const auto &A, va_t PC) { return A.Site < PC; });
      if (Alt == Metadata.Alternatives.end() || Alt->Site != Site ||
          Alt->Size != 24 || !Alt->ReplacementNops)
        return std::nullopt;
    }
    bool SwitchedSP = false, Called = false;
    for (uint64_t I = 16; I + 1 < Exit; ++I) {
      SwitchedSP |= word(I) == 0x910000bf; // MOV SP,X5
      Called |= SwitchedSP && branch::A64BranchLink.matches(word(I));
      if (Called && word(I) == 0xa94f049e && word(I + 1) == 0x9100003f)
        return ABI::ExceptionFrame;
    }
  } else if (Name == "swsusp_arch_suspend_exit") {
    // hibernate-asm.S: switch TTBR1, preserve the resume PC from X2
    // in LR across the page-copy loop, then optionally enter EL2.
    if (N >= 20 && word(0) == 0xaa0503e6 && word(1) == 0xd5182026 &&
        word(3) == 0xd508871f && word(9) == 0xaa0203fe &&
        word(N - 8) == 0xd5182026 && word(N - 6) == 0xd508711f &&
        word(N - 3) == 0xb4000058 && word(N - 2) == 0xd4000002 &&
        word(N - 1) == 0xd65f03c0)
      return ABI::MachineContinuation;
  }
  return std::nullopt;
}

// The linker can merge each table into another output section. Do not
// infer a layout from the kernel version or from divisibility alone:
// three legacy entries occupy exactly as much space as two typed entries.
void readExceptionTables(BinaryImage &Image,
                         AArch64LinuxKernelMetadata &Metadata,
                         std::pair<va_t, va_t> Linux,
                         std::pair<va_t, va_t> Hyp) {
  using Site = AArch64LinuxExceptionSite;
  if (Linux.first < Linux.second && Hyp.first < Hyp.second &&
      Linux.first < Hyp.second && Hyp.first < Linux.second) {
    Image.addLoadDiagnostic("linux.arm64.invalid_exception_table",
                            "Overlapping __ex_table and __kvm_ex_table");
    return;
  }
  const auto code = [&](va_t PC) {
    return PC % 4 == 0 && !(Linux.first <= PC && PC < Linux.second) &&
           !(Hyp.first <= PC && PC < Hyp.second) &&
           !Metadata.isReplacementStorage(PC) && fileBytes(Image, PC, 4, true);
  };
  const auto parse = [&](std::pair<va_t, va_t> Range, Site::Kind Kind) {
    std::vector<Site> Sites;
    const auto [Start, End] = Range;
    const unsigned Width = Kind == Site::Typed ? 12 : 8;
    if (Start >= End || Start % (Kind == Site::KVM ? 8 : 4) ||
        (End - Start) % Width)
      return Sites;
    const auto *Bytes = fileBytes(Image, Start, End - Start);
    if (!Bytes)
      return Sites;
    for (va_t At = Start; At != End; At += Width, Bytes += Width) {
      const auto PC = relativeAddress(At, readLE<int32_t>(Bytes));
      const auto Target = relativeAddress(At + 4, readLE<int32_t>(Bytes + 4));
      if (!PC || !Target || PC == Target || !code(*PC) || !code(*Target)) {
        Sites.clear();
        break;
      }
      auto &Row = Sites.emplace_back(*PC, *Target, At, Kind);
      if (Kind == Site::Typed) {
        Row.Type = readLE<uint16_t>(Bytes + 8);
        Row.Data = readLE<uint16_t>(Bytes + 10);
        // asm-extable.h: NONE is not an action. Arm64's linked
        // handlers through EX_TYPE_LOAD_UNALIGNED_ZEROPAD encode at
        // most two five-bit register numbers. A legacy PREL32 word
        // in this position is not a valid type/data pair.
        if (!Row.Type || Row.Type > 5 || Row.Data > 0x3ff) {
          Sites.clear();
          break;
        }
      }
    }
    return Sites;
  };
  auto &Sites = Metadata.ExceptionSites;
  auto Legacy = parse(Linux, Site::Legacy);
  auto Typed = parse(Linux, Site::Typed);
  if (Legacy.empty() != Typed.empty())
    Sites = Legacy.empty() ? std::move(Typed) : std::move(Legacy);
  else if (Linux.first < Linux.second)
    Image.addLoadDiagnostic("linux.arm64.invalid_exception_table",
                            "Invalid or ambiguous __ex_table");
  const bool HasLinux = !Sites.empty();
  const auto KVM = parse(Hyp, Site::KVM);
  if (KVM.empty() && Hyp.first < Hyp.second)
    Image.addLoadDiagnostic("linux.arm64.invalid_exception_table",
                            "Invalid __kvm_ex_table");
  Sites.insert(Sites.end(), KVM.begin(), KVM.end());
  llvm::sort(Sites, [](const auto &A, const auto &B) { return A.PC < B.PC; });
  if (std::adjacent_find(Sites.begin(), Sites.end(),
                         [](const auto &A, const auto &B) {
                           return A.PC == B.PC;
                         }) != Sites.end()) {
    Image.addLoadDiagnostic("linux.arm64.invalid_exception_table",
                            "Conflicting exception records for a single PC");
    Sites.clear();
    return;
  }
  // In particular __kvm_ex_table can live in an executable segment, and
  // its relative words can even have the encoding of branch instructions.
  const auto mark = [&](std::pair<va_t, va_t> Range) {
    if (!Image.getSegmentFor(Range.first)->isExecutable())
      return;
    auto Hint = Image.DataInCode.lower_bound(Range.first);
    for (va_t At = Range.first; At < Range.second; At += 4)
      Hint = std::next(Image.DataInCode.emplace_hint(Hint, At));
  };
  if (HasLinux)
    mark(Linux);
  if (!KVM.empty()) {
    mark(Hyp);
    // These are linker assignments, not objects in the surrounding text.
    // The loop handling an unexpected EL2 exception walks both bounds,
    // and rebuilding the exception records may change their distance.
    using Link = AArch64LinuxKernelMetadata::LinkerAddress;
    Metadata.LinkerAddresses.try_emplace(Hyp.first,
                                         Link{"__start___kvm_ex_table"});
    Metadata.LinkerAddresses.try_emplace(Hyp.second,
                                         Link{"__stop___kvm_ex_table"});
  }
}

// A data abort can enter the middle of a short .fixup sequence, which in
// turn can contain another faulting access. Only take a closed fragment:
// forward local branches, no calls, no other entry and one final return.
static std::optional<va_t>
userFixupEnd(const BinaryImage &Image,
             const AArch64LinuxKernelMetadata &Metadata, va_t Begin,
             va_t Limit) {
  // _etext can be page-aligned beyond the final file byte of .text.
  // The first fixup address was already validated as executable.
  const auto *Segment = Image.getSegmentFor(Begin);
  const auto Available =
      std::min<uint64_t>(Segment->Data.size(), Segment->FileSz) -
      (Begin - Segment->VA);
  const uint64_t Size =
      kernelTextSize(Metadata, Begin, std::min(Available, Limit - Begin));
  const auto *Code = fileBytes(Image, Begin, Size, true);
  if (!Code || Size % 4)
    return std::nullopt;
  va_t Last = Begin;
  for (va_t PC = Begin; PC < Begin + Size; PC += 4) {
    const auto Word = readLE<uint32_t>(Code + (PC - Begin));
    if (Word == 0xd65f03c0) {
      if (Last > PC)
        return std::nullopt;
      const auto Nested = Metadata.exceptionSitesIn(Begin, PC + 4);
      if (llvm::any_of(Nested, [&](const auto &Site) {
            return Site.Format != AArch64LinuxExceptionSite::Legacy ||
                   Site.Fixup <= Site.PC || Site.Fixup > PC;
          }))
        return std::nullopt;
      return PC + 4;
    }
    if (const auto Delta = branch::a64ConditionalBranchDisplacement(Word)) {
      if (*Delta <= 0 || static_cast<uint64_t>(*Delta) >= Begin + Size - PC)
        return std::nullopt;
      Last = std::max(Last, PC + *Delta);
    } else if (!Word || hasControlTransfer(Word) ||
               isFunctionEntryMarkerWordAArch64(Word))
      return std::nullopt;
  }
  return std::nullopt;
}

// The assembly user-access routines use physical registers in their
// exception handlers. In particular a return before a handler is not
// evidence of a function boundary.
uint64_t userAccessSize(const BinaryImage &Image,
                        AArch64LinuxKernelMetadata &Metadata, va_t Entry,
                        uint64_t Size, AArch64LinuxRoutineABI ABI,
                        const PatchRanges &PatchWords) {
  const auto FixupText = Metadata.FixupText;
  using Contract = AArch64LinuxRoutineABI;
  const bool Copy = ABI == Contract::CopyUser || ABI == Contract::ClearUser;
  if ((!Copy && ABI != Contract::RangeReturnsInt &&
       ABI != Contract::RangeReturnsLong) ||
      !Size || (Entry | Size) % 4 || Size >= InvalidVA - Entry ||
      kernelTextSize(Metadata, Entry, Size) != Size)
    return Size;
  const auto Sites = Metadata.exceptionSitesIn(Entry, Entry + Size);
  if (Sites.empty())
    return Size;
  const auto *Code = fileBytes(Image, Entry, Size, true);
  if (!Code)
    return Size;
  const auto End = Entry + Size;
  if (Copy && readLE<uint32_t>(Code + Size - 4) != 0xd65f03c0)
    return Size;
  AArch64LinuxKernelMetadata::ExceptionBody Body{End};
  va_t First = InvalidVA, Last = 0;
  for (const auto &Site : Sites) {
    if (Site.Format == AArch64LinuxExceptionSite::KVM)
      return Size;
    if (Entry <= Site.Fixup && Site.Fixup < End)
      continue;
    if (!Copy || Site.Format != AArch64LinuxExceptionSite::Legacy ||
        Site.Fixup < FixupText.first || Site.Fixup >= FixupText.second ||
        FixupText.first < Entry + Size)
      return Size;
    First = std::min(First, Site.Fixup);
    Last = std::max(Last, Site.Fixup);
  }
  if (First != InvalidVA) {
    const auto After = userFixupEnd(Image, Metadata, First, FixupText.second);
    if (!After || Last >= *After)
      return Size;
    if (hasPatch(PatchWords, First, *After))
      return Size;
    Body.Fragment = First;
    Body.FragmentEnd = *After;
  }
  Metadata.ExceptionBodies.try_emplace(Entry, Body);
  return End - Entry;
}

static bool ownsReplacement(const BinaryImage &Image,
                            const AArch64LinuxKernelMetadata &Metadata,
                            va_t Entry, va_t End) {
  const auto *Records =
      fileBytes(Image, Metadata.TableStart, Metadata.TableSize);
  for (size_t I = 0; Records && I < Metadata.TableSize; I += RecordSize) {
    const auto At = Metadata.TableStart + I;
    if (!Records[I + 11] ||
        relativeAddress(At + 4, readLE<int32_t>(Records + I + 4)) != End)
      continue;
    const auto PC = relativeAddress(At, readLE<int32_t>(Records + I));
    return PC && *PC >= Entry && *PC < End;
  }
  return false;
}

// The guest panic path branches to this address and independently saves
// it as the host LR. Require the signed C frame to own the next replacement
// subsection and reject a returning body before publishing a noreturn ABI.
void publishUnnamedPanic(BinaryImage &Image,
                         AArch64LinuxKernelMetadata &Metadata, va_t Entry,
                         va_t Limit) {
  const auto &Storage = Metadata.ReplacementRanges;
  const auto Next = llvm::lower_bound(Storage, std::pair{Entry, va_t{0}});
  if (Next == Storage.end() || Next == Storage.begin() || Next->first > Limit ||
      std::prev(Next)->second != Entry || Next->first == Entry)
    return;
  const va_t End = Next->first;
  const auto *Code = fileBytes(Image, Entry, End - Entry, true);
  if (!Code || readLE<uint32_t>(Code) != 0xd503233f)
    return;
  bool SPSR = false, ELR = false, Call = false;
  for (va_t PC = Entry + 4; PC < End; PC += 4) {
    const auto Word = readLE<uint32_t>(Code + (PC - Entry));
    SPSR |= (Word & ~31u) == 0xd53c4000; // mrs Xn, spsr_el2
    ELR |= (Word & ~31u) == 0xd53c4020;  // mrs Xn, elr_el2
    if (branch::A64BranchLink.matches(Word))
      Call = true;
    else if (const auto Delta = branchDisplacement(Word)) {
      const auto To = relativeAddress(PC, *Delta);
      if (!To || *To < Entry || *To >= End)
        return;
    } else if ((Word != BugInstruction && hasControlTransfer(Word)) ||
               Word == 0xd503233f)
      return;
  }
  const auto Last = readLE<uint32_t>(Code + (End - Entry) - 4);
  if (!Call || !SPSR || !ELR || !isAArch64BlockEndWord(Last) ||
      !ownsReplacement(Image, Metadata, Entry, End))
    return;
  Image.Symbols.push_back(Symbol::makeFunc(Entry, End - Entry));
  Metadata.RoutineABIs.emplace(Entry,
                               AArch64LinuxRoutineABI::NoReturnVoidFunction);
}

// The host fault handler reads ESR and FAR together, skips translation
// on a stage-1 table walk (ESR.S1PTW), and passes that FAR to __kvm_at.
// The guest handlers instead get the syndrome from their vCPU state.
static bool isHostAbort(const uint8_t *Code, va_t Translation, va_t Size) {
  const auto word = [&](va_t At) { return readLE<uint32_t>(Code + At); };
  for (va_t At = 4; At + 12 <= Translation; At += 4) {
    const auto ESR = word(At);
    if ((ESR & ~31u) == 0xd53c5200) {
      const auto FAR = word(At + 4), Skip = word(At + 8);
      if ((FAR & ~31u) != 0xd53c6000 ||
          (Skip & ~branch::A64TestBranchOffset.mask()) !=
              (0x37380000 | (ESR & 31)) ||
          word(Translation) != (0xd5087800 | (FAR & 31)))
        return false;
      const auto Target = relativeAddress(At + 8, *branchDisplacement(Skip));
      return Target && *Target >= Translation + 24 && *Target < Size;
    }
    if (hasControlTransfer(ESR))
      break;
  }
  return false;
}

// Only a handled IOMMU abort advances the host PC. The callback takes
// the host context in x1, the syndrome in w2 and a device offset in x3.
static bool isIOMMUHostDABT(const uint8_t *Code, size_t Size) {
  const auto word = [&](size_t At) { return readLE<uint32_t>(Code + At); };
  unsigned ESR = 31;
  for (size_t At = 8; At + 24 <= Size; At += 4) {
    if ((word(At - 4) & ~31u) == 0x2a0103e0 && word(At) == 0xaa0003e1)
      ESR = word(At - 4) & 31;
    if (ESR == 31 || (word(At) & 0xfffffc1f) != 0xd63f0000) // blr
      continue;
    const unsigned Tmp = word(At + 8) & 31;
    return (word(At - 8) & ~0x1f0000u) == 0xcb000043 && // sub x3, x2, Xn
           word(At - 4) == (0x2a0003e2 | ESR << 16) &&
           (word(At + 4) & ~branch::A64TestBranchOffset.mask()) == 0x36000000 &&
           word(At + 8) == (0xd53c4020 | Tmp) && // mrs Xn, elr_el2
           word(At + 12) == 0x52800020 &&        // mov w0, #1
           word(At + 16) == (0x91001000 | Tmp << 5 | Tmp) &&
           word(At + 20) == (0xd51c4020 | Tmp); // msr elr_el2, Xn
  }
  return false;
}

// host_stage2_try retries the same mapping after -ENOMEM. Both failures
// and the retry converge at one status check. The first map's w0 is not
// an input to the intervening int host_stage2_unmap_dev_all(void).
static bool isStage2UnmapRetry(const uint8_t *Code, va_t Entry, va_t Site,
                               va_t End) {
  const auto word = [&](va_t At) {
    return readLE<uint32_t>(Code + (At - Entry));
  };
  constexpr auto Offset = branch::A64ConditionalBranchOffset.mask();
  if (Site - Entry < 12 || End - Site < 16 ||
      !branch::A64BranchLink.matches(word(Site - 12)) ||
      word(Site - 8) != 0x3100301f || // cmn w0, #ENOMEM
      (word(Site - 4) & ~Offset) != 0x54000001 ||
      (word(Site + 4) & ~Offset) != 0x35000000)
    return false;
  const auto to = [&](va_t At) {
    return relativeAddress(At, *branchDisplacement(word(At)));
  };
  const auto Status = to(Site - 4), Map = to(Site - 12);
  if (!Status || *Status < Entry || *Status >= End || Status != to(Site + 4) ||
      !Map || Map == to(Site))
    return false;
  for (va_t At = Site + 8; At <= End - 8; At += 4)
    if (hasControlTransfer(word(At)))
      return branch::A64BranchLink.matches(word(At)) && to(At) == Map &&
             branch::A64Branch.matches(word(At + 4)) && to(At + 4) == Status;
  return false;
}

// Omitted callees need real bounds for the ordinary argument-use probe.
// Do not borrow the next signed frame: every non-call branch must stay
// inside this one and at least one path must authenticate and return.
static bool publishAbortCallee(BinaryImage &Image,
                               AArch64LinuxKernelMetadata &Metadata, va_t Entry,
                               va_t Limit) {
  const auto Size = kernelTextSize(Metadata, Entry, Limit - Entry);
  const auto *Code = fileBytes(Image, Entry, Size, true);
  if (Size < 12 || Size % 4 || !Code || readLE<uint32_t>(Code) != 0xd503233f)
    return false;
  const auto word = [&](size_t At) { return readLE<uint32_t>(Code + At); };
  va_t Highest = Entry;
  bool Returns = false;
  size_t At = 4;
  for (; At < Size; At += 4) {
    const auto Word = word(At);
    if (Word == 0xd503233f)
      break;
    if (Word == 0xd65f03c0) {
      if (word(At - 4) != 0xd50323bf)
        return false;
      Returns = true;
    } else if (isAArch64CallWord(Word))
      continue;
    else if (const auto Delta = branchDisplacement(Word)) {
      const auto Target = relativeAddress(Entry + At, *Delta);
      if (!Target || *Target < Entry || *Target >= Entry + Size)
        return false;
      Highest = std::max(Highest, *Target);
    } else if (Word != BugInstruction && hasControlTransfer(Word))
      return false;
  }
  if (!Returns || Highest >= Entry + At ||
      !isAArch64BlockEndWord(word(At - 4)) ||
      (At == Size && !ownsReplacement(Image, Metadata, Entry, Entry + At)))
    return false;
  Image.Symbols.push_back(Symbol::makeFunc(Entry, At));
  if (isIOMMUHostDABT(Code, At))
    Metadata.RoutineABIs.emplace(Entry,
                                 AArch64LinuxRoutineABI::KVMIOMMUHostDABT);
  return true;
}

// Older nVHE images may export neither the guest fault handler nor the
// host abort handler in kallsyms. Their AT macro has an independent KVM
// record. Accept only a signed frame with its own replacement subsection
// at the end; a nearby PACIASP on its own is not an entry or an extent.
void publishUnnamedTranslations(BinaryImage &Image,
                                AArch64LinuxKernelMetadata &Metadata,
                                va_t Start, va_t Limit) {
  const auto &Storage = Metadata.ReplacementRanges;
  va_t PublishedEnd = Start;
  for (const auto &Site : Metadata.exceptionSitesIn(Start, Limit)) {
    if (Site.PC < PublishedEnd || !Site.isKVMTranslation(Image))
      continue;
    const auto Next = llvm::upper_bound(
        Storage, Site.PC, [](va_t PC, const auto &R) { return PC < R.first; });
    if (Next == Storage.end() || Next == Storage.begin() ||
        Next->first > Limit || Next->first <= Site.PC + 20)
      continue;
    const va_t Begin = std::max(Start, std::prev(Next)->second),
               End = Next->first;
    if (Begin > Site.PC - 8)
      continue;
    const auto *Code = fileBytes(Image, Begin, End - Begin, true);
    if (!Code)
      continue;
    const auto word = [&](va_t At) {
      return readLE<uint32_t>(Code + (At - Begin));
    };
    va_t Entry = Site.PC - 8;
    while (Entry > Begin && word(Entry) != 0xd503233f)
      Entry -= 4;
    if (word(Entry) != 0xd503233f ||
        (Entry != Begin && word(Entry - 4) != 0xd65f03c0))
      continue;
    const uint32_t Last = word(End - 4);
    const auto Back = branch::a64BranchTarget(Last, End - 4);
    if (Last != BugInstruction && (!branch::A64Branch.matches(Last) || !Back ||
                                   *Back < Entry || *Back >= End - 4))
      continue;
    if (!ownsReplacement(Image, Metadata, Entry, End))
      continue;
    Image.Symbols.push_back(Symbol::makeFunc(Entry, End - Entry));
    PublishedEnd = End;
    const auto *Body = Code + (Entry - Begin);
    if (!isHostAbort(Body, Site.PC - Entry, End - Entry))
      continue;
    Metadata.RoutineABIs.emplace(Entry, AArch64LinuxRoutineABI::KVMHostAbort);
    llvm::SmallDenseSet<va_t, 8> Callees;
    for (va_t PC = Entry; PC < End; PC += 4) {
      if (!branch::A64BranchLink.matches(word(PC)))
        continue;
      const auto Target = branch::a64BranchTarget(word(PC), PC);
      if (!Target || *Target < Start || *Target >= Limit ||
          (*Target >= Entry && *Target < End) ||
          Metadata.RoutineABIs.contains(*Target) ||
          !Callees.insert(*Target).second)
        continue;
      if (publishAbortCallee(Image, Metadata, *Target, Limit) &&
          isStage2UnmapRetry(Body, Entry, PC, End))
        Metadata.RoutineABIs.emplace(*Target,
                                     AArch64LinuxRoutineABI::IntFunction);
    }
  }
}

// The local labels surround a single ISB. KVM reports an asynchronous
// abort at either PC and resumes at a shared handler after the ordinary
// return. Neither a label nor an adjacent run of instructions proves that
// handler belongs to the exit. Each table field is relative to itself.
std::optional<AArch64LinuxKernelMetadata::GuestExitWindow>
guestExitWindow(const BinaryImage &Image,
                const AArch64LinuxKernelMetadata &Metadata, va_t Entry,
                va_t Site, va_t Limit) {
  if (Entry >= Site || Entry % 4 || Site % 4 || Site >= Limit ||
      Limit - Site < 5 * 4)
    return std::nullopt;
  const auto *Code = fileBytes(Image, Site - 4, Limit - (Site - 4), true);
  if (!Code || readLE<uint32_t>(Code) != 0xd50344ff || // msr daifclr, #4
      readLE<uint32_t>(Code + 4) != 0xd5033fdf ||      // isb
      readLE<uint32_t>(Code + 8) != 0xd50344df ||      // msr daifset, #4
      readLE<uint32_t>(Code + 12) != 0xd65f03c0 ||     // ret
      readLE<uint32_t>(Code + 16) != 0xd50344df)       // msr daifset, #4
    return std::nullopt;
  const va_t Fixup = Site + 12;
  const auto Pair = Metadata.exceptionSitesIn(Site, Site + 8);
  if (Pair.size() != 2 || llvm::any_of(Pair, [&](const auto &Row) {
        return Row.Format != AArch64LinuxExceptionSite::KVM ||
               Row.Fixup != Fixup;
      }))
    return std::nullopt;

  // Only the straight-line fixup ending in RET belongs to this window.
  // Do not absorb alignment, another entry, or replacement storage.
  for (va_t At = Fixup + 4; At <= Limit - 4; At += 4) {
    const auto Word = readLE<uint32_t>(Code + (At - Site) + 4);
    if (Word == 0xd65f03c0)
      return AArch64LinuxKernelMetadata::GuestExitWindow{Entry, Site, At + 4};
    if (!Word || hasControlTransfer(Word) ||
        isFunctionEntryMarkerWordAArch64(Word))
      break;
  }
  return std::nullopt;
}

} // namespace linux_arm64

AArch64LinuxKernelMetadata::AssemblyExceptions
AArch64LinuxKernelMetadata::assemblyExceptions(const BinaryImage &Image,
                                               va_t Entry) const {
  const auto Edited = [&](const auto &Site) {
    return Image.hasBytePatchIn(Site.Record, Site.size());
  };
  if (const auto It = ExceptionBodies.find(Entry);
      It != ExceptionBodies.end()) {
    const auto &Body = It->second;
    const auto Main = exceptionSitesIn(Entry, Body.End);
    const auto Fragment = exceptionSitesIn(Body.Fragment, Body.FragmentEnd);
    if (Image.hasBytePatchIn(Entry, Body.End - Entry) ||
        (Body.Fragment < Body.FragmentEnd &&
         Image.hasBytePatchIn(Body.Fragment,
                              Body.FragmentEnd - Body.Fragment)) ||
        llvm::any_of(Main, Edited) || llvm::any_of(Fragment, Edited))
      return {};
    return {Main, Fragment};
  }
  for (const auto &Window : GuestExitWindows) {
    if (Window.Entry != Entry && Window.Owner != Entry)
      continue;
    const auto Pair = exceptionSitesIn(Window.Start, Window.Start + 8);
    if (Image.hasBytePatchIn(Entry, Window.End - Entry) ||
        llvm::any_of(Pair, Edited))
      return {};
    return {Pair, {}, &Window};
  }
  return {};
}

bool AArch64LinuxExceptionSite::isKVMTranslation(
    const BinaryImage &Image) const {
  // __kvm_at: save the interrupted state, translate and synchronize.
  // The normal branch skips both restores and the -EFAULT result.
  if (Format != KVM || PC < 8 || PC > InvalidVA - 24 || Fixup != PC + 12 ||
      Image.hasBytePatchIn(Record, size()) || Image.hasBytePatchIn(PC - 8, 32))
    return false;
  const uint8_t *Bytes = linux_arm64::fileBytes(Image, PC - 8, 32, true);
  if (!Bytes)
    return false;
  const auto word = [&](unsigned I) { return readLE<uint32_t>(Bytes + 4 * I); };
  return (word(0) & ~31u) == 0xd53c4000 && (word(1) & ~31u) == 0xd53c4020 &&
         (word(0) & 31) != (word(1) & 31) &&
         (word(2) & ~0x1ffu) == 0xd5087800 && word(3) == 0xd5033fdf &&
         word(4) == 0x14000004 && word(5) == (word(0) & ~(1u << 21)) &&
         word(6) == (word(1) & ~(1u << 21)) && (word(7) & ~31u) == 0x128001a0;
}

llvm::ArrayRef<AArch64LinuxExceptionSite>
AArch64LinuxKernelMetadata::exceptionSitesIn(va_t Begin, va_t End) const {
  if (Begin >= End || ExceptionSites.empty() ||
      End <= ExceptionSites.front().PC || Begin > ExceptionSites.back().PC)
    return {};
  const auto Before = [](const auto &Site, va_t PC) { return Site.PC < PC; };
  const auto First = llvm::lower_bound(ExceptionSites, Begin, Before);
  const auto Last =
      End > ExceptionSites.back().PC
          ? ExceptionSites.end()
          : std::lower_bound(First, ExceptionSites.end(), End, Before);
  return llvm::ArrayRef(ExceptionSites)
      .slice(First - ExceptionSites.begin(), Last - First);
}

} // namespace neverd

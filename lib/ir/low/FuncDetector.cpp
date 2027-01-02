//===- FuncDetector.cpp - Function entry-point detection
//-------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Implements function entry-point detection via symbol tables, exports,
/// call-target scanning across executable segments, and heuristic
/// validation of candidate addresses.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/low/FuncDetector.h"

#include "FuncDetectorDetail.h"

#include "neverd/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/ir/low/InternalNoReturn.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/libc/NoReturnLoadedTarget.h"
#include "neverd/lift/ARM/ARMRegs.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/COFF/COFFRegistrationEH.h"
#include "neverd/loader/COFF/ControlFlowEntries.h"
#include "neverd/loader/COFF/HybridTransfer.h"
#include "neverd/loader/ELF/MIPSCodeMode.h"
#include "neverd/loader/ExecutableCodeOwnerIndex.h"
#include "neverd/loader/MachO/FunctionBody.h"
#include "neverd/loader/MetadataOrder.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/BranchEncoding.h"
#include "neverd/support/Parallel.h"
#include "neverd/support/ProloguePatterns.h"
#include "neverd/support/SortedSearch.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/BinaryFormat/MachO.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <numeric>
#include <optional>
#include <thread>
#include <vector>

#define DEBUG_TYPE "neverd-func-detector"

namespace neverd {

namespace func_detect_detail {
// A dense sweep can visit the same destination thousands of times. One
// bit per possible target gives the unique addresses in increasing order.
static bool compactCallTargets(std::vector<va_t> &Targets) {
  const auto Decrease = std::is_sorted_until(Targets.begin(), Targets.end());
  if (Decrease == Targets.end()) {
    Targets.erase(std::unique(Targets.begin(), Targets.end()), Targets.end());
    return true;
  }

  // Even after removing shared low bits, this pair alone can exceed the
  // storage budget. A sparse sweep then needs no extra pass over the list.
  constexpr unsigned Bits = std::numeric_limits<va_t>::digits;
  const va_t Gap = *std::prev(Decrease) - *Decrease;
  if ((Gap >> std::countr_zero(Gap)) / Bits >= Targets.size())
    return false;

  const va_t Base = Targets.front();
  va_t First = Base, Last = Base, Different = 0;
  for (va_t Target : Targets) {
    First = std::min(First, Target);
    Last = std::max(Last, Target);
    Different |= Target ^ Base;
  }
  // A decrease proves Different is nonzero. Every address has the same
  // low bits as First, including targets with a nonzero residue.
  const unsigned Shift = std::countr_zero(Different);
  const va_t LastWord = ((Last - First) >> Shift) / Bits;
  // Never allocate more bytes than the input. Check the last index before
  // adding one or converting to the host's size_t.
  if (LastWord >= Targets.size())
    return false;
  std::vector<va_t> Present(LastWord + 1);
  for (va_t Target : Targets) {
    const va_t Bit = (Target - First) >> Shift;
    Present[Bit / Bits] |= va_t{1} << (Bit % Bits);
  }
  size_t Count = 0;
  for (va_t I = 0; I <= LastWord; ++I)
    for (va_t Word = Present[I]; Word; Word &= Word - 1) {
      const va_t Bit = I * Bits + std::countr_zero(Word);
      Targets[Count++] = First + (Bit << Shift);
    }
  Targets.resize(Count);
  return true;
}

void sortUniqueCallTargets(std::vector<va_t> &Targets) {
  if (Targets.size() >= limits::kMinFuncScanBitmapEntries &&
      compactCallTargets(Targets))
    return;
  llvm::sort(Targets);
  Targets.erase(std::unique(Targets.begin(), Targets.end()), Targets.end());
}

CodeInterval codeIntervalAround(const BinaryImage &Img, va_t Addr) {
  if ((Img.Arch != Arch::X86 && Img.Arch != Arch::X64 &&
       Img.Arch != Arch::AArch64) ||
      !Img.MachODataInCode.empty())
    return {};
  const Segment *Seg = Img.getSegmentFor(Addr);
  if (!Seg || !Seg->isExecutable() || !Img.isCodeAddress(Addr) ||
      Seg->Size > InvalidVA - Seg->VA)
    return {};
  CodeInterval Known{Seg->VA, Seg->VA + Seg->Size};
  // The first segment and section containing an address own it, so every
  // earlier one that overlaps the stretch cuts it short.
  bool Inside = false;
  auto Exclude = [&](va_t Begin, uint64_t Size) {
    const va_t End = Size > InvalidVA - Begin ? InvalidVA : Begin + Size;
    if (End <= Known.Lo || Begin >= Known.Hi)
      return;
    if (Addr < Begin)
      Known.Hi = Begin;
    else if (Addr >= End)
      Known.Lo = End;
    else
      Inside = true;
  };
  for (const Segment &Other : Img.Segments) {
    if (&Other == Seg)
      break;
    Exclude(Other.VA, Other.Size);
  }
  // A hybrid image's code for another processor is none of its own.
  for (const HybridCodeRange &Range : Img.HybridCodeRanges)
    if (Img.foreignHybridKind(Range.Kind))
      Exclude(Range.Start, Range.End - Range.Start);
  if (const Section *Sec = Img.getSectionFor(Addr)) {
    if (Sec->Size > InvalidVA - Sec->VA)
      return {};
    Known.Lo = std::max(Known.Lo, Sec->VA);
    Known.Hi = std::min(Known.Hi, Sec->VA + Sec->Size);
    for (const Section &Other : Img.Sections) {
      if (&Other == Sec)
        break;
      if (Other.isReadable())
        Exclude(Other.VA, Other.Size);
    }
  } else if (Img.segmentHasReadableSectionMetadata(*Seg)) {
    return {};
  }
  if (Inside || Known.Lo >= Known.Hi)
    return {};
  return Known;
}

/// Scan workers borrow these indexes for one immutable image.
struct AArch64EntryProofs {
  AArch64EntryProofs(const BinaryImage &Image,
                     const libc::NoReturnTargetIndex &Names)
      : Owners(Image), Roots(Image),
        Callees(Image, nullptr, &Names, &Roots, &Owners),
        Kernel(Image.BytePatchRanges.empty() ? Image.AArch64LinuxKernel.get()
                                             : nullptr) {}
  ExecutableCodeOwnerIndex Owners;
  detail::AbsoluteRelocationRootIndex Roots;
  InternalNoReturnIndex Callees;
  const AArch64LinuxKernelMetadata *Kernel;
  /// Entries already accepted on their own metadata or ordinary decode.
  std::set<va_t> Accepted;

  bool alreadyKnown(va_t Entry) const {
    return Accepted.contains(Entry) ||
           (Kernel && Kernel->hasEmbeddedFunctionStart(Entry));
  }
};
} // namespace func_detect_detail

namespace {

bool isUnconditionalNoReturnCall(const BinaryImage &Img,
                                 const std::vector<LowOp> &Ops,
                                 const libc::NoReturnTargetIndex *Names) {
  va_t Target = InvalidVA;
  bool IsConditional = false, IsIndirect = false;
  for (const LowOp &Op : Ops) {
    if (Op.Opcode == NdOp::COND_BR)
      IsConditional = true;
    // x86 lifts `call [slot]` as an INDIR_CALL of the slot address, which
    // names the import the loader binds there, as the CFG builder reads it.
    else if ((Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) &&
             Op.NumInputs > 0 && Op.Inputs[0].isConst()) {
      Target = Op.Inputs[0].Offset;
      IsIndirect = Op.Opcode == NdOp::INDIR_CALL;
    }
  }
  return Target != InvalidVA && !IsConditional &&
         (IsIndirect ? libc::isNoReturnLoadedTarget(Img, Target, Names)
                     : libc::isNoReturnTarget(Img, Target, Names));
}

// These decoders keep one image mode over every path. A 32-bit window
// in an x64 image is selected by the decoder from the instruction address.
bool hasFixedProbeMode(Arch A) {
  return A == Arch::X86 || A == Arch::X64 || A == Arch::AArch64;
}

bool hasBoundedSemanticTerminator(
    const BinaryImage &Img, Decoder &Dec, std::vector<LowOp> &Ops, va_t Addr,
    const func_detect_detail::Cancellation *Control,
    const libc::NoReturnTargetIndex *Names) {
  constexpr int kMaxInsns = limits::kMaxVerifyInsns;
  const Segment *Seg = Img.getSegmentFor(Addr);
  if (!Seg || !Img.hasExecutableCodeOwnerAt(Addr))
    return false;
  const auto Ownership = func_detect_detail::codeIntervalAround(Img, Addr);
  const bool FixedMode = hasFixedProbeMode(Img.Arch);
  if (FixedMode && !Dec.selectMode(Img, Addr))
    return false;

  const bool PreviousDetail = Dec.detailEnabled();
  Dec.setDetail(true);
  Dec.resetX86FpuState();
  const bool Found = [&]() {
    va_t Cur = Addr;
    std::optional<InstructionMode> PathMode = Img.instructionModeAt(Addr);
    for (int I = 0; I < kMaxInsns; ++I) {
      func_detect_detail::checkCancellation(Control);
      if (Cur < Seg->VA)
        return false;
      const size_t Off = static_cast<size_t>(Cur - Seg->VA);
      if (Off >= Seg->Data.size())
        return false;

      if (!FixedMode && !Dec.selectMode(Img, Cur, PathMode))
        return false;
      PathMode = Dec.currentMode();
      DecodedExecutionUnit Unit;
      const int Sz = Dec.decodeUnitForLift(Seg->Data.data() + Off,
                                           Seg->Data.size() - Off, Cur, Unit);
      const DecodedInsn &DI = Unit.Head;
      if (Sz <= 0 || !DI.Raw)
        return false;
      if (!Ownership.contains(Cur, Sz) &&
          !Img.hasExecutableCodeOwnerRange(Cur, static_cast<uint64_t>(Sz)))
        return false;
      if (!mips::codeModeRangeMatches(Img, Cur, Sz, Dec.currentMode()) ||
          (Img.Arch == Arch::ARM &&
           Img.instructionModeAt(Cur + Sz - 1, Dec.currentMode()) !=
               Dec.currentMode()))
        return false;
      if (Dec.isFunctionTerminator(DI)) {
        if (Unit.HasDelaySlot) {
          Ops.clear();
          try {
            Dec.liftUnitToLow(Unit, Ops);
          } catch (const UnliftedInstruction &) {
            return false;
          }
        }
        return true;
      }

      const va_t CallTarget = Dec.directCallTarget(DI);
      if (CallTarget != InvalidVA &&
          libc::isNoReturnLoadedTarget(Img, CallTarget, Names)) {
        Ops.clear();
        try {
          Dec.liftUnitToLow(Unit, Ops);
        } catch (const UnliftedInstruction &) {
          return false;
        }
        if (isUnconditionalNoReturnCall(Img, Ops, Names))
          return true;
      }
      Cur += static_cast<va_t>(Sz);
    }
    return false;
  }();
  Dec.resetX86FpuState();
  Dec.setDetail(PreviousDetail);
  return Found;
}

/// Whether the x86 instruction that starts \p Code can be a direct jump taken
/// on every path: its first byte past the prefixes is the opcode of `jmp rel`,
/// of the far `jmp ptr16:32`, or the prefix `jmpabs` has.
bool mayJumpDirectly(llvm::ArrayRef<uint8_t> Code, bool Is64Bit) {
  for (const uint8_t Byte : Code.take_front(x86::kMaxInstructionLen))
    switch (Byte) {
    case 0x26:
    case 0x2e:
    case 0x36:
    case 0x3e:
    case 0x64:
    case 0x65:
    case 0x66:
    case 0x67:
    case 0xf0:
    case 0xf2:
    case 0xf3:
      continue;
    case 0xd5:
    case 0xe9:
    case 0xea:
    case 0xeb:
      return true;
    default:
      if (Is64Bit && (Byte & 0xf0) == 0x40)
        continue;
      return false;
    }
  return false;
}

/// The target of the direct unconditional jump that is the whole body of the
/// x86 function at \p Entry, after an optional indirect-branch-tracking
/// marker, or InvalidVA when its first transfer is anything else.
va_t forwardingJumpTarget(const BinaryImage &Img, Decoder &Dec, va_t Entry) {
  const Segment *Seg = Img.getSegmentFor(Entry);
  if (!Seg || Entry < Seg->VA)
    return InvalidVA;
  const size_t Off = static_cast<size_t>(Entry - Seg->VA);
  if (Off >= Seg->Data.size())
    return InvalidVA;
  const uint8_t *Bytes = Seg->Data.data() + Off;
  const size_t Size = Seg->Data.size() - Off;
  const size_t Marker = x86BranchTargetMarkerLength(Bytes, Size);
  if (!mayJumpDirectly({Bytes + Marker, Size - Marker}, Img.is64Bit()))
    return InvalidVA;
  const va_t Jump = Entry + static_cast<va_t>(Marker);
  if (!Img.hasExecutableCodeOwnerAt(Jump) ||
      !Dec.selectMode(Img, Jump, Img.instructionModeAt(Jump)))
    return InvalidVA;
  DecodedInsn DI;
  const int Sz = Dec.decodeOneForLift(Bytes + Marker, Size - Marker, Jump, DI);
  if (Sz <= 0 || !DI.Raw ||
      !Img.hasExecutableCodeOwnerRange(Jump, static_cast<uint64_t>(Sz)))
    return InvalidVA;
  std::vector<LowOp> Ops;
  try {
    Dec.liftToLow(DI, Ops);
  } catch (const UnliftedInstruction &) {
    return InvalidVA;
  }
  va_t Target = InvalidVA;
  for (const LowOp &Op : Ops)
    switch (Op.Opcode) {
    case NdOp::BRANCH:
      if (Target != InvalidVA || Op.NumInputs == 0 || !Op.Inputs[0].isConst())
        return InvalidVA;
      Target = Op.Inputs[0].Offset;
      break;
    case NdOp::COND_BR:
    case NdOp::INDIR_BR:
    case NdOp::CALL:
    case NdOp::RETURN:
      return InvalidVA;
    default:
      break;
    }
  return Target;
}

/// Whether \p Img names where its execution starts. A binary file's entry is
/// always within its bytes, the base when none is given, so it may be 0, as
/// an AArch64 Linux kernel Image's is; elsewhere 0 marks an image without
/// one, as a relocatable object.
bool hasEntryPoint(const BinaryImage &Img) {
  return Img.Entry != 0 || Img.Format == BinaryFormat::Raw;
}

/// Whether the AArch64 instruction before \p Addr runs into it: it decodes
/// and is neither a block end nor a call, after which a function may begin.
/// A call to such an address names no function unless an entry marker is
/// there: a data word that reads as BL, as in an executable section's
/// constants, lands within other code.  The frame push also follows PACIASP
/// and a shadow stack push within a function's prologue, so a call names it
/// only after the end of the function before.
bool runsIntoAArch64(const BinaryImage &Img, Decoder &Dec, va_t Addr,
                     const InternalNoReturnIndex &NoReturn) {
  const uint8_t *Bytes = Addr >= 4 ? Img.readVA(Addr - 4, 8) : nullptr;
  if (!Bytes)
    return false;
  const uint32_t Before = readLE<uint32_t>(Bytes);
  const uint32_t At = readLE<uint32_t>(Bytes + 4);
  if (isAArch64BlockEndWord(Before) || isAArch64CallWord(Before) ||
      (isFunctionEntryMarkerWordAArch64(At) &&
       (!isAArch64FramePushWord(At) ||
        func_detect_detail::aarch64EntryAtMarker(Img, Addr, NoReturn) == Addr)))
    return false;
  // Alignment NOPs do not end a block themselves. Skip only those words
  // when an actual terminator before them proves the padding is unreachable.
  if (Before == 0xD503201F) {
    va_t Previous = Addr - 4;
    for (size_t Words = 0;
         Words < limits::ir::kAArch64EntryFillerWords && Previous >= 4;
         ++Words) {
      Previous -= 4;
      if (!Img.hasExecutableCodeOwnerRange(Previous, 4))
        break;
      const uint8_t *PreviousBytes = Img.readVA(Previous, 4);
      if (!PreviousBytes)
        break;
      const uint32_t Word = readLE<uint32_t>(PreviousBytes);
      if (isAArch64BlockEndWord(Word))
        return false;
      if (Word != 0xD503201F)
        break;
    }
  }
  DecodedInsn Insn;
  return Dec.decodeOne(Bytes, 4, Addr - 4, Insn) == 4;
}

} // namespace

//===----------------------------------------------------------------------===//
// FuncDetector::detect
//===----------------------------------------------------------------------===//

std::vector<std::pair<va_t, std::string>>
FuncDetector::detect(const BinaryImage &Img, Decoder &Dec) {
  return detectImpl(Img, Dec, false);
}

std::optional<std::vector<std::pair<va_t, std::string>>>
FuncDetector::detect(const BinaryImage &Img, Decoder &Dec,
                     const std::function<bool()> &Cancelled) {
  func_detect_detail::Cancellation Control{Cancelled};
  const auto *PreviousControl = Cancellation;
  const bool PreviousDetail = Dec.detailEnabled(),
             PreviousText = Dec.textEnabled();
  Cancellation = &Control;
  auto Restore = llvm::scope_exit([&] {
    Cancellation = PreviousControl;
    Dec.setDetail(PreviousDetail);
    Dec.setText(PreviousText);
    Dec.resetX86FpuState();
  });
  try {
    return detectImpl(Img, Dec, false);
  } catch (const func_detect_detail::DiscoveryCancelled &) {
    return std::nullopt;
  }
}

static bool hasThumbAddressPairs(const BinaryImage &Img) {
  return Img.Arch == Arch::ARM && Img.isCOFF() && !Img.IsRelocatable &&
         !Img.InstructionPageAddressFragments.empty();
}

bool RelocatedFunctionEntryVerifier::accepts(va_t Address) {
  Address = normalizeCodeAddress(Address, Img.Arch, Img.Mode);
  // Chained unwind and cold fragments continue another function's frame.
  // Neither a relocated pointer nor CFG metadata makes them callable entries.
  if (!Img.isFunctionEntryCandidateAt(Address))
    return false;
  if (!MetadataPrepared) {
    MetadataPrepared = true;
    auto Entries = readPEControlFlowEntries(Img);
    if (Entries)
      MetadataEntries = std::move(*Entries);
    else
      llvm::logAllUnhandledErrors(Entries.takeError(), llvm::errs(),
                                  "function entry metadata: ");
  }
  if (std::binary_search(MetadataEntries.begin(), MetadataEntries.end(),
                         Address))
    return true;
  if (Img.CodePtrRelocSlots.empty() && !hasThumbAddressPairs(Img))
    return false;
  if (!Prepared) {
    Prepared = true;
    if (!Dec.init(Img))
      return false;
    (void)Detector.detectImpl(Img, Dec, true);
  }
  const auto [It, Inserted] = Answers.try_emplace(Address, false);
  if (Inserted && Detector.RelocatedCandidates.count(Address)) {
    std::vector<LowOp> Ops;
    It->second =
        Detector.verifyFunctionDecode(Img, Dec, Ops, Address, true, true);
  }
  return It->second;
}

std::vector<std::pair<va_t, std::string>>
FuncDetector::detectImpl(const BinaryImage &Img, Decoder &Dec,
                         bool RelocationsOnly) {
  func_detect_detail::checkCancellation(Cancellation);
  Entries.clear();
  UnsymbolizedX86Entries.clear();
  RelocatedCandidates.clear();
  PaddingGuessStarts = Img.boundaryGuessFunctionStarts();
  const func_detect_detail::CodeOwners ImageOwners{Img};
  Owners = &ImageOwners;
  const auto Release = llvm::scope_exit([&] { Owners = nullptr; });
  std::vector<std::pair<va_t, std::string>> Results;
  std::vector<va_t> VerifiedCandidates;
  std::vector<LowOp> SerialOps;

  if (hasEntryPoint(Img) && Img.isFunctionEntryCandidateAt(Img.Entry)) {
    Entries.insert(Img.Entry);
    Results.push_back({Img.Entry, Img.getFunctionNameAt(Img.Entry)});
  }

  std::set<va_t> SkipAddrs;
  std::set<va_t> UntypedCOFFExports;
  if (Img.Format == BinaryFormat::MachO && !Img.IsRelocatable) {
    for (const auto &Seg : Img.Segments)
      // A linked header marker is not code. Other segments can begin with a
      // real function, including sectionless code installed by publication.
      if (Seg.FileOff == 0)
        SkipAddrs.insert(Seg.VA);
  }

  for (const auto &Exp : Img.Exports) {
    func_detect_detail::checkCancellation(Cancellation);
    if (Entries.count(Exp.Addr))
      continue;
    // Skip the image base marker for linked ELFs; relocatable .o files use
    // Base==0 with real functions at VA 0.
    if (Exp.Addr == Img.Base && Img.Base != 0)
      continue;
    if (SkipAddrs.count(Exp.Addr))
      continue;
    // PE exports are untyped, so they are only candidates here and are
    // decoded below before publication.  Keep the sectionless/packed-image
    // executable-owner fallback for that verification path; requiring an
    // exact section would discard legitimate stripped COFF exports before the
    // decoder can distinguish them from executable-section data.  ELF and
    // Mach-O exports, by contrast, are accepted from the export table itself
    // only when exact instruction-section metadata owns the address.
    if (Img.Format != BinaryFormat::COFF &&
        (!Img.getSectionFor(Exp.Addr) || !Img.isCodeAddress(Exp.Addr)))
      continue;
    if (!Img.isFunctionEntryCandidateAt(Exp.Addr))
      continue;
    Entries.insert(Exp.Addr);
    Results.push_back({Exp.Addr, Exp.Name});
    if (Img.Format == BinaryFormat::COFF)
      UntypedCOFFExports.insert(Exp.Addr);
  }

  // The exception table already gives its primary starts in address order.
  // Keep the structurally admitted subset for the other sources of the same
  // entry, which commonly include symbols, calls and relocation targets.
  auto ExceptionEntries = Img.getPrimaryFunctionEntryCandidates();
  const size_t PrimaryCount = ExceptionEntries.size();
  // A scope table's termination handler or filter outside its owner is a
  // function the runtime calls. An ARM or AArch64 leaf callback has no unwind
  // record of its own, so only the scope names it; one inside another
  // record's range is not an entry. A filter that does not fold into its
  // `__except` is called there with the arguments its definition takes.
  for (const ExceptionFunction &EH : Img.ExceptionMetadata.Functions) {
    if (!EH.SEH)
      continue;
    for (const SEHScopeRecord &Scope : EH.SEH->Scopes) {
      const va_t Handler = Scope.FilterOrFinallyVA;
      if ((Scope.Kind != SEHScopeKind::Finally &&
           Scope.Kind != SEHScopeKind::Filter) ||
          !Handler || EH.ownsCode(Handler) ||
          !Img.isFunctionEntryCandidateAt(Handler))
        continue;
      const ExceptionFunction *Owner =
          Img.ExceptionMetadata.findFunction(Handler);
      if (!Owner || Owner->CodeRange.Begin == Handler)
        ExceptionEntries.push_back(Handler);
    }
  }
  if (ExceptionEntries.size() != PrimaryCount) {
    llvm::sort(ExceptionEntries);
    ExceptionEntries.erase(
        std::unique(ExceptionEntries.begin(), ExceptionEntries.end()),
        ExceptionEntries.end());
  }
  const auto HasExceptionEntry = [&](va_t Addr) {
    return sorted::contains64(ExceptionEntries.data(), ExceptionEntries.size(),
                              Addr);
  };
  const auto IsEntryCandidate = [&](va_t Addr) {
    return HasExceptionEntry(Addr) || Img.isFunctionEntryCandidateAt(Addr);
  };
  const auto RegistrationPointerRoles =
      coff_loader::getCheckedX86RegistrationPointerRoles(Img);
  const auto ExceptionThunks = Img.ExceptionMetadata.registrationScopeThunks(
      RegistrationPointerRoles ? &RegistrationPointerRoles->OutOfLineCallbacks
                               : nullptr);
  const bool IsX64LinkedCodeAddresses =
      Img.Arch == Arch::X64 && !Img.IsRelocatable &&
      (Img.Format == BinaryFormat::COFF || Img.Format == BinaryFormat::ELF);
  const bool TrackIndependent =
      RegistrationPointerRoles || IsX64LinkedCodeAddresses;
  std::vector<va_t> IndependentEntries;
  if (TrackIndependent)
    IndependentEntries.assign(Entries.begin(), Entries.end());

  // Symbols and unwind starts often arrive in address order. An insertion
  // hint handles consecutive addresses, and the set identifies aliases.
  auto Hint = Entries.end();
  const auto InsertNamedEntry = [&](va_t Addr) {
    const size_t PreviousSize = Entries.size();
    Hint = std::next(Entries.insert(Hint, Addr));
    return Entries.size() != PreviousSize;
  };
  for (const auto &Sym : Img.Symbols) {
    func_detect_detail::checkCancellation(Cancellation);
    if (!Sym.IsFunc || !IsEntryCandidate(Sym.Addr))
      continue;
    // This evidence predates the filtering of names for publication.
    if (TrackIndependent && Sym.Origin != NameOrigin::Synthesized)
      IndependentEntries.push_back(Sym.Addr);
    if (SkipAddrs.count(Sym.Addr) || ExceptionThunks.count(Sym.Addr))
      continue;
    if (Sym.Origin == NameOrigin::Synthesized && RegistrationPointerRoles &&
        RegistrationPointerRoles->RuntimeOnlyPointerTargets.count(Sym.Addr))
      continue;
    // Structural admission already checked the executable owner.
    if (InsertNamedEntry(Sym.Addr))
      Results.emplace_back(Sym.Addr, Img.functionListName(Sym.Addr, Sym.Name));
  }

  // Unwind entries already have an immutable sorted index. Only the
  // original entry, exports and stated symbols need storage here.
  if (!llvm::is_sorted(IndependentEntries))
    llvm::sort(IndependentEntries);
  const auto IsIndependent = [&](va_t Addr) {
    return TrackIndependent &&
           (HasExceptionEntry(Addr) ||
            sorted::contains64(IndependentEntries.data(),
                               IndependentEntries.size(), Addr));
  };

  Hint = Entries.begin();
  for (va_t Addr : ExceptionEntries) {
    func_detect_detail::checkCancellation(Cancellation);
    if (!SkipAddrs.count(Addr) && InsertNamedEntry(Addr))
      Results.emplace_back(Addr, Img.getFunctionNameAt(Addr));
  }

  // A linked Mach-O nlist symbol has no size field, but adjacent function
  // symbols still delimit the compiler-emitted body between them.  Full-width
  // rebases for GNU local-label tables point into that interval; treating each
  // label as a standalone function candidate makes the interval end at its
  // first case and prevents the owning CFG from recovering the table.  Keep an
  // exact function-symbol target, but leave strict interior rebases to the
  // owning function.  Stripped images and the unbounded final symbol retain
  // the conservative relocation-candidate behavior below.
  std::vector<va_t> MachOFunctionStarts;
  if (Img.Format == BinaryFormat::MachO && !Img.IsRelocatable) {
    for (const Symbol &Sym : Img.Symbols)
      if (Sym.IsFunc && Img.isFunctionEntryCandidateAt(Sym.Addr))
        MachOFunctionStarts.push_back(
            normalizeCodeAddress(Sym.Addr, Img.Arch, Img.Mode));
    std::sort(MachOFunctionStarts.begin(), MachOFunctionStarts.end());
    MachOFunctionStarts.erase(
        std::unique(MachOFunctionStarts.begin(), MachOFunctionStarts.end()),
        MachOFunctionStarts.end());
  }
  auto IsMachOLocalLabel = [&](va_t Target) {
    if (MachOFunctionStarts.empty())
      return false;
    const auto Next = std::upper_bound(MachOFunctionStarts.begin(),
                                       MachOFunctionStarts.end(), Target);
    if (Next == MachOFunctionStarts.begin() ||
        Next == MachOFunctionStarts.end())
      return false;
    return *std::prev(Next) < Target && Target < *Next;
  };

  // A full-width relocation from data to executable bytes is structural
  // evidence for a callable candidate even when the target is a tiny leaf
  // with neither unwind metadata nor a conventional prologue.  Do not trust
  // the address here: the bounded decoder and the overlap filters below still
  // decide whether it is a complete function entry.  In particular, a
  // relocation-backed jump-table target inside a known function remains
  // rejected as an interior block rather than being promoted to a function.
  const bool IsX86LinkedCOFF = Img.Arch == Arch::X86 &&
                               Img.Format == BinaryFormat::COFF &&
                               !Img.IsRelocatable;
  std::set<va_t> RelocationCodeTargets;
  // CALL-table targets and ordinary out-of-line callbacks still undergo the
  // relocated-entry decode probe before publication. Keep its existing
  // inconclusive-budget policy for candidates awaiting the pipeline audit.
  std::set<va_t> RelocationCallableCandidates;
  // Targets the code-named label analysis promoted to entries; they verify
  // below for the same reason.
  std::set<va_t> CodeNamedTargets;
  // What code names, as (naming address, code named): decided below, once the
  // entries that bound each naming function are known.
  std::vector<std::pair<va_t, va_t>> CodeNamedByCode;
  const uint32_t PointerSize = Img.getPointerSize();
  std::set<va_t> ARMUnwindCandidates;
  // A MOV32T can also name an epilogue, a catch continuation or a local
  // label. Admit a tagged leaf callback only when its own code proves a
  // transfer through a separate data slot. Keep the normal extent checks.
  if (hasThumbAddressPairs(Img))
    for (const auto &[Place, Half] : Img.InstructionPageAddressFragments) {
      func_detect_detail::checkCancellation(Cancellation);
      const va_t Target = clearThumbBit(Half.TargetVA);
      if (!(Half.TargetVA & 1) ||
          !func_detect_detail::isThumbWordTailCall(Img, Target) ||
          !Img.hasExecutableCodeOwnerAt(Place) ||
          !Img.relocatedTargetBelongsToOwner(Half.TargetVA,
                                             Half.TargetOwnerVA) ||
          !Img.isFunctionEntryCandidateAt(Target) ||
          Img.ExceptionMetadata.findFunction(Target))
        continue;
      RelocationCodeTargets.insert(Target);
      Entries.insert(Target);
    }
  std::vector<std::pair<va_t, va_t>> CodeImmediates, FrameUses;
  if (IsX86LinkedCOFF && Img.Entry != 0 && !RelocationsOnly)
    func_detect_detail::scanCodeAddressImmediatesX86(Img, Dec, CodeImmediates,
                                                     FrameUses, Cancellation);
  // Keep all relocation facts. A local GOT page used to form a call
  // address is not itself evidence for a function at the page boundary.
  const auto MIPSPages =
      func_detect_detail::adjustedMIPSGOTPages(Img, Dec, Cancellation);
  if (PointerSize != 0)
    for (va_t Slot : Img.CodePtrRelocSlots) {
      func_detect_detail::checkCancellation(Cancellation);
      if (MIPSPages.count(Slot))
        continue;
      const uint8_t *Bytes = Img.readVA(Slot, PointerSize);
      if (!Bytes)
        continue;
      const va_t Raw =
          readPtr(Bytes, Img.is64Bit(), archLittleEndian(Img.Arch));
      const va_t Target = normalizeCodeAddress(Raw, Img.Arch, Img.Mode);
      if (RegistrationPointerRoles)
        if (const auto Source = RegistrationPointerRoles->Sources.find(Slot);
            Source != RegistrationPointerRoles->Sources.end() &&
            Source->second == Target)
          continue;
      // Linked x64 records only the target of an ordinary slot. The first
      // such slot already admitted it. A jump table never enters this set.
      if (IsX64LinkedCodeAddresses && RelocationCodeTargets.contains(Target))
        continue;
      if (Img.DataInCode.count(Target) || !IsEntryCandidate(Target) ||
          IsMachOLocalLabel(Target))
        continue;
      if (IsX86LinkedCOFF) {
        RelocationCodeTargets.insert(Target);
        if (Img.CallDispatchRelocSlots.count(Slot)) {
          Entries.insert(Target);
          RelocationCallableCandidates.insert(Target);
          continue;
        }
        if (auto Uses = Img.JumpDispatchTableSources.find(Slot);
            Uses != Img.JumpDispatchTableSources.end()) {
          for (va_t Source : Uses->second)
            CodeNamedByCode.emplace_back(Source, Target);
          continue;
        }
        if (Img.hasExecutableCodeOwnerAt(Slot)) {
          CodeNamedByCode.emplace_back(Slot, Target);
          continue;
        }
        // An out-of-line callback without a proved JMP reader cannot become
        // a label of whichever function happens to precede its data section.
        Entries.insert(Target);
        RelocationCallableCandidates.insert(Target);
        continue;
      }
      // The table of a jump names places in the function it is in.
      if (Img.JumpDispatchTableSources.count(Slot))
        continue;
      // Consecutive AArch32 routines can share one unwind recipe. A
      // relocated function pointer in data can still name a separate
      // routine inside the range. Require a matching local instruction
      // mode and a callable decode, as well as the ordinary ownership checks.
      if (Img.Arch == Arch::ARM && Img.isELF() && !Img.IsRelocatable &&
          !Img.isCodeAddress(Slot) && !Img.DataPtrRelocSlots.count(Slot)) {
        const auto Mode = Img.instructionModeAt(Target);
        const auto *EH = Img.ExceptionMetadata.findFunction(Target);
        if (EH && EH->ARMEHABI && EH->CodeRange.Begin != Target && Mode &&
            serializeCodePointer(Target, Img.Arch, *Mode) == Raw)
          ARMUnwindCandidates.insert(Target);
      }
      Entries.insert(Target);
      RelocationCodeTargets.insert(Target);
    }

  // A table among the code names its dispatcher's cases.  What names them is
  // the instruction reading the table, whose operand the loader records as
  // naming data, rather than the table's own slots: an entry between the
  // cases and the table (a prologue match in dead code before it) does not
  // bound the dispatcher.  A table no instruction is known to read keeps its
  // slots as the namers.
  if (IsX86LinkedCOFF && PointerSize != 0 && !CodeNamedByCode.empty()) {
    auto runOf = [&](va_t Addr) -> std::optional<va_t> {
      auto It = Img.DataInCode.upper_bound(Addr);
      if (It == Img.DataInCode.begin())
        return std::nullopt;
      const va_t Start = *std::prev(It);
      va_t End = Start;
      while (End <= Addr && (Img.CodePtrRelocSlots.count(End) ||
                             Img.DataPtrRelocSlots.count(End)))
        End += PointerSize;
      if (Addr >= End)
        return std::nullopt;
      return Start;
    };
    std::map<va_t, std::vector<va_t>> Readers;
    for (const auto &[Field, Named] : Img.DataAddressRelocOperands)
      if (Img.hasExecutableCodeOwnerAt(Field))
        if (const auto Run = runOf(Named.TargetVA))
          Readers[*Run].push_back(Field);
    if (!Readers.empty()) {
      std::vector<std::pair<va_t, va_t>> ByReader;
      ByReader.reserve(CodeNamedByCode.size());
      for (const auto &[Slot, Target] : CodeNamedByCode) {
        func_detect_detail::checkCancellation(Cancellation);
        const auto Run = runOf(Slot);
        const auto It = Run ? Readers.find(*Run) : Readers.end();
        if (It == Readers.end()) {
          ByReader.emplace_back(Slot, Target);
          continue;
        }
        for (va_t Reader : It->second)
          ByReader.emplace_back(Reader, Target);
      }
      CodeNamedByCode = std::move(ByReader);
    }
  }

  std::set<va_t> DirectCallTargets;
  // Raw-image prologues and addressed x64 IBT markers supply entry evidence
  // independently of a return inside the bounded candidate probe.
  std::set<va_t> CodePointerTargets;
  // AArch64 entry markers after the end of a function, which begin only
  // functions, supply that evidence the same way.
  std::set<va_t> MarkedEntries;
  // The entries other evidence found before the prologue scan adds its own.
  std::vector<va_t> EvidencedX86Entries;
  std::optional<libc::NoReturnTargetIndex> NoReturnNames;
  const libc::NoReturnTargetIndex *Names = nullptr;
  std::set<va_t> Preverified;
  if (hasEntryPoint(Img) && !RelocationsOnly) {
    Names = &NoReturnNames.emplace(
        libc::NoReturnTargetIndex::QueryScope::AllFunctions, Img);
    std::optional<func_detect_detail::AArch64EntryProofs> Proofs;
    if (Img.Arch == Arch::AArch64) {
      Proofs.emplace(Img, *Names);
      // A marker can only add an entry or relax its bounded decode below.
      // For a linked Mach-O's already listed function symbol, neither can
      // change the result once its ordinary decode succeeds. In particular,
      // there is no reason to lift preceding calls to prove the marker.
      if (Img.Format == BinaryFormat::MachO && !Img.IsRelocatable) {
        std::vector<uint8_t> Verified(MachOFunctionStarts.size());
        parallelForEach(Verified.size(), [&](auto Claim, size_t Count) {
          Decoder LocalDec;
          if (!LocalDec.init(Img))
            return;
          LocalDec.setDetail(false);
          std::vector<LowOp> LocalOps;
          for (size_t I = Claim(); I < Count; I = Claim()) {
            func_detect_detail::checkCancellation(Cancellation);
            const va_t Addr = MachOFunctionStarts[I];
            const uint8_t *Bytes = Img.readVA(Addr, 4);
            if (!Bytes ||
                !isFunctionEntryMarkerWordAArch64(readLE<uint32_t>(Bytes)) ||
                !Entries.count(Addr))
              continue;
            Verified[I] = HasExceptionEntry(Addr) ||
                          Img.VerifiedFunctionEntries.count(Addr) ||
                          verifyFunctionDecode(Img, LocalDec, LocalOps, Addr,
                                               false, false, Names);
          }
        });
        for (size_t I = 0; I < Verified.size(); ++I)
          if (Verified[I])
            Proofs->Accepted.insert(MachOFunctionStarts[I]);
      }
    }
    scanCallTargets(Img, Dec, DirectCallTargets, CodeNamedByCode,
                    Proofs ? &*Proofs : nullptr);
    std::erase_if(DirectCallTargets, [&](va_t Addr) {
      return !IsEntryCandidate(Addr) ||
             (Proofs && (Proofs->alreadyKnown(Addr) ||
                         (!MarkedAArch64Entries.contains(Addr) &&
                          runsIntoAArch64(Img, Dec, Addr, Proofs->Callees))));
    });
    if (Proofs)
      Preverified = std::move(Proofs->Accepted);
    MarkedEntries = MarkedAArch64Entries;
    auto NextEntry = Entries.begin();
    for (va_t Target : DirectCallTargets)
      NextEntry = std::next(Entries.insert(NextEntry, Target));
    if (isRISCV(Img.Arch) && !CodeNamedByCode.empty())
      func_detect_detail::recoverRISCVCallEntries(
          Img, Dec, CodeNamedByCode, Entries, DirectCallTargets, Cancellation);
    // A binary file has no symbols, unwind tables or relocations to name
    // the functions its code only takes the address of.  A target starts
    // with a prologue, so its decode below need only not fail: a function
    // such as main runs far past the verifier's window before it returns.
    if (Img.Format == BinaryFormat::Raw && Img.Arch == Arch::X64) {
      func_detect_detail::scanCodePointersX64(Img, Dec, CodePointerTargets,
                                              Cancellation);
      Entries.insert(CodePointerTargets.begin(), CodePointerTargets.end());
    }
    if (Img.Arch == Arch::ARM) {
      // One .ARM.exidx CANTUNWIND entry can cover several stripped
      // routines. A direct call to the start of a separately reached
      // instruction stream can name one of them. Still require a callable
      // exit below and respect the extent of any sized function symbol.
      if (Img.isELF() && !Img.IsRelocatable && Img.ARMReachabilityConstrained)
        for (const auto &Region : Img.ARMReachableCodeRegions) {
          if (!DirectCallTargets.contains(Region.Start))
            continue;
          const auto *EH = Img.ExceptionMetadata.findFunction(Region.Start);
          if (EH && EH->Encoding == ExceptionEncoding::ARMEHABICantUnwind &&
              EH->ParseStatus == ExceptionParseStatus::Complete &&
              EH->CodeRange.Begin != Region.Start)
            ARMUnwindCandidates.insert(Region.Start);
        }
      // A processor with one instruction state decodes every byte of its
      // code one way, so the scan above read every direct call there is.
      // Consecutive routines share an unwind recipe, and a linker merges
      // their index rows: a call to an address inside a row names a routine
      // of its own. The bounded decode below still requires a callable exit.
      if (Img.isELF() && !Img.IsRelocatable &&
          Img.ARMRequiredMode != InstructionMode::Default)
        for (va_t Target : DirectCallTargets) {
          const auto *EH = Img.ExceptionMetadata.findFunction(Target);
          if (EH && EH->ARMEHABI &&
              EH->ParseStatus == ExceptionParseStatus::Complete &&
              EH->CodeRange.Begin != Target)
            ARMUnwindCandidates.insert(Target);
        }
      Entries.insert(Img.ARMVeneerTargets.begin(), Img.ARMVeneerTargets.end());
      for (va_t Start : Img.ARMVeneerTargets) {
        if (Img.isELF() && Img.ExceptionMetadata.findFunction(Start))
          ARMUnwindCandidates.insert(Start);
      }
      // A call that is the last thing a routine does is compiled into a
      // jump, which names its target as a call does. In code of one
      // instruction state the scan reads every such jump; the ones that
      // leave their routine are told from its own branches by the starts
      // already known. The bounded decode below still judges each target.
      if (Img.isELF() && !Img.IsRelocatable &&
          Img.ARMRequiredMode != InstructionMode::Default) {
        std::set<va_t> Jumped;
        func_detect_detail::findARMTailJumpTargets(Img, Dec, Entries, Jumped,
                                                   Cancellation);
        std::erase_if(Jumped,
                      [&](va_t Addr) { return !IsEntryCandidate(Addr); });
        for (va_t Target : Jumped) {
          const auto *EH = Img.ExceptionMetadata.findFunction(Target);
          if (EH && EH->ARMEHABI &&
              EH->ParseStatus == ExceptionParseStatus::Complete &&
              EH->CodeRange.Begin != Target)
            ARMUnwindCandidates.insert(Target);
        }
        Entries.insert(Jumped.begin(), Jumped.end());
      }
    }
    if (IsX86LinkedCOFF) {
      EvidencedX86Entries.assign(Entries.begin(), Entries.end());
      scanX86UnsymbolizedEntries(Img, Dec, Entries);
    }
  }

  // Reject structurally ineligible roots before they can delimit another
  // function's body. Every evidence source uses the image's same policy.
  // A Go image's pclntab records every function of its Go code once its text
  // base is proven (GoModuleInfo::FrameArguments), so code inside one begins
  // none: `runtime.suspendG`'s jump table holds case labels that a scan for
  // code pointers finds.
  const auto InsideGoFunction = [&](va_t Addr) {
    return goInsideRecordedFunction(Img, Addr);
  };
  // ARM64 and linked x64 PE/ELF reach this point with structurally admitted
  // entries from every source. Raw x64 also scans for code pointers. A Go
  // image still needs the additional function ownership check.
  if ((Img.Arch != Arch::AArch64 && !IsX64LinkedCodeAddresses) ||
      Img.ExceptionMetadata.GoModule)
    std::erase_if(Entries, [&](va_t Addr) {
      return !IsEntryCandidate(Addr) || InsideGoFunction(Addr);
    });
  // The named sources submitted to Results already passed structural
  // admission on this image. The Go ownership rule also applies to them.
  llvm::erase_if(Results,
                 [&](const auto &R) { return InsideGoFunction(R.first); });

  if (RegistrationPointerRoles)
    for (va_t Target : RegistrationPointerRoles->RuntimeOnlyPointerTargets)
      if (!IsIndependent(Target) && !DirectCallTargets.count(Target))
        Entries.erase(Target);

  for (va_t Thunk : ExceptionThunks)
    Entries.erase(Thunk);

  // A prologue match that a function with other evidence reaches as its own
  // code is that function's body, and so is a start the loader only guessed
  // from the padding before it: an int3 byte inside an instruction (a
  // `jne` whose displacement is 0xcc) reads as padding too.  Drop both
  // before the entries bound the functions that name their own labels below.
  if (IsX86LinkedCOFF && Img.Entry != 0) {
    std::set<va_t> Stated{Img.Entry};
    for (const auto &Exp : Img.Exports)
      Stated.insert(Exp.Addr);
    for (const auto &Sym : Img.Symbols)
      if (Sym.IsFunc && !Sym.IsBoundaryGuess)
        Stated.insert(Sym.Addr);
    std::set<va_t> Guessed;
    for (const auto &Sym : Img.Symbols)
      if (Sym.IsFunc && Sym.IsBoundaryGuess && Entries.count(Sym.Addr) &&
          !Stated.count(Sym.Addr) && !HasExceptionEntry(Sym.Addr) &&
          !DirectCallTargets.count(Sym.Addr) &&
          !RelocationCodeTargets.count(Sym.Addr))
        Guessed.insert(Sym.Addr);
    llvm::erase_if(EvidencedX86Entries, [&](va_t Entry) {
      return !Entries.count(Entry) || Guessed.count(Entry);
    });
    const std::set<va_t> Interior = rejectX86InteriorEntries(
        Img, Dec, EvidencedX86Entries, Guessed, CodeNamedByCode, Names);
    if (!Interior.empty())
      llvm::erase_if(Results, [&](const std::pair<va_t, std::string> &R) {
        return Interior.count(R.first) != 0;
      });
  }

  std::set<va_t> X64BoundaryGuesses;
  if (IsX64LinkedCodeAddresses) {
    // Keep the original guesses for verification of callable exits.
    X64BoundaryGuesses = PaddingGuessStarts;
    std::erase_if(X64BoundaryGuesses, [&](va_t Addr) {
      return IsIndependent(Addr) || DirectCallTargets.count(Addr) ||
             RelocationCodeTargets.count(Addr);
    });
  }

  // Code that other code names is a function of its own, except inside the
  // function naming it, where it is that function's label: a pointer table
  // among the code names its dispatcher's cases, which the jump-table
  // resolver reads, and a relocated immediate (`mov [obj+off], offset cb`, a
  // callback stored into an object; `push offset filter`, a handler) names a
  // function the code only takes the address of.  The bounded decoder below
  // still decides whether a target is an entry.
  if ((IsX86LinkedCOFF || IsX64LinkedCodeAddresses) && Img.Entry != 0) {
    const size_t TableNames = IsX86LinkedCOFF ? CodeNamedByCode.size() : 0;
    CodeNamedByCode.insert(CodeNamedByCode.end(), CodeImmediates.begin(),
                           CodeImmediates.end());
    // A padding/data guess cannot end the namer's body and turn its own
    // address-taken label into independently evidenced callable code.
    std::vector<va_t> Starts;
    Starts.reserve(Entries.size());
    for (va_t Entry : Entries)
      if (!X64BoundaryGuesses.count(Entry))
        Starts.push_back(Entry);
    // A catch can return the address of a separate entry back in the
    // parent. Omitting the runtime callback from the ordinary functions
    // must not make that reference look like a jump to its own label.
    if (RegistrationPointerRoles &&
        !RegistrationPointerRoles->OutOfLineCallbacks.empty()) {
      for (va_t Callback : RegistrationPointerRoles->OutOfLineCallbacks)
        if (!Entries.count(Callback))
          Starts.push_back(Callback);
      llvm::sort(Starts);
    }
    // The function an address lies in: the entry before it, and the next.
    auto functionOf = [&](va_t Addr) -> std::optional<std::pair<va_t, va_t>> {
      const auto Next = std::upper_bound(Starts.begin(), Starts.end(), Addr);
      if (Next == Starts.begin())
        return std::nullopt;
      return std::make_pair(*std::prev(Next),
                            Next == Starts.end() ? InvalidVA : *Next);
    };
    auto NamesOwnLabel = [&](va_t Namer, va_t Target) {
      const auto Function = functionOf(Namer);
      return Function && Function->first < Target && Target < Function->second;
    };
    // Code whose address an instruction pushes or stores is a label only
    // where its function's code reaches it.  Code past the function's own
    // returns, which nothing in it reaches (a constructor pushed for an
    // array iterator, a callback for atexit), is a function the code takes
    // the address of.  A function with an indirect jump the walk cannot
    // follow may reach any label, as a computed goto does, and an address
    // loaded into a register, such as a catch block's continuation, keeps
    // the label it names.
    std::map<va_t, std::vector<va_t>> FunctionCases;
    for (size_t I = 0; I < TableNames; ++I)
      if (const auto Function = functionOf(CodeNamedByCode[I].first);
          Function &&
          NamesOwnLabel(CodeNamedByCode[I].first, CodeNamedByCode[I].second))
        FunctionCases[Function->first].push_back(CodeNamedByCode[I].second);
    std::map<va_t, std::optional<std::set<va_t>>> Reached;
    auto Reaches = [&](va_t Namer, va_t Target) {
      const auto Function = functionOf(Namer);
      auto [It, Inserted] = Reached.try_emplace(Function->first);
      if (Inserted) {
        const auto Cases = FunctionCases.find(Function->first);
        bool Computed = false;
        std::set<va_t> Code = x86OwnCodeReached(
            Img, Dec, Function->first, Function->second,
            Cases == FunctionCases.end() ? llvm::ArrayRef<va_t>()
                                         : llvm::ArrayRef<va_t>(Cases->second),
            Computed, Names);
        if (!Computed)
          It->second = std::move(Code);
      }
      return !It->second || It->second->count(Target) != 0;
    };
    std::set<va_t> Labels;
    for (size_t I = 0; I < CodeNamedByCode.size(); ++I) {
      func_detect_detail::checkCancellation(Cancellation);
      const auto &[Namer, Target] = CodeNamedByCode[I];
      if (!NamesOwnLabel(Namer, Target))
        continue;
      // The next known entry can lie beyond one or more stackless leaves.
      // Require the referring instruction to be live and keep any address
      // its own function might branch to, including through a computed jump.
      if (IsX64LinkedCodeAddresses) {
        if (func_detect_detail::passesX64CodeAddress(
                Img, Dec, functionOf(Namer)->first, Namer, Target,
                DirectCallTargets, Cancellation) &&
            Reaches(Namer, Namer) && !Reaches(Namer, Target))
          continue;
        Labels.insert(Target);
      } else if (I < TableNames ||
                 !func_detect_detail::isX86EscapingCodeImmediate(Img, Namer) ||
                 Reaches(Namer, Target))
        Labels.insert(Target);
    }
    const auto CanNameEntry = [&](va_t Target) {
      // An instruction starts with its opcode, never with a relocated field.
      return !Labels.count(Target) && !ExceptionThunks.count(Target) &&
             !Img.CodePtrRelocSlots.count(Target) &&
             !Img.DataPtrRelocSlots.count(Target) &&
             !Img.CodeAddressRelocOperands.count(Target) &&
             !Img.DataAddressRelocOperands.count(Target) &&
             !Img.DataInCode.count(Target) &&
             Img.isFunctionEntryCandidateAt(Target) &&
             (!RegistrationPointerRoles ||
              !RegistrationPointerRoles->RuntimeOnlyPointerTargets.count(
                  Target));
    };
    for (const auto &Named : CodeNamedByCode) {
      func_detect_detail::checkCancellation(Cancellation);
      const va_t Target = Named.second;
      if ((!IsX64LinkedCodeAddresses && Entries.count(Target)) ||
          !CanNameEntry(Target))
        continue;
      CodeNamedTargets.insert(Target);
      // A reference from outside the owner to an ENDBR64 marks an indirect
      // entry even when hand-written assembly has no unwind row or ordinary
      // prologue. Keep a long body for the formal audit; definite decode and
      // ownership failures still reject it. ENDBR32 is not an x64 marker.
      if (IsX64LinkedCodeAddresses)
        if (const uint8_t *Bytes = Img.readVA(Target, 4);
            Bytes && Bytes[3] == 0xfa &&
            x86BranchTargetMarkerLength(Bytes, 4) == 4)
          CodePointerTargets.insert(Target);
    }
    Entries.insert(CodeNamedTargets.begin(), CodeNamedTargets.end());

    // An address-taken callback can precede every direct call target. In
    // that case the first interior sweep had no owner for its stack loads.
    // Only a live instruction in a separate, independently evidenced caller
    // can supply one. Unknown control flow cannot establish liveness.
    const auto Evidenced = [&](va_t Addr) {
      return std::binary_search(EvidencedX86Entries.begin(),
                                EvidencedX86Entries.end(), Addr);
    };
    const auto WeakLoad = [&](va_t Addr) {
      return UnsymbolizedX86Entries.count(Addr) && !Evidenced(Addr) &&
             func_detect_detail::isX86StackReload(Img, Addr);
    };
    std::set<va_t> CallbackFrames;
    for (const auto &[Namer, Target] : FrameUses) {
      func_detect_detail::checkCancellation(Cancellation);
      // Avoid a caller walk unless there is actually a weak load to check
      // before the next boundary.
      const auto At = Entries.find(Target);
      if (At == Entries.end() || std::next(At) == Entries.end() ||
          !WeakLoad(*std::next(At)) || !UnsymbolizedX86Entries.count(Target) ||
          Evidenced(Target) || !CanNameEntry(Target))
        continue;
      const auto Caller = functionOf(Namer);
      if (Caller && Evidenced(Caller->first) && !NamesOwnLabel(Namer, Target) &&
          Reaches(Namer, Namer) && Reached.at(Caller->first))
        CallbackFrames.insert(Target);
    }
    if (!CallbackFrames.empty()) {
      // Preserve every named address, even when the naming instruction
      // does not by itself prove that the address starts a function.
      std::set<va_t> Named;
      for (const auto &Reference : CodeNamedByCode) {
        func_detect_detail::checkCancellation(Cancellation);
        Named.insert(Reference.second);
      }
      std::vector<va_t> Bounds;
      Bounds.reserve(Entries.size());
      bool InCallback = false;
      for (va_t Entry : Entries) {
        func_detect_detail::checkCancellation(Cancellation);
        if (InCallback && !Named.count(Entry) && WeakLoad(Entry))
          continue;
        Bounds.push_back(Entry);
        InCallback = CallbackFrames.count(Entry) != 0;
      }
      const auto Interior =
          rejectX86InteriorEntries(Img, Dec, Bounds, {}, {}, Names);
      if (!Interior.empty())
        llvm::erase_if(Results, [&](const auto &R) {
          return Interior.count(R.first) != 0;
        });
    }
  }

  auto IsCoveredMachODirectCallTarget = [&](va_t Addr) {
    return Img.Format == BinaryFormat::MachO &&
           DirectCallTargets.count(Addr) != 0;
  };
  // A switch extent is inferred from local paths. Its interior
  // prologues alone have already been excluded from the marker scan.
  // An independent BL to one still needs ordinary decode verification.
  const auto IsCalledSwitchEntry = [&](va_t Addr) {
    const auto *Kernel = Img.AArch64LinuxKernel.get();
    return Kernel && Img.BytePatchRanges.empty() &&
           llvm::binary_search(Kernel->EmbeddedSwitchMarkers, Addr) &&
           DirectCallTargets.contains(Addr);
  };
  auto IsCoveredImportCallTarget = [&](va_t Addr) {
    // One linker-generated unwind row can cover the whole PLT. A direct
    // call to an exact import veneer still names a distinct callable entry;
    // the coarse stub range alone is not enough to establish that identity.
    return DirectCallTargets.count(Addr) != 0 && Img.isImportStubAt(Addr) &&
           Img.findImportStubAt(Addr) != nullptr;
  };
  // A veneer the dynamic linker writes itself, as SPARC's PLT entries and
  // PPC32's BSS-PLT ones are, binds no slot and holds no code of the image:
  // its callers call the import, and it is no function.
  auto IsLoaderWrittenVeneer = [&](va_t Addr) {
    if (!Img.isImportStubAt(Addr))
      return false;
    const Import *Bound = Img.findImportStubAt(Addr);
    return Bound && Bound->IATAddr == 0;
  };
  auto IsX86LinkedCallOrRelocTarget = [&](va_t Addr) {
    return IsX86LinkedCOFF && (DirectCallTargets.count(Addr) != 0 ||
                               RelocationCodeTargets.count(Addr) != 0);
  };

  // Both sequences can be joined in address order. Keep the named results
  // in their existing order for candidate verification.
  std::vector<va_t> Listed;
  Listed.reserve(Results.size());
  for (const auto &[Addr, Name] : Results)
    Listed.push_back(Addr);
  // The embedded kernel table contributes a long ordered run, often
  // between the image entry and independently discovered addresses.
  const auto SortAddresses = [&](auto &Addresses) {
    if (Img.AArch64LinuxKernel)
      stableSortMetadata(Addresses);
    else
      llvm::sort(Addresses);
  };
  SortAddresses(Listed);
  auto NextListed = Listed.begin();
  for (va_t Addr : Entries) {
    func_detect_detail::checkCancellation(Cancellation);
    if (ExceptionThunks.count(Addr))
      continue;
    while (NextListed != Listed.end() && *NextListed < Addr)
      ++NextListed;
    if (NextListed == Listed.end() || *NextListed != Addr)
      Results.push_back(
          {Addr, (kAutoFuncPrefix + llvm::utohexstr(Addr)).str()});
  }

  if (hasEntryPoint(Img) || RelocationsOnly) {
    std::vector<va_t> Trusted{Img.Entry};
    // Corroborated kernel definitions are starts even without a known
    // size. Keep them distinct from scan hits and from the mutable set
    // of entries that actually passed bounded semantic verification.
    if (Img.AArch64LinuxKernel && Img.BytePatchRanges.empty()) {
      const auto &Starts = Img.AArch64LinuxKernel->EmbeddedFunctionStarts;
      Trusted.insert(Trusted.end(), Starts.begin(), Starts.end());
    }
    // PE exports are untyped: executable-section data can legally appear in
    // the export directory alongside functions.  A COFF export is therefore
    // trusted only when unwind/function-symbol metadata below also identifies
    // it as code; otherwise it must pass the same decode validation as a scan
    // hit. ELF and Mach-O exports can also name data in a coarse RX mapping, so
    // only an exact format-aware code owner is authoritative there.
    if (Img.Format != BinaryFormat::COFF)
      for (const auto &Exp : Img.Exports)
        if (Img.getSectionFor(Exp.Addr) && Img.isCodeAddress(Exp.Addr))
          Trusted.push_back(Exp.Addr);
    std::vector<va_t> ExplicitFunctionStarts;
    const bool ClassicMIPS = mips::hasClassicProcedureMode(Img);
    const bool RawM68K =
        Img.Format == BinaryFormat::Raw && Img.Arch == Arch::M68K;
    for (const auto &Sym : Img.Symbols) {
      if (!Sym.IsFunc)
        continue;
      ExplicitFunctionStarts.push_back(
          normalizeCodeAddress(Sym.Addr, Img.Arch, Img.Mode));
      // Classic MIPS procedures and raw M68K entries (explicit addresses
      // and assigned vectors) can name a function without stating its size.
      // Keep them for the full pipeline audit even if a bounded trial
      // decode misses the exit. Guesses still need the normal decode proof.
      const bool StatedEntry =
          (ClassicMIPS || RawM68K) && !Sym.IsBoundaryGuess && !Sym.IsSection;
      if (Sym.Size > 0 || StatedEntry)
        Trusted.push_back(Sym.Addr);
    }
    SortAddresses(Trusted);
    SortAddresses(ExplicitFunctionStarts);

    const auto &Known = Img.KnownCodeRanges;
    auto InsideKnownButNotStart = [&](va_t A) -> bool {
      auto It = std::upper_bound(Known.begin(), Known.end(),
                                 std::make_pair(A, va_t(~va_t(0))));
      if (It == Known.begin())
        return false;
      --It;
      return A > It->first && A < It->second;
    };

    // Per-candidate keep decision.  A trusted entry (image entry, typed export,
    // sized function symbol) is kept without decoding; an ordinary scan hit
    // inside a known code range but not at its start is dropped.  Mach-O
    // direct-call targets are instead verified: compact-unwind ranges can
    // cover unsymbolized leaf callees on every supported architecture.
    // Linked x86 PE call and reloc targets are verified the same way: a VC6
    // .text KnownCodeRange (or a coarse unwind span) is not one function.
    // Untyped COFF exports are always verified because they can be either
    // callable aliases or data.  Only the remaining candidates need the
    // The trial decode dominates only when the scan produced many untrusted
    // candidates; each check is independent and reads only the immutable image,
    // so spread that subset across worker threads with per-thread decoders. A
    // symbol-rich binary (almost everything trusted) leaves NeedVerify small
    // and stays single-threaded, avoiding pointless thread-spawn overhead.
    const size_t N = Results.size();
    std::vector<char> Keep(N, 0);
    std::vector<size_t> NeedVerify;
    for (size_t I = 0; I < N; ++I) {
      func_detect_detail::checkCancellation(Cancellation);
      va_t Addr = Results[I].first;
      if (IsLoaderWrittenVeneer(Addr))
        continue;
      if ((RelocationsOnly && !RelocationCodeTargets.count(Addr)) ||
          Img.VerifiedFunctionEntries.count(
              normalizeCodeAddress(Addr, Img.Arch, Img.Mode)) ||
          HasExceptionEntry(Addr) ||
          sorted::contains64(Trusted.data(), Trusted.size(), Addr) ||
          UnsymbolizedX86Entries.count(Addr) ||
          (!RelocationsOnly && IsX86LinkedCallOrRelocTarget(Addr) &&
           !RelocationCallableCandidates.count(Addr) &&
           !CodeNamedTargets.count(Addr)))
        Keep[I] = 1;
      else if ((RelocationsOnly && IsX86LinkedCallOrRelocTarget(Addr)) ||
               RelocationCallableCandidates.count(Addr) ||
               UntypedCOFFExports.count(Addr) ||
               ARMUnwindCandidates.count(Addr) ||
               IsCoveredMachODirectCallTarget(Addr) ||
               IsCalledSwitchEntry(Addr) || IsCoveredImportCallTarget(Addr) ||
               sorted::contains64(
                   ExplicitFunctionStarts.data(), ExplicitFunctionStarts.size(),
                   normalizeCodeAddress(Addr, Img.Arch, Img.Mode)) ||
               !InsideKnownButNotStart(Addr)) {
        if (RelocationsOnly)
          Keep[I] = 1;
        else
          NeedVerify.push_back(I);
      }
    }

    // A padding scan takes any `int3` byte for padding, even one inside an
    // instruction: `movss xmm0, [rip+X]` can hold one in its displacement. The
    // byte after such a byte starts no function when the straight-line
    // decode of the entry before it, which other evidence names, runs across
    // it within the probe that verifies an entry (kMaxVerifyInsns). Nothing
    // before those instructions decodes them differently, so a computed jump
    // later in that entry, which keeps rejectX86InteriorEntries from ruling
    // on its code, does not stand in the way.
    std::vector<va_t> EvidencedStarts;
    if (!X64BoundaryGuesses.empty())
      for (va_t Start : ExplicitFunctionStarts)
        if (!X64BoundaryGuesses.count(Start))
          EvidencedStarts.push_back(Start);
    auto InsideEvidencedInstruction = [&](Decoder &Probe, va_t A) {
      const auto Next =
          std::lower_bound(EvidencedStarts.begin(), EvidencedStarts.end(), A);
      if (Next == EvidencedStarts.begin())
        return false;
      va_t Cur = *std::prev(Next);
      // Even a full probe of maximum-length x86 instructions cannot
      // straddle a candidate this far from its evidenced predecessor.
      if (A - Cur >= limits::kMaxVerifyInsns * x86::kMaxInstructionLen)
        return false;
      const Segment *Seg = Img.getSegmentFor(Cur);
      if (!Seg || !Seg->contains(A))
        return false;
      for (int Step = 0; Step < limits::kMaxVerifyInsns && Cur < A; ++Step) {
        const size_t Off = static_cast<size_t>(Cur - Seg->VA);
        if (Off >= Seg->Data.size())
          return false;
        DecodedInsn DI;
        const int Size = Probe.decodeOneLight(Seg->Data.data() + Off,
                                              Seg->Data.size() - Off, Cur, DI);
        if (Size <= 0 || !DI.Raw)
          return false;
        if (A - Cur < static_cast<va_t>(Size))
          return true;
        if (Probe.isFunctionTerminator(DI))
          return false;
        Cur += static_cast<va_t>(Size);
      }
      return false;
    };
    // The trial decode dominates only when the scan produced many untrusted
    // candidates; each check is independent and reads only the immutable image,
    // so spread that subset across worker threads with per-thread decoders.  A
    // symbol-rich binary (almost everything trusted) leaves NeedVerify small
    // and stays single-threaded, avoiding pointless thread-spawn overhead.
    auto verifyIdx = [&](Decoder &LocalDec, std::vector<LowOp> &Ops, size_t I) {
      const va_t Addr = Results[I].first;
      // A code address alone needs a callable exit. Taking the address of
      // a function already named independently must not make its ordinary
      // decode probe stricter. PE exports alone have no function type.
      const bool ReferenceOnly =
          IsX64LinkedCodeAddresses && CodeNamedTargets.count(Addr) &&
          !CodePointerTargets.count(Addr) &&
          !(Img.Format == BinaryFormat::COFF && IsIndependent(Addr) &&
            !UntypedCOFFExports.count(Addr));
      const bool PaddingOnly =
          X64BoundaryGuesses.count(Addr) != 0 && !CodeNamedTargets.count(Addr);
      Keep[I] = Preverified.contains(Addr) ||
                        (!(PaddingOnly &&
                           InsideEvidencedInstruction(LocalDec, Addr)) &&
                         verifyFunctionDecode(
                             Img, LocalDec, Ops, Addr,
                             UntypedCOFFExports.count(Addr) != 0 ||
                                 UnsymbolizedX86Entries.count(Addr) != 0 ||
                                 IsX86LinkedCallOrRelocTarget(Addr) ||
                                 CodePointerTargets.count(Addr) != 0 ||
                                 MarkedEntries.count(Addr) != 0 ||
                                 (!IsX64LinkedCodeAddresses &&
                                  CodeNamedTargets.count(Addr) != 0),
                             ARMUnwindCandidates.count(Addr) || ReferenceOnly,
                             Names, PaddingOnly))
                    ? 1
                    : 0;
    };
    if (NeedVerify.size() < limits::kMinParallelVerify) {
      // Most targets classify the initial linear probe from the instruction id
      // alone.  ARM PC-writing loads, register lists, and data-processing
      // instructions require operand detail to distinguish a real terminator
      // from (for example) `pop {r4}`. MIPS verifies complete lifted units
      // from their physical bytes and does not need Capstone operand detail.
      const bool PrevDetail = Dec.detailEnabled();
      Dec.setDetail(Img.Arch == Arch::ARM);
      for (size_t I : NeedVerify)
        verifyIdx(Dec, SerialOps, I);
      Dec.setDetail(PrevDetail);
    } else {
      parallelForEach(NeedVerify.size(), [&](auto Claim, size_t Count) {
        Decoder LocalDec;
        if (!LocalDec.init(Img))
          return;
        LocalDec.setDetail(Img.Arch == Arch::ARM);
        std::vector<LowOp> LocalOps;
        for (size_t P; (P = Claim()) < Count;)
          verifyIdx(LocalDec, LocalOps, NeedVerify[P]);
      });
    }

    VerifiedCandidates.reserve(NeedVerify.size());
    for (size_t I : NeedVerify)
      if (Keep[I])
        VerifiedCandidates.push_back(
            normalizeCodeAddress(Results[I].first, Img.Arch, Img.Mode));

    std::vector<std::pair<va_t, std::string>> Kept;
    Kept.reserve(N);
    for (size_t I = 0; I < N; ++I)
      if (Keep[I])
        Kept.push_back(std::move(Results[I]));
    Results = std::move(Kept);

    // A function whose whole body is one direct unconditional jump, after an
    // optional indirect-branch-tracking marker, passes its caller's return
    // address, stack and arguments on untouched, so the jump target is
    // callable on the same evidence.  GCC's frame_dummy (`endbr64; jmp
    // register_tm_clones`) is the usual case: in a stripped image nothing else
    // names the target, and the forwarder would otherwise absorb its body.  A
    // target between the forwarder and the next entry is the forwarder's own
    // code, such as a loop entered at its test, and stays inside it.
    if (!RelocationsOnly && (Img.Arch == Arch::X86 || Img.Arch == Arch::X64)) {
      std::set<va_t> Starts;
      auto NextStart = Starts.begin();
      for (const auto &R : Results)
        NextStart = std::next(Starts.insert(NextStart, R.first));
      const auto UnwindTails = func_detect_detail::checkedUnwindTailTargetsX64(
          Img, Starts, Names, Cancellation);
      const bool PreviousDetail = Dec.detailEnabled();
      // Every target is a new start, so a chain of forwarders ends.
      std::vector<va_t> Forwarders(Starts.begin(), Starts.end());
      while (!Forwarders.empty()) {
        func_detect_detail::checkCancellation(Cancellation);
        std::vector<va_t> Targets;
        for (va_t Forwarder : Forwarders) {
          func_detect_detail::checkCancellation(Cancellation);
          Dec.setDetail(true);
          Dec.resetX86FpuState();
          const auto Tail = UnwindTails.find(Forwarder);
          const bool RestoredFrame = Tail != UnwindTails.end();
          const va_t Target = RestoredFrame
                                  ? Tail->second
                                  : forwardingJumpTarget(Img, Dec, Forwarder);
          if (Target == InvalidVA || Starts.count(Target) ||
              Img.findImportAt(Target) || !Img.hasExecutableCodeOwnerAt(Target))
            continue;
          const auto Next = Starts.upper_bound(Forwarder);
          // A checked adapter has an exact source extent, so a forward target
          // beyond that extent is callable even before the next known entry.
          // An interior of another metadata-owned range is still not an entry.
          if (RestoredFrame ? InsideKnownButNotStart(Target)
                            : Target > Forwarder &&
                                  (Next == Starts.end() || Target < *Next))
            continue;
          if (!verifyFunctionDecode(Img, Dec, SerialOps, Target, false,
                                    RestoredFrame, Names))
            continue;
          Starts.insert(Target);
          Entries.insert(Target);
          VerifiedCandidates.push_back(
              normalizeCodeAddress(Target, Img.Arch, Img.Mode));
          Results.push_back(
              {Target, (kAutoFuncPrefix + llvm::utohexstr(Target)).str()});
          Targets.push_back(Target);
        }
        Forwarders = std::move(Targets);
      }
      Dec.resetX86FpuState();
      Dec.setDetail(PreviousDetail);
    }
  }

  // All sources, including x86 forwarding targets, have contributed. The
  // remaining filters preserve order and publication also uses it.
  SortAddresses(Results);

  // Reject auto-detected entries that fall strictly *inside* a sized function
  // symbol's [Addr, Addr+Size) range.  Such a symbol claims its whole extent as
  // one function, so any non-symbol entry inside it is spurious — most often an
  // ARM embedded constant pool ($d region) decoded as code, which would be
  // lifted as a garbage `sub_XXXX` full of undecodable instructions (e.g. a
  // bare `msr`/`svc`) and break recompilation of the whole object.  Runs
  // unconditionally (not only when Img.Entry != 0) so relocatable .o objects
  // are covered too.
  {
    std::vector<std::pair<va_t, va_t>> SizedRanges;
    std::vector<va_t> FunctionSymbolStarts;
    for (const auto &Sym : Img.Symbols) {
      func_detect_detail::checkCancellation(Cancellation);
      if (!Sym.IsFunc)
        continue;
      FunctionSymbolStarts.push_back(Sym.Addr);
      if (Sym.Size != 0 && Sym.Size <= InvalidVA - Sym.Addr)
        SizedRanges.emplace_back(Sym.Addr, Sym.Addr + Sym.Size);
    }
    // VBAR tables can be NOTYPE symbols with an interior BL used only to
    // prime the return stack. Keep stated callable aliases, not BL guesses.
    if (const auto &Kernel = Img.AArch64LinuxKernel)
      for (const auto &[Start, End] : Kernel->VectorEnds)
        if (!Img.hasBytePatchIn(Start, End - Start))
          SizedRanges.emplace_back(Start, End);
    // A decoded FDE supplies an exact extent even when a pre-existing COFF
    // function symbol has no size. KnownCodeRanges can also contain coarse
    // coverage, so only the format-authenticated FDE contributes here.
    for (const ExceptionFunction &EH : Img.ExceptionMetadata.Functions)
      if (EH.Kind == RuntimeFunctionKind::Primary &&
          EH.Encoding == ExceptionEncoding::DwarfFDE && EH.Dwarf &&
          EH.ParseStatus != ExceptionParseStatus::Malformed &&
          EH.CodeRange.isValid())
        SizedRanges.emplace_back(EH.FunctionEntry ? EH.FunctionEntry
                                                  : EH.CodeRange.Begin,
                                 EH.CodeRange.End);
    if (!SizedRanges.empty()) {
      // Walk both inputs in address order. A range can still cover the
      // candidate after a smaller nested range has ended.
      if (Img.AArch64LinuxKernel ||
          !std::is_sorted(SizedRanges.begin(), SizedRanges.end()))
        SortAddresses(SizedRanges);
      if (Img.AArch64LinuxKernel ||
          !std::is_sorted(FunctionSymbolStarts.begin(),
                          FunctionSymbolStarts.end()))
        SortAddresses(FunctionSymbolStarts);
      // A sized function symbol ordinarily claims its whole [Addr, Addr+Size)
      // extent.  An explicit function symbol at an interior address is stronger
      // evidence, as is a Mach-O direct-call target that survived the
      // verification pass above: compact-unwind coverage ranges may span leaf
      // functions that have no unwind row of their own.  x86 linked
      // CALL/HIGHLOW targets inside that extent are still interior blocks —
      // typically the immediate of `push imm32` / a 5-byte jmp landing — and
      // must not split the owning function into an empty named stub plus
      // `sub_XXXX`.
      auto NextSymbol = FunctionSymbolStarts.begin();
      auto NextRange = SizedRanges.begin();
      va_t FurthestEnd = 0;
      size_t Retained = 0;
      for (size_t I = 0; I < Results.size(); ++I) {
        func_detect_detail::checkCancellation(Cancellation);
        const va_t Addr = Results[I].first;
        while (NextSymbol != FunctionSymbolStarts.end() && *NextSymbol < Addr)
          ++NextSymbol;
        while (NextRange != SizedRanges.end() && NextRange->first < Addr) {
          FurthestEnd = std::max(FurthestEnd, NextRange->second);
          ++NextRange;
        }
        const bool IsSymbol =
            NextSymbol != FunctionSymbolStarts.end() && *NextSymbol == Addr;
        if (!IsSymbol && Addr < FurthestEnd &&
            !IsCoveredMachODirectCallTarget(Addr) &&
            !IsCalledSwitchEntry(Addr) && !IsCoveredImportCallTarget(Addr))
          continue;
        if (Retained != I)
          Results[Retained] = std::move(Results[I]);
        ++Retained;
      }
      Results.resize(Retained);
    }
  }

  // Now that code-address candidates have passed admission, let their own
  // reachable instructions disprove weak x64 starts. This also covers an
  // unrelocated data word whose value happens to name an instruction, or an
  // immediate ending in INT3 bytes. Only surviving independent entries may
  // own the proof, and genuine calls, symbols and relocated pointers remain
  // independent even where their code overlaps.
  if (IsX64LinkedCodeAddresses && !RelocationsOnly &&
      !X64BoundaryGuesses.empty()) {
    // The filters above preserve address order. Keep it for the owner
    // lookup without first inserting every start into a tree.
    std::vector<va_t> Evidenced;
    Evidenced.reserve(Results.size());
    std::set<va_t> Guessed;
    for (const auto &[Addr, Name] : Results) {
      (void)Name;
      if (X64BoundaryGuesses.count(Addr) && !CodeNamedTargets.count(Addr))
        Guessed.insert(Guessed.end(), Addr);
      else if (Evidenced.empty() || Evidenced.back() != Addr)
        Evidenced.push_back(Addr);
    }
    const auto Interior =
        rejectX86InteriorEntries(Img, Dec, Evidenced, Guessed, {}, Names);
    if (!Interior.empty())
      llvm::erase_if(
          Results, [&](const auto &R) { return Interior.count(R.first) != 0; });
  }

  // No evidence found later begins a function inside a Go function either:
  // the code-named targets above include a jump table's case labels.
  llvm::erase_if(Results,
                 [&](const auto &R) { return InsideGoFunction(R.first); });

  llvm::sort(VerifiedCandidates);
  func_detect_detail::checkCancellation(Cancellation);

  // A start only a prologue after padding suggested is a function once a
  // direct call the scan decoded names it and its bounded decode holds.
  // Later readers of the image's guesses then keep it, so a function whose
  // trap the CFG walk resumes past (`call __scrt_fastfail; int3`) does not
  // take it in.  A relocated code address can be a jump table's case label,
  // which the function that decodes it has to keep.
  std::vector<va_t> CodeNamed;
  if (!RelocationsOnly && hasEntryPoint(Img)) {
    // This pass publishes its confirmations only after the loop.
    const bool PreviousDetail = Dec.detailEnabled();
    Dec.setDetail(Img.Arch == Arch::ARM);
    for (const auto &[Addr, Name] : Results) {
      (void)Name;
      func_detect_detail::checkCancellation(Cancellation);
      if (!PaddingGuessStarts.count(Addr) || !DirectCallTargets.count(Addr))
        continue;
      const va_t Normalized = normalizeCodeAddress(Addr, Img.Arch, Img.Mode);
      Dec.resetX86FpuState();
      if (sorted::contains64(VerifiedCandidates.data(),
                             VerifiedCandidates.size(), Normalized) ||
          verifyFunctionDecode(Img, Dec, SerialOps, Addr, false, false, Names))
        CodeNamed.push_back(Normalized);
    }
    Dec.resetX86FpuState();
    Dec.setDetail(PreviousDetail);
    func_detect_detail::checkCancellation(Cancellation);
  }

  // Publish only verified candidates that survived every candidate and
  // overlap filter. A transient decoder hit must never become patch-time
  // function identity after this routine has rejected it.
  // Normalizing a mode tag preserves address order, so a single walk of
  // the sorted proof candidates and the surviving entries can publish them.
  const auto Addresses = llvm::map_range(Results, [&](const auto &R) {
    return normalizeCodeAddress(R.first, Img.Arch, Img.Mode);
  });
  if (RelocationsOnly) {
    for (va_t Addr : Addresses)
      if (RelocationCodeTargets.count(Addr))
        RelocatedCandidates.insert(Addr);
  } else {
    std::set_intersection(VerifiedCandidates.begin(), VerifiedCandidates.end(),
                          Addresses.begin(), Addresses.end(),
                          std::inserter(Img.VerifiedFunctionEntries,
                                        Img.VerifiedFunctionEntries.end()));
  }
  Img.CodeNamedFunctionStarts.insert(CodeNamed.begin(), CodeNamed.end());

  return Results;
}

//===----------------------------------------------------------------------===//
// verifyFunctionDecode
//===----------------------------------------------------------------------===//

/// Whether \p Ops, an x86 `jmp [address]`, jump to what one writable word of
/// the image's data holds: a tail call through a function pointer.  A jump
/// table has an index, and the loader binds an import's word.
static bool jumpsThroughDataWord(const BinaryImage &Img,
                                 llvm::ArrayRef<LowOp> Ops) {
  if (Ops.empty() || Ops.back().Opcode != NdOp::INDIR_BR ||
      Ops.back().NumInputs < 1 || !Ops.back().Inputs[0].isConst())
    return false;
  const va_t Slot = Ops.back().Inputs[0].Offset;
  const Section *Data = Img.getSectionFor(Slot);
  return Data && Data->isWritable() && !Data->isExecutable() &&
         !Img.findImportAt(Slot);
}

bool FuncDetector::verifyFunctionDecode(const BinaryImage &Img, Decoder &Dec,
                                        std::vector<LowOp> &Ops, va_t Addr,
                                        bool KeepInconclusive,
                                        bool RequireCallableExit,
                                        const libc::NoReturnTargetIndex *Names,
                                        bool PaddingOnly) {
  if (!Img.isFunctionEntryCandidateAt(Addr))
    return false;
  constexpr int kMaxInsns = limits::kMaxVerifyInsns;
  const bool FixedMode = hasFixedProbeMode(Img.Arch);
  const auto *Seg = Img.getSegmentFor(Addr);
  if (!Seg || !Img.hasExecutableCodeOwnerAt(Addr))
    return false;
  const auto Ownership = func_detect_detail::codeIntervalAround(Img, Addr);
  // No AArch64 function begins with UDF: a word that reads as one is a zero
  // or small constant, or padding.
  if (Img.Arch == Arch::AArch64) {
    if (const uint8_t *Bytes = Img.readVA(Addr, 4);
        Bytes && (readLE<uint32_t>(Bytes) & 0xFFFF0000) == 0)
      return false;
  }
  if (FixedMode && !Dec.selectMode(Img, Addr))
    return false;

  va_t Cur = Addr;
  std::optional<InstructionMode> PathMode = Img.instructionModeAt(Addr);
  const bool HideText = FixedMode && !Dec.detailEnabled() && Dec.textEnabled();
  if (HideText)
    Dec.setText(false);
  auto RestoreText = llvm::scope_exit([&] {
    if (HideText)
      Dec.setText(true);
  });
  bool SawTerminator = false;
  bool StateTransferEnd = false;
  for (int I = 0; I < kMaxInsns; ++I) {
    func_detect_detail::checkCancellation(Cancellation);
    size_t Off = static_cast<size_t>(Cur - Seg->VA);
    if (Off >= Seg->Data.size())
      return false;
    size_t Remain = Seg->Data.size() - Off;

    // Classification only: this walk needs the instruction size and whether it
    // is a function terminator.  The lightweight decode avoids lift-path
    // fixups; ARM callers nevertheless leave detail enabled because writes to
    // PC and POP/LDM register lists are operand-dependent.
    if (!FixedMode && !Dec.selectMode(Img, Cur, PathMode))
      return false;
    PathMode = Dec.currentMode();
    DecodedExecutionUnit Unit;
    DecodedInsn &DI = Unit.Head;
    int Sz =
        isMIPS(Img.Arch)
            ? Dec.decodeUnitForLift(Seg->Data.data() + Off, Remain, Cur, Unit)
            : Dec.decodeOneLight(Seg->Data.data() + Off, Remain, Cur, DI);
    if (Sz > 0 && !mips::codeModeRangeMatches(Img, Cur, Sz, Dec.currentMode()))
      return false;
    if (Sz > 0 && isMIPS(Img.Arch)) {
      Ops.clear();
      try {
        Dec.liftUnitToLow(Unit, Ops);
      } catch (const UnliftedInstruction &) {
        return KeepInconclusive && !RequireCallableExit;
      }
    }
    if (Sz <= 0)
      return false;
    if (!DI.Raw)
      return false;
    if (!Ownership.contains(Cur, Sz) &&
        !Img.hasExecutableCodeOwnerRange(Cur, static_cast<uint64_t>(Sz)))
      return false;
    if (Img.Arch == Arch::ARM &&
        Img.instructionModeAt(Cur + Sz - 1, Dec.currentMode()) !=
            Dec.currentMode())
      return false;
    // Padding is a run of traps. A start only padding suggests whose first
    // instruction is a trap too (`40 cc`, an int3 under a REX prefix) is more
    // of it.
    if (PaddingOnly && Cur == Addr && Dec.isResumableTrap(DI))
      return false;

    if (Dec.isFunctionTerminator(DI)) {
      SawTerminator = true;
      StateTransferEnd = Dec.isTerminalStateTransfer(DI);
      break;
    }
    Cur += Sz;
  }
  if (HideText) {
    Dec.setText(true);
    RestoreText.release();
  }
  // A long body can return just beyond this linear prefix, or through a
  // conditional arm. Let the existing reachable probe establish a callable
  // exit before retaining that candidate. An exhausted or unsupported probe
  // cannot stand in for the missing evidence.
  // A far, interrupt or system transfer returns to no caller. Code that only
  // a prologue after padding begins, and that ends so, is no function unless
  // a path of it shows a callable exit.
  const bool NeedsCallableExit =
      RequireCallableExit || (PaddingOnly && StateTransferEnd) ||
      (!SawTerminator && !KeepInconclusive &&
       !hasBoundedSemanticTerminator(Img, Dec, Ops, Addr, Cancellation, Names));

  // A linear walk can encounter RET on one arm while a conditional branch on
  // another arm lands in embedded executable data.  That pattern is common in
  // stripped images whose executable sections contain strings or tables: a
  // byte sequence in the data may also spell CALL, creating a bogus candidate
  // that the straight-line probe above would accept.  Validate direct reachable
  // arms before promoting an untrusted scan hit to a function.
  //
  // This deliberately remains a bounded, decode-focused probe rather than a
  // second full CFGBuilder run. When existing entry evidence permits an
  // inconclusive probe, keep the candidate for the formal pipeline audit.
  // Otherwise a missing callable exit must be established within this bound.
  // One observed exit establishes candidate identity, not whole-path coverage;
  // other indirect frontiers still belong to the formal pipeline audit.
  const bool PreviousDetail = Dec.detailEnabled();
  Dec.setDetail(true);
  Dec.resetX86FpuState();
  const auto IsEntry = [&](va_t Target) {
    return Img.hasAuthenticatedFunctionEntryAt(Target, Owners ? Owners->get()
                                                              : nullptr);
  };
  // A start only padding suggested proves no other owner: the candidate may
  // reach its own code there.
  const auto BelongsElsewhere = [&](va_t Target) {
    return IsEntry(Target) && !PaddingGuessStarts.count(Target);
  };
  const bool ReachablePathsDecode = [&]() {
    bool SawCallableExit = false;
    constexpr size_t kCFGProbeBudget =
        static_cast<size_t>(limits::kMaxVerifyInsns) * 4;
    llvm::SmallVector<std::pair<va_t, std::optional<InstructionMode>>> Worklist;
    // A separate tag keeps every virtual address distinct from the
    // DenseMap empty and tombstone keys.
    using AddressKey = std::pair<va_t, unsigned>;
    llvm::SmallDenseMap<AddressKey, InstructionMode, limits::kMaxVerifyInsns>
        Explored;
    Worklist.push_back({Addr, Img.instructionModeAt(Addr)});
    // The words ARM code reads by an offset from the program counter are
    // data it keeps among its instructions, past where a routine returns or
    // calls what never does. A path that runs into a word its own
    // instructions read ends there, as one does at a call that does not
    // return: those bytes decode as nothing the routine executes.
    llvm::SmallVector<std::pair<va_t, va_t>, 16> Literals;
    const auto InLiteral = [&](va_t At) {
      return llvm::any_of(Literals, [&](const std::pair<va_t, va_t> &Read) {
        return Read.first <= At && At < Read.second;
      });
    };

    for (size_t Pending = 0; Pending < Worklist.size(); ++Pending) {
      func_detect_detail::checkCancellation(Cancellation);
      auto [Cur, PathMode] = Worklist[Pending];

      while (true) {
        func_detect_detail::checkCancellation(Cancellation);
        if (!Literals.empty() && InLiteral(Cur))
          break;
        // An authenticated successor belongs to another function and supplies
        // none of this candidate's exits. It never enters the visited set.
        if (NeedsCallableExit && Cur != Addr && Entries.count(Cur) &&
            BelongsElsewhere(Cur))
          break;

        const AddressKey Key{Cur, 0};
        const auto [Visit, FirstVisit] = Explored.try_emplace(Key);
        if (!FirstVisit) {
          if (Img.Arch == Arch::ARM &&
              Img.instructionModeAt(Cur, PathMode) != Visit->second)
            return false;
          break;
        }
        if (Explored.size() > kCFGProbeBudget)
          return !NeedsCallableExit;

        const bool InOwner = Ownership.contains(Cur, 1);
        const auto *PathSeg = InOwner ? Seg : Img.getSegmentFor(Cur);
        if (!PathSeg || (!InOwner && !Img.hasExecutableCodeOwnerAt(Cur)) ||
            Cur < PathSeg->VA)
          return false;
        size_t Off = static_cast<size_t>(Cur - PathSeg->VA);
        if (Off >= PathSeg->Data.size())
          return false;

        if (!FixedMode && !Dec.selectMode(Img, Cur, PathMode))
          return false;
        PathMode = Dec.currentMode();
        DecodedExecutionUnit Unit;
        int Sz = Dec.decodeUnitForLift(PathSeg->Data.data() + Off,
                                       PathSeg->Data.size() - Off, Cur, Unit);
        const DecodedInsn &DI = Unit.Head;
        if (Sz <= 0)
          return false;
        if (!Ownership.contains(Cur, Sz) &&
            !Img.hasExecutableCodeOwnerRange(Cur, static_cast<uint64_t>(Sz)))
          return false;
        if (!mips::codeModeRangeMatches(Img, Cur, Sz, Dec.currentMode()) ||
            (Img.Arch == Arch::ARM &&
             Img.instructionModeAt(Cur + Sz - 1, Dec.currentMode()) !=
                 Dec.currentMode()))
          return false;
        Visit->second = Dec.currentMode();
        if (Img.Arch == Arch::ARM && DI.Raw && DI.Raw->detail)
          if (const auto Read = armLiteralRange(*DI.Raw, Dec.currentMode(),
                                                Img.ARMGameBoyAdvance);
              Read && Literals.size() < limits::kMaxVerifyInsns)
            Literals.push_back(*Read);

        Ops.clear();
        try {
          Dec.liftForControlFlow(Unit, Ops);
        } catch (const UnliftedInstruction &) {
          return !NeedsCallableExit;
        }
        bool HasCall = false;
        bool IsBranch = false;
        bool IsCond = false;
        bool IsRet = false;
        bool IsIndirect = false;
        va_t BranchTarget = InvalidVA;
        for (const LowOp &Op : Ops) {
          func_detect_detail::checkCancellation(Cancellation);
          switch (Op.Opcode) {
          case NdOp::BRANCH:
            IsBranch = true;
            if (Op.NumInputs > 0 && Op.Inputs[0].isConst())
              BranchTarget = Op.Inputs[0].Offset;
            break;
          case NdOp::COND_BR:
            IsBranch = true;
            IsCond = true;
            if (Op.NumInputs > 0 && Op.Inputs[0].isConst())
              BranchTarget = Op.Inputs[0].Offset;
            break;
          case NdOp::CALL:
          case NdOp::INDIR_CALL:
            HasCall = true;
            break;
          case NdOp::INDIR_BR:
            IsBranch = true;
            IsIndirect = true;
            break;
          case NdOp::RETURN:
            IsRet = true;
            SawCallableExit = true;
            break;
          default:
            break;
          }
        }
        if (!IsBranch && !IsRet && Dec.isFunctionTerminator(DI))
          IsRet = true;

        if (HasCall && isUnconditionalNoReturnCall(Img, Ops, Names)) {
          SawCallableExit = true;
          break;
        }
        if (IsRet && !(IsCond && IsBranch))
          break;
        if (!IsBranch) {
          Cur += static_cast<va_t>(Sz);
          continue;
        }

        std::optional<InstructionMode> BranchMode = PathMode;
        switch (Dec.controlTargetMode(DI, Dec.currentMode())) {
        case LowInstructionTargetMode::ARM:
          BranchMode = InstructionMode::ARM;
          break;
        case LowInstructionTargetMode::Thumb:
          BranchMode = InstructionMode::Thumb;
          break;
        case LowInstructionTargetMode::MIPSClassic:
          BranchMode = InstructionMode::MIPSClassic;
          break;
        case LowInstructionTargetMode::MicroMIPS:
          BranchMode = InstructionMode::MicroMIPS;
          break;
        case LowInstructionTargetMode::MIPS16:
          BranchMode = InstructionMode::MIPS16;
          break;
        case LowInstructionTargetMode::FromMIPS16TargetBit0:
        case LowInstructionTargetMode::FromTargetBit0:
          BranchMode.reset();
          break;
        case LowInstructionTargetMode::Preserve:
          break;
        }

        if (IsRet && IsCond) {
          if (BranchTarget != InvalidVA)
            Worklist.push_back({BranchTarget, BranchMode});
          break;
        }
        if (IsIndirect) {
          SawCallableExit =
              SawCallableExit || jumpsThroughDataWord(Img, Ops) ||
              (Img.Arch == Arch::ARM &&
               func_detect_detail::isThumbWordTailCall(Img, Addr));
          break;
        }
        if (BranchTarget == InvalidVA)
          return !NeedsCallableExit;
        // x64 code of a hybrid image that jumps into its ARM64EC code goes
        // on in a function of the image's other view, as an x64 thunk does:
        // as at another function's entry, this one ends.
        if (coff_loader::entersARM64EC(Img, BranchTarget)) {
          if (!IsCond) {
            SawCallableExit = true;
            break;
          }
          Cur += static_cast<va_t>(Sz);
          continue;
        }
        if (BranchTarget != Addr && Entries.count(BranchTarget) > 0) {
          if (NeedsCallableExit && !IsEntry(BranchTarget)) {
            Worklist.push_back({BranchTarget, BranchMode});
            if (!IsCond)
              break;
            Cur += static_cast<va_t>(Sz);
            continue;
          }
          if (IsCond) {
            // A start only padding suggested may lie in this candidate's own
            // code: follow the branch there as well as the fall-through.
            if (NeedsCallableExit && !BelongsElsewhere(BranchTarget))
              Worklist.push_back({BranchTarget, BranchMode});
            Cur += static_cast<va_t>(Sz);
            continue;
          }
          SawCallableExit = true;
          break;
        }

        Worklist.push_back({BranchTarget, BranchMode});
        if (!IsCond)
          break;
        Cur += static_cast<va_t>(Sz);
      }
    }
    return !NeedsCallableExit || SawCallableExit;
  }();
  Dec.resetX86FpuState();
  Dec.setDetail(PreviousDetail);
  return ReachablePathsDecode;
}

//===----------------------------------------------------------------------===//
// Call-target scanning
//===----------------------------------------------------------------------===//

void FuncDetector::scanCallTargets(
    const BinaryImage &Img, Decoder &Dec, std::set<va_t> &Out,
    std::vector<std::pair<va_t, va_t>> &CodeAddresses,
    const func_detect_detail::AArch64EntryProofs *A64) {
  MarkedAArch64Entries.clear();
  func_detect_detail::AArch64EntryScan A64Entries;
  const auto finishAArch64 = [&] {
    if (A64 && Img.AArch64LinuxKernel)
      A64Entries.recordReplacementTargets(Img);
    // Insert each direct target into the ordered inventory once, after
    // deduplicating the call sites and merging the scan pieces.
    if (!A64Entries.DirectTargets.empty()) {
      auto Direct = llvm::to_vector(A64Entries.DirectTargets);
      llvm::sort(Direct);
      Out.insert(Direct.begin(), Direct.end());
    }
    // In an unlabelled gap a directly called body can test an input before
    // saving LR. Prove the prefix and the edge past the save together.
    // An independent call or label still owns its entry.
    const auto FollowsCalledTest = [&](va_t Entry) {
      if (!A64->Kernel || Entry < 8 || A64Entries.DirectTargets.contains(Entry))
        return false;
      const bool Setup = !A64Entries.DirectTargets.contains(Entry - 4);
      if (Setup &&
          (Entry < 12 || !A64Entries.DirectTargets.contains(Entry - 8)))
        return false;
      const va_t Start = Entry - (Setup ? 8 : 4);
      const auto &Starts = A64->Kernel->EmbeddedTextStarts;
      const auto Next = llvm::lower_bound(Starts, Start);
      if (Next != Starts.end() && *Next <= Entry)
        return false;
      const auto *Bytes = Img.readVA(Start - 4, Entry - Start + 8);
      if (!Bytes || !isAArch64BlockEndWord(readLE<uint32_t>(Bytes)))
        return false;
      const auto Head = readLE<uint32_t>(Bytes + (Entry - Start));
      const auto Save = readLE<uint32_t>(Bytes + (Entry - Start) + 4);
      if (!(isAArch64FramePushWord(Save) || AArch64SignLR.matches(Save)) ||
          !(branch::A64CompareBranch.matches(Head) ||
            branch::A64TestBranch.matches(Head)))
        return false;
      const auto Delta = branch::a64ConditionalBranchDisplacement(Head);
      if (!Delta || *Delta <= 4 ||
          static_cast<va_t>(*Delta) > InvalidVA - (Entry - 4))
        return false;
      const va_t Exit = Entry - 4 + *Delta;
      if (!Img.hasExecutableCodeOwnerRange(Exit, 4) ||
          (Next != Starts.end() && *Next <= Exit))
        return false;
      if (!Setup)
        return true;
      if (!branch::A64CompareBranch.matches(Head))
        return false;
      const auto First = readLE<uint32_t>(Bytes + 4);
      if ((First & 0xffffff00u) == 0x39400000u) { // ldrb Wt, [X0-X7]
        const unsigned Dest = First & 31;
        if (Dest >= 30) // LR or WZR
          return false;
        if (Dest == (Head & 31))
          return !(Head >> 31);                        // cbz/cbnz Wt
      } else if ((First & 0xbfffff1fu) != 0xb900001fu) // str WZR/XZR, [X0-X7]
        return false;
      // An independent load or output clear does not define the tested
      // register. Require an incoming argument and a direct return with
      // the original (unsigned) link register on the bypass path.
      if ((Head & 31) >= 8)
        return false;
      const auto *Return = Img.readVA(Exit, 4);
      return Return && readLE<uint32_t>(Return) == 0xd65f03c0; // ret x30
    };
    auto &Markers = A64Entries.EntryCandidates;
    if (Markers.empty())
      return;
    llvm::sort(Markers);
    Markers.erase(std::unique(Markers.begin(), Markers.end()), Markers.end());

    parallelForEach(Markers.size(), [&](auto Claim, size_t Count) {
      for (size_t I = Claim(); I < Count; I = Claim()) {
        func_detect_detail::checkCancellation(Cancellation);
        const va_t Entry = Markers[I];
        // A forwarding branch can leave its old frame save in linker-owned
        // code. A direct BL to it contributes independent evidence.
        const bool Seeded = Out.contains(Entry);
        if (A64->alreadyKnown(Entry) || FollowsCalledTest(Entry) ||
            (!Seeded && machOInteriorAddressOwner(Img, Entry)))
          Markers[I] = InvalidVA;
        else
          Markers[I] = func_detect_detail::aarch64EntryAtMarker(
              Img, Entry, A64->Callees, &A64Entries, !Seeded);
      }
    });
    for (va_t Start : Markers)
      if (Start != InvalidVA) {
        Out.insert(Start);
        MarkedAArch64Entries.insert(Start);
      }
  };
  struct ScanChunk {
    const Segment *Seg;
    va_t Start;
    va_t End;
  };
  std::vector<ScanChunk> Chunks;
  // An x86 sweep cannot start just anywhere: from the middle of an
  // instruction it decodes other instructions.  So each piece of a long range
  // is swept on its own, from its nominal start and with the range's end as
  // the decode bound, marking the start of each step. Joining the pieces in
  // order, the sweep of each continues from where the previous one left off,
  // and one piece's steps are taken as soon as that sweep reaches an address
  // the piece also reached: from there on, the two are the same sweep.
  //
  // A section is swept so even where it is one piece. The marks tell which of
  // the ranges inside it, those of its functions first, the same sweep covers.
  struct PieceJob {
    size_t Range;
    va_t Start;
    va_t End;
  };
  constexpr size_t WordBits = std::numeric_limits<uint64_t>::digits;
  static_assert(limits::kMinFuncScanPiece >= WordBits);
  struct SplitRange {
    const Segment *Seg;
    va_t Start;
    va_t End;
    size_t FirstPiece;
    // Zero when the caller sweeps the entire range directly at the join.
    size_t Pieces;
    // One bit per byte, relative to this range. A byte that fails to
    // decode also starts a step. The end of the range is implicit.
    std::vector<uint64_t> Starts;

    bool contains(const Segment *OtherSeg, va_t From, va_t To) const {
      return Seg == OtherSeg && Start <= From && To <= End;
    }

    bool startsAt(va_t Address) const {
      const size_t Offset = Address - Start;
      return (Starts[Offset / WordBits] >> (Offset % WordBits)) & 1;
    }

    void mark(va_t Address) {
      const size_t Offset = Address - Start;
      Starts[Offset / WordBits] |= uint64_t{1} << (Offset % WordBits);
    }

    void clearStarts(va_t From, va_t To) {
      for (size_t I = From - Start; I < To - Start; ++I)
        Starts[I / WordBits] &= ~(uint64_t{1} << (I % WordBits));
    }
  };
  std::vector<PieceJob> PieceJobs;
  std::vector<SplitRange> SplitRanges;
  std::map<const Segment *, std::vector<std::pair<va_t, va_t>>> A64Ranges;

  const unsigned ThreadsN = workerThreadCount();
  constexpr size_t MinChunk = limits::kMinFuncScanChunk;

  // Holds says that other ranges, which come after it, lie inside this one.
  auto AddRange = [&](const Segment *Seg, va_t Start, uint64_t RequestedLen,
                      bool Holds = false) {
    if (!Seg || !Seg->isExecutable() || Seg->Data.empty() || Start < Seg->VA)
      return;
    const uint64_t StartOff = Start - Seg->VA;
    if (StartOff >= Seg->Data.size())
      return;
    const size_t ScanLen = static_cast<size_t>(std::min<uint64_t>(
        RequestedLen, Seg->Data.size() - static_cast<size_t>(StartOff)));
    if (ScanLen == 0)
      return;
    if (Img.Arch == Arch::X86 || Img.Arch == Arch::X64) {
      // A long range is swept in pieces on the worker threads and the pieces
      // joined afterwards exactly as one sweep would have gone; see below.
      const va_t End = Start + ScanLen;
      const size_t Pieces = std::max<size_t>(
          1, std::min<size_t>(ThreadsN * limits::kFuncScanPiecesPerWorker,
                              ScanLen / limits::kMinFuncScanPiece));
      const auto Within = [&](const SplitRange &R) {
        return R.contains(Seg, Start, End);
      };
      if (!Holds && (Pieces < 2 || llvm::any_of(SplitRanges, Within))) {
        Chunks.push_back({Seg, Start, End});
        return;
      }
      // With one worker there is no need to store every call site and
      // then repair piece boundaries. Keep the original probe sequence
      // when the caller has requested cooperative cancellation.
      const bool Whole = ThreadsN == 1 && !Cancellation;
      const size_t Index = SplitRanges.size();
      SplitRanges.push_back(
          {Seg, Start, Start + ScanLen, PieceJobs.size(), Whole ? 0 : Pieces,
           std::vector<uint64_t>(llvm::divideCeil(ScanLen, WordBits))});
      if (Whole)
        return;
      // Assign whole bitmap words to each worker. The last piece also
      // owns the partial word, even for an unaligned range start.
      const size_t Words = ScanLen / WordBits;
      va_t At = Start;
      for (size_t Piece = 0; Piece + 1 < Pieces; ++Piece) {
        const size_t Count = Words / Pieces + (Piece < Words % Pieces);
        const va_t Next = At + Count * WordBits;
        PieceJobs.push_back({Index, At, Next});
        At = Next;
      }
      PieceJobs.push_back({Index, At, Start + ScanLen});
      return;
    }
    if (Img.Arch != Arch::AArch64) {
      Chunks.push_back({Seg, Start, Start + ScanLen});
      return;
    }
    // Only complete aligned instructions belong to this scan range. Two
    // adjacent partial words must not create evidence when ranges are joined.
    const va_t Lo = llvm::alignTo(Start, branch::A64InstructionBytes);
    const va_t Hi =
        llvm::alignDown(Start + ScanLen, branch::A64InstructionBytes);
    if (Lo >= Start && Lo < Hi) {
      auto &Ranges = A64Ranges[Seg];
      // A segment's first range is usually its code section. A complete
      // word already covered there needs no additional range in the merge.
      if (Ranges.empty() || Lo < Ranges.front().first ||
          Hi > Ranges.front().second)
        Ranges.emplace_back(Lo, Hi);
    }
    func_detect_detail::checkCancellation(Cancellation);
  };

  // Scan exact instruction sections when a mapping has section metadata.
  // Packed/sectionless executable mappings retain the historical segment-wide
  // fallback, independently for each segment.
  for (const Section &Sec : Img.Sections)
    if (Sec.Size != 0 && Sec.isReadable() && Img.isCodeAddress(Sec.VA))
      AddRange(Img.getSegmentFor(Sec.VA), Sec.VA, Sec.Size, /*Holds=*/true);
  // A sectionless mapping can start with what is no code, as an executable
  // ELF's one PT_LOAD maps its headers: a sweep through them may come out of
  // step and decode across the first instructions.  The entry point is an
  // instruction, so the sweep starts again there.
  for (const Segment &Seg : Img.Segments)
    if (!Img.segmentHasReadableSectionMetadata(Seg)) {
      const va_t End = Seg.VA + Seg.Data.size();
      const va_t Entry = normalizeCodeAddress(Img.Entry, Img.Arch, Img.Mode);
      if (Img.Entry != 0 && Entry > Seg.VA && Entry < End) {
        AddRange(&Seg, Seg.VA, Entry - Seg.VA, /*Holds=*/true);
        AddRange(&Seg, Entry, End - Entry, /*Holds=*/true);
      } else
        AddRange(&Seg, Seg.VA, Seg.Data.size(), /*Holds=*/true);
    }
  for (const auto &[Start, End] : Img.KnownCodeRanges)
    if (End > Start)
      AddRange(Img.getSegmentFor(Start), Start, End - Start);
  for (const Symbol &Sym : Img.Symbols)
    if (Sym.IsFunc && Sym.Size != 0) {
      const va_t Start = normalizeCodeAddress(Sym.Addr, Img.Arch, Img.Mode);
      AddRange(Img.getSegmentFor(Start), Start, Sym.Size);
    }
  for (const auto &[Start, End] : Img.ImportStubRanges)
    if (End > Start)
      AddRange(Img.getSegmentFor(Start), Start, End - Start);

  // Sections, unwind records and sized symbols often cover the same words.
  // A flat Image or EFI section can map the kernel's constants as
  // executable. Skip their words as sources of calls, markers and
  // conditional edges. Explicit entries and calls from code survive.
  llvm::SmallVector<std::pair<va_t, va_t>, 2> ConstantRanges;
  if (A64 && A64->Kernel && !Img.IsRelocatable &&
      (Img.Format == BinaryFormat::Raw || Img.Format == BinaryFormat::COFF)) {
    const auto [Begin, Limit] = A64->Kernel->ReadOnlyData;
    if (Begin < Limit && Begin % 4 == 0 && Limit % 4 == 0 &&
        (Img.Entry < Begin || Img.Entry >= Limit)) {
      const auto &Text = A64->Kernel->EmbeddedTextStarts;
      const auto First = llvm::lower_bound(Text, Begin);
      if (First == Text.end() || *First >= Limit) {
        const auto [BTFBegin, BTFEnd] = A64->Kernel->UnauthenticatedBTF;
        if (BTFBegin >= Begin && BTFEnd > BTFBegin && BTFEnd <= Limit) {
          // Only a complete packed table authenticates the BTF bytes as data.
          if (Begin < BTFBegin)
            ConstantRanges.emplace_back(Begin, BTFBegin);
          if (BTFEnd < Limit)
            ConstantRanges.emplace_back(BTFEnd, Limit);
        } else {
          ConstantRanges.emplace_back(Begin, Limit);
        }
      }
    }
  }
  // Each AArch64 word yields the same evidence wherever the scan starts.
  for (auto &[Seg, Ranges] : A64Ranges) {
    llvm::sort(Ranges);
    for (size_t I = 0; I < Ranges.size();) {
      auto [Start, End] = Ranges[I++];
      while (I < Ranges.size() && Ranges[I].first <= End) {
        End = std::max(End, Ranges[I++].second);
        func_detect_detail::checkCancellation(Cancellation);
      }
      const auto AddChunks = [&](va_t Lo, va_t Hi) {
        if (Lo >= Hi)
          return;
        const size_t ChunkSize =
            llvm::alignTo(std::max<size_t>(MinChunk, (Hi - Lo) / ThreadsN),
                          branch::A64InstructionBytes);
        while (Lo < Hi) {
          const va_t Next = Lo + std::min<va_t>(ChunkSize, Hi - Lo);
          Chunks.push_back({Seg, Lo, Next});
          Lo = Next;
          func_detect_detail::checkCancellation(Cancellation);
        }
      };
      llvm::SmallVector<std::pair<va_t, va_t>, 3> Parts{{Start, End}};
      for (const auto &[SkipBegin, SkipEnd] : ConstantRanges) {
        llvm::SmallVector<std::pair<va_t, va_t>, 3> Kept;
        for (const auto &[Lo, Hi] : Parts) {
          if (Hi <= SkipBegin || Lo >= SkipEnd) {
            Kept.emplace_back(Lo, Hi);
            continue;
          }
          if (Lo < SkipBegin)
            Kept.emplace_back(Lo, SkipBegin);
          if (SkipEnd < Hi)
            Kept.emplace_back(SkipEnd, Hi);
        }
        Parts = std::move(Kept);
      }
      for (const auto &[Lo, Hi] : Parts)
        AddChunks(Lo, Hi);
    }
  }

  // x86 uses decoded sizes and IDs. PowerPC, RISC-V and SPARC classify
  // control from the instruction bytes at the physical boundaries the
  // decoder found.
  const bool SweepWithoutDetail =
      Img.Arch == Arch::X86 || Img.Arch == Arch::X64 || isPowerPC(Img.Arch) ||
      isRISCV(Img.Arch) || isSPARC(Img.Arch) || isXtensa(Img.Arch);
  const bool PreviousDetail = Dec.detailEnabled();
  const bool PreviousText = Dec.textEnabled();
  if (SweepWithoutDetail) {
    Dec.setDetail(false);
    Dec.setText(false);
  }

  if (Chunks.size() <= 1 && SplitRanges.empty()) {
    for (auto &[Seg, Start, End] : Chunks)
      func_detect_detail::scanSegmentCalls(Img, Dec, Seg, Start, End, Out,
                                           CodeAddresses, Cancellation,
                                           A64Entries);
    finishAArch64();
    Dec.setDetail(PreviousDetail);
    Dec.setText(PreviousText);
    return;
  }

  // A range inside a marked one -- a function of `.text`, say -- is swept
  // again only where its own sweep can differ: from its start when the long
  // sweep does not pass through it, and otherwise only across the instruction
  // the long sweep decodes over its end.  Everything before that the long
  // sweep has already done, and found.
  struct Deferred {
    const SplitRange *Range;
    va_t Start;
    va_t End;
  };
  std::vector<Deferred> DeferredChunks;
  if (!SplitRanges.empty() && !Chunks.empty()) {
    // Marked ranges hardly ever overlap, so that only the last one to start
    // at or before a chunk is asked. One that another holds is swept whole.
    std::vector<size_t> ByStart(SplitRanges.size());
    std::iota(ByStart.begin(), ByStart.end(), size_t{0});
    llvm::stable_sort(ByStart, [&](size_t A, size_t B) {
      return SplitRanges[A].Start < SplitRanges[B].Start;
    });
    const size_t Count = Chunks.size();
    llvm::erase_if(Chunks, [&](const ScanChunk &Chunk) {
      func_detect_detail::checkCancellation(Cancellation);
      const auto After = std::upper_bound(
          ByStart.begin(), ByStart.end(), Chunk.Start,
          [&](va_t Start, size_t R) { return Start < SplitRanges[R].Start; });
      if (After == ByStart.begin())
        return false;
      const SplitRange &Owner = SplitRanges[*std::prev(After)];
      if (!Owner.contains(Chunk.Seg, Chunk.Start, Chunk.End))
        return false;
      // Sections commonly cover every function. Each chunk has at most
      // one owner, whose segment is also the segment to scan later.
      if (DeferredChunks.empty())
        DeferredChunks.reserve(Count);
      DeferredChunks.push_back({&Owner, Chunk.Start, Chunk.End});
      return true;
    });
    if (Chunks.empty())
      Chunks.shrink_to_fit();
  }

  std::mutex Mtx;
  std::atomic<size_t> NextJob{0};
  struct PieceScan {
    // The last instruction can extend beyond the nominal piece end.
    va_t Next = 0;
    std::vector<std::pair<va_t, va_t>> Calls;
    std::vector<std::pair<va_t, va_t>> CodeAddresses;
  };
  std::vector<PieceScan> PieceSteps(PieceJobs.size());

  const auto Sweep = [&](Decoder &LocalDec) {
    func_detect_detail::AArch64EntryScan LocalA64;
    std::set<va_t> LocalEntries;
    std::vector<std::pair<va_t, va_t>> LocalCodeAddresses;

    while (true) {
      func_detect_detail::checkCancellation(Cancellation);
      const size_t Job = NextJob.fetch_add(1, std::memory_order_relaxed);
      if (Job < PieceJobs.size()) {
        const PieceJob &Piece = PieceJobs[Job];
        SplitRange &Range = SplitRanges[Piece.Range];
        func_detect_detail::X86CallScan Scan(Img, LocalDec, *Range.Seg,
                                             Piece.Start, Range.End);
        PieceScan &Result = PieceSteps[Job];
        Result.Next = Scan.sweep(
            Piece.Start, Piece.End, Cancellation,
            [&](const func_detect_detail::CallScanStep &Step) {
              Range.mark(Step.Addr);
              if (Step.Target != InvalidVA)
                Result.Calls.emplace_back(Step.Addr, Step.Target);
              if (Step.CodeTarget != InvalidVA)
                Result.CodeAddresses.emplace_back(Step.Addr, Step.CodeTarget);
            });
        continue;
      }
      if (Job >= PieceJobs.size() + Chunks.size())
        break;
      auto &[Seg, Start, End] = Chunks[Job - PieceJobs.size()];
      func_detect_detail::scanSegmentCalls(Img, LocalDec, Seg, Start, End,
                                           LocalEntries, LocalCodeAddresses,
                                           Cancellation, LocalA64);
    }

    std::lock_guard<std::mutex> Lk(Mtx);
    Out.insert(LocalEntries.begin(), LocalEntries.end());
    A64Entries.DirectTargets.insert(LocalA64.DirectTargets.begin(),
                                    LocalA64.DirectTargets.end());
    if (A64Entries.ConditionalTargets.empty())
      A64Entries.ConditionalTargets = std::move(LocalA64.ConditionalTargets);
    else
      for (const auto &[Group, Targets] : LocalA64.ConditionalTargets)
        A64Entries.ConditionalTargets[Group] |= Targets;
    A64Entries.EntryCandidates.insert(A64Entries.EntryCandidates.end(),
                                      LocalA64.EntryCandidates.begin(),
                                      LocalA64.EntryCandidates.end());
    CodeAddresses.insert(CodeAddresses.end(), LocalCodeAddresses.begin(),
                         LocalCodeAddresses.end());
  };

  // The targets do not depend on the settings the caller's decoder has.
  const auto Worker = [&] {
    Decoder LocalDec;
    if (!LocalDec.init(Img))
      return;
    if (SweepWithoutDetail) {
      LocalDec.setDetail(false);
      LocalDec.setText(false);
    }
    Sweep(LocalDec);
  };

  // Short ranges do not need a new thread, nor, where the caller's decoder has
  // been set as a worker's is, a second decoder: the tables of its handle take
  // longer to fill than so little code to read. This thread takes its share of
  // longer ones, and no more join it than have a piece's worth to do.
  const auto SweepHere = [&] {
    if (SweepWithoutDetail)
      Sweep(Dec);
    else
      Worker();
  };
  size_t Bytes = 0;
  for (const PieceJob &Piece : PieceJobs)
    Bytes += Piece.End - Piece.Start;
  for (const ScanChunk &Chunk : Chunks)
    Bytes += Chunk.End - Chunk.Start;
  const size_t Workers =
      PieceJobs.size() == SplitRanges.size() && Bytes < MinChunk
          ? 1
          : std::min({size_t{ThreadsN}, PieceJobs.size() + Chunks.size(),
                      Bytes / limits::kMinFuncScanPiece});
  if (Workers < 2) {
    SweepHere();
  } else {
    const auto Uncancelled = [](const auto &Body) {
      try {
        Body();
      } catch (const func_detect_detail::DiscoveryCancelled &) {
      }
    };
    std::vector<std::thread> Ts;
    Ts.reserve(Workers - 1);
    for (size_t T = 1; T < Workers; ++T)
      Ts.emplace_back([&] { Uncancelled(Worker); });
    Uncancelled(SweepHere);
    for (auto &T : Ts)
      T.join();
  }
  func_detect_detail::checkCancellation(Cancellation);

  // The targets the joined sweeps find, added to \p Out in order at the end.
  std::vector<va_t> Found;
  for (SplitRange &Range : SplitRanges) {
    func_detect_detail::checkCancellation(Cancellation);
    if (Range.Pieces == 0) {
      func_detect_detail::X86CallScan Scan(Img, Dec, *Range.Seg, Range.Start,
                                           Range.End);
      Scan.sweep(Range.Start, Range.End, Cancellation,
                 [&](const func_detect_detail::CallScanStep &Step) {
                   Range.mark(Step.Addr);
                   if (Step.Target != InvalidVA)
                     Found.push_back(Step.Target);
                   if (Step.CodeTarget != InvalidVA)
                     CodeAddresses.emplace_back(Step.Addr, Step.CodeTarget);
                 });
      continue;
    }
    va_t Pos = Range.Start;
    std::optional<func_detect_detail::X86CallScan> Repair;
    for (size_t Piece = Range.FirstPiece;
         Piece < Range.FirstPiece + Range.Pieces; ++Piece) {
      func_detect_detail::checkCancellation(Cancellation);
      auto &Scan = PieceSteps[Piece];
      const PieceJob &Job = PieceJobs[Piece];
      // Discard starts inside the preceding instruction. Correct this
      // piece in place up to the first start the two sweeps share.
      Range.clearStarts(Job.Start, std::min(Pos, Job.End));
      while (Pos < Job.End && !Range.startsAt(Pos)) {
        func_detect_detail::checkCancellation(Cancellation);
        if (!Repair)
          Repair.emplace(Img, Dec, *Range.Seg, Pos, Range.End);
        const auto Step = Repair->step(Pos);
        if (!Step) {
          Pos = Range.End;
          break;
        }
        if (Step->Target != InvalidVA)
          Found.push_back(Step->Target);
        if (Step->CodeTarget != InvalidVA)
          CodeAddresses.emplace_back(Step->Addr, Step->CodeTarget);
        Range.mark(Pos);
        Range.clearStarts(Pos + 1, std::min(Step->Next, Job.End));
        Pos = Step->Next;
      }
      if (Pos < Job.End) {
        func_detect_detail::checkCancellation(Cancellation);
        const auto Call = std::lower_bound(
            Scan.Calls.begin(), Scan.Calls.end(), Pos,
            [](const auto &C, va_t Address) { return C.first < Address; });
        for (auto C = Call; C != Scan.Calls.end(); ++C) {
          func_detect_detail::checkCancellation(Cancellation);
          Found.push_back(C->second);
        }
        const auto Address = std::lower_bound(
            Scan.CodeAddresses.begin(), Scan.CodeAddresses.end(), Pos,
            [](const auto &C, va_t Address) { return C.first < Address; });
        CodeAddresses.insert(CodeAddresses.end(), Address,
                             Scan.CodeAddresses.end());
        Pos = Scan.Next;
      }
      Scan = {};
    }
  }
  // A target is called from many places. Each copy after the first would
  // miss the hint below and search the whole set for itself.
  func_detect_detail::sortUniqueCallTargets(Found);
  auto Hint = Out.begin();
  for (va_t Target : Found)
    Hint = std::next(Out.insert(Hint, Target));

  for (const Deferred &Chunk : DeferredChunks) {
    func_detect_detail::checkCancellation(Cancellation);
    const SplitRange &Range = *Chunk.Range;
    va_t From = Chunk.Start;
    if (Range.startsAt(From)) {
      if (Chunk.End == Range.End || Range.startsAt(Chunk.End))
        continue;
      // Only the step crossing this end has a shorter decode bound.
      // The known start of the chunk bounds the backward search.
      From = Chunk.End;
      do {
        --From;
      } while (!Range.startsAt(From));
    }
    func_detect_detail::scanSegmentCalls(Img, Dec, Range.Seg, From, Chunk.End,
                                         Out, CodeAddresses, Cancellation,
                                         A64Entries);
  }
  finishAArch64();
  Dec.setDetail(PreviousDetail);
  Dec.setText(PreviousText);
}

} // namespace neverd

//===- FunctionDiscoveryARM.cpp - ARM32 import thunk scan --------*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// ARM32 import thunk recognition and reachable ARM/Thumb mode discovery.
///
//===----------------------------------------------------------------------===//

#include "../FunctionDiscoveryDetail.h"

#include "neverd/Limits.h"
#include "neverd/ir/intrinsics/ARM/ARM7Memory.h"
#include "neverd/ir/intrinsics/ARM/GameBoyAdvanceBIOS.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/libc/LibCStartup.h"
#include "neverd/lift/ARM/ARMRegs.h"
#include "neverd/loader/ARM/ARMModeCLIStrings.h"
#include "neverd/loader/ARM/IndexedDispatch.h"
#include "neverd/loader/DirectBranch.h"
#include "neverd/loader/ELF/ELFLoaderUtils.h"
#include "neverd/loader/FunctionDiscovery.h"
#include "neverd/loader/Limits.h"
#include "neverd/loader/RelocationProvenance.h"
#include "neverd/object/SectionNames.h"
#include "neverd/support/ARM/ARMTrap.h"
#include "neverd/support/ARM/ThumbITState.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/BranchEncoding.h"
#include "neverd/support/ISAEncoding.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/bit.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/MathExtras.h"

#include <array>
#include <capstone/arm.h>
#include <capstone/capstone.h>
#include <cassert>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace neverd {

namespace {

bool readThumbMovImm16(const uint8_t *P, bool IsMovT, uint16_t &Imm) {
  uint16_t Op1 = readLE<uint16_t>(P);
  uint16_t Op2 = readLE<uint16_t>(P + 2);
  if ((Op1 & arm::kThumbMovImmOp1Mask) !=
          (IsMovT ? arm::kThumbMovTIPOp1 : arm::kThumbMovWIPOp1) ||
      (Op2 & arm::kThumbMovIPOp2Mask) != arm::kThumbMovIPOp2)
    return false;
  Imm = uint16_t((Op2 & 0x00ff) | ((Op2 >> 4) & 0x0700) |
                 ((Op1 << 1) & 0x0800) | ((Op1 & 0x000f) << 12));
  return true;
}

size_t scanThumbImportThunks(BinaryImage &Img, const Segment &Seg,
                             const std::map<va_t, size_t> &Targets,
                             std::set<va_t> &Existing,
                             const ImportThunkCandidates &Candidates) {
  const uint8_t *D = Seg.Data.data();
  size_t N = Seg.Data.size();
  if (N < arm::kThumbImportThunkLen)
    return 0;

  size_t Added = 0;
  for (size_t I = 0; I + arm::kThumbImportThunkLen <= N;
       I += arm::kThumbInsnSize) {
    uint16_t Low;
    uint16_t High;
    if (!readThumbMovImm16(D + I, false, Low) ||
        !readThumbMovImm16(D + I + arm::kThumbMovImmInsnSize, true, High) ||
        readLE<uint32_t>(D + I + 2 * arm::kThumbMovImmInsnSize) !=
            arm::kThumbLdrPCFromIP)
      continue;

    va_t Target = normalizeCodeAddress(uint32_t(Low) | (uint32_t(High) << 16),
                                       Img.Arch, Img.Mode);
    auto TargetIt = Targets.find(Target);
    if (TargetIt == Targets.end())
      continue;
    va_t ThunkVA = normalizeCodeAddress(Seg.VA + I, Img.Arch, Img.Mode);
    if (!Img.isCodeRange(ThunkVA, arm::kThumbImportThunkLen) ||
        !Candidates.allows(ThunkVA, arm::kThumbImportThunkLen) ||
        Img.instructionModeAt(ThunkVA) != InstructionMode::Thumb ||
        Img.instructionModeAt(ThunkVA + arm::kThumbImportThunkLen - 1) !=
            InstructionMode::Thumb)
      continue;
    Img.recordImportStub(ThunkVA, TargetIt->second);
    if (!Existing.insert(ThunkVA).second)
      continue;
    Img.Symbols.push_back(Symbol::makeFunc(ThunkVA, arm::kThumbImportThunkLen));
    ++Added;
  }
  return Added;
}

/// Disjoint byte ranges proven to hold data.
class LiteralRanges {
public:
  bool overlaps(va_t Begin, va_t End) const {
    auto It = Ranges.lower_bound(End);
    if (It == Ranges.begin())
      return false;
    return std::prev(It)->second > Begin;
  }

  /// Whether \p Pred holds for any of the ranges, merged where they touch.
  template <typename Fn> bool any(Fn Pred) const {
    for (const auto &[Begin, End] : Ranges)
      if (Pred(Begin, End))
        return true;
    return false;
  }

  /// Adds [Begin, End), and says whether any of it was new.
  bool insert(va_t Begin, va_t End) {
    if (Begin >= End)
      return false;
    auto It = Ranges.upper_bound(Begin);
    if (It != Ranges.begin() && std::prev(It)->second >= End)
      return false;
    if (It != Ranges.begin() && std::prev(It)->second >= Begin)
      --It;
    while (It != Ranges.end() && It->first <= End) {
      Begin = std::min(Begin, It->first);
      End = std::max(End, It->second);
      It = Ranges.erase(It);
    }
    Ranges.emplace(Begin, End);
    return true;
  }

private:
  std::map<va_t, va_t> Ranges;
};

/// What a decoded instruction does with control, for telling the routines
/// that return to their callers from those that do not.
struct ControlStep {
  uint32_t Size = 0;
  /// A direct branch's or call's target.
  va_t Target = InvalidVA;
  bool Call = false;
  bool Jump = false;
  bool Conditional = false;
  /// Writes the PC other than by a direct branch or call: a return, or a
  /// jump through a register or memory, which goes nowhere this pass knows.
  bool Leaves = false;
  /// Never goes on: a trap, or a system call that ends the process or the
  /// thread.
  bool Stops = false;
};

/// The Linux system calls a 32-bit ARM EABI program ends with: exit and
/// exit_group.  Neither returns.
bool isExitSyscall(uint32_t Number) { return Number == 1 || Number == 248; }

// A cartridge LDR can name any byte of the aligned word. Test immutability
// at the address actually read, before interpreting its value as code.
std::optional<uint32_t> literalWord(const BinaryImage &Img, va_t Address,
                                    bool RequireFixed) {
  unsigned Rotate = 0;
  if (Img.ARMGameBoyAdvance) {
    const auto Read = arm7RotatedLoad(Address, sizeof(uint32_t));
    Address = Read.Address;
    Rotate = Read.Rotate;
  }
  if (RequireFixed &&
      (Address % sizeof(uint32_t) ||
       !Img.readOnlyAfterRelocations(Address, sizeof(uint32_t))))
    return std::nullopt;
  const auto *Bytes = Img.readVA(Address, sizeof(uint32_t));
  if (!Bytes)
    return std::nullopt;
  return llvm::rotr(readLE<uint32_t>(Bytes), Rotate);
}

/// The value a `mov`/`movw` or a PC-relative `ldr` gives register r7, the
/// system call number, or nothing when it gives r7 some other value.
std::optional<uint32_t> r7Value(const cs_insn &Insn, InstructionMode Mode,
                                const BinaryImage &Img) {
  const cs_arm &Arm = Insn.detail->arm;
  if (Arm.op_count < 2 || Arm.operands[0].type != ARM_OP_REG ||
      Arm.operands[0].reg != ARM_REG_R7 || Arm.cc < ARMCC_AL)
    return std::nullopt;
  if ((Insn.id == ARM_INS_MOV || Insn.id == ARM_INS_MOVW) &&
      Arm.op_count == 2 && Arm.operands[1].type == ARM_OP_IMM)
    return static_cast<uint32_t>(Arm.operands[1].imm);
  if (Insn.id == ARM_INS_LDR)
    if (const auto Literal = armLiteralRead(Insn, Mode))
      return literalWord(Img, Literal->first, Img.ARMGameBoyAdvance);
  return std::nullopt;
}

/// The register a PC-relative word load writes and the word it loads.
std::optional<std::pair<unsigned, uint32_t>>
pcRelativeWord(const cs_insn &Insn, InstructionMode Mode,
               const BinaryImage &Img) {
  const cs_arm &Arm = Insn.detail->arm;
  if (Insn.id != ARM_INS_LDR || Arm.cc < ARMCC_AL || Arm.op_count != 2 ||
      Arm.operands[0].type != ARM_OP_REG)
    return std::nullopt;
  const auto Literal = armLiteralRead(Insn, Mode);
  if (!Literal || Literal->second - Literal->first != 4)
    return std::nullopt;
  const auto Word = literalWord(Img, Literal->first, Img.ARMGameBoyAdvance);
  if (!Word)
    return std::nullopt;
  return std::make_pair(Arm.operands[0].reg, *Word);
}

/// The register `add rN, pc` (Thumb) or `add rN, pc, rN` (ARM, either
/// operand order) adds the PC to: the second half of the position-independent
/// `ldr rN, [pc, #k]` that takes an address.
std::optional<unsigned> pcAddedRegister(const cs_insn &Insn) {
  const cs_arm &Arm = Insn.detail->arm;
  if (Insn.id != ARM_INS_ADD || Arm.cc < ARMCC_AL || Arm.update_flags)
    return std::nullopt;
  for (uint8_t Index = 0; Index < Arm.op_count; ++Index)
    if (Arm.operands[Index].type != ARM_OP_REG ||
        Arm.operands[Index].shift.type != ARM_SFT_INVALID)
      return std::nullopt;
  const unsigned Dest = Arm.operands[0].reg;
  if (Arm.op_count == 2 && Arm.operands[1].reg == ARM_REG_PC)
    return Dest;
  if (Arm.op_count == 3 &&
      ((Arm.operands[1].reg == ARM_REG_PC && Arm.operands[2].reg == Dest) ||
       (Arm.operands[1].reg == Dest && Arm.operands[2].reg == ARM_REG_PC)))
    return Dest;
  return std::nullopt;
}

/// An address and the instruction set its bytes are decoded in.  Bytes a
/// path reached in the wrong mode decode as something else, so what a
/// routine does is read only from its own mode.
using CodeKey = std::pair<va_t, InstructionMode>;

/// Whether a routine entered at \p Entry can return to its caller, as far as
/// the instructions \p StepAt describes show: some path from it reaches a
/// return or a jump nobody can follow, falls into or jumps to another routine
/// that can return, or runs into code that was not decoded.  Only a routine
/// every path of which ends in a trap, an exiting system call, or a call to a
/// routine \p IsNoReturn names cannot.
bool mayReturn(
    const CodeKey &Entry,
    llvm::function_ref<std::optional<ControlStep>(const CodeKey &)> StepAt,
    const std::set<CodeKey> &Entries,
    llvm::function_ref<bool(va_t)> IsNoReturn) {
  const InstructionMode Mode = Entry.second;
  std::vector<va_t> Pending{Entry.first};
  std::unordered_set<va_t> Seen;
  while (!Pending.empty()) {
    const va_t Address = Pending.back();
    Pending.pop_back();
    if (!Seen.insert(Address).second)
      continue;
    // A jump to another routine, or a path running into one, is a tail
    // call: it returns if that routine does.
    if (Address != Entry.first && Entries.count({Address, Mode})) {
      if (!IsNoReturn(Address))
        return true;
      continue;
    }
    const std::optional<ControlStep> Found = StepAt({Address, Mode});
    if (!Found)
      return true;
    const ControlStep &Step = *Found;
    const va_t Next = Address + Step.Size;
    if (Step.Stops) {
      if (Step.Conditional)
        Pending.push_back(Next);
      continue;
    }
    if (Step.Leaves)
      return true;
    if (Step.Call) {
      if (Step.Conditional || Step.Target == InvalidVA ||
          !IsNoReturn(Step.Target))
        Pending.push_back(Next);
      continue;
    }
    if (Step.Jump) {
      if (Step.Target == InvalidVA)
        return true;
      Pending.push_back(Step.Target);
      if (Step.Conditional)
        Pending.push_back(Next);
      continue;
    }
    Pending.push_back(Next);
  }
  return false;
}

} // anonymous namespace

llvm::Error
applyARMFunctionModeHints(BinaryImage &Img,
                          const std::map<va_t, InstructionMode> &Hints) {
  if (Hints.empty())
    return llvm::Error::success();
  if (Img.Arch != Arch::ARM)
    return llvm::createStringError(
        llvm::inconvertibleErrorCode(),
        "ARM function mode hints require a 32-bit ARM image");

  for (const auto &[Address, Mode] : Hints) {
    const auto Fail = [&](llvm::StringRef Reason) {
      return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                     "ARM function mode hint at 0x" +
                                         llvm::utohexstr(Address) + ": " +
                                         Reason);
    };
    if (Mode != InstructionMode::ARM && Mode != InstructionMode::Thumb)
      return Fail("mode must be ARM or Thumb");
    if (Address > UINT32_MAX ||
        (Address & (Mode == InstructionMode::Thumb ? 1u : 3u)) != 0)
      return Fail("entry address is outside or misaligned for the mode");
    if (Img.ARMRequiredMode != InstructionMode::Default &&
        Img.ARMRequiredMode != Mode)
      return Fail("mode conflicts with the image's required instruction state");
    if (const ARMCodeRegion *Region = Img.armMappingRegionAt(Address)) {
      if (Region->Kind == ARMCodeRegionKind::Data ||
          (Region->Kind == ARMCodeRegionKind::ARM) !=
              (Mode == InstructionMode::ARM))
        return Fail("mode conflicts with an ARM mapping region");
    }
    const auto Existing = Img.ARMCodeModeEntries.find(Address);
    if (Existing != Img.ARMCodeModeEntries.end() && Existing->second != Mode)
      return Fail("mode conflicts with an exact symbol or relocation");
    const uint64_t Width = Mode == InstructionMode::Thumb ? 2 : 4;
    if (!Img.isCodeRange(Address, Width) || !Img.readVA(Address, Width))
      return Fail("entry has no materialized executable instruction");
  }

  // Commit only after validating every hint, so no partial caller assertion
  // can affect subsequent loader work on a rejected input.
  for (const auto &[Address, Mode] : Hints) {
    Img.ARMCodeModeEntries.try_emplace(Address, Mode);
    if (std::none_of(Img.Symbols.begin(), Img.Symbols.end(),
                     [Address](const Symbol &Sym) {
                       return Sym.IsFunc && Sym.Addr == Address;
                     }))
      Img.Symbols.push_back(Symbol::makeFunc(Address));
  }
  return llvm::Error::success();
}

llvm::Error
verifyARMFunctionModeHints(const BinaryImage &Img,
                           const std::map<va_t, InstructionMode> &Hints) {
  for (const auto &[Address, Mode] : Hints) {
    if (!Img.ARMReachabilityConstrained) {
      const Segment *Seg = Img.getSegmentFor(Address);
      if (!Seg || Address < Seg->VA || Address - Seg->VA >= Seg->Data.size())
        return llvm::createStringError(
            llvm::inconvertibleErrorCode(),
            "ARM function mode hint has no materialized entry instruction");
      csh Handle = 0;
      const cs_mode DecodeMode =
          Mode != InstructionMode::Thumb ? CS_MODE_ARM
          : Img.ARMMicrocontrollerProfile
              ? static_cast<cs_mode>(CS_MODE_THUMB | CS_MODE_MCLASS)
              : CS_MODE_THUMB;
      if (cs_open(CS_ARCH_ARM, DecodeMode, &Handle) != CS_ERR_OK)
        return llvm::createStringError(
            llvm::inconvertibleErrorCode(),
            "ARM function mode hint could not initialize the disassembler");
      const size_t Offset = static_cast<size_t>(Address - Seg->VA);
      cs_insn *Insn = nullptr;
      const size_t Count = cs_disasm(
          Handle, Seg->Data.data() + Offset,
          std::min<size_t>(4, Seg->Data.size() - Offset), Address, 1, &Insn);
      const bool Valid = Count == 1 && Img.isCodeRange(Address, Insn->size);
      if (Insn)
        cs_free(Insn, Count);
      cs_close(&Handle);
      if (!Valid)
        return llvm::createStringError(
            llvm::inconvertibleErrorCode(),
            "ARM function mode hint at 0x" + llvm::utohexstr(Address) +
                " does not decode an executable instruction in the asserted "
                "mode");
      continue;
    }
    const auto It = std::upper_bound(
        Img.ARMReachableCodeRegions.begin(), Img.ARMReachableCodeRegions.end(),
        Address, [](va_t Entry, const ARMCodeRegion &Region) {
          return Entry < Region.Start;
        });
    if (It != Img.ARMReachableCodeRegions.begin()) {
      const ARMCodeRegion &Region = *std::prev(It);
      if (Address < Region.End && (Region.Kind == ARMCodeRegionKind::Thumb) ==
                                      (Mode == InstructionMode::Thumb))
        continue;
    }
    return llvm::createStringError(
        llvm::inconvertibleErrorCode(),
        "ARM function mode hint at 0x" + llvm::utohexstr(Address) +
            " did not decode a reachable instruction in the asserted mode");
  }
  return llvm::Error::success();
}

std::optional<std::string> missingARMModeReason(const BinaryImage &Img,
                                                va_t Entry) {
  if (Img.Arch != Arch::ARM || !Img.isCodeAddress(Entry) ||
      Img.instructionModeAt(Entry))
    return std::nullopt;
  return "ARM/Thumb mode cannot be established for function at 0x" +
         llvm::utohexstr(Entry) + "; supply --" + arm_mode_cli::Option +
         arm_mode_cli::HintEntryPrefix + arm_mode_cli::ARM + "|" +
         arm_mode_cli::Thumb;
}

std::optional<va_t> armExchangeTarget(const BinaryImage &Img, va_t Pointer,
                                      InstructionMode Mode) {
  const auto Selected =
      (Pointer & 1u) ? InstructionMode::Thumb : InstructionMode::ARM;
  if (Pointer > UINT32_MAX || Mode != Selected ||
      (Mode == InstructionMode::ARM && Pointer % arm::kInsnSize))
    return std::nullopt;
  const va_t Target = clearThumbBit(Pointer);
  if (Img.instructionModeAt(Target, Mode) != Mode)
    return std::nullopt;
  return Target;
}

namespace {

// ARMv4T lacks BLX. In ARM state MOV lr,pc immediately before BX
// writes the address of the instruction following BX into lr.
std::optional<va_t> linkedExchange(const BinaryImage &Img, va_t At) {
  constexpr auto Width = branch::ArmInstructionBytes;
  constexpr auto Prefix = 2 * Width;
  if (At < Prefix || At % Width)
    return std::nullopt;
  const auto *Bytes = Img.readVA(At - Prefix, Prefix + Width);
  if (!Bytes ||
      !branch::ArmSetLinkFromPC.matches(readLE<uint32_t>(Bytes + Width)))
    return std::nullopt;
  const auto Jump = readLE<uint32_t>(Bytes + Prefix);
  if (!branch::ArmBranchExchangeRegister.matches(Jump))
    return std::nullopt;
  const auto Register = branch::ArmExchangeRegister.extract(Jump);
  const auto Producer = readLE<uint32_t>(Bytes);
  if (Register > (armreg::R12 - armreg::R0) / sizeof(uint32_t) ||
      branch::ArmAddressRegister.extract(Producer) != Register)
    return std::nullopt;

  // The PC read by the producer is exactly the address of BX.
  const uint32_t PC = static_cast<uint32_t>(At);
  uint32_t Pointer;
  if (branch::ArmLoadLiteralWord.matches(Producer)) {
    const auto Delta = branch::ArmLoadImm12.extract(Producer);
    const uint32_t Literal =
        branch::ArmPositiveOffset.extract(Producer) ? PC + Delta : PC - Delta;
    const auto Word = literalWord(Img, Literal, /*RequireFixed=*/true);
    if (!Word)
      return std::nullopt;
    Pointer = *Word;
  } else if (branch::ArmAddPCImmediate.matches(Producer) ||
             branch::ArmSubtractPCImmediate.matches(Producer)) {
    const uint32_t Delta =
        llvm::rotr(branch::ArmModifiedImm8.extract(Producer),
                   2 * branch::ArmModifiedRotation.extract(Producer));
    Pointer =
        branch::ArmAddPCImmediate.matches(Producer) ? PC + Delta : PC - Delta;
  } else {
    return std::nullopt;
  }
  const auto State =
      (Pointer & 1u) ? InstructionMode::Thumb : InstructionMode::ARM;
  if (auto Target = armExchangeTarget(Img, Pointer, State))
    if (Img.isCodeRange(*Target,
                        (Pointer & 1u) ? arm::kThumbInsnSize : arm::kInsnSize))
      return Target;
  return std::nullopt;
}

} // namespace

// Mode discovery keeps every known side entrance to raw code at a span
// boundary. A proof over adjacent instructions may not cross one.
static const ARMCodeRegion *rawARMSpan(const BinaryImage &Img, va_t Begin,
                                       ARMCodeRegionKind Kind) {
  if (Img.Arch != Arch::ARM || Img.Format != BinaryFormat::Raw ||
      !Img.ARMReachabilityConstrained)
    return nullptr;
  const auto &Regions = Img.ARMReachableCodeRegions;
  const auto It = llvm::upper_bound(
      Regions, Begin, [](va_t Address, const ARMCodeRegion &Region) {
        return Address < Region.Start;
      });
  if (It == Regions.begin())
    return nullptr;
  const auto &Region = *std::prev(It);
  return Region.Kind == Kind && Begin < Region.End ? &Region : nullptr;
}

std::optional<va_t> armLinkedExchangeTarget(const BinaryImage &Img, va_t Entry,
                                            va_t At) {
  if (Img.Arch != Arch::ARM || Img.Format != BinaryFormat::Raw ||
      !Img.ARMReachabilityConstrained || At < branch::ArmPCOffset ||
      Img.instructionModeAt(At + arm::kInsnSize) != InstructionMode::ARM)
    return std::nullopt;
  const va_t Begin = At - branch::ArmPCOffset;
  if (Begin < Entry && Entry <= At)
    return std::nullopt;
  const auto *Span = rawARMSpan(Img, Begin, ARMCodeRegionKind::ARM);
  if (!Span || Span->End - Begin < branch::ArmPCOffset + arm::kInsnSize)
    return std::nullopt;
  const auto Target = linkedExchange(Img, At);
  if (!Target || !Img.ARMVeneerTargets.count(*Target))
    return std::nullopt;
  return Target;
}

namespace {

// Thumb-1 arithmetic cannot store through an alias, adjust SP, write LR
// or transfer control. ADD r7,sp,#imm likewise only defines r7.
bool thumbFrameSafe(uint16_t Word) {
  return branch::ThumbLowImmediate.matches(Word) ||
         branch::ThumbLowALU.matches(Word) ||
         branch::ThumbFrameBase.matches(Word);
}

// Prove a return at BX. When checking a BL destination, require the
// entire destination span to be a leaf. This bounds the depth to one
// and rules out callees that overwrite the caller's saved link.
bool checkThumbLink(const BinaryImage &Img, va_t Entry, std::optional<va_t> BX,
                    size_t &Budget) {
  constexpr size_t Half = arm::kThumbInsnSize;
  const auto *Span = rawARMSpan(Img, Entry, ARMCodeRegionKind::Thumb);
  if (!Span || Entry % Half || Span->End - Entry < Half)
    return false;
  const va_t At = BX.value_or(Span->End - Half);
  if (At < Entry || At > Span->End - Half || At % Half ||
      (At - Entry) / Half >= Budget)
    return false;
  const size_t Length = At - Entry;
  Budget -= Length / Half + 1;
  const auto *Bytes = Img.readVA(Entry, Length + Half);
  if (!Bytes)
    return false;
  const auto Read = [&](size_t I) { return readLE<uint16_t>(Bytes + I); };
  const auto Jump = Read(Length);
  const auto Save = Read(0);
  if (!branch::ThumbPushWithLink.matches(Save)) {
    if (BX || !branch::ThumbReturnLR.matches(Jump))
      return false;
    for (size_t I = 0; I < Length; I += Half)
      if (!thumbFrameSafe(Read(I)))
        return false;
    return true;
  }
  const auto Reg = branch::ThumbExchangeSource.extract(Jump);
  if (Length < 2 * Half || !branch::ThumbBranchExchangeRegister.matches(Jump) ||
      Reg >= branch::ThumbStackRegisters.Width)
    return false;
  const auto Pop = Read(Length - Half);
  if (!branch::ThumbPopLow.matches(Pop) ||
      branch::ThumbStackRegisters.extract(Pop) != (1u << Reg))
    return false;
  // The saved LR is above the saved low registers. Require the matching
  // restore before the single-register POP that feeds BX.
  size_t End = Length - Half;
  const auto Low = branch::ThumbStackRegisters.extract(Save);
  if (Low) {
    if (End < 2 * Half)
      return false;
    End -= Half;
    const auto Restore = Read(End);
    if (!branch::ThumbPopLow.matches(Restore) ||
        branch::ThumbStackRegisters.extract(Restore) != Low)
      return false;
  }
  for (size_t I = Half; I < End; I += Half) {
    if (thumbFrameSafe(Read(I)))
      continue;
    if (!BX || End - I < 2 * Half ||
        !branch::ThumbWideBranchHigh.matches(Read(I)) ||
        !branch::Thumb1LinkLow.matches(Read(I + Half)))
      return false;
    const auto BL =
        decodeDirectBranch(Arch::ARM, InstructionMode::Thumb, Bytes + I,
                           End - I, Entry + I, {.Calls = true});
    if (!BL || BL->Length != 2 * Half || !BL->TargetIsThumb || !BL->target() ||
        !checkThumbLink(Img, *BL->target(), std::nullopt, Budget))
      return false;
    I += Half;
  }
  return true;
}

} // namespace

bool thumbPopsSavedLink(const BinaryImage &Img, va_t Entry, va_t At) {
  size_t Budget = limits::loader::kThumbSavedLinkHalfwords;
  return checkThumbLink(Img, Entry, At, Budget);
}
void recordARMCodePointerMode(BinaryImage &Img, uint64_t Pointer,
                              ARMCodePointerUse Use) {
  if (Img.Arch != Arch::ARM || Img.IsRelocatable || Pointer > UINT32_MAX)
    return;
  const bool Thumb = (Pointer & 1u) != 0;
  if (!Thumb && Use == ARMCodePointerUse::Stored)
    return;
  const va_t Address = clearThumbBit(static_cast<va_t>(Pointer));
  const InstructionMode Mode =
      Thumb ? InstructionMode::Thumb : InstructionMode::ARM;
  const uint64_t Width = Thumb ? 2 : 4;
  if (!Img.isCodeRange(Address, Width) || !Img.readVA(Address, Width))
    return;
  // Without a section table a whole executable segment reads as code,
  // including any read-only data the linker placed in it, and a pointer to
  // an odd byte of a string there has bit 0 set too.
  if (Use == ARMCodePointerUse::Stored && !Img.getSectionFor(Address))
    return;
  const auto Contradiction = [&](llvm::StringRef What) {
    if (Use == ARMCodePointerUse::Called)
      Img.addLoadDiagnostic(
          "elf.arm_code_pointer_mode",
          "the " + std::string(Thumb ? "Thumb" : "ARM") + " code called at 0x" +
              llvm::utohexstr(Address) + " contradicts " + What.str());
  };
  // `blx` to an ARM address with bit 1 set is unpredictable.
  if ((Address & (Width - 1)) != 0)
    return Contradiction("the alignment of ARM code");
  if (Img.ARMRequiredMode != InstructionMode::Default &&
      Img.ARMRequiredMode != Mode)
    return Contradiction("the image's required instruction state");
  if (const ARMCodeRegion *Region = Img.armMappingRegionAt(Address)) {
    if (Region->Kind !=
        (Thumb ? ARMCodeRegionKind::Thumb : ARMCodeRegionKind::ARM))
      Contradiction("its mapping symbol");
    return;
  }
  const auto [Existing, Inserted] =
      Img.ARMCodeModeEntries.try_emplace(Address, Mode);
  if (!Inserted && Existing->second != Mode)
    Contradiction("the mode its symbol or the entry point states");
}

void recordARMStoredCodePointerModes(BinaryImage &Img) {
  if (Img.Arch != Arch::ARM || Img.IsRelocatable)
    return;
  for (const BaseRelocation &Slot : Img.BaseRelocations)
    if (const uint8_t *Bytes = Img.readVA(Slot.Address, sizeof(uint32_t)))
      recordARMCodePointerMode(Img, readLE<uint32_t>(Bytes),
                               ARMCodePointerUse::Stored);
}

void addCortexMStoredCodePointers(BinaryImage &Img) {
  if (Img.Arch != Arch::ARM || !Img.ARMMicrocontrollerProfile ||
      Img.IsRelocatable)
    return;
  const auto Halfword = [&](va_t Address) -> std::optional<uint16_t> {
    const uint8_t *Bytes = Img.readVA(Address, 2);
    return Bytes ? std::optional<uint16_t>(readLE<uint16_t>(Bytes))
                 : std::nullopt;
  };
  const auto Word = [&](va_t Address) -> std::optional<uint32_t> {
    const uint8_t *Bytes = Img.readVA(Address, 4);
    return Bytes ? std::optional<uint32_t>(readLE<uint32_t>(Bytes))
                 : std::nullopt;
  };
  // The code a word names: its address without the Thumb bit, in a section
  // of code, where neither erased nor blank flash starts.
  const auto Points = [&](va_t Slot) -> std::optional<va_t> {
    const std::optional<uint32_t> Value = Word(Slot);
    if (!Value || !(*Value & 1u))
      return std::nullopt;
    const va_t Target = *Value & ~uint32_t(1);
    const Section *Code = Img.getSectionFor(Target);
    const std::optional<uint16_t> First = Halfword(Target);
    if (!Code || !Code->isExecutable() || !First || *First == 0 ||
        *First == 0xffff)
      return std::nullopt;
    return Target;
  };
  // The literals the code loads, LDR (literal) in its 16- and 32-bit forms,
  // and the tables of its indexed loads of the PC (`ldr.w pc, [rN, rM, lsl
  // #2]`): the words that follow one, as far as they name code.
  llvm::DenseSet<va_t> Loaded, JumpTables;
  for (const Section &Sec : Img.Sections) {
    if (!Sec.isExecutable() || Sec.Size < 2 || !Img.readVA(Sec.VA, Sec.Size))
      continue;
    const va_t End = Sec.VA + Sec.Size;
    for (va_t At = Sec.VA & ~va_t(1); At + 2 <= End; At += 2) {
      const uint16_t High = *Halfword(At);
      const va_t PC = (At + 4) & ~va_t(3);
      if ((High & 0xf800) == 0x4800) {
        Loaded.insert(PC + (High & 0xffu) * 4);
      } else if (At + 4 <= End && (High & 0xff7f) == 0xf85f) {
        const va_t Offset = *Halfword(At + 2) & 0xfffu;
        if (High & 0x80)
          Loaded.insert(PC + Offset);
        else if (Offset <= PC)
          Loaded.insert(PC - Offset);
      } else if (At + 4 <= End && (High & 0xfff0) == 0xf850 &&
                 (*Halfword(At + 2) & 0xffc0) == 0xf000) {
        for (va_t Slot = llvm::alignTo(At + 4, 4);
             Slot + 4 <= End && Points(Slot); Slot += 4)
          JumpTables.insert(Slot);
      }
    }
  }
  // What a function follows: the start of its section, the end of other
  // code, a literal pool, or padding.
  const auto FollowsEnd = [&](va_t Target) {
    const Section *Code = Img.getSectionFor(Target);
    if (Target < Code->VA + 2)
      return true;
    const std::optional<uint16_t> Last = Halfword(Target - 2);
    if (!Last)
      return false;
    if (*Last == 0x4770 || (*Last & 0xff87) == 0x4700 ||
        (*Last & 0xff00) == 0xbd00 || (*Last & 0xf800) == 0xe000 ||
        *Last == 0xbf00 || *Last == 0)
      return true;
    if (Target < Code->VA + 4)
      return false;
    const std::optional<uint16_t> First = Halfword(Target - 4);
    return First &&
           ((*First == 0xe8bd && (*Last & 0x8000)) ||
            (*First == 0xf85d && *Last == 0xfb04) ||
            ((*First & 0xf800) == 0xf000 && (*Last & 0xd000) == 0x9000) ||
            (Target % 4 == 0 && Loaded.count(Target - 4)));
  };
  llvm::DenseSet<va_t> Starts;
  for (const Symbol &Sym : Img.Symbols)
    if (Sym.IsFunc)
      Starts.insert(clearThumbBit(Sym.Addr));
  std::vector<va_t> Targets;
  for (const Section &Sec : Img.Sections) {
    if (!Sec.isReadable() || Sec.Size < 4 || !Img.readVA(Sec.VA, Sec.Size))
      continue;
    const va_t End = Sec.VA + Sec.Size;
    for (va_t Slot = llvm::alignTo(Sec.VA, 4); Slot + 4 <= End; Slot += 4) {
      const std::optional<va_t> Target = Points(Slot);
      if (!Target || JumpTables.count(Slot) || Starts.count(*Target))
        continue;
      const bool InTable = (Slot >= Sec.VA + 4 && Points(Slot - 4)) ||
                           (Slot + 8 <= End && Points(Slot + 4));
      if ((Loaded.count(Slot) || InTable) && FollowsEnd(*Target))
        Targets.push_back(*Target);
    }
  }
  llvm::sort(Targets);
  Targets.erase(std::unique(Targets.begin(), Targets.end()), Targets.end());
  for (const va_t Target : Targets) {
    auto Candidate = Symbol::makeFunc(Target);
    Candidate.IsBoundaryGuess = true;
    Img.Symbols.push_back(std::move(Candidate));
  }
}

namespace {
/// The guarded ranges of an image's exception call sites and their landing
/// pads, by range start.
struct CallSitePads {
  struct Site {
    va_t Begin = 0;
    va_t End = 0;
    va_t Pad = 0;
  };
  std::vector<Site> Sites;
  /// The longest guarded range, which bounds the search for the ranges an
  /// address lies in.
  va_t Longest = 0;

  explicit CallSitePads(const BinaryImage &Img) {
    for (const ExceptionFunction &Function : Img.ExceptionMetadata.Functions)
      if (Function.Itanium)
        for (const ItaniumCallSite &Call : Function.Itanium->CallSites)
          if (Call.LandingPadVA && Call.GuardedRange.isValid()) {
            Sites.push_back({Call.GuardedRange.Begin, Call.GuardedRange.End,
                             Call.LandingPadVA});
            Longest = std::max(Longest, Call.GuardedRange.size());
          }
    llvm::sort(Sites, [](const Site &Left, const Site &Right) {
      return Left.Begin < Right.Begin;
    });
  }

  /// Calls \p Visit with the pad of each call site guarding \p Address.
  template <typename Fn> void forEachPadAt(va_t Address, Fn Visit) const {
    auto It = std::upper_bound(
        Sites.begin(), Sites.end(), Address,
        [](va_t Value, const Site &Entry) { return Value < Entry.Begin; });
    while (It != Sites.begin()) {
      --It;
      if (Address - It->Begin >= Longest)
        break;
      if (Address < It->End)
        Visit(It->Pad);
    }
  }
};

using ModeAt = std::pair<va_t, InstructionMode>;

struct Disassemblers {
  csh ARM = 0;
  csh Thumb = 0;
  cs_insn *ARMInsn = nullptr;
  cs_insn *ThumbInsn = nullptr;
  ThumbITState ThumbState;
  ~Disassemblers() {
    if (ARMInsn)
      cs_free(ARMInsn, 1);
    if (ThumbInsn)
      cs_free(ThumbInsn, 1);
    if (ARM)
      cs_close(&ARM);
    if (Thumb)
      cs_close(&Thumb);
  }
};

std::string hexAddress(va_t Address) { return "0x" + llvm::utohexstr(Address); }

const char *modeName(InstructionMode Mode) {
  return Mode == InstructionMode::Thumb ? "Thumb" : "ARM";
}

ARMCodeRegionKind regionKind(InstructionMode Mode) {
  return Mode == InstructionMode::Thumb ? ARMCodeRegionKind::Thumb
                                        : ARMCodeRegionKind::ARM;
}

/// The bit of general-purpose register \p Reg in InstructionFacts::Written,
/// or zero for any other register.
uint16_t gprBit(unsigned Reg) {
  if (Reg >= ARM_REG_R0 && Reg <= ARM_REG_R12)
    return uint16_t(1u << (Reg - ARM_REG_R0));
  switch (Reg) {
  case ARM_REG_SP:
    return uint16_t(1u << 13);
  case ARM_REG_LR:
    return uint16_t(1u << 14);
  case ARM_REG_PC:
    return uint16_t(1u << 15);
  default:
    return 0;
  }
}

constexpr uint8_t kNoRegister = 0xff;

/// The number of general-purpose register \p Reg, or kNoRegister.
uint8_t gprIndex(unsigned Reg) {
  const uint16_t Bit = gprBit(Reg);
  return Bit ? static_cast<uint8_t>(llvm::countr_zero(Bit)) : kNoRegister;
}

/// What the walk reads of the instruction at one address, decoded in one
/// mode.  It depends on the bytes and the mode alone, so a pass that starts
/// again reads it instead of decoding the instruction again.
struct InstructionFacts {
  enum : uint16_t {
    // Decoded as Thumb.
    Thumb = 1u << 0,
    Call = 1u << 1,
    Jump = 1u << 2,
    Conditional = 1u << 3,
    // `blx #imm`: the target runs in the other instruction set.
    SwitchesMode = 1u << 4,
    // Stops discovery on the executing path, including a BIOS reset.
    Trap = 1u << 5,
    // A supervisor call may clobber registers. Linux svc #0 may exit.
    SupervisorCall = 1u << 6,
    WritesR7 = 1u << 7,
    // The value it gives r7, in R7, is known.
    KnownR7 = 1u << 8,
    ReadsLiteral = 1u << 9,
    LoadsWord = 1u << 10,
    AddsPC = 1u << 11,
    PopsPC = 1u << 12,
    UnknownWrites = 1u << 13,
    TakesAddress = 1u << 14,
  };
  /// The first non-negative immediate of a call or jump: its target.
  va_t Target = InvalidVA;
  /// Where the literal a PC-relative load reads starts, from the instruction.
  int32_t LiteralOffset = 0;
  uint32_t R7 = 0;
  /// The word a PC-relative load or ADR gives LoadedRegister.
  uint32_t LoadedWord = 0;
  uint16_t Flags = 0;
  /// The general-purpose registers it writes, as gprBit.
  uint16_t Written = 0;
  /// Two or four; zero where no instruction decodes.
  uint8_t Size = 0;
  uint8_t LiteralSize = 0;
  /// The registers, as gprIndex, a PC-relative word load writes and
  /// `add rN, pc` adds the PC to.
  uint8_t LoadedRegister = kNoRegister;
  uint8_t AddedRegister = kNoRegister;
  /// An unshifted MOV copies this register to LoadedRegister.
  uint8_t CopiedRegister = kNoRegister;
  uint8_t CalledRegister = kNoRegister;
  uint8_t ExchangeRegister = kNoRegister;

  bool has(uint16_t Flag) const { return (Flags & Flag) != 0; }
};

/// Thumb ADR and literal loads read the word-aligned PC.
uint32_t thumbADR(va_t Address, int32_t Offset) {
  return static_cast<uint32_t>((Address + branch::ThumbPCOffset) & ~va_t(3)) +
         static_cast<uint32_t>(Offset);
}

/// A bounded inline table can hide the only calls to indexed functions.
/// Retain the contiguous guard and address calculation while the decoder
/// has the operands. Only the CFG builder publishes jump tables.
struct InlineDispatch {
  enum class Step {
    Idle,
    Compare,
    ByteCompare,
    IndexGuard,
    ByteLoad,
    ByteAdd,
    Guard,
    Reload,
    Address,
    Load,
    Add,
    Exchange
  };
  enum class Slots { Relative, Addresses, Branches, Bytes };
  Slots Kind = Slots::Relative;
  Step Expected = Step::Idle;
  InstructionMode Mode = InstructionMode::Default;
  va_t Next = InvalidVA;
  va_t Begin = 0, Default = 0, Table = 0;
  unsigned Index = 0, Base = 0, Count = 0;
  va_t Pointer = InvalidVA;
  int32_t SpillOffset = 0;

  static bool wordScale(const cs_arm_op &Operand) {
    return Operand.shift.type == ARM_SFT_LSL &&
           Operand.shift.value == llvm::Log2_32(sizeof(uint32_t));
  }

  // An ARM-state byte table counts instructions from the PC of the
  // final ADD. Its base comes either from ADR or a PC-relative literal.
  // Consume the base directly before CMP or directly after BHI.
  bool byteBase(const cs_insn &Insn, const InstructionFacts &F) {
    const auto &Arm = Insn.detail->arm;
    const auto &Dst = Arm.operands[0];
    if (Insn.detail->writeback || Arm.update_flags || Dst.reg == ARM_REG_PC ||
        Dst.reg == ARM_REG_SP)
      return false;
    Pointer = InvalidVA;
    if (F.has(InstructionFacts::LoadsWord) &&
        F.has(InstructionFacts::ReadsLiteral)) {
      Pointer = Insn.address + static_cast<va_t>(F.LiteralOffset);
      Table = F.LoadedWord;
    } else if ((Insn.id == ARM_INS_ADD || Insn.id == ARM_INS_SUB) &&
               Arm.op_count == 3 && Arm.operands[1].type == ARM_OP_REG &&
               Arm.operands[1].reg == ARM_REG_PC &&
               Arm.operands[2].type == ARM_OP_IMM) {
      const auto Offset = static_cast<uint32_t>(Arm.operands[2].imm);
      const auto PC = static_cast<uint32_t>(Insn.address + branch::ArmPCOffset);
      Table = Insn.id == ARM_INS_ADD ? PC + Offset : PC - Offset;
    } else {
      return false;
    }
    Base = Dst.reg;
    return true;
  }

  bool byteLoad(const cs_insn &Insn) {
    const auto &Arm = Insn.detail->arm;
    const auto &Dst = Arm.operands[0];
    const auto &Src = Arm.operands[1];
    if (Insn.id != ARM_INS_LDRB || Insn.detail->writeback ||
        Arm.op_count != 2 || Dst.reg == ARM_REG_PC || Dst.reg == ARM_REG_SP ||
        Base == ARM_REG_INVALID || Base == Index || Index == ARM_REG_PC ||
        Index == ARM_REG_SP || Src.type != ARM_OP_MEM || Src.mem.base != Base ||
        Src.mem.index != Index || Src.subtracted || Src.mem.scale < 0 ||
        Src.mem.disp || Src.shift.type != ARM_SFT_INVALID)
      return false;
    Index = Dst.reg;
    Expected = Step::ByteAdd;
    return true;
  }

  // A32 reads PC two words ahead. The word after the transfer is the
  // default branch. On LS the value just compared selects a word at PC.
  bool indexedPC(const cs_insn &Insn) {
    const auto &Arm = Insn.detail->arm;
    if (Arm.cc != ARMCC_LS || Arm.update_flags || Insn.detail->writeback ||
        Arm.op_count < 2 || Arm.operands[0].type != ARM_OP_REG ||
        Arm.operands[0].reg != ARM_REG_PC || Index == ARM_REG_PC ||
        Index == ARM_REG_SP)
      return false;
    const auto &Src = Arm.operands[1];
    if (Insn.id == ARM_INS_LDR && Arm.op_count == 2 && Src.type == ARM_OP_MEM &&
        Src.mem.base == ARM_REG_PC && Src.mem.index == Index &&
        !Src.subtracted && Src.mem.scale >= 0 && !Src.mem.disp &&
        wordScale(Src)) {
      Kind = Slots::Addresses;
    } else if (Insn.id == ARM_INS_ADD && Arm.op_count == 3 &&
               Src.type == ARM_OP_REG && Src.reg == ARM_REG_PC &&
               Arm.operands[2].type == ARM_OP_REG &&
               Arm.operands[2].reg == Index && wordScale(Arm.operands[2])) {
      Kind = Slots::Branches;
    } else {
      return false;
    }
    Table = Insn.address + branch::ArmPCOffset;
    return true;
  }

  bool observe(const cs_insn &Insn, const InstructionFacts &F,
               InstructionMode State) {
    const cs_arm &Arm = Insn.detail->arm;
    const auto &Dst = Arm.operands[0];
    const auto &Src = Arm.operands[1];
    const auto At = Insn.address;
    const auto Previous = At == Next && Mode == State ? Expected : Step::Idle;
    Expected = Step::Idle;
    Next = At + Insn.size;
    if (Previous == Step::Guard || Previous == Step::IndexGuard) {
      if (State == InstructionMode::ARM && indexedPC(Insn)) {
        // A preceding literal may form a byte table base, but an indexed
        // PC transfer needs only the comparison and its own PC.
        Begin = At - arm::kInsnSize;
        return true;
      }
      if (Insn.id == ARM_INS_B && Arm.cc == ARMCC_HI && F.Target != InvalidVA &&
          F.Target > Next) {
        Default = F.Target;
        if (Previous == Step::IndexGuard)
          Expected = Step::ByteLoad;
        else
          Expected =
              Mode == InstructionMode::ARM ? Step::Reload : Step::Address;
      }
      return false;
    }
    if (F.has(InstructionFacts::Conditional) || !Arm.op_count ||
        Dst.type != ARM_OP_REG)
      return false;
    if (Previous == Step::ByteAdd) {
      Kind = Slots::Bytes;
      const auto &Offset = Arm.operands[2];
      return Insn.id == ARM_INS_ADD && Arm.op_count == 3 && !Arm.update_flags &&
             Dst.reg == ARM_REG_PC && Src.type == ARM_OP_REG &&
             Src.reg == ARM_REG_PC && Offset.type == ARM_OP_REG &&
             Offset.reg == Index && wordScale(Offset);
    }
    if (Previous == Step::ByteLoad && byteLoad(Insn))
      return false;
    if (State == InstructionMode::ARM &&
        (Previous == Step::Idle || Previous == Step::ByteCompare ||
         (Previous == Step::ByteLoad && Base == ARM_REG_INVALID)) &&
        byteBase(Insn, F)) {
      Mode = State;
      if (Previous == Step::ByteLoad) {
        Expected = Step::ByteLoad;
      } else {
        Begin = At;
        Expected = Step::ByteCompare;
      }
      return false;
    }
    if (Previous == Step::Exchange)
      return Insn.id == ARM_INS_BX && Arm.op_count == 1 && Dst.reg == Base &&
             Next == Table;
    if (Previous == Step::Add && State == InstructionMode::ARM) {
      const auto &Offset = Arm.operands[2];
      return Insn.id == ARM_INS_ADD && !Arm.update_flags && Arm.op_count == 3 &&
             Dst.reg == ARM_REG_PC && Src.type == ARM_OP_REG &&
             Src.reg == Base && Offset.type == ARM_OP_REG &&
             Offset.reg == Index && Offset.shift.type == ARM_SFT_INVALID &&
             Next == Table;
    }
    if (Previous == Step::Address && State == InstructionMode::ARM) {
      const auto &Offset = Arm.operands[2];
      if (Insn.id == ARM_INS_ADD && Arm.op_count == 3 && Dst.reg != Index &&
          Src.type == ARM_OP_REG && Src.reg == ARM_REG_PC &&
          Offset.type == ARM_OP_IMM && Offset.imm == arm::kInsnSize) {
        Base = Dst.reg;
        Table = At + branch::ArmPCOffset + Offset.imm;
        Expected = Step::Load;
      }
      return false;
    }
    if (Arm.op_count != 2)
      return false;
    // A32 can spill the selector directly before CMP and reload it into
    // a different register after BHI. No other instruction may intervene.
    if (State == InstructionMode::ARM && Src.type == ARM_OP_MEM &&
        Src.mem.base == ARM_REG_SP && Src.mem.index == ARM_REG_INVALID &&
        !Insn.detail->writeback && !Src.subtracted && Src.mem.disp >= 0 &&
        Src.mem.disp % sizeof(uint32_t) == 0) {
      if (Insn.id == ARM_INS_STR) {
        Mode = State;
        Begin = At;
        Index = Dst.reg;
        SpillOffset = Src.mem.disp;
        Expected = Step::Compare;
      } else if (Previous == Step::Reload && Insn.id == ARM_INS_LDR &&
                 Src.mem.disp == SpillOffset) {
        Index = Dst.reg;
        Expected = Step::Address;
      }
      return false;
    }
    if (const auto Guard = armIndexGuard(Insn)) {
      const bool Spilled = Previous == Step::Compare && Dst.reg == Index;
      Mode = State;
      Kind = Slots::Relative;
      if (Previous != Step::ByteCompare) {
        Base = ARM_REG_INVALID;
        Pointer = InvalidVA;
        if (!Spilled)
          Begin = At;
      }
      Index = Dst.reg;
      Count = Guard->Count;
      Expected = State == InstructionMode::ARM && !Spilled ? Step::IndexGuard
                                                           : Step::Guard;
    } else if (Previous == Step::Address && Insn.id == ARM_INS_ADR &&
               Src.type == ARM_OP_IMM && Dst.reg != Index) {
      Base = Dst.reg;
      Table = thumbADR(At, Src.imm);
      Expected = Step::Load;
    } else if (Previous == Step::Load && Insn.id == ARM_INS_LDR &&
               !Insn.detail->writeback && Dst.reg == Index &&
               Src.type == ARM_OP_MEM && Src.mem.base == Base &&
               Src.mem.index == Index && !Src.subtracted &&
               Src.mem.scale >= 0 && !Src.mem.disp && wordScale(Src)) {
      Expected = Step::Add;
    } else if (Previous == Step::Add && Insn.id == ARM_INS_ADD &&
               Dst.reg == Base && Src.type == ARM_OP_REG && Src.reg == Index &&
               Src.shift.type == ARM_SFT_INVALID) {
      Expected = Step::Exchange;
    }
    return false;
  }
};

/// The executable's entry can pass main through a GOT slot to the C library's
/// start routine, untagged even when the linker merged its unwind recipe.
/// Track the literals, ADR and register ADDs, the PC among them, feeding that
/// load until the first transfer. Only the startup ABI identifies the loaded
/// word as a function pointer, and only in the argument register the routine
/// takes main in: r0 for __libc_start_main, r2 for bionic's __libc_init.
struct EntryStartup {
  va_t Next = InvalidVA;
  /// Start routine veneers, by the argument register that takes main.
  std::map<va_t, unsigned> Routines;
  std::array<std::optional<uint32_t>, 16> Words{};
  /// The GOT slot each argument register was last loaded from.
  std::array<std::optional<va_t>, 4> Slots{};
  va_t Call = InvalidVA;
  va_t Main = InvalidVA;

  void observe(const BinaryImage &Img, const cs_insn &Insn,
               const InstructionFacts &F, InstructionMode Mode) {
    const cs_arm &Arm = Insn.detail->arm;
    Next = InvalidVA;
    if (F.has(InstructionFacts::Conditional))
      return;
    if (F.has(InstructionFacts::Call)) {
      const auto Routine = Routines.find(F.Target);
      if (Routine == Routines.end() || !Slots[Routine->second] ||
          !Img.CodePtrRelocSlots.count(*Slots[Routine->second]))
        return;
      const va_t Slot = *Slots[Routine->second];
      const auto *Sec = Img.getSectionFor(Slot);
      const auto *Bytes = Img.readVA(Slot, sizeof(uint32_t));
      if (Sec && Sec->Name == section_names::elf::Got && Bytes) {
        Call = Insn.address;
        Main = readLE<uint32_t>(Bytes);
      }
      return;
    }
    if (F.has(InstructionFacts::Jump | InstructionFacts::Trap) ||
        (F.Written & gprBit(ARM_REG_PC)))
      return;
    Next = Insn.address + F.Size;
    const auto Word = [&](unsigned Reg) -> std::optional<uint32_t> {
      const auto Index = gprIndex(Reg);
      return Index == kNoRegister ? std::nullopt : Words[Index];
    };
    // An instruction reads the PC as its own address plus 8 in ARM state
    // and plus 4 in Thumb state.
    const uint32_t PC = static_cast<uint32_t>(Insn.address) +
                        (Mode == InstructionMode::ARM ? 8 : 4);
    std::optional<uint32_t> Result;
    std::optional<va_t> Slot;
    uint8_t Dest = kNoRegister;
    if (Arm.op_count >= 2 && Arm.operands[0].type == ARM_OP_REG) {
      const auto &Op = Arm.operands[1];
      Dest = gprIndex(Arm.operands[0].reg);
      if (F.has(InstructionFacts::LoadsWord)) {
        Result = F.LoadedWord;
      } else if (F.has(InstructionFacts::AddsPC)) {
        if (F.AddedRegister < Words.size())
          if (const auto Added = Words[F.AddedRegister])
            Result = PC + *Added;
      } else if (Arm.op_count == 2 && Insn.id == ARM_INS_ADR &&
                 Op.type == ARM_OP_IMM) {
        Result = thumbADR(Insn.address, Op.imm);
      } else if (Insn.id == ARM_INS_ADD && Op.type == ARM_OP_REG &&
                 Op.shift.type == ARM_SFT_INVALID) {
        // ADD Rdn, Rm in Thumb state, ADD Rd, Rn, Rm in either.
        const auto &Last = Arm.operands[Arm.op_count - 1];
        const auto Left =
            Word(Arm.op_count == 2 ? Arm.operands[0].reg : Op.reg);
        const auto Right =
            Arm.op_count == 2 ? Word(Op.reg)
                              : (Arm.op_count == 3 && Last.type == ARM_OP_REG &&
                                         Last.shift.type == ARM_SFT_INVALID
                                     ? Word(Last.reg)
                                     : std::nullopt);
        if (Left && Right)
          Result = *Left + *Right;
      } else if (Arm.op_count == 2 && Insn.id == ARM_INS_LDR && Dest < 4 &&
                 Op.type == ARM_OP_MEM && !Insn.detail->writeback &&
                 !Op.subtracted && Op.mem.scale >= 0 &&
                 Op.shift.type == ARM_SFT_INVALID && !Op.mem.disp) {
        const auto Base = Word(Op.mem.base), Index = Word(Op.mem.index);
        if (Base && Index)
          Slot = *Base + *Index;
      }
    }
    for (size_t I = 0; I < Words.size(); ++I)
      if (F.Written & (1u << I)) {
        Words[I].reset();
        if (I < Slots.size())
          Slots[I].reset();
      }
    if (Dest != kNoRegister && (F.Written & (1u << Dest))) {
      Words[Dest] = Result;
      if (Dest < Slots.size())
        Slots[Dest] = Slot;
    }
  }
};

/// Where the facts of an instruction are kept.  Most instructions do nothing
/// the walk follows besides writing registers, and their facts fit in the
/// slot itself; the others are kept in a list the slot indexes.  A zero slot
/// has no facts yet.
namespace fact_slot {
constexpr uint32_t Inline = 1u << 31;
constexpr uint32_t InlineThumb = 1u << 30;
constexpr uint32_t InlineWide = 1u << 29;
constexpr uint32_t InlineConditional = 1u << 28;
// No instruction decodes there.
constexpr uint32_t InlineInvalid = 1u << 27;
constexpr uint16_t InlineFlags =
    InstructionFacts::Thumb | InstructionFacts::Conditional;

bool fitsInline(const InstructionFacts &F) {
  return (F.Flags & ~InlineFlags) == 0;
}

uint32_t encode(const InstructionFacts &F) {
  uint32_t Slot = Inline | F.Written;
  if (F.has(InstructionFacts::Thumb))
    Slot |= InlineThumb;
  if (F.has(InstructionFacts::Conditional))
    Slot |= InlineConditional;
  if (F.Size == 0)
    Slot |= InlineInvalid;
  else if (F.Size == 4)
    Slot |= InlineWide;
  return Slot;
}

InstructionFacts decode(uint32_t Slot) {
  InstructionFacts F;
  F.Written = static_cast<uint16_t>(Slot);
  if (Slot & InlineThumb)
    F.Flags |= InstructionFacts::Thumb;
  if (Slot & InlineConditional)
    F.Flags |= InstructionFacts::Conditional;
  if (!(Slot & InlineInvalid))
    F.Size = (Slot & InlineWide) ? 4 : 2;
  return F;
}
} // namespace fact_slot

/// Per-halfword state of the code the walk reaches, in pages allocated as it
/// reaches them.  Every ARM and Thumb instruction starts on a halfword and is
/// two or four bytes long, so one entry per halfword describes them all.
class HalfwordMap {
public:
  /// What the current pass decoded at a halfword.
  enum : uint8_t {
    // An instruction starts here.
    Start = 1u << 0,
    // It was decoded as Thumb.
    ThumbStart = 1u << 1,
    // It is four bytes long.
    Wide = 1u << 2,
    // An `svc #0` its path knew to call exit or exit_group.
    Exits = 1u << 3,
  };

  /// One plus the index of the facts of the instruction at \p Address in the
  /// mode first decoded there, or zero before it is decoded.
  uint32_t &factSlot(va_t Address) {
    return page(Address).FactSlots[index(Address)];
  }
  uint32_t factSlotIfAny(va_t Address) {
    const Page *P = find(Address);
    return P ? P->FactSlots[index(Address)] : 0;
  }

  /// What the current pass decoded at \p Address, which starts an
  /// instruction only when even.
  uint8_t decoded(va_t Address) {
    if (Address & 1)
      return 0;
    const Page *P = find(Address);
    return P ? P->Decoded[index(Address)] : 0;
  }
  uint8_t &decodedRef(va_t Address) {
    return page(Address).Decoded[index(Address)];
  }

  void clearDecoded() {
    for (auto &Entry : Pages)
      Entry.second->Decoded.fill(0);
  }

  /// Calls \p Visit with the address and state of every instruction the
  /// current pass decoded, in address order.
  template <typename Fn> void forEachDecoded(Fn Visit) const {
    std::vector<va_t> Keys;
    Keys.reserve(Pages.size());
    for (const auto &Entry : Pages)
      Keys.push_back(Entry.first);
    llvm::sort(Keys);
    for (const va_t Key : Keys) {
      const Page &P = *Pages.find(Key)->second;
      for (size_t Index = 0; Index < kPageHalfwords; ++Index)
        if (P.Decoded[Index] & Start)
          Visit((Key << kPageShift) | (va_t(Index) << 1), P.Decoded[Index]);
    }
  }

private:
  static constexpr unsigned kPageShift = 12;
  static constexpr size_t kPageHalfwords = size_t(1) << (kPageShift - 1);
  struct Page {
    std::array<uint32_t, kPageHalfwords> FactSlots{};
    std::array<uint8_t, kPageHalfwords> Decoded{};
  };
  llvm::DenseMap<va_t, std::unique_ptr<Page>> Pages;
  va_t LastKey = InvalidVA;
  Page *Last = nullptr;

  static size_t index(va_t Address) {
    return static_cast<size_t>(Address >> 1) & (kPageHalfwords - 1);
  }
  Page *find(va_t Address) {
    const va_t Key = Address >> kPageShift;
    if (Key == LastKey)
      return Last;
    const auto It = Pages.find(Key);
    if (It == Pages.end())
      return nullptr;
    LastKey = Key;
    Last = It->second.get();
    return Last;
  }
  Page &page(va_t Address) {
    if (Page *P = find(Address))
      return *P;
    const va_t Key = Address >> kPageShift;
    std::unique_ptr<Page> &Slot = Pages[Key];
    Slot = std::make_unique<Page>();
    LastKey = Key;
    Last = Slot.get();
    return *Last;
  }
};

InstructionMode decodedMode(uint8_t Bits) {
  return (Bits & HalfwordMap::ThumbStart) ? InstructionMode::Thumb
                                          : InstructionMode::ARM;
}

va_t decodedEnd(va_t Address, uint8_t Bits) {
  return Address + ((Bits & HalfwordMap::Wide) ? 4 : 2);
}

/// A compact EHABI recipe describes the frame in either instruction set.
/// Match a single low-register push, optionally below an r7-based frame.
/// An opaque operation or a partial recipe cannot establish an entry.
struct ThumbFrame {
  uint16_t Saved;
  uint32_t Locals;

  static std::optional<ThumbFrame> from(const ExceptionFunction &Fn) {
    if (!Fn.ARMEHABI || (Fn.Itanium && !Fn.Itanium->CallSites.empty()) ||
        Fn.Kind != RuntimeFunctionKind::Primary ||
        Fn.ParseStatus != ExceptionParseStatus::Complete ||
        (Fn.ARMEHABI->Kind != ARMEHABIEntryKind::InlineCompact &&
         Fn.ARMEHABI->Kind != ARMEHABIEntryKind::Compact))
      return std::nullopt;
    using Kind = UnwindOperationKind;
    llvm::ArrayRef<UnwindOperation> Ops(Fn.UnwindOperations);
    uint32_t Locals = 0;
    if (Ops.size() == 4 && Ops[0].Kind == Kind::SetStackPointerFromRegister &&
        Ops[0].RegisterMask == gprBit(ARM_REG_R7) &&
        Ops[1].Kind == Kind::AllocateStack && Ops[1].StackOffset > 0 &&
        llvm::isUInt<8>(Ops[1].StackOffset)) {
      Locals = Ops[1].StackOffset;
      Ops = Ops.drop_front(2);
    }
    if (Ops.size() != 2 || Ops[1].Kind != Kind::End ||
        (Ops[0].Kind != Kind::SaveRegisterPreIndexed &&
         Ops[0].Kind != Kind::SaveRegisterPairPreIndexed) ||
        Ops[0].RegisterClass != UnwindRegisterClass::GeneralPurpose)
      return std::nullopt;
    const uint32_t Mask = Ops[0].RegisterMask;
    const uint16_t LowSaved = gprBit(ARM_REG_R4) | gprBit(ARM_REG_R5) |
                              gprBit(ARM_REG_R6) | gprBit(ARM_REG_R7);
    if (!(Mask & LowSaved) || (Mask & ~(LowSaved | gprBit(ARM_REG_LR))) ||
        (Locals && !(Mask & gprBit(ARM_REG_R7))))
      return std::nullopt;
    return ThumbFrame{static_cast<uint16_t>(Mask), Locals};
  }
};

// A relocation that starts before the first byte can change it.
bool fixedDispatchBytes(const BinaryImage &Img, va_t Begin, va_t End,
                        const RelocationProvenanceIndex *Relocations) {
  constexpr auto Overhang = sizeof(uint32_t) - 1;
  const auto First = Begin < Overhang ? 0 : Begin - Overhang;
  const auto *Segment = Img.getSegmentFor(Begin);
  if (Begin >= End || End - 1 > UINT32_MAX || !Segment ||
      !Segment->isReadable() ||
      !rangeInBounds(Begin - Segment->VA, End - Begin, Segment->FileSz) ||
      Img.bytesBeforeELFHeaders(*Segment, Begin, End - Begin) != End - Begin)
    return false;
  for (const auto &Other : Img.Segments)
    if (&Other != Segment && Other.Size && Other.VA < End &&
        (Other.VA >= Begin || Begin - Other.VA < Other.Size))
      return false;
  return Img.readOnlyAfterRelocations(Begin, End - Begin) &&
         !hasRelocationProvenanceIn(Img, First, End, Relocations) &&
         !overlapsRuntimeCallablePointerSlot(Img, Begin, End - Begin,
                                             Relocations);
}

// The guard and the default must still describe the same immutable
// table. An ADD enters instructions at the indexed slots, an LDR reads
// data there. Validate the whole batch before retaining either evidence.
bool indexedCases(const BinaryImage &Img, const InlineDispatch &D,
                  std::vector<ModeAt> &Cases,
                  const RelocationProvenanceIndex *Relocations,
                  llvm::function_ref<bool(va_t)> Literal) {
  const va_t End = D.Table + D.Count * sizeof(uint32_t);
  const auto Bytes = End - D.Begin;
  const auto *Sec = Img.getSectionFor(D.Begin);
  const auto *Seg = Img.getSegmentFor(D.Begin);
  if (!Seg || Img.getSectionFor(End - 1) != Sec ||
      !fixedDispatchBytes(Img, D.Begin, End, Relocations))
    return false;
  // Absolute targets without fixups require a fixed load address.
  // Branch instructions move with the table.
  if (D.Kind == InlineDispatch::Slots::Addresses) {
    // A validated cartridge has fixed addresses even without a file
    // header naming the link address. Writable boot images fail the
    // fixed-byte check above.
    if (!Img.numbersAreAddresses() && !Img.ARMGameBoyAdvance)
      return false;
    const auto Entry = Img.ARMCodeModeEntries.lower_bound(D.Table);
    if (Entry != Img.ARMCodeModeEntries.end() && Entry->first < End)
      return false;
  }
  const auto *Data = Img.readVA(D.Begin, Bytes);
  if (!Data)
    return false;
  auto ValidTarget = [&](va_t Address) {
    return (Address < D.Begin || Address >= End) &&
           armExchangeTarget(Img, Address, D.Mode) &&
           Img.getSegmentFor(Address) == Seg &&
           Img.getSectionFor(Address) == Sec &&
           Img.isCodeRange(Address, arm::kInsnSize) &&
           Img.readVA(Address, arm::kInsnSize) && !Literal(Address);
  };
  auto Jump = [&](va_t Slot) {
    if (Img.instructionModeAt(Slot, D.Mode) != D.Mode ||
        !Img.isCodeRange(Slot, arm::kInsnSize) || Literal(Slot))
      return false;
    const auto B =
        decodeDirectBranch(Arch::ARM, D.Mode, Data + (Slot - D.Begin),
                           arm::kInsnSize, Slot, {.Jumps = true});
    const auto Target = B ? B->target() : std::nullopt;
    return Target && ValidTarget(*Target);
  };
  if (!Jump(D.Table - arm::kInsnSize))
    return false;
  for (va_t At = D.Table; At < End; At += sizeof(uint32_t)) {
    va_t Target = At;
    if (D.Kind == InlineDispatch::Slots::Branches) {
      if (!Jump(At))
        return false;
    } else {
      Target = readLE<uint32_t>(Data + (At - D.Begin));
      if (!ValidTarget(Target))
        return false;
    }
    Cases.emplace_back(Target, D.Mode);
  }
  return true;
}

} // namespace

bool supportsARMIndexedDispatch(const BinaryImage &Img) {
  return Img.Arch == Arch::ARM && !Img.IsRelocatable &&
         (Img.isELF() ||
          (Img.Format == BinaryFormat::Raw && Img.ARMGameBoyAdvance));
}

std::optional<ARMIndexGuard> armIndexGuard(const cs_insn &Compare) {
  if (!Compare.detail || Compare.id != ARM_INS_CMP)
    return std::nullopt;
  const auto &Arm = Compare.detail->arm;
  if (Arm.cc < ARMCC_AL || Arm.op_count != 2 ||
      Arm.operands[0].type != ARM_OP_REG || Arm.operands[1].type != ARM_OP_IMM)
    return std::nullopt;
  const auto Limit = Arm.operands[1].imm;
  if (Limit < static_cast<int>(limits::kMinJumpTableEntries - 1) ||
      Limit >= static_cast<int>(limits::kMaxJumpTableEntries))
    return std::nullopt;
  return ARMIndexGuard{Compare.address,
                       static_cast<unsigned>(Arm.operands[0].reg),
                       static_cast<unsigned>(Limit) + 1};
}

std::vector<va_t> armIndexedTargets(const BinaryImage &Img,
                                    const ARMIndexGuard &Guard,
                                    const cs_insn &Transfer) {
  if (!supportsARMIndexedDispatch(Img) || !Transfer.detail ||
      Transfer.size != arm::kInsnSize || Guard.Address > UINT32_MAX ||
      Guard.Address % arm::kInsnSize ||
      Transfer.address != Guard.Address + arm::kInsnSize ||
      Guard.Count < limits::kMinJumpTableEntries ||
      Guard.Count > limits::kMaxJumpTableEntries)
    return {};
  if (Img.Format == BinaryFormat::Raw) {
    const auto *Span = rawARMSpan(Img, Guard.Address, ARMCodeRegionKind::ARM);
    if (!Span || Span->End < Transfer.address + arm::kInsnSize)
      return {};
  }
  InlineDispatch D;
  D.Begin = Guard.Address;
  D.Mode = InstructionMode::ARM;
  D.Index = Guard.Register;
  D.Count = Guard.Count;
  if (!D.indexedPC(Transfer))
    return {};
  std::vector<ModeAt> Slots;
  if (!indexedCases(Img, D, Slots, Img.ARMRelocations.get(),
                    [](va_t) { return false; }))
    return {};
  std::vector<va_t> Targets;
  for (auto [Address, Mode] : Slots)
    Targets.push_back(Address);
  return Targets;
}

std::vector<va_t> armCartridgeTargets(const BinaryImage &Img, va_t Address,
                                      va_t Table, size_t Count, bool Branches) {
  constexpr auto Pair = 2 * arm::kInsnSize;
  if (!Img.ARMGameBoyAdvance || Table > UINT32_MAX ||
      Table < branch::ArmPCOffset + arm::kInsnSize || Table % arm::kInsnSize)
    return {};
  const va_t Transfer = Table - branch::ArmPCOffset;
  const va_t Begin = Transfer - arm::kInsnSize;
  if (Address < Transfer || Address - Transfer >= arm::kInsnSize)
    return {};
  const auto *Bytes = Img.readVA(Begin, Pair);
  Disassemblers Dec;
  if (!Bytes || cs_open(CS_ARCH_ARM, CS_MODE_ARM, &Dec.ARM) != CS_ERR_OK ||
      cs_option(Dec.ARM, CS_OPT_DETAIL, CS_OPT_ON) != CS_ERR_OK ||
      !(Dec.ARMInsn = cs_malloc(Dec.ARM)))
    return {};
  size_t Remaining = Pair;
  uint64_t At = Begin;
  auto Next = [&]() {
    return cs_disasm_iter(Dec.ARM, &Bytes, &Remaining, &At, Dec.ARMInsn);
  };
  if (!Next())
    return {};
  const auto Guard = armIndexGuard(*Dec.ARMInsn);
  if (!Guard || Guard->Count != Count || !Next() ||
      (Dec.ARMInsn->id == ARM_INS_ADD) != Branches)
    return {};
  return armIndexedTargets(Img, *Guard, *Dec.ARMInsn);
}

struct ARMModeDiscovery::State {
  BinaryImage &Img;
  const char *Format;
  Disassemblers Dec;
  EntryStartup Startup;
  InlineDispatch Dispatch;
  llvm::DenseMap<va_t, InlineDispatch> Dispatches;
  // The first instruction after an inline table, when a slot selects it.
  llvm::DenseSet<va_t> CasesAfterTables;
  bool FollowedDispatch = false;
  bool FollowTables = true;
  // A PC-relative load proves that what it reads is data: the literal pool a
  // function keeps after its code. The bytes after a call are code only when
  // the callee returns, and after one that does not, such as `bl abort`, the
  // pool follows; decoded as instructions, it runs across the code after it.
  // A path therefore stops where it would enter proven data. A pass that
  // finds literals it did not start with, and meets a conflict or decoded
  // across one of them, is repeated with every literal known from the start.
  // A conflict no new literal explains still fails.
  LiteralRanges Literals;
  // Nor does a path go on after a call to a routine that never returns: an
  // import or symbol the no-return list names, or a routine every decoded
  // path of which ends in a trap, an exiting system call, or such a call.
  // The bytes after the call belong to whatever follows -- often a routine in
  // the other instruction set.  A pass that proves routines no-return it did
  // not know of is repeated without the paths it followed past their calls.
  // A veneer names its import from its own instructions, which do not depend
  // on what the loader has recorded.  And a shared library's veneer for a
  // routine the library defines itself goes to that definition unless
  // another module interposes one, so the definition's own code settles
  // whether it returns: the throw helpers of a C++ runtime are no-return
  // without being on any list.
  std::optional<libc::NoReturnTargetIndex> NamedNoReturn;
  std::set<va_t> NoReturnVeneers;
  std::map<va_t, va_t> VeneerDefinitions;
  std::set<va_t> InferredNoReturn;
  // What each pass decoded, one entry per instruction: a branch into an
  // instruction's interior is a conflict rather than code decoded from
  // there.  And the facts of every instruction any pass decoded.
  HalfwordMap Halfwords;
  size_t DecodedCount = 0;
  std::deque<InstructionFacts> Facts;
  // The fact slots of the second mode decoded at an address, by address.
  llvm::DenseMap<va_t, uint32_t> OtherModeFactSlots;
  std::map<va_t, InstructionMode> LiteralTransferCandidates;
  // A tagged PIC address states Thumb. An untagged one needs independent
  // evidence of a function entry before the walk can follow it as ARM.
  std::set<CodeKey> TakenAddresses;
  std::optional<RelocationProvenanceIndex> Relocations;
  std::set<CodeKey> Entries;
  // The first conflict of a pass, which fails only if the pass found no
  // literal it did not start with.
  std::optional<std::string> Conflict;
  // The code that each path of a pass decoded, and for each conflict the
  // path that met it and the address it was met at. They are kept where a
  // conflict may cost only the entries it rests on.
  struct Path {
    va_t Begin, End;
    InstructionMode Mode;
  };
  struct Dispute {
    ModeAt Path;
    va_t At;
  };
  bool KeepsPaths = false;
  std::vector<Path> Paths;
  std::vector<Dispute> Disputes;
  bool FoundLiterals = false;
  // The branch each target was first reached from, for the diagnostics.
  std::map<ModeAt, va_t> Origins;
  // The landing pads a pass follows, once the exception tables are read.
  std::optional<CallSitePads> Pads;
  // Whether the discovery decoded the image and published what it reached.
  bool Published = false;

  // The owner's count of the instructions disassembled.
  size_t &Disassembled;

  State(BinaryImage &Image, size_t &DisassembledCount)
      : Img(Image),
        Format(Image.Format == BinaryFormat::MachO ? "macho" : "elf"),
        Disassembled(DisassembledCount) {}

  static constexpr size_t kMaxDiscoveredInstructions =
      ::neverd::limits::loader::kFunctionDiscoveryARMMaxDiscoveredInstructions;

  bool isNoReturn(va_t Target) const {
    if (const auto It = VeneerDefinitions.find(Target);
        It != VeneerDefinitions.end())
      Target = It->second;
    return InferredNoReturn.count(Target) || NoReturnVeneers.count(Target) ||
           NamedNoReturn->contains(Img, Target);
  }

  std::string from(va_t Start, InstructionMode Mode) const {
    const auto It = Origins.find({Start, Mode});
    return hexAddress(Start) +
           (It == Origins.end()
                ? std::string(", an entry")
                : ", the target of the branch at " + hexAddress(It->second));
  }

  /// A path from \p Start, in \p Mode, contradicts what is at \p At.
  void disagree(va_t Start, InstructionMode Mode, va_t At,
                llvm::function_ref<std::string()> Why) {
    if (!Conflict)
      Conflict = std::string(Format) + ": " + Why();
    if (KeepsPaths)
      Disputes.push_back({{Start, Mode}, At});
  }

  /// Those of \p Named, sorted entries, that a conflict of the last pass
  /// rests on: the path that met one goes back to them, or what it met does.
  std::vector<va_t> disputedAmong(llvm::ArrayRef<va_t> Named) {
    llvm::sort(Paths,
               [](const Path &A, const Path &B) { return A.Begin < B.Begin; });
    const auto PathWith = [&](va_t At) -> const Path * {
      const auto After = llvm::partition_point(
          Paths, [&](const Path &P) { return P.Begin <= At; });
      return After != Paths.begin() && At < std::prev(After)->End
                 ? &*std::prev(After)
                 : nullptr;
    };
    std::vector<va_t> Found;
    // Each path was reached from one that was decoded before it.
    const auto NoteEntryOf = [&](ModeAt Start) {
      while (true) {
        if (const auto Entry = Img.ARMCodeModeEntries.find(Start.first);
            Entry != Img.ARMCodeModeEntries.end() &&
            Entry->second == Start.second) {
          if (llvm::binary_search(Named, Start.first))
            Found.push_back(Start.first);
          return;
        }
        const auto Branch = Origins.find(Start);
        const Path *From =
            Branch != Origins.end() ? PathWith(Branch->second) : nullptr;
        if (!From)
          return;
        Start = {From->Begin, From->Mode};
      }
    };
    for (const Dispute &D : Disputes) {
      NoteEntryOf(D.Path);
      if (const auto Entry = Img.ARMCodeModeEntries.find(D.At);
          Entry != Img.ARMCodeModeEntries.end())
        NoteEntryOf(*Entry);
      else if (const Path *Other = PathWith(D.At))
        NoteEntryOf({Other->Begin, Other->Mode});
    }
    llvm::sort(Found);
    Found.erase(llvm::unique(Found), Found.end());
    return Found;
  }

  /// Forget what paths from an entry that is none have proved.
  void forget() {
    Literals = {};
    InferredNoReturn.clear();
  }

  llvm::Error open() {
    // An M-profile part's system instructions are its own.
    const cs_mode Thumb =
        Img.ARMMicrocontrollerProfile
            ? static_cast<cs_mode>(CS_MODE_THUMB | CS_MODE_MCLASS)
            : CS_MODE_THUMB;
    if (cs_open(CS_ARCH_ARM, CS_MODE_ARM, &Dec.ARM) != CS_ERR_OK ||
        cs_open(CS_ARCH_ARM, Thumb, &Dec.Thumb) != CS_ERR_OK ||
        cs_option(Dec.ARM, CS_OPT_DETAIL, CS_OPT_ON) != CS_ERR_OK ||
        cs_option(Dec.Thumb, CS_OPT_DETAIL, CS_OPT_ON) != CS_ERR_OK ||
        !(Dec.ARMInsn = cs_malloc(Dec.ARM)) ||
        !(Dec.ThumbInsn = cs_malloc(Dec.Thumb)))
      return llvm::make_error<llvm::StringError>(
          std::string(Format) +
              ": ARM mode discovery could not initialize the disassembler",
          llvm::inconvertibleErrorCode());
    NamedNoReturn.emplace(Img);
    std::unordered_map<std::string_view, va_t> Defined;
    for (const Symbol &Sym : Img.Symbols)
      if (Sym.IsFunc && !Sym.Name.empty() && Img.isCodeAddress(Sym.Addr))
        Defined.try_emplace(Sym.Name, Sym.Addr);
    for (const auto &[Veneer, Import] : elf_loader::findARMPLTVeneers(Img)) {
      const std::string &Name = Img.Imports[Import].Name;
      // A main the routine takes in a register; one passed on the stack is
      // not followed.
      if (const auto Parameter = libc::startRoutineMainParameter(Name);
          Img.Entry && Parameter && *Parameter < Startup.Slots.size()) {
        Startup.Routines.emplace(Veneer, *Parameter);
        Startup.Next = Img.Entry;
      }
      if (libc::isNoReturnFunction(Name))
        NoReturnVeneers.insert(Veneer);
      else if (const auto It = Defined.find(Name); It != Defined.end())
        VeneerDefinitions.emplace(Veneer, It->second);
    }
    return llvm::Error::success();
  }

  /// Decode the instruction at \p Cur of \p Seg in \p Mode.
  InstructionFacts decodeFacts(va_t Cur, InstructionMode Mode,
                               const Segment &Seg);

  bool slotIsThumb(uint32_t Slot) const {
    return (Slot & fact_slot::Inline)
               ? (Slot & fact_slot::InlineThumb) != 0
               : Facts[Slot - 1].has(InstructionFacts::Thumb);
  }

  InstructionFacts factsOf(uint32_t Slot) const {
    return (Slot & fact_slot::Inline) ? fact_slot::decode(Slot)
                                      : Facts[Slot - 1];
  }

  /// The facts of the instruction at \p Cur of \p Seg in \p Mode, decoded
  /// once; a zero Size where no instruction decodes.
  InstructionFacts factsAt(va_t Cur, InstructionMode Mode, const Segment &Seg) {
    const bool Thumb = Mode == InstructionMode::Thumb;
    uint32_t *Slot = &Halfwords.factSlot(Cur);
    if (*Slot) {
      if (slotIsThumb(*Slot) == Thumb)
        return factsOf(*Slot);
      Slot = &OtherModeFactSlots[Cur];
      if (*Slot)
        return factsOf(*Slot);
    }
    const InstructionFacts F = decodeFacts(Cur, Mode, Seg);
    if (fact_slot::fitsInline(F)) {
      *Slot = fact_slot::encode(F);
    } else {
      Facts.push_back(F);
      assert(Facts.size() < fact_slot::Inline && "fact slots overflow");
      *Slot = static_cast<uint32_t>(Facts.size());
    }
    return F;
  }

  /// The facts of an instruction a pass decoded.
  InstructionFacts decodedFacts(va_t Address, InstructionMode Mode) {
    const uint32_t Slot = Halfwords.factSlotIfAny(Address);
    assert(Slot && "a decoded instruction has facts");
    if (slotIsThumb(Slot) == (Mode == InstructionMode::Thumb))
      return factsOf(Slot);
    return factsOf(OtherModeFactSlots.lookup(Address));
  }

  /// What the instruction this pass decoded at \p Key does with control, or
  /// nothing when the pass decoded none there in that mode.
  std::optional<ControlStep> stepAt(const CodeKey &Key) {
    const uint8_t Bits = Halfwords.decoded(Key.first);
    if (!(Bits & HalfwordMap::Start) || decodedMode(Bits) != Key.second)
      return std::nullopt;
    const InstructionFacts F = decodedFacts(Key.first, Key.second);
    ControlStep Step;
    Step.Size = F.Size;
    Step.Target = F.Target;
    Step.Call = F.has(InstructionFacts::Call);
    Step.Jump = F.has(InstructionFacts::Jump);
    Step.Conditional = F.has(InstructionFacts::Conditional);
    Step.Leaves = (F.Written & gprBit(ARM_REG_PC)) && !Step.Call &&
                  Step.Target == InvalidVA;
    Step.Stops =
        F.has(InstructionFacts::Trap) || (Bits & HalfwordMap::Exits) != 0;
    return Step;
  }

  bool matchesThumbFrame(const ExceptionFunction &Fn, ThumbFrame Frame);
  llvm::Error followThumbFrames();

  // The padding scan runs between the two phases of mode discovery.
  // A final zero in a table or its alignment followed by a push can
  // make a case that saves LR around a call look like a new routine.
  // Use only the final paths. Preserve calls and independent entries.
  llvm::Error finish() {
    if (llvm::Error E = followThumbFrames())
      return E;
    if (!CasesAfterTables.empty())
      llvm::erase_if(Img.Symbols, [&](const Symbol &Sym) {
        return Sym.IsFunc && Sym.IsBoundaryGuess && !Sym.Size &&
               CasesAfterTables.contains(Sym.Addr) &&
               !Entries.count({Sym.Addr, InstructionMode::ARM}) &&
               !Img.ARMCodeModeEntries.count(Sym.Addr);
      });
    return llvm::Error::success();
  }

  /// Whether the words at \p Address read as the first instructions of an
  /// ARM routine: each decodes, in the section the first is in, up to one
  /// that does not go on to the next or to the bound. The procedure call
  /// standard leaves the condition flags undefined where a routine is
  /// entered, so the first instruction of one that is reached through a
  /// pointer does not test them; a word of data seldom reads as unconditional.
  bool startsARMRoutine(va_t Address) {
    const Section *Sec = Img.getSectionFor(Address);
    const Segment *Seg = Img.getSegmentFor(Address);
    if (!Sec || !Seg)
      return false;
    va_t Cur = Address;
    for (unsigned I = 0;
         I < ::neverd::limits::loader::
                 kFunctionDiscoveryARMPointedRoutineInstructions;
         ++I, Cur += arm::kInsnSize) {
      if (!Sec->contains(Cur) || !Img.isCodeRange(Cur, arm::kInsnSize) ||
          Literals.overlaps(Cur, Cur + arm::kInsnSize))
        return false;
      const InstructionFacts F = factsAt(Cur, InstructionMode::ARM, *Seg);
      if (F.Size != arm::kInsnSize || F.has(InstructionFacts::Trap))
        return false;
      const bool Conditional = F.has(InstructionFacts::Conditional);
      if (I == 0 && Conditional)
        return false;
      const bool Call = F.has(InstructionFacts::Call);
      if (!Conditional && (F.has(InstructionFacts::Jump) ||
                           ((F.Written & gprBit(ARM_REG_PC)) && !Call)))
        return true;
    }
    return true;
  }

  bool fixedBytes(va_t Source, size_t Size) {
    if (!Img.readOnlyAfterRelocations(Source, Size))
      return false;
    if (!Relocations)
      Relocations.emplace(Img);
    return !hasRelocationProvenanceIn(Img, Source, Source + Size,
                                      &*Relocations) &&
           !overlapsRuntimeCallablePointerSlot(Img, Source, Size,
                                               &*Relocations);
  }

  bool modeIndexedCases(const InlineDispatch &D, std::vector<ModeAt> &Cases) {
    if (!Relocations)
      Relocations.emplace(Img);
    return indexedCases(Img, D, Cases, &*Relocations, [&](va_t At) {
      return Literals.overlaps(At, At + arm::kInsnSize);
    });
  }

  // The bytes are unsigned instruction counts, not addresses. The
  // guarded ADD reads PC two words ahead even when the bytes are in
  // a different segment. Reject the entire table on one invalid case.
  bool byteCases(const InlineDispatch &D, std::vector<ModeAt> &Cases) {
    if (!Relocations)
      Relocations.emplace(Img);
    const auto *Seg = Img.getSegmentFor(D.Begin);
    const auto *Sec = Img.getSectionFor(D.Begin);
    const va_t End = D.Table + D.Count;
    if (!Seg || (D.Table < D.Next && D.Begin < End) ||
        (D.Pointer != InvalidVA &&
         (!Img.numbersAreAddresses() ||
          (D.Pointer < D.Next && D.Begin < D.Pointer + sizeof(uint32_t)) ||
          (D.Pointer < End && D.Table < D.Pointer + sizeof(uint32_t)))) ||
        !fixedDispatchBytes(Img, D.Begin, D.Next, &*Relocations) ||
        !fixedDispatchBytes(Img, D.Table, End, &*Relocations) ||
        (D.Pointer != InvalidVA &&
         !fixedDispatchBytes(Img, D.Pointer, D.Pointer + sizeof(uint32_t),
                             &*Relocations)))
      return false;
    const auto Entry = Img.ARMCodeModeEntries.lower_bound(D.Table);
    if (Entry != Img.ARMCodeModeEntries.end() && Entry->first < End)
      return false;
    const auto *Data = Img.readVA(D.Table, D.Count);
    if (!Data)
      return false;
    auto Valid = [&](va_t Target) {
      return armExchangeTarget(Img, Target, D.Mode) &&
             (Target + arm::kInsnSize <= D.Table || Target >= End) &&
             (Target < D.Begin || Target >= D.Next) &&
             Img.getSegmentFor(Target) == Seg &&
             Img.getSectionFor(Target) == Sec &&
             Img.isCodeRange(Target, arm::kInsnSize) &&
             Img.readVA(Target, arm::kInsnSize) &&
             !Literals.overlaps(Target, Target + arm::kInsnSize);
    };
    if (!Valid(D.Default))
      return false;
    const va_t PC = D.Next - arm::kInsnSize + branch::ArmPCOffset;
    for (unsigned I = 0; I < D.Count; ++I) {
      const va_t Target = PC + Data[I] * arm::kInsnSize;
      if (!Valid(Target))
        return false;
      Cases.emplace_back(Target, D.Mode);
    }
    return true;
  }

  bool relativeCases(const InlineDispatch &D, size_t Size,
                     std::vector<ModeAt> &Cases) {
    const auto *Sec = Img.getSectionFor(D.Begin);
    if (!Sec || !Sec->isExecutable() || !Sec->contains(D.Default) ||
        D.Table + Size >= D.Default || !fixedBytes(D.Table, Size))
      return false;
    const auto *Data = Img.readVA(D.Table, Size);
    if (!Data)
      return false;
    // Every slot must select same-mode code between the table and the default.
    // A single contrary word withdraws the whole batch.
    for (size_t I = 0; I < Size; I += sizeof(uint32_t)) {
      const auto Target =
          armExchangeTarget(Img, D.Table + readLE<uint32_t>(Data + I), D.Mode);
      if (!Target || *Target < D.Table + Size || *Target >= D.Default)
        return false;
      Cases.emplace_back(*Target, D.Mode);
    }
    return true;
  }

  void followDispatch(const InlineDispatch &D, va_t Branch,
                      std::deque<ModeAt> &Pending) {
    const bool Bytes = D.Kind == InlineDispatch::Slots::Bytes;
    const size_t Size = Bytes ? D.Count : D.Count * sizeof(uint32_t);
    std::vector<ModeAt> Cases;
    Cases.reserve(D.Count);
    const bool Valid = Bytes ? byteCases(D, Cases)
                       : D.Kind == InlineDispatch::Slots::Relative
                           ? relativeCases(D, Size, Cases)
                           : modeIndexedCases(D, Cases);
    if (!Valid)
      return;
    if (D.Kind != InlineDispatch::Slots::Branches)
      FoundLiterals |= Literals.insert(D.Table, D.Table + Size);
    const va_t After = llvm::alignTo(D.Table + Size, arm::kInsnSize);
    for (const auto &Case : Cases) {
      if ((Bytes || D.Kind == InlineDispatch::Slots::Addresses) &&
          Case.first == After)
        CasesAfterTables.insert(After);
      if (Origins.try_emplace(Case, Branch).second)
        Pending.push_back(Case);
    }
    FollowedDispatch = true;
  }

  /// Decode every path from \p Pending, adding to what earlier paths decoded.
  llvm::Error decodePaths(std::deque<ModeAt> &Pending,
                          const std::set<va_t> &FunctionStarts = {});

  /// Settle which routines return, each proof possibly enabling the next: a
  /// routine whose last call is to one just proven no-return is one too.
  /// Whether it proved any routine no-return it did not know of.
  bool settleNoReturn() {
    const auto StepAt = [this](const CodeKey &Key) { return stepAt(Key); };
    const auto NoReturn = [this](va_t Target) { return isNoReturn(Target); };
    bool FoundNoReturn = false;
    for (bool Changed = true; Changed;) {
      Changed = false;
      for (const CodeKey &Entry : Entries)
        if (!isNoReturn(Entry.first) && stepAt(Entry) &&
            !mayReturn(Entry, StepAt, Entries, NoReturn)) {
          InferredNoReturn.insert(Entry.first);
          Changed = FoundNoReturn = true;
        }
    }
    return FoundNoReturn;
  }

  /// Whether a pass decoded an instruction across a proven literal.
  bool decodedAcrossALiteral() {
    return Literals.any([&](va_t Begin, va_t End) {
      // An instruction that overlaps the literal starts at most a halfword
      // before it.
      for (va_t At = (Begin < 2 ? 0 : Begin - 2) & ~va_t(1); At < End; At += 2)
        if (const uint8_t Bits = Halfwords.decoded(At);
            (Bits & HalfwordMap::Start) && decodedEnd(At, Bits) > Begin)
          return true;
      return false;
    });
  }

  /// Every pass from the exact entries until one settles: a pass that found
  /// literals or no-return routines it did not start with is repeated.
  llvm::Error run(const std::set<va_t> &FunctionStarts = {}) {
    while (true) {
      Halfwords.clearDecoded();
      DecodedCount = 0;
      LiteralTransferCandidates.clear();
      TakenAddresses.clear();
      Entries.clear();
      CasesAfterTables.clear();
      Origins.clear();
      Conflict.reset();
      Paths.clear();
      Disputes.clear();
      FoundLiterals = false;
      std::deque<ModeAt> Pending;
      for (const auto &[Address, Mode] : Img.ARMCodeModeEntries)
        if (Mode == InstructionMode::ARM || Mode == InstructionMode::Thumb) {
          Entries.emplace(Address, Mode);
          Pending.emplace_back(Address, Mode);
        }
      if (llvm::Error E = decodePaths(Pending, FunctionStarts))
        return E;
      if (FoundLiterals && (Conflict || decodedAcrossALiteral()))
        continue;
      if (settleNoReturn())
        continue;
      if (Conflict)
        return llvm::make_error<llvm::StringError>(
            *Conflict, llvm::inconvertibleErrorCode());
      return llvm::Error::success();
    }
  }

  /// Publish what the passes decoded: the reachable regions, the image's mode
  /// and the exact entries the passes proved.
  void publish() {
    Img.ARMReachableCodeRegions.clear();
    Halfwords.forEachDecoded([&](va_t Address, uint8_t Bits) {
      const InstructionMode Reached = decodedMode(Bits);
      const ARMCodeRegion Region{Address, decodedEnd(Address, Bits),
                                 regionKind(Reached)};
      if (!Img.ARMReachableCodeRegions.empty() &&
          Img.ARMReachableCodeRegions.back().End == Region.Start &&
          // Keep side entrances visible to raw ARM sequence proofs. A
          // branch directly to MOV or BX may bypass its producer.
          (Img.Format != BinaryFormat::Raw ||
           (!Origins.count({Address, Reached}) &&
            !Entries.count({Address, Reached}))) &&
          Img.ARMReachableCodeRegions.back().Kind == Region.Kind)
        Img.ARMReachableCodeRegions.back().End = Region.End;
      else
        Img.ARMReachableCodeRegions.push_back(Region);
      if (Img.Mode == InstructionMode::Default)
        Img.Mode = Reached;
      else if (Img.Mode != Reached)
        Img.Mode = InstructionMode::MixedARMThumb;
    });
    const auto DecodedIn = [&](va_t Address, InstructionMode Mode) {
      const uint8_t Bits = Halfwords.decoded(Address);
      return (Bits & HalfwordMap::Start) && decodedMode(Bits) == Mode;
    };
    for (const auto &[Code, Mode] : TakenAddresses)
      if (DecodedIn(Code, Mode))
        Img.ARMCodeModeEntries.try_emplace(Code, Mode);
    for (const auto &[Target, Mode] : LiteralTransferCandidates)
      if (DecodedIn(Target, Mode)) {
        Img.ARMVeneerTargets.insert(Target);
        Img.ARMCodeModeEntries.try_emplace(Target, Mode);
      }
    Img.ARMReachabilityConstrained = true;
    Published = true;
  }
};

InstructionFacts ARMModeDiscovery::State::decodeFacts(va_t Cur,
                                                      InstructionMode Mode,
                                                      const Segment &Seg) {
  InstructionFacts F;
  if (Mode == InstructionMode::Thumb)
    F.Flags |= InstructionFacts::Thumb;
  ++Disassembled;
  const size_t Offset = static_cast<size_t>(Cur - Seg.VA);
  const uint8_t *Bytes = Seg.Data.data() + Offset;
  size_t Remaining = Seg.Data.size() - Offset;
  uint64_t DecodeAddress = Cur;
  const csh Handle = Mode == InstructionMode::Thumb ? Dec.Thumb : Dec.ARM;
  cs_insn *Insn = Mode == InstructionMode::Thumb ? Dec.ThumbInsn : Dec.ARMInsn;
  // Both instruction sets encode in two or four bytes.
  const bool Decoded =
      Mode == InstructionMode::Thumb
          ? Dec.ThumbState.decode(Handle, Insn, Bytes, Remaining, Cur)
          : cs_disasm_iter(Handle, &Bytes, &Remaining, &DecodeAddress, Insn);
  if (!Decoded || (Insn->size != 2 && Insn->size != 4))
    return F;
  F.Size = static_cast<uint8_t>(Insn->size);
  const auto HasGroup = [&](uint8_t Group) {
    for (uint8_t Index = 0; Index < Insn->detail->groups_count; ++Index)
      if (Insn->detail->groups[Index] == Group)
        return true;
    return false;
  };
  const bool IsCall = HasGroup(CS_GRP_CALL);
  const bool IsJump = HasGroup(CS_GRP_JUMP);
  if (IsCall)
    F.Flags |= InstructionFacts::Call;
  if (IsJump)
    F.Flags |= InstructionFacts::Jump;
  if (Insn->detail->arm.cc < ARMCC_AL || Insn->id == ARM_INS_CBZ ||
      Insn->id == ARM_INS_CBNZ)
    F.Flags |= InstructionFacts::Conditional;
  // A supervisor call's immediate is an argument, not a target.
  if ((IsCall || IsJump) && Insn->id != ARM_INS_SVC)
    for (uint8_t Index = 0; Index < Insn->detail->arm.op_count; ++Index) {
      const cs_arm_op &Op = Insn->detail->arm.operands[Index];
      if (Op.type != ARM_OP_IMM || Op.imm < 0)
        continue;
      F.Target = clearThumbBit(static_cast<va_t>(Op.imm));
      if (Insn->id == ARM_INS_BLX)
        F.Flags |= InstructionFacts::SwitchesMode;
      break;
    }
  if (IsCall && Insn->id == ARM_INS_BLX && Insn->detail->arm.op_count == 1 &&
      Insn->detail->arm.operands[0].type == ARM_OP_REG)
    F.CalledRegister = gprIndex(Insn->detail->arm.operands[0].reg);
  if (Img.Format == BinaryFormat::Raw && Insn->id == ARM_INS_BX &&
      Insn->detail->arm.op_count == 1 &&
      Insn->detail->arm.operands[0].type == ARM_OP_REG) {
    const unsigned Reg = Insn->detail->arm.operands[0].reg;
    if (Reg == ARM_REG_PC && Mode == InstructionMode::Thumb &&
        Cur % arm::kInsnSize == 0 && F.Size == arm::kThumbInsnSize &&
        branch::ThumbBranchExchangePC.matches(readLE<uint16_t>(Insn->bytes))) {
      F.Target = Cur + branch::ThumbPCOffset;
      F.Flags |= InstructionFacts::SwitchesMode;
    } else {
      F.ExchangeRegister = gprIndex(Reg);
    }
  }
  if (isARMResumableTrapInstruction(Insn->id))
    F.Flags |= InstructionFacts::Trap;
  if (Insn->id == ARM_INS_SVC &&
      (Img.Format == BinaryFormat::Raw ||
       (Insn->detail->arm.op_count == 1 &&
        Insn->detail->arm.operands[0].type == ARM_OP_IMM &&
        Insn->detail->arm.operands[0].imm == 0)))
    F.Flags |= InstructionFacts::SupervisorCall;
  if (Img.ARMGameBoyAdvance && Insn->id == ARM_INS_SVC &&
      Insn->detail->arm.op_count == 1 &&
      Insn->detail->arm.operands[0].type == ARM_OP_IMM &&
      gba::resetService(gba::serviceNumber(Insn->detail->arm.operands[0].imm,
                                           Mode == InstructionMode::Thumb)) !=
          Intrinsic::None)
    F.Flags |= InstructionFacts::Trap;
  uint16_t Read[64], Written[64];
  uint8_t ReadCount = 0, WriteCount = 0;
  if (cs_regs_access(Handle, Insn, Read, &ReadCount, Written, &WriteCount) ==
      CS_ERR_OK) {
    for (uint8_t Index = 0; Index < WriteCount; ++Index)
      F.Written |= gprBit(Written[Index]);
  } else {
    F.Flags |= InstructionFacts::UnknownWrites;
    if (Cur == Startup.Next)
      Startup.Next = InvalidVA;
  }
  if (Mode == InstructionMode::ARM &&
      (Insn->id == ARM_INS_POP || Insn->alias_id == ARM_INS_ALIAS_POP) &&
      (F.Written & gprBit(ARM_REG_PC)) && !F.has(InstructionFacts::Conditional))
    F.Flags |= InstructionFacts::PopsPC;
  if (F.Written & gprBit(ARM_REG_R7)) {
    F.Flags |= InstructionFacts::WritesR7;
    if (const auto Value = r7Value(*Insn, Mode, Img)) {
      F.Flags |= InstructionFacts::KnownR7;
      F.R7 = *Value;
    }
  }
  if (const auto Literal =
          armLiteralRange(*Insn, Mode, Img.ARMGameBoyAdvance)) {
    F.Flags |= InstructionFacts::ReadsLiteral;
    // Within the reach of a PC-relative load, which wraps as the address
    // arithmetic does.
    F.LiteralOffset =
        static_cast<int32_t>(static_cast<int64_t>(Literal->first - Cur));
    F.LiteralSize = static_cast<uint8_t>(Literal->second - Literal->first);
  }
  if (const auto Loaded = pcRelativeWord(*Insn, Mode, Img)) {
    F.Flags |= InstructionFacts::LoadsWord;
    F.LoadedRegister = gprIndex(Loaded->first);
    F.LoadedWord = Loaded->second;
  }
  if (Img.Format == BinaryFormat::Raw && Mode == InstructionMode::ARM &&
      (Insn->id == ARM_INS_ADD || Insn->id == ARM_INS_SUB)) {
    const auto &Arm = Insn->detail->arm;
    if (Arm.cc == ARMCC_AL && !Arm.update_flags && Arm.op_count == 3 &&
        Arm.operands[0].type == ARM_OP_REG &&
        Arm.operands[1].type == ARM_OP_REG &&
        Arm.operands[1].reg == ARM_REG_PC &&
        Arm.operands[2].type == ARM_OP_IMM) {
      const uint32_t PC = static_cast<uint32_t>(Cur + branch::ArmPCOffset);
      const uint32_t Offset = static_cast<uint32_t>(Arm.operands[2].imm);
      F.LoadedWord = Insn->id == ARM_INS_ADD ? PC + Offset : PC - Offset;
      F.LoadedRegister = gprIndex(Arm.operands[0].reg);
      F.Flags |= InstructionFacts::TakesAddress;
    }
  }
  if (Img.ARMGameBoyAdvance && Mode == InstructionMode::ARM &&
      Insn->id == ARM_INS_MOV && !F.has(InstructionFacts::UnknownWrites)) {
    const auto &Arm = Insn->detail->arm;
    if (Arm.cc == ARMCC_AL && Arm.op_count == 2 &&
        Arm.operands[0].type == ARM_OP_REG &&
        Arm.operands[1].type == ARM_OP_REG &&
        Arm.operands[1].shift.type == ARM_SFT_INVALID &&
        Arm.operands[0].reg >= ARM_REG_R0 &&
        Arm.operands[0].reg <= ARM_REG_R12 &&
        Arm.operands[1].reg >= ARM_REG_R0 &&
        Arm.operands[1].reg <= ARM_REG_R12) {
      F.LoadedRegister = gprIndex(Arm.operands[0].reg);
      F.CopiedRegister = gprIndex(Arm.operands[1].reg);
    }
  }
  if (const auto Added = pcAddedRegister(*Insn)) {
    F.Flags |= InstructionFacts::AddsPC;
    F.AddedRegister = gprIndex(*Added);
  }
  if (Cur == Startup.Next) {
    if (F.has(InstructionFacts::LoadsWord) &&
        !fixedBytes(Cur + static_cast<va_t>(F.LiteralOffset), sizeof(uint32_t)))
      Startup.Next = InvalidVA;
    else
      Startup.observe(Img, *Insn, F, Mode);
  }
  const bool Continuing =
      Dispatch.Expected != InlineDispatch::Step::Idle && Cur == Dispatch.Next;
  const bool Starting =
      Insn->id == ARM_INS_CMP ||
      (Mode == InstructionMode::ARM &&
       (Insn->id == ARM_INS_STR || Insn->id == ARM_INS_ADD ||
        Insn->id == ARM_INS_SUB || F.has(InstructionFacts::LoadsWord)));
  if ((Starting || Continuing) && FollowTables &&
      supportsARMIndexedDispatch(Img) && Dispatch.observe(*Insn, F, Mode) &&
      (Img.isELF() || Dispatch.Kind == InlineDispatch::Slots::Addresses ||
       Dispatch.Kind == InlineDispatch::Slots::Branches))
    Dispatches.try_emplace(Cur, Dispatch);
  return F;
}

/// An unreferenced exidx interval may cover several routines. Require one
/// straight-line Thumb body that saves and restores the declared frame and
/// returns at the end of the interval. Only a word-alignment NOP may follow.
bool ARMModeDiscovery::State::matchesThumbFrame(const ExceptionFunction &Fn,
                                                ThumbFrame Frame) {
  const va_t Begin = Fn.CodeRange.Begin, End = Fn.CodeRange.End;
  if (Begin >= End || ((Begin | End) & 1) ||
      End - Begin > limits::kMaxVerifyInsns * arm::kInsnSize ||
      Img.instructionModeAt(Begin) || !Img.isCodeRange(Begin, End - Begin) ||
      Literals.overlaps(Begin, End) || !fixedBytes(Begin, End - Begin))
    return false;
  const Segment *Seg = Img.getSegmentFor(Begin);
  if (!Seg || Begin < Seg->VA || End - Seg->VA > Seg->Data.size())
    return false;
  const auto Entry = Img.ARMCodeModeEntries.lower_bound(Begin);
  if (Entry != Img.ARMCodeModeEntries.end() && Entry->first < End)
    return false;
  for (va_t At = Begin; At < End; At += arm::kThumbInsnSize)
    if (Img.armMappingRegionAt(At) || Halfwords.decoded(At))
      return false;
  const auto Half = [&](va_t At) {
    return readLE<uint16_t>(Seg->Data.data() + (At - Seg->VA));
  };
  const bool SavesLR = Frame.Saved & gprBit(ARM_REG_LR);
  // T1 PUSH and POP share their low register list. Bit eight names LR
  // on entry and PC on return.
  const uint16_t List = (Frame.Saved & 0xff) | (SavesLR ? 0x100 : 0);
  va_t Stop = End;
  if (End % arm::kInsnSize == 0 && Half(Stop - 2) == arm::kThumbNop)
    Stop -= 2;
  if (Stop - Begin < 2 ||
      Half(Stop - 2) != (SavesLR ? (0xbc00 | List) : 0x4770))
    return false;

  // Only ordinary, unpredicated work may be scheduled ahead of the push
  // or between the restore and BX LR. In the body a call must return to
  // this frame and its target must already be known independently.
  va_t At = Begin;
  unsigned Count = 0;
  const auto Consume = [&](uint16_t Opcode,
                           std::optional<uint16_t> Second = {}) {
    const auto Size =
        Second ? branch::ThumbWideInstructionBytes : arm::kThumbInsnSize;
    if (Stop - At < Size || Half(At) != Opcode ||
        (Second && Half(At + arm::kThumbInsnSize) != *Second))
      return false;
    const auto F = factsAt(At, InstructionMode::Thumb, *Seg);
    if (F.Size != Size || F.has(InstructionFacts::Conditional))
      return false;
    At += Size;
    ++Count;
    return true;
  };
  const auto Advance = [&](bool InBody) {
    if (At >= Stop || ++Count > limits::kMaxVerifyInsns)
      return false;
    // Reject SVC and IT before decoding. An IT block here must not govern
    // a later independent path if this candidate fails.
    const uint16_t HW = Half(At);
    if (((HW & 0xff00) == 0xbf00 && (HW & 15)) || (HW & 0xff00) == 0xdf00)
      return false;
    const auto F = factsAt(At, InstructionMode::Thumb, *Seg);
    if (!F.Size || F.Size > Stop - At ||
        F.has(InstructionFacts::Conditional | InstructionFacts::Trap |
              InstructionFacts::SwitchesMode | InstructionFacts::ReadsLiteral |
              InstructionFacts::AddsPC | InstructionFacts::UnknownWrites))
      return false;
    if (F.has(InstructionFacts::Call)) {
      if (!InBody || !SavesLR || F.Target == InvalidVA ||
          !stepAt({F.Target, InstructionMode::Thumb}) || isNoReturn(F.Target))
        return false;
    } else {
      uint16_t Allowed = gprBit(ARM_REG_R0) | gprBit(ARM_REG_R1) |
                         gprBit(ARM_REG_R2) | gprBit(ARM_REG_R3) |
                         gprBit(ARM_REG_R12);
      if (InBody)
        Allowed |= Frame.Saved & ~(gprBit(ARM_REG_LR) |
                                   (Frame.Locals ? gprBit(ARM_REG_R7) : 0));
      if (F.has(InstructionFacts::Jump) || (F.Written & ~Allowed))
        return false;
    }
    At += F.Size;
    return true;
  };

  while (!Consume(0xb400 | List))
    if (!Advance(false))
      return false;
  if (Frame.Locals) {
    // sub sp, #n; add r7, sp, #0 ... adds r7, #n; mov sp, r7
    if (!Consume(0xb080 | (Frame.Locals / sizeof(uint32_t))) ||
        !Consume(0xaf00))
      return false;
    while (!Consume(0x3700 | Frame.Locals))
      if (!Advance(true))
        return false;
    if (!Consume(0x46bd))
      return false;
  }
  while (!Consume(0xbc00 | List)) {
    // A single register can also be restored by LDR.W Rt, [sp], #4.
    if (llvm::has_single_bit(Frame.Saved) &&
        Consume(0xf85d, 0x0b04 | (llvm::countr_zero(Frame.Saved) << 12)))
      break;
    if (Frame.Locals || !Advance(true))
      return false;
  }
  if (!SavesLR)
    while (!Consume(0x4770)) // bx lr
      if (!Advance(false))
        return false;
  if (At != Stop || Count > limits::kMaxVerifyInsns)
    return false;

  // A word-aligned entry also admits ARM. Require that decoding to fail
  // along the fallthrough path before any transfer that could end it.
  if (Begin % arm::kInsnSize)
    return true;
  for (va_t PC = Begin; PC + arm::kInsnSize <= End; PC += arm::kInsnSize) {
    const auto F = factsAt(PC, InstructionMode::ARM, *Seg);
    if (!F.Size)
      return true;
    if (F.has(InstructionFacts::Call) && F.has(InstructionFacts::Conditional) &&
        F.Target != InvalidVA && !Img.isCodeAddress(F.Target))
      continue;
    if (F.has(InstructionFacts::Call | InstructionFacts::Jump |
              InstructionFacts::Trap | InstructionFacts::SupervisorCall) ||
        (F.Written & gprBit(ARM_REG_PC)))
      break;
  }
  return false;
}

/// Give landing pads and explicit paths priority. Check all candidates
/// against that same decode before publishing any new Thumb entry.
llvm::Error ARMModeDiscovery::State::followThumbFrames() {
  std::deque<ModeAt> Pending;
  for (const auto &Fn : Img.ExceptionMetadata.Functions) {
    if (Disassembled >= kMaxDiscoveredInstructions)
      break;
    if (auto Frame = ThumbFrame::from(Fn);
        Frame && matchesThumbFrame(Fn, *Frame))
      Pending.emplace_back(Fn.CodeRange.Begin, InstructionMode::Thumb);
  }
  if (Pending.empty())
    return llvm::Error::success();
  for (const auto &[Address, Mode] : Pending)
    Img.ARMCodeModeEntries.try_emplace(Address, Mode);
  if (llvm::Error E = decodePaths(Pending))
    return E;
  if (Conflict)
    return llvm::make_error<llvm::StringError>(*Conflict,
                                               llvm::inconvertibleErrorCode());
  publish();
  return llvm::Error::success();
}

llvm::Error
ARMModeDiscovery::State::decodePaths(std::deque<ModeAt> &Pending,
                                     const std::set<va_t> &FunctionStarts) {
  const auto FollowARMAddress = [&](va_t Address, va_t Origin) {
    if (!armExchangeTarget(Img, Address, InstructionMode::ARM) ||
        !Img.isCodeRange(Address, arm::kInsnSize) ||
        !Img.getSectionFor(Address) ||
        !TakenAddresses.emplace(Address, InstructionMode::ARM).second)
      return;
    Pending.emplace_back(Address, InstructionMode::ARM);
    Origins.try_emplace({Address, InstructionMode::ARM}, Origin);
    Entries.emplace(Address, InstructionMode::ARM);
  };
  // PIC can take the addresses of a pair of callbacks whose identical
  // unwind recipes were merged. The second address alone proves nothing.
  // Require a decoded return from the indexed entry immediately before
  // the matching second prologue. The function verifier still checks it.
  std::set<std::pair<va_t, va_t>> CallbackPairs;
  while (!Pending.empty()) {
    const auto [Start, Mode] = Pending.front();
    Pending.pop_front();
    va_t Cur = Start;
    va_t End = Start;
    // The system call number, while this path has set it.
    std::optional<uint32_t> R7;
    // The words PC-relative loads on this path gave registers, by gprIndex.
    uint16_t KnownWords = 0;
    std::array<uint32_t, 16> LoadedWords{};
    std::array<va_t, 16> WordSources{};
    va_t IndexedCallback = InvalidVA;
    // Track an untagged address until a BLX confirms a call through it.
    uint16_t KnownAddresses = 0;
    std::array<uint32_t, 16> Addresses{};
    while (true) {
      const Segment *Seg = Img.getSegmentFor(Cur);
      if (!Seg || !Img.isCodeAddress(Cur) || Cur < Seg->VA ||
          Cur - Seg->VA >= Seg->Data.size())
        break;
      if (Literals.overlaps(Cur, Cur + 1))
        break;
      const uint64_t Align = Mode == InstructionMode::Thumb ? 2 : 4;
      if ((Cur & (Align - 1)) != 0 ||
          Img.instructionModeAt(Cur, Mode) != Mode) {
        disagree(Start, Mode, Cur, [&] {
          return "conflicting or misaligned reachable ARM/Thumb mode at " +
                 hexAddress(Cur) + ", reached as " + modeName(Mode) + " from " +
                 from(Start, Mode);
        });
        break;
      }
      if (const uint8_t Here = Halfwords.decoded(Cur);
          Here & HalfwordMap::Start) {
        if (decodedMode(Here) != Mode)
          disagree(Start, Mode, Cur, [&] {
            return "conflicting reachable ARM/Thumb instructions at " +
                   hexAddress(Cur) + ", reached as " + modeName(Mode) +
                   " from " + from(Start, Mode);
          });
        break;
      }
      if (const uint8_t Before = Cur >= 2 ? Halfwords.decoded(Cur - 2) : 0;
          (Before & HalfwordMap::Start) && decodedEnd(Cur - 2, Before) > Cur) {
        disagree(Start, Mode, Cur - 2, [&] {
          return std::string(modeName(Mode)) + " code reached at " +
                 hexAddress(Cur) + " from " + from(Start, Mode) +
                 " enters the middle of the instruction at " +
                 hexAddress(Cur - 2);
        });
        break;
      }

      const InstructionFacts F = factsAt(Cur, Mode, *Seg);
      if (!F.Size || !Img.isCodeRange(Cur, F.Size) ||
          Literals.overlaps(Cur, Cur + F.Size))
        break;
      if (F.Size > 2 && (Halfwords.decoded(Cur + 2) & HalfwordMap::Start)) {
        disagree(Start, Mode, Cur + 2, [&] {
          return std::string("the ") + modeName(Mode) + " instruction at " +
                 hexAddress(Cur) + ", reached from " + from(Start, Mode) +
                 ", overlaps the instruction at " + hexAddress(Cur + 2);
        });
        break;
      }
      if (DecodedCount == kMaxDiscoveredInstructions)
        return llvm::make_error<llvm::StringError>(
            std::string(Format) + ": ARM/Thumb reachable decode limit exceeded",
            llvm::inconvertibleErrorCode());

      uint8_t &Bits = Halfwords.decodedRef(Cur);
      Bits = HalfwordMap::Start;
      if (Mode == InstructionMode::Thumb)
        Bits |= HalfwordMap::ThumbStart;
      if (F.Size > 2)
        Bits |= HalfwordMap::Wide;
      ++DecodedCount;
      End = Cur + F.Size;
      // `_Unwind_SetIP` keeps the Thumb bit of the PC it replaces, so a
      // landing pad runs in the mode of the code its call site guards.
      if (Pads)
        Pads->forEachPadAt(Cur, [&](va_t Pad) {
          if (Origins.try_emplace({Pad, Mode}, Cur).second)
            Pending.emplace_back(Pad, Mode);
        });
      if (F.has(InstructionFacts::ReadsLiteral)) {
        const va_t Literal =
            Cur + static_cast<va_t>(static_cast<int64_t>(F.LiteralOffset));
        FoundLiterals |= Literals.insert(Literal, Literal + F.LiteralSize);
      }
      // This exact instruction reads the following literal and transfers
      // control to its tagged code pointer. The literal itself is never an
      // instruction. Linked code and rewritten functions both use this
      // veneer, including when no section table survives.
      const size_t Offset = static_cast<size_t>(Cur - Seg->VA);
      if (Img.Format != BinaryFormat::Raw && Mode == InstructionMode::ARM &&
          F.Size == arm::kInsnSize &&
          Seg->Data.size() - Offset >= arm::kLdrPCTrampLen &&
          Img.isCodeRange(Cur, arm::kLdrPCTrampLen) &&
          readLE<uint32_t>(Seg->Data.data() + Offset) == arm::kLdrPC) {
        const uint32_t Tagged =
            readLE<uint32_t>(Seg->Data.data() + Offset + arm::kInsnSize);
        const va_t Target = clearThumbBit(Tagged);
        if (Img.isCodeAddress(Target)) {
          const InstructionMode TargetMode =
              (Tagged & 1u) ? InstructionMode::Thumb : InstructionMode::ARM;
          Pending.emplace_back(Target, TargetMode);
          Origins.try_emplace({Target, TargetMode}, Cur);
          LiteralTransferCandidates.emplace(Target, TargetMode);
        }
      }
      const bool LinkedBX = F.ExchangeRegister != kNoRegister &&
                            Mode == InstructionMode::ARM &&
                            Cur - Start >= branch::ArmPCOffset &&
                            (KnownAddresses & (1u << F.ExchangeRegister)) &&
                            linkedExchange(Img, Cur).has_value();
      const bool IsCall = LinkedBX || F.has(InstructionFacts::Call);
      const bool IsJump = !LinkedBX && F.has(InstructionFacts::Jump);
      const bool Conditional = F.has(InstructionFacts::Conditional);
      if (F.Target != InvalidVA && Img.isCodeAddress(F.Target)) {
        InstructionMode TargetMode = Mode;
        if (F.has(InstructionFacts::SwitchesMode))
          TargetMode = Mode == InstructionMode::Thumb ? InstructionMode::ARM
                                                      : InstructionMode::Thumb;
        Pending.emplace_back(F.Target, TargetMode);
        Origins.try_emplace({F.Target, TargetMode}, Cur);
        if (IsCall)
          Entries.emplace(F.Target, TargetMode);
      }
      const bool WritesPC = (F.Written & gprBit(ARM_REG_PC)) != 0;
      // A trap does not go on, and neither does exit or exit_group: the
      // EABI passes the call number in r7 and ignores the immediate.
      bool Stops = F.has(InstructionFacts::Trap);
      if (Img.Format != BinaryFormat::Raw &&
          F.has(InstructionFacts::SupervisorCall) && R7 && isExitSyscall(*R7)) {
        Bits |= HalfwordMap::Exits;
        Stops = true;
      }
      if (F.has(InstructionFacts::WritesR7))
        R7 = F.has(InstructionFacts::KnownR7) ? std::optional<uint32_t>(F.R7)
                                              : std::nullopt;
      if ((IsJump || WritesPC) && F.Target == InvalidVA && !Dispatches.empty())
        if (const auto It = Dispatches.find(Cur); It != Dispatches.end() &&
                                                  It->second.Mode == Mode &&
                                                  Start <= It->second.Begin)
          followDispatch(It->second, Cur, Pending);
      // A tagged main is Thumb code a stored pointer already says so of.
      if (Cur == Startup.Call && Start == Img.Entry)
        FollowARMAddress(Startup.Main, Cur);
      if (F.has(InstructionFacts::PopsPC) &&
          CallbackPairs.count({Start, Cur + F.Size})) {
        const va_t Next = Cur + F.Size;
        FollowARMAddress(Next, Cur);
        if (TakenAddresses.count({Next, InstructionMode::ARM}))
          LiteralTransferCandidates.emplace(Next, InstructionMode::ARM);
      }
      // A cartridge literal or ADR is code evidence only when BX
      // consumes its result along this path.
      if (F.ExchangeRegister != kNoRegister &&
          (KnownAddresses & (1u << F.ExchangeRegister))) {
        const uint32_t Pointer = Addresses[F.ExchangeRegister];
        const auto State =
            (Pointer & 1u) ? InstructionMode::Thumb : InstructionMode::ARM;
        const auto Width =
            (Pointer & 1u) ? arm::kThumbInsnSize : arm::kInsnSize;
        if (const auto Target = armExchangeTarget(Img, Pointer, State);
            Target && Img.isCodeRange(*Target, Width)) {
          Pending.emplace_back(*Target, State);
          Origins.try_emplace({*Target, State}, Cur);
          Entries.emplace(*Target, State);
          LiteralTransferCandidates.emplace(*Target, State);
        }
      }
      if (F.CalledRegister != kNoRegister &&
          (KnownAddresses & (1u << F.CalledRegister))) {
        const va_t Address = Addresses[F.CalledRegister];
        if (Address % arm::kInsnSize == 0 &&
            Img.instructionModeAt(Address, InstructionMode::ARM) ==
                InstructionMode::ARM &&
            Img.isCodeRange(Address, arm::kInsnSize) &&
            Img.getSectionFor(Address)) {
          Pending.emplace_back(Address, InstructionMode::ARM);
          Origins.try_emplace({Address, InstructionMode::ARM}, Cur);
          Entries.emplace(Address, InstructionMode::ARM);
          LiteralTransferCandidates.emplace(Address, InstructionMode::ARM);
        }
      }
      const bool CopiesAddress = F.CopiedRegister != kNoRegister &&
                                 (KnownAddresses & (1u << F.CopiedRegister));
      KnownAddresses &= ~F.Written;
      if (CopiesAddress) {
        KnownAddresses |= uint16_t(1u << F.LoadedRegister);
        Addresses[F.LoadedRegister] = Addresses[F.CopiedRegister];
      }
      if (F.has(InstructionFacts::AddsPC) && F.AddedRegister != kNoRegister &&
          (KnownWords & (1u << F.AddedRegister))) {
        const va_t PC =
            Cur + (Mode == InstructionMode::Thumb ? branch::ThumbPCOffset
                                                  : branch::ArmPCOffset);
        const uint32_t Address =
            LoadedWords[F.AddedRegister] + static_cast<uint32_t>(PC);
        if (Mode == InstructionMode::ARM && !Img.IsRelocatable && Img.isELF()) {
          KnownAddresses |= uint16_t(1u << F.AddedRegister);
          Addresses[F.AddedRegister] = Address;
        }
        const va_t PreviousCallback = IndexedCallback;
        IndexedCallback = InvalidVA;
        const va_t Code = clearThumbBit(Address);
        if ((Address & 1u) && Img.getSectionFor(Code) &&
            Img.isCodeRange(Code, 2) &&
            TakenAddresses.emplace(Code, InstructionMode::Thumb).second) {
          Pending.emplace_back(Code, InstructionMode::Thumb);
          Origins.try_emplace({Code, InstructionMode::Thumb}, Cur);
        } else if (Mode == InstructionMode::ARM && Img.isELF() &&
                   !Img.IsRelocatable && Address % arm::kInsnSize == 0 &&
                   (PreviousCallback < Address ||
                    FunctionStarts.count(Address)) &&
                   fixedBytes(WordSources[F.AddedRegister], sizeof(uint32_t))) {
          if (FunctionStarts.count(Address)) {
            FollowARMAddress(Address, Cur);
            IndexedCallback = Address;
          } else if (FunctionStarts.lower_bound(Address) ==
                     FunctionStarts.upper_bound(PreviousCallback)) {
            const auto *First = Img.readVA(PreviousCallback, arm::kInsnSize);
            const auto *Second = Img.readVA(Address, arm::kInsnSize);
            if (First && Second &&
                readLE<uint32_t>(First) == readLE<uint32_t>(Second) &&
                isStrictPrologueWordARM(readLE<uint32_t>(First), false))
              CallbackPairs.emplace(PreviousCallback, Address);
          }
        }
      }
      KnownWords &= ~F.Written;
      if (Img.Format == BinaryFormat::Raw &&
          (IsCall || IsJump ||
           F.has(InstructionFacts::UnknownWrites | InstructionFacts::Trap |
                 InstructionFacts::SupervisorCall))) {
        KnownWords = 0;
        // A direct conditional branch leaves registers intact on its
        // fallthrough. Keep the possible BX destination for mode discovery.
        // The CFG still has to prove the same pointer on every incoming path.
        if (!(Img.ARMGameBoyAdvance && Mode == InstructionMode::ARM && IsJump &&
              !IsCall && Conditional && F.Target != InvalidVA &&
              !F.has(InstructionFacts::UnknownWrites)))
          KnownAddresses = 0;
      }
      if (IsCall || IsJump)
        IndexedCallback = InvalidVA;
      if (IsCall) {
        // AAPCS32 preserves r4-r8, r10 and r11 on all platforms.
        const uint16_t Preserved = gprBit(ARM_REG_R4) | gprBit(ARM_REG_R5) |
                                   gprBit(ARM_REG_R6) | gprBit(ARM_REG_R7) |
                                   gprBit(ARM_REG_R8) | gprBit(ARM_REG_R10) |
                                   gprBit(ARM_REG_R11);
        KnownAddresses &= Preserved;
        KnownWords &= Preserved;
      }
      if (F.has(InstructionFacts::LoadsWord) &&
          F.LoadedRegister != kNoRegister) {
        KnownWords |= uint16_t(1u << F.LoadedRegister);
        LoadedWords[F.LoadedRegister] = F.LoadedWord;
        WordSources[F.LoadedRegister] =
            Cur + static_cast<va_t>(static_cast<int64_t>(F.LiteralOffset));
      }
      if (Img.Format == BinaryFormat::Raw && F.LoadedRegister != kNoRegister &&
          !F.has(InstructionFacts::UnknownWrites) &&
          (F.has(InstructionFacts::TakesAddress) ||
           (F.has(InstructionFacts::LoadsWord) &&
            WordSources[F.LoadedRegister] % sizeof(uint32_t) == 0 &&
            fixedBytes(WordSources[F.LoadedRegister], sizeof(uint32_t))))) {
        KnownAddresses |= uint16_t(1u << F.LoadedRegister);
        Addresses[F.LoadedRegister] = F.LoadedWord;
      }
      if (Stops && !Conditional)
        break;
      if (IsCall && !Conditional && F.Target != InvalidVA &&
          isNoReturn(F.Target))
        break;
      if ((IsJump || (WritesPC && !IsCall)) && !Conditional)
        break;
      Cur += F.Size;
    }
    if (KeepsPaths && End != Start)
      Paths.push_back({Start, End, Mode});
  }
  return llvm::Error::success();
}

namespace {

/// An Itanium class type_info starts with the address point of one of
/// three ABI vtables, followed by a relocated type name. On ARM ELF the
/// ABS32 addend for that address point lives in the first word itself.
std::set<va_t> relocatedClassTypes(const BinaryImage &Img) {
  std::set<va_t> Types;
  if (!Img.isELF() || Img.CodePtrRelocSlots.empty())
    return Types;
  constexpr auto Word = sizeof(uint32_t);
  for (const auto &Rel : Img.Relocations) {
    if (Rel.Type != llvm::ELF::R_ARM_ABS32 ||
        (Rel.SymbolName != "_ZTVN10__cxxabiv117__class_type_infoE" &&
         Rel.SymbolName != "_ZTVN10__cxxabiv120__si_class_type_infoE" &&
         Rel.SymbolName != "_ZTVN10__cxxabiv121__vmi_class_type_infoE"))
      continue;
    const auto *Bytes = Img.readVA(Rel.Address, 2 * Word);
    if (Bytes && readLE<uint32_t>(Bytes) == 2 * Word &&
        Img.isDataAddress(Rel.Address) &&
        Img.DataPtrRelocSlots.count(Rel.Address + Word))
      Types.insert(Rel.Address);
  }
  return Types;
}

/// The linker may merge the unwind recipes of adjacent virtual functions.
/// Identify the first pair at an address point by the preceding class RTTI
/// reference. This describes the stored pointers, never a constant load.
bool isClassVTableSlot(const BinaryImage &Img, va_t Slot,
                       const std::set<va_t> &Types) {
  constexpr auto Word = sizeof(uint32_t);
  if (Types.empty() || Slot % Word || !Img.CodePtrRelocSlots.count(Slot))
    return false;
  const Section *Sec = Img.getSectionFor(Slot);
  if (!Sec || Sec->isExecutable() ||
      !section_names::isDataRelRoSectionName(Sec->Name))
    return false;
  for (const auto Distance : {Word, 2 * Word}) {
    if (Slot - Sec->VA < Distance + Word)
      continue;
    const va_t Ref = Slot - Distance;
    if (!Sec->contains(Ref + 3 * Word - 1) ||
        !Img.DataPtrRelocSlots.count(Ref) ||
        !Img.CodePtrRelocSlots.count(Ref + Word) ||
        !Img.CodePtrRelocSlots.count(Ref + 2 * Word))
      continue;
    if (const auto *Bytes = Img.readVA(Ref, Word);
        Bytes && Types.count(readLE<uint32_t>(Bytes)))
      return true;
  }
  return false;
}

} // namespace

ARMModeDiscovery::ARMModeDiscovery(BinaryImage &Image) : Img(Image) {}

ARMModeDiscovery::~ARMModeDiscovery() = default;

llvm::Error ARMModeDiscovery::discover(const std::set<va_t> &FunctionStarts,
                                       llvm::ArrayRef<va_t> Pointed) {
  // An indexed start or a class vtable establishes that the stored word
  // is a function pointer. Odd pointers were read with the symbols. An
  // earlier exact entry keeps its mode.
  std::vector<va_t> PointedStarts(Pointed.begin(), Pointed.end());
  if (Img.Arch == Arch::ARM && !Img.IsRelocatable && !FunctionStarts.empty()) {
    const auto Types = relocatedClassTypes(Img);
    for (const BaseRelocation &Slot : Img.BaseRelocations) {
      const uint8_t *Bytes = Img.readVA(Slot.Address, sizeof(uint32_t));
      if (!Bytes)
        continue;
      const uint32_t Value = readLE<uint32_t>(Bytes);
      if ((Value & 1u) || Img.ARMCodeModeEntries.count(Value) ||
          (!FunctionStarts.count(Value) &&
           !isClassVTableSlot(Img, Slot.Address, Types)))
        continue;
      recordARMCodePointerMode(Img, Value,
                               ARMCodePointerUse::StoredAtFunctionStart);
      if (const auto Entry = Img.ARMCodeModeEntries.find(Value);
          Entry != Img.ARMCodeModeEntries.end() &&
          Entry->second == InstructionMode::ARM)
        PointedStarts.push_back(Value);
    }
  }
  // Nothing lists the routines of an image that has no exception index. A
  // word a relocation rebases names something the image keeps the address
  // of. Kept in a section that holds no code, and naming a word-aligned
  // address in a section of code that is never written, it is the address
  // of a routine the program reaches through that word, or of constant data
  // placed among the code. A branch through a pointer takes its instruction
  // state from bit 0, so such a routine is ARM code. What the address holds
  // has to read as the start of one before it is followed, with the other
  // pointed starts: a conflict withdraws them all.
  std::vector<va_t> DataPointed;
  if (Img.Arch == Arch::ARM && Img.isELF() && !Img.IsRelocatable &&
      FunctionStarts.empty() && Img.ARMRequiredMode == InstructionMode::Default)
    for (const BaseRelocation &Slot : Img.BaseRelocations) {
      const Section *Holder = Img.getSectionFor(Slot.Address);
      const uint8_t *Bytes = Img.readVA(Slot.Address, sizeof(uint32_t));
      if (!Holder || Holder->isExecutable() || !Bytes)
        continue;
      const uint32_t Value = readLE<uint32_t>(Bytes);
      const Section *Code = Img.getSectionFor(Value);
      if (Value % arm::kInsnSize != 0 || !Code || !Code->isExecutable() ||
          Code->isWritable() || Img.ARMCodeModeEntries.count(Value))
        continue;
      DataPointed.push_back(Value);
    }
  // Mapping symbols describe their own section intervals, but a rewritten
  // ELF can append executable program bytes without adding a section-table
  // owner. Mach-O has exact Thumb symbols but no mapping intervals. Follow
  // exact entries when no interval evidence covers all executable bytes.
  const bool HasUnmappedExecutableSegment = std::any_of(
      Img.Segments.begin(), Img.Segments.end(), [&](const Segment &Seg) {
        return Seg.isExecutable() && !Seg.Data.empty() &&
               !Img.segmentHasReadableSectionMetadata(Seg);
      });
  if (Img.Arch != Arch::ARM || Img.ARMCodeModeEntries.empty() ||
      (!Img.ARMCodeRegions.empty() && !HasUnmappedExecutableSegment))
    return llvm::Error::success();
  S = std::make_unique<State>(Img, Disassembled);
  if (llvm::Error E = S->open())
    return E;
  llvm::sort(DataPointed);
  DataPointed.erase(std::unique(DataPointed.begin(), DataPointed.end()),
                    DataPointed.end());
  for (const va_t Address : DataPointed) {
    if (!S->startsARMRoutine(Address))
      continue;
    recordARMCodePointerMode(Img, Address,
                             ARMCodePointerUse::StoredInDataWithoutIndex);
    if (const auto Entry = Img.ARMCodeModeEntries.find(Address);
        Entry != Img.ARMCodeModeEntries.end() &&
        Entry->second == InstructionMode::ARM)
      PointedStarts.push_back(Address);
  }
  // An address with bit 0 set can be one of an odd byte of data, which reads
  // as code that disagrees with the rest. That costs the entries of its kind
  // on either side of the conflict.
  std::vector<va_t> Named(Pointed.begin(), Pointed.end());
  llvm::sort(Named);
  S->KeepsPaths = !Named.empty();
  llvm::Error Failure = S->run(FunctionStarts);
  for (unsigned Withdrawals = 0;
       Failure &&
       Withdrawals != limits::loader::kFunctionDiscoveryARMMaxWithdrawals;
       ++Withdrawals) {
    const std::vector<va_t> Disputed = S->disputedAmong(Named);
    if (Disputed.empty())
      break;
    for (const va_t Start : Disputed)
      Img.ARMCodeModeEntries.erase(Start);
    llvm::consumeError(std::move(Failure));
    S->forget();
    Failure = S->run(FunctionStarts);
  }
  S->KeepsPaths = false;
  if (llvm::Error E = std::move(Failure)) {
    if (PointedStarts.empty() && !S->FollowedDispatch &&
        llvm::none_of(S->TakenAddresses, [](const CodeKey &Key) {
          return Key.second == InstructionMode::ARM;
        }))
      return E;
    // If inferred pointers or table edges conflict, retry with the
    // original exact roots. Any independent error still fails the load.
    llvm::consumeError(std::move(E));
    for (const va_t Start : PointedStarts)
      Img.ARMCodeModeEntries.erase(Start);
    S.reset();
    if (Img.ARMCodeModeEntries.empty())
      return llvm::Error::success();
    S = std::make_unique<State>(Img, Disassembled);
    if (llvm::Error Open = S->open())
      return Open;
    S->Startup = {};
    S->FollowTables = false;
    if (llvm::Error Again = S->run())
      return Again;
  }
  S->publish();
  // What the passes committed needs no keeping until the pads extend them.
  S->Origins.clear();
  S->LiteralTransferCandidates.clear();
  S->TakenAddresses.clear();
  return llvm::Error::success();
}

llvm::Error ARMModeDiscovery::followLandingPads() {
  if (!S || !S->Published)
    return llvm::Error::success();
  // Nothing reads the decode after its last phase.
  const std::unique_ptr<State> Done = std::move(S);
  State &D = *Done;
  const CallSitePads &Pads = D.Pads.emplace(D.Img);
  // The modes of the instructions the passes decoded in a call site's
  // guarded range, by the first of each.
  const auto GuardedModes = [&](const CallSitePads::Site &Site, auto Visit) {
    bool Seen[2] = {false, false};
    for (va_t At = (Site.Begin + 1) & ~va_t(1); At < Site.End; At += 2)
      if (const uint8_t Bits = D.Halfwords.decoded(At);
          Bits & HalfwordMap::Start) {
        const InstructionMode Mode = decodedMode(Bits);
        bool &Visited = Seen[Mode == InstructionMode::Thumb];
        if (!Visited) {
          Visited = true;
          Visit(At, Mode);
        }
      }
  };
  const auto Covered = [&](va_t Address) {
    for (va_t At = (Address < 2 ? 0 : Address - 2) & ~va_t(1); At <= Address;
         At += 2)
      if (const uint8_t Bits = D.Halfwords.decoded(At);
          (Bits & HalfwordMap::Start) && decodedEnd(At, Bits) > Address)
        return true;
    return false;
  };
  // Once every reachable landing pad has a mode, only unreferenced
  // unwind frames remain to be checked.
  if (llvm::none_of(Pads.Sites, [&](const CallSitePads::Site &Site) {
        bool Guarded = false;
        GuardedModes(Site, [&](va_t, InstructionMode) { Guarded = true; });
        return Guarded && !Covered(Site.Pad);
      }))
    return D.finish();
  // `_Unwind_SetIP` keeps the Thumb bit of the PC it replaces, so a landing
  // pad runs in the mode of the code its call site guards.  The pads of the
  // call sites the passes decoded start paths of their own, which add to what
  // the passes decoded, and the pads of the call sites those paths decode
  // follow in turn.  Mode evidence comes from the entries and the exact
  // decode, not from the regions the passes published.
  D.Img.ARMReachableCodeRegions.clear();
  D.Conflict.reset();
  D.FoundLiterals = false;
  D.Origins.clear();
  // The entries a pass would start from now include those the passes proved.
  for (const auto &[Address, Mode] : D.Img.ARMCodeModeEntries)
    if (Mode == InstructionMode::ARM || Mode == InstructionMode::Thumb)
      D.Entries.emplace(Address, Mode);
  std::deque<ModeAt> Pending;
  for (const CallSitePads::Site &Site : Pads.Sites)
    GuardedModes(Site, [&](va_t At, InstructionMode Mode) {
      if (D.Origins.try_emplace({Site.Pad, Mode}, At).second)
        Pending.emplace_back(Site.Pad, Mode);
    });
  if (llvm::Error E = D.decodePaths(Pending))
    return E;
  // A pad's code that met a conflict, decoded across a literal it found, or
  // proved a routine no-return changes what the passes could decode: decode
  // the image again from its entries, following every pad from the start,
  // as the passes do.
  if (D.Conflict || (D.FoundLiterals && D.decodedAcrossALiteral()) ||
      D.settleNoReturn())
    if (llvm::Error E = D.run())
      return E;
  D.publish();
  return D.finish();
}

llvm::Error discoverARMReachableModes(BinaryImage &Img) {
  return ARMModeDiscovery(Img).discover();
}

size_t scanImportThunksARM(BinaryImage &Img, const Segment &Seg,
                           const std::map<va_t, size_t> &Targets,
                           std::set<va_t> &Existing,
                           const ImportThunkCandidates &Candidates) {
  if (Img.Mode == InstructionMode::Thumb)
    return scanThumbImportThunks(Img, Seg, Targets, Existing, Candidates);

  const uint8_t *D = Seg.Data.data();
  size_t N = Seg.Data.size();
  if (N < arm::kLdrPCTrampLen)
    return 0;

  size_t Added = 0;
  for (size_t I = 0; I + arm::kLdrPCTrampLen <= N; I += arm::kInsnSize) {
    uint32_t W = readLE<uint32_t>(D + I);
    if (W != arm::kLdrPC)
      continue;
    uint32_t AbsAddr = readLE<uint32_t>(D + I + arm::kInsnSize);
    va_t Target = AbsAddr;
    auto TargetIt = Targets.find(Target);
    if (TargetIt == Targets.end())
      continue;
    va_t InsnVA = Seg.VA + I;
    if (!Img.isCodeRange(InsnVA, arm::kLdrPCTrampLen) ||
        !Candidates.allows(InsnVA, arm::kLdrPCTrampLen) ||
        Img.instructionModeAt(InsnVA) != InstructionMode::ARM)
      continue;
    Img.recordImportStub(InsnVA, TargetIt->second);
    if (!Existing.insert(InsnVA).second)
      continue;
    Img.Symbols.push_back(Symbol::makeFunc(InsnVA, arm::kLdrPCTrampLen));
    ++Added;
  }
  if (Img.Mode == InstructionMode::MixedARMThumb)
    Added += scanThumbImportThunks(Img, Seg, Targets, Existing, Candidates);
  return Added;
}

} // namespace neverd

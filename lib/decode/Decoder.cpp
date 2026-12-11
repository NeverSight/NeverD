//===- Decoder.cpp - Capstone-based instruction decoder -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Binary instruction decoder and function detection.
///
//===----------------------------------------------------------------------===//

#include "neverd/decode/Decoder.h"

#include "DecoderDetail.h"
#include "MipsSingle.h"
#include "X86ScanAdapter.h"

#include "neverd/ArchSupport.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/intrinsics/MIPS/MIPSHistoricalISA.h"
#include "neverd/lift/AArch64/AArch64Lifter.h"
#include "neverd/lift/ARM/ARMLifter.h"
#include "neverd/lift/MIPS/MIPSLifter.h"
#include "neverd/lift/PowerPC/PowerPCLifter.h"
#include "neverd/lift/PowerPC/PowerPCPrefixed.h"
#include "neverd/lift/RISCV/RISCVLifter.h"
#include "neverd/lift/X86/X86Lifter.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/Diagnostic.h"
#include "neverd/support/ProloguePatterns.h"

#include "llvm/Support/Compiler.h"
#include "llvm/Support/raw_ostream.h"

#include <bit>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace neverd {

namespace {
va_t mipsInvalidAddressBits(Arch Target, InstructionMode Mode) {
  if (!isMIPS(Target))
    return 0;
  const va_t AlignmentBits = isMIPSCompressedMode(Mode) ? 1 : 3;
  return AlignmentBits | (isMIPS64(Target) ? 0 : ~va_t(UINT32_MAX));
}

va_t integerInvalidAddressBits(Arch Target, const RISCVProfile &RV) {
  const bool HalfwordAligned = isRISCV(Target) && RV.hasCompressed();
  const va_t Alignment = HalfwordAligned ? sizeof(uint16_t) : sizeof(uint32_t);
  const bool Wide = isRISCV64(Target) || isPowerPC64(Target);
  return (Alignment - 1) | (Wide ? 0 : ~va_t(UINT32_MAX));
}

void clearDecodeEvidence(DecodedInsn &Out) {
  Out.UD0Tail.Size = 0;
  Out.AArch64Prefix.reset();
  Out.AArch64Occurrence.reset();
  Out.MIPSForbiddenFollower.reset();
}

void recordPhysicalInsn(cs_insn *I, DecodedInsn &Out) {
  Out.Addr = I->address;
  Out.Size = I->size;
  Out.Id = I->id;
  Out.Raw = I;
}

IntegerControl integerControl(Arch A, const RISCVProfile &RV,
                              const cs_insn &I) {
  if (isRISCV(A))
    return riscv::control(A, RV, I);
  if (isPowerPC(A))
    return ppc::control(A, I);
  return {};
}

/// The Thumb NOP a decoder spends the places of an IT block on.
constexpr std::array<uint8_t, 2> kThumbNop = {0x00, 0xbf};
/// The most places Capstone's IT state holds: two stacked IT blocks.
constexpr uint8_t kThumbITStatePlaces = 8;

/// How many instructions the Thumb IT instruction \p IT governs: its mask's
/// set bit above the trailing zeros ends the block.
uint8_t thumbITLength(const std::array<uint8_t, 2> &IT) {
  const unsigned Mask = IT[0] & 0xf;
  return Mask ? uint8_t(4 - std::countr_zero(Mask)) : 0;
}

/// The size of the Thumb instruction whose first halfword is \p First: a
/// halfword with bits [15:11] 0b11101, 0b11110 or 0b11111 starts a 32-bit
/// instruction, any other is a 16-bit one.
unsigned thumbInstructionSize(uint16_t First) {
  return (First >> 11) >= 0b11101 ? 4 : 2;
}

/// Release a decoder handle using the active architecture's ownership rules.
void closeHandle(csh &Handle, Arch A) {
  if (A == Arch::X64 || A == Arch::X86)
    decoder_detail::releaseX86Handle(Handle, A);
  else
    cs_close(&Handle);
  Handle = 0;
}
} // namespace

static const char *NdOpNames[] = {
#define ND_X_NAME(name) #name,
    ND_OP_LIST(ND_X_NAME)
#undef ND_X_NAME
};

static_assert(sizeof(NdOpNames) / sizeof(NdOpNames[0]) ==
                  static_cast<size_t>(NdOp::_COUNT),
              "NdOpNames must list every NdOp enumerator");

const char *ndOpName(NdOp Op) {
  auto Idx = static_cast<int>(Op);
  if (Idx >= 0 && Idx < static_cast<int>(NdOp::_COUNT))
    return NdOpNames[Idx];
  return "???";
}

Decoder::Decoder() : AArch64DecodeIdentity(nextAArch64DecodeIdentity()) {}

Decoder::~Decoder() { reset(); }

void Decoder::reset() {
  advanceAArch64DecodeGeneration();
  if (MicroASEHandle)
    cs_close(&MicroASEHandle);
  if (InsnBuf)
    cs_free(InsnBuf, 1);
  if (Handle)
    closeHandle(Handle, TargetArch);
  InsnBuf = nullptr;
  Handle = 0;
  TargetArch = Arch::Unknown;
  CurrentMode = InstructionMode::Default;
  ThumbITPlaces.clear();
  ThumbITPending = 0;
  ThumbLastEnd.reset();
  ThumbIT = false;
  X86.reset();
  ARM.reset();
  AArch64.reset();
  MIPS.reset();
  GoModule = nullptr;
}

// The parallel phases each build a per-thread Decoder, so a failure here can be
// reported from several worker threads at once — hence the serialized writes.
bool Decoder::init(Arch TheArch, InstructionMode Mode) {
  ThumbITPlaces.clear();
  return initWithMIPSRevision(TheArch, Mode, 2);
}

bool Decoder::initWithMIPSRevision(Arch TheArch, InstructionMode Mode,
                                   uint8_t Revision, uint8_t Historical) {
  if ((Mode == InstructionMode::MIPSClassic || isMIPSCompressedMode(Mode)) &&
      !isMIPS(TheArch)) {
    syncError() << "MIPS instruction mode requires a MIPS target\n";
    return false;
  }
  if (!isSingleInstructionMode(Mode)) {
    syncError() << (Mode == InstructionMode::MixedARMThumb
                        ? "mixed ARM/Thumb decoding unsupported\n"
                        : "unknown instruction mode for decoder\n");
    return false;
  }
  cs_arch CsArch;
  cs_mode CsMode;
  std::unique_ptr<X86Lifter> NewX86;
  std::unique_ptr<ARMLifter> NewARM;
  std::unique_ptr<AArch64Lifter> NewAArch64;
  std::unique_ptr<MIPSLifter> NewMIPS;

  switch (TheArch) {
  case Arch::X64:
  case Arch::X86:
    CsArch = CS_ARCH_X86;
    CsMode = decoder_detail::x86HandleMode(TheArch);
    NewX86 = std::make_unique<X86Lifter>(TheArch);
    NewX86->setStrict(Strict);
    break;
  case Arch::AArch64:
    CsArch = CS_ARCH_AARCH64;
    CsMode = CS_MODE_ARM;
    NewAArch64 = std::make_unique<AArch64Lifter>(TheArch);
    NewAArch64->setStrict(Strict);
    break;
  case Arch::ARM:
    CsArch = CS_ARCH_ARM;
    CsMode = decoder_detail::armHandleMode(Mode);
    NewARM = std::make_unique<ARMLifter>(TheArch, Mode);
    NewARM->setStrict(Strict);
    break;
  case Arch::RISCV32:
  case Arch::RISCV64:
  case Arch::RISCV32D:
  case Arch::RISCV64D:
    if (Mode != InstructionMode::Default)
      return false;
    CsArch = CS_ARCH_RISCV;
    CsMode = cs_mode((isRISCV64(TheArch) ? CS_MODE_RISCV64 : CS_MODE_RISCV32) |
                     CS_MODE_RISCV_FD | CS_MODE_RISCV_C | CS_MODE_RISCV_A |
                     CS_MODE_RISCV_ZBA | CS_MODE_RISCV_ZBB | CS_MODE_RISCV_ZBS |
                     CS_MODE_RISCV_ZBKB);
    break;
  case Arch::PPC32:
  case Arch::PPC32LE:
  case Arch::PPC64:
  case Arch::PPC64LE:
  case Arch::PPC64ELFv1:
  case Arch::PPC64LEELFv1:
    if (Mode != InstructionMode::Default)
      return false;
    CsArch = CS_ARCH_PPC;
    CsMode = cs_mode((isPowerPC64(TheArch) ? CS_MODE_64 : CS_MODE_32) |
                     (archLittleEndian(TheArch) ? CS_MODE_LITTLE_ENDIAN
                                                : CS_MODE_BIG_ENDIAN));
    break;
  case Arch::MIPS32:
  case Arch::MIPS32EL:
  case Arch::MIPS64O32:
  case Arch::MIPS64O32EL:
  case Arch::MIPS64:
  case Arch::MIPS64N32:
  case Arch::MIPS64N32EL:
  case Arch::MIPS64EL:
    if ((Mode != InstructionMode::Default &&
         Mode != InstructionMode::MIPSClassic && !isMIPSCompressedMode(Mode)) ||
        (isMIPS64(TheArch) && Mode == InstructionMode::MIPS16) ||
        (isMIPS64O32(TheArch) && Historical != 3) ||
        (Historical ? (Historical > 5 || Revision ||
                       isMIPS64(TheArch) != (Historical >= 3) ||
                       isMIPSCompressedMode(Mode))
                    : (Revision != 1 && Revision != 2 && Revision != 3 &&
                       Revision != 5 && Revision != 6)) ||
        (Revision == 1 && Mode == InstructionMode::MicroMIPS) ||
        (Revision > 2 && Mode == InstructionMode::MIPS16)) {
      syncError() << "unsupported MIPS instruction mode\n";
      return false;
    }
    CsArch = CS_ARCH_MIPS;
    CsMode = static_cast<cs_mode>(
        (Historical == 1   ? CS_MODE_MIPS1
         : Historical == 2 ? CS_MODE_MIPS2
         : Historical == 3 ? CS_MODE_MIPS3
         : Historical == 4 ? CS_MODE_MIPS4
         : Historical == 5 ? CS_MODE_MIPS5
         : Revision == 6
             ? (isMIPS64(TheArch) ? CS_MODE_MIPS64R6 : CS_MODE_MIPS32R6)
         : Revision == 5
             ? (isMIPS64(TheArch) ? CS_MODE_MIPS64R5 : CS_MODE_MIPS32R5)
         : Revision == 3
             ? (isMIPS64(TheArch) ? CS_MODE_MIPS64R3 : CS_MODE_MIPS32R3)
         : Revision == 1 ? (isMIPS64(TheArch) ? CS_MODE_MIPS64 : CS_MODE_MIPS32)
         : isMIPS64(TheArch) ? CS_MODE_MIPS64R2
                             : CS_MODE_MIPS32R2) |
        (Revision == 6 && isMIPS64(TheArch) && !isMIPSN32(TheArch)
             ? CS_MODE_MIPS_PTR64
             : 0) |
        (Mode == InstructionMode::MicroMIPS ? CS_MODE_MICRO : 0) |
        (Mode == InstructionMode::MIPS16 ? CS_MODE_MIPS16 : 0) |
        (archLittleEndian(TheArch) ? CS_MODE_LITTLE_ENDIAN
                                   : CS_MODE_BIG_ENDIAN));
    NewMIPS = std::make_unique<MIPSLifter>(TheArch, Mode, Revision, Historical);
    break;
  default:
    syncError() << "unsupported arch for decoder\n";
    return false;
  }

  csh NewHandle =
      CsArch == CS_ARCH_X86 ? decoder_detail::takeX86Handle(CsMode) : csh(0);
  if (!NewHandle) {
    if (cs_open(CsArch, CsMode, &NewHandle) != CS_ERR_OK) {
      syncError() << "failed to init capstone\n";
      return false;
    }
    cs_option(NewHandle, CS_OPT_DETAIL, CS_OPT_ON);
  }

  cs_insn *NewInsnBuf = cs_malloc(NewHandle);
  if (!NewInsnBuf) {
    closeHandle(NewHandle, TheArch);
    syncError() << "failed to allocate capstone insn buffer\n";
    return false;
  }

  advanceAArch64DecodeGeneration();
  if (MicroASEHandle)
    cs_close(&MicroASEHandle);
  if (InsnBuf)
    cs_free(InsnBuf, 1);
  if (Handle)
    closeHandle(Handle, TargetArch);

  Handle = NewHandle;
  InsnBuf = NewInsnBuf;
  TargetArch = TheArch;
  CurrentMode = Mode;
  // A new handle holds no IT block.
  ThumbIT = TheArch == Arch::ARM && Mode == InstructionMode::Thumb;
  ThumbITPending = 0;
  ThumbITNext = 0;
  ThumbLastEnd.reset();
  MIPSISARevision = Revision;
  MIPSHistoricalISA = Historical;
  MIPSNeedsDecodeGuard =
      NewMIPS &&
      ((Revision == 1 && Mode != InstructionMode::MIPS16) || Revision == 6 ||
       Historical || (Revision == 5 && Mode == InstructionMode::MicroMIPS));
  Detail = true;
  Text = true;
  X86 = std::move(NewX86);
  ARM = std::move(NewARM);
  AArch64 = std::move(NewAArch64);
  MIPS = std::move(NewMIPS);
  RISCV = {};
  InvalidInstructionAddressBits =
      isRISCV(TheArch) || isPowerPC(TheArch)
          ? integerInvalidAddressBits(TheArch, RISCV)
          : mipsInvalidAddressBits(TheArch, Mode);
  GoModule = nullptr;
  return true;
}

void Decoder::configureFor(const BinaryImage &Img) {
  RISCV = Img.RISCV;
  if (isRISCV(TargetArch))
    InvalidInstructionAddressBits =
        integerInvalidAddressBits(TargetArch, RISCV);
  configureX86For(Img);
  if (MIPS) {
    MIPS->setMIPS16Enabled(Img.MIPS && Img.MIPS->HasMIPS16);
    MIPS->setMTEnabled(Img.MIPS && Img.MIPS->HasMT);
    MIPS->setMIPS16E2Enabled(Img.MIPS && Img.MIPS->HasMIPS16 &&
                             Img.MIPS->HasMIPS16E2);
    MIPS->setDSPEnabled(Img.MIPS && Img.MIPS->HasDSP,
                        Img.MIPS && Img.MIPS->HasDSPR2);
    MIPSNeedsDecodeGuard =
        (MIPSISARevision == 1 && CurrentMode != InstructionMode::MIPS16) ||
        MIPSISARevision == 6 || MIPSHistoricalISA || MIPS->hasClassicDSP64() ||
        (MIPSISARevision == 5 && CurrentMode == InstructionMode::MicroMIPS);
    MIPS->setMSAEnabled(Img.MIPS && Img.MIPS->HasMSA && MIPSISARevision == 5);
    const bool FPXX = MIPSFPXXAsFR1 && Img.MIPS && isMIPSO32(Img.Arch) &&
                      Img.MIPS->hasScalarFPXXABI();
    MIPS->setScalarFPEnabled(
        (Img.MIPS && Img.MIPS->hasScalarFPABI(Img.Arch)) || FPXX,
        Img.MIPS && Img.MIPS->hasScalarFP32ABI(Img.Arch), FPXX);
  }
  if (AArch64)
    AArch64->setPreserveImmediateMemory(
        Img.isArm64e() &&
        (Img.MachOCPUSubtype & ~uint32_t(llvm::MachO::CPU_SUBTYPE_MASK)) ==
            macho_loader::arm64e::kCPUSubtypeX1);
  GoModule = AArch64 && Img.ExceptionMetadata.GoModule
                 ? &*Img.ExceptionMetadata.GoModule
                 : nullptr;
}

bool Decoder::init(const BinaryImage &Img) {
  ThumbITPlaces.clear();
  if (Img.Mode == InstructionMode::MixedMIPS) {
    if (!isMIPS(Img.Arch) || !Img.MIPS ||
        Img.MIPS->HasMicroMIPS == Img.MIPS->HasMIPS16)
      return false;
    if (Img.instructionModeAt(Img.Entry))
      return selectMode(Img, Img.Entry);
    for (const auto &[Address, Mode] : Img.MIPS->CodeModeEntries)
      if (Img.instructionModeAt(Address) == Mode)
        return selectMode(Img, Address);
    return false;
  }
  if (Img.Mode != InstructionMode::MixedARMThumb) {
    if (!initWithMIPSRevision(Img.Arch, Img.Mode,
                              Img.MIPS ? Img.MIPS->ISARevision : 2,
                              Img.MIPS ? Img.MIPS->HistoricalISA : 0))
      return false;
    configureFor(Img);
    return true;
  }
  return initARMImageMode(Img);
}

bool Decoder::selectMode(const BinaryImage &Img, va_t Addr,
                         std::optional<InstructionMode> IncomingMode) {
  const auto Mode = Img.instructionModeAt(Addr, IncomingMode);
  if (!Mode)
    return false;
  if (Img.Arch == Arch::ARM &&
      !decoder_detail::isARMInstructionAligned(Addr, *Mode))
    return false;
  if (Addr & mipsInvalidAddressBits(Img.Arch, *Mode))
    return false;
  const uint8_t Revision = Img.MIPS ? Img.MIPS->ISARevision : 2;
  const uint8_t Historical = Img.MIPS ? Img.MIPS->HistoricalISA : 0;
  if (Handle && TargetArch == Img.Arch && CurrentMode == *Mode &&
      (!MIPS ||
       (MIPSISARevision == Revision && MIPSHistoricalISA == Historical))) {
    if (AArch64 || MIPS || isRISCV(Img.Arch))
      configureFor(Img);
    return true;
  }
  const bool WasDetail = Detail;
  const bool WasText = Text;
  if (!initWithMIPSRevision(Img.Arch, *Mode, Revision, Historical))
    return false;
  setDetail(WasDetail);
  setText(WasText);
  if (AArch64 || MIPS || isRISCV(Img.Arch))
    configureFor(Img);
  return true;
}

void Decoder::setStrict(bool S) {
  Strict = S;
  if (X86)
    X86->setStrict(S);
  else if (AArch64)
    AArch64->setStrict(S);
  else if (ARM)
    ARM->setStrict(S);
}

bool Decoder::beginDecode(DecodedInsn &Out) {
  clearDecodeEvidence(Out);
  if (!AArch64)
    return true;
  Out.Raw = nullptr;
  return advanceAArch64DecodeGeneration();
}

namespace {
// The historical selector table must not expand every common decode entry.
LLVM_ATTRIBUTE_NOINLINE bool historicalMIPSWordAvailable(const uint8_t *Bytes,
                                                         size_t Len,
                                                         Arch Target,
                                                         unsigned Level) {
  return Len >= 4 &&
         mips::historicalInstructionAvailable(
             readTargetEndian<uint32_t>(Bytes, archLittleEndian(Target)),
             Level);
}
} // namespace

// RISC-V and PowerPC consume the physical instruction directly in every
// decode mode. The handle and instruction buffer were acquired together when
// the target was installed.
int Decoder::decodeIntegerOne(const uint8_t *Bytes, size_t Len, va_t Addr,
                              DecodedInsn &Out) {
  clearDecodeEvidence(Out);
  if ((Addr & InvalidInstructionAddressBits) || Len < sizeof(uint16_t))
    return 0;

  InsnBuf->illegal = false;
  uint64_t PC = Addr;
  if (!cs_disasm_iter(Handle, &Bytes, &Len, &PC, InsnBuf))
    return 0;
  if (InsnBuf->size == sizeof(uint16_t) && !RISCV.hasCompressed())
    return 0;
  if (InsnBuf->size == ppc::prefix::InstructionBytes && isPowerPC(TargetArch) &&
      (!isPowerPC64(TargetArch) || !ppc::prefix::fitsFetchBlock(Addr)))
    return 0;
  recordPhysicalInsn(InsnBuf, Out);
  return Out.Size;
}

// Capstone keeps a Thumb IT block's conditions in the handle and spends one
// on each instruction it decodes, at whatever address.  A decode that leaves
// a block midway and resumes elsewhere would give the instructions there the
// rest of its conditions, and a governed instruction decoded after that would
// get none: the CFG builder ends a block at a predicated memory access and
// takes up the instruction after it later.  So a decode that does not
// continue the handle's block first spends what is left of it on NOPs, and
// one at an instruction this decoder saw an IT govern replays that IT up to
// the instruction's place.  Every instruction a valid block holds spends one
// place; the ARMv8 forms Capstone decodes without spending one (VSEL, the
// crypto and v8 NEON forms) are unpredictable inside a block.
LLVM_ATTRIBUTE_NOINLINE bool
Decoder::decodeThumbPhysical(const uint8_t *Bytes, size_t Len, va_t Addr) {
  const bool Straight = ThumbLastEnd == Addr;
  if (ThumbITPending && Addr != ThumbITNext)
    for (; ThumbITPending; --ThumbITPending)
      stepThumbHandle(kThumbNop);
  std::optional<ThumbITPlace> Place;
  if (ThumbITPending) {
    Place = ThumbITNextPlace;
  } else if (const auto Found = ThumbITPlaces.find(Addr);
             Found != ThumbITPlaces.end()) {
    if (Straight) {
      // Straight after an instruction that leaves no block open, no IT
      // governs this address, whatever a decode elsewhere recorded.
      Found->second.Refuted = true;
    } else if (!Found->second.Refuted) {
      Place = Found->second;
      stepThumbHandle(Place->IT);
      for (uint8_t Before = 0; Before < Place->Before; ++Before)
        stepThumbHandle(kThumbNop);
      ThumbITPending = thumbITLength(Place->IT) - Place->Before;
    }
  }
  InsnBuf->illegal = false;
  const uint8_t *Code = Bytes;
  size_t Remaining = Len;
  uint64_t PC = Addr;
  if (!cs_disasm_iter(Handle, &Code, &Remaining, &PC, InsnBuf)) {
    ThumbLastEnd.reset();
    // Whether a failed decode inside a block spent a place is unknown:
    // spend every place the handle can hold.
    if (ThumbITPending) {
      for (uint8_t Spent = 0; Spent < kThumbITStatePlaces; ++Spent)
        stepThumbHandle(kThumbNop);
      ThumbITPending = 0;
    }
    return false;
  }
  const va_t End = Addr + InsnBuf->size;
  ThumbLastEnd = End;
  // No instruction starts inside another.
  if (InsnBuf->size > 2)
    if (const auto Inside = ThumbITPlaces.find(Addr + 2);
        Inside != ThumbITPlaces.end())
      Inside->second.Refuted = true;
  if (ThumbITPending)
    --ThumbITPending;
  if (InsnBuf->id == ARM_INS_IT) {
    // An IT inside an IT block is unpredictable, and Capstone stacks the
    // two: the instructions after it decode with no condition.
    if (Place) {
      for (uint8_t Spent = 0; Spent < kThumbITStatePlaces; ++Spent)
        stepThumbHandle(kThumbNop);
      ThumbITPending = 0;
      return true;
    }
    Place = ThumbITPlace{Addr, {InsnBuf->bytes[0], InsnBuf->bytes[1]}, 0};
    ThumbITPending = thumbITLength(Place->IT);
    // Every instruction the block governs whose bytes follow, so that a
    // decode of one gets its condition whichever is decoded first.
    size_t Offset = InsnBuf->size;
    for (ThumbITPlace Governed = *Place;
         Governed.Before < ThumbITPending && Offset + 2 <= Len;
         ++Governed.Before) {
      noteThumbITPlace(Addr + Offset, Governed);
      Offset += thumbInstructionSize(
          readTargetEndian<uint16_t>(Bytes + Offset, /*LittleEndian=*/true));
    }
  } else if (ThumbITPending) {
    ++Place->Before;
  } else {
    return true;
  }
  ThumbITNext = End;
  ThumbITNextPlace = *Place;
  noteThumbITPlace(End, *Place);
  return true;
}

void Decoder::noteThumbITPlace(va_t At, const ThumbITPlace &Place) {
  const auto [Found, Inserted] = ThumbITPlaces.try_emplace(At, Place);
  if (Inserted || Found->second.Refuted)
    return;
  // Two IT instructions claim the address: neither decode is trusted.
  if (Found->second.ITAddr != Place.ITAddr ||
      Found->second.Before != Place.Before || Found->second.IT != Place.IT)
    Found->second.Refuted = true;
}

void Decoder::stepThumbHandle(const std::array<uint8_t, 2> &Encoded) {
  const uint8_t *Code = Encoded.data();
  size_t Remaining = Encoded.size();
  uint64_t PC = 0;
  cs_disasm_iter(Handle, &Code, &Remaining, &PC, InsnBuf);
}

LLVM_ATTRIBUTE_ALWAYS_INLINE bool
Decoder::decodeOtherPhysical(const uint8_t *Bytes, size_t Len, va_t Addr) {
  if (ThumbIT)
    return decodeThumbPhysical(Bytes, Len, Addr);
  InsnBuf->illegal = false;
  const uint8_t *Code = Bytes;
  size_t Remaining = Len;
  uint64_t PC = Addr;
  const bool Decoded =
      X86 && Text ? X86_disasmIterText(Handle, &Code, &Remaining, &PC, InsnBuf)
                  : cs_disasm_iter(Handle, &Code, &Remaining, &PC, InsnBuf);
  return Decoded || (X86 && (decodePrefixedX86Fence(Bytes, Len, Addr) ||
                             decodeX86MpxFallback(Bytes, Len, Addr)));
}

LLVM_ATTRIBUTE_NOINLINE bool Decoder::decodeMIPSProfile(const uint8_t *Bytes,
                                                        size_t Len, va_t Addr) {
  if (MIPSISARevision == 1) {
    if (Len < 4)
      return false;
    const auto Physical =
        readTargetEndian<uint32_t>(Bytes, archLittleEndian(TargetArch));
    const auto Word = MIPS->classicReleaseOneEncoding(Physical);
    if (!Word)
      return false;
    if (*Word != Physical)
      return decodeMIPSEquivalent(Bytes, *Word, Addr);
  }
  if (MIPS->hasClassicDSP64() && MIPSISARevision != 6) {
    // Only the admitted classic DSP64 profile reaches this branch. Its
    // legacy packed forms otherwise pay for a failed physical decode
    // before decoding their equivalent operand template.
    if (const auto Decoded = decodeMIPSDSP64(Bytes, Len, Addr))
      return *Decoded;
  } else if (MIPSISARevision == 6) {
    if (CurrentMode == InstructionMode::MicroMIPS)
      return decodeMicroMIPSRelease6(Bytes, Len, Addr);
    if (Len >= 4) {
      const auto Word =
          readTargetEndian<uint32_t>(Bytes, archLittleEndian(TargetArch));
      if ((Word & 0xffc0003c) == 0x4600001c)
        return decodeR6FloatCompare(Bytes, Word, Addr);
      // The physical decoder aliases paired LL/SC to an offset form and
      // swaps the n64 SC operands. Own SPECIAL3 before public decoding.
      if ((Word & 0xfc00002e) == 0x7c000026)
        return decodeMIPSReservation(Bytes, Word, Addr);
    }
  }
  // POOL32S vector forms have no microMIPS entries in Capstone. Avoid a
  // failed physical decode for every vector arithmetic or load/store opcode.
  const bool VectorPool =
      MIPSISARevision == 5 && CurrentMode == InstructionMode::MicroMIPS &&
      Len >= 4 && (Bytes[archLittleEndian(TargetArch) ? 1 : 0] >> 2) == 0x16;
  if (VectorPool && decodeMIPSASE(Bytes, Len, Addr))
    return true;
  return Mips_disasmOne(Handle, Bytes, Len, Addr, InsnBuf) ||
         (!VectorPool && decodeMIPSASE(Bytes, Len, Addr));
}

int Decoder::decodeMIPSOne(const uint8_t *Bytes, size_t Len, va_t Addr,
                           DecodedInsn &Out) {
  clearDecodeEvidence(Out);
  if (Addr & InvalidInstructionAddressBits)
    return 0;
  InsnBuf->illegal = false;
  bool Decoded = false;
  if (MIPSNeedsDecodeGuard) {
    if (MIPSHistoricalISA) {
      if (!historicalMIPSWordAvailable(Bytes, Len, TargetArch,
                                       MIPSHistoricalISA))
        return 0;
    } else {
      if (!decodeMIPSProfile(Bytes, Len, Addr))
        return 0;
      Decoded = true;
    }
  }
  if (!Decoded && !Mips_disasmOne(Handle, Bytes, Len, Addr, InsnBuf) &&
      !decodeMIPSASE(Bytes, Len, Addr))
    return 0;
  recordPhysicalInsn(InsnBuf, Out);
  if (MIPSISARevision == 6 && CurrentMode != InstructionMode::MicroMIPS)
    Out.MIPSForbiddenFollower = MIPSLifter::r6ForbiddenFollower(
        {Bytes, Len}, archLittleEndian(TargetArch));
  return Out.Size;
}

int Decoder::decodeOne(const uint8_t *Bytes, size_t Len, va_t Addr,
                       DecodedInsn &Out) {
  if (MIPS)
    return decodeMIPSOne(Bytes, Len, Addr, Out);
  return decodePhysicalOne<false>(Bytes, Len, Addr, Out);
}

// An x64 lift has already selected its target. Use that target for physical
// decoding and retry the faulting instruction only after a failed decode.
template <bool X64Lift>
int Decoder::decodePhysicalOne(const uint8_t *Bytes, size_t Len, va_t Addr,
                               DecodedInsn &Out) {
  if constexpr (!X64Lift) {
    if (isRISCV(TargetArch) || isPowerPC(TargetArch))
      return decodeIntegerOne(Bytes, Len, Addr, Out);
  }
  const Arch A = X64Lift ? Arch::X64 : TargetArch;
  if (!beginDecode(Out) || !Handle || !InsnBuf ||
      !decodeOtherPhysical(Bytes, Len, Addr)) {
    if constexpr (X64Lift) {
      if (Bytes && InsnBuf)
        return decodeX64LockedUD0ForLift(Bytes, Len, Addr, Out);
    }
    return 0;
  }

  fixupDecodedInsn(InsnBuf);

  recordPhysicalInsn(InsnBuf, Out);
  if (A == Arch::X64 && Out.Id == X86_INS_UD0)
    recordX64UD0Tail(Bytes, Len, Out);
  if (!X64Lift && AArch64)
    recordAArch64Decode(Bytes, Len, Out, Detail && Text, true);
  // The lift path and CFG classification read the mnemonic (when they need it
  // at all, e.g. x86 push/pop/VCMP width, ARM push/pop, NEON lane) directly
  // from Out.Raw->mnemonic, which capstone already filled.  Copying it into a
  // fixed buffer on every decode was pure hot-path overhead; the SDK
  // disasm/query helpers that render the text also read Out.Raw->mnemonic.
  return Out.Size;
}

int Decoder::decodeOneForLift(const uint8_t *Bytes, size_t Len, va_t Addr,
                              DecodedInsn &Out) {
  if (MIPS)
    return decodeMIPSOne(Bytes, Len, Addr, Out);
  if (AArch64)
    return decodeAArch64ForLift(Bytes, Len, Addr, Out);
  if (TargetArch == Arch::X64)
    return decodePhysicalOne<true>(Bytes, Len, Addr, Out);
  return decodePhysicalOne<false>(Bytes, Len, Addr, Out);
}

int Decoder::decodeOneLight(const uint8_t *Bytes, size_t Len, va_t Addr,
                            DecodedInsn &Out) {
  if (MIPS)
    return decodeMIPSOne(Bytes, Len, Addr, Out);
  if (isRISCV(TargetArch) || isPowerPC(TargetArch))
    return decodeIntegerOne(Bytes, Len, Addr, Out);
  if (!beginDecode(Out) || !Handle || !InsnBuf)
    return 0;
  if (!decodeOtherPhysical(Bytes, Len, Addr))
    return 0;

  if (X86)
    fixupX86MpxDetail(InsnBuf);
  recordPhysicalInsn(InsnBuf, Out);
  if (TargetArch == Arch::X64 && Out.Id == X86_INS_UD0)
    recordX64UD0Tail(Bytes, Len, Out);
  if (AArch64)
    recordAArch64Decode(Bytes, Len, Out, Detail && Text, true);
  return Out.Size;
}

void Decoder::setDetail(bool On) {
  if (On == Detail || Handle == 0)
    return;
  cs_option(Handle, CS_OPT_DETAIL, On ? CS_OPT_ON : CS_OPT_OFF);
  if (MicroASEHandle)
    cs_option(MicroASEHandle, CS_OPT_DETAIL, On ? CS_OPT_ON : CS_OPT_OFF);
  Detail = On;
}

void Decoder::setText(bool On) {
  if (On == Text || Handle == 0)
    return;
  cs_option(Handle, CS_OPT_TEXT, On ? CS_OPT_ON : CS_OPT_OFF);
  if (MicroASEHandle)
    cs_option(MicroASEHandle, CS_OPT_TEXT, On ? CS_OPT_ON : CS_OPT_OFF);
  Text = On;
}

void Decoder::liftToLow(const DecodedInsn &Insn, std::vector<LowOp> &Ops,
                        llvm::ArrayRef<RelocatedAddressOperand> Relocs,
                        llvm::ArrayRef<RelocatedScalarOperand> ScalarRelocs,
                        LowInstructionUndefinedEffects *UndefinedEffects,
                        LowInstructionPreservedState *PreservedState) {
  const size_t OpsStart = Ops.size();
  if (PreservedState)
    *PreservedState = {};
  if (UndefinedEffects) {
    *UndefinedEffects = {};
    UndefinedEffects->Diagnostic =
        "architecture has no audited undefined-output contract";
  }
  if (!AArch64 && Insn.AArch64Occurrence && !hasAArch64OperandDetail(Insn))
    throw UnliftedInstruction(Insn.Addr, aarch64_decode::kInvalidOccurrence,
                              nullptr);
  if (X86) {
    X86->lift(Insn.Raw, Ops, Relocs, ScalarRelocs, UndefinedEffects,
              PreservedState, Insn.UD0Tail);
  } else if (AArch64) {
    liftAArch64ToLow(Insn, Ops, ScalarRelocs);
  } else if (ARM) {
    liftARMToLow(Insn, Ops, ScalarRelocs);
  } else if (MIPS) {
    MIPS->lift(*Insn.Raw, Ops, Insn.MIPSForbiddenFollower);
  } else if (isRISCV(TargetArch) && Insn.Raw) {
    riscv::lift(TargetArch, RISCV, *Insn.Raw, Ops);
  } else if (isPowerPC(TargetArch) && Insn.Raw) {
    ppc::lift(TargetArch, *Insn.Raw, Ops, UndefinedEffects);
  } else {
    throw UnliftedInstruction(Insn.Addr, "no active native lifter", nullptr);
  }
  if (UndefinedEffects && !X86 && !isPowerPC(TargetArch))
    UndefinedEffects->OpCount = Ops.size() - OpsStart;
}

void Decoder::liftWithUndefinedTransfer(
    const DecodedInsn &Insn, std::vector<LowOp> &Ops,
    llvm::ArrayRef<RelocatedAddressOperand> Relocs,
    llvm::ArrayRef<RelocatedScalarOperand> ScalarRelocs,
    LowUndefinedTransfer &Transfer) {
  if (X86 && !Insn.AArch64Occurrence) {
    X86->liftWithUndefinedTransfer(Insn.Raw, Ops, Relocs, ScalarRelocs,
                                   Transfer, Insn.UD0Tail);
    return;
  }
  Transfer = {};
  liftToLow(Insn, Ops, Relocs, ScalarRelocs);
}

void Decoder::fixupDecodedInsn(cs_insn *I) const {
  if (!I)
    return;
  if (X86) {
    fixupX86MpxDetail(I);
    X86Lifter::fixupDecodedInsn(I);
  } else if (AArch64)
    AArch64Lifter::fixupDecodedInsn(I);
  else if (ARM)
    ARMLifter::fixupDecodedInsn(I);
}

bool Decoder::isFunctionTerminator(const DecodedInsn &Insn) const {
  if (!Insn.Raw || ((AArch64 || Insn.AArch64Occurrence) &&
                    !hasAArch64DecodeOccurrence(Insn)))
    return false;
  if (X86)
    return X86Lifter::isFunctionTerminator(Insn.Raw);
  if (AArch64)
    return AArch64Lifter::isFunctionTerminator(Insn.Raw);
  if (ARM)
    return ARMLifter::isFunctionTerminator(Insn.Raw);
  return MIPS ? MIPS->isFunctionTerminator(*Insn.Raw)
              : integerControl(TargetArch, RISCV, *Insn.Raw).terminates();
}

bool Decoder::isAlignmentNop(const DecodedInsn &Insn) const {
  if (!Insn.Raw || !Insn.Size ||
      ((AArch64 || Insn.AArch64Occurrence) &&
       !hasAArch64DecodeOccurrence(Insn)))
    return false;
  if (MIPS)
    return MIPS->isAlignmentNop(*Insn.Raw);
  if (X86 && decoder_detail::isX86AlignmentNop(Insn))
    return true;
  return alignmentNopLength(TargetArch, Insn.Raw->bytes, Insn.Size,
                            currentMode()) == Insn.Size;
}

std::optional<bool> Decoder::returnsToCaller(const DecodedInsn &Insn) const {
  if (!Insn.Raw || ((AArch64 || Insn.AArch64Occurrence) &&
                    !hasAArch64DecodeOccurrence(Insn)))
    return std::nullopt;
  if (X86)
    return X86Lifter::isReturn(Insn.Raw);
  if (AArch64)
    return AArch64Lifter::isReturn(Insn.Raw);
  if (ARM)
    return ARMLifter::isReturn(Insn.Raw);
  if (MIPS)
    return MIPS->isReturn(*Insn.Raw);
  if (isRISCV(TargetArch) || isPowerPC(TargetArch))
    return integerControl(TargetArch, RISCV, *Insn.Raw).Opcode == NdOp::RETURN;
  return std::nullopt;
}

bool Decoder::isResumableTrap(const DecodedInsn &Insn) const {
  if (!Insn.Raw || ((AArch64 || Insn.AArch64Occurrence) &&
                    !hasAArch64DecodeOccurrence(Insn)))
    return false;
  if (X86)
    return X86Lifter::isResumableTrap(Insn.Raw);
  if (AArch64)
    return AArch64Lifter::isResumableTrap(Insn.Raw);
  return ARM && ARMLifter::isResumableTrap(Insn.Raw);
}

va_t Decoder::directCallTarget(const DecodedInsn &Insn) const {
  if (!Insn.Raw || ((AArch64 || Insn.AArch64Occurrence) &&
                    !hasAArch64DecodeOccurrence(Insn)))
    return InvalidVA;
  if (X86)
    return X86Lifter::directCallTarget(Insn.Raw);
  if (AArch64)
    return AArch64Lifter::directCallTarget(Insn.Raw);
  if (ARM)
    return ARMLifter::directCallTarget(Insn.Raw);
  if (MIPS)
    return MIPS->directCallTarget(*Insn.Raw);
  const auto Flow = integerControl(TargetArch, RISCV, *Insn.Raw);
  return Flow.Opcode == NdOp::CALL ? Flow.Target : InvalidVA;
}

} // namespace neverd

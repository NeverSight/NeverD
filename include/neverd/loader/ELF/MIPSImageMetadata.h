//===- MIPSImageMetadata.h - Admitted MIPS ELF profile --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// MIPS ABI and ISA evidence retained by the ELF loader. The architecture
/// identity separately records register width and byte order.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_ELF_MIPSIMAGEMETADATA_H
#define NEVERD_LOADER_ELF_MIPSIMAGEMETADATA_H

#include "neverd/Common.h"
#include "neverd/loader/ELF/MIPSInstructionRelocation.h"

#include "llvm/BinaryFormat/ELF.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace neverd {

enum class MIPSABI : uint8_t { O32, N64, N32, EABI64 };

struct MIPSCodeRegion {
  uint64_t Start, End;
  InstructionMode Mode;
};

struct MIPSImageMetadata {
  MIPSABI ABI = MIPSABI::O32;
  uint32_t ELFFlags = 0;
  /// The admitted instruction profile. Without .MIPS.abiflags, e_flags cannot
  /// distinguish Release 2 from Releases 3 and 5; only the R2 subset is
  /// admitted for that header without the record. Release 6 has distinct
  /// e_flags. MSA requires explicit R5 and FP64 evidence.
  uint8_t ISARevision = 2;
  /// Historical MIPS I-V architecture level, independent of MIPS32/64 releases.
  /// Zero denotes the release-based ISA; historical profiles use revision zero.
  uint8_t HistoricalISA = 0;
  /// The ELF admits both classic and microMIPS code, not a global micro mode.
  bool HasMicroMIPS = false;
  /// MIPS16e32 code; mutually exclusive with the microMIPS ASE.
  bool HasMIPS16 = false;
  /// MIPS16e2 requires its own .MIPS.abiflags ASE evidence.
  bool HasMIPS16E2 = false;
  /// MT control operations require explicit ABI feature evidence.
  bool HasMT = false;
  /// DSP/DSPR2 execution in classic o32/n64 or microMIPS o32 code.
  bool HasDSP = false;
  bool HasDSPR2 = false;
  /// MSA in classic or microMIPS32r5/o32 code with FP64 register mode.
  bool HasMSA = false;
  /// The PlayStation 2's R5900 (EF_MIPS_MACH_5900): MIPS III without 64-bit
  /// multiplication and division, LL/SC or double precision, with the
  /// Emotion Engine's own instructions and interlocked HI and LO.
  bool R5900 = false;
  std::map<uint64_t, InstructionMode> CodeModeEntries;
  std::vector<MIPSCodeRegion> CodeRegions;
  bool HasABIFlags = false;
  /// GNU MIPS FP ABI tag, when supplied by .MIPS.abiflags. Integer analysis
  /// does not establish support for these floating-point calling conventions.
  std::optional<uint8_t> FPABI;
  /// MIPS_AFL_FLAGS1_ODDSPREG: the code uses odd-numbered single-precision
  /// registers.
  bool OddSingleRegisters = false;
  /// Linker-supplied GP on ordinary entry to fixed-address non-PIC code.
  /// Stored at GPR width, including sign extension for n32.
  std::optional<uint64_t> EntryGP;
  /// Linked GP used to authenticate a function-local PIC address calculation.
  /// This value does not describe the caller's incoming GP.
  std::optional<uint64_t> PICGP;
  /// Primary local GOT cells holding an unmapped, 64-KiB-aligned page base.
  /// A following signed displacement can still address an allocated object.
  /// Cells are recorded in table order.
  std::vector<va_t> UnmappedGOTPageSlots;

  struct GOTDataBinding {
    va_t Slot;
    std::string Name;
    bool Weak;
  };
  /// Objects looked up by name in the primary GOT, including interposable
  /// definitions in shared libraries. Only an undefined weak can be absent.
  std::vector<GOTDataBinding> GOTDataBindings;

  struct ImportVersion {
    std::string Library;
    std::string Version;
  };
  /// GNU version requirements attached to strong undefined function symbols
  /// in the dynamic linker's primary GOT. They describe the entry binding.
  std::map<va_t, ImportVersion> RequiredImportVersions;

  /// Retained linked instruction relocations, sorted by instruction VA. They
  /// authenticate individual fields, never unrelated equal-valued literals.
  std::vector<MIPSInstructionRelocation> InstructionRelocations;

  Arch architecture(bool LittleEndian) const {
    if (ABI == MIPSABI::EABI64)
      return Arch::MIPS64EABIEL;
    if (ABI == MIPSABI::N64)
      return LittleEndian ? Arch::MIPS64EL : Arch::MIPS64;
    if (ABI == MIPSABI::N32)
      return LittleEndian ? Arch::MIPS64N32EL : Arch::MIPS64N32;
    if (HistoricalISA >= 3 || (ELFFlags & llvm::ELF::EF_MIPS_32BITMODE))
      return LittleEndian ? Arch::MIPS64O32EL : Arch::MIPS64O32;
    return LittleEndian ? Arch::MIPS32EL : Arch::MIPS32;
  }

  /// Whether code keeps the position-independent calling convention: a callee
  /// finds its own address in $25, so each call through a register uses it.
  bool passesCalleeAddress() const {
    return ELFFlags & (llvm::ELF::EF_MIPS_PIC | llvm::ELF::EF_MIPS_CPIC);
  }

  /// An explicit scalar hard-float ABI with 64-bit FPRs (FR=1).
  bool hasScalarFP64ABI(bool Wide) const { return FPABI == (Wide ? 1 : 6); }
  /// o32 FPXX code that leaves the odd single-precision registers alone
  /// means the same under either FR mode, so a reader may take it as FR=1.
  /// It establishes no FR mode: the scalar FPR profile above excludes it.
  bool hasScalarFPXXABI() const {
    return FPABI == 5 && !OddSingleRegisters && ISARevision >= 1 &&
           ISARevision != 6 && !HistoricalISA;
  }

  /// The o32 hard-double ABI uses 32-bit FPRs, pairing even/odd registers
  /// for doubles. FPXX does not establish the runtime FR mode.
  bool hasScalarFP32ABI(bool Wide) const {
    return !Wide && ISARevision != 6 && FPABI == 1;
  }
  bool hasScalarFP32ABI(Arch Target) const {
    return hasScalarFP32ABI(!isMIPSO32(Target));
  }
  bool hasScalarFP64ABI(Arch Target) const {
    return hasScalarFP64ABI(!isMIPSO32(Target));
  }
  bool hasScalarFPABI(Arch Target) const {
    return hasScalarFPABI(!isMIPSO32(Target));
  }

  bool hasScalarFPABI(bool Wide) const {
    return hasScalarFP64ABI(Wide) || hasScalarFP32ABI(Wide);
  }
};

} // namespace neverd

#endif // NEVERD_LOADER_ELF_MIPSIMAGEMETADATA_H

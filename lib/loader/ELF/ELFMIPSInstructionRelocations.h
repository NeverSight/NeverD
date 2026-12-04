//===- ELFMIPSInstructionRelocations.h - Retained MIPS fields -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Normalize linked ELF symbolic instruction fields without modifying bytes.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_LOADER_ELF_ELFMIPSINSTRUCTIONRELOCATIONS_H
#define NEVERD_LIB_LOADER_ELF_ELFMIPSINSTRUCTIONRELOCATIONS_H

#include "neverd/loader/ELF/MIPSInstructionRelocation.h"

#include "llvm/BinaryFormat/ELF.h"

namespace neverd {
struct BinaryImage;
namespace elf_loader {
struct MIPSPackedGPField {
  MIPSImmediatePart Part;
  InstructionMode Mode;
};

/// ELF64 packs the three operations on GP - (S + A) into one r_info.
inline std::optional<MIPSPackedGPField>
mipsPackedGPDisplacement(uint32_t Type) {
  using namespace llvm::ELF;
  constexpr uint32_t Classic = R_MIPS_GPREL16 | (R_MIPS_SUB << 8);
  constexpr uint32_t Micro = R_MICROMIPS_GPREL16 | (R_MICROMIPS_SUB << 8);
  switch (Type) {
  case Classic | (R_MIPS_HI16 << 16):
    return MIPSPackedGPField{MIPSImmediatePart::Hi16,
                             InstructionMode::MIPSClassic};
  case Classic | (R_MIPS_LO16 << 16):
    return MIPSPackedGPField{MIPSImmediatePart::Lo16,
                             InstructionMode::MIPSClassic};
  case Micro | (R_MICROMIPS_HI16 << 16):
    return MIPSPackedGPField{MIPSImmediatePart::Hi16,
                             InstructionMode::MicroMIPS};
  case Micro | (R_MICROMIPS_LO16 << 16):
    return MIPSPackedGPField{MIPSImmediatePart::Lo16,
                             InstructionMode::MicroMIPS};
  default:
    return std::nullopt;
  }
}

void collectMIPSInstructionRelocations(BinaryImage &Image);
} // namespace elf_loader
} // namespace neverd

#endif // NEVERD_LIB_LOADER_ELF_ELFMIPSINSTRUCTIONRELOCATIONS_H

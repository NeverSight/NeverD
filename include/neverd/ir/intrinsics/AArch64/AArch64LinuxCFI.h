//===- AArch64LinuxCFI.h - Linux KCFI breakpoint operands -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_INTRINSICS_AARCH64_AARCH64LINUXCFI_H
#define NEVERD_IR_INTRINSICS_AARCH64_AARCH64LINUXCFI_H

#include <cstdint>
#include <optional>
#include <string>

namespace neverd::aarch64_linux {

/// arch/arm64/kernel/traps.c reads X[target] and the low word of X[type]
/// from pt_regs. Neither register is a normal explicit BRK operand.
struct CFIBreak {
  uint16_t Code;

  unsigned target() const { return Code & 31; }
  unsigned type() const { return (Code >> 5) & 31; }

  std::string constraints() const {
    return "{x" + std::to_string(target()) + "},{x" + std::to_string(type()) +
           "},~{memory}";
  }
};

inline std::optional<CFIBreak> cfiBreak(uint64_t Code) {
  if (Code < 0x8000 || Code > 0x83FF)
    return std::nullopt;
  const CFIBreak Op{static_cast<uint16_t>(Code)};
  // KCFI uses distinct GPRs, not the platform, frame, link or zero register.
  const auto GPR = [](unsigned R) { return R < 29 && R != 18; };
  if (!GPR(Op.target()) || !GPR(Op.type()) || Op.type() == Op.target())
    return std::nullopt;
  return Op;
}

inline constexpr char BadCFIBreak[] = "invalid arm64 Linux CFI breakpoint";

} // namespace neverd::aarch64_linux

#endif // NEVERD_IR_INTRINSICS_AARCH64_AARCH64LINUXCFI_H

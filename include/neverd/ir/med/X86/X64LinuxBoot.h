//===- X64LinuxBoot.h - Linked Xen PVH entry and exit --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_X86_X64LINUXBOOT_H
#define NEVERD_IR_MED_X86_X64LINUXBOOT_H

#include "neverd/Common.h"

#include <cstdint>
#include <optional>

namespace neverd {
struct BinaryImage;
struct MedBlock;
struct MedFunc;
struct MedOp;

/// The Linux boot protocol supplies the physical boot_params address in
/// RSI and jumps to the ELF physical entry. No C return address is pushed.
struct X64LinuxBootJump {
  va_t Site;
  uint32_t Target;
  uint32_t BootParams;
};

std::optional<X64LinuxBootJump> x64LinuxBootJump(const BinaryImage &Image,
                                                 const MedFunc &Func,
                                                 const MedBlock &Block,
                                                 const MedOp &Branch);

} // namespace neverd

#endif

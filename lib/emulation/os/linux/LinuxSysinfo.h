//===- LinuxSysinfo.h - Guest sysinfo memory fields ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_EMULATION_LINUXSYSINFO_H
#define NEVERD_EMULATION_LINUXSYSINFO_H

#include "neverd/emulation/LinuxKernelOptions.h"

#include "llvm/Support/Endian.h"

namespace neverd::emulation::linux_model {

inline bool validRAMCounts(const LinuxSystemInfo &S) {
  return S.FreeRAM <= S.TotalRAM && S.TotalHigh <= S.TotalRAM &&
         S.FreeHigh <= S.TotalHigh && S.FreeHigh <= S.FreeRAM;
}

/// include/uapi/linux/sysinfo.h. si_meminfo fills only these two
/// disjoint ranges. The userspace syscall supplies the intervening fields.
template <unsigned Width> struct SysinfoMemory {
  static_assert(Width == 4 || Width == 8);
  static constexpr unsigned RAMOffset = 4 * Width;
  static constexpr unsigned HighOffset = 11 * Width;
  std::array<uint8_t, 4 * Width> RAM;
  std::array<uint8_t, 2 * Width + 4> High;

  explicit SysinfoMemory(const LinuxSystemInfo &S) {
    using namespace llvm::support::endian;
    auto Word = [](uint8_t *P, uint64_t Value) {
      if constexpr (Width == 4)
        write32le(P, uint32_t(Value));
      else
        write64le(P, Value);
    };
    Word(RAM.data(), S.TotalRAM);
    Word(RAM.data() + Width, S.FreeRAM);
    Word(RAM.data() + 2 * Width, S.SharedRAM);
    Word(RAM.data() + 3 * Width, S.BufferRAM);
    Word(High.data(), S.TotalHigh);
    Word(High.data() + Width, S.FreeHigh);
    write32le(High.data() + 2 * Width, S.MemUnit);
  }
};

} // namespace neverd::emulation::linux_model
#endif

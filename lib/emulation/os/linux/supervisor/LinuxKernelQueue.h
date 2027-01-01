//===- LinuxKernelQueue.h - Stopped guest list updates -----------*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_EMULATION_LINUXKERNELQUEUE_H
#define NEVERD_EMULATION_LINUXKERNELQUEUE_H

#include "LinuxKernelReader.h"

#include "llvm/Support/Endian.h"

namespace neverd::emulation::linux_supervisor {
/// The guest stays stopped while a single-caller queue helper runs. Check the
/// lock and every destination before modifying either side of a link.
struct QueueMemory {
  ExecutionBackend &CPU;
  KernelServices &Services;
  struct Links {
    uint64_t Next, Prev;
  };
  struct Field {
    uint64_t Address, Value;
    unsigned Width = 8;
  };

  llvm::Expected<Links> links(uint64_t Address, llvm::StringRef NextName,
                              llvm::StringRef PrevName) const {
    const unsigned Width = CPU.architecture() == GuestArchitecture::X86 ? 4 : 8;
    auto Next = readKernelPointer(CPU, Address, Services.Transferred, NextName);
    if (!Next)
      return Next.takeError();
    auto Prev =
        readKernelPointer(CPU, Address + Width, Services.Transferred, PrevName);
    if (!Prev)
      return Prev.takeError();
    return Links{*Next, *Prev};
  }

  llvm::Error checkLock(uint64_t Address, llvm::StringRef Name) const {
    auto Lock =
        readKernelWord<uint32_t>(CPU, Address, Services.Transferred, Name);
    if (!Lock)
      return Lock.takeError();
    if (*Lock)
      return failure(Name + " requires an uncontended qspinlock");
    return writable(Address, 4);
  }

  llvm::Error update(llvm::ArrayRef<Field> Fields,
                     std::optional<uint64_t> Ticks = std::nullopt) const {
    uint64_t Left =
        limits::emulation::kLinuxKernelMaxServiceBytes - Services.Transferred;
    for (const auto &F : Fields) {
      if (F.Width > Left)
        return failure("kernel memory helper budget exhausted");
      Left -= F.Width;
      if (auto E = writable(F.Address, F.Width))
        return E;
    }
    if (Ticks) {
      if (Left < 8)
        return failure("kernel memory helper budget exhausted");
      return updateTimed(Fields, *Ticks);
    }
    for (const auto &F : Fields) {
      uint8_t Bytes[8];
      llvm::support::endian::write64le(Bytes, F.Value);
      if (auto E = Services.store(CPU, F.Address,
                                  llvm::ArrayRef(Bytes).take_front(F.Width)))
        return E;
    }
    return llvm::Error::success();
  }

private:
  llvm::Error updateTimed(llvm::ArrayRef<Field> Fields, uint64_t Ticks) const;
  llvm::Error writable(uint64_t Address, unsigned Width) const {
    auto OK = CPU.canAccess(Address, Width, Write);
    if (!OK)
      return OK.takeError();
    if (!*OK)
      return failure("kernel queue field is not writable");
    return llvm::Error::success();
  }
};
} // namespace neverd::emulation::linux_supervisor

#endif

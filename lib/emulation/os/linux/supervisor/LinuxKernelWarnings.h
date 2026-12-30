//===- LinuxKernelWarnings.h - Guest warning sites --------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_EMULATION_LINUXKERNELWARNINGS_H
#define NEVERD_EMULATION_LINUXKERNELWARNINGS_H

#include "neverd/emulation/IntegerABI.h"

#include "llvm/Support/JSON.h"

#include <optional>
#include <string>
#include <vector>

namespace neverd::modules {
class ModuleImage;
}
namespace neverd::emulation::linux_supervisor {
struct KernelLayout;
struct KernelServices;

/// An opt-in subset of Linux lib/bug.c. Never classify an instruction by
/// opcode alone. Each warning has to match the original module, table entry,
/// direct call, return address and literal diagnostic.
class KernelWarnings {
public:
  static llvm::Expected<KernelWarnings> decode(const llvm::json::Value &Input,
                                               GuestArchitecture ISA);
  llvm::Error bind(const modules::ModuleImage &Module,
                   const KernelLayout &Layout, KernelServices &Services,
                   ExecutionBackend &CPU);
  bool handles(llvm::StringRef Name) const;
  llvm::Error enter(ExecutionBackend &CPU, const IntegerABI &ABI,
                    KernelServices &Services, const KernelLayout &Layout,
                    uint64_t Gate);
  std::optional<uint64_t> pendingInstruction() const;
  llvm::Error complete(ExecutionBackend &CPU, KernelServices &Services,
                       const KernelLayout &Layout, uint64_t &PC);
  llvm::json::Object report() const;

private:
  struct Site {
    std::string File, Message;
    uint32_t Offset = 0;
    uint16_t Line = 0;
    uint64_t Address = 0, PC = 0, Source = 0, Format = 0;
    unsigned Reported = 0, Suppressed = 0;
  };
  llvm::Error validate(ExecutionBackend &CPU, KernelServices &Services,
                       const KernelLayout &Layout, Site &Item, bool Initial);
  llvm::Error record(ExecutionBackend &CPU, KernelServices &Services,
                     Site &Item);
  llvm::StringRef importName() const;
  unsigned stride() const { return WithFormat ? 16 : 12; }
  std::vector<Site> Sites;
  std::optional<size_t> Pending;
  uint64_t Target = 0;
  bool WithFormat = false, Absolute = false, Panic = false, Panicked = false;
};
} // namespace neverd::emulation::linux_supervisor
#endif

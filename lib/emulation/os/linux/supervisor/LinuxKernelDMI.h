//===- LinuxKernelDMI.h - Standalone module DMI queries -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_EMULATION_LINUXKERNELDMI_H
#define NEVERD_EMULATION_LINUXKERNELDMI_H

#include "llvm/Support/JSON.h"

#include <map>
#include <optional>
#include <set>
#include <vector>

namespace neverd::emulation {
class ExecutionBackend;

namespace linux_supervisor {
struct KernelServices;

/// Closed guest inventory. Pointers returned by dmi_get_system_info remain
/// valid for the entire instance. A table match returns a guest record.
class KernelDMI {
public:
  static constexpr uint64_t Base = 0x30800000;
  static llvm::Expected<KernelDMI> decode(const llvm::json::Value &Input);
  llvm::ArrayRef<uint8_t> bytes() const { return Data; }
  llvm::json::Object report() const;

  static bool handles(llvm::StringRef Name);
  llvm::Expected<uint64_t> call(KernelServices &Services, ExecutionBackend &CPU,
                                llvm::StringRef Name, uint64_t A, uint64_t B);
  struct MatchCallback {
    uint64_t Entry, Object, Next;
    unsigned Scanned, Matches;
  };
  const std::optional<MatchCallback> &pending() const { return Pending; }
  llvm::Expected<uint64_t> resume(KernelServices &Services,
                                  ExecutionBackend &CPU, uint32_t Result);

private:
  llvm::Expected<uint64_t> scan(KernelServices &Services, ExecutionBackend &CPU,
                                bool First, uint64_t A, unsigned Start,
                                unsigned Matches);
  llvm::StringRef value(size_t Offset) const;
  std::optional<MatchCallback> Pending;
  uint64_t CallbacksReturned = 0;
  std::map<unsigned, size_t> Fields;
  std::set<std::string> OEM;
  std::vector<uint8_t> Data;
};
} // namespace linux_supervisor
} // namespace neverd::emulation
#endif

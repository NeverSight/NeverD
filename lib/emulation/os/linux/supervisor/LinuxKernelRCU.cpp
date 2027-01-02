//===- LinuxKernelRCU.cpp - One preemptible RCU reader -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelReader.h"

#include "llvm/Support/Endian.h"

namespace neverd::emulation::linux_supervisor {

llvm::Error KernelRCURead::decode(const llvm::json::Value &Input,
                                  GuestArchitecture ISA, uint64_t TaskBase,
                                  uint64_t TaskBytes) {
  using namespace execution_json;
  const auto *O = Input.getAsObject();
  if (!O)
    return failure("rcu_read requires an object");
  if (auto E = keys(*O, {"task", "nesting_offset", "special_offset"}))
    return E;
  if (auto E = decodeAddress(*O, ISA, TaskBase, TaskBytes, "rcu_read"))
    return E;
  const uint64_t Max = ISA == GuestArchitecture::X86 ? UINT32_MAX : UINT64_MAX;
  for (auto [Name, Field] : {std::pair{"nesting_offset", &Nesting},
                             std::pair{"special_offset", &Special}}) {
    auto Value = number(O->get(Name), Name);
    if (!Value)
      return Value.takeError();
    if (*Value % 4 ||
        *Value > limits::emulation::kLinuxKernelMaxTaskBytes - 4 ||
        Max - Task < *Value + 3 || (TaskBytes && TaskBytes < *Value + 4))
      return failure("invalid rcu_read task field offset");
    *Field = *Value;
  }
  if (Nesting == Special)
    return failure("overlapping rcu_read task fields");
  return llvm::Error::success();
}

bool KernelRCURead::agreesWith(const KernelTaskState &State) const {
  auto Separate = [&](uint64_t Field) {
    return Field + 4 <= State.Offset || State.Offset + State.StateSize <= Field;
  };
  return Task == State.Task && Separate(Nesting) && Separate(Special);
}

llvm::Error KernelRCURead::update(KernelServices &S, ExecutionBackend &CPU,
                                  bool Enter) const {
  if (Current && *Current != Task)
    return failure("rcu_read task no longer matches SP_EL0");
  auto Depth = readKernelWord<uint32_t>(CPU, Task + Nesting, S.Transferred,
                                        "rcu_read_lock_nesting");
  if (!Depth)
    return Depth.takeError();
  // kernel/rcu/tree_plugin.h bounds positive nesting with RCU_NEST_PMAX.
  // Negative signed values are internal RCU states, outside this model.
  constexpr uint32_t MaxDepth = INT32_MAX / 2;
  if (*Depth > MaxDepth || (Enter ? *Depth == MaxDepth : *Depth == 0))
    return failure("invalid rcu_read_lock_nesting transition");
  if (!Enter && *Depth == 1) {
    auto Pending = readKernelWord<uint32_t>(CPU, Task + Special, S.Transferred,
                                            "rcu_read_unlock_special");
    if (!Pending)
      return Pending.takeError();
    if (*Pending)
      return failure("outer RCU unlock requires rcu_read_unlock_special");
  }
  uint8_t Bytes[4];
  llvm::support::endian::write32le(Bytes, Enter ? *Depth + 1 : *Depth - 1);
  return S.store(CPU, Task + Nesting, Bytes);
}
} // namespace neverd::emulation::linux_supervisor

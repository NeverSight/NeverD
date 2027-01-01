//===- LinuxKernelCompletion.cpp - Immediate single-caller completions
//-----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// kernel/sched/completion.c uses an unsigned counter and a simple wait
/// queue. Leave every operation that would schedule or signal another task
/// to a guest with a scheduler. No modeled wait advances guest time.

#include "LinuxKernelImage.h"
#include "LinuxKernelQueue.h"

#include "neverd/emulation/CPU.h"

namespace neverd::emulation::linux_supervisor {
bool isCompletionWait(llvm::StringRef Name) {
  if (!Name.consume_front("wait_for_completion"))
    return false;
  return Name.empty() || Name == "_timeout" || Name == "_io" ||
         Name == "_io_timeout" || Name == "_interruptible" ||
         Name == "_interruptible_timeout" || Name == "_killable" ||
         Name == "_killable_timeout" || Name == "_state";
}

llvm::Error KernelServices::completionCall(ExecutionBackend &CPU,
                                           const IntegerABI &ABI,
                                           llvm::StringRef Name,
                                           uint64_t Address, uint64_t Timeout) {
  if (!QSpinlocks)
    return failure("completion requires spinlock_layout");
  if (Name == "wait_for_completion_state" && !WaitForCompletionState)
    return failure("wait_for_completion_state is unavailable on this gki");
  const bool I386 = CPU.architecture() == GuestArchitecture::X86;
  const unsigned Width = I386 ? 4 : 8;
  if (!Address || Address % Width ||
      Address > (I386 ? UINT32_MAX : UINT64_MAX) - (4 * Width - 1))
    return failure("invalid completion address");
  auto Return = [&](uint64_t Value) {
    return CPU.writeRegister(ABI.info().Result, {Value, 0});
  };
  auto Done =
      readKernelWord<uint32_t>(CPU, Address, Transferred, "completion.done");
  if (!Done)
    return Done.takeError();
  const bool Query = Name == "completion_done";
  const bool Try = Name == "try_wait_for_completion";
  if (!*Done && (Query || Try))
    return Return(0);

  // Both done and the swait lock are u32, padded to pointer alignment.
  QueueMemory Memory{CPU, *this};
  if (auto E = Memory.checkLock(Address + Width, "completion wait lock"))
    return E;
  if (Query)
    return Return(1);
  const bool Expire = !*Done && DriverPolicy &&
                      DriverPolicy->ExpireCompletionTimeouts &&
                      (Name == "wait_for_completion_timeout" ||
                       Name == "wait_for_completion_io_timeout") &&
                      Timeout < uint64_t(I386 ? INT32_MAX : INT64_MAX);
  if (Expire || Name == "complete" || Name == "complete_all") {
    const uint64_t List = Address + 2 * Width;
    auto Ends = Memory.links(List, "completion.next", "completion.prev");
    if (!Ends)
      return Ends.takeError();
    if (Ends->Next != List || Ends->Prev != List)
      return failure("completion requires an empty simple wait queue");
    if (Expire) {
      // The caller supplied the finite wait outcome. No other waiters
      // run and neither the completion nor the guest clock is modified.
      ++DriverPolicy->ExpiredCompletions;
      return Return(0);
    }
    if (Name == "complete_all")
      return Memory.update({{Address, UINT32_MAX, 4}});
    if (*Done == UINT32_MAX)
      return llvm::Error::success();
    return Memory.update({{Address, *Done + 1, 4}});
  }
  if (!*Done)
    return failure("completion wait would require scheduling");
  if (*Done != UINT32_MAX)
    if (auto E = Memory.update({{Address, *Done - 1, 4}}))
      return E;
  if (Try)
    return Return(1);
  if (Name.ends_with("_timeout"))
    return Return(Timeout ? Timeout : 1);
  if (Name == "wait_for_completion" || Name == "wait_for_completion_io")
    return llvm::Error::success();
  return Return(0);
}
} // namespace neverd::emulation::linux_supervisor

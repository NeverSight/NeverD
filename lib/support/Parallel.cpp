//===- Parallel.cpp - Large-stack task scheduling
//-----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// oneTBB scheduling with a synchronous native coordinator and checked stacks.
///
//===----------------------------------------------------------------------===//

#include "neverd/support/Parallel.h"

#include "neverd/support/StackSizeMain.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <exception>

#if defined(__linux__)
#include <sys/resource.h>
#endif

// A sanitizer follows a thread's stack by its own means and would have to be
// told of every change of it.
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define NEVERD_SANITIZES_STACKS 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) ||     \
    __has_feature(memory_sanitizer)
#define NEVERD_SANITIZES_STACKS 1
#endif
#endif
#if defined(__linux__) && defined(__GLIBC__) &&                                \
    (defined(__x86_64__) || defined(__aarch64__)) &&                           \
    !defined(NEVERD_SANITIZES_STACKS)
#define NEVERD_SWITCHES_STACKS 1
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>
#endif

namespace neverd {
namespace {

/// The stack a thread runs on, from its lowest byte.
struct StackRange {
  uintptr_t Low = 0;
  size_t Bytes = 0;
  bool holds(uintptr_t Address) const { return Address - Low < Bytes; }
};
#if defined(__linux__)
/// The calling thread's, once it is known for good: the one the system gave a
/// thread is the thread's while it lives, across fork() as well, and
/// runOnNewStack() puts the one it made here while it lasts. The first
/// thread's own grows, up to a limit the program can change.
thread_local constinit StackRange KnownStack;
#endif

} // namespace

#if defined(NEVERD_SWITCHES_STACKS)
namespace {

/// At most one idle mapping for synchronous requests. Clear the pages
/// nearest the top and discard the rest before handing it to another caller.
struct PipelineStackSlot {
  std::atomic<void *> Idle{nullptr};

  ~PipelineStackSlot() {
    if (void *Room = Idle.load())
      ::munmap(Room, static_cast<size_t>(::sysconf(_SC_PAGESIZE)) +
                         kDecompilerMainStackSize);
  }

  bool release(void *Room, size_t Page) {
    // Idle virtual memory also counts against these per-process limits.
    // Leave the entire mapping to the host when it has set either one.
    struct rlimit Limit;
    if (Idle.load() || ::getrlimit(RLIMIT_AS, &Limit) != 0 ||
        Limit.rlim_cur != RLIM_INFINITY ||
        ::getrlimit(RLIMIT_DATA, &Limit) != 0 ||
        Limit.rlim_cur != RLIM_INFINITY)
      return false;
    constexpr size_t DeepBytes =
        kDecompilerMainStackSize - kDecompilerWarmStackBytes;
    auto *Stack = static_cast<char *>(Room) + Page;
    if (DeepBytes % Page || ::madvise(Stack, DeepBytes, MADV_DONTNEED) != 0)
      return false;
    std::memset(Stack + DeepBytes, 0, kDecompilerWarmStackBytes);
    void *Empty = nullptr;
    return Idle.compare_exchange_strong(Empty, Room);
  }
};

bool runGuarded(size_t Bytes, void (*Body)(void *), void *Context,
                PipelineStackSlot *Slot) {
  const size_t Page = static_cast<size_t>(::sysconf(_SC_PAGESIZE));
  void *Room = Slot ? Slot->Idle.exchange(nullptr) : nullptr;
  if (!Room) {
    Room =
        ::mmap(nullptr, Page + Bytes, PROT_READ | PROT_WRITE,
               MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_STACK, -1, 0);
    if (Room == MAP_FAILED)
      return false;
    // One page below the stack faults, as below a thread's.
    if (::mprotect(Room, Page, PROT_NONE) != 0) {
      ::munmap(Room, Page + Bytes);
      return false;
    }
  }
  struct Switch {
    void (*Body)(void *);
    void *Context;
    std::exception_ptr Failure;
    ucontext_t Before, On;
  } Run{Body, Context, {}, {}, {}};
  // A new context takes no pointer of its own.
  static thread_local constinit Switch *Starting = nullptr;
  char *const Stack = static_cast<char *>(Room) + Page;
  if (::getcontext(&Run.On) != 0) {
    ::munmap(Room, Page + Bytes);
    return false;
  }
  Run.On.uc_stack.ss_sp = Stack;
  Run.On.uc_stack.ss_size = Bytes;
  Run.On.uc_link = &Run.Before;
  ::makecontext(
      &Run.On,
      [] {
        Switch &Run = *Starting;
        try {
          Run.Body(Run.Context);
        } catch (...) {
          Run.Failure = std::current_exception();
        }
      },
      0);
  const StackRange Before = KnownStack;
  KnownStack = {reinterpret_cast<uintptr_t>(Stack), Bytes};
  Starting = &Run;
  const bool Ran = ::swapcontext(&Run.Before, &Run.On) == 0;
  KnownStack = Before;
  if (!Ran || !Slot || !Slot->release(Room, Page))
    ::munmap(Room, Page + Bytes);
  if (Run.Failure)
    std::rethrow_exception(Run.Failure);
  return Ran;
}

} // namespace
#endif

bool runOnNewStack(size_t Bytes, void (*Body)(void *), void *Context) {
#if defined(NEVERD_SWITCHES_STACKS)
  return runGuarded(Bytes, Body, Context, nullptr);
#else
  (void)Bytes;
  (void)Body;
  (void)Context;
  return false;
#endif
}

} // namespace neverd

#if NEVERD_USE_TBB
#include "oneapi/tbb/global_control.h"
#include "oneapi/tbb/task_arena.h"
#include "oneapi/tbb/task_group.h"

#include <stdexcept>

#if defined(_MSC_VER)
#include <intrin.h>
#endif
#if defined(__linux__)
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace neverd {
namespace {

thread_local bool InPipelineTask = false;

struct SchedulerLifetime {
  oneapi::tbb::global_control Stack{
      oneapi::tbb::global_control::thread_stack_size,
      kDecompilerWorkerStackSize};
  oneapi::tbb::task_scheduler_handle Retain{oneapi::tbb::attach{}};
};

#if defined(__linux__)
/// Whether the thread is the one the process started with. A cached negative
/// only spares the thread the rejection of one with a small limit; the actual
/// stack is always checked before it is lent.
bool onInitialThread() {
  thread_local const bool Initial = ::syscall(SYS_gettid) == ::getpid();
  return Initial;
}

/// The stack the thread runs on; empty where the system does not say. Asking
/// takes system calls, which the many short phases of a small program would
/// make for each worker.
StackRange currentStack() {
  if (KnownStack.Bytes)
    return KnownStack;
  pthread_attr_t Attr;
  if (pthread_getattr_np(pthread_self(), &Attr) != 0)
    return {};
  void *Address = nullptr;
  size_t Bytes = 0;
  const int Result = pthread_attr_getstack(&Attr, &Address, &Bytes);
  pthread_attr_destroy(&Attr);
  if (Result != 0)
    return {};
  const StackRange Stack{reinterpret_cast<uintptr_t>(Address), Bytes};
  if (!onInitialThread())
    KnownStack = Stack;
  return Stack;
}
#endif

bool hasWorkerStack() {
#ifdef _WIN32
  // VirtualQuery finds the reservation base, including uncommitted pages.
  // The current stack limits alone may describe only the committed range.
  MEMORY_BASIC_INFORMATION Info{};
  ULONG_PTR Low = 0, High = 0;
  GetCurrentThreadStackLimits(&Low, &High);
  if (!VirtualQuery(reinterpret_cast<const void *>(Low), &Info, sizeof(Info)) ||
      !Info.AllocationBase)
    return false;
  const auto Base = reinterpret_cast<uintptr_t>(Info.AllocationBase);
  return High >= Base && High - Base >= kDecompilerWorkerStackSize;
#elif defined(__APPLE__)
  return pthread_get_stacksize_np(pthread_self()) >= kDecompilerWorkerStackSize;
#elif defined(__linux__)
  return currentStack().Bytes >= kDecompilerWorkerStackSize;
#else
  return false;
#endif
}

// Inspect this small native frame. AddressSanitizer may place an address-taken
// local on a separate allocation, and inlining could select a large caller
// frame.
#ifdef _MSC_VER
__declspec(noinline)
#else
__attribute__((noinline))
#endif
bool hasSpareWorkerStack() {
#ifdef _MSC_VER
  const void *Frame = _AddressOfReturnAddress();
#else
  const void *Frame = __builtin_frame_address(0);
#endif
  const auto Cursor = reinterpret_cast<uintptr_t>(Frame);
  uintptr_t Base = 0;
#ifdef _WIN32
  MEMORY_BASIC_INFORMATION Info{};
  if (!VirtualQuery(Frame, &Info, sizeof(Info)) || !Info.AllocationBase)
    return false;
  Base = reinterpret_cast<uintptr_t>(Info.AllocationBase);
#elif defined(__APPLE__)
  const auto Thread = pthread_self();
  const auto Size = pthread_get_stacksize_np(Thread);
  if (Size < kDecompilerCallerStackHeadroom)
    return false;
  const auto High =
      reinterpret_cast<uintptr_t>(pthread_get_stackaddr_np(Thread));
  if (High < Size || Cursor >= High)
    return false;
  Base = High - Size;
#elif defined(__linux__)
  // Discovering the initial stack can require reading /proc/self/maps (glibc)
  // or probing mapped pages (musl). Only that thread uses the process limit.
  if (!KnownStack.Bytes && onInitialThread()) {
    struct rlimit Limit;
    if (::getrlimit(RLIMIT_STACK, &Limit) == 0 &&
        Limit.rlim_cur < kDecompilerCallerStackHeadroom)
      return false;
  }
  const StackRange Stack = currentStack();
  // A caller can be running on a different userspace stack.
  if (!Stack.holds(Cursor))
    return false;
  Base = Stack.Low;
#else
  return false;
#endif
  // These supported hosts grow stacks downward. Reserve another full worker
  // stack below the caller's live frames, plus room for scheduler frames.
  return Cursor > Base && Cursor - Base >= kDecompilerCallerStackHeadroom;
}

struct TaskScope {
  bool Previous = InPipelineTask;
  TaskScope() { InPipelineTask = true; }
  ~TaskScope() { InPipelineTask = Previous; }
};

} // namespace

void runTaskWorkers(unsigned Count, void (*Body)(void *), void *Context) {
  if (!Count)
    return;
  const bool ReuseCaller = !InPipelineTask && hasSpareWorkerStack();
  if (Count == 1 && ReuseCaller) {
    // A serial outer loop occupies no pool worker. Its independent inner
    // batches can use the scheduler, which checks their remaining headroom.
    Body(Context);
    return;
  }
  if (InPipelineTask || Count == 1) {
    // A single worker can drain the queue directly on the requested stack.
    // Nested work needs a fresh stack even when the outer callback has one.
    const auto Caller = std::this_thread::get_id();
    auto Run = [&] {
      if (std::this_thread::get_id() == Caller || !hasWorkerStack())
        throw std::runtime_error(
            "cannot allocate a fresh pipeline worker stack");
      TaskScope Scope;
      Body(Context);
    };
    runWithLargeStackThreads(1, Run);
    return;
  }
  // Keep workers available between synchronous pipeline phases.
  static SchedulerLifetime Lifetime;
  auto Coordinate = [&] {
    if (!hasWorkerStack())
      throw std::runtime_error("cannot allocate a large pipeline worker stack");
    const unsigned Limit =
        std::min<unsigned>(Count, std::numeric_limits<int>::max());
    std::vector<std::exception_ptr> Failures(Limit);
    oneapi::tbb::task_arena Arena(static_cast<int>(Limit));
    Arena.execute([&] {
      oneapi::tbb::task_group_context Isolation(
          oneapi::tbb::task_group_context::isolated);
      oneapi::tbb::task_group Tasks(Isolation);
      std::exception_ptr SubmissionFailure;
      for (unsigned I = 0; I < Limit; ++I) {
        try {
          Tasks.run([&, I] {
            try {
              auto Invoke = [&] {
                if (!hasWorkerStack())
                  throw std::runtime_error(
                      "cannot allocate a large pipeline worker stack");
                TaskScope Scope;
                Body(Context);
              };
              if (hasWorkerStack())
                Invoke();
              else
                // A host may have created smaller TBB workers before us.
                // Invoke checks again if native creation falls back inline.
                runWithLargeStackThreads(1, Invoke);
            } catch (...) {
              Failures[I] = std::current_exception();
            }
          });
        } catch (...) {
          SubmissionFailure = std::current_exception();
          break;
        }
      }
      Tasks.wait();
      if (SubmissionFailure)
        std::rethrow_exception(SubmissionFailure);
    });
    for (const auto &Failure : Failures)
      if (Failure)
        std::rethrow_exception(Failure);
  };
  // The CLI already has a 128 MiB stack. Reuse that headroom; small SDK
  // callers still receive a fresh coordinator because wait() executes tasks.
  if (ReuseCaller)
    Coordinate();
  else
    runWithLargeStackThreads(1, Coordinate);
}
} // namespace neverd
#else
void neverd::runTaskWorkers(unsigned Count, void (*Body)(void *),
                            void *Context) {
  auto Worker = [&] { Body(Context); };
  runWithLargeStackThreads(Count, Worker);
}
#endif

void neverd::runWithPipelineStack(void (*Body)(void *), void *Context) {
#if NEVERD_USE_TBB && defined(NEVERD_SWITCHES_STACKS)
  // The initial thread's native stack can grow or change limits. Asking
  // glibc for its current bounds can scan the process mappings at every
  // batch. Give the whole request one known range instead. A nested
  // request already on that stack still checks its remaining headroom.
  if (!InPipelineTask &&
      ((!KnownStack.Bytes && onInitialThread()) || !hasSpareWorkerStack())) {
    static PipelineStackSlot Slot;
    if (runGuarded(kDecompilerMainStackSize, Body, Context, &Slot))
      return;
  }
#endif
  Body(Context);
}

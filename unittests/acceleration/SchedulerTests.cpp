//===- SchedulerTests.cpp - Synchronous scheduling contracts
//---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Verifies task bounds, nested queues, exception identity and large stacks.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/support/Parallel.h"
#include "neverd/support/StackSizeMain.h"

#include <array>
#include <atomic>
#include <chrono>
#include <memory>
#include <thread>

#if NEVERD_USE_TBB
#include "oneapi/tbb/global_control.h"
#include "oneapi/tbb/task_arena.h"
#include "oneapi/tbb/task_group.h"
#endif

namespace {
struct Failure {
  unsigned Value;
};

void checkBatch(unsigned Limit) {
  std::array<std::atomic<unsigned>, 257> Visits{};
  std::atomic<unsigned> Next{0}, Active{0}, Peak{0};
  auto Work = [&] {
    const unsigned Now = Active.fetch_add(1) + 1;
    unsigned Old = Peak.load();
    while (Now > Old && !Peak.compare_exchange_weak(Old, Now)) {
    }
    std::this_thread::sleep_for(std::chrono::microseconds(100));
    for (unsigned I; (I = Next.fetch_add(1)) < Visits.size();) {
      Visits[I].fetch_add(1);
    }
    Active.fetch_sub(1);
  };
  neverd::runPipelineWorkers(Limit, Work);
  EXPECT_EQ(Active.load(), 0u);
  EXPECT_LE(Peak.load(), Limit);
  for (const auto &Count : Visits)
    EXPECT_EQ(Count.load(), 1u);
}

#ifdef _MSC_VER
__declspec(noinline)
#else
__attribute__((noinline))
#endif
unsigned touchLargeStack() {
  volatile uint8_t Bytes[5 * 1024 * 1024];
  unsigned Sum = 0;
  for (size_t I = 0; I < sizeof(Bytes); I += 4096)
    Bytes[I] = static_cast<uint8_t>(I / 4096);
  for (size_t I = 0; I < sizeof(Bytes); I += 4096)
    Sum += Bytes[I];
  return Sum;
}

#ifdef _MSC_VER
__declspec(noinline)
#else
__attribute__((noinline))
#endif
unsigned nestedLargeStack() {
  volatile uint8_t Bytes[5 * 1024 * 1024];
  for (size_t I = 0; I < sizeof(Bytes); I += 4096)
    Bytes[I] = static_cast<uint8_t>(I / 4096);
  auto Inner = [] { EXPECT_EQ(touchLargeStack(), 163200u); };
  neverd::runPipelineWorkers(2, Inner);
  unsigned Sum = 0;
  for (size_t I = 0; I < sizeof(Bytes); I += 4096)
    Sum += Bytes[I];
  return Sum;
}
} // namespace

#if NEVERD_USE_TBB
// Keep this first in this translation unit: the complete inventory starts a
// foreign arena before NeverD's first scheduler call, as an SDK host can do.
TEST(TaskScheduler, ForeignWorkersBeforeFirstBatch) {
  oneapi::tbb::global_control Stack(
      oneapi::tbb::global_control::thread_stack_size, 512 * 1024);
  oneapi::tbb::task_scheduler_handle Retain{oneapi::tbb::attach{}};
  oneapi::tbb::task_arena Arena(4);
  std::atomic<unsigned> Completed{0};
  Arena.execute([&] {
    oneapi::tbb::task_group Warm;
    for (unsigned I = 0; I < 4; ++I)
      Warm.run([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        auto Work = [&] {
          EXPECT_EQ(touchLargeStack(), 163200u);
          Completed.fetch_add(1);
        };
        neverd::runPipelineWorkers(4, Work);
      });
    Warm.wait();
  });
  EXPECT_EQ(Completed.load(), 16u);
}
#endif

TEST(TaskScheduler, CapsAndCompletesRepeatedAndConcurrentBatches) {
  for (unsigned Limit : {1u, 2u, 4u})
    for (unsigned I = 0; I < 8; ++I)
      checkBatch(Limit);
  std::thread A([] { checkBatch(2); });
  std::thread B([] { checkBatch(3); });
  A.join();
  B.join();
}

TEST(TaskScheduler, NestedQueuesFinish) {
  std::atomic<unsigned> Next{0}, Visited{0};
  auto Outer = [&] {
    for (unsigned I; (I = Next.fetch_add(1)) < 64;) {
      std::atomic<unsigned> InnerNext{0};
      auto Inner = [&] {
        for (unsigned J; (J = InnerNext.fetch_add(1)) < 64;)
          Visited.fetch_add(1);
      };
      neverd::runPipelineWorkers(3, Inner);
    }
  };
  neverd::runPipelineWorkers(4, Outer);
  EXPECT_EQ(Visited.load(), 4096u);
}

TEST(TaskScheduler, CompletesEveryWrapperBeforeRethrowingOriginal) {
  std::atomic<unsigned> Completed{0};
  auto Work = [&] {
    const auto I = Completed.fetch_add(1);
    throw Failure{I + 37};
  };
  try {
    neverd::runPipelineWorkers(4, Work);
    FAIL() << "exception was lost";
  } catch (const Failure &F) {
    EXPECT_GE(F.Value, 37u);
    EXPECT_LT(F.Value, 41u);
  }
  EXPECT_EQ(Completed.load(), 4u);
  checkBatch(4);
}

TEST(TaskScheduler, ARequestReturnsItsMoveOnlyResultOnce) {
  unsigned Calls = 0;
  auto Value = neverd::runWithPipelineStack(
      [&] { return std::make_unique<unsigned>(++Calls); });
  ASSERT_NE(Value, nullptr);
  EXPECT_EQ(*Value, 1u);
  EXPECT_EQ(Calls, 1u);
}

TEST(TaskScheduler, ARequestRunsOnceAndHandsBackItsFailure) {
  struct Request {
    std::thread::id Caller;
    unsigned Starts = 0;
    unsigned Completed = 0;
    bool CanLend = false;
  };
  auto Body = [](void *Context) {
    auto &R = *static_cast<Request *>(Context);
    ++R.Starts;
    EXPECT_EQ(std::this_thread::get_id(), R.Caller);
    auto Phase = [&] {
      if (R.CanLend)
        EXPECT_EQ(std::this_thread::get_id(), R.Caller);
      EXPECT_EQ(touchLargeStack(), 163200u);
      ++R.Completed;
    };
    neverd::runPipelineWorkers(1, Phase);
    neverd::runPipelineWorkers(1, Phase);
    throw Failure{43};
  };
  auto Caller = [&] {
    Request R{std::this_thread::get_id()};
#if NEVERD_USE_TBB
    // The native stack here is smaller than the headroom a batch needs.
    R.CanLend = neverd::runOnNewStack(
        neverd::kDecompilerMainStackSize, [](void *) {}, nullptr);
#endif
    try {
      neverd::runWithPipelineStack(Body, &R);
      FAIL() << "the request lost its exception";
    } catch (const Failure &F) {
      EXPECT_EQ(F.Value, 43u);
    }
    EXPECT_EQ(R.Starts, 1u);
    EXPECT_EQ(R.Completed, 2u);
    if (R.CanLend) {
      auto Later = [&] { EXPECT_NE(std::this_thread::get_id(), R.Caller); };
      neverd::runPipelineWorkers(1, Later);
    }
  };
  neverd::runWithLargeStackThreads(1, Caller);
}

TEST(TaskScheduler, OverlappingRequestsKeepTheirStacksAndExceptionsSeparate) {
  auto Caller = [] {
    const auto Owner = std::this_thread::get_id();
    for (unsigned Round : {1u, 2u}) {
      auto Request = [&] {
        volatile unsigned Saved = Round;
        auto Other = [&] {
          const auto Thread = std::this_thread::get_id();
          neverd::runWithPipelineStack([&]() -> unsigned {
            volatile unsigned Local = Round + 1;
            EXPECT_NE(&Local, &Saved);
            EXPECT_EQ(Thread, std::this_thread::get_id());
            throw Failure{Local};
          });
        };
        try {
          neverd::runWithLargeStackThreads(1, Other);
          ADD_FAILURE() << "the inner request lost its exception";
        } catch (const Failure &F) {
          EXPECT_EQ(F.Value, Round + 1);
        }
        EXPECT_EQ(Owner, std::this_thread::get_id());
        return Saved;
      };
      EXPECT_EQ(neverd::runWithPipelineStack(Request), Round);
    }
  };
  neverd::runWithLargeStackThreads(1, Caller);
}

TEST(TaskScheduler, SmallCallerUsesLargeWorkerStacks) {
  std::atomic<unsigned> Completed{0};
  auto Caller = [&] {
    auto Work = [&] {
      EXPECT_EQ(touchLargeStack(), 163200u);
      Completed.fetch_add(1);
    };
    neverd::runPipelineWorkers(4, Work);
  };
  // std::thread has only a 512 KiB stack on macOS.
  std::thread Small(Caller);
  Small.join();
  EXPECT_EQ(Completed.load(), 4u);
}

TEST(TaskScheduler, SmallAndSerialBatchesRetainTheWorkerStackContract) {
  std::array<unsigned, 3> Completed{};
  std::thread Caller([&] {
    auto Work = [&](auto Claim, size_t Total) {
      for (size_t Index; (Index = Claim()) < Total;) {
        EXPECT_EQ(touchLargeStack(), 163200u);
        ++Completed[Index];
      }
    };
    neverd::parallelForEach(Completed.size(), Work);
    neverd::parallelForEachWeighted({5, 15, 1}, Work);
    // A caller may force serial work even above the batching threshold.
    neverd::parallelForEachWeighted({5, 15, 1}, Work, 1, 1);
  });
  Caller.join();
  EXPECT_EQ(Completed, (std::array<unsigned, 3>{3, 3, 3}));
}

TEST(TaskScheduler, LargeSingleWorkerLoopsRetainStackAndFailureContract) {
  const unsigned Previous = neverd::workerThreadOverride().load();
  struct RestoreWorkerCount {
    unsigned Previous;
    ~RestoreWorkerCount() { neverd::setWorkerThreadCount(Previous); }
  } Restore{Previous};
  neverd::setWorkerThreadCount(1);
  constexpr size_t Count = neverd::limits::kMinParallelIRWorkItems * 2;
  std::thread Caller([&] {
    auto Work = [&](auto Claim, size_t Total) {
      EXPECT_EQ(touchLargeStack(), 163200u);
      for (size_t Index = 0; Index < Total; ++Index)
        EXPECT_EQ(Claim(), Index);
      EXPECT_GE(Claim(), Total);
      throw Failure{73};
    };
    try {
      neverd::parallelForEach(Count, Work);
      FAIL() << "single worker exception was lost";
    } catch (const Failure &F) {
      EXPECT_EQ(F.Value, 73u);
    }
    try {
      neverd::parallelForEachWeighted(std::vector<uint64_t>(Count, 1), Work);
      FAIL() << "single weighted worker exception was lost";
    } catch (const Failure &F) {
      EXPECT_EQ(F.Value, 73u);
    }
  });
  Caller.join();
}

TEST(TaskScheduler, NestedCallbacksRetainIndependentLargeFrames) {
  auto Work = [] { EXPECT_EQ(nestedLargeStack(), 163200u); };
  neverd::runPipelineWorkers(2, Work);
}

#if NEVERD_USE_TBB
TEST(TaskScheduler, ARequestInsideAWorkerKeepsNestedBatchesIndependent) {
  auto Caller = [] {
    auto Outer = [] {
      auto Inner = [](void *) {
        const auto Here = std::this_thread::get_id();
        auto Work = [&] {
          EXPECT_NE(std::this_thread::get_id(), Here);
          EXPECT_EQ(nestedLargeStack(), 163200u);
        };
        neverd::runPipelineWorkers(1, Work);
      };
      neverd::runWithPipelineStack(Inner, nullptr);
    };
    neverd::runPipelineWorkers(1, Outer);
  };
  neverd::runWithLargeStackThreads(1, Caller);
}

TEST(TaskScheduler, SerialWorkerOnSmallCallerJoinsAndRethrows) {
  auto Caller = [] {
    const auto CallingThread = std::this_thread::get_id();
    unsigned Completed = 0;
    auto Work = [&] {
      EXPECT_NE(std::this_thread::get_id(), CallingThread);
      EXPECT_EQ(nestedLargeStack(), 163200u);
      ++Completed;
      throw Failure{37};
    };
    try {
      neverd::runPipelineWorkers(1, Work);
      FAIL() << "exception was lost";
    } catch (const Failure &F) {
      EXPECT_EQ(F.Value, 37u);
    }
    EXPECT_EQ(Completed, 1u);
  };
  // An explicitly sized worker has less stack than a caller may lend.
  neverd::runWithLargeStackThreads(1, Caller);
}

TEST(TaskScheduler, LargeCallerReusesAvailableHeadroom) {
  const auto Main = [](int, char *[]) {
    const auto Caller = std::this_thread::get_id();
    bool SameThread = false;
    auto Work = [&] {
      SameThread = std::this_thread::get_id() == Caller;
      EXPECT_EQ(touchLargeStack(), 163200u);
    };
    neverd::runPipelineWorkers(1, Work);
    return SameThread ? 0 : 1;
  };
  EXPECT_EQ(neverd::runWithLargeStack(Main, 0, nullptr), 0);
}

// A program's first thread takes a new stack without giving up its place, and
// the phases it runs there lend that stack as they do a thread's own.
TEST(TaskScheduler, NewStackKeepsTheThreadAndIsLent) {
  struct Seen {
    std::thread::id Thread, Lent;
    unsigned Batches = 0;
  };
  const auto Body = [](void *Context) {
    Seen &S = *static_cast<Seen *>(Context);
    S.Thread = std::this_thread::get_id();
    auto Serial = [&] {
      S.Lent = std::this_thread::get_id();
      EXPECT_EQ(nestedLargeStack(), 163200u);
    };
    neverd::runPipelineWorkers(1, Serial);
    checkBatch(4);
    ++S.Batches;
  };
  const auto Caller = [&] {
    // Twice: the second finds nothing left of the first.
    Seen S;
    for (unsigned Run = 1; Run <= 2; ++Run) {
      if (!neverd::runOnNewStack(neverd::kDecompilerMainStackSize, Body, &S))
        return;
      EXPECT_EQ(S.Batches, Run);
      EXPECT_EQ(S.Thread, std::this_thread::get_id());
      EXPECT_EQ(S.Lent, std::this_thread::get_id());
      // What the thread runs on now has no room for that.
      auto Work = [&] { S.Lent = std::this_thread::get_id(); };
      neverd::runPipelineWorkers(1, Work);
      EXPECT_NE(S.Lent, std::this_thread::get_id());
    }
  };
  // The thread has less stack than a caller may lend.
  neverd::runWithLargeStackThreads(1, Caller);
}

TEST(TaskScheduler, NewStackHandsBackAFailure) {
  bool Ran = false;
  try {
    Ran = neverd::runOnNewStack(
        neverd::kDecompilerMainStackSize,
        [](void *) {
          EXPECT_EQ(touchLargeStack(), 163200u);
          throw Failure{41};
        },
        nullptr);
    EXPECT_FALSE(Ran) << "the failure was lost";
  } catch (const Failure &F) {
    EXPECT_EQ(F.Value, 41u);
  }
}

TEST(TaskScheduler, SerialLargeStackCallerCanDispatchAnInnerBatch) {
  std::atomic<unsigned> Completed{0};
  auto Outer = [&] {
    auto Inner = [&] { ++Completed; };
    neverd::runPipelineWorkers(3, Inner);
  };
  auto Run = [&] { neverd::runPipelineWorkers(1, Outer); };
  neverd::runWithMainStack(Run);
  EXPECT_EQ(Completed.load(), 3u);
}

TEST(TaskScheduler, ForeignSerialLimitStillCompletes) {
  oneapi::tbb::global_control Limit(
      oneapi::tbb::global_control::max_allowed_parallelism, 1);
  checkBatch(4);
}
#endif

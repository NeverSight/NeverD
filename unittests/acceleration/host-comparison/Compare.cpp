// Synchronous scheduler qualification, run in a fresh process for each sample.
#include "neverd/support/Parallel.h"
#include <chrono>
#include <cstdio>
#include <string_view>
#ifndef _WIN32
#include <sys/resource.h>
#endif

static double cpuMicros() {
#ifdef _WIN32
  FILETIME created{}, exited{}, kernel{}, user{};
  if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
    std::abort();
  const auto ticks = [](FILETIME t) {
    return (uint64_t(t.dwHighDateTime) << 32) | t.dwLowDateTime;
  };
  return (ticks(kernel) + ticks(user)) / 10.0;
#else
  struct rusage r{};
  if (getrusage(RUSAGE_SELF, &r))
    std::abort();
  return (r.ru_utime.tv_sec + r.ru_stime.tv_sec) * 1000000.0 +
         r.ru_utime.tv_usec + r.ru_stime.tv_usec;
#endif
}

int main(int argc, char **argv) {
  if (argc != 2) return 2;
  const std::string_view mode(argv[1]);
  const unsigned workers = mode == "parallel" ? 4 : 1;
  const unsigned rounds = mode == "large" ? 4096 : 128;
  using Clock = std::chrono::steady_clock;
  using Micros = std::chrono::duration<double, std::micro>;
  std::atomic<unsigned> visits{};
  auto worker = [&] { visits.fetch_add(1, std::memory_order_relaxed); };
  auto run = [&] {
    const auto start = Clock::now();
    neverd::runPipelineWorkers(workers, worker);
    const auto first = Micros(Clock::now() - start).count();
    const auto cpu = cpuMicros();
    const auto steady = Clock::now();
    for (unsigned i = 0; i < rounds; ++i)
      neverd::runPipelineWorkers(workers, worker);
    const auto wall = Micros(Clock::now() - steady).count();
    std::printf("%.6f %.6f %.6f %u\n", first, wall / rounds,
                (cpuMicros() - cpu) / rounds, visits.load());
  };
  if (mode == "small") neverd::runWithLargeStackThreads(1, run);
  else if (mode == "large" || mode == "parallel") neverd::runWithMainStack(run);
  else if (mode == "main") run();
  else return 3;
  return visits.load() == (rounds + 1) * workers ? 0 : 4;
}

#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int (*weight_fn)(int);

struct Round {
  pthread_barrier_t gate;
  void *provider;
  void *library;
  weight_fn weight;
  int delta;
  int local_calls;
  int total_calls;
  int worker_ok;
};

static int check_thread(const struct Round *round, int value) {
  int *published = dlvsym(round->library, "published", "ARITH_1.0");
  int *counter = dlvsym(round->provider, "other_counter", "STATE_1.0");
  int *fixed = dlvsym(round->provider, "other_fixed", "STATE_1.0");
  if (!published || !counter || !fixed || *published != round->local_calls ||
      *counter != 4 + round->total_calls || *fixed != 6 + round->total_calls)
    return 0;

  const int expected = 3 * value + 12 + round->delta + 2 * round->local_calls +
                       2 * round->total_calls;
  return round->weight(value) == expected &&
         *published == round->local_calls + 1 &&
         *counter == 5 + round->total_calls && *fixed == 7 + round->total_calls;
}

static void *worker(void *arg) {
  struct Round *round = arg;
  pthread_barrier_wait(&round->gate);
  for (;;) {
    pthread_barrier_wait(&round->gate);
    if (!round->library)
      return NULL;
    round->worker_ok = check_thread(round, 8);
    pthread_barrier_wait(&round->gate);
  }
}

static int run_round(struct Round *round, int local_calls, int total_calls) {
  round->local_calls = local_calls;
  round->total_calls = total_calls;
  pthread_barrier_wait(&round->gate);
  int ok = check_thread(round, 7);
  pthread_barrier_wait(&round->gate);
  return ok && round->worker_ok;
}

int main(int argc, char **argv, char **environment) {
  if (argc != 7 || !environment)
    return 90;
  struct Round round = {0};
  pthread_t thread;
  if (pthread_barrier_init(&round.gate, NULL, 2) ||
      pthread_create(&thread, NULL, worker, &round))
    return 91;
  pthread_barrier_wait(&round.gate);

  const int flags =
      (strcmp(argv[4], "now") == 0 ? RTLD_NOW : RTLD_LAZY) | RTLD_LOCAL;
  // Keep the provider resident across both generations. Its two per-thread
  // counters accumulate while the reloaded library's own TLS starts anew.
  round.provider = dlopen(argv[3], flags);
  round.library = dlopen(argv[1], flags);
  if (!round.provider || !round.library)
    return 92;
  round.delta = atoi(argv[5]);
  round.weight = (weight_fn)dlvsym(round.library, "shared_weight", "ARITH_1.0");
  if (!round.weight || !run_round(&round, 0, 0))
    return 93;
  if (rename(argv[2], argv[1]) || !run_round(&round, 1, 1) ||
      !run_round(&round, 2, 2))
    return 94;
  if (dlclose(round.library))
    return 95;

  round.library = dlopen(argv[1], flags);
  if (!round.library)
    return 96;
  round.weight = (weight_fn)dlvsym(round.library, "shared_weight", "ARITH_1.0");
  const int missing_version = strcmp(argv[6], "missing") == 0;
  if (missing_version) {
    if (round.weight || !dlvsym(round.library, "shared_weight", "ARITH_2.0"))
      return 97;
  } else {
    round.delta = atoi(argv[6]);
    if (!round.weight || !run_round(&round, 0, 3) || !run_round(&round, 1, 4))
      return 98;
  }

  void *library = round.library;
  round.library = NULL;
  pthread_barrier_wait(&round.gate);
  if (pthread_join(thread, NULL) || pthread_barrier_destroy(&round.gate) ||
      dlclose(library) || dlclose(round.provider))
    return 99;
  puts(missing_version ? "MIPS reload version unavailable"
                       : "MIPS reloaded TLS");
  return missing_version ? 72 : 0;
}

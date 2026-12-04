#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int (*weight_fn)(int);

struct Generation {
  void *handle;
  weight_fn weight;
  int delta;
};

struct Round {
  pthread_barrier_t gate;
  void *provider;
  const struct Generation *active;
  int local_calls;
  int total_calls;
  int worker_ok;
};

static int check_thread(const struct Round *round, int value) {
  const struct Generation *active = round->active;
  int *published = dlvsym(active->handle, "published", "ARITH_1.0");
  int *counter = dlvsym(round->provider, "other_counter", "STATE_1.0");
  int *fixed = dlvsym(round->provider, "other_fixed", "STATE_1.0");
  if (!published || !counter || !fixed || *published != round->local_calls ||
      *counter != 4 + round->total_calls || *fixed != 6 + round->total_calls)
    return 0;

  const int expected = 3 * value + 12 + active->delta + 2 * round->local_calls +
                       2 * round->total_calls;
  return active->weight(value) == expected &&
         *published == round->local_calls + 1 &&
         *counter == 5 + round->total_calls && *fixed == 7 + round->total_calls;
}

static void *worker(void *arg) {
  struct Round *round = arg;
  pthread_barrier_wait(&round->gate);
  for (;;) {
    pthread_barrier_wait(&round->gate);
    if (!round->active)
      return NULL;
    round->worker_ok = check_thread(round, 8);
    pthread_barrier_wait(&round->gate);
  }
}

// The worker can be entering its next wait when a version check fails.
// Keep the barrier in main's stack frame live until the worker returns.
static int finish_worker(struct Round *round, pthread_t thread, int status) {
  round->active = NULL;
  pthread_barrier_wait(&round->gate);
  if (pthread_join(thread, NULL))
    _Exit(99);
  return pthread_barrier_destroy(&round->gate) == 0 ? status : 99;
}

static int run_round(struct Round *round, const struct Generation *active,
                     int local_calls) {
  round->active = active;
  round->local_calls = local_calls;
  pthread_barrier_wait(&round->gate);
  int ok = check_thread(round, 7);
  pthread_barrier_wait(&round->gate);
  ++round->total_calls;
  return ok && round->worker_ok;
}

struct BornAfterLoad {
  void *provider;
  const struct Generation *versions[2];
  const int *creator_private[2];
  const int *creator_counter;
  const int *creator_fixed;
  int ok;
};

static void *check_new_thread(void *arg) {
  struct BornAfterLoad *probe = arg;
  struct Round state = {.provider = probe->provider};
  const int *counter = dlvsym(state.provider, "other_counter", "STATE_1.0");
  const int *fixed = dlvsym(state.provider, "other_fixed", "STATE_1.0");
  if (!counter || !fixed || counter == probe->creator_counter ||
      fixed == probe->creator_fixed || *counter != 4 || *fixed != 6)
    return NULL;
  const int *local[2] = {NULL, NULL};
  for (int i = 0; i < 2; ++i) {
    const struct Generation *g = probe->versions[i];
    if (!g)
      continue;
    local[i] = dlvsym(g->handle, "published", "ARITH_1.0");
    if (!local[i] || local[i] == probe->creator_private[i] || *local[i] != 0)
      return NULL;
  }
  if (local[0] && local[0] == local[1])
    return NULL;
  for (int round = 0; round < 2; ++round) {
    for (int i = 0; i < 2; ++i) {
      state.active = probe->versions[i];
      if (!state.active)
        continue;
      state.local_calls = round;
      if (!check_thread(&state, 9 + i))
        return NULL;
      ++state.total_calls;
    }
  }
  probe->ok = 1;
  return NULL;
}

static int born_after_load(void *provider, const struct Generation *first,
                           const struct Generation *second) {
  struct BornAfterLoad probe = {.provider = provider,
                                .versions = {first, second}};
  probe.creator_counter = dlvsym(provider, "other_counter", "STATE_1.0");
  probe.creator_fixed = dlvsym(provider, "other_fixed", "STATE_1.0");
  if (!probe.creator_counter || !probe.creator_fixed)
    return 0;
  for (int i = 0; i < 2; ++i)
    if (probe.versions[i]) {
      probe.creator_private[i] =
          dlvsym(probe.versions[i]->handle, "published", "ARITH_1.0");
      if (!probe.creator_private[i])
        return 0;
    }
  pthread_t thread;
  if (pthread_create(&thread, NULL, check_new_thread, &probe))
    return 0;
  if (pthread_join(thread, NULL))
    _Exit(99);
  return probe.ok;
}

static int open_generation(struct Generation *gen, const char *path, int flags,
                           const char *delta) {
  gen->handle = dlopen(path, flags);
  if (!gen->handle)
    return 0;
  gen->weight = (weight_fn)dlvsym(gen->handle, "shared_weight", "ARITH_1.0");
  if (strcmp(delta, "missing") == 0)
    return !gen->weight && dlvsym(gen->handle, "shared_weight", "ARITH_2.0");
  gen->delta = atoi(delta);
  return gen->weight != NULL;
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
  round.provider = dlopen(argv[3], flags);
  struct Generation original = {0}, updated = {0};
  if (!round.provider || !open_generation(&original, argv[1], flags, argv[5]) ||
      !original.weight || !run_round(&round, &original, 0))
    return finish_worker(&round, thread, 92);

  if (!born_after_load(round.provider, &original, NULL))
    return finish_worker(&round, thread, 101);

  // Both files have the same SONAME. Keep both handles live over the rename
  // and alternate calls to distinguish library-local TLS from provider TLS.
  if (!open_generation(&updated, argv[2], flags, argv[6]) ||
      original.handle == updated.handle ||
      (updated.weight && !run_round(&round, &updated, 0)))
    return finish_worker(&round, thread, 93);
  const struct Generation *next = updated.weight ? &updated : NULL;
  if (!born_after_load(round.provider, &original, next))
    return finish_worker(&round, thread, 102);
  if (rename(argv[2], argv[1]) ||
      !born_after_load(round.provider, &original, next) ||
      !run_round(&round, &original, 1) ||
      (updated.weight && !run_round(&round, &updated, 1)) ||
      !run_round(&round, &original, 2))
    return finish_worker(&round, thread, 94);
  if (dlclose(original.handle) || dlclose(updated.handle))
    return finish_worker(&round, thread, 95);

  // The provider stays resident. Both threads see fresh TLS in the reopened
  // library and the provider counter left by the interleaved calls above.
  if (!open_generation(&updated, argv[1], flags, argv[6]))
    return finish_worker(&round, thread, 96);
  if (updated.weight &&
      (!run_round(&round, &updated, 0) || !run_round(&round, &updated, 1)))
    return finish_worker(&round, thread, 98);

  if (!born_after_load(round.provider, updated.weight ? &updated : NULL, NULL))
    return finish_worker(&round, thread, 103);
  const int missing_version = updated.weight == NULL;
  if (finish_worker(&round, thread, 0) || dlclose(updated.handle) ||
      dlclose(round.provider))
    return 99;
  puts(missing_version ? "MIPS reload version unavailable"
                       : "MIPS reloaded TLS");
  return missing_version ? 72 : 0;
}

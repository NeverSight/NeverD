#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

typedef int (*weight_fn)(int);

struct ThreadState {
  pthread_barrier_t barrier;
  weight_fn weight;
  int first;
  int second;
};

static void *use_library(void *arg) {
  struct ThreadState *state = arg;
  // Both participants enter the first barrier before dlopen. The second
  // publishes the versioned function pointer to this existing thread.
  pthread_barrier_wait(&state->barrier);
  pthread_barrier_wait(&state->barrier);
  if (state->weight) {
    state->first = state->weight(7);
    state->second = state->weight(7);
  }
  return NULL;
}

int main(int argc, char **argv, char **environment) {
  if (argc != 3 || !environment)
    return 90;
  struct ThreadState state = {0};
  pthread_t thread;
  if (pthread_barrier_init(&state.barrier, NULL, 2) ||
      pthread_create(&thread, NULL, use_library, &state))
    return 91;

  pthread_barrier_wait(&state.barrier);
  const int mode = strcmp(argv[2], "now") == 0 ? RTLD_NOW : RTLD_LAZY;
  void *handle = dlopen(argv[1], mode | RTLD_LOCAL);
  int missing_version = 0;
  int first = 0, second = 0;
  if (handle) {
    state.weight = (weight_fn)dlvsym(handle, "shared_weight", "ARITH_1.0");
    if (state.weight) {
      first = state.weight(7);
      second = state.weight(7);
    } else {
      missing_version = dlvsym(handle, "shared_weight", "ARITH_2.0") != NULL;
    }
  }
  pthread_barrier_wait(&state.barrier);
  if (pthread_join(thread, NULL) || pthread_barrier_destroy(&state.barrier))
    return 92;
  if (!handle) {
    const char *message = dlerror();
    if (message)
      fputs(message, stderr);
    return 93;
  }
  int result = 94;
  if (state.weight && second == first + 4 && state.first == first &&
      state.second == second && state.weight(7) == first + 8) {
    puts("MIPS late TLS");
    result = first;
  } else if (missing_version) {
    puts("MIPS version unavailable");
    result = 72;
  }
  return dlclose(handle) == 0 ? result : 95;
}

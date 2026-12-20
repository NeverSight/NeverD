/*===- neverd_go.c - Go panic, defer and recover for translated C ---------===*
 *
 * NeverD Decompiler
 *
 *===----------------------------------------------------------------------===*
 *
 * The goroutine state neverd_go.h describes, one per thread: the activations
 * of the functions that defer, newest first, and the panics running, newest
 * first. The rules are the Go runtime's (src/runtime/panic.go), for go1.27.
 *
 *===----------------------------------------------------------------------===*/

#if !defined(_WIN32) && !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE 1
#endif

#include "neverd_go.h"

#if defined(_WIN32)
#include <process.h>
#else
#include <pthread.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Translated C saves its activation's state with _setjmp, which keeps no
   signal mask: the jump back is _longjmp, which restores none. Darwin's
   longjmp would restore a mask _setjmp never saved. On Windows translated C
   calls setjmp, which names the frame longjmp unwinds to, running each
   discarded frame's handlers as an exception would. The activations a
   recovery discards are translated Go, which hold no handler. On Windows
   x64 the saved frame can differ from the frame the unwinder finds for a
   translated function. A zero frame requests a register-only restore there.
   On Windows ARM64 longjmp passes the saved frame to RtlUnwind even when
   it is zero. Keep the target recorded by setjmp. */
#if defined(_WIN32)
#if defined(_M_X64) || defined(__x86_64__)
#define NEVERD_GO_LONGJMP(buffer, value)                                       \
  (((_JUMP_BUFFER *)(void *)(buffer))->Frame = 0, longjmp((buffer), (value)))
#else
#define NEVERD_GO_LONGJMP longjmp
#endif
#else
#define NEVERD_GO_LONGJMP _longjmp
#endif

typedef struct neverd_go_arguments {
  void (*invoke)(uint64_t, uint64_t);
  uint64_t first;
  uint64_t second;
} neverd_go_arguments;

typedef struct neverd_go_defer {
  void *closure;
  neverd_go_arguments arguments;
  struct neverd_go_defer *next;
} neverd_go_defer;

/* Go 1.14 through 1.17 stored each deferred argument separately. A
   translated adapter calls the right function with zero, one or two words
   instead of calling every function through an argumentless pointer. */
typedef struct neverd_go_binding {
  const void *expected;
  void (*invoke)(uint64_t, uint64_t);
  const void *first;
  const void *second;
} neverd_go_binding;

struct neverd_go_frame {
  neverd_go_frame *outer;
  /* How many activations this one and those below it make. */
  unsigned depth;
  jmp_buf resume;
  /* The function's locals, which a recovery resumes with. */
  void *locals;
  volatile uint8_t *open_bits;
  void *const volatile *open_slots;
  /* Where the slots lie apart: bit k's at *open_slot_list[k]. */
  void *const volatile *const *open_slot_list;
  neverd_go_binding *bindings;
  /* Registered deferred calls, newest first. */
  neverd_go_defer *defers;
};

/* An interface value: its type descriptor and its data word. */
typedef struct neverd_go_iface {
  const void *type;
  const void *data;
} neverd_go_iface;

typedef struct neverd_go_panic_rec {
  neverd_go_iface value;
  struct neverd_go_panic_rec *link;
  /* The depth of the newest activation when the panic began: a recovery in
     an activation at that depth or below it ends the panic. */
  unsigned start_depth;
  int recovered;
  int goexit;
  /* The function the running deferred call is, which may claim it. */
  const void *claim;
  int claim_live;
} neverd_go_panic_rec;

/* A free activation record, kept for the next activation of the thread. */
typedef union neverd_go_free_frame {
  neverd_go_frame frame;
  union neverd_go_free_frame *next;
} neverd_go_free_frame;

typedef struct neverd_go_g {
  neverd_go_frame *top;
  neverd_go_panic_rec *panic;
  neverd_go_free_frame *free;
  /* The closure context handed to the next call. */
  void *context;
} neverd_go_g;

#if defined(_MSC_VER) && !defined(__clang__)
#define NEVERD_GO_THREAD_LOCAL __declspec(thread)
#else
#define NEVERD_GO_THREAD_LOCAL _Thread_local
#endif

static NEVERD_GO_THREAD_LOCAL neverd_go_g g;

static _Noreturn void out_of_memory(void) {
  fputs("fatal error: neverd_go: out of memory\n", stderr);
  abort();
}

void neverd_go_set_context(void *context) { g.context = context; }

void *neverd_go_get_context(void) { return g.context; }

static void release(neverd_go_frame *frame) {
  neverd_go_free_frame *slot = (neverd_go_free_frame *)frame;
  free(frame->bindings);
  slot->next = g.free;
  g.free = slot;
}

neverd_go_frame *neverd_go_enter(void *locals, volatile uint8_t *open_bits,
                                 void *const volatile *open_slots) {
  neverd_go_frame *frame;
  if (g.free) {
    frame = &g.free->frame;
    g.free = g.free->next;
  } else {
    neverd_go_free_frame *slot =
        (neverd_go_free_frame *)malloc(sizeof(neverd_go_free_frame));
    if (!slot)
      out_of_memory();
    frame = &slot->frame;
  }
  frame->outer = g.top;
  frame->depth = g.top ? g.top->depth + 1 : 1;
  frame->locals = locals;
  frame->open_bits = open_bits;
  frame->open_slots = open_slots;
  frame->open_slot_list = NULL;
  frame->bindings = NULL;
  frame->defers = NULL;
  g.top = frame;
  return frame;
}

neverd_go_frame *
neverd_go_enter_slots(void *locals, volatile uint8_t *open_bits,
                      void *const volatile *const *open_slots) {
  neverd_go_frame *frame = neverd_go_enter(locals, open_bits, NULL);
  frame->open_slot_list = open_slots;
  return frame;
}

static _Noreturn void invalid_defer(void) {
  fputs("fatal error: neverd_go: invalid deferred call\n", stderr);
  abort();
}

void neverd_go_bind_defer(neverd_go_frame *frame, uint32_t bit,
                          const void *expected,
                          void (*invoke)(uint64_t, uint64_t), const void *first,
                          const void *second) {
  /* Each bit in the runtime's one-byte mask names one slot. */
  enum { Slots = 8 };
  if (!frame || frame != g.top || !frame->open_bits || !frame->open_slot_list ||
      bit >= Slots || !expected || !invoke || (!first && second))
    invalid_defer();
  if (!frame->bindings) {
    frame->bindings =
        (neverd_go_binding *)calloc(Slots, sizeof(*frame->bindings));
    if (!frame->bindings)
      out_of_memory();
  }
  neverd_go_binding *binding = &frame->bindings[bit];
  if (binding->invoke)
    invalid_defer();
  binding->expected = expected;
  binding->invoke = invoke;
  binding->first = first;
  binding->second = second;
}

jmp_buf *neverd_go_resume(neverd_go_frame *frame) { return &frame->resume; }

void neverd_go_leave(neverd_go_frame *frame) {
  if (g.top != frame) {
    fputs("fatal error: neverd_go: an activation ended out of order\n", stderr);
    abort();
  }
  g.top = frame->outer;
  release(frame);
}

void neverd_go_end(neverd_go_frame **frame) { neverd_go_leave(*frame); }

static neverd_go_arguments copy_arguments(void (*invoke)(uint64_t, uint64_t),
                                          const void *first,
                                          const void *second) {
  neverd_go_arguments arguments = {invoke, 0, 0};
  if (first)
    memcpy(&arguments.first, first, sizeof arguments.first);
  if (second)
    memcpy(&arguments.second, second, sizeof arguments.second);
  return arguments;
}

static void register_call(neverd_go_frame *frame, void *closure,
                          neverd_go_arguments arguments) {
  neverd_go_defer *d = (neverd_go_defer *)malloc(sizeof *d);
  if (!d)
    out_of_memory();
  d->closure = closure;
  d->arguments = arguments;
  d->next = frame->defers;
  frame->defers = d;
}

void neverd_go_deferproc(neverd_go_frame *frame, void *closure) {
  const neverd_go_arguments none = {NULL, 0, 0};
  register_call(frame, closure, none);
}

uint64_t neverd_go_deferproc_words(neverd_go_frame *frame, const void *size,
                                   const void *slot, const void *expected,
                                   void (*invoke)(uint64_t, uint64_t),
                                   const void *first, const void *second) {
  if (!frame || frame != g.top || frame->open_bits || !size || !slot ||
      !expected || !invoke || (!first && second))
    invalid_defer();
  uint32_t bytes;
  void *closure;
  memcpy(&bytes, size, sizeof bytes);
  memcpy(&closure, slot, sizeof closure);
  if (closure != expected ||
      bytes != ((first != NULL) + (second != NULL)) * sizeof(uint64_t))
    invalid_defer();
  register_call(frame, closure, copy_arguments(invoke, first, second));
  return 0;
}

/* Takes the frame's newest pending deferred call off it, before it is
   called. Go defers a function's calls either all open-coded or all
   registered. */
static void *next_deferred(neverd_go_frame *frame,
                           neverd_go_arguments *arguments) {
  arguments->invoke = NULL;
  if (frame->open_bits && *frame->open_bits) {
    const unsigned bits = *frame->open_bits;
    unsigned k = 7;
    while (!(bits & (1u << k)))
      --k;
    *frame->open_bits = (uint8_t)(bits & ~(1u << k));
    if (frame->bindings) {
      const neverd_go_binding *bound = &frame->bindings[k];
      if (!bound->invoke || !frame->open_slot_list[k] ||
          *frame->open_slot_list[k] != bound->expected)
        invalid_defer();
      *arguments = copy_arguments(bound->invoke, bound->first, bound->second);
      return (void *)bound->expected;
    }
    return frame->open_slot_list ? *frame->open_slot_list[k]
                                 : frame->open_slots[k];
  }
  if (frame->defers) {
    neverd_go_defer *d = frame->defers;
    void *closure = d->closure;
    *arguments = d->arguments;
    frame->defers = d->next;
    free(d);
    return closure;
  }
  return NULL;
}

static void *code_of(void *closure) { return *(void **)closure; }

static void call_closure(void *closure, const neverd_go_arguments *arguments) {
  g.context = closure;
  if (arguments->invoke) {
    arguments->invoke(arguments->first, arguments->second);
    return;
  }
  void (*code)(void) = (void (*)(void))code_of(closure);
  code();
}

void neverd_go_deferreturn(neverd_go_frame *frame) {
  void *closure;
  neverd_go_arguments arguments;
  while ((closure = next_deferred(frame, &arguments)))
    call_closure(closure, &arguments);
}

/* Prints a panic's value as the runtime does for a string, the one kind the
   type descriptor alone tells how to print (internal/abi.Type: Size_,
   PtrBytes, Hash, TFlag, Align_, FieldAlign_, Kind_). */
static void print_value(neverd_go_iface value) {
  enum { KindOffset = 23, KindMask = 0x1f, KindString = 24 };
  if (!value.type) {
    fputs("nil", stderr);
    return;
  }
  if (value.data &&
      (((const uint8_t *)value.type)[KindOffset] & KindMask) == KindString) {
    const char *text = *(const char *const *)value.data;
    const uintptr_t length = ((const uintptr_t *)value.data)[1];
    fwrite(text, 1, length, stderr);
    return;
  }
  fprintf(stderr, "(%p,%p)", value.type, value.data);
}

/* Runs the pending deferred calls from the newest activation down. A call
   that recovers resumes its activation; with none, the panic ends the
   process and Goexit the thread. */
static _Noreturn void unwind(neverd_go_panic_rec *p) {
  while (g.top) {
    neverd_go_frame *frame = g.top;
    void *closure;
    neverd_go_arguments arguments;
    while ((closure = next_deferred(frame, &arguments))) {
      p->claim = code_of(closure);
      p->claim_live = 1;
      call_closure(closure, &arguments);
      p->claim_live = 0;
      if (p->recovered) {
        while (g.panic && g.panic->start_depth >= frame->depth)
          g.panic = g.panic->link;
        g.top = frame;
        NEVERD_GO_LONGJMP(frame->resume, 1);
      }
    }
    /* The panic passes the activation: its function never resumes. */
    g.top = frame->outer;
    release(frame);
  }
  if (p->goexit) {
    g.panic = p->link;
    while (g.free) {
      neverd_go_free_frame *next = g.free->next;
      free(g.free);
      g.free = next;
    }
#if defined(_WIN32)
    _endthreadex(0);
#else
    pthread_exit(NULL);
#endif
  }
  fflush(stdout);
  fputs("panic: ", stderr);
  print_value(p->value);
  fputs("\n", stderr);
  exit(2);
}

/* A panic's record is in the frame of the call that began it: a recovery
   that ends the panic discards that frame too. */
static _Noreturn void begin(neverd_go_panic_rec *p) {
  p->link = g.panic;
  p->start_depth = g.top ? g.top->depth : 0;
  g.panic = p;
  unwind(p);
}

_Noreturn void neverd_go_panic(const void *type, const void *data) {
  /* Since Go 1.21 panic(nil) panics with a *runtime.PanicNilError, a value of
     a type the image defines and the library cannot name, which recover()
     returns as non-nil: rather than recover a nil value, the program ends
     here as a fatal error does. */
  if (!type) {
    static const char nil_panic[] =
        "neverd_go: panic(nil), a *runtime.PanicNilError since Go 1.21, has "
        "no value here";
    neverd_go_throw(nil_panic, sizeof nil_panic - 1);
  }
  neverd_go_panic_legacy(type, data);
}

_Noreturn void neverd_go_panic_legacy(const void *type, const void *data) {
  neverd_go_panic_rec record;
  memset(&record, 0, sizeof record);
  record.value.type = type;
  record.value.data = data;
  begin(&record);
}

_Noreturn void neverd_go_goexit(void) {
  neverd_go_panic_rec record;
  memset(&record, 0, sizeof record);
  record.goexit = 1;
  begin(&record);
}

int neverd_go_claim(const void *self) {
  neverd_go_panic_rec *p = g.panic;
  if (!p || !p->claim_live || p->claim != self)
    return 0;
  p->claim_live = 0;
  return 1;
}

void neverd_go_wrap(const void *self, const void *callee) {
  neverd_go_panic_rec *p = g.panic;
  if (p && p->claim_live && p->claim == self)
    p->claim = callee;
}

const void *neverd_go_recover(int eligible, const void **data) {
  neverd_go_panic_rec *p = g.panic;
  if (!eligible || !p || p->goexit || p->recovered) {
    if (data)
      *data = NULL;
    return NULL;
  }
  p->recovered = 1;
  if (data)
    *data = p->value.data;
  return p->value.type;
}

_Noreturn void neverd_go_throw(const char *message, uintptr_t length) {
  fflush(stdout);
  fputs("fatal error: ", stderr);
  fwrite(message, 1, length, stderr);
  fputs("\n", stderr);
  exit(2);
}

void *neverd_go_malloc(uintptr_t size, const void *type, int zero) {
  (void)type;
  (void)zero;
  void *object = calloc(1, size ? size : 1);
  if (!object)
    out_of_memory();
  return object;
}

void *neverd_go_newobject(const void *type) {
  return neverd_go_malloc(*(const uintptr_t *)type, type, 1);
}

_Noreturn void neverd_go_write_barrier(void) {
  fputs("fatal error: neverd_go: a write barrier in translated code\n", stderr);
  abort();
}

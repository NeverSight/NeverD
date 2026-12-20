//===- GoSupportTests.cpp - Go panic, defer and recover support -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Runs C written as NeverD translates Go functions against the support
/// library's Go routines (resources/c-support/neverd_go.c): deferred calls
/// in Go's order and once each, recovery at a frame's deferreturn path past
/// frames that defer nothing, a panic raised by a deferred call, recover()
/// eligible only in the deferred call itself or past a wrapper, the end of a
/// panic nothing recovers, and Goexit on a thread.
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/backend/GoSupportRoutines.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/raw_ostream.h"

#include <optional>
#include <string>
#include <vector>

namespace {

struct Scratch {
  llvm::SmallString<128> Path;
  Scratch() {
    if (llvm::sys::fs::createUniqueDirectory("neverd-go-support", Path))
      Path.clear();
  }
  ~Scratch() {
    if (!Path.empty())
      (void)llvm::sys::fs::remove_directories(Path);
  }
  std::string file(llvm::StringRef Name) const {
    llvm::SmallString<128> File(Path);
    llvm::sys::path::append(File, Name);
    return File.str().str();
  }
};

bool writeFile(const std::string &Path, llvm::StringRef Text) {
  std::error_code EC;
  llvm::raw_fd_ostream OS(Path, EC);
  if (EC)
    return false;
  OS << Text;
  return true;
}

/// Runs \p Program with \p Args; its exit status, with what it printed in
/// \p Output.
int run(llvm::StringRef Program, const std::vector<std::string> &Args,
        const Scratch &Dir, std::string &Output) {
  const std::string Captured = Dir.file("output.txt");
  (void)llvm::sys::fs::remove(Captured);
  std::vector<llvm::StringRef> Argv{Program};
  for (const std::string &Arg : Args)
    Argv.push_back(Arg);
  std::optional<llvm::StringRef> Redirects[] = {
      std::nullopt, llvm::StringRef(Captured), llvm::StringRef(Captured)};
  std::string Error;
  const int Status = llvm::sys::ExecuteAndWait(Program, Argv, std::nullopt,
                                               Redirects, 120, 0, &Error);
  Output = Error;
  // A Windows program writes its stdout in text mode: lines end in CR LF.
  if (auto Buffer = llvm::MemoryBuffer::getFile(Captured))
    for (const char *At = (*Buffer)->getBufferStart(),
                    *End = (*Buffer)->getBufferEnd();
         At != End; ++At)
      if (*At != '\r' || At + 1 == End || At[1] != '\n')
        Output += *At;
  return Status;
}

/// What the programs share: a string's type descriptor and two strings,
/// closures as Go lays them out, and a frame whose memory a recovery reads.
constexpr const char *Prelude = R"c(
#if !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE 1
#endif
#include "neverd_go.h"

#include <stdint.h>
#include <stdio.h>

/* internal/abi.Type: Size_ first, Kind_ (24, a string) at +23. */
static const uint8_t string_type[48] = {[0] = 16, [23] = 24};
typedef struct go_string {
  const char *text;
  uintptr_t length;
} go_string;
static const go_string boom = {"boom", 4};
static const go_string again = {"again", 5};

/* A closure: its code, then what it captures. Its code reads it on entry
   from the context its caller handed over. */
typedef struct closure {
  void (*code)(void);
  int64_t *result;
  int64_t value;
} closure;
#define SELF ((closure *)neverd_go_get_context())
#define CALL(c, fn)                                                            \
  do {                                                                         \
    neverd_go_set_context(c);                                                  \
    fn();                                                                      \
  } while (0)

/* A frame as translated C keeps it: the open-coded defer byte, the closure
   slots, the named result and the closures, all in memory the activation
   reaches. */
typedef struct frame {
  uint8_t bits;
  void *slots[8];
  int64_t result;
  closure closures[8];
} frame;

#define DEFER(f, k, fn, v)                                                     \
  do {                                                                         \
    (f).closures[k] = (closure){fn, &(f).result, v};                           \
    (f).slots[k] = &(f).closures[k];                                           \
    (f).bits |= (uint8_t)(1u << (k));                                          \
  } while (0)
)c";

constexpr const char *ContractProgram = R"c(
static void recover_minus_one(void) {
  closure *c = SELF;
  const int eligible = neverd_go_claim((const void *)recover_minus_one);
  if (neverd_go_recover(eligible, NULL))
    *c->result = -1;
}

static int64_t recover_in_place(int fail) {
  frame f = {0};
  neverd_go_frame *activation = neverd_go_enter(&f, &f.bits, f.slots);
  if (_setjmp(*neverd_go_resume(activation)))
    goto deferreturn;
  DEFER(f, 0, recover_minus_one, 0);
  if (fail)
    neverd_go_panic(string_type, &boom);
  f.result = 1;
  f.bits = 0;
  CALL(&f.closures[0], recover_minus_one);
  neverd_go_leave(activation);
  return f.result;
deferreturn:
  neverd_go_deferreturn(activation);
  neverd_go_leave(activation);
  return f.result;
}

static void times_three(void) { *SELF->result *= 3; }
static void plus_seven(void) { *SELF->result += 7; }

static int64_t named_result(int64_t seed) {
  frame f = {0};
  neverd_go_frame *activation = neverd_go_enter(&f, &f.bits, f.slots);
  if (_setjmp(*neverd_go_resume(activation)))
    goto deferreturn;
  DEFER(f, 0, times_three, 0);
  DEFER(f, 1, plus_seven, 0);
  f.result = seed;
deferreturn:
  neverd_go_deferreturn(activation);
  neverd_go_leave(activation);
  return f.result;
}

static void append_to(closure *k) { *k->result = *k->result * 10 + k->value; }
static void append_digit(void) { append_to(SELF); }

static int64_t registered_loop(int n) {
  frame f = {0};
  neverd_go_frame *activation = neverd_go_enter(&f, NULL, NULL);
  if (_setjmp(*neverd_go_resume(activation)))
    goto deferreturn;
  for (int k = 0; k < n; ++k) {
    f.closures[k] = (closure){append_digit, &f.result, k};
    neverd_go_deferproc(activation, &f.closures[k]);
  }
deferreturn:
  neverd_go_deferreturn(activation);
  neverd_go_leave(activation);
  return f.result;
}

static int64_t deepest(int fail) {
  if (fail)
    neverd_go_panic(string_type, &boom);
  return 1;
}
static int64_t middle(int fail) { return deepest(fail) + 2; }
static int64_t outer(int fail) { return middle(fail) + 1; }

static void negate_less_100(void) {
  closure *c = SELF;
  const int eligible = neverd_go_claim((const void *)negate_less_100);
  if (neverd_go_recover(eligible, NULL))
    *c->result = -*c->result - 100;
}

static int64_t catch_deep(int fail) {
  frame f = {0};
  neverd_go_frame *activation = neverd_go_enter(&f, &f.bits, f.slots);
  if (_setjmp(*neverd_go_resume(activation)))
    goto deferreturn;
  DEFER(f, 0, negate_less_100, 0);
  f.result = 5;
  f.result = outer(fail);
  f.bits = 0;
  CALL(&f.closures[0], negate_less_100);
  neverd_go_leave(activation);
  return f.result;
deferreturn:
  neverd_go_deferreturn(activation);
  neverd_go_leave(activation);
  return f.result;
}

/* 2 for the second panic's value, 1 for the first's. */
static void which_recovered(void) {
  closure *c = SELF;
  const int eligible = neverd_go_claim((const void *)which_recovered);
  const void *data = NULL;
  neverd_go_recover(eligible, &data);
  *c->result = data == &again ? 2 : data == &boom ? 1 : 0;
}
static void panic_again(void) { neverd_go_panic(string_type, &again); }

static int64_t panic_during_defer(void) {
  frame f = {0};
  neverd_go_frame *activation = neverd_go_enter(&f, &f.bits, f.slots);
  if (_setjmp(*neverd_go_resume(activation)))
    goto deferreturn;
  DEFER(f, 0, which_recovered, 0);
  DEFER(f, 1, panic_again, 0);
  neverd_go_panic(string_type, &boom);
deferreturn:
  neverd_go_deferreturn(activation);
  neverd_go_leave(activation);
  return f.result;
}

static int helper_recovers(void) {
  const int eligible = neverd_go_claim((const void *)helper_recovers);
  return neverd_go_recover(eligible, NULL) != NULL;
}
static void call_helper(void) {
  closure *c = SELF;
  if (helper_recovers())
    *c->result += 1;
}
static void add_ten_if_recovered(void) {
  closure *c = SELF;
  const int eligible = neverd_go_claim((const void *)add_ten_if_recovered);
  if (neverd_go_recover(eligible, NULL))
    *c->result += 10;
}

static int64_t indirect_recover(void) {
  frame f = {0};
  neverd_go_frame *activation = neverd_go_enter(&f, &f.bits, f.slots);
  if (_setjmp(*neverd_go_resume(activation)))
    goto deferreturn;
  DEFER(f, 0, add_ten_if_recovered, 0);
  DEFER(f, 1, call_helper, 0);
  neverd_go_panic(string_type, &boom);
deferreturn:
  neverd_go_deferreturn(activation);
  neverd_go_leave(activation);
  return f.result;
}

static void recover_into(int64_t *p, int64_t tag) {
  const int eligible = neverd_go_claim((const void *)recover_into);
  if (neverd_go_recover(eligible, NULL))
    *p = tag;
}
static void wrapper(void) {
  closure *k = SELF;
  neverd_go_wrap((const void *)wrapper, (const void *)recover_into);
  recover_into(k->result, k->value);
}
/* defer recover(): a wrapper calls recover itself and claims nothing. */
static void wrapper_recovers(void) {
  closure *c = SELF;
  if (neverd_go_recover(0, NULL))
    *c->result += 100;
}

static int64_t via_wrapper(int64_t tag) {
  frame f = {0};
  neverd_go_frame *activation = neverd_go_enter(&f, &f.bits, f.slots);
  if (_setjmp(*neverd_go_resume(activation)))
    goto deferreturn;
  DEFER(f, 0, wrapper, tag);
  neverd_go_panic(string_type, &boom);
deferreturn:
  neverd_go_deferreturn(activation);
  neverd_go_leave(activation);
  return f.result;
}

static int64_t deferred_recover_builtin(void) {
  frame f = {0};
  neverd_go_frame *activation = neverd_go_enter(&f, &f.bits, f.slots);
  if (_setjmp(*neverd_go_resume(activation)))
    goto deferreturn;
  DEFER(f, 0, add_ten_if_recovered, 0);
  DEFER(f, 1, wrapper_recovers, 0);
  neverd_go_panic(string_type, &boom);
deferreturn:
  neverd_go_deferreturn(activation);
  neverd_go_leave(activation);
  return f.result;
}

static void recover_then_append(void) {
  closure *c = SELF;
  const int eligible = neverd_go_claim((const void *)recover_then_append);
  if (neverd_go_recover(eligible, NULL))
    append_to(c);
}

/* The newest deferred call recovers; the older ones still run, from the
   deferreturn path. */
static int64_t defers_after_recovery(void) {
  frame f = {0};
  neverd_go_frame *activation = neverd_go_enter(&f, &f.bits, f.slots);
  if (_setjmp(*neverd_go_resume(activation)))
    goto deferreturn;
  DEFER(f, 0, append_digit, 1);
  DEFER(f, 1, append_digit, 2);
  DEFER(f, 2, recover_then_append, 3);
  neverd_go_panic(string_type, &boom);
deferreturn:
  neverd_go_deferreturn(activation);
  neverd_go_leave(activation);
  return f.result;
}

/* A deferred call that defers and recovers a panic of its own, and returns:
   the first panic goes on to the frame's older deferred call. */
static void mark_and_recover(void) {
  closure *c = SELF;
  const int eligible = neverd_go_claim((const void *)mark_and_recover);
  const void *data = NULL;
  neverd_go_recover(eligible, &data);
  if (data == &again)
    *c->result += 1;
}
static void contained(void) {
  closure *c = SELF;
  frame f = {0};
  neverd_go_frame *activation = neverd_go_enter(&f, &f.bits, f.slots);
  if (_setjmp(*neverd_go_resume(activation)))
    goto deferreturn;
  f.closures[0] = (closure){mark_and_recover, c->result, 0};
  f.slots[0] = &f.closures[0];
  f.bits = 1;
  neverd_go_panic(string_type, &again);
deferreturn:
  neverd_go_deferreturn(activation);
  neverd_go_leave(activation);
}

static int64_t panic_contained_in_defer(void) {
  frame f = {0};
  neverd_go_frame *activation = neverd_go_enter(&f, &f.bits, f.slots);
  if (_setjmp(*neverd_go_resume(activation)))
    goto deferreturn;
  DEFER(f, 0, add_ten_if_recovered, 0);
  DEFER(f, 1, contained, 0);
  neverd_go_panic(string_type, &boom);
deferreturn:
  neverd_go_deferreturn(activation);
  neverd_go_leave(activation);
  return f.result;
}

int main(void) {
  printf("recover_in_place(1) = %lld\n", (long long)recover_in_place(1));
  printf("recover_in_place(0) = %lld\n", (long long)recover_in_place(0));
  printf("named_result(5) = %lld\n", (long long)named_result(5));
  printf("registered_loop(4) = %lld\n", (long long)registered_loop(4));
  printf("catch_deep(1) = %lld\n", (long long)catch_deep(1));
  printf("catch_deep(0) = %lld\n", (long long)catch_deep(0));
  printf("panic_during_defer() = %lld\n", (long long)panic_during_defer());
  printf("indirect_recover() = %lld\n", (long long)indirect_recover());
  printf("via_wrapper(9) = %lld\n", (long long)via_wrapper(9));
  printf("deferred_recover_builtin() = %lld\n",
         (long long)deferred_recover_builtin());
  printf("defers_after_recovery() = %lld\n",
         (long long)defers_after_recovery());
  printf("panic_contained_in_defer() = %lld\n",
         (long long)panic_contained_in_defer());
  {
    int64_t untouched = 0;
    closure c = {add_ten_if_recovered, &untouched, 0};
    CALL(&c, add_ten_if_recovered);
    printf("recover with no panic = %lld\n", (long long)untouched);
  }
  return 0;
}
)c";

constexpr const char *ContractExpected = "recover_in_place(1) = -1\n"
                                         "recover_in_place(0) = 1\n"
                                         "named_result(5) = 36\n"
                                         "registered_loop(4) = 3210\n"
                                         "catch_deep(1) = -105\n"
                                         "catch_deep(0) = 4\n"
                                         "panic_during_defer() = 2\n"
                                         "indirect_recover() = 10\n"
                                         "via_wrapper(9) = 9\n"
                                         "deferred_recover_builtin() = 10\n"
                                         "defers_after_recovery() = 321\n"
                                         "panic_contained_in_defer() = 11\n"
                                         "recover with no panic = 0\n";

/// A function whose open-coded deferred calls keep their closures in slots
/// apart, as Go 1.18 to 1.21 places them: no slot follows another, and the
/// frame lists each bit's (neverd_go_enter_slots).
constexpr const char *SlotsApartProgram = R"c(
static void recover_minus_one(void) {
  closure *c = SELF;
  const int eligible = neverd_go_claim((const void *)recover_minus_one);
  if (neverd_go_recover(eligible, NULL))
    *c->result = -1;
}
static void times_three(void) { *SELF->result *= 3; }
static void plus_seven(void) { *SELF->result += 7; }

typedef struct apart {
  void *slot2;
  int64_t result;
  void *slot0;
  uint8_t bits;
  void *slot1;
  closure closures[3];
} apart;

static int64_t slots_apart(int64_t seed, int fail) {
  apart f = {0};
  void *const volatile *const slots[] = {&f.slot0, &f.slot1, &f.slot2};
  neverd_go_frame *activation = neverd_go_enter_slots(&f, &f.bits, slots);
  if (_setjmp(*neverd_go_resume(activation)))
    goto deferreturn;
  f.closures[0] = (closure){times_three, &f.result, 0};
  f.slot0 = &f.closures[0];
  f.bits |= 1;
  f.closures[1] = (closure){plus_seven, &f.result, 0};
  f.slot1 = &f.closures[1];
  f.bits |= 2;
  f.result = seed;
  if (fail) {
    f.closures[2] = (closure){recover_minus_one, &f.result, 0};
    f.slot2 = &f.closures[2];
    f.bits |= 4;
    neverd_go_panic(string_type, &boom);
  }
deferreturn:
  neverd_go_deferreturn(activation);
  neverd_go_leave(activation);
  return f.result;
}

int main(void) {
  printf("slots_apart(5, 0) = %lld\n", (long long)slots_apart(5, 0));
  printf("slots_apart(5, 1) = %lld\n", (long long)slots_apart(5, 1));
  return 0;
}
)c";

// The bit is cleared first, arguments come from the slots at the point of
// invocation, and the deferred function itself is eligible to recover.
constexpr const char *StackArgumentsProgram = R"c(
static uint64_t value;
static void first(uint64_t scale) { value *= scale; }
static void last(uint64_t a, uint64_t b) {
  int eligible = neverd_go_claim((const void *)last);
  if (neverd_go_recover(eligible, NULL))
    value = a - b;
  else
    value = a + b;
}
static void invoke_first(uint64_t a, uint64_t b) { (void)b; first(a); }
static void invoke_last(uint64_t a, uint64_t b) { last(a, b); }
static void *const closure0 = (void *)first;
static void *const closure1 = (void *)last;
static void saved(int panic) {
  static struct {
    uint8_t bits;
    uint64_t scale, x, y;
    void *slot0, *slot1;
  } f;
  void *const volatile *const slots[] = {&f.slot0, &f.slot1};
  f.bits = 0;
  f.scale = f.x = f.y = 0;
  neverd_go_frame *frame = neverd_go_enter_slots(&f, &f.bits, slots);
  neverd_go_bind_defer(frame, 0, &closure0, invoke_first, &f.scale, NULL);
  neverd_go_bind_defer(frame, 1, &closure1, invoke_last, &f.x, &f.y);
  if (!_setjmp(*neverd_go_resume(frame))) {
    f.slot0 = (void *)&closure0;
    f.scale = 3;
    f.slot1 = (void *)&closure1;
    f.x = 19;
    f.y = 7;
    f.bits = 3;
    if (panic)
      neverd_go_panic_legacy(string_type, &boom);
  }
  neverd_go_deferreturn(frame);
  neverd_go_leave(frame);
  printf("%llu %u\n", (unsigned long long)value, (unsigned)f.bits);
}
int main(void) {
  saved(0);
  saved(1);
  saved(0);
  return 0;
}
)c";

// A registered call must copy its operands now. A loop reuses the outgoing
// slots on each iteration. A panic still claims the actual function, and
// recovery must resume without running the newest call twice.
constexpr const char *RegisteredWordsProgram = R"c(
#include <stdlib.h>
static uint64_t seen;
static void append(uint64_t x, uint64_t y) {
  int claim = neverd_go_claim((const void *)append);
  int recovered = neverd_go_recover(claim, NULL) != NULL;
  seen = seen * 10 + x + y + recovered;
}
static void invoke(uint64_t x, uint64_t y) { append(x, y); }
static void *const target = (void *)append;
static void check_short_calls(void) {
  neverd_go_frame *frame = neverd_go_enter(NULL, NULL, NULL);
  void *slot = (void *)&target;
  uint32_t size = 0;
  neverd_go_deferproc_words(frame, &size, &slot, &target, invoke, NULL, NULL);
  size = 8;
  uint64_t x = 5;
  neverd_go_deferproc_words(frame, &size, &slot, &target, invoke, &x, NULL);
  x = 1;
  neverd_go_deferreturn(frame);
  neverd_go_leave(frame);
  if (seen != 50)
    abort();
}
static void run(int panic) {
  seen = 0;
  neverd_go_frame *frame = neverd_go_enter(NULL, NULL, NULL);
  if (!_setjmp(*neverd_go_resume(frame))) {
    void *slot = (void *)&target;
    for (uint64_t i = 1; i <= 3; ++i) {
      uint32_t size = 16;
      uint64_t y = 4;
      if (neverd_go_deferproc_words(frame, &size, &slot, &target, invoke,
                                     &i, &y))
        abort();
      y = 0;
    }
    slot = NULL;
    if (panic)
      neverd_go_panic_legacy(string_type, &boom);
  }
  neverd_go_deferreturn(frame);
  neverd_go_leave(frame);
  printf("%llu\n", (unsigned long long)seen);
}
int main(void) {
  check_short_calls();
  run(0);
  run(1);
  run(0);
  return 0;
}
)c";

constexpr const char *InvalidRegistrationProgram = R"c(
#include <signal.h>
#include <stdlib.h>
static void rejected(int sig) { (void)sig; _Exit(26); }
static void unexpected(uint64_t a, uint64_t b) { (void)a; (void)b; _Exit(27); }
int main(void) {
  if (signal(SIGABRT, rejected) == SIG_ERR) return 1;
  void *closure = (void *)unexpected;
  void *slot = which == 0 ? (void *)(uintptr_t)1 : (void *)&closure;
  uint32_t size = which == 1 ? 3 : 8;
  uint64_t value = 7;
  neverd_go_frame *frame = neverd_go_enter(NULL, NULL, NULL);
  neverd_go_deferproc_words(frame, &size, &slot, &closure, unexpected,
                             which == 2 ? NULL : &value,
                             which == 2 ? &value : NULL);
  neverd_go_deferreturn(frame);
  return 2;
}
)c";

constexpr const char *InvalidStackDeferProgram = R"c(
#include <signal.h>
#include <stdlib.h>
static void rejected(int sig) { (void)sig; _Exit(26); }
static void unexpected(uint64_t a, uint64_t b) { (void)a; (void)b; _Exit(27); }
int main(void) {
  if (signal(SIGABRT, rejected) == SIG_ERR) return 1;
  uint8_t bits = 1;
  void *closure = (void *)unexpected;
  void *slot = &closure;
  void *const volatile *const slots[] = {&slot};
  neverd_go_frame *frame = neverd_go_enter_slots(0, &bits, slots);
  neverd_go_bind_defer(frame, 0, &closure, unexpected, NULL, NULL);
  if (which == 0) {
    slot = (void *)(uintptr_t)1; /* compare the closure before reading it */
  } else if (which == 1) {
    bits = 128; /* no binding or slot for bit seven */
  } else {
    neverd_go_bind_defer(frame, 0, &closure, unexpected, NULL, NULL);
  }
  neverd_go_deferreturn(frame);
  return 2;
}
)c";

constexpr const char *FatalProgram = R"c(
int main(void) {
  puts("before");
  neverd_go_panic(string_type, &boom);
}
)c";

constexpr const char *NilPanicProgram = R"c(
int main(void) {
  puts("before");
  neverd_go_panic(NULL, NULL);
}
)c";

constexpr const char *LegacyNilPanicProgram = R"c(
static void recover_nil(void) {
  const void *data = &boom;
  const int eligible = neverd_go_claim((const void *)recover_nil);
  const void *type = neverd_go_recover(eligible, &data);
  printf("recover: %s\n", eligible && !type && !data ? "nil" : "unexpected");
}

static void older(void) { puts("older defer"); }

int main(void) {
  frame f = {0};
  neverd_go_frame *activation = neverd_go_enter(&f, &f.bits, f.slots);
  if (!_setjmp(*neverd_go_resume(activation))) {
    DEFER(f, 0, older, 0);
    DEFER(f, 1, recover_nil, 0);
    neverd_go_panic_legacy(NULL, NULL);
  }
  neverd_go_deferreturn(activation);
  neverd_go_leave(activation);
  puts("resumed");
  neverd_go_panic_legacy(NULL, NULL);
}
)c";

constexpr const char *GoexitProgram = R"c(
static void report(void) {
  const int eligible = neverd_go_claim((const void *)report);
  printf("deferred, recover %s\n",
         neverd_go_recover(eligible, NULL) ? "stopped it" : "is nil");
}

static void goroutine(void) {
  frame f = {0};
  neverd_go_frame *activation = neverd_go_enter(&f, &f.bits, f.slots);
  if (_setjmp(*neverd_go_resume(activation)))
    goto deferreturn;
  DEFER(f, 0, report, 0);
  neverd_go_goexit();
deferreturn:
  neverd_go_deferreturn(activation);
  neverd_go_leave(activation);
}

#if defined(_WIN32)
#include <process.h>
#include <windows.h>
static unsigned __stdcall start(void *argument) {
  (void)argument;
  goroutine();
  return 0;
}
int main(void) {
  HANDLE thread = (HANDLE)_beginthreadex(NULL, 0, start, NULL, 0, NULL);
  if (!thread)
    return 3;
  WaitForSingleObject(thread, INFINITE);
  CloseHandle(thread);
  puts("joined");
  return 0;
}
#else
#include <pthread.h>
static void *start(void *argument) {
  (void)argument;
  goroutine();
  return NULL;
}
int main(void) {
  pthread_t thread;
  if (pthread_create(&thread, NULL, start, NULL) != 0)
    return 3;
  pthread_join(thread, NULL);
  puts("joined");
  return 0;
}
#endif
)c";

/// Builds \p Program with the prelude and the support library at \p Level
/// and runs it: its exit status, with what it printed in \p Output.
int buildAndRun(const Scratch &Dir, const char *Program, const char *Level,
                std::string &Output) {
  const std::string Clang = NEVERD_TEST_CLANG;
  const std::string Source = Dir.file("program.c");
  if (!writeFile(Source, std::string(Prelude) + Program))
    return -1;
#if defined(_WIN32)
  const std::string Executable = Dir.file("program.exe");
#else
  const std::string Executable = Dir.file("program");
#endif
  std::vector<std::string> Arguments = {
      "-std=c11", Level,
      "-I",       NEVERD_C_SUPPORT_DIR,
      Source,     std::string(NEVERD_C_SUPPORT_DIR) + "/neverd_go.c"};
#if !defined(_WIN32)
  Arguments.push_back("-pthread");
#endif
  Arguments.insert(Arguments.end(), {"-o", Executable});
  const int Built = run(Clang, Arguments, Dir, Output);
  if (Built != 0) {
    ADD_FAILURE() << Output;
    return -1;
  }
  return run(Executable, {}, Dir, Output);
}

/// Whether this host builds and runs the programs: a clang.
bool runsHere(std::string &Why) {
  const std::string Clang = NEVERD_TEST_CLANG;
  if (Clang.empty() || !llvm::sys::fs::can_execute(Clang)) {
    Why = "no host clang";
    return false;
  }
  return true;
}

TEST(GoSupport, DeferredCallsRecoverAsTheRuntimeDoes) {
  std::string Why;
  if (!runsHere(Why))
    GTEST_SKIP() << Why;
  Scratch Dir;
  ASSERT_FALSE(Dir.Path.empty());
  for (const char *Level : {"-O0", "-O2"}) {
    SCOPED_TRACE(Level);
    std::string Output;
    EXPECT_EQ(buildAndRun(Dir, ContractProgram, Level, Output), 0) << Output;
    EXPECT_EQ(Output, ContractExpected);
  }
}

TEST(GoSupport, OpenCodedSlotsApartRunAsTheirBitsSay) {
  // The newest bit first, each once: recover() ends the panic in bit 2's
  // call, and bits 1 and 0 add seven and treble, as without it.
  std::string Why;
  if (!runsHere(Why))
    GTEST_SKIP() << Why;
  Scratch Dir;
  ASSERT_FALSE(Dir.Path.empty());
  for (const char *Level : {"-O0", "-O2"}) {
    SCOPED_TRACE(Level);
    std::string Output;
    EXPECT_EQ(buildAndRun(Dir, SlotsApartProgram, Level, Output), 0) << Output;
    EXPECT_EQ(Output, "slots_apart(5, 0) = 36\nslots_apart(5, 1) = 18\n");
  }
}

TEST(GoSupport, StackArgumentsSurviveRecoveryAndActivationReuse) {
  std::string Why;
  if (!runsHere(Why))
    GTEST_SKIP() << Why;
  Scratch Dir;
  ASSERT_FALSE(Dir.Path.empty());
  for (const char *Level : {"-O0", "-O2"}) {
    SCOPED_TRACE(Level);
    std::string Output;
    EXPECT_EQ(buildAndRun(Dir, StackArgumentsProgram, Level, Output), 0)
        << Output;
    EXPECT_EQ(Output, "78 0\n36 0\n78 0\n");
  }
}

TEST(GoSupport, AStackDeferRequiresOneMatchingBindingBeforeDispatch) {
  std::string Why;
  if (!runsHere(Why))
    GTEST_SKIP() << Why;
  Scratch Dir;
  ASSERT_FALSE(Dir.Path.empty());
  for (unsigned I = 0; I < 3; ++I) {
    SCOPED_TRACE(I);
    std::string Output;
    const std::string Program =
        "static const int which = " + std::to_string(I) + ";\n" +
        InvalidStackDeferProgram;
    EXPECT_EQ(buildAndRun(Dir, Program.c_str(), "-O2", Output), 26) << Output;
    EXPECT_NE(Output.find("invalid deferred call"), std::string::npos);
  }
}

TEST(GoSupport, RegisteredCallsCaptureArgumentsOnEachIteration) {
  std::string Why;
  if (!runsHere(Why))
    GTEST_SKIP() << Why;
  Scratch Dir;
  ASSERT_FALSE(Dir.Path.empty());
  for (const char *Level : {"-O0", "-O2"}) {
    SCOPED_TRACE(Level);
    std::string Output;
    EXPECT_EQ(buildAndRun(Dir, RegisteredWordsProgram, Level, Output), 0)
        << Output;
    EXPECT_EQ(Output, "765\n865\n765\n");
  }
}

TEST(GoSupport, RegistrationRejectsMismatchedClosuresAndSizes) {
  std::string Why;
  if (!runsHere(Why))
    GTEST_SKIP() << Why;
  Scratch Dir;
  ASSERT_FALSE(Dir.Path.empty());
  for (unsigned I = 0; I < 3; ++I) {
    SCOPED_TRACE(I);
    std::string Output;
    const std::string Program =
        "static const int which = " + std::to_string(I) + ";\n" +
        InvalidRegistrationProgram;
    EXPECT_EQ(buildAndRun(Dir, Program.c_str(), "-O2", Output), 26) << Output;
    EXPECT_NE(Output.find("invalid deferred call"), std::string::npos);
  }
}

TEST(GoSupport, APanicNothingRecoversEndsTheProcessWithStatusTwo) {
  std::string Why;
  if (!runsHere(Why))
    GTEST_SKIP() << Why;
  Scratch Dir;
  ASSERT_FALSE(Dir.Path.empty());
  std::string Output;
  EXPECT_EQ(buildAndRun(Dir, FatalProgram, "-O2", Output), 2) << Output;
  EXPECT_EQ(Output, "before\npanic: boom\n");
}

TEST(GoSupport, LegacyNilPanicResumesWithANilInterface) {
  std::string Why;
  if (!runsHere(Why))
    GTEST_SKIP() << Why;
  Scratch Dir;
  ASSERT_FALSE(Dir.Path.empty());
  for (const char *Level : {"-O0", "-O2"}) {
    SCOPED_TRACE(Level);
    std::string Output;
    EXPECT_EQ(buildAndRun(Dir, LegacyNilPanicProgram, Level, Output), 2)
        << Output;
    EXPECT_EQ(Output, "recover: nil\nolder defer\nresumed\npanic: nil\n");
  }
}

TEST(GoSupport, APanicOfNilEndsTheProcessAsAFatalError) {
  // Go 1.21 made panic(nil) a *runtime.PanicNilError, which recover() returns
  // as non-nil and the library cannot name: the program ends, rather than
  // recover a nil value.
  std::string Why;
  if (!runsHere(Why))
    GTEST_SKIP() << Why;
  Scratch Dir;
  ASSERT_FALSE(Dir.Path.empty());
  std::string Output;
  EXPECT_EQ(buildAndRun(Dir, NilPanicProgram, "-O2", Output), 2) << Output;
  EXPECT_EQ(Output,
            "before\nfatal error: neverd_go: panic(nil), a "
            "*runtime.PanicNilError since Go 1.21, has no value here\n");
}

/// The runtime entries translated C calls the routines for, as each release
/// spells them: Go 1.21's buffered barriers and Go 1.17 to 1.20's x86-64
/// register variants of the storing one are write barriers, which no C
/// reaches, as code calls them only while the barrier is enabled.
TEST(GoSupport, TheRuntimeEntriesAreNamedAsEachReleaseSpellsThem) {
  using neverd::GoSupportCall;
  using neverd::goSupportCallFor;
  EXPECT_EQ(goSupportCallFor("runtime.gopanic"), GoSupportCall::Panic);
  EXPECT_EQ(goSupportCallFor("runtime.gorecover"), GoSupportCall::Recover);
  constexpr auto Convert = GoSupportCall::DeferConvert;
  EXPECT_EQ(goSupportCallFor("runtime.deferconvert"), Convert);
  EXPECT_FALSE(goSupportCallFor("runtime.deferconvert.abi0"));
  EXPECT_FALSE(goSupportCallFor("runtime.deferrangefunc"));
  EXPECT_FALSE(goSupportCallFor("runtime.deferprocat"));
  EXPECT_TRUE(neverd::goKeepsRuntimeCall(Convert, false));
  EXPECT_FALSE(neverd::goKeepsRuntimeCall(Convert, true));
  EXPECT_FALSE(neverd::goSupportCallPasses(Convert, 0));
  EXPECT_TRUE(neverd::goSupportCallPasses(Convert, 1));
  EXPECT_FALSE(neverd::goSupportCallPasses(Convert, 2));
  EXPECT_FALSE(neverd::goSupportCallPasses(Convert, 1, true));
  EXPECT_FALSE(neverd::goSupportCallTakesFrame(Convert));
  EXPECT_FALSE(neverd::goSupportCallEnds(Convert));
  for (const char *Barrier :
       {"runtime.gcWriteBarrier", "runtime.gcWriteBarrier2",
        "runtime.gcWriteBarrierCX", "runtime.gcWriteBarrierDX",
        "runtime.gcWriteBarrierBX", "runtime.gcWriteBarrierBP",
        "runtime.gcWriteBarrierSI", "runtime.gcWriteBarrierR8",
        "runtime.gcWriteBarrierR9"})
    EXPECT_EQ(goSupportCallFor(Barrier), GoSupportCall::WriteBarrier)
        << Barrier;
  for (const char *Other :
       {"runtime.gcWriteBarrierAX", "runtime.gcWriteBarrierX",
        "runtime.gcWriteBarrierR10", "main.gopanic"})
    EXPECT_EQ(goSupportCallFor(Other), std::nullopt) << Other;
  // runtime.gorecover takes its caller's argument pointer before Go 1.26.
  EXPECT_TRUE(neverd::goSupportCallPasses(GoSupportCall::Recover, 0));
  EXPECT_TRUE(neverd::goSupportCallPasses(GoSupportCall::Recover, 1));
  EXPECT_FALSE(neverd::goSupportCallPasses(GoSupportCall::Recover, 2));
  EXPECT_FALSE(neverd::goSupportCallPasses(GoSupportCall::Recover, 0, true));
  EXPECT_TRUE(neverd::goSupportCallPasses(GoSupportCall::Recover, 1, true));
  EXPECT_FALSE(neverd::goSupportCallPasses(GoSupportCall::Recover, 3, true));
  EXPECT_FALSE(neverd::goSupportCallPasses(GoSupportCall::DeferProc, 1, true));
  EXPECT_TRUE(neverd::goSupportCallPasses(GoSupportCall::DeferProc, 2, true));
  EXPECT_TRUE(
      neverd::goSupportCallPasses(GoSupportCall::DeferProc, 2, true, 2));
  EXPECT_TRUE(
      neverd::goSupportCallPasses(GoSupportCall::DeferProc, 4, true, 2));
  EXPECT_FALSE(
      neverd::goSupportCallPasses(GoSupportCall::DeferProc, 3, true, 2));
  EXPECT_FALSE(
      neverd::goSupportCallPasses(GoSupportCall::DeferProc, 5, true, 2));
  EXPECT_TRUE(
      neverd::goSupportCallPasses(GoSupportCall::DeferProcStack, 1, true));
  EXPECT_FALSE(
      neverd::goSupportCallPasses(GoSupportCall::DeferProcStack, 2, true));
  EXPECT_FALSE(
      neverd::goSupportCallPasses(GoSupportCall::WriteBarrier, 0, true));
  EXPECT_FALSE(
      neverd::goSupportCallPasses(GoSupportCall::WriteBarrier, 1, true));
  EXPECT_TRUE(
      neverd::goSupportCallPasses(GoSupportCall::WriteBarrier, 2, true));
  EXPECT_FALSE(
      neverd::goSupportCallPasses(GoSupportCall::WriteBarrier, 3, true));
}

/// Each routine's declaration both C views repeat before a function that
/// calls it, compiled after the header's own: C requires the two to agree.
TEST(GoSupport, TheDeclarationsTheViewsRepeatAreTheHeaders) {
  std::string Why;
  if (!runsHere(Why))
    GTEST_SKIP() << Why;
  Scratch Dir;
  ASSERT_FALSE(Dir.Path.empty());
  std::string Unit = "#include \"neverd_go.h\"\n";
  Unit += neverd::GoSupportFrameTypedef;
  Unit += "\n";
  for (const llvm::StringRef Name : neverd::goSupportRoutineNames()) {
    const char *Declaration = neverd::goSupportDeclaration(Name);
    ASSERT_NE(Declaration, nullptr) << Name.str();
    Unit += Declaration;
    Unit += "\n";
  }
  const std::string Source = Dir.file("declarations.c");
  ASSERT_TRUE(writeFile(Source, Unit));
  std::string Output;
  EXPECT_EQ(run(NEVERD_TEST_CLANG,
                {"-std=c11", "-fsyntax-only", "-Werror", "-I",
                 NEVERD_C_SUPPORT_DIR, Source},
                Dir, Output),
            0)
      << Output << Unit;
}

TEST(GoSupport, GoexitRunsTheDeferredCallsAndEndsTheThread) {
  std::string Why;
  if (!runsHere(Why))
    GTEST_SKIP() << Why;
  Scratch Dir;
  ASSERT_FALSE(Dir.Path.empty());
  std::string Output;
  EXPECT_EQ(buildAndRun(Dir, GoexitProgram, "-O2", Output), 0) << Output;
  EXPECT_EQ(Output, "deferred, recover is nil\njoined\n");
}

} // namespace

/*===- neverd_go.h - Go panic, defer and recover for translated C ---------===*
 *
 * NeverD Decompiler
 *
 *===----------------------------------------------------------------------===*
 *
 * What C that NeverD translates from Go functions calls in place of the Go
 * runtime's panic, defer and recover entries. The C stays C:
 *
 *     neverd_go_frame *frame = neverd_go_enter(&locals, &defer_bits,
 * &slots[0]); if (_setjmp(*neverd_go_resume(frame))) goto deferreturn;
 *     ...
 *     neverd_go_panic(type, data);
 *     ...
 *   deferreturn:
 *     neverd_go_deferreturn(frame);
 *     neverd_go_leave(frame);
 *     return result;
 *
 * A function that defers keeps an activation from its entry until it
 * returns. Its deferred calls are open-coded, as a bit of the frame's defer
 * byte and a closure in the slot of that bit, slot k at slots[k] (or, as Go
 * before 1.22 placed the slots, at *slots[k]: neverd_go_enter_slots), or
 * registered, as runtime.deferproc and runtime.deferprocStack register them
 * (neverd_go_deferproc). The setjmp is the function's own, in its own body:
 * a recovery resumes there, past the frames it discards. It is _setjmp,
 * which keeps no signal mask, but on Windows, whose setjmp names the frame
 * its longjmp unwinds to.
 *
 * neverd_go_panic runs the pending deferred calls of each activation from
 * the newest, each once and the newest first, taking each off its frame
 * before it calls it, as the runtime does: an open-coded one by clearing its
 * bit. A deferred call that recovers ends the panic, and every panic that
 * began in that activation or a newer one; the function resumes at its
 * deferreturn path, which runs the frame's remaining deferred calls and
 * returns the results its frame holds. A panic no deferred call recovers
 * ends the process with status 2, as the runtime does.
 *
 * A Go closure's first word is its code. Go's internal ABI hands the code
 * the closure in a register of its own (RDX, arm64 R26), which no argument
 * takes; translated C hands it over in the goroutine's state instead: the
 * caller sets it just before the call (neverd_go_set_context), and the
 * closure reads it on entry, before any call of its own
 * (neverd_go_get_context). Older stack calls can also have saved argument
 * words. A generated adapter passes these directly to the translated code.
 *
 * recover() stops a panic only in the deferred call the panic made, the one
 * function past any compiler wrappers it went through. A function that
 * recovers claims the call on its entry (neverd_go_claim); a wrapper of a
 * deferred call hands the claim to the function it calls (neverd_go_wrap).
 *
 * The state is the goroutine's, and a thread is a goroutine here: each
 * thread has its own activations and panics. runtime.Goexit runs the
 * goroutine's deferred calls and ends its thread.
 *
 * Build with C11, and with POSIX threads on a system that has them. A thread
 * that runtime.Goexit ends was started with pthread_create, or on Windows
 * with _beginthreadex.
 *
 *===----------------------------------------------------------------------===*/

#ifndef NEVERD_GO_H
#define NEVERD_GO_H

#include <setjmp.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Hands the next call the closure context it reads on entry. */
void neverd_go_set_context(void *context);

/* The closure context the caller handed: read on entry, before any call. */
void *neverd_go_get_context(void);

/* An activation of a function that defers. */
typedef struct neverd_go_frame neverd_go_frame;

/* Starts the activation of a function whose frame, its locals, holds its
   open-coded defer byte at open_bits and the closure of bit k at
   open_slots[k]; both null for a function whose deferred calls are all
   registered. The activation keeps the address of the locals, so C keeps
   them in memory across each call a recovery may resume past: the
   function's deferreturn path reads its results from there. */
neverd_go_frame *neverd_go_enter(void *locals, volatile uint8_t *open_bits,
                                 void *const volatile *open_slots);

/* neverd_go_enter for a function whose open-coded deferred calls keep their
   closures in slots apart, as Go 1.18 to 1.21 places them: the closure of
   bit k at *open_slots[k]. The activation keeps open_slots, which C keeps
   for as long as the function's frame. */
neverd_go_frame *neverd_go_enter_slots(void *locals,
                                       volatile uint8_t *open_bits,
                                       void *const volatile *const *open_slots);

/* Bind each legacy bit before setjmp. The closure slot must hold expected
   when active. The adapter receives the saved words in call order, zero for
   each absent word. An argument points into the frame until the call. */
void neverd_go_bind_defer(neverd_go_frame *frame, uint32_t bit,
                          const void *expected,
                          void (*invoke)(uint64_t, uint64_t), const void *first,
                          const void *second);

/* The buffer the function's own setjmp fills: a recovery returns there. */
jmp_buf *neverd_go_resume(neverd_go_frame *frame);

/* Ends the activation, before each return of the function. */
void neverd_go_leave(neverd_go_frame *frame);

/* Ends the activation *frame holds: the cleanup C runs as the function that
   started it returns, where the variable holding it carries
   __attribute__((cleanup(neverd_go_end))). */
void neverd_go_end(neverd_go_frame **frame);

/* Registers a deferred call of the frame: runtime.deferproc's closure, or
   the function value of runtime.deferprocStack's record. */
void neverd_go_deferproc(neverd_go_frame *frame, void *closure);

/* Older stack calls copy their operands when registered. The size and
   closure must still match the translated adapter. Normal execution gets
   zero. Recovery enters the function's deferreturn path via longjmp. */
uint64_t neverd_go_deferproc_words(neverd_go_frame *frame, const void *size,
                                   const void *slot, const void *expected,
                                   void (*invoke)(uint64_t, uint64_t),
                                   const void *first, const void *second);

/* Runs the frame's pending deferred calls, the newest first:
   runtime.deferreturn. */
void neverd_go_deferreturn(neverd_go_frame *frame);

/* runtime.gopanic of the interface value (type, data). panic(nil), which
   Go 1.21 made a *runtime.PanicNilError, a type the library cannot name,
   ends the process with status 2 as a fatal error does. */
_Noreturn void neverd_go_panic(const void *type, const void *data);

/* Through Go 1.20 a deferred recover() stops a nil panic and returns nil. */
_Noreturn void neverd_go_panic_legacy(const void *type, const void *data);

/* Whether the panic now running made this call of self as its deferred call,
   which recover() may stop: called once on entry by a function that
   recovers. */
int neverd_go_claim(const void *self);

/* On entry to a compiler wrapper self of a deferred call: the call's claim
   passes to the function callee the wrapper calls. */
void neverd_go_wrap(const void *self, const void *callee);

/* runtime.gorecover: the type word of the panic's value, which it ends,
   when eligible, the claim of the function that calls it, holds for a panic
   not yet recovered; otherwise null, the nil interface. The value's data
   word goes to *data where data is not null: Go returns the two words in two
   registers, which C returns no pair in on every ABI. */
const void *neverd_go_recover(int eligible, const void **data);

/* runtime.Goexit: runs the goroutine's deferred calls, then ends its
   thread. recover() is nil for it. */
_Noreturn void neverd_go_goexit(void);

/* runtime.throw and runtime.fatal: ends the process with status 2. */
_Noreturn void neverd_go_throw(const char *message, uintptr_t length);

/* runtime.newobject: a zeroed object of the type's size. */
void *neverd_go_newobject(const void *type);

/* runtime.mallocgc and the allocators the compiler calls by size class. */
void *neverd_go_malloc(uintptr_t size, const void *type, int zero);

/* A write barrier: translated C reads runtime.writeBarrier from the image,
   where no collector ever enabled it, so a call here is a fault. */
_Noreturn void neverd_go_write_barrier(void);

#ifdef __cplusplus
}
#endif

#endif /* NEVERD_GO_H */

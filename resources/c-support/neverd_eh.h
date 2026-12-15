/*===- neverd_eh.h - Exceptions for translated C --------------------------===*
 *
 * NeverD Decompiler
 *
 *===----------------------------------------------------------------------===*
 *
 * What C that NeverD translates from a function with landing pads calls to
 * make a call whose exception that function's landing pad takes. The C
 * stays C: a call that may unwind becomes
 *
 *     if (neverd_eh_invoke(thunk, &arguments, &pad, &exception, &selector))
 *         goto landing_pad;
 *
 * where thunk makes the original call with the arguments it finds in its
 * context. When the call returns, neverd_eh_invoke returns 0. When it
 * unwinds, the unwinder asks whether this pad takes the exception, as the
 * program's personality routine would ask of the original landing pad, and
 * if it does neverd_eh_invoke returns 1 with what that landing pad
 * receives: the exception object and the selector value the personality
 * gives it. The landing pad's code then runs as C, and ends as the original
 * does: by __cxa_begin_catch and __cxa_end_catch, or by _Unwind_Resume.
 *
 * Compile the translated C with unwind tables (-funwind-tables) so the
 * unwinder can pass through its frames, and link neverd_eh_itanium.cpp and
 * the neverd_eh_<target>.S of the target with it.
 *
 *===----------------------------------------------------------------------===*/

#ifndef NEVERD_EH_H
#define NEVERD_EH_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* neverd_eh_pad.personality: the personality routine whose rules the pad
   follows. __gxx_personality_v0 of the Itanium C++ ABI, and
   __gcc_personality_v0, which C compiled with -fexceptions has, whose pads
   only clean up. */
#define NEVERD_EH_GXX_PERSONALITY_V0 1
#define NEVERD_EH_GCC_PERSONALITY_V0 2
/* rust_eh_personality: a pad has a catch of any exception, a filter or
   only a cleanup, as the first action of its chain says, and receives
   selector 0. */
#define NEVERD_EH_RUST_PERSONALITY 3

/* neverd_eh_clause.kind: a catch clause. Its type is the std::type_info it
   catches, or NULL to catch any exception. */
#define NEVERD_EH_CATCH 1
/* A filter of rust_eh_personality, which rustc gives the calls a cleanup
   makes: it takes every exception but a forced unwind. */
#define NEVERD_EH_FILTER 2
/* A call of a __gxx_personality_v0 frame that no row of the original
   call-site table holds, the pad's one clause: an exception that reaches the
   call ends the program as the C++ runtime ends it there, std::terminate
   called with a C++ exception caught, and neverd_eh_invoke does not return.
   GCC builds a noexcept function so. */
#define NEVERD_EH_TERMINATE 3

typedef struct neverd_eh_clause {
  intptr_t kind;
  const void *type;
  /* The selector value the personality gives the landing pad when this
     clause takes the exception: the clause's filter in the original action
     table. */
  intptr_t selector;
} neverd_eh_clause;

typedef struct neverd_eh_pad {
  intptr_t personality;
  /* The clauses in the order the original action chain tests them. */
  const neverd_eh_clause *clauses;
  intptr_t count;
  /* Nonzero when the landing pad also has a cleanup: it then receives an
     exception no clause takes, with selector 0. */
  intptr_t cleanup;
} neverd_eh_pad;

/* Calls thunk(context). Returns 0 when it returns. When it unwinds and pad
   takes the exception, returns 1 after storing the exception object in
   *exception and the selector value in *selector. Anything else unwinds on
   past the caller, as through the original landing pad's frame. */
uint32_t neverd_eh_invoke(void (*thunk)(void *), void *context,
                          const neverd_eh_pad *pad, void **exception,
                          intptr_t *selector);

#if defined(__arm__) && defined(__ARM_EABI__)
/* ARM's EHABI resumes an unwind from the frame it entered the landing pad
   in, which for a pad of translated C is neverd_eh_invoke's: a cleanup's
   _Unwind_Resume(exception) is neverd_eh_resume(exception), and a C++
   cleanup's __cxa_end_cleanup() is neverd_eh_end_cleanup(). */
void neverd_eh_resume(void *exception) __attribute__((noreturn));
void neverd_eh_end_cleanup(void) __attribute__((noreturn));
#endif

#ifdef __cplusplus
}
#endif

#endif /* NEVERD_EH_H */

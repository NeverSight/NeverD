/*===- neverd_eh_msvc.h - Microsoft C++ exceptions for translated C -------===*
 *
 * NeverD Decompiler
 *
 *===----------------------------------------------------------------------===*
 *
 * What C that NeverD translates from a function with Microsoft C++ exception
 * tables (__CxxFrameHandler3 or __CxxFrameHandler4) calls to make a call the
 * function's try blocks and unwind actions cover. The C stays C: such a call
 * becomes
 *
 *     if (neverd_eh_msvc_invoke(thunk, &arguments, &function_eh, state,
 *                               floor, frame, &continuation))
 *         switch (continuation) { case 0x...: goto continuation_label; }
 *
 * where thunk makes the original call with the arguments it finds in its
 * context, function_eh holds the function's tables as its original states
 * them, with its catch blocks and unwind actions as C functions, state is the
 * state the original was in at the call, and frame is the translated frame
 * the catch blocks and unwind actions read, as the originals read their
 * parent's establisher frame. A call in the function's own body passes floor
 * -1; a call in one of its catch blocks, which run as functions of their own,
 * passes the state the catch block runs in: its invoke asks only the try
 * blocks inside the catch block and unwinds the states from there on, and
 * the invoke the catch block runs in answers for the rest.
 *
 * When the call returns, neverd_eh_msvc_invoke returns 0. When it raises a
 * C++ exception, the frame of neverd_eh_msvc_invoke asks the function's try
 * blocks about it as the Microsoft runtime asks the original's: in table
 * order, each try whose states hold the call's, each catch in order, by the
 * thrown type's catchable types. When a catch takes it, the catch object is
 * built from the thrown one, the frames below unwind, the function's unwind
 * actions run down to the try, and the catch block runs, all before the
 * exception object is gone, as Microsoft's catch funclets run; then
 * neverd_eh_msvc_invoke returns 1 with the continuation the catch block
 * returned. When no catch of the function takes it, the function's unwind
 * actions run once a frame further out takes it, and the exception goes on
 * past the caller. A catch block that throws, or rethrows, continues from the
 * catch's state, as the original's funclet does.
 *
 * Compile this C and neverd_eh_msvc.c for Windows. Assemble the matching
 * neverd_eh_msvc_x86_64.S, neverd_eh_msvc_aarch64.S or neverd_eh_msvc_arm.S.
 * Link with the Microsoft C++ runtime (vcruntime) for __CxxFrameHandler3.
 * When linking to Wine's built-in vcruntime instead, compile the support C
 * file with NEVERD_EH_MSVC_WINE_BUILTIN_CRT for its catch-copy count.
 *
 *===----------------------------------------------------------------------===*/
#ifndef NEVERD_EH_MSVC_H
#define NEVERD_EH_MSVC_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* neverd_eh_msvc_unwind.kind: what the unwind action of a state does. */
/* Nothing. */
#define NEVERD_EH_MSVC_NONE 0
/* Calls action(0, frame + object). The adjustment is zero for the
   establisher frame, or restores the parent's R7 on Thumb or X29 on ARM64. */
#define NEVERD_EH_MSVC_FUNCLET 1
/* Calls action(frame + object): a destructor of an object in the frame. */
#define NEVERD_EH_MSVC_DESTROY 2
/* Calls action(*(void **)(frame + object)): a destructor of the object a
   frame slot points to. */
#define NEVERD_EH_MSVC_DESTROY_POINTER 3

typedef struct neverd_eh_msvc_unwind {
  /* The state the action leaves the frame in. */
  intptr_t to_state;
  intptr_t kind;
  void (*action)(void);
  intptr_t object;
} neverd_eh_msvc_unwind;

/* neverd_eh_msvc_handler.adjectives, as a HandlerType states them. */
#define NEVERD_EH_MSVC_CONST 0x1
#define NEVERD_EH_MSVC_VOLATILE 0x2
#define NEVERD_EH_MSVC_UNALIGNED 0x4
#define NEVERD_EH_MSVC_REFERENCE 0x8

/* The funclet uses its own FH4 state table for catch-local objects. */
#define NEVERD_EH_MSVC_INDEPENDENT_CATCH_STATES 0x10

typedef struct neverd_eh_msvc_handler {
  intptr_t adjectives;
  /* The decorated name of the type caught (".H" for int, ".?AUE@@" for a
     struct E), as its type descriptor holds it, or 0 for catch(...). */
  const char *type;
  /* The catch object's offset in the frame, or 0 when the catch has none. */
  intptr_t object;
  /* The catch block: runs with the frame and returns its continuation. */
  uintptr_t (*block)(uintptr_t unused, uintptr_t frame);
  /* An FH4 handler's continuations, which its block returns the index of
     (__CxxFrameHandler4 takes a return below the count as one); none for a
     handler whose block returns the continuation itself. */
  uintptr_t continuations[2];
  intptr_t continuation_count;
} neverd_eh_msvc_handler;

typedef struct neverd_eh_msvc_try {
  /* The try's states, and the highest state of its catch blocks. */
  intptr_t low, high, catch_high;
  const neverd_eh_msvc_handler *handlers;
  intptr_t count;
} neverd_eh_msvc_try;

/* A call of setjmp the function makes: where the call goes on, and the state
   it is made in. */
typedef struct neverd_eh_msvc_jump {
  uintptr_t address;
  intptr_t state;
} neverd_eh_msvc_jump;

typedef struct neverd_eh_msvc_function {
  /* The unwind action of each state. */
  const neverd_eh_msvc_unwind *unwind;
  intptr_t states;
  /* The try blocks, innermost first, as the original's table orders them. */
  const neverd_eh_msvc_try *tries;
  intptr_t try_count;
  /* Nonzero for a function whose tables say noexcept (FH3's
     FI_EHNOEXCEPT_FLAG, FH4's isNoExcept): a C++ exception that reaches it
     and none of its try blocks takes ends the program, by terminate(), before
     any frame below unwinds. */
  intptr_t terminates;
  /* The function's calls of neverd_eh_msvc_setjmp. */
  const neverd_eh_msvc_jump *jumps;
  intptr_t jump_count;
} neverd_eh_msvc_function;

/* Calls thunk(context) in state \p state of \p function, whose frame is
   \p frame. Returns 0 when it returns. Returns 1, with the continuation the
   catch block returned in *continuation, when a catch of a try of
   \p function whose states begin at \p floor or above takes the exception
   it raises. Anything else unwinds on past the caller, after the function's
   unwind actions from \p state down to \p floor, unless \p function
   terminates and \p floor is below its states. A C++ exception that leaves
   an unwind action ends the program, as the runtime's unwind does. */
int neverd_eh_msvc_invoke(void (*thunk)(void *), void *context,
                          const neverd_eh_msvc_function *function,
                          intptr_t state, intptr_t floor, void *frame,
                          uintptr_t *continuation);

/* Calls routine(buffer, frame), a setjmp that keeps the frame it returns to,
   as the caller itself, and notes in *jump where the call goes on. A longjmp
   that returns from it unwinds the function to jump->state and no further, as
   the runtime does, which reads the state of the address the jump goes on
   at. The function's body calls setjmp in no other way: a thunk has returned
   by the time of the jump. */
intptr_t neverd_eh_msvc_setjmp(void *buffer, void *frame,
                               neverd_eh_msvc_jump *jump, void *routine)
    __attribute__((returns_twice));

/* A fixed x64 or ARM GS wrapper checks the live image cookie in both
   phases before calling a funclet. On ARM slot_offset is relative to
   incoming SP. Only x64 uses frame_offset for a separate frame register. */
int neverd_eh_msvc_invoke_gs(void (*thunk)(void *), void *context,
                             const neverd_eh_msvc_function *function,
                             intptr_t state, intptr_t floor, void *frame,
                             uintptr_t *continuation, const void *cookie,
                             intptr_t slot_offset, intptr_t frame_offset);

/* A throw. _CxxThrowException reads the thrown type from a ThrowInfo whose
   fields are offsets from the image that holds it, which C cannot state, so
   the C states the ThrowInfo of the original with addresses, and
   neverd_eh_msvc_throw_info builds the runtime's records from it in this
   module, once:

       _CxxThrowException(object, neverd_eh_msvc_throw_info(&function_throw));
*/

/* neverd_eh_msvc_catchable.properties, as a CatchableType states them. */
#define NEVERD_EH_MSVC_SIMPLE_TYPE 0x1
#define NEVERD_EH_MSVC_BY_REFERENCE_ONLY 0x2
#define NEVERD_EH_MSVC_HAS_VIRTUAL_BASE 0x4

/* A type the thrown object can be caught as. */
typedef struct neverd_eh_msvc_catchable {
  uint32_t properties;
  /* The decorated name of the type, as its type descriptor holds it. */
  const char *type;
  /* Where the object of this type lies in the thrown one: its offset, and
     for a virtual base, the offset of the virtual base table pointer and of
     the entry in that table (-1 and 0 otherwise). */
  int32_t offset, vbtable, vbentry;
  int32_t size;
  /* The copy constructor, or 0 for a type copied by its bytes. */
  void (*copy)(void);
} neverd_eh_msvc_catchable;

/* neverd_eh_msvc_throw.attributes, as a ThrowInfo states them. */
#define NEVERD_EH_MSVC_THROW_CONST 0x1
#define NEVERD_EH_MSVC_THROW_VOLATILE 0x2
#define NEVERD_EH_MSVC_THROW_UNALIGNED 0x4

typedef struct neverd_eh_msvc_throw {
  uint32_t attributes;
  /* The destructor of the thrown object, or 0. */
  void (*destroy)(void);
  /* The types it can be caught as, in the original's order. */
  const neverd_eh_msvc_catchable *types;
  intptr_t count;
  /* The runtime's records, once built. */
  void *built;
} neverd_eh_msvc_throw;

/* The ThrowInfo of \p info, built in this module on first use. */
void *neverd_eh_msvc_throw_info(neverd_eh_msvc_throw *info);

#ifdef __cplusplus
}
#endif

#endif /* NEVERD_EH_MSVC_H */

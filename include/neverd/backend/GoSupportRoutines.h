//===- GoSupportRoutines.h - Go routines translated C calls -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The support library's Go routines (resources/c-support/neverd_go.h) that
/// translated C calls in place of the Go runtime entries GoRuntimeEntries.h
/// classifies, and the names both C views give them.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_GOSUPPORTROUTINES_H
#define NEVERD_BACKEND_GOSUPPORTROUTINES_H

#include "neverd/ir/GoRuntimeEntries.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/StringRef.h"

#include <utility>
#include <vector>

namespace neverd {

/// The attribute a Go function's LLVM IR carries when emitSourceGo cannot
/// state its defer, panic or recover flow through the support library: why.
/// Its C keeps the readable form, marked analysis-only with the reason.
inline constexpr llvm::StringLiteral GoSourceRefusalAttribute =
    "neverd.go.source-refusal";

/// A nil panic recovers as nil through Go 1.20, including stack-ABI images.
inline constexpr const char *GoLegacyPanicRoutine = "neverd_go_panic_legacy";

/// The support routine \p Call names for the runtime in \p Image, or
/// null for an entry that can only be retained.
inline const char *goSupportRoutine(GoSupportCall Call,
                                    const BinaryImage *Image = nullptr) {
  switch (Call) {
  case GoSupportCall::Panic:
    return Image && Image->ExceptionMetadata.GoModule &&
                   (Image->ExceptionMetadata.GoModule->LegacyNilPanic ||
                    Image->ExceptionMetadata.GoModule->StackArguments)
               ? GoLegacyPanicRoutine
               : "neverd_go_panic";
  case GoSupportCall::Recover:
    return "neverd_go_recover";
  case GoSupportCall::DeferProc:
  case GoSupportCall::DeferProcStack:
    return "neverd_go_deferproc";
  case GoSupportCall::DeferReturn:
    return "neverd_go_deferreturn";
  case GoSupportCall::Goexit:
    return "neverd_go_goexit";
  case GoSupportCall::Throw:
    return "neverd_go_throw";
  case GoSupportCall::NewObject:
    return "neverd_go_newobject";
  case GoSupportCall::Malloc:
    return "neverd_go_malloc";
  case GoSupportCall::WriteBarrier:
    return "neverd_go_write_barrier";
  case GoSupportCall::DeferConvert:
    return nullptr;
  }
  return nullptr;
}

/// The declaration resources/c-support/neverd_go.h gives the routine
/// \p Name, which a unit that calls it repeats as C allows, or null for one
/// it does not declare. The routines that take an activation need its
/// typedef first, and neverd_go_resume needs setjmp.h.
inline const char *goSupportDeclaration(llvm::StringRef Name) {
  static constexpr std::pair<const char *, const char *> Declarations[] = {
      {"neverd_go_set_context", "void neverd_go_set_context(void *context);"},
      {"neverd_go_get_context", "void *neverd_go_get_context(void);"},
      {"neverd_go_enter",
       "neverd_go_frame *neverd_go_enter(void *locals, volatile uint8_t "
       "*open_bits, void *const volatile *open_slots);"},
      {"neverd_go_enter_slots",
       "neverd_go_frame *neverd_go_enter_slots(void *locals, volatile "
       "uint8_t *open_bits, void *const volatile *const *open_slots);"},
      {"neverd_go_bind_defer",
       "void neverd_go_bind_defer(neverd_go_frame *frame, uint32_t bit, "
       "const void *expected, void (*invoke)(uint64_t, uint64_t), "
       "const void *first, const void *second);"},
      {"neverd_go_resume",
       "jmp_buf *neverd_go_resume(neverd_go_frame *frame);"},
      {"neverd_go_leave", "void neverd_go_leave(neverd_go_frame *frame);"},
      {"neverd_go_end", "void neverd_go_end(neverd_go_frame **frame);"},
      {"neverd_go_deferproc",
       "void neverd_go_deferproc(neverd_go_frame *frame, void *closure);"},
      {"neverd_go_deferproc_words",
       "uint64_t neverd_go_deferproc_words(neverd_go_frame *frame, const void "
       "*size, const void *slot, const void *expected, "
       "void (*invoke)(uint64_t, uint64_t), const void *first, "
       "const void *second);"},
      {"neverd_go_deferreturn",
       "void neverd_go_deferreturn(neverd_go_frame *frame);"},
      {"neverd_go_panic",
       "_Noreturn void neverd_go_panic(const void *type, const void *data);"},
      {GoLegacyPanicRoutine, "_Noreturn void neverd_go_panic_legacy(const "
                             "void *type, const void *data);"},
      {"neverd_go_claim", "int neverd_go_claim(const void *self);"},
      {"neverd_go_wrap",
       "void neverd_go_wrap(const void *self, const void *callee);"},
      {"neverd_go_recover",
       "const void *neverd_go_recover(int eligible, const void **data);"},
      {"neverd_go_goexit", "_Noreturn void neverd_go_goexit(void);"},
      {"neverd_go_throw", "_Noreturn void neverd_go_throw(const char "
                          "*message, uintptr_t length);"},
      {"neverd_go_newobject", "void *neverd_go_newobject(const void *type);"},
      {"neverd_go_malloc", "void *neverd_go_malloc(uintptr_t size, const "
                           "void *type, int zero);"},
      {"neverd_go_write_barrier",
       "_Noreturn void neverd_go_write_barrier(void);"},
  };
  for (const auto &[Routine, Declaration] : Declarations)
    if (Name == Routine)
      return Declaration;
  return nullptr;
}

/// The typedef of the activation the routines that take one name.
inline constexpr const char *GoSupportFrameTypedef =
    "typedef struct neverd_go_frame neverd_go_frame;";

/// Every routine of neverd_go.h translated C calls: a closure's context, a
/// deferring function's activation and claim, and the runtime entries'.
/// A unit that calls one names the Go files in its neverd.support note.
inline std::vector<llvm::StringRef> goSupportRoutineNames() {
  std::vector<llvm::StringRef> Names = {
      "neverd_go_get_context",    "neverd_go_set_context",
      "neverd_go_enter",          "neverd_go_enter_slots",
      "neverd_go_bind_defer",     "neverd_go_resume",
      "neverd_go_leave",          "neverd_go_end",
      "neverd_go_claim",          "neverd_go_wrap",
      "neverd_go_deferproc_words"};
  for (const GoSupportCall Call :
       {GoSupportCall::Panic, GoSupportCall::Recover, GoSupportCall::DeferProc,
        GoSupportCall::DeferReturn, GoSupportCall::Goexit, GoSupportCall::Throw,
        GoSupportCall::NewObject, GoSupportCall::Malloc,
        GoSupportCall::WriteBarrier})
    Names.push_back(goSupportRoutine(Call));
  Names.push_back(GoLegacyPanicRoutine);
  return Names;
}

} // namespace neverd

#endif // NEVERD_BACKEND_GOSUPPORTROUTINES_H

#ifndef NEVERD_LIBC_LIBCOBJC_H
#define NEVERD_LIBC_LIBCOBJC_H

#include "neverd/libc/LibCNames.h"

#include <array>
#include <string_view>

namespace neverd::libc {

// Public declarations must come from the runtime header: id and association
// policy types cannot be redeclared using the decompiler's scalar carriers.
inline constexpr std::string_view kObjCHeader = "objc/runtime.h";
inline constexpr std::array kObjCFunctions = {"objc_getAssociatedObject",
                                              "objc_setAssociatedObject",
                                              "objc_removeAssociatedObjects",
                                              "objc_loadWeak",
                                              "objc_storeWeak",
                                              "objc_enumerationMutation"};

/// The Objective-C runtime's reference counting and allocation entry points,
/// which no public header declares: a compiler calls them for ARC and for its
/// allocation fast paths, and libobjc exports them.  Their signatures are the
/// ones the ARC specification states for the runtime support it relies on;
/// `id` is a `void *` in C and a `__weak` or `__strong` variable's address a
/// `void **`.  An ARC call takes its object in the first argument register,
/// often where the call before it returned it: `objc_release(objc_msgSend(
/// ...))` on arm64 never moves X0, so only the declaration keeps the argument.
/// BOOL-returning fast paths are left out: BOOL is `bool` on arm64 and
/// `signed char` on x86-64 macOS.
inline constexpr auto kObjCRuntimePrototypes = std::to_array<LibCPrototype>({
    makeLibCPrototype("objc_retain", "void *", {"void *"}),
    makeLibCPrototype("objc_release", "void", {"void *"}),
    makeLibCPrototype("objc_autorelease", "void *", {"void *"}),
    makeLibCPrototype("objc_retainAutorelease", "void *", {"void *"}),
    makeLibCPrototype("objc_retainAutoreleasedReturnValue", "void *",
                      {"void *"}),
    makeLibCPrototype("objc_autoreleaseReturnValue", "void *", {"void *"}),
    makeLibCPrototype("objc_retainAutoreleaseReturnValue", "void *",
                      {"void *"}),
    makeLibCPrototype("objc_unsafeClaimAutoreleasedReturnValue", "void *",
                      {"void *"}),
    makeLibCPrototype("objc_claimAutoreleasedReturnValue", "void *",
                      {"void *"}),
    makeLibCPrototype("objc_retainBlock", "void *", {"void *"}),
    makeLibCPrototype("objc_storeStrong", "void", {"void **", "void *"}),
    makeLibCPrototype("objc_loadWeakRetained", "void *", {"void **"}),
    makeLibCPrototype("objc_initWeak", "void *", {"void **", "void *"}),
    makeLibCPrototype("objc_destroyWeak", "void", {"void **"}),
    makeLibCPrototype("objc_copyWeak", "void", {"void **", "void **"}),
    makeLibCPrototype("objc_moveWeak", "void", {"void **", "void **"}),
    makeLibCPrototype("objc_autoreleasePoolPush", "void *", {}),
    makeLibCPrototype("objc_autoreleasePoolPop", "void", {"void *"}),
    makeLibCPrototype("objc_alloc", "void *", {"void *"}),
    makeLibCPrototype("objc_allocWithZone", "void *", {"void *"}),
    makeLibCPrototype("objc_alloc_init", "void *", {"void *"}),
    makeLibCPrototype("objc_opt_new", "void *", {"void *"}),
    makeLibCPrototype("objc_opt_class", "void *", {"void *"}),
    makeLibCPrototype("objc_opt_self", "void *", {"void *"}),
});

inline bool objcHasObjectStorageArgument(std::string_view Name) {
  return Name == "objc_loadWeak" || Name == "objc_storeWeak";
}

} // namespace neverd::libc

#endif // NEVERD_LIBC_LIBCOBJC_H

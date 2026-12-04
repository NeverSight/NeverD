//===- NeverDCAPIFast.h - Fast decompile C API --------------------*- C -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The fast decompile route, separate from the default decompile pipeline.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SDK_NEVERDCAPIFAST_H
#define NEVERD_SDK_NEVERDCAPIFAST_H

#include "neverd/sdk/NeverDCAPISession.h"

#ifdef __cplusplus
extern "C" {
#endif

/// Fast pseudocode of every function the loaded binary lists
/// (neverd_func_count()), in address order. One pass reads each function's
/// lifted instructions; the default decompile pipeline is not run and is
/// never replaced by this route. The text is for reading: it is not
/// recompilable, and no patch can be made from it. Linked images of the
/// architectures and formats the route reads are read; any other input and
/// a relocatable object fail with the session's error, which names what is
/// read. A function the route cannot write is named in a note
/// with the reason and left out. The text does not depend on the number of
/// worker threads. Returns an owned string for neverd_free_string(), or null
/// with the session's error.
NEVERD_API const char *neverd_fast_decompile(neverd_session_t Sess);

/// Fast pseudocode of one listed entry. Uses the image's entry boundaries
/// and names and reads only this body. Unknown callee facts stay unknown.
/// Returns an owned string, or null with the session's error.
NEVERD_API const char *neverd_fast_decompile_function(neverd_session_t Sess,
                                                      neverd_va_t Entry);

#ifdef __cplusplus
}
#endif

#endif // NEVERD_SDK_NEVERDCAPIFAST_H

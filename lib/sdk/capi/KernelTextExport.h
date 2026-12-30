//===- KernelTextExport.h - Explicit kernel entry lookup --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_SDK_CAPI_KERNELTEXTEXPORT_H
#define NEVERD_LIB_SDK_CAPI_KERNELTEXTEXPORT_H

#include "neverd/sdk/NeverDCAPIQuery.h"

/// Internal CLI/SDK bridge for verified text exports outside the function
/// list. Resolve an exact Name into Entry, or check *Entry when Name is null.
/// No function or user edit is added to the session.
extern "C" NEVERD_API int nd_find_kernel_text_export(neverd_session_t Sess,
                                                     const char *Name,
                                                     neverd_va_t *Entry);

#endif

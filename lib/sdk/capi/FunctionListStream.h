//===- FunctionListStream.h - In-tree function-list output ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_SDK_CAPI_FUNCTIONLISTSTREAM_H
#define NEVERD_LIB_SDK_CAPI_FUNCTIONLISTSTREAM_H

#include "neverd/sdk/NeverDCAPIQuery.h"

#include <cstddef>

/// Internal CLI/SDK bridge, not part of the plugin API. The write callback is
/// synchronous and must not retain the buffer, throw, or reenter the session.
using NeverDFunctionListWrite = void (*)(void *, const char *, std::size_t);

extern "C" NEVERD_API void
nd_cli_stream_function_list_json(neverd_session_t Sess,
                                 NeverDFunctionListWrite Write, void *Context);

/// The display name is valid only for the duration of the synchronous call.
using NeverDFunctionTextRow = void (*)(void *, neverd_va_t, int, const char *);

extern "C" NEVERD_API void
nd_cli_visit_function_list_text(neverd_session_t Sess, NeverDFunctionTextRow Row,
                                void *Context);

#endif

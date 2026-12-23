//===- FastSessionLoad.h - Private FAST CLI load hint -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Internal bridges for the CLI's FAST command: the ARM64 PE export
/// preselection, and the whole image's text written as the route gives it.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_SDK_CAPI_FASTSESSIONLOAD_H
#define NEVERD_LIB_SDK_CAPI_FASTSESSIONLOAD_H

#include "neverd/sdk/NeverDCAPITypes.h"

#include <cstddef>

namespace neverd::sdk {

/// Try a focused load for a named ARM64 PE export on a fresh CLI session.
/// On success returns pseudocode owned by the caller and leaves the selected
/// image loaded. On a miss the caller runs its ordinary load and lookup.
/// The CLI checks any analysis-section state through its own sidecar reader.
NEVERD_API const char *
tryReadFastPEExport(neverd_session_t Sess, const char *Path, const char *Name,
                    bool (*HasAnalysisSections)(neverd_session_t));

/// Whether a FAST read of one function of the file at \p Path may load the
/// image restricted to that function. Of the PE images, only an ARM64 one
/// gives the full load's text from a restricted load: an x86 one loses the
/// import thunks its callers' arguments come from. Another file keeps what
/// its loader does with a restriction.
NEVERD_API bool fastReadMayRestrictLoad(const char *Path);

/// Receives a piece of text. It is called synchronously and must not keep
/// the buffer, throw, or reenter the session.
using FastTextWrite = void (*)(void *Context, const char *Bytes,
                               std::size_t Size);

/// Write the whole image's FAST text, as neverd_fast_decompile() gives it,
/// through \p Write in pieces, without holding the whole text in one string.
/// With \p ReleaseFileBytes the session's image gives up its copy of the
/// file once its functions are listed, for a caller that reads nothing more
/// of the session, as the CLI's command: the route reads code from the
/// image's segments, except an EVM contract's, which keeps the copy.
/// Returns 0, or -1 with the session's last error set when the route cannot
/// read the image; nothing has been written then.
NEVERD_API int writeFastDecompile(neverd_session_t Sess, FastTextWrite Write,
                                  void *Context, bool ReleaseFileBytes = false);

} // namespace neverd::sdk

#endif // NEVERD_LIB_SDK_CAPI_FASTSESSIONLOAD_H

//===- FastSessionLoad.h - Private FAST CLI load hint -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Internal bridge for the CLI's ARM64 PE export preselection.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_SDK_CAPI_FASTSESSIONLOAD_H
#define NEVERD_LIB_SDK_CAPI_FASTSESSIONLOAD_H

#include "neverd/sdk/NeverDCAPITypes.h"

namespace neverd::sdk {

/// Try a focused load for a named ARM64 PE export on a fresh CLI session.
/// On success returns pseudocode owned by the caller and leaves the selected
/// image loaded. On a miss the caller runs its ordinary load and lookup.
/// The CLI checks any analysis-section state through its own sidecar reader.
NEVERD_API const char *
tryReadFastPEExport(neverd_session_t Sess, const char *Path, const char *Name,
                    bool (*HasAnalysisSections)(neverd_session_t));

} // namespace neverd::sdk

#endif // NEVERD_LIB_SDK_CAPI_FASTSESSIONLOAD_H

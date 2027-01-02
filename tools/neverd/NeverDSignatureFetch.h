//===- NeverDSignatureFetch.h - Download the signature library --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// neverd sigs --fetch: download the standalone signature archive from a
/// NeverD GitHub release, check SHA-256 when a digest is available, and
/// install it at the same location used by automatic selection.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_NEVERD_SIGNATUREFETCH_H
#define NEVERD_TOOLS_NEVERD_SIGNATUREFETCH_H

#include "neverd/sigs/SignatureInstall.h"

namespace neverd::cli {

/// Use the same executable and layout for --auto and --fetch.
neverd::sigs::SignatureTreeQuery cliSignatureTreeQuery(const char *Argv0);

/// Download, verify and install the signature library. Returns a process
/// exit code.
int runSigFetch(const char *Argv0, bool Yes);

} // namespace neverd::cli

#endif // NEVERD_TOOLS_NEVERD_SIGNATUREFETCH_H

//===- NeverDSignatureFetch.h - Download the signature library --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// neverd sigs --fetch: download the standalone signature archive from a
/// NeverD GitHub release, check SHA-256 when a digest is available, and
/// install it into the user data directory.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_NEVERD_SIGNATUREFETCH_H
#define NEVERD_TOOLS_NEVERD_SIGNATUREFETCH_H

namespace neverd::cli {

/// Download, verify and install the signature library. Returns a process
/// exit code.
int fetchSignatureLibrary();

} // namespace neverd::cli

#endif // NEVERD_TOOLS_NEVERD_SIGNATUREFETCH_H

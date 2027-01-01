//===- DebugPrototypes.h - What debug information declares ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What an image's debug information declares of its functions, as the fast
/// route takes it (neverd/fast/FastPrototype.h).
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_SDK_CAPI_DEBUGPROTOTYPES_H
#define NEVERD_LIB_SDK_CAPI_DEBUGPROTOTYPES_H

#include "neverd/debug/DebugInfoDiscovery.h"
#include "neverd/fast/FastPrototype.h"

#include <memory>

namespace neverd::sdk {

/// The declarations \p Debug, of kind \p Kind, holds of the functions of
/// \p Img, placed by the calling convention of the image. Never null; empty
/// where the debug information is none (a null \p Debug) or of a kind the
/// route is told nothing from.
std::shared_ptr<const fast::StatedFunctions>
debugInfoPrototypes(const BinaryImage &Img, DebugInfoKind Kind,
                    const DebugContext *Debug);

} // namespace neverd::sdk

#endif // NEVERD_LIB_SDK_CAPI_DEBUGPROTOTYPES_H

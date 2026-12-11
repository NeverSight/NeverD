//===- ArtifactInspection.h - Domain object reader adapters --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// \file
// Connect existing non-native artifact inventories to Object Inspector.
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SDK_CAPI_ARTIFACTINSPECTION_H
#define NEVERD_SDK_CAPI_ARTIFACTINSPECTION_H

#include "neverd/object/ObjectInspector.h"

#include <optional>

namespace neverd::sdk {

std::optional<llvm::json::Object>
inspectDomainArtifact(const std::filesystem::path &Path,
                      const llvm::json::Object &Request,
                      object::StopProbe Stop);

} // namespace neverd::sdk

#endif // NEVERD_SDK_CAPI_ARTIFACTINSPECTION_H

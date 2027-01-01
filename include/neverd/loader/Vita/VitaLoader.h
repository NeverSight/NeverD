//===- VitaLoader.h - PlayStation Vita modules ------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Load a module of the PlayStation Vita as the console's system does: its
/// segments with their relocations applied, a name for each function that it
/// calls in another module, and a place for each variable it uses there.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_VITA_VITALOADER_H
#define NEVERD_LOADER_VITA_VITALOADER_H

#include "neverd/loader/BinaryImage.h"

namespace neverd {

class VitaLoader final : public Loader {
public:
  llvm::Expected<BinaryImage> load(const std::filesystem::path &Path) override;
  llvm::Expected<BinaryImage> loadBuffer(llvm::MemoryBufferRef Buffer) override;
};

} // namespace neverd

#endif // NEVERD_LOADER_VITA_VITALOADER_H

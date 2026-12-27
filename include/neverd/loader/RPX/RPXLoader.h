//===- RPXLoader.h - Wii U modules ------------------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Load a Wii U module (RPX or RPL) as the console's system does: its
/// sections at the addresses it was linked for, its relocations applied, and
/// a place for each function and variable it imports from another module.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_RPX_RPXLOADER_H
#define NEVERD_LOADER_RPX_RPXLOADER_H

#include "neverd/loader/BinaryImage.h"

namespace neverd {

class RPXLoader final : public Loader {
public:
  llvm::Expected<BinaryImage> load(const std::filesystem::path &Path) override;
  llvm::Expected<BinaryImage> loadBuffer(llvm::MemoryBufferRef Buffer) override;
};

} // namespace neverd

#endif // NEVERD_LOADER_RPX_RPXLOADER_H

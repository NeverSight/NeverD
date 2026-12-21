//===- PSXLoader.h - PlayStation executables --------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Load a PS-X EXE as the system loads it: the program's bytes at the
/// address the header names, the region it fills with zeros, and execution
/// starting at the entry with the global pointer the header gives. The
/// processor is the R3000A, a little-endian MIPS I core, and the program
/// follows the o32 conventions its compilers used.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_PSX_PSXLOADER_H
#define NEVERD_LOADER_PSX_PSXLOADER_H

#include "neverd/loader/BinaryImage.h"

namespace neverd {

class PSXLoader final : public Loader {
public:
  llvm::Expected<BinaryImage> load(const std::filesystem::path &Path) override;
  llvm::Expected<BinaryImage> loadBuffer(llvm::MemoryBufferRef Buffer) override;
};

} // namespace neverd

#endif // NEVERD_LOADER_PSX_PSXLOADER_H

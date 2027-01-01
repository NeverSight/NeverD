//===- ELFLoader.h - ELF binary format loader ---------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Declares the ELFLoader class which parses ELF binaries (both 32-bit
/// and 64-bit, including relocatable objects) into a BinaryImage using
/// LLVM's ELF type definitions.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_ELF_ELFLOADER_H
#define NEVERD_LOADER_ELF_ELFLOADER_H

#include "neverd/loader/BinaryImage.h"

#include "llvm/Support/Error.h"

namespace neverd {

class ELFLoader : public Loader {
public:
  llvm::Expected<BinaryImage> load(const std::filesystem::path &Path) override;
  /// Linked images can fall back to independent program headers on a bad
  /// section directory. This leaves the input intact and records a diagnostic.
  llvm::Expected<BinaryImage> loadBuffer(llvm::MemoryBufferRef Buffer) override;
  /// Apply the loader's checks without analysis-only section recovery.
  llvm::Error validateBuffer(llvm::MemoryBufferRef Buffer);
  /// Add the load dialog's rows for \p Buffer, whose file magic this
  /// loader reads (LoadCandidate.h), judged as load() judges the file.
  static void identify(llvm::MemoryBufferRef Buffer,
                       std::vector<LoadCandidate> &Rows);

private:
  llvm::Expected<BinaryImage> readBuffer(llvm::MemoryBufferRef Buffer,
                                         bool ForAnalysis);
};

} // namespace neverd

#endif // NEVERD_LOADER_ELF_ELFLOADER_H

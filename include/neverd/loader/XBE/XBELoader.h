//===- XBELoader.h - Original Xbox executables ------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Load an XBE image as the system maps it: the headers at the base address
/// the header names, each section at its own address, the kernel's routines
/// the image calls bound to the slots of its kernel table by ordinal, and
/// execution starting at the entry the header keeps. The image's code is
/// 32-bit x86 that Microsoft's compilers built for the Xbox, and follows
/// the Windows conventions.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_XBE_XBELOADER_H
#define NEVERD_LOADER_XBE_XBELOADER_H

#include "neverd/loader/BinaryImage.h"

namespace neverd {

class XBELoader final : public Loader {
public:
  llvm::Expected<BinaryImage> load(const std::filesystem::path &Path) override;
  llvm::Expected<BinaryImage> loadBuffer(llvm::MemoryBufferRef Buffer) override;
};

} // namespace neverd

#endif // NEVERD_LOADER_XBE_XBELOADER_H

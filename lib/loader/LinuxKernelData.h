//===- LinuxKernelData.h - File-backed kernel data ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_LOADER_LINUXKERNELDATA_H
#define NEVERD_LOADER_LINUXKERNELDATA_H

#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/BinaryFormat/ELF.h"

namespace neverd::linux_loader {
/// The arm64 header specifies the effective Image extent. Leave any
/// appended data outside this range out of flat metadata queries.
inline llvm::StringRef flatData(const BinaryImage &Image) {
  auto Data = llvm::toStringRef(Image.Raw);
  if (const auto Size = aarch64LinuxImageSize(Image.Raw);
      Size && Size < Data.size())
    Data = Data.take_front(Size);
  return Data;
}

/// Android x86 vmlinux can retain SHF_WRITE on merged .rodata strings in
/// an RX load. Ubuntu x86 can retain SHF_EXECINSTR on .data in an RW
/// load. Check the actual PT_LOAD, and exclude executable storage when
/// both the section and the load describe code. ET_REL uses section flags.
inline bool mappedData(const BinaryImage &Image, const Section &S,
                       bool Writable) {
  if (S.Type != llvm::ELF::SHT_PROGBITS || !S.isReadable() || !S.FileSz ||
      S.FileSz != S.Size || S.FileOff > Image.Raw.size() ||
      S.FileSz > Image.Raw.size() - S.FileOff ||
      (Image.IsRelocatable && (S.isExecutable() || S.isWritable() != Writable)))
    return false;
  const auto *Load = Image.getSegmentFor(S.VA);
  if (!Load || !Load->isReadable() || Load->isWritable() != Writable ||
      (S.isExecutable() && Load->isExecutable()) || S.FileOff < Load->FileOff)
    return false;
  const auto Offset = S.VA - Load->VA;
  return S.FileOff - Load->FileOff == Offset && S.Size <= Load->Size - Offset &&
         Offset <= Load->FileSz && S.FileSz <= Load->FileSz - Offset;
}
} // namespace neverd::linux_loader
#endif

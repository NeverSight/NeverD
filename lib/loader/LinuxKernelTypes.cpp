//===- LinuxKernelTypes.cpp - Kernel type containers
//-----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/loader/LinuxKernelTypes.h"

#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/StringRef.h"

namespace neverd {

bool isLinuxKernelTypeImage(const BinaryImage &Image) {
  if (Image.IsRelocatable ||
      (Image.Arch != Arch::AArch64 && Image.Arch != Arch::X64 &&
       Image.Arch != Arch::X86))
    return false;
  if (Image.isELF()) {
    if (!Image.ELFMetadata || !Image.ELFMetadata->Interpreter.empty() ||
        !Image.DynInfo.NeededLibs.empty())
      return false;
    return Image.hasSection(".init.text") && Image.hasSection("__ex_table") &&
           (Image.hasSection("__ksymtab") ||
            Image.hasSection(".altinstructions"));
  }
  if (Image.Format != BinaryFormat::Raw && !Image.isCOFF())
    return false;
  if (Image.Arch == Arch::AArch64)
    return Image.AArch64LinuxKernel ||
           (isAArch64LinuxKernelImage(Image) &&
            llvm::StringRef(reinterpret_cast<const char *>(Image.Raw.data()),
                            Image.Raw.size())
                .contains("Linux version "));
  // Linux x86 boot protocol: a real mode header and a bounded protected
  // mode payload. A compressed bzImage supplies no directly readable BTF.
  const auto &R = Image.Raw;
  if (R.size() < 0x238 || readLE<uint16_t>(&R[0x1fe]) != 0xaa55 ||
      readLE<uint32_t>(&R[0x202]) != 0x53726448 ||
      readLE<uint16_t>(&R[0x206]) < 0x20c || !(R[0x211] & 1) ||
      bool(R[0x236] & 1) != (Image.Arch == Arch::X64))
    return false;
  const size_t Setup = (1 + (R[0x1f1] ? R[0x1f1] : 4)) * 512;
  const uint32_t Paragraphs = readLE<uint32_t>(&R[0x1f4]);
  return Setup < R.size() && Paragraphs &&
         Paragraphs <= (R.size() - Setup) / 16;
}

llvm::Expected<llvm::ArrayRef<uint8_t>>
linuxKernelTypeBytes(const BinaryImage &Image) {
  if (!Image.isELF()) {
    if (Image.Arch == Arch::AArch64)
      return llvm::ArrayRef<uint8_t>(Image.Raw);
    return llvm::ArrayRef<uint8_t>();
  }
  llvm::ArrayRef<uint8_t> Result;
  for (const Section &S : Image.Sections) {
    if (S.Name != ".BTF")
      continue;
    if (!Result.empty() || !S.Size || S.Size != S.FileSz || S.isExecutable())
      return llvm::createStringError(
          "ambiguous or invalid kernel .BTF section");
    const uint8_t *Data = Image.readVA(S.VA, S.Size);
    if (!Data)
      return llvm::createStringError("unmapped kernel .BTF section");
    Result = {Data, size_t(S.Size)};
  }
  return Result;
}

} // namespace neverd

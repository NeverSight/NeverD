//===- LinuxKernelTypes.cpp - Kernel type containers
//-----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/loader/LinuxKernelTypes.h"

#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/Limits.h"
#include "neverd/loader/LinuxBoot.h"
#include "neverd/loader/LinuxKernelBuild.h"
#include "neverd/loader/LinuxKernelExports.h"
#include "neverd/loader/LinuxModuleImports.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/BinaryFormat/ELF.h"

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
    // A linked arm64 boot Image may merge the exception table or init
    // sections. The loader already verified the boot header before it
    // published kernel routine ABIs. A section name alone is not enough.
    if (Image.Arch == Arch::AArch64 && Image.AArch64LinuxKernel &&
        !Image.AArch64LinuxKernel->RoutineABIs.empty())
      return true;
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

static llvm::Expected<LinuxModuleBTFSections>
moduleBTFSections(const BinaryImage &Module) {
  LinuxModuleBTFSections Sections;
  for (const auto &S : Module.Sections) {
    if (S.Name != ".BTF" && S.Name != ".BTF.base")
      continue;
    auto &Data = S.Name == ".BTF" ? Sections.Split : Sections.Distilled;
    // A module's BTF may be non-allocated. A section-relative file span
    // identifies it even when several ET_REL sections have address zero.
    if (!Data.empty() || !S.Size || S.Type != llvm::ELF::SHT_PROGBITS ||
        S.isExecutable() || S.Size != S.FileSz ||
        !rangeInBounds(S.FileOff, S.FileSz, Module.Raw.size()))
      return llvm::createStringError("ambiguous or invalid module %s section",
                                     S.Name.c_str());
    Data = llvm::ArrayRef<uint8_t>(Module.Raw).slice(S.FileOff, S.Size);
  }
  return Sections;
}

static llvm::Expected<llvm::ArrayRef<uint8_t>>
conventionalBTF(llvm::Expected<LinuxModuleBTFSections> Sections) {
  if (!Sections)
    return Sections.takeError();
  if (!Sections->Distilled.empty())
    return llvm::createStringError(
        "distilled .BTF.base requires type relocation");
  return Sections->Split;
}

llvm::Expected<llvm::ArrayRef<uint8_t>>
linuxModuleTypeBytes(const BinaryImage &Module) {
  return conventionalBTF(moduleBTFSections(Module));
}

llvm::Expected<llvm::ArrayRef<uint8_t>>
linuxModuleTypeBytes(const BinaryImage &Module, const BinaryImage &Kernel) {
  return conventionalBTF(linuxModuleBTFSections(Module, Kernel));
}

llvm::Expected<LinuxModuleBTFSections>
linuxModuleBTFSections(const BinaryImage &Module, const BinaryImage &Kernel) {
  auto Info = linuxModuleInfo(Module);
  if (!Info)
    return llvm::createStringError("split BTF requires a Linux module");
  if (!isLinuxKernelTypeImage(Kernel) || Module.Arch != Kernel.Arch)
    return llvm::createStringError(
        "expected a matching base kernel architecture");
  auto Data = moduleBTFSections(Module);
  if (!Data)
    return Data.takeError();
  if (Data->Split.empty())
    return llvm::createStringError("module has no split .BTF section");
  auto Build = readLinuxKernelBuild(Kernel);
  if (!Build || Info->VersionMagic.split(' ').first != Build->Release)
    return llvm::createStringError(
        "cannot match module vermagic to the base kernel release");
  auto Versions =
      linuxModuleVersions(Module, limits::loader::kMaxLinuxModuleInfoRecords);
  if (!Versions)
    return Versions.takeError();
  if (!Versions->empty()) {
    llvm::StringMap<uint32_t> Required;
    for (auto [Name, Value] : *Versions)
      Required.try_emplace(Name, Value);
    for (const auto &Export : linuxKernelExports(Kernel)) {
      auto Match = Required.find(Export.Name);
      if (Export.Version && Match != Required.end() &&
          *Export.Version != Match->second)
        return llvm::createStringError(
            "base kernel export version mismatch for %s",
            Export.Name.str().c_str());
    }
  }
  return Data;
}

} // namespace neverd

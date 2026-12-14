//===- ELFARMProfile.cpp - AArch32 ELF processor profile ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "ELFARMProfile.h"

#include "llvm/Object/ELFObjectFile.h"
#include "llvm/Support/ARMAttributeParser.h"
#include "llvm/Support/ARMBuildAttributes.h"

namespace neverd::elf_loader {

namespace {

/// The architecture versions that exist only in the M profile.  The
/// profile attribute names the others' profile.
bool isMicrocontrollerArchitecture(unsigned Version) {
  using namespace llvm::ARMBuildAttrs;
  switch (Version) {
  case v6_M:
  case v6S_M:
  case v7E_M:
  case v8_M_Base:
  case v8_M_Main:
  case v8_1_M_Main:
    return true;
  default:
    return false;
  }
}

} // namespace

std::optional<InstructionMode>
readARMRequiredMode(const llvm::object::ObjectFile &Object) {
  const auto *ELF = llvm::dyn_cast<llvm::object::ELFObjectFileBase>(&Object);
  if (!ELF || !ELF->isLittleEndian())
    return std::nullopt;
  std::optional<llvm::StringRef> Contents;
  for (const llvm::object::ELFSectionRef Section : ELF->sections()) {
    if (Section.getType() != llvm::ELF::SHT_ARM_ATTRIBUTES)
      continue;
    auto Bytes = Section.getContents();
    // Two tables, or one that cannot be read, state nothing about the
    // processor.
    if (!Bytes || Contents) {
      if (!Bytes)
        llvm::consumeError(Bytes.takeError());
      return std::nullopt;
    }
    Contents = *Bytes;
  }
  if (!Contents)
    return std::nullopt;
  llvm::ARMAttributeParser Attributes;
  if (llvm::Error Error = Attributes.parse(
          llvm::arrayRefFromStringRef(*Contents), llvm::endianness::little)) {
    llvm::consumeError(std::move(Error));
    return std::nullopt;
  }
  using namespace llvm::ARMBuildAttrs;
  const auto Profile = Attributes.getAttributeValue(CPU_arch_profile);
  const auto Architecture = Attributes.getAttributeValue(CPU_arch);
  if ((Profile && *Profile == MicroControllerProfile) ||
      (Architecture && isMicrocontrollerArchitecture(*Architecture)))
    return InstructionMode::Thumb;
  return std::nullopt;
}

} // namespace neverd::elf_loader

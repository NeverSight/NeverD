//===- DWARFContexts.cpp - DWARF at the addresses of an image -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "DWARFContexts.h"

#include "neverd/loader/ELF/ELFObjectSections.h"

#include "llvm/DebugInfo/DWARF/DWARFContext.h"
#include "llvm/Object/ELFObjectFile.h"
#include "llvm/Support/Casting.h"

#include <utility>

using namespace neverd;

namespace {
/// Tells a DWARF reader where a load put the sections of an object.
class LoadedSections final : public llvm::LoadedObjectInfo {
public:
  explicit LoadedSections(std::vector<va_t> Addresses)
      : Addresses(std::move(Addresses)) {}

  uint64_t getSectionLoadAddress(
      const llvm::object::SectionRef &Section) const override {
    const uint64_t Index = Section.getIndex();
    return Index < Addresses.size() ? Addresses[Index] : 0;
  }

  std::unique_ptr<llvm::LoadedObjectInfo> clone() const override {
    return std::make_unique<LoadedSections>(Addresses);
  }

private:
  std::vector<va_t> Addresses;
};

template <typename ELFT>
std::vector<va_t>
sectionAddresses(const llvm::object::ELFObjectFile<ELFT> &Object) {
  auto Sections = Object.getELFFile().sections();
  if (!Sections) {
    llvm::consumeError(Sections.takeError());
    return {};
  }
  auto Addresses = elfObjectSectionAddresses<ELFT>(*Sections);
  if (!Addresses) {
    llvm::consumeError(Addresses.takeError());
    return {};
  }
  return std::move(*Addresses);
}
} // namespace

std::vector<va_t>
neverd::loadedSectionAddresses(const llvm::object::ObjectFile &Object) {
  using namespace llvm::object;
  if (!Object.isELF() || !Object.isRelocatableObject())
    return {};
  if (const auto *ELF = llvm::dyn_cast<ELF64LEObjectFile>(&Object))
    return sectionAddresses(*ELF);
  if (const auto *ELF = llvm::dyn_cast<ELF32LEObjectFile>(&Object))
    return sectionAddresses(*ELF);
  if (const auto *ELF = llvm::dyn_cast<ELF64BEObjectFile>(&Object))
    return sectionAddresses(*ELF);
  if (const auto *ELF = llvm::dyn_cast<ELF32BEObjectFile>(&Object))
    return sectionAddresses(*ELF);
  return {};
}

std::unique_ptr<llvm::DWARFContext>
neverd::openDWARF(const llvm::object::ObjectFile &Object) {
  std::vector<va_t> Addresses = loadedSectionAddresses(Object);
  if (Addresses.empty())
    return llvm::DWARFContext::create(Object);
  // The context resolves every relocation as it is made.
  const LoadedSections Sections(std::move(Addresses));
  return llvm::DWARFContext::create(
      Object, llvm::DWARFContext::ProcessDebugRelocations::Process, &Sections);
}

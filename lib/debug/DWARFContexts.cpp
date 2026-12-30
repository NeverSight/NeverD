//===- DWARFContexts.cpp - DWARF at the addresses of an image -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "DWARFContexts.h"

#include "neverd/loader/ELF/ELFObjectSections.h"

#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/DebugInfo/DWARF/DWARFContext.h"
#include "llvm/DebugInfo/DWARF/DWARFObject.h"
#include "llvm/DebugInfo/DWARF/DWARFRelocMap.h"
#include "llvm/DebugInfo/DWARF/DWARFSection.h"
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

/// Some units of an object's .debug_info, beside what the entries of a unit
/// refer to in its other sections.
class UnitRange final : public llvm::DWARFObject {
public:
  UnitRange(const llvm::DWARFObject &Whole, const llvm::DWARFSection &Info,
            uint64_t Begin, uint64_t End)
      : Whole(Whole), Info(Info), Begin(Begin) {
    Units.Data = Info.Data.slice(Begin, End);
    Units.Address = Info.Address + Begin;
  }

  bool isLittleEndian() const override { return Whole.isLittleEndian(); }
  uint8_t getAddressSize() const override { return Whole.getAddressSize(); }
  llvm::StringRef getFileName() const override { return Whole.getFileName(); }
  const llvm::object::ObjectFile *getFile() const override {
    return Whole.getFile();
  }
  void forEachInfoSections(
      llvm::function_ref<void(const llvm::DWARFSection &)> F) const override {
    F(Units);
  }
  llvm::StringRef getAbbrevSection() const override {
    return Whole.getAbbrevSection();
  }
  const llvm::DWARFSection &getLocSection() const override {
    return Whole.getLocSection();
  }
  const llvm::DWARFSection &getLoclistsSection() const override {
    return Whole.getLoclistsSection();
  }
  const llvm::DWARFSection &getLineSection() const override {
    return Whole.getLineSection();
  }
  llvm::StringRef getLineStrSection() const override {
    return Whole.getLineStrSection();
  }
  llvm::StringRef getStrSection() const override {
    return Whole.getStrSection();
  }
  const llvm::DWARFSection &getRangesSection() const override {
    return Whole.getRangesSection();
  }
  const llvm::DWARFSection &getRnglistsSection() const override {
    return Whole.getRnglistsSection();
  }
  const llvm::DWARFSection &getStrOffsetsSection() const override {
    return Whole.getStrOffsetsSection();
  }
  const llvm::DWARFSection &getAddrSection() const override {
    return Whole.getAddrSection();
  }
  std::optional<llvm::RelocAddrEntry> find(const llvm::DWARFSection &Section,
                                           uint64_t At) const override {
    return &Section == &Units ? Whole.find(Info, Begin + At)
                              : Whole.find(Section, At);
  }

private:
  const llvm::DWARFObject &Whole;
  const llvm::DWARFSection &Info;
  const uint64_t Begin;
  llvm::DWARFSection Units;
};

template <typename ELFT>
std::vector<va_t>
sectionAddresses(const llvm::object::ELFObjectFile<ELFT> &Object) {
  auto Sections = Object.getELFFile().sections();
  if (!Sections) {
    llvm::consumeError(Sections.takeError());
    return {};
  }
  auto Names = Object.getELFFile().getSectionStringTable(*Sections);
  if (!Names) {
    llvm::consumeError(Names.takeError());
    return {};
  }
  auto Addresses = elfObjectSectionAddresses<ELFT>(
      *Sections, Object.getELFFile().getHeader().e_machine, *Names);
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

std::unique_ptr<llvm::DWARFContext>
neverd::openDWARFUnits(const llvm::DWARFObject &Whole, uint64_t Begin,
                       uint64_t End) {
  const llvm::DWARFSection *Info = nullptr;
  unsigned Sections = 0;
  Whole.forEachInfoSections([&](const llvm::DWARFSection &Section) {
    Info = &Section;
    ++Sections;
  });
  if (Sections != 1 || Begin > End || End > Info->Data.size())
    return nullptr;
  return std::make_unique<llvm::DWARFContext>(
      std::make_unique<UnitRange>(Whole, *Info, Begin, End));
}

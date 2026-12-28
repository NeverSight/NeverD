//===- CompressedSections.cpp - Expand compressed ELF sections ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/debug/CompressedSections.h"

#include "neverd/Limits.h"
#include "neverd/debug/Limits.h"
#include "neverd/support/Inflate.h"
#include "neverd/support/Parallel.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Object/ELF.h"
#include "llvm/Support/MathExtras.h"

#ifdef NEVERD_DEBUG_ZSTD
#include <zstd.h>
#endif

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

namespace neverd {

namespace {

/// Expand \p Section into \p Out, which holds the size its compression header
/// states.
bool expandPayload(const CompressedSection &Section, uint8_t *Out) {
  switch (Section.Type) {
  case llvm::ELF::ELFCOMPRESS_ZLIB:
    return compression::inflateZlib(
        Section.Payload,
        llvm::MutableArrayRef<uint8_t>(Out, static_cast<size_t>(Section.Size)));
#ifdef NEVERD_DEBUG_ZSTD
  case llvm::ELF::ELFCOMPRESS_ZSTD: {
    const size_t Size = ZSTD_decompress(
        Out, Section.Size, Section.Payload.data(), Section.Payload.size());
    return !ZSTD_isError(Size) && Size == Section.Size;
  }
#endif
  default:
    return false;
  }
}

/// Expand every one of \p Sections into its place in the copy at \p Out, on
/// several threads where there is enough for them to do.
bool expandAll(llvm::ArrayRef<CompressedSection> Sections, uint8_t *Out) {
  std::vector<uint64_t> Work;
  uint64_t Total = 0;
  for (const CompressedSection &Section : Sections) {
    Work.push_back(Section.Payload.size());
    Total += Section.Payload.size();
  }
  if (Total < limits::debug::kParallelExpansionBytes || Sections.size() < 2 ||
      workerThreadCount() < 2)
    return llvm::all_of(Sections, [&](const CompressedSection &Section) {
      return expandPayload(Section, Out + Section.At);
    });
  std::atomic<bool> Expanded{true};
  parallelForEachWeighted(
      Work,
      [&](auto Claim, size_t Count) {
        for (size_t I = Claim(); I < Count; I = Claim())
          if (!expandPayload(Sections[I], Out + Sections[I].At))
            Expanded.store(false, std::memory_order_relaxed);
      },
      /*MinWorkItems=*/2);
  return Expanded.load(std::memory_order_relaxed);
}

/// Whether only ExpandedObject::expandLines() expands the section \p Name.
bool isLineSection(llvm::StringRef Name) {
  return Name == ".debug_line" || Name == ".debug_aranges";
}

/// Whether only ExpandedObject::expandLocations() expands the section \p Name.
bool isLocationSection(llvm::StringRef Name) {
  return Name == ".debug_loclists" || Name == ".debug_loc";
}

template <typename ELFT>
std::unique_ptr<ExpandedObject> expand(llvm::StringRef Bytes) {
  using Elf_Shdr = typename ELFT::Shdr;
  using Elf_Phdr = typename ELFT::Phdr;
  using Elf_Chdr = typename ELFT::Chdr;
  auto File = llvm::object::ELFFile<ELFT>::create(Bytes);
  if (!File) {
    llvm::consumeError(File.takeError());
    return nullptr;
  }
  auto Sections = File->sections();
  if (!Sections) {
    llvm::consumeError(Sections.takeError());
    return nullptr;
  }
  // Where each section goes, before the first is expanded: the copy is made
  // once, as large as it gets.
  std::vector<CompressedSection> Compressed, Lines, Locations;
  std::vector<std::pair<uint64_t, Elf_Shdr>> Headers;
  // The rest of what the file's headers name, which the copy holds in place.
  std::vector<llvm::StringRef> Plain;
  uint64_t End = Bytes.size();
  uint64_t Budget = limits::kMaxExpandedDebugSections;
  for (size_t Index = 0; Index < Sections->size(); ++Index) {
    const Elf_Shdr &Section = (*Sections)[Index];
    if (Section.sh_type == llvm::ELF::SHT_NOBITS)
      continue;
    if (!(Section.sh_flags & llvm::ELF::SHF_COMPRESSED)) {
      Plain.push_back(Bytes.substr(Section.sh_offset, Section.sh_size));
      continue;
    }
    auto Contents = File->getSectionContents(Section);
    if (!Contents) {
      llvm::consumeError(Contents.takeError());
      return nullptr;
    }
    if (Contents->size() < sizeof(Elf_Chdr))
      return nullptr;
    Elf_Chdr Header;
    std::memcpy(&Header, Contents->data(), sizeof(Header));
    // Alignment padding consumes the same bounded expansion budget.
    const uint64_t Alignment = std::max<uint64_t>(Header.ch_addralign, 1);
    const uint64_t At = llvm::alignTo(End, Alignment);
    const uint64_t Size = Header.ch_size;
    if (At < End || At - End > Budget || Size > Budget - (At - End))
      return nullptr;
    Budget -= At - End + Size;
    End = At + Size;
    auto Name = File->getSectionName(Section);
    if (!Name) {
      llvm::consumeError(Name.takeError());
      return nullptr;
    }
    (isLineSection(*Name)       ? Lines
     : isLocationSection(*Name) ? Locations
                                : Compressed)
        .push_back(
            {Header.ch_type, Contents->drop_front(sizeof(Header)), At, Size});
    Elf_Shdr Patched = Section;
    Patched.sh_offset = At;
    Patched.sh_size = Size;
    Patched.sh_addralign = Alignment;
    Patched.sh_flags = Section.sh_flags & ~uint64_t(llvm::ELF::SHF_COMPRESSED);
    Headers.emplace_back(File->getHeader().e_shoff + Index * sizeof(Elf_Shdr),
                         Patched);
  }
  if (Headers.empty() || End > std::numeric_limits<size_t>::max())
    return nullptr;
  auto Out = llvm::WritableMemoryBuffer::getNewUninitMemBuffer(
      static_cast<size_t>(End));
  if (!Out)
    return nullptr;
  auto *Copy = reinterpret_cast<uint8_t *>(Out->getBufferStart());
  const typename ELFT::Ehdr &Ehdr = File->getHeader();
  Plain.push_back(Bytes.take_front(sizeof(Ehdr)));
  Plain.push_back(
      Bytes.substr(Ehdr.e_phoff, uint64_t(Ehdr.e_phnum) * sizeof(Elf_Phdr)));
  Plain.push_back(
      Bytes.substr(Ehdr.e_shoff, Sections->size() * sizeof(Elf_Shdr)));
  for (llvm::StringRef Part : Plain)
    if (!Part.empty())
      std::memcpy(Copy + (Part.data() - Bytes.data()), Part.data(),
                  Part.size());
  // The header table keeps its place.
  for (const auto &[At, Header] : Headers)
    std::memcpy(Copy + At, &Header, sizeof(Header));
  if (!expandAll(Compressed, Copy))
    return nullptr;
  return std::make_unique<ExpandedObject>(std::move(Out), std::move(Lines),
                                          std::move(Locations));
}

} // namespace

void ExpandedObject::expand(const Sections &Held,
                            std::once_flag &Expanded) const {
  std::call_once(Expanded, [&] {
    auto *Bytes = reinterpret_cast<uint8_t *>(Copy->getBufferStart());
    for (const CompressedSection &Section : Held)
      if (!expandPayload(Section, Bytes + Section.At))
        std::memset(Bytes + Section.At, 0, static_cast<size_t>(Section.Size));
  });
}

std::unique_ptr<ExpandedObject>
expandCompressedSections(llvm::StringRef Bytes) {
  if (Bytes.size() < llvm::ELF::EI_NIDENT ||
      !Bytes.starts_with(llvm::ELF::ElfMagic))
    return nullptr;
  const bool Is64 = Bytes[llvm::ELF::EI_CLASS] == llvm::ELF::ELFCLASS64;
  const bool Little = Bytes[llvm::ELF::EI_DATA] == llvm::ELF::ELFDATA2LSB;
  if (Is64)
    return Little ? expand<llvm::object::ELF64LE>(Bytes)
                  : expand<llvm::object::ELF64BE>(Bytes);
  return Little ? expand<llvm::object::ELF32LE>(Bytes)
                : expand<llvm::object::ELF32BE>(Bytes);
}

} // namespace neverd

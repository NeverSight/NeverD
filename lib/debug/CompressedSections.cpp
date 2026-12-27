//===- CompressedSections.cpp - Expand compressed ELF sections ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/debug/CompressedSections.h"

#include "neverd/Limits.h"
#include "neverd/debug/Limits.h"
#include "neverd/support/Parallel.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Object/ELF.h"
#include "llvm/Support/MathExtras.h"

#include <zlib.h>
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

/// A compressed section: how it is compressed, its bytes in the file and the
/// place in the copy that they expand into.
struct CompressedSection {
  uint32_t Type;
  llvm::ArrayRef<uint8_t> Payload;
  uint64_t At;
  uint64_t Size;
};

/// Expand \p Section into \p Out, which holds the size its compression header
/// states.
bool expandPayload(const CompressedSection &Section, uint8_t *Out) {
  switch (Section.Type) {
  case llvm::ELF::ELFCOMPRESS_ZLIB: {
    uLongf Size = static_cast<uLongf>(Section.Size);
    const uLong Given = static_cast<uLong>(Section.Payload.size());
    return Size == Section.Size && Given == Section.Payload.size() &&
           uncompress(Out, &Size, Section.Payload.data(), Given) == Z_OK &&
           Size == Section.Size;
  }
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

template <typename ELFT>
std::unique_ptr<llvm::MemoryBuffer> expand(llvm::StringRef Bytes) {
  using Elf_Shdr = typename ELFT::Shdr;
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
  std::vector<CompressedSection> Compressed;
  std::vector<std::pair<uint64_t, Elf_Shdr>> Headers;
  uint64_t End = Bytes.size();
  uint64_t Budget = limits::kMaxExpandedDebugSections;
  for (size_t Index = 0; Index < Sections->size(); ++Index) {
    const Elf_Shdr &Section = (*Sections)[Index];
    if (!(Section.sh_flags & llvm::ELF::SHF_COMPRESSED) ||
        Section.sh_type == llvm::ELF::SHT_NOBITS)
      continue;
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
    Compressed.push_back(
        {Header.ch_type, Contents->drop_front(sizeof(Header)), At, Size});
    Elf_Shdr Patched = Section;
    Patched.sh_offset = At;
    Patched.sh_size = Size;
    Patched.sh_addralign = Alignment;
    Patched.sh_flags = Section.sh_flags & ~uint64_t(llvm::ELF::SHF_COMPRESSED);
    Headers.emplace_back(File->getHeader().e_shoff + Index * sizeof(Elf_Shdr),
                         Patched);
  }
  if (Compressed.empty() || End > std::numeric_limits<size_t>::max())
    return nullptr;
  auto Out = llvm::WritableMemoryBuffer::getNewUninitMemBuffer(
      static_cast<size_t>(End));
  if (!Out)
    return nullptr;
  auto *Copy = reinterpret_cast<uint8_t *>(Out->getBufferStart());
  std::memcpy(Copy, Bytes.data(), Bytes.size());
  uint64_t Filled = Bytes.size();
  for (const CompressedSection &Section : Compressed) {
    std::memset(Copy + Filled, 0, Section.At - Filled);
    Filled = Section.At + Section.Size;
  }
  // The header table lies inside the copied bytes, at its original place.
  for (const auto &[At, Header] : Headers)
    std::memcpy(Copy + At, &Header, sizeof(Header));
  if (!expandAll(Compressed, Copy))
    return nullptr;
  return Out;
}

} // namespace

std::unique_ptr<llvm::MemoryBuffer>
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

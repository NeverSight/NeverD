//===- ELFMIPSProcedures.cpp - MIPS ELF procedure descriptors ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Recover procedure entries from the .pdr records retained in linked images.
///
//===----------------------------------------------------------------------===//

#include "ELFLoaderDetail.h"

#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ELF/MIPSCodeMode.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallBitVector.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/BinaryFormat/ELF.h"

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

namespace neverd::elf_loader::detail {
namespace {

// An assembler .end emits eight target-order words even in ELF64. Only
// the first is a code address. The frame size is not a procedure length.
constexpr size_t DescriptorSize = 8 * sizeof(uint32_t);

bool ownsInstruction(const BinaryImage &Img, va_t Entry) {
  if (!Entry || Entry % sizeof(uint32_t) ||
      !Img.isFunctionEntryCandidateAt(Entry))
    return false;
  const Segment *Seg = Img.getSegmentFor(Entry);
  const Section *Sec = Img.getSectionFor(Entry);
  if (!Seg || !Sec || !Sec->isExecutable() || Sec->VA < Seg->VA ||
      Sec->FileOff < Seg->FileOff ||
      Sec->FileOff - Seg->FileOff != Sec->VA - Seg->VA)
    return false;
  return rangeInBounds(Entry - Sec->VA, sizeof(uint32_t), Sec->FileSz) &&
         rangeInBounds(Entry - Seg->VA, sizeof(uint32_t), Seg->FileSz);
}

void recordEntries(BinaryImage &Img, std::vector<uint32_t> &Entries) {
  // A linked table can contain duplicates and discarded contributions.
  // Preserve named entries and do not split a sized function in its middle.
  llvm::sort(Entries);
  Entries.erase(std::unique(Entries.begin(), Entries.end()), Entries.end());
  std::vector<std::pair<va_t, va_t>> Known;
  for (const Symbol &S : Img.Symbols)
    if (S.IsFunc && S.Addr != InvalidVA) {
      const va_t Size = S.Size && S.Size <= InvalidVA - S.Addr ? S.Size : 1;
      Known.emplace_back(S.Addr, S.Addr + Size);
    }
  llvm::sort(Known);
  auto It = Known.begin();
  va_t End = 0;
  for (va_t Entry : Entries) {
    while (It != Known.end() && It->first <= Entry) {
      End = std::max(End, It->second);
      ++It;
    }
    if (End <= Entry && ownsInstruction(Img, Entry))
      Img.Symbols.push_back(Symbol::makeFunc(Entry));
  }
}

} // namespace

template <typename ELFT>
llvm::Error collectMIPSProcedures(const llvm::object::ELFFile<ELFT> &ELF,
                                  llvm::ArrayRef<typename ELFT::Shdr> Sections,
                                  llvm::StringRef ShStrTab, BinaryImage &Img) {
  using namespace llvm::ELF;
  if (!mips::hasClassicProcedureMode(Img) || !ELF.getHeader().e_phnum)
    return llvm::Error::success();
  // The 32-bit address carries neither a high half nor evidence for
  // choosing between two mappings with identical low words.
  for (const auto &Seg : Img.Segments)
    if (Seg.isExecutable() &&
        !rangeInBounds(Seg.VA, Seg.Size, uint64_t{1} << 32))
      return llvm::Error::success();

  // A linker can retain multiple input tables. Index relocation owners
  // once, then consume each byte of descriptor data at most once.
  llvm::SmallBitVector Relocated(Sections.size());
  llvm::SmallVector<size_t, 1> Tables;
  for (auto [Index, SH] : llvm::enumerate(Sections)) {
    if ((SH.sh_type == SHT_REL || SH.sh_type == SHT_RELA) &&
        SH.sh_info < Sections.size() && SH.sh_size)
      Relocated.set(SH.sh_info);
    if (SH.sh_type != SHT_PROGBITS || SH.sh_flags || !SH.sh_size ||
        getSectionName<ELFT>(ShStrTab, SH) != ".pdr")
      continue;
    if (SH.sh_size % DescriptorSize ||
        (SH.sh_entsize && SH.sh_entsize != DescriptorSize))
      return llvm::make_error<llvm::StringError>(
          "elf: malformed MIPS .pdr record size",
          llvm::inconvertibleErrorCode());
    Tables.push_back(Index);
  }
  llvm::sort(Tables, [&](size_t A, size_t B) {
    return Sections[A].sh_offset < Sections[B].sh_offset;
  });
  std::vector<uint32_t> Entries;
  uint64_t End = 0;
  for (size_t Index : Tables) {
    if (Relocated.test(Index))
      continue;
    const auto &SH = Sections[Index];
    if (SH.sh_offset < End)
      return llvm::make_error<llvm::StringError>(
          "elf: overlapping MIPS .pdr tables", llvm::inconvertibleErrorCode());
    auto Bytes = ELF.getSectionContents(SH);
    if (!Bytes)
      return Bytes.takeError();
    End = uint64_t(SH.sh_offset) + SH.sh_size;
    for (size_t I = 0; I < Bytes->size(); I += DescriptorSize)
      Entries.push_back(readTargetEndian<uint32_t>(
          Bytes->data() + I, ELFT::Endianness == llvm::endianness::little));
  }
  if (!Entries.empty())
    recordEntries(Img, Entries);
  return llvm::Error::success();
}

#define INSTANTIATE(ELFT)                                                      \
  template llvm::Error collectMIPSProcedures<llvm::object::ELFT>(              \
      const llvm::object::ELFFile<llvm::object::ELFT> &,                       \
      llvm::ArrayRef<llvm::object::ELFT::Shdr>, llvm::StringRef,               \
      BinaryImage &);
INSTANTIATE(ELF32LE)
INSTANTIATE(ELF32BE)
INSTANTIATE(ELF64LE)
INSTANTIATE(ELF64BE)
#undef INSTANTIATE

} // namespace neverd::elf_loader::detail

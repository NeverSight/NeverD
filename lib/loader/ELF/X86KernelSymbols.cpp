//===- X86KernelSymbols.cpp - Linked x86 Linux kernel names ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read the kernel's own kallsyms data from a stripped ELF. Marker groups
/// constrain the count and length stream. The linker's _text and _etext
/// must agree with the ELF section, independently of table order and codec.

#include "../LinuxKallsyms.h"
#include "ELFLoaderDetail.h"

#include "neverd/loader/Limits.h"
#include "neverd/loader/LinuxKernelTypes.h"
#include "neverd/support/LoadProgress.h"
#include "neverd/support/ProloguePatterns.h"
#include "neverd/types/BTFTypeImport.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/MathExtras.h"

namespace neverd::elf_loader::detail {
namespace {
using namespace linux_kallsyms;
using namespace limits::loader;
using Bytes = llvm::ArrayRef<uint8_t>;

struct Label {
  std::string Name;
  char Type;
  bool HasDefinition = false;
  va_t Address = 0;
  bool text() const { return llvm::StringRef("TtWw").contains(Type); }
};

enum class Encoding { Absolute, Relative, AbsolutePerCPU, PCRelative };
struct AddressTable {
  const uint8_t *Words;
  va_t Base;
  Encoding Kind;
  unsigned Width;

  std::optional<va_t> address(size_t I) const {
    if (Width == 8)
      return readLE<uint64_t>(Words + I * 8);
    const auto Word = readLE<uint32_t>(Words + I * 4);
    if (Kind == Encoding::Absolute)
      return Word;
    if (Kind == Encoding::PCRelative) {
      va_t PC = Base + I * 4;
      int64_t Delta = int32_t(Word);
      if (Delta < 0 ? PC < uint64_t(-Delta) : PC > InvalidVA - Delta)
        return std::nullopt;
      return PC + Delta;
    }
    // CONFIG_KALLSYMS_ABSOLUTE_PERCPU uses nonnegative words for
    // absolute per-CPU values and negative ones for base - 1 - word.
    if (Kind == Encoding::AbsolutePerCPU && int32_t(Word) >= 0)
      return Word;
    const uint32_t Offset = Kind == Encoding::AbsolutePerCPU ? ~Word : Word;
    if (Base > InvalidVA - Offset)
      return std::nullopt;
    return Base + Offset;
  }
};

struct Reader {
  const Section &Text, &Rodata;
  Bytes Data;
  unsigned Word;
  const LoadProgress &Progress;
  unsigned Attempts = 0;

  bool addresses(std::vector<Label> &Symbols, size_t Start, size_t End,
                 size_t CountAt, size_t IndexEnd, unsigned Alignment,
                 bool Indexed) const {
    const auto Count = Symbols.size();
    const auto OffsetSize = llvm::alignTo(4 * Count, Alignment);
    llvm::SmallVector<AddressTable, 6> Tables;
    auto Relative = [&](size_t At) {
      const auto *Offsets = Data.data() + At;
      const va_t Base = readPtr(Offsets + OffsetSize, Word == 8);
      if (Base != Text.VA)
        return;
      Tables.push_back({Offsets, Base, Encoding::Relative, 4});
      Tables.push_back({Offsets, Base, Encoding::AbsolutePerCPU, 4});
    };
    auto Absolute = [&](size_t At) {
      Tables.push_back({Data.data() + At, 0, Encoding::Absolute, Word});
    };

    // Older kernels place the address vector before the count, sometimes
    // with a permutation between the markers and token dictionary.
    if (Alignment == Word) {
      if (CountAt >= OffsetSize + Word)
        Relative(CountAt - OffsetSize - Word);
      if (CountAt >= Count * Word)
        Absolute(CountAt - Count * Word);
    }
    // Later writers put the offsets after the token index and finish with
    // 24-bit name-order indices. PC-relative words have no shared base.
    if (!Indexed) {
      auto Sequence = [&](size_t Span) {
        return Span <= Data.size() - IndexEnd &&
               validNameIndex(Data.drop_front(IndexEnd + Span), Count);
      };
      if (Alignment == Word && Sequence(OffsetSize + Word))
        Relative(IndexEnd);
      if (Alignment == Word && Sequence(Count * Word))
        Absolute(IndexEnd);
      if (Alignment == Compact.Alignment && Sequence(Count * 4))
        Tables.push_back({Data.data() + IndexEnd, Rodata.VA + IndexEnd,
                          Encoding::PCRelative, 4});
    }
    bool Found = false;
    for (const auto &T : Tables) {
      if (T.address(Start) != Text.VA ||
          T.address(End) != Text.VA + Text.FileSz)
        continue;
      va_t Prior = 0;
      bool Different = false;
      size_t I = 0;
      for (; I < Count; ++I) {
        const auto A = T.address(I);
        if (!A || *A < Prior || (Word == 4 && *A > UINT32_MAX))
          break;
        Prior = *A;
        if (Found)
          Different |= Symbols[I].Address != *A;
        else
          Symbols[I].Address = *A;
      }
      if (I != Count)
        continue;
      if (Different)
        return false;
      Found = true;
    }
    return Found;
  }

  std::vector<Label> decode(const Tokens &Dictionary, const NameTable &Table,
                            unsigned Alignment, size_t IndexEnd, bool Indexed,
                            bool Extended, bool &HighBit) const {
    const size_t Count = readLE<uint32_t>(&Data[Table.CountOffset]);
    const size_t Names = Table.CountOffset + Alignment;
    const auto Input = Data.take_front(Table.Markers);
    size_t Pos = Names, Expanded = 0;
    std::optional<size_t> Start, End;
    std::vector<Label> Symbols;
    Symbols.reserve(Count);
    KernelName Name;
    for (size_t I = 0; I < Count; ++I) {
      if (I % MarkerStride == 0) {
        Progress.check();
        const auto Offset =
            readLE<uint32_t>(&Data[Table.Markers + I / MarkerStride * 4]);
        if (Offset != Pos - Names)
          return {};
      }
      if (Pos >= Input.size())
        return {};
      HighBit |= (Input[Pos] & 0x80) != 0;
      auto Encoded = nextEncodedName(Input, Pos, Extended);
      Name.clear();
      if (!expandName(Encoded, Dictionary, Name) ||
          !llvm::isAlpha(Name.front()) ||
          !llvm::all_of(Name,
                        [](unsigned char C) { return C > 32 && C < 127; }))
        return {};
      Expanded += Name.size();
      if (Expanded > kMaxLinuxKernelNameBytes)
        return {};
      if (Name == "T_text" || Name == "T_etext") {
        auto &Anchor = Name == "T_text" ? Start : End;
        if (Anchor)
          return {};
        Anchor = I;
      }
      Symbols.push_back({Name.str().drop_front().str(), Name.front()});
    }
    if (!Start || !End || *Start >= *End ||
        llvm::alignTo(Pos, Alignment) != Table.Markers ||
        llvm::any_of(Input.drop_front(Pos), [](uint8_t C) { return C != 0; }) ||
        !addresses(Symbols, *Start, *End, Table.CountOffset, IndexEnd,
                   Alignment, Indexed))
      return {};
    return Symbols;
  }

  std::vector<Label> names(const Tokens &Dictionary, size_t Limit,
                           Layout Format, size_t IndexEnd,
                           size_t SequenceBytes) {
    for (const auto &T : nameTables(Data, Limit, Format)) {
      const size_t Count = readLE<uint32_t>(&Data[T.CountOffset]);
      if (Count > kMaxLinuxKernelSymbols ||
          Count > (T.Markers - T.CountOffset - Format.Alignment) / 2)
        continue;
      if (SequenceBytes &&
          llvm::alignTo(3 * Count, Format.Alignment) != SequenceBytes)
        continue;
      if (Attempts >= kMaxLinuxKernelSymbolCandidates)
        break;
      ++Attempts;
      if (SequenceBytes &&
          !validPaddedIndex(Data.slice(Limit, SequenceBytes), Count))
        continue;
      bool HighBit = false;
      auto Found = decode(Dictionary, T, Format.Alignment, IndexEnd,
                          SequenceBytes, true, HighBit);
      if (Found.empty() && HighBit && !SequenceBytes &&
          Format.Alignment == Word)
        Found = decode(Dictionary, T, Format.Alignment, IndexEnd, false, false,
                       HighBit);
      if (!Found.empty())
        return Found;
    }
    return {};
  }

  std::vector<Label> read() {
    const auto File = llvm::toStringRef(Data);
    const auto Native = Word == 8 ? Standard : Compact;
    Tokens Dictionary;
    std::vector<Label> Result;
    unsigned Dictionaries = 0;
    for (size_t I = 8; I + 512 <= Data.size(); I += 4) {
      if ((I & 0xffff) == 0)
        Progress.check();
      if (!possibleTokenIndex(Data.data() + I))
        continue;
      const auto Start = readTokens(File, I, Dictionary);
      if (!Start || *Start < 8)
        continue;
      if (++Dictionaries > kMaxLinuxKernelSymbolCandidates)
        return {};
      std::vector<Label> Found;
      const bool Aligned = !(*Start % Word) && !(I % Word);
      if (Aligned && Word == 8)
        Found = names(Dictionary, *Start, Standard, I + 512, 0);
      if (Found.empty())
        Found = names(Dictionary, *Start, Compact, I + 512, 0);
      if (Aligned && Found.empty())
        visitNameIndices(Data, *Start, Word, [&](size_t Sequence, size_t Size) {
          Found = names(Dictionary, Sequence, Native, I + 512, Size);
          return !Found.empty() || Attempts >= kMaxLinuxKernelSymbolCandidates;
        });
      if (!Found.empty()) {
        if (!Result.empty())
          return {}; // Two independently valid tables cannot select one owner.
        Result = std::move(Found);
      }
    }
    return Result;
  }
};

// GKI builds can omit the mcount boundaries and localize even externally
// callable code. BTF has no addresses and some producers mark every FUNC
// static. Require exactly one definition and one label of the same name.
void markDefinitions(const BinaryImage &Image,
                     llvm::MutableArrayRef<Label> Labels,
                     const LoadProgress &Progress) {
  const auto *Section = Image.getSectionByName(".BTF");
  if (!Section || Section->Type != llvm::ELF::SHT_PROGBITS ||
      !Section->isReadable() || Section->isWritable())
    return;
  auto Data = linuxKernelTypeBytes(Image);
  if (!Data) {
    llvm::consumeError(Data.takeError());
    return;
  }
  auto Index = types::indexBTFIntegerCalls(*Data, Image.getPointerSize());
  if (!Index) {
    llvm::consumeError(Index.takeError());
    return;
  }

  // Keep the first occurrence even after a collision. A later local, weak
  // or non-text label disqualifies that spelling at every address.
  std::vector<Label *> First(types::btfTypeCount(**Index));
  size_t Visited = 0;
  for (auto &L : Labels) {
    if (Visited++ % MarkerStride == 0)
      Progress.check();
    uint32_t ID;
    if (types::btfDefinitionName(**Index, L.Name, &ID).empty())
      continue;
    if (First[ID]) {
      First[ID]->HasDefinition = false;
      continue;
    }
    First[ID] = &L;
    L.HasDefinition = L.Type == 'T' || L.Type == 't';
  }
}

// Keep labels with no independent function evidence. None of the entry
// checks below establishes a body length or a new module export.
void publish(BinaryImage &Image, const Section &Text,
             std::vector<Label> &Labels, const LoadProgress &Progress) {
  llvm::DenseMap<llvm::StringRef, va_t> Exports;
  for (const auto &E : Image.Exports)
    if (Text.contains(E.Addr))
      Exports.try_emplace(E.Name, E.Addr);
  va_t First = 0, Limit = 0;
  bool Agrees = Exports.empty();
  for (const auto &L : Labels) {
    if (L.Name == "__start_mcount_loc")
      First = L.Address;
    if (L.Name == "__stop_mcount_loc")
      Limit = L.Address;
    if (L.Type != 'T' && L.Type != 'W')
      continue;
    if (auto I = Exports.find(L.Name); I != Exports.end()) {
      if (I->second != L.Address)
        return;
      Agrees = true;
    }
  }
  if (!Agrees)
    return;

  const auto Word = Image.getPointerSize();
  llvm::DenseSet<va_t> Probes;
  if (First && Limit > First && First % Word == 0 && Limit % Word == 0 &&
      (Limit - First) / Word <= kMaxLinuxKernelSymbols) {
    if (const auto *Table = Image.readVA(First, Limit - First))
      for (size_t At = 0; At < Limit - First; At += Word) {
        auto Site = readPtr(Table + At, Word == 8);
        if (Text.contains(Site))
          Probes.insert(Site);
      }
  }
  markDefinitions(Image, Labels, Progress);
  Image.Symbols.reserve(Image.Symbols.size() + Labels.size());
  const Label *Prefix = nullptr;
  size_t Visited = 0;
  for (auto &L : Labels) {
    if ((Visited++ % MarkerStride) == 0)
      Progress.check();
    if (!L.text()) {
      // Absolute per-CPU offsets are not linked virtual addresses.
      if (llvm::StringRef("RrDdBbVv").contains(L.Type) &&
          Image.containsVA(L.Address))
        Image.addSymbol(L.Name, L.Address);
      continue;
    }
    if (!Text.contains(L.Address))
      continue;
    llvm::StringRef Name(L.Name);
    if (Name.starts_with("__pfx_")) {
      Prefix = &L;
      continue;
    }
    if (auto I = Exports.find(Name);
        I != Exports.end() && I->second == L.Address)
      continue;
    const auto *Code = Image.readVA(L.Address, 4);
    const bool Callable =
        Name != "_text" && Name != "_stext" &&
        ((Prefix && L.Address > Prefix->Address &&
          L.Address - Prefix->Address <= 64 &&
          llvm::StringRef(Prefix->Name).drop_front(6) == Name) ||
         Probes.contains(L.Address) || Name == "__fentry__" ||
         (Code && x86BranchTargetMarkerLength(Code, 4)) ||
         (L.HasDefinition && Image.isCodeRange(L.Address, 1)));
    Image.addSymbol(Name, L.Address, 0, Callable);
  }
}
} // namespace

void readX86KernelSymbols(BinaryImage &Image, const LoadProgress &Progress) {
  const Section *Text = nullptr, *Rodata = nullptr;
  for (const auto &S : Image.Sections) {
    auto **Slot = S.Name == ".text"     ? &Text
                  : S.Name == ".rodata" ? &Rodata
                                        : nullptr;
    if (!Slot)
      continue;
    if (*Slot || S.Type != llvm::ELF::SHT_PROGBITS || !S.Size ||
        S.Size != S.FileSz || S.VA > InvalidVA - S.Size)
      return;
    *Slot = &S;
  }
  if (!Text || !Text->isExecutable() || Text->isWritable() ||
      !Image.readVA(Text->VA, Text->FileSz) || !Rodata ||
      Rodata->isExecutable() || Rodata->Size > kMaxLinuxBootKernelBytes)
    return;
  const auto *Data = Image.readVA(Rodata->VA, Rodata->FileSz);
  if (!Data)
    return;
  Reader R{*Text, *Rodata, Bytes(Data, size_t(Rodata->Size)),
           Image.getPointerSize(), Progress};
  auto Labels = R.read();
  if (!Labels.empty())
    publish(Image, *Text, Labels, Progress);
}
} // namespace neverd::elf_loader::detail

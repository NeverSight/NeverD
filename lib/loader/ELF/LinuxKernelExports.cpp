//===- LinuxKernelExports.cpp - Linked Linux kernel export tables
//----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read Linux module export tables from kernel ELFs and flat arm64 images.
/// The kernel_symbol layout lives in include/linux/export-internal.h.
//===----------------------------------------------------------------------===//

#include "neverd/loader/LinuxKernelExports.h"

#include "../AArch64LinuxKallsyms.h"
#include "ELFLoaderDetail.h"

#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/Limits.h"
#include "neverd/loader/LinuxKernelConfig.h"
#include "neverd/loader/LinuxModuleImports.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/types/BTFTypeImport.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Object/ELF.h"
#include "llvm/Support/Endian.h"

#include <algorithm>

namespace neverd {
namespace {

std::optional<llvm::StringRef> exportString(LinuxExportRegion Names, va_t VA) {
  if (VA < Names.VA || VA - Names.VA >= Names.Bytes.size())
    return std::nullopt;
  const size_t Index = VA - Names.VA;
  // KSYM_NAME_LEN includes the terminator. Merged ELF strings may be
  // suffixes of other names and need not follow a zero byte.
  constexpr size_t NameSize = 512;
  const llvm::StringRef Tail(
      reinterpret_cast<const char *>(Names.Bytes.data() + Index),
      std::min<size_t>(NameSize, Names.Bytes.size() - Index));
  const auto End = Tail.find('\0');
  if (End == llvm::StringRef::npos)
    return std::nullopt;
  return Tail.take_front(End);
}

bool validName(llvm::StringRef Name) {
  return !Name.empty() && llvm::all_of(Name, [](char C) {
    return llvm::isAlnum(C) || C == '_';
  });
}

// A record consists of the exported value, name and namespace. PREL32 uses
// each field's own address. i386 can instead store absolute 32-bit pointers.
constexpr size_t Record = 3 * sizeof(uint32_t);

// Linux v3.18 include/linux/export.h uses two native pointers. An arm64
// Image may be loaded away from _text, including at a base of zero.
struct ExportLayout {
  enum Encoding { Relative32, Absolute32, Arm64Pointers } Kind;
  va_t LinkedText = 0;
  uint64_t ImageSize = 0;
  bool InlineArm64CRC = false;
};

bool readTable(const BinaryImage &Image, const Section &Table,
               const Section &Strings, const Section *Text, ExportLayout Layout,
               const Section *Versions, std::vector<LinuxKernelExport> &Entries,
               LinuxExportReader Read) {
  const bool Pointers = Layout.Kind == ExportLayout::Arm64Pointers;
  const unsigned Word = Pointers ? 8 : 4;
  const unsigned VersionWidth = Layout.InlineArm64CRC ? 4 : Word;
  const size_t Stride = Pointers ? 2 * Word : Record;
  if (Table.Type != llvm::ELF::SHT_PROGBITS || Table.isExecutable() ||
      Table.Size != Table.FileSz || Table.Size % Stride ||
      Table.Size / Stride > Strings.Size ||
      Table.Size / Stride >
          limits::loader::kMaxLinuxKernelSymbols - Entries.size())
    return false;
  const auto Symbols = Read(Table);
  const auto Names = Read(Strings);
  if (Symbols.Bytes.size() != Table.Size || Symbols.VA % Word ||
      Symbols.VA > InvalidVA - Table.Size ||
      Names.Bytes.size() != Strings.Size || Names.VA > InvalidVA - Strings.Size)
    return false;
  const uint8_t *CRCs = nullptr;
  if (Versions && Versions->Size) {
    if (Versions->Type != llvm::ELF::SHT_PROGBITS || Versions->isExecutable() ||
        Versions->Size != Versions->FileSz ||
        Versions->Size != Table.Size / Stride * VersionWidth)
      return false;
    auto Values = Read(*Versions);
    if (Values.VA % VersionWidth || Values.Bytes.size() != Versions->Size)
      return false;
    CRCs = Values.Bytes.data();
  }
  const auto Reference = [&](uint64_t At) -> va_t {
    if (Pointers) {
      const auto Linked = readLE<uint64_t>(Symbols.Bytes.data() + At);
      if (Linked < Layout.LinkedText ||
          Linked - Layout.LinkedText >= Layout.ImageSize)
        return InvalidVA;
      return Image.Base + (Linked - Layout.LinkedText);
    }
    const auto Value = readLE<uint32_t>(Symbols.Bytes.data() + At);
    if (Layout.Kind == ExportLayout::Absolute32)
      return Value;
    const int64_t Delta = static_cast<int32_t>(Value);
    const va_t Base = Symbols.VA + At;
    if (Delta < 0 ? Base < uint64_t(-Delta)
                  : InvalidVA - Base < uint64_t(Delta))
      return InvalidVA;
    return Base + Delta;
  };
  const auto PerCPU = Layout.Kind == ExportLayout::Relative32 && !Text
                          ? linuxX86PerCPU(Image)
                          : std::nullopt;
  llvm::StringRef Previous;
  for (uint64_t At = 0; At < Table.Size; At += Stride) {
    auto Address = Reference(At);
    if (Address == InvalidVA && PerCPU) {
      // A PREL32 value from the top of the address space can cross
      // zero to refer to an offset in the dedicated per-CPU segment.
      // Neither the string fields nor other values can use this rule.
      const va_t Offset =
          Symbols.VA + At + readLE<int32_t>(Symbols.Bytes.data() + At);
      if (Offset < PerCPU->Storage->Size)
        Address = Offset;
    }
    if (Pointers && Address == InvalidVA)
      return false;
    const auto Name = exportString(Names, Reference(At + Word));
    // asm-generic/export.h in 6.1 emits a literal zero for assembly
    // exports, including on PREL32 targets.
    llvm::StringRef Namespace;
    if (!Pointers && readLE<uint32_t>(Symbols.Bytes.data() + At + 8)) {
      const auto Space = exportString(Names, Reference(At + 8));
      if (!Space)
        return false;
      Namespace = *Space;
    }
    if (!Name || *Name <= Previous || !validName(*Name))
      return false;
    Previous = *Name;
    // A single table mixes functions, objects and per-CPU offsets.
    // Only ordinary mapped .text is evidence of a callable address.
    if (Text) {
      if (!Text->contains(Address))
        continue;
      const unsigned Width = Image.Arch == Arch::AArch64 ? 4 : 1;
      if (Address % Width ||
          !rangeInBounds(Address - Text->VA, Width, Text->FileSz))
        return false;
    }
    std::optional<uint32_t> Version;
    if (CRCs) {
      const auto *Slot = CRCs + At / Stride * VersionWidth;
      // Early Kbuild stored each u32 CRC in an unsigned long.
      if (VersionWidth == 8 && readLE<uint32_t>(Slot + 4))
        return false;
      Version = readLE<uint32_t>(Slot);
    }
    Entries.push_back({*Name, Address, Version, Namespace});
  }
  return true;
}

// With CONFIG_KALLSYMS_ALL disabled the kernel can omit the linker labels.
// The v6.1+ arm64 layout still places the two sorted kernel_symbol ranges,
// their parallel CRC arrays and the merged string pool consecutively.
struct FlatTables {
  va_t Begin, Split, End, Strings;
};

std::optional<FlatTables> checkFlatRun(const BinaryImage &Image,
                                       const AArch64LinuxKernelMetadata &Meta,
                                       llvm::ArrayRef<uint8_t> Bytes,
                                       size_t Begin, size_t End,
                                       size_t Strings) {
  const auto [Base, Limit] = Meta.ReadOnlyData;
  const LinuxExportRegion Names{Strings, Bytes.drop_front(Strings)};
  llvm::DenseSet<llvm::StringRef> Seen;
  std::vector<std::pair<size_t, size_t>> Uses;
  auto Spelling = [&](size_t Field) -> std::optional<llvm::StringRef> {
    const size_t At = Field + readLE<uint32_t>(Bytes.data() + Field);
    auto Name = exportString(Names, At);
    if (Name)
      Uses.emplace_back(At, At + Name->size() + 1);
    return Name;
  };
  llvm::StringRef Previous;
  size_t Split = 0, Text = 0;
  for (size_t At = Begin; At != End; At += Record) {
    const auto Name = Spelling(At + 4);
    if (!Name || !validName(*Name) || !Seen.insert(*Name).second ||
        (readLE<uint32_t>(Bytes.data() + At + 8) && !Spelling(At + 8)))
      return std::nullopt;
    if (*Name < Previous) {
      // Each table must independently exhibit ordered, named text entries.
      if (Split || Text < 2)
        return std::nullopt;
      Split = At;
      Text = 0;
    }
    Previous = *Name;
    const int64_t Delta = readLE<int32_t>(Bytes.data() + At);
    const auto VA = Base + At;
    if (Delta < 0 ? VA < uint64_t(-Delta) : InvalidVA - VA < uint64_t(Delta))
      return std::nullopt;
    const auto Address = VA + Delta;
    const auto *Owner = Image.getSegmentFor(Address);
    if (!Owner || (Address >= Base + Begin && Address < Base + Strings))
      return std::nullopt;
    if (Owner->isExecutable() && (Address < Base || Address >= Limit)) {
      if (!Meta.supportsTextLabel(Address, *Name, 4))
        return std::nullopt;
      ++Text;
    }
  }
  if (!Split || Text < 2)
    return std::nullopt;
  // Cover the entire pool from the byte following the CRCs. Suffix sharing
  // is legal, a hole between referenced strings is not.
  llvm::sort(Uses);
  size_t Covered = Strings;
  for (const auto &[First, Last] : Uses) {
    if (First > Covered)
      return std::nullopt;
    Covered = std::max(Covered, Last);
  }
  return FlatTables{Base + Begin, Base + Split, Base + End, Base + Strings};
}

struct Tables {
  const Section *Names = nullptr, *Public = nullptr, *GPL = nullptr;
  const Section *PublicCRC = nullptr, *GPLCRC = nullptr, *Text = nullptr;
  std::optional<va_t> FlatLinkBase;
  std::pair<va_t, uint64_t> FlatRelocations{};

  bool fromELF(const BinaryImage &Image) {
    for (const auto &S : Image.Sections) {
      const Section **Slot = S.Name == ".text"               ? &Text
                             : S.Name == "__ksymtab_strings" ? &Names
                             : S.Name == "__ksymtab"         ? &Public
                             : S.Name == "__ksymtab_gpl"     ? &GPL
                             : S.Name == "__kcrctab"         ? &PublicCRC
                             : S.Name == "__kcrctab_gpl"     ? &GPLCRC
                                                             : nullptr;
      if (!Slot)
        continue;
      if (*Slot)
        return false;
      *Slot = &S;
    }
    return Names && !Names->isExecutable() &&
           Names->Type == llvm::ELF::SHT_PROGBITS && Names->Size &&
           Names->Size == Names->FileSz && (Public || GPL);
  }

  // A flat Image has no section table. The linker still delimits both
  // runs of kernel_symbol records and both parallel arrays of versions.
  bool fromFlat(const AArch64LinuxKernelMetadata &Meta, Section (&Storage)[5]) {
    const auto [Start, End] = Meta.ReadOnlyData;
    const auto &M = Meta.ExportBoundaries;
    auto Last = Start;
    auto Range = [&](unsigned I, const char *Name, const Section *&Out) {
      auto Begin = M.find(std::string("__start___") + Name);
      auto Stop = M.find(std::string("__stop___") + Name);
      if (Begin == M.end() || Stop == M.end())
        return Begin == M.end() && Stop == M.end();
      if (Begin->second < Last || Stop->second < Begin->second ||
          Stop->second > End)
        return false;
      auto &S = Storage[I];
      S.Type = llvm::ELF::SHT_PROGBITS;
      S.VA = Begin->second;
      Last = Stop->second;
      S.Size = S.FileSz = Last - S.VA;
      Out = &S;
      return true;
    };
    if (Start >= End || !Range(0, "ksymtab", Public) ||
        !Range(1, "ksymtab_gpl", GPL) || !Range(2, "kcrctab", PublicCRC) ||
        !Range(3, "kcrctab_gpl", GPLCRC) || Last >= End || (!Public && !GPL))
      return false;
    auto &S = Storage[4];
    S.Type = llvm::ELF::SHT_PROGBITS;
    S.VA = Last;
    S.Size = S.FileSz = End - Last;
    Names = &S;
    FlatLinkBase = Meta.LinkedTextBase;
    FlatRelocations = Meta.BootRelocations;
    return true;
  }

  // Before PREL32, relocatable arm64 Images could contain *zeroes* in
  // every export and version slot. The linker need not sort the RELAs.
  // Materialize only the confirmed table bytes, in one pass, without
  // modifying the Image or making an index of all the kernel's pointers.
  bool relocatePairs(const BinaryImage &Image, ExportLayout &Layout,
                     std::vector<uint8_t> &Values) const {
    const auto [Table, Bytes] = FlatRelocations;
    constexpr size_t RelaBytes = 24;
    if (!Public || !GPL || Public->VA < Image.Base || Public->VA % 8 ||
        Table % 8 || Table < Names->VA + Names->Size || Bytes % RelaBytes ||
        Bytes / RelaBytes > limits::loader::kMaxLinuxKernelSymbols ||
        Table > InvalidVA - Bytes || Image.hasBytePatchIn(Table, Bytes))
      return false;
    const va_t Start = Public->VA;
    auto Next = Start;
    for (const auto *S : {Public, GPL}) {
      if (S->VA != Next || S->Size % 16)
        return false;
      Next += S->Size;
    }
    if (Next == Start ||
        (Next - Start) / 16 > limits::loader::kMaxLinuxKernelSymbols)
      return false;
    const bool Versions =
        (PublicCRC && PublicCRC->Size) || (GPLCRC && GPLCRC->Size);
    const auto PairsEnd = Next;
    const bool InlineCRC = Versions && Names->VA - Next == (Next - Start) / 4;
    for (const auto &[Exports, CRC] :
         {std::pair{Public, PublicCRC}, std::pair{GPL, GPLCRC}}) {
      if (!CRC) {
        if (Versions)
          return false;
        continue;
      }
      if (CRC->VA != Next ||
          (Versions && CRC->Size != Exports->Size / (InlineCRC ? 4 : 2)))
        return false;
      Next += CRC->Size;
    }
    if (Next != Names->VA || Next - Image.Base > Layout.ImageSize ||
        Image.hasBytePatchIn(Start, Next - Start))
      return false;
    const auto *Records = Image.readVA(Table, Bytes);
    const auto *Slots = Image.readVA(Start, Next - Start);
    if (!Records || !Slots)
      return false;
    const va_t First = Layout.LinkedText + (Start - Image.Base);
    const va_t Last = Layout.LinkedText + (Next - Image.Base);
    Values.assign(Next - Start, 0xff);
    const auto Relocated = (InlineCRC ? PairsEnd : Next) - Start;
    size_t Remaining = Relocated / 8;
    llvm::SmallDenseSet<va_t, 4> ZeroCRCs;
    for (uint64_t I = 0; I < Bytes; I += RelaBytes) {
      const va_t Field = readLE<uint64_t>(Records + I);
      if (Field >= Last || (Field < First && First - Field >= 8))
        continue;
      if (Field < First)
        return false;
      const auto Index = Field - First;
      const auto Info = readLE<uint64_t>(Records + I + 8);
      const auto Value = readLE<uint64_t>(Records + I + 16);
      if (Index >= Relocated) {
        // An unresolved weak __crc_ symbol may leave an ABS32 against
        // STN_UNDEF. The early RELATIVE loop ignores it. Only a unique
        // zero-to-zero record at an exact u32 boundary is harmless.
        if (Field % 4 || (Index - Relocated) % 4 ||
            Info != llvm::ELF::R_AARCH64_ABS32 || Value ||
            readLE<uint32_t>(Slots + Index) || !ZeroCRCs.insert(Field).second)
          return false;
        continue;
      }
      if (Index % 8 || Field % 8 || Info != llvm::ELF::R_AARCH64_RELATIVE)
        return false;
      const auto Prior = readLE<uint64_t>(Slots + Index);
      auto *Dest = Values.data() + Index;
      if (Value == InvalidVA || (Prior && Prior != Value) ||
          readLE<uint64_t>(Dest) != InvalidVA)
        return false;
      llvm::support::endian::write64le(Dest, Value);
      --Remaining;
    }
    if (Remaining)
      return false;
    if (InlineCRC) {
      // Linux v4.14 include/linux/export.h: a .long can also be a signed
      // reference under MODULE_REL_CRCS. Only accept direct CRCs from a
      // versioned kernel with a readable, consistent embedded configuration.
      auto Config = readLinuxKernelConfig(Image);
      if (!Config) {
        llvm::consumeError(Config.takeError());
        return false;
      }
      if (!*Config || (*Config)->Options.lookup("CONFIG_MODVERSIONS") != "y")
        return false;
      const auto &Options = (*Config)->Options;
      auto Relative = Options.find("CONFIG_MODULE_REL_CRCS");
      if (Relative != Options.end() && Relative->second != "n")
        return false;
      std::copy(Slots + Relocated, Slots + Values.size(),
                Values.begin() + Relocated);
      Layout.InlineArm64CRC = true;
    }
    return true;
  }

  std::vector<LinuxKernelExport>
  read(const BinaryImage &Image, bool TextOnly,
       LinuxExportReader Resolve = nullptr) const {
    std::vector<uint8_t> Values;
    auto Region = [&](const Section &S) -> LinuxExportRegion {
      if (!Values.empty() && &S != Names)
        return {S.VA, llvm::ArrayRef(Values).slice(S.VA - Public->VA, S.Size)};
      if (Resolve)
        return Resolve(S);
      if (const auto *Data = Image.readVA(S.VA, S.Size))
        return {S.VA, {Data, size_t(S.Size)}};
      return {};
    };
    auto Read = [&](ExportLayout Layout, std::vector<LinuxKernelExport> &Out) {
      for (const auto &[Table, CRC] :
           {std::pair{Public, PublicCRC}, std::pair{GPL, GPLCRC}}) {
        if (!Table || !Table->Size) {
          if (!TextOnly && CRC && CRC->Size)
            return false;
          continue;
        }
        if (!readTable(Image, *Table, *Names, TextOnly ? Text : nullptr, Layout,
                       TextOnly ? nullptr : CRC, Out, Region))
          return false;
      }
      return !Out.empty();
    };
    std::vector<LinuxKernelExport> Entries;
    const bool Relative = Read({ExportLayout::Relative32}, Entries);
    std::optional<ExportLayout> Other;
    if (Image.Arch == Arch::X86)
      Other = ExportLayout{ExportLayout::Absolute32};
    else if (Image.Arch == Arch::AArch64 && FlatLinkBase && *FlatLinkBase) {
      // The boot allocation also contains zero-filled data. Use it for
      // pointer bounds, while requiring file bytes for names and records.
      const auto Size = aarch64LinuxImageSize(Image.Raw);
      if (Size && Size >= Image.Raw.size() &&
          Size <= InvalidVA - *FlatLinkBase && Size <= InvalidVA - Image.Base)
        Other = ExportLayout{ExportLayout::Arm64Pointers, *FlatLinkBase, Size};
    }
    if (Other) {
      if (!Relative && Other->Kind == ExportLayout::Arm64Pointers &&
          FlatRelocations.second && !relocatePairs(Image, *Other, Values))
        return {};
      std::vector<LinuxKernelExport> Absolute;
      if (Read(*Other, Absolute) == Relative)
        return {};
      if (!Relative)
        Entries = std::move(Absolute);
    } else if (!Relative)
      return {};

    llvm::DenseSet<llvm::StringRef> Seen;
    Seen.reserve(Entries.size());
    size_t NameBytes = 0;
    for (const auto &E : Entries) {
      NameBytes += E.Name.size() + E.Namespace.size();
      if (NameBytes > limits::loader::kMaxLinuxKernelNameBytes ||
          !Seen.insert(E.Name).second)
        return {};
    }
    if (TextOnly)
      for (const auto &S : Image.Symbols)
        if (Seen.contains(S.Name))
          return {};
    return Entries;
  }
};
} // namespace

void linux_arm64::recoverTextOnlyExportTables(
    const BinaryImage &Image, AArch64LinuxKernelMetadata &Meta) {
  const auto [Base, End] = Meta.ReadOnlyData;
  if (!Meta.ExportBoundaries.empty() || !Meta.EmbeddedTextNames ||
      Base >= End || Base % 4 ||
      End - Base > limits::loader::kMaxLinuxBootKernelBytes)
    return;
  const auto *Data = Image.readVA(Base, End - Base);
  if (!Data)
    return;
  const llvm::ArrayRef<uint8_t> Bytes(Data, size_t(End - Base));
  std::optional<FlatTables> Found;
  unsigned Candidates = 0;
  // Examine each aligned word once as a potential value field. The earliest
  // string reference can only decrease as the run grows. Stop at the exact
  // CRC boundary even when the next three CRCs resemble a PREL32 record.
  for (size_t Phase = 0; Phase < Record; Phase += 4) {
    size_t Begin = Phase, FirstString = Bytes.size();
    for (size_t At = Phase; At + Record <= Bytes.size(); At += Record) {
      const auto Name = readLE<uint32_t>(Data + At + 4);
      const auto NS = readLE<uint32_t>(Data + At + 8);
      const size_t Stop = At + Record;
      if (Name < 8 || Name >= Bytes.size() - At - 4 ||
          (NS && (NS < 4 || NS >= Bytes.size() - At - 8)) ||
          (!llvm::isAlnum(Data[At + 4 + Name]) && Data[At + 4 + Name] != '_')) {
        Begin = Stop;
        FirstString = Bytes.size();
        continue;
      }
      FirstString = std::min(FirstString, At + 4 + Name);
      if (NS)
        FirstString = std::min(FirstString, At + 8 + NS);
      const size_t Count = (Stop - Begin) / Record;
      if (Count >= 4 && Count <= limits::loader::kMaxLinuxKernelSymbols &&
          FirstString == Stop + Count * sizeof(uint32_t)) {
        // Runs of small integers in ordinary data can mimic forward string
        // references. A symbol cannot point into its own table or CRCs.
        const int64_t First = readLE<int32_t>(Data + Begin);
        if (First >= 0 && uint64_t(First) < FirstString - Begin)
          continue;
        if (++Candidates > limits::loader::kMaxLinuxKernelSymbolCandidates)
          return;
        if (auto Run =
                checkFlatRun(Image, Meta, Bytes, Begin, Stop, FirstString)) {
          if (Found)
            return;
          Found = *Run;
        }
      }
    }
  }
  if (!Found)
    return;
  const auto [Public, GPL, CRC, Strings] = *Found;
  const auto GPLCRC = CRC + (GPL - Public) / Record * sizeof(uint32_t);
  Meta.ExportBoundaries = {
      {"__start___ksymtab", Public},     {"__stop___ksymtab", GPL},
      {"__start___ksymtab_gpl", GPL},    {"__stop___ksymtab_gpl", CRC},
      {"__start___kcrctab", CRC},        {"__stop___kcrctab", GPLCRC},
      {"__start___kcrctab_gpl", GPLCRC}, {"__stop___kcrctab_gpl", Strings}};
}

std::optional<LinuxX86PerCPU> linuxX86PerCPU(const BinaryImage &Image) {
  if (!Image.isELF() || Image.Arch != Arch::X64 || Image.IsRelocatable)
    return std::nullopt;
  const auto *S = Image.getSegmentFor(0);
  if (!S || !S->FileSz || !S->isWritable() || S->isExecutable() ||
      !llvm::any_of(Image.Sections, [&](const Section &A) {
        return A.Name == ".data..percpu" && !A.VA && A.isReadable() &&
               A.isWritable() && !A.isExecutable() && A.Size == S->Size &&
               A.FileOff == S->FileOff && A.FileSz == S->FileSz;
      }))
    return std::nullopt;

  // PERCPU_VADDR changes only this PT_LOAD's virtual address. Its load
  // address follows from the common virtual-to-physical displacement of
  // the other PT_LOADs, even in stripped kernels without __per_cpu_load.
  auto ELF = llvm::object::ELF64LEFile::create(llvm::toStringRef(Image.Raw));
  if (!ELF) {
    llvm::consumeError(ELF.takeError());
    return std::nullopt;
  }
  auto Headers = ELF->program_headers();
  if (!Headers) {
    llvm::consumeError(Headers.takeError());
    return std::nullopt;
  }
  std::optional<va_t> Physical, Bias;
  for (const auto &H : *Headers) {
    if (H.p_type != llvm::ELF::PT_LOAD || !H.p_memsz)
      continue;
    if (!H.p_vaddr) {
      if (Physical || H.p_offset != S->FileOff || H.p_memsz != S->Size ||
          H.p_filesz != S->FileSz)
        return std::nullopt;
      Physical = H.p_paddr;
      continue;
    }
    if (H.p_vaddr < H.p_paddr)
      return std::nullopt;
    const va_t Offset = H.p_vaddr - H.p_paddr;
    if (Bias && Offset != *Bias)
      return std::nullopt;
    Bias = Offset;
  }
  if (!Physical || !Bias || *Physical > InvalidVA - *Bias ||
      !(*Physical + *Bias) || S->Size > InvalidVA - (*Physical + *Bias))
    return std::nullopt;
  return LinuxX86PerCPU{S, *Physical + *Bias};
}

std::vector<LinuxKernelExport>
linux_arm64::flatKernelExports(const BinaryImage &Image,
                               const AArch64LinuxKernelMetadata &Kernel) {
  Tables T;
  Section Flat[5];
  if (!T.fromFlat(Kernel, Flat))
    return {};
  return T.read(Image, false);
}

std::vector<LinuxKernelExport> linuxKernelExports(const BinaryImage &Image) {
  if (Image.IsRelocatable)
    return {};
  if (!Image.isELF()) {
    if (Image.Arch != Arch::AArch64 || !Image.AArch64LinuxKernel)
      return {};
    return linux_arm64::flatKernelExports(Image, *Image.AArch64LinuxKernel);
  }
  Tables T;
  if (!T.fromELF(Image))
    return {};
  return T.read(Image, false);
}

static bool usableArm64Text(const BinaryImage &Image, va_t Address,
                            llvm::StringRef Name) {
  const auto &K = *Image.AArch64LinuxKernel;
  const auto [Start, End] = K.ReadOnlyData;
  return !(Start <= Address && Address < End) &&
         !K.isReplacementStorage(Address) &&
         K.supportsTextLabel(Address, Name, 4) &&
         Image.isFunctionEntryCandidateAt(Address) && Image.readVA(Address, 4);
}

std::vector<LinuxKernelExport>
linuxArm64TextExports(const BinaryImage &Image, std::optional<va_t> Address) {
  const auto &K = Image.AArch64LinuxKernel;
  if (!K || Image.isELF() || !Image.Exports.empty() ||
      Image.Arch != Arch::AArch64 || !K->EmbeddedTextNames ||
      (Address && !K->hasEmbeddedTextStart(*Address)))
    return {};
  auto Entries = linuxKernelExports(Image);
  std::erase_if(Entries, [&](const LinuxKernelExport &E) {
    return (Address && E.Address != *Address) ||
           !usableArm64Text(Image, E.Address, E.Name);
  });
  return Entries;
}

// A restricted load of an EFI-stub kernel omits the second, flat copy of
// the file. Borrow the original bytes of its mapped segments instead. A
// table must be entirely file-backed and unique across all the mappings.
static llvm::Expected<std::shared_ptr<const types::BTFIntegerCallIndex>>
arm64DefinitionTypes(const BinaryImage &Image) {
  if (!Image.Raw.empty())
    return types::indexEmbeddedBTFIntegerCalls(Image.Raw, 8);
  if (!Image.isCOFF() || Image.LoadOnlyFunctionEntries.empty())
    return nullptr;
  std::shared_ptr<const types::BTFIntegerCallIndex> Index;
  for (const auto &Segment : Image.Segments) {
    if (!Segment.FileSz)
      continue;
    if (Segment.FileSz > Segment.Data.size())
      return nullptr;
    auto Candidate = types::indexEmbeddedBTFIntegerCalls(
        llvm::ArrayRef(Segment.Data).take_front(Segment.FileSz), 8);
    if (!Candidate)
      return Candidate.takeError();
    if (!*Candidate)
      continue;
    if (Index)
      return nullptr;
    Index = std::move(*Candidate);
  }
  return Index;
}

std::vector<LinuxKernelTextDefinition>
linuxArm64TextDefinitions(const BinaryImage &Image, std::optional<va_t> Only) {
  const auto &K = Image.AArch64LinuxKernel;
  if (!K || Image.isELF() || !Image.Exports.empty() ||
      Image.Arch != Arch::AArch64 || !K->EmbeddedTextNames)
    return {};
  if (Only) {
    const auto &Starts = K->EmbeddedTextStarts;
    const auto It = llvm::lower_bound(Starts, *Only);
    if (It == Starts.end() || *It != *Only ||
        !K->EmbeddedTextNames->anyTextName(
            static_cast<size_t>(It - Starts.begin()),
            [](llvm::StringRef S) { return S.front() == 'T'; }))
      return {};
  }
  auto Index = arm64DefinitionTypes(Image);
  if (!Index) {
    // Supplemental evidence must not invalidate an independent export.
    llvm::consumeError(Index.takeError());
    return {};
  }
  if (!*Index)
    return {};

  // GKI can trim exports without stripping the function. BTF establishes
  // a unique definition, but older producers mark every FUNC as static.
  // Require global text in kallsyms and reject every repeated spelling,
  // including collisions with local or weak labels.
  llvm::DenseMap<llvm::StringRef, va_t> Locations;
  for (size_t I = 0; I < K->EmbeddedTextStarts.size(); ++I) {
    const auto Address = K->EmbeddedTextStarts[I];
    K->EmbeddedTextNames->anyTextName(I, [&](llvm::StringRef S) {
      const auto Name = types::btfDefinitionName(**Index, S.drop_front());
      if (!Name.empty()) {
        auto [It, Added] = Locations.try_emplace(Name, Address);
        if (!Added || S.front() != 'T')
          It->second = InvalidVA;
      }
      return false;
    });
  }

  std::vector<LinuxKernelTextDefinition> Result;
  for (const auto &[Name, Address] : Locations)
    if (Address != InvalidVA && (!Only || *Only == Address) &&
        usableArm64Text(Image, Address, Name))
      Result.push_back({Name, Address});
  llvm::sort(Result,
             [](const auto &L, const auto &R) { return L.Name < R.Name; });
  return Result;
}

void nameSelectedKernelFunction(const BinaryImage &Image, va_t Address,
                                std::string &Name) {
  if (!Image.AArch64LinuxKernel || !isSynthesizedFuncName(Name))
    return;
  if (!Image.statedFunctionNameAt(Address).empty())
    return;
  const auto Entries = linuxArm64TextExports(Image, Address);
  if (!Entries.empty()) {
    if (Entries.size() == 1)
      Name = Entries.front().Name.str();
    return;
  }
  const auto Definitions = linuxArm64TextDefinitions(Image, Address);
  if (Definitions.size() == 1)
    Name = Definitions.front().Name.str();
}

std::vector<LinuxKernelExport>
linuxModuleImageExports(const BinaryImage &Image) {
  Tables T;
  if (!Image.isELF() || !Image.IsRelocatable || !T.fromELF(Image))
    return {};
  auto Entries =
      T.read(Image, false, [&](const Section &S) -> LinuxExportRegion {
        if (S.isReadable())
          if (const auto *P = Image.readVA(S.VA, S.Size))
            return {S.VA, {P, size_t(S.Size)}};
        return {};
      });
  if (Entries.empty())
    return {};
  auto Sections = linuxModuleRelocationSections(Image);
  if (!Sections) {
    llvm::consumeError(Sections.takeError());
    return {};
  }
  // A valid first function can have analysis address zero, as can an
  // unrelocated field. Check the original relocation and its defining
  // section against each decoded value. The namespace may be literal zero.
  const size_t PublicCount = T.Public ? T.Public->Size / Record : 0;
  std::vector<uint8_t> Fields(Entries.size());
  for (const auto &R : Image.Relocations) {
    if (!R.ELF || R.ELF->Source != ELFRelocationSource::SectionTable)
      continue;
    const auto &E = *R.ELF;
    auto Target = Sections->Targets.lookup(E.TableFileOffset);
    if (!Target)
      continue;
    const auto Name = Sections->Names[Target];
    if (Name == "__kcrctab" || Name == "__kcrctab_gpl") {
      // Android 5.15 also emits an absolute relocation for each CRC.
      // A placeholder zero cannot stand in for an unresolved version.
      const bool GPL = Name == "__kcrctab_gpl";
      const auto *Table = GPL ? T.GPLCRC : T.PublicCRC;
      const auto At = E.RawOffset;
      if (!Table || At >= Table->Size || At % 4 || !E.Symbol ||
          E.Symbol->SectionIndex != llvm::ELF::SHN_ABS)
        return {};
      const auto Index = (GPL ? PublicCount : 0) + At / 4;
      if (Index >= Entries.size() || (Fields[Index] & 8))
        return {};
      Fields[Index] |= 8;
      int64_t Addend = R.Addend;
      if (Image.Arch == Arch::X86) {
        auto A = Sections->implicitAddend(E.TableFileOffset, R.Type, At);
        if (R.Type != llvm::ELF::R_386_32 || !A)
          return {};
        Addend = *A;
      } else if (!R.HasExplicitAddend ||
                 R.Type != (Image.Arch == Arch::X64
                                ? unsigned(llvm::ELF::R_X86_64_32)
                                : unsigned(llvm::ELF::R_AARCH64_ABS32))) {
        return {};
      }
      const auto CRC = E.Symbol->Value + uint64_t(Addend);
      if (!Entries[Index].Version || CRC != *Entries[Index].Version)
        return {};
      continue;
    }
    bool GPL = Name == "__ksymtab_gpl";
    if (!GPL && Name != "__ksymtab")
      continue;
    const auto *Table = GPL ? T.GPL : T.Public;
    const auto At = E.RawOffset;
    if (!Table || At >= Table->Size || At % 4 || !E.Symbol ||
        !E.Symbol->isDefined())
      return {};
    const auto Index = (GPL ? PublicCount : 0) + At / Record;
    const unsigned Field = (At % Record) / 4;
    if (Index >= Entries.size() || (Fields[Index] & (1u << Field)))
      return {};
    Fields[Index] |= 1u << Field;
    const auto &Sym = *E.Symbol;
    if (Sym.SectionIndex >= Sections->ImageIndices.size() ||
        Sections->ImageIndices[Sym.SectionIndex] >= Image.Sections.size())
      return {};
    const auto &Owner =
        Image.Sections[Sections->ImageIndices[Sym.SectionIndex]];
    if (!Owner.isReadable() ||
        Owner.Name != Sections->Names[Sym.SectionIndex] ||
        Sym.Value > Owner.Size)
      return {};
    int64_t Addend = R.Addend;
    if (Image.Arch == Arch::X86) {
      if (R.Type != llvm::ELF::R_386_32 && R.Type != llvm::ELF::R_386_PC32)
        return {};
      auto A = Sections->implicitAddend(E.TableFileOffset, R.Type, At);
      if (!A)
        return {};
      Addend = *A;
    } else if (!R.HasExplicitAddend ||
               R.Type != (Image.Arch == Arch::X64
                              ? unsigned(llvm::ELF::R_X86_64_PC32)
                              : unsigned(llvm::ELF::R_AARCH64_PREL32)))
      return {};
    const auto Offset = Sym.Value + uint64_t(Addend);
    if (Offset >= Owner.Size || (Field && &Owner != T.Names))
      return {};
    const auto Address = Owner.VA + Offset;
    if (Field == 0 && Address != Entries[Index].Address)
      return {};
    if (Field) {
      const auto Text =
          Field == 1 ? Entries[Index].Name : Entries[Index].Namespace;
      if (Image.readVA(Address, 1) !=
          reinterpret_cast<const uint8_t *>(Text.data()))
        return {};
    }
  }
  for (size_t I = 0; I < Fields.size(); ++I) {
    // Assembly exports may use a literal zero for the namespace. A name
    // decoded from an unrelocated addend is not evidence of a namespace.
    if ((Fields[I] & 3) != 3 ||
        (!Entries[I].Namespace.empty() && !(Fields[I] & 4)))
      return {};
  }
  return Entries;
}

std::vector<LinuxKernelExport> linuxModuleExports(const BinaryImage &Image,
                                                  LinuxExportReader Read) {
  Tables T;
  if (!Image.isELF() || !Image.IsRelocatable || !Read || !T.fromELF(Image))
    return {};
  return T.read(Image, false, Read);
}

void elf_loader::detail::readLinuxKernelExports(BinaryImage &Image) {
  Tables T;
  if (!T.fromELF(Image) || !T.Text || !T.Text->isExecutable() ||
      T.Text->isWritable() || T.Text->Type != llvm::ELF::SHT_PROGBITS ||
      !T.Text->FileSz || !Image.readVA(T.Text->VA, T.Text->FileSz))
    return;
  const auto Entries = T.read(Image, true);
  Image.Symbols.reserve(Image.Symbols.size() + Entries.size());
  Image.Exports.reserve(Image.Exports.size() + Entries.size());
  for (const auto &E : Entries) {
    Image.addSymbol(E.Name, E.Address, 0, true);
    Image.Exports.push_back({E.Name.str(), 0, E.Address});
  }
}

} // namespace neverd

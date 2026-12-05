//===- NeverDCmdRelink.cpp - Rebuild a MIPS ELF from link inputs ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "../NeverDCLI.h"
#include "../ResourceLimits.h"

#include "neverd/loader/ELF/ELFLoader.h"
#include "neverd/support/AtomicOutput.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/FilePath.h"

#include "llvm/ADT/AddressRanges.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/BinaryFormat/Magic.h"
#include "llvm/Object/Archive.h"
#include "llvm/Object/ELFObjectFile.h"
#include "llvm/Support/Alignment.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <array>
#include <cinttypes>
#include <compare>
#include <cstring>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <tuple>
#include <vector>

using namespace llvm;
using namespace llvm::object;

namespace neverd::cli {
namespace {

namespace fs = std::filesystem;

struct LinkManifest {
  std::vector<std::string> Objects;
  std::string Original, Replacement, Function, Layout, SectionLayout, Section;
  std::string SymbolicBindingOption;
  std::optional<uint64_t> LinuxPageSize;
  bool Shared = false;
  bool GCSections = false;
  bool EmitRelocs = false;
};

Expected<std::unique_ptr<MemoryBuffer>> readFile(StringRef Path) {
  auto Buffer = MemoryBuffer::getFileAsStream(Path);
  if (!Buffer)
    return createFileError(Path, Buffer.getError());
  return std::move(*Buffer);
}

struct InputELF {
  std::unique_ptr<MemoryBuffer> Bytes;
  fs::perms Permissions;
};

// A build can publish its next executable while LLD is running. Take the
// bytes and permissions from the same open file before starting either link.
Expected<InputELF> readInput(StringRef Path) {
  auto File = sys::fs::openNativeFileForRead(Path);
  if (!File)
    return createFileError(Path, File.takeError());
  scope_exit Close([&] { sys::fs::closeFile(*File); });
  sys::fs::file_status Status;
  if (auto EC = sys::fs::status(*File, Status))
    return createFileError(Path, EC);
  SmallString<sys::fs::DefaultReadChunkSize> Bytes;
  if (Error E = sys::fs::readNativeFileToEOF(*File, Bytes))
    return createFileError(Path, std::move(E));
  // Release stream capacity before staging the objects and reading the product.
  auto Buffer = MemoryBuffer::getMemBufferCopy(Bytes, Path);
  if (!Buffer)
    return createFileError(Path,
                           std::make_error_code(std::errc::not_enough_memory));
  return InputELF{std::move(Buffer),
                  static_cast<fs::perms>(Status.permissions())};
}

Error verifyBaseline(StringRef Path, StringRef Remaining) {
  auto File = sys::fs::openNativeFileForRead(Path);
  if (!File)
    return createFileError(Path, File.takeError());
  scope_exit Close([&] { sys::fs::closeFile(*File); });
  std::array<char, sys::fs::DefaultReadChunkSize> Chunk;
  while (true) {
    auto Count = sys::fs::readNativeFile(*File, Chunk);
    if (!Count)
      return createFileError(Path, Count.takeError());
    if (!*Count) {
      if (Remaining.empty())
        return Error::success();
      break;
    }
    if (!Remaining.consume_front(StringRef(Chunk.data(), *Count)))
      break;
  }
  return createStringError(
      "original objects and layout do not reproduce the input ELF");
}

Expected<LinkManifest> readManifest(StringRef Path, bool Inplace) {
  auto Buffer = readFile(Path);
  if (!Buffer)
    return Buffer.takeError();
  auto Value = json::parse((*Buffer)->getBuffer());
  if (!Value)
    return createFileError(Path, Value.takeError());
  LinkManifest M;
  json::Path::Root Root;
  json::ObjectMapper Fields(*Value, Root);
  if (!Fields || !Fields.map("objects", M.Objects) ||
      !Fields.map("original", M.Original) ||
      !Fields.map("replacement", M.Replacement) ||
      !Fields.map("function", M.Function) || !Fields.map("layout", M.Layout) ||
      !Fields.mapOptional("shared", M.Shared) ||
      !Fields.mapOptional("gcSections", M.GCSections) ||
      !Fields.mapOptional("emitRelocs", M.EmitRelocs) ||
      (!Inplace && (!Fields.map("sectionLayout", M.SectionLayout) ||
                    !Fields.map("section", M.Section))))
    return createFileError(Path, Root.getError());
  if (const auto *Page = Value->getAsObject()->get("linuxPageSize")) {
    // The MIPS Linux configurations include the R8000 and Octeon page sizes.
    static constexpr uint64_t PageSizes[] = {4096, 8192, 16384, 32768, 65536};
    M.LinuxPageSize = Page->getAsUINT64();
    if (!M.LinuxPageSize || !llvm::is_contained(PageSizes, *M.LinuxPageSize))
      return createFileError(
          Path,
          createStringError(
              "linuxPageSize must be 4096, 8192, 16384, 32768 or 65536 bytes"));
  }
  if (const auto *Binding = Value->getAsObject()->get("symbolicBinding")) {
    const auto Kind = Binding->getAsString();
    if (!M.Shared || !Kind ||
        (*Kind != "functions" && *Kind != "non-weak" &&
         *Kind != "non-weak-functions"))
      return createFileError(
          Path,
          createStringError("symbolicBinding requires a shared library "
                            "and functions, non-weak or non-weak-functions"));
    M.SymbolicBindingOption = ("-Bsymbolic-" + *Kind).str();
  }
  const auto ValidName = [](StringRef S) {
    return !S.empty() && !S.contains('\0');
  };
  if (!ValidName(M.Function) || !ValidName(M.Layout) ||
      !ValidName(M.Replacement) || !ValidName(M.Original) ||
      !llvm::all_of(M.Objects, ValidName) ||
      (!Inplace && (!ValidName(M.SectionLayout) || !ValidName(M.Section))))
    return createFileError(
        Path, createStringError("empty name or embedded NUL in manifest"));
  if (llvm::count(M.Objects, M.Original) != 1)
    return createFileError(
        Path,
        createStringError("original must name exactly one entry in objects"));
  return M;
}

Expected<std::unique_ptr<ObjectFile>>
mipsObject(MemoryBufferRef Bytes, uint16_t Type, bool AllowShared = false) {
  auto Obj = ObjectFile::createObjectFile(Bytes);
  if (!Obj)
    return Obj.takeError();
  const auto *ELFObj = dyn_cast<ELFObjectFileBase>(Obj->get());
  // The program headers below identify the executable's runtime.
  if (!ELFObj || ELFObj->getEMachine() != ELF::EM_MIPS ||
      (ELFObj->getEType() != Type && !((Type == ELF::ET_EXEC || AllowShared) &&
                                       ELFObj->getEType() == ELF::ET_DYN))) {
    if (AllowShared)
      return createStringError(
          "expected a MIPS relocatable object or shared library");
    return createStringError(Type == ELF::ET_REL
                                 ? "expected a MIPS ELF relocatable object"
                                 : "expected a MIPS ELF executable");
  }
  return Obj;
}

struct FunctionRange {
  std::string Section;
  uint64_t Address, Offset, Size;
  uint8_t Other;
};

Expected<FunctionRange> findFunction(const ELFObjectFileBase &Obj,
                                     StringRef Name) {
  std::optional<FunctionRange> Result;
  for (const ELFSymbolRef &Sym : Obj.symbols()) {
    if (Sym.getBinding() != ELF::STB_GLOBAL ||
        Sym.getELFType() != ELF::STT_FUNC)
      continue;
    auto SymName = Sym.getName();
    if (!SymName)
      return SymName.takeError();
    if (*SymName != Name)
      continue;
    auto Sec = Sym.getSection();
    if (!Sec)
      return Sec.takeError();
    if (*Sec == Obj.section_end())
      continue;
    ELFSectionRef S(**Sec);
    auto SecName = S.getName();
    if (!SecName)
      return SecName.takeError();
    auto Addr = Sym.getAddress();
    if (!Addr)
      return Addr.takeError();
    const unsigned Flags = ELF::SHF_EXECINSTR | ELF::SHF_ALLOC;
    if (Result || !Sym.getSize() || S.getType() != ELF::SHT_PROGBITS ||
        (S.getFlags() & Flags) != Flags || *Addr < S.getAddress() ||
        !rangeInBounds(*Addr - S.getAddress(), Sym.getSize(), S.getSize()) ||
        !rangeInBounds(S.getOffset(), S.getSize(), Obj.getData().size()))
      return createStringError("ambiguous or invalid executable range for " +
                               Name);
    Result = FunctionRange{SecName->str(), *Addr,
                           S.getOffset() + (*Addr - S.getAddress()),
                           Sym.getSize(), Sym.getOther()};
  }
  if (!Result)
    return createStringError("missing defined global function " + Name);
  return std::move(*Result);
}

struct LoadSegment {
  uint64_t Offset, Address, Physical, FileSize, MemorySize, Alignment, Flags;
  bool operator==(const LoadSegment &) const = default;

  bool containsExecutableBytes(uint64_t VA, uint64_t Size) const {
    return (Flags & ELF::PF_X) && VA >= Address &&
           rangeInBounds(VA - Address, Size, FileSize);
  }
};

AddressRanges exportAccessRanges(ArrayRef<LoadSegment> Loads, uint64_t Flag,
                                 ArrayRef<llvm::AddressRange> Relro = {}) {
  // AddressRangesMap keeps the first covering range. RELRO is applied after
  // relocation, and a later PT_LOAD maps over an earlier one.
  AddressRangesMap Map;
  for (const llvm::AddressRange &R : Relro)
    Map.insert(R, 0);
  for (const LoadSegment &L : llvm::reverse(Loads))
    Map.insert({L.Address, L.Address + L.MemorySize}, L.Flags);
  AddressRanges Ranges;
  for (const auto &R : Map)
    if (R.Value & Flag)
      Ranges.insert(R.Range);
  return Ranges;
}

struct DynamicLink {
  StringRef Interpreter;
  SmallVector<std::pair<int64_t, StringRef>, 0> Names;
  uint64_t Flags = 0, Flags1 = 0;
  bool BindNow = false;
  bool operator==(const DynamicLink &) const = default;

  SmallVector<std::string>
  linkerOptions(StringRef SymbolicBindingOption) const {
    SmallVector<std::string> Args;
    if (Interpreter.empty())
      Args.push_back("-shared");
    else
      Args.push_back(("--dynamic-linker=" + Interpreter).str());
    for (const auto &[Tag, Name] : Names) {
      if (Tag == ELF::DT_SONAME)
        Args.push_back(("--soname=" + Name).str());
      if (Tag == ELF::DT_RPATH)
        Args.push_back("--disable-new-dtags");
      if (Tag == ELF::DT_RPATH || Tag == ELF::DT_RUNPATH)
        Args.push_back(("--rpath=" + Name).str());
    }
    if (BindNow || (Flags & ELF::DF_BIND_NOW) || (Flags1 & ELF::DF_1_NOW))
      Args.append({"-z", "now"});
    if ((Flags & ELF::DF_ORIGIN) || (Flags1 & ELF::DF_1_ORIGIN))
      Args.append({"-z", "origin"});
    // LLD records -Bsymbolic in DT_FLAGS. Selective policies have no ELF tag.
    if (!SymbolicBindingOption.empty())
      Args.push_back(SymbolicBindingOption.str());
    else if (Flags & ELF::DF_SYMBOLIC)
      Args.push_back("-Bsymbolic");
    return Args;
  }
};

struct ExportTLSAlignment {
  Align Section, Startup, Dynamic;

  bool preservedBy(const ExportTLSAlignment &Next) const {
    return std::min(Section, Startup) <= Next.Startup &&
           std::min(Section, Dynamic) <= Next.Dynamic;
  }
};

struct SharedSymbol {
  StringRef Name;
  std::string Version;
  uint64_t DataSize;
  std::optional<uint64_t> AbsoluteValue;
  uint8_t Binding, Type, Other;
  bool DefaultVersion;
  Align ObjectAlignment;
  std::optional<uint64_t> ObjectAddress;
  ExportTLSAlignment TLS;

  auto identity() const {
    return std::tie(Name, Version, DataSize, AbsoluteValue, Binding, Type,
                    Other, DefaultVersion);
  }

  std::string versionedName() const {
    if (Version.empty())
      return Name.str();
    return (Name + (DefaultVersion ? "@@" : "@") + Version).str();
  }
};

struct SharedVersion {
  std::string Name;
  std::vector<std::string> Parents;
  uint16_t Flags;
  auto operator<=>(const SharedVersion &) const = default;
};

// Compare access by offset within each object, even when a layout moves it
// or protects only part of it.
bool preservesAccess(const SharedSymbol &Old, const AddressRanges &OldRanges,
                     const SharedSymbol &New, const AddressRanges &NewRanges) {
  const uint64_t Start = *Old.ObjectAddress, End = Start + Old.DataSize;
  auto It =
      llvm::partition_point(OldRanges, [Start](const llvm::AddressRange &R) {
        return R.end() <= Start;
      });
  for (; It != OldRanges.end() && It->start() < End; ++It) {
    if (!New.ObjectAddress)
      return false;
    const uint64_t Lo = std::max(Start, It->start()) - Start;
    const uint64_t Hi = std::min(End, It->end()) - Start;
    if (!NewRanges.contains({*New.ObjectAddress + Lo, *New.ObjectAddress + Hi}))
      return false;
  }
  return true;
}

struct SharedInterface {
  std::vector<SharedSymbol> Symbols;
  std::vector<SharedVersion> Versions;
  AddressRanges Readable, Writable;
  std::optional<AddressRanges> LinuxReadable, LinuxWritable;

  void setLinuxAccess(ArrayRef<LoadSegment> Loads,
                      ArrayRef<llvm::AddressRange> Relro, uint64_t PageSize) {
    // glibc sets the pages of the last PT_GNU_RELRO to PROT_READ after
    // relocation. Both endpoints round down to the deployment page size.
    llvm::AddressRange Pages;
    if (!Relro.empty())
      Pages = {alignDown(Relro.back().start(), PageSize),
               alignDown(Relro.back().end(), PageSize)};
    LinuxWritable = exportAccessRanges(Loads, ELF::PF_W, Pages);
    if (Pages.empty())
      return;
    // mprotect changes permissions on existing storage. A RELRO header
    // alone cannot supply the bytes of an exported object.
    for (const LoadSegment &L : Loads) {
      if (L.Flags & ELF::PF_R)
        continue;
      const uint64_t Start = std::max(L.Address, Pages.start());
      const uint64_t End = std::min(L.Address + L.MemorySize, Pages.end());
      if (Start < End) {
        if (!LinuxReadable)
          LinuxReadable = Readable;
        LinuxReadable->insert({Start, End});
      }
    }
  }

  Error checkReplacement(const SharedInterface &Next) const {
    auto ExportsChanged = [] {
      return createStringError(
          "relink changed shared library exports or symbol versions");
    };
    if (Versions != Next.Versions || Symbols.size() != Next.Symbols.size())
      return ExportsChanged();
    for (const auto &[Old, New] : llvm::zip_equal(Symbols, Next.Symbols)) {
      if (Old.identity() != New.identity())
        return ExportsChanged();
      const bool IsTLS = Old.Type == ELF::STT_TLS;
      if (Old.ObjectAlignment > New.ObjectAlignment ||
          (IsTLS && !Old.TLS.preservedBy(New.TLS)))
        return createStringError(Twine("relink reduced ") +
                                 (IsTLS ? "TLS" : "data") + " alignment for " +
                                 Old.versionedName());
      if (!Old.ObjectAddress || !Old.DataSize)
        continue;
      if (!preservesAccess(Old, Writable, New, Next.Writable) ||
          (LinuxWritable &&
           !preservesAccess(Old, *LinuxWritable, New, *Next.LinuxWritable)))
        return createStringError("relink removed write access for " +
                                 Old.versionedName());
      if (!preservesAccess(Old, Readable, New, Next.Readable) ||
          (LinuxReadable &&
           !preservesAccess(Old, *LinuxReadable, New,
                            Next.LinuxReadable ? *Next.LinuxReadable
                                               : Next.Readable)))
        return createStringError("relink removed read access for " +
                                 Old.versionedName());
    }
    return Error::success();
  }
};

struct LoadLayout {
  std::vector<LoadSegment> Segments;
  bool MapsLinuxProgramHeaders = false;
  bool PIE = false;
  std::unique_ptr<DynamicLink> Runtime;
  std::unique_ptr<SharedInterface> Exports;
};

// ld.so follows PT_DYNAMIC. Require the sections used by LLVM's symbol and
// version readers to describe those same bytes before comparing public ABIs.
template <typename ELFT>
Expected<SharedInterface> readSharedInterface(
    const ELFObjectFile<ELFT> &Obj, const typename ELFT::Phdr &Dynamic,
    ArrayRef<LoadSegment> Loads, const typename ELFT::Phdr *TLS) {
  const auto &File = Obj.getELFFile();
  auto Sections = File.sections();
  if (!Sections)
    return Sections.takeError();
  auto Contents = File.getSegmentContents(Dynamic);
  if (!Contents)
    return Contents.takeError();
  DenseMap<int64_t, uint64_t> Tags;
  // readDynamicLink already checked the entry size and the terminator.
  using Dyn = typename ELFT::Dyn;
  for (ArrayRef<uint8_t> Bytes = *Contents; !Bytes.empty();
       Bytes = Bytes.drop_front(sizeof(Dyn))) {
    Dyn D;
    std::memcpy(&D, Bytes.data(), sizeof(D));
    if (D.d_tag == ELF::DT_NULL)
      break;
    Tags[D.d_tag] = D.d_un.d_val;
  }
  const auto Mapped = [&](const typename ELFT::Shdr &S, int64_t Tag) {
    auto It = Tags.find(Tag);
    return It != Tags.end() && It->second == S.sh_addr &&
           llvm::any_of(Loads, [&](const LoadSegment &L) {
             return S.sh_addr >= L.Address && S.sh_offset >= L.Offset &&
                    S.sh_addr - L.Address == S.sh_offset - L.Offset &&
                    rangeInBounds(S.sh_offset - L.Offset, S.sh_size,
                                  L.FileSize);
           });
  };
  SharedInterface Public;
  const typename ELFT::Shdr *Dynsym = nullptr, *Indices = nullptr,
                            *Definitions = nullptr, *Needs = nullptr;
  for (const auto &S : *Sections) {
    auto Assign = [&](const typename ELFT::Shdr *&Table, int64_t Tag) {
      if (Table || !Mapped(S, Tag))
        return false;
      Table = &S;
      return true;
    };
    if ((S.sh_type == ELF::SHT_DYNSYM && !Assign(Dynsym, ELF::DT_SYMTAB)) ||
        (S.sh_type == ELF::SHT_GNU_versym &&
         !Assign(Indices, ELF::DT_VERSYM)) ||
        (S.sh_type == ELF::SHT_GNU_verdef &&
         !Assign(Definitions, ELF::DT_VERDEF)) ||
        (S.sh_type == ELF::SHT_GNU_verneed && !Assign(Needs, ELF::DT_VERNEED)))
      return createStringError(
          "inconsistent shared library symbol or version tables");
  }
  if (!Dynsym || Dynsym->sh_link >= Sections->size() ||
      Tags.lookup(ELF::DT_SYMENT) != sizeof(typename ELFT::Sym) ||
      Dynsym->sh_entsize != sizeof(typename ELFT::Sym))
    return createStringError("shared library lacks its dynamic symbol table");
  const auto &Strings = (*Sections)[Dynsym->sh_link];
  if (Strings.sh_type != ELF::SHT_STRTAB || !Mapped(Strings, ELF::DT_STRTAB) ||
      Tags.lookup(ELF::DT_STRSZ) != Strings.sh_size ||
      Tags.contains(ELF::DT_VERSYM) != bool(Indices) ||
      Tags.contains(ELF::DT_VERDEF) != bool(Definitions) ||
      Tags.contains(ELF::DT_VERNEED) != bool(Needs) ||
      (Indices && Indices->sh_link != unsigned(Dynsym - Sections->data())) ||
      (Definitions &&
       (Definitions->sh_link != Dynsym->sh_link ||
        Definitions->sh_info != Tags.lookup(ELF::DT_VERDEFNUM))) ||
      (Needs && (Needs->sh_link != Dynsym->sh_link ||
                 Needs->sh_info != Tags.lookup(ELF::DT_VERNEEDNUM))))
    return createStringError("inconsistent shared library strings or versions");
  if (Definitions) {
    auto Nodes = File.getVersionDefinitions(*Definitions);
    if (!Nodes)
      return Nodes.takeError();
    for (auto &D : *Nodes) {
      if (D.Version != ELF::VER_DEF_CURRENT || !D.Cnt ||
          D.Hash != hashSysV(D.Name))
        return createStringError("invalid shared library version definition");
      SharedVersion V{std::move(D.Name), {}, D.Flags};
      for (auto &A : D.AuxV)
        V.Parents.push_back(std::move(A.Name));
      Public.Versions.push_back(std::move(V));
    }
    llvm::sort(Public.Versions);
  }
  ArrayRef<typename ELFT::Versym> VersionIndices;
  if (Indices) {
    auto Values =
        File.template getSectionContentsAsArray<typename ELFT::Versym>(
            *Indices);
    if (!Values)
      return Values.takeError();
    if (Values->size() != Dynsym->sh_size / Dynsym->sh_entsize)
      return createStringError(
          "inconsistent shared library version index count");
    VersionIndices = *Values;
  }
  auto Versions = Obj.readDynsymVersions();
  if (!Versions)
    return Versions.takeError();
  for (auto [I, S] : llvm::enumerate(Obj.getDynamicSymbolIterators())) {
    auto Flags = S.getFlags();
    if (!Flags)
      return Flags.takeError();
    if (!(*Flags & SymbolRef::SF_Exported) ||
        (*Flags & SymbolRef::SF_Undefined))
      continue;
    // LLVM's symbol iterator skips the null symbol. GNU version index zero
    // makes even a global-binding dynamic symbol local to this object.
    if (!VersionIndices.empty() && (VersionIndices[I + 1].vs_index &
                                    ELF::VERSYM_VERSION) == ELF::VER_NDX_LOCAL)
      continue;
    auto Name = S.getName();
    if (!Name)
      return Name.takeError();
    VersionEntry V =
        Versions->empty() ? VersionEntry{"", false} : std::move((*Versions)[I]);
    const uint8_t Type = S.getELFType();
    const bool Code = Type == ELF::STT_FUNC || Type == ELF::STT_GNU_IFUNC;
    Align ObjectAlignment;
    std::optional<uint64_t> ObjectAddress;
    ExportTLSAlignment Alignment;
    if (Type == ELF::STT_OBJECT && !(*Flags & SymbolRef::SF_Absolute)) {
      auto Section = S.getSection();
      if (!Section)
        return Section.takeError();
      if (*Section != Obj.section_end()) {
        const auto &H = *Obj.getSection((*Section)->getRawDataRefImpl());
        if (H.sh_flags & ELF::SHF_ALLOC) {
          auto Value = S.getValue();
          if (!Value)
            return Value.takeError();
          if (!rangeInBounds(*Value, S.getSize(), UINT64_MAX))
            return createStringError("exported data address range overflows");
          ObjectAddress = *Value;
          const uint64_t SA = std::max<uint64_t>(1, H.sh_addralign);
          if (!isPowerOf2_64(SA))
            return createStringError("invalid exported data section alignment");
          // A consumer linker uses both the section alignment and st_value
          // when reserving storage for a copy relocation.
          ObjectAlignment = commonAlignment(Align(SA), *Value);
        }
      }
    } else if (Type == ELF::STT_TLS) {
      auto Section = S.getSection();
      if (!Section)
        return Section.takeError();
      if (!TLS || *Section == Obj.section_end())
        return createStringError("exported TLS symbol lacks TLS storage");
      const auto &H = *Obj.getSection((*Section)->getRawDataRefImpl());
      auto Value = S.getValue();
      if (!Value)
        return Value.takeError();
      const uint64_t SA = std::max<uint64_t>(1, H.sh_addralign);
      if (!(H.sh_flags & ELF::SHF_TLS) || !isPowerOf2_64(SA) ||
          H.sh_addr < TLS->p_vaddr)
        return createStringError("invalid exported TLS section");
      const uint64_t Start = H.sh_addr - TLS->p_vaddr;
      if (!rangeInBounds(Start, H.sh_size, TLS->p_memsz) || *Value < Start ||
          !rangeInBounds(*Value - Start, S.getSize(), H.sh_size))
        return createStringError(
            "exported TLS symbol lies outside its storage");
      const Align Segment(std::max<uint64_t>(1, TLS->p_align));
      // Startup TLS can retain the template address residue. A dynamically
      // allocated block can start at the segment alignment instead.
      Alignment = {commonAlignment(Align(SA), *Value - Start),
                   commonAlignment(Segment, uint64_t(TLS->p_vaddr) + *Value),
                   commonAlignment(Segment, *Value)};
    }
    std::optional<uint64_t> Absolute;
    if (*Flags & SymbolRef::SF_Absolute) {
      auto Value = S.getValue();
      if (!Value)
        return Value.takeError();
      Absolute = *Value;
    }
    Public.Symbols.push_back({*Name, std::move(V.Name), Code ? 0 : S.getSize(),
                              Absolute, S.getBinding(), Type, S.getOther(),
                              V.IsVerDef, ObjectAlignment, ObjectAddress,
                              Alignment});
  }
  llvm::sort(Public.Symbols, [](const SharedSymbol &A, const SharedSymbol &B) {
    return A.identity() < B.identity();
  });
  return Public;
}

template <typename ELFT>
Expected<DynamicLink>
readDynamicLink(const ELFFile<ELFT> &File, const typename ELFT::Phdr &Dynamic,
                StringRef Interpreter, ArrayRef<LoadSegment> Loads) {
  auto Contents = File.getSegmentContents(Dynamic);
  if (!Contents)
    return Contents.takeError();
  using Dyn = typename ELFT::Dyn;
  if (Contents->size() % sizeof(Dyn))
    return createStringError("invalid ELF dynamic table size");

  DynamicLink Link;
  Link.Interpreter = Interpreter;
  SmallVector<std::pair<int64_t, uint64_t>, 8> Offsets;
  uint64_t StringAddress = 0, StringSize = 0;
  bool Terminated = false;
  for (ArrayRef<uint8_t> Bytes = *Contents; !Bytes.empty();
       Bytes = Bytes.drop_front(sizeof(Dyn))) {
    Dyn D;
    std::memcpy(&D, Bytes.data(), sizeof(D));
    if (D.d_tag == ELF::DT_NULL) {
      Terminated = true;
      break;
    }
    switch (D.d_tag) {
    case ELF::DT_STRTAB:
      StringAddress = D.d_un.d_ptr;
      break;
    case ELF::DT_STRSZ:
      StringSize = D.d_un.d_val;
      break;
    case ELF::DT_FLAGS:
      Link.Flags = D.d_un.d_val;
      break;
    case ELF::DT_FLAGS_1:
      Link.Flags1 = D.d_un.d_val;
      break;
    case ELF::DT_BIND_NOW:
      Link.BindNow = true;
      break;
    case ELF::DT_NEEDED:
    case ELF::DT_USED:
    case ELF::DT_FILTER:
    case ELF::DT_AUXILIARY:
    case ELF::DT_SONAME:
    case ELF::DT_RPATH:
    case ELF::DT_RUNPATH:
      Offsets.emplace_back(D.d_tag, D.d_un.d_val);
      break;
    }
  }
  if (!Terminated)
    return createStringError("unterminated ELF dynamic table");
  if (Offsets.empty())
    return Link;

  // The runtime follows DT_STRTAB through a load segment even if the
  // executable has no section header for its dynamic strings.
  for (const LoadSegment &L : Loads) {
    if (StringAddress < L.Address ||
        !rangeInBounds(StringAddress - L.Address, StringSize, L.FileSize))
      continue;
    StringRef Strings(reinterpret_cast<const char *>(
                          File.base() + L.Offset + (StringAddress - L.Address)),
                      StringSize);
    for (auto [Tag, Offset] : Offsets) {
      if (Offset >= Strings.size())
        return createStringError("ELF dynamic string offset is out of range");
      StringRef Tail = Strings.drop_front(Offset);
      const size_t End = Tail.find('\0');
      if (End == StringRef::npos)
        return createStringError("unterminated ELF dynamic string");
      Link.Names.emplace_back(Tag, Tail.take_front(End));
    }
    return Link;
  }
  return createStringError("ELF dynamic string table is outside load segments");
}

template <typename ELFT>
Error checkStaticPIE(const ELFFile<ELFT> &File, const typename ELFT::Phdr &P) {
  auto Contents = File.getSegmentContents(P);
  if (!Contents)
    return Contents.takeError();
  using Dyn = typename ELFT::Dyn;
  if (Contents->size() % sizeof(Dyn))
    return createStringError("invalid static PIE dynamic table size");
  bool PIE = false;
  for (ArrayRef<uint8_t> Bytes = *Contents; !Bytes.empty();
       Bytes = Bytes.drop_front(sizeof(Dyn))) {
    Dyn Entry;
    std::memcpy(&Entry, Bytes.data(), sizeof(Entry));
    switch (Entry.d_tag) {
    case ELF::DT_NULL:
      if (!PIE)
        return createStringError("ET_DYN relink requires a static PIE");
      return Error::success();
    case ELF::DT_FLAGS_1:
      PIE |= (Entry.d_un.d_val & ELF::DF_1_PIE) != 0;
      break;
    case ELF::DT_NEEDED:
    case ELF::DT_USED:
    case ELF::DT_FILTER:
    case ELF::DT_AUXILIARY:
      return createStringError(
          "static PIE relink requires no shared libraries");
    }
  }
  return createStringError("unterminated static PIE dynamic table");
}

template <typename ELFT>
Expected<LoadLayout> loadLayout(const ELFObjectFile<ELFT> &Obj,
                                const LinkManifest &M) {
  const auto LinuxPageSize = M.LinuxPageSize;
  const auto &File = Obj.getELFFile();
  const auto &Header = File.getHeader();
  // Linux uses the count in the ELF header, including non-PT_LOAD entries.
  const uint64_t HeaderBytes = Header.e_phnum * sizeof(typename ELFT::Phdr);
  if (LinuxPageSize && HeaderBytes > *LinuxPageSize)
    return createStringError(
        "ELF program header table exceeds linuxPageSize=%" PRIu64,
        *LinuxPageSize);
  auto Headers = File.program_headers();
  if (!Headers)
    return Headers.takeError();
  LoadLayout Layout;
  Layout.PIE = Header.e_type == ELF::ET_DYN && !M.Shared;
  const typename ELFT::Phdr *Dynamic = nullptr;
  const typename ELFT::Phdr *TLS = nullptr;
  SmallVector<llvm::AddressRange, 1> Relro;
  StringRef Interpreter;
  for (const auto &P : *Headers) {
    if (M.Shared &&
        (P.p_type == ELF::PT_LOAD || P.p_type == ELF::PT_GNU_RELRO) &&
        !rangeInBounds(P.p_vaddr, P.p_memsz, UINT64_MAX))
      return createStringError(
          "shared library segment address range overflows");
    if (M.Shared && P.p_type == ELF::PT_GNU_RELRO) {
      Relro.emplace_back(P.p_vaddr, uint64_t(P.p_vaddr) + P.p_memsz);
      continue;
    }
    if (P.p_type == ELF::PT_INTERP) {
      auto Contents = File.getSegmentContents(P);
      if (!Contents)
        return Contents.takeError();
      StringRef Path = toStringRef(*Contents);
      if (!Interpreter.empty() || Path.size() < 2 || Path.front() == '\0' ||
          Path.back() != '\0')
        return createStringError("invalid or duplicate ELF interpreter");
      Interpreter = Path.take_front(Path.find('\0'));
      continue;
    }
    if (P.p_type == ELF::PT_DYNAMIC) {
      if (Dynamic)
        return createStringError("multiple ELF dynamic segments");
      Dynamic = &P;
      continue;
    }
    if (M.Shared && P.p_type == ELF::PT_TLS) {
      if (TLS || P.p_filesz > P.p_memsz ||
          !rangeInBounds(P.p_offset, P.p_filesz, Obj.getData().size()) ||
          (P.p_align && !isPowerOf2_64(P.p_align)))
        return createStringError("invalid or duplicate ELF TLS segment");
      TLS = &P;
      continue;
    }
    if (P.p_type != ELF::PT_LOAD)
      continue;
    if (P.p_filesz > P.p_memsz ||
        !rangeInBounds(P.p_offset, P.p_filesz, Obj.getData().size()))
      return createStringError("invalid ELF load segment");
    if (LinuxPageSize && Header.e_phoff >= P.p_offset) {
      const uint64_t Offset = Header.e_phoff - P.p_offset;
      // Linux 6.1 and later use the last load covering AT_PHDR's first byte.
      if (Offset < P.p_filesz)
        Layout.MapsLinuxProgramHeaders =
            (P.p_flags & ELF::PF_R) &&
            rangeInBounds(Offset, HeaderBytes, P.p_filesz);
    }
    Layout.Segments.push_back({P.p_offset, P.p_vaddr, P.p_paddr, P.p_filesz,
                               P.p_memsz, P.p_align, P.p_flags});
  }
  if (M.Shared &&
      (Header.e_type != ELF::ET_DYN || !Dynamic || !Interpreter.empty()))
    return createStringError(
        "shared relink requires an ET_DYN library without an interpreter");
  if (!Interpreter.empty() || M.Shared) {
    if (!Dynamic)
      return createStringError("interpreted executable lacks PT_DYNAMIC");
    auto Link = readDynamicLink(File, *Dynamic, Interpreter, Layout.Segments);
    if (!Link)
      return Link.takeError();
    if (M.Shared && (Link->Flags1 & ELF::DF_1_PIE))
      return createStringError("shared relink cannot use a PIE executable");
    if (M.Shared) {
      auto Public = readSharedInterface(Obj, *Dynamic, Layout.Segments, TLS);
      if (!Public)
        return Public.takeError();
      Public->Readable = exportAccessRanges(Layout.Segments, ELF::PF_R);
      Public->Writable = exportAccessRanges(Layout.Segments, ELF::PF_W, Relro);
      if (LinuxPageSize)
        Public->setLinuxAccess(Layout.Segments, Relro, *LinuxPageSize);
      Layout.Exports = std::make_unique<SharedInterface>(std::move(*Public));
    }
    Layout.Runtime = std::make_unique<DynamicLink>(std::move(*Link));
  } else if (Dynamic) {
    if (!Layout.PIE)
      return createStringError("dynamic executable lacks an interpreter");
    if (Error E = checkStaticPIE(File, *Dynamic))
      return std::move(E);
  } else if (Layout.PIE) {
    return createStringError("ET_DYN relink requires a static PIE");
  }
  return Layout;
}

Expected<LoadLayout> loadLayout(const ELFObjectFileBase &Obj,
                                const LinkManifest &M) {
  if (const auto *O = dyn_cast<ELF32LEObjectFile>(&Obj))
    return loadLayout(*O, M);
  if (const auto *O = dyn_cast<ELF32BEObjectFile>(&Obj))
    return loadLayout(*O, M);
  if (const auto *O = dyn_cast<ELF64LEObjectFile>(&Obj))
    return loadLayout(*O, M);
  return loadLayout(cast<ELF64BEObjectFile>(Obj), M);
}

Error verifyLinuxLoadPages(ArrayRef<LoadSegment> Loads, uint64_t PageSize,
                           uint64_t MaxAddress) {
  const uint64_t Mask = PageSize - 1;
  const LoadSegment *Last = nullptr;
  uint64_t PreviousLastByte = 0;
  for (const LoadSegment &S : Loads) {
    const uint64_t PageOffset = S.Address & Mask;
    // Linux 4.19 and 6.1 include the leading page fragment in mmap even for
    // pure BSS. The manifest specifies a page size across kernel versions.
    if (!S.MemorySize && !PageOffset)
      continue;
    if ((S.FileSize || PageOffset) && (S.Offset & Mask) != PageOffset)
      return createStringError("PT_LOAD at %#" PRIx64 " has incongruent file "
                               "offset %#" PRIx64 " for linuxPageSize=%" PRIu64,
                               S.Address, S.Offset, PageSize);
    const uint64_t LastOffset = S.MemorySize ? S.MemorySize - 1 : 0;
    if (!rangeInBounds(S.Address, LastOffset, MaxAddress))
      return createStringError("PT_LOAD exceeds the ELF address width");
    // Program headers for loadable segments are in virtual address order.
    if (Last && (S.Address & ~Mask) <= PreviousLastByte)
      return createStringError("PT_LOAD pages overlap or are out of address "
                               "order at %#" PRIx64
                               " for linuxPageSize=%" PRIu64,
                               S.Address, PageSize);
    PreviousLastByte = S.Address + LastOffset;
    Last = &S;
  }
  // Linux 4.19 and 6.1 must clear the last partial file page when BSS
  // follows it. LLD omits empty PT_LOADs from the reproduced image.
  if (Last && Last->FileSize < Last->MemorySize && !(Last->Flags & ELF::PF_W)) {
    const uint64_t FileEnd = Last->Address + Last->FileSize;
    if (FileEnd & Mask)
      return createStringError("read-only final PT_LOAD has a partial BSS page "
                               "at %#" PRIx64 " for linuxPageSize=%" PRIu64,
                               FileEnd, PageSize);
  }
  return Error::success();
}

struct LinkedImage {
  FunctionRange Function;
  LoadLayout Layout;
  std::optional<StringRef> ABIFlags;
  uint64_t Entry;
  SmallVector<StringRef> EntrySymbols;
  uint32_t Flags;
  unsigned AddressBytes, OSABI, ABIVersion;
  bool LittleEndian;
};

Expected<LinkedImage> inspect(MemoryBufferRef Buffer, const LinkManifest &M) {
  auto Obj = mipsObject(Buffer, ELF::ET_EXEC);
  if (!Obj)
    return Obj.takeError();
  const auto &O = cast<ELFObjectFileBase>(**Obj);
  auto F = findFunction(O, M.Function);
  if (!F)
    return F.takeError();
  auto Layout = loadLayout(O, M);
  if (!Layout)
    return Layout.takeError();
  const auto &Loads = Layout->Segments;
  if (M.LinuxPageSize) {
    const uint64_t MaxAddress =
        O.getBytesInAddress() == 4 ? UINT32_MAX : UINT64_MAX;
    if (Error E = verifyLinuxLoadPages(Loads, *M.LinuxPageSize, MaxAddress))
      return std::move(E);
  }
  if (llvm::none_of(Loads, [&](const LoadSegment &Seg) {
        return Seg.containsExecutableBytes(F->Address, F->Size) &&
               F->Address - Seg.Address + Seg.Offset == F->Offset;
      }))
    return createStringError("function is outside executable load segments");
  std::optional<StringRef> ABIFlags;
  for (const ELFSectionRef S : O.sections()) {
    if (S.getType() != ELF::SHT_MIPS_ABIFLAGS)
      continue;
    auto Contents = S.getContents();
    if (!Contents)
      return Contents.takeError();
    ABIFlags = *Contents;
  }
  auto Entry = O.getStartAddress();
  if (!Entry)
    return Entry.takeError();
  // Bit zero selects the MIPS instruction mode and is not part of the VA.
  const uint64_t EntryAddress = *Entry & ~uint64_t{1};
  if ((!M.Shared || *Entry) &&
      llvm::none_of(Loads, [&](const LoadSegment &Seg) {
        return Seg.containsExecutableBytes(EntryAddress, 1);
      }))
    return createStringError(
        "program entry is outside file-backed executable load segments");
  SmallVector<StringRef> EntrySymbols;
  for (const ELFSymbolRef &Sym : O.symbols()) {
    if (Sym.getBinding() != ELF::STB_GLOBAL ||
        (Sym.getELFType() != ELF::STT_FUNC &&
         Sym.getELFType() != ELF::STT_NOTYPE))
      continue;
    auto Address = Sym.getAddress();
    if (!Address)
      return Address.takeError();
    if (*Address != *Entry && *Address != EntryAddress)
      continue;
    auto Sec = Sym.getSection();
    if (!Sec)
      return Sec.takeError();
    if (*Sec == O.section_end() ||
        !(ELFSectionRef(**Sec).getFlags() & ELF::SHF_EXECINSTR))
      continue;
    auto Name = Sym.getName();
    if (!Name)
      return Name.takeError();
    if (!Name->empty())
      EntrySymbols.push_back(*Name);
  }
  return LinkedImage{std::move(*F),
                     std::move(*Layout),
                     ABIFlags,
                     *Entry,
                     std::move(EntrySymbols),
                     O.getPlatformFlags(),
                     O.getBytesInAddress(),
                     O.getEIdentOSABI(),
                     O.getEIdentABIVersion(),
                     O.isLittleEndian()};
}

Error verifyProduct(const LinkedImage &Old, const LinkedImage &New,
                    StringRef Input, StringRef Product, const LinkManifest &M,
                    bool Inplace) {
  if (Old.LittleEndian != New.LittleEndian ||
      Old.AddressBytes != New.AddressBytes || Old.Flags != New.Flags ||
      Old.ABIFlags != New.ABIFlags || Old.OSABI != New.OSABI ||
      Old.ABIVersion != New.ABIVersion ||
      Old.Function.Other != New.Function.Other)
    return createStringError("relink changed the MIPS target or function ABI");
  if (Old.Layout.PIE != New.Layout.PIE ||
      bool(Old.Layout.Runtime) != bool(New.Layout.Runtime))
    return createStringError("relink changed the executable type");
  if (Old.Layout.Runtime && *Old.Layout.Runtime != *New.Layout.Runtime)
    return createStringError("relink changed the dynamic interpreter, "
                             "libraries, search path or binding flags");
  if (M.Shared)
    if (Error E = Old.Layout.Exports->checkReplacement(*New.Layout.Exports))
      return E;
  if (Old.Layout.MapsLinuxProgramHeaders && !New.Layout.MapsLinuxProgramHeaders)
    return createStringError(
        "relink removed the readable Linux AT_PHDR mapping");
  const auto &A = Old.Function;
  const auto &B = New.Function;
  if (!Inplace) {
    // LLD may move startup code too. Match a named entry by symbol and ISA
    // mode. An anonymous entry can only be verified at its original address.
    const bool SameEntry =
        Old.EntrySymbols.empty()
            ? Old.Entry == New.Entry
            : llvm::any_of(Old.EntrySymbols, [&](StringRef Name) {
                return llvm::is_contained(New.EntrySymbols, Name);
              });
    if (!SameEntry || ((Old.Entry ^ New.Entry) & 1))
      return createStringError("section relink changed the program entry");
    const bool Overlap = A.Address <= B.Address
                             ? B.Address - A.Address < A.Size
                             : A.Address - B.Address < B.Size;
    if (B.Section != M.Section || B.Section == A.Section || Overlap)
      return createStringError(
          "function did not move into the requested separate section");
    return Error::success();
  }
  if (B.Section != A.Section || B.Address != A.Address ||
      B.Offset != A.Offset || B.Size > A.Size)
    return createStringError(
        "inplace function does not fit its original range");
  if (Old.Entry != New.Entry || Old.Layout.Segments != New.Layout.Segments)
    return createStringError("inplace relink changed the entry or load layout");
  for (const auto &Seg : Old.Layout.Segments) {
    // Compare both sides of the original function extent in every mapping.
    const uint64_t End = Seg.Offset + Seg.FileSize;
    const uint64_t Before = std::clamp(A.Offset, Seg.Offset, End);
    const uint64_t After = std::clamp(A.Offset + A.Size, Seg.Offset, End);
    if (Input.slice(Seg.Offset, Before) != Product.slice(Seg.Offset, Before) ||
        Input.slice(After, End) != Product.slice(After, End))
      return createStringError("inplace relink changed other loaded bytes");
  }
  return Error::success();
}

Error copyInput(const fs::path &Source, const fs::path &Dest) {
  if (auto EC = sys::fs::copy_file(pathToUTF8(Source), pathToUTF8(Dest)))
    return createFileError(pathToUTF8(Source), EC);
  return Error::success();
}

Expected<size_t> checkedLinkInputSize(StringRef Path, StringRef Function,
                                      bool AllowShared = false) {
  // The staging copy is complete and private until this check returns. Read
  // it into a sized buffer so large archives do not grow a streaming buffer.
  auto Buffer = MemoryBuffer::getFile(Path, /*IsText=*/false,
                                      /*RequiresNullTerminator=*/true,
                                      /*IsVolatile=*/true);
  if (!Buffer)
    return createFileError(Path, Buffer.getError());
  if (identify_magic((*Buffer)->getBuffer()) == file_magic::archive) {
    if (!Function.empty())
      return createFileError(
          Path, createStringError("the selected function requires a "
                                  "standalone MIPS relocatable object"));
    auto Library = Archive::create((*Buffer)->getMemBufferRef());
    if (!Library)
      return createFileError(Path, Library.takeError());
    if ((*Library)->isThin())
      return createFileError(
          Path, createStringError("thin archive members are external to the "
                                  "staged link inputs"));
    // LLD selects members from the same archive snapshot in both links.
    return (*Buffer)->getBufferSize();
  }
  auto Obj = mipsObject(**Buffer, ELF::ET_REL, AllowShared);
  if (!Obj)
    return createFileError(Path, Obj.takeError());
  if (!Function.empty()) {
    auto F = findFunction(cast<ELFObjectFileBase>(**Obj), Function);
    if (!F)
      return createFileError(Path, F.takeError());
  }
  return (*Buffer)->getBufferSize();
}

Expected<std::string> resolveLinker(const cl::opt<std::string> &Option) {
  if (Option.empty())
    return createStringError("--" + Option.ArgStr +
                             " requires an ELF linker executable");
  auto Path = sys::findProgramByName(Option);
  if (!Path)
    return createFileError(Option, Path.getError());
  if (sys::path::is_absolute(*Path))
    return *Path;
  // The linker runs from the staged input directory. Resolve its directory
  // here while preserving the executable name used to select LLD's driver.
  StringRef Parent = sys::path::parent_path(*Path);
  SmallString<128> Absolute;
  if (auto EC = sys::fs::real_path(Parent.empty() ? "." : Parent, Absolute))
    return createFileError(*Path, EC);
  sys::path::append(Absolute, sys::path::filename(*Path));
  return std::string(Absolute);
}

Error linkImage(StringRef Driver, StringRef Layout, StringRef Output,
                const std::vector<std::string> &Objects, StringRef Directory,
                size_t WorkBytes, const LoadLayout &Original,
                const LinkManifest &Manifest) {
  SmallVector<StringRef> Args{Driver};
  if (!Original.Runtime)
    Args.push_back("-static");
  Args.append({"-T", Layout, "-o", Output});
  if (Manifest.GCSections)
    Args.push_back("--gc-sections");
  if (Manifest.EmitRelocs)
    Args.push_back("--emit-relocs");
  if (Original.PIE)
    Args.push_back("-pie");
  SmallVector<std::string> RuntimeOptions;
  if (Original.Runtime) {
    RuntimeOptions =
        Original.Runtime->linkerOptions(Manifest.SymbolicBindingOption);
    llvm::append_range(Args, RuntimeOptions);
  } else if (Original.PIE)
    Args.push_back("--no-dynamic-linker");
  // On small native links, starting LLD's worker pool costs more than it saves.
  // Keep the original argument contract for other driver names.
  const StringRef Name = sys::path::filename(Driver);
  if (Objects.size() <= limits::cli::kRelinkSerialObjects &&
      WorkBytes <= limits::cli::kRelinkSerialBytes &&
      (Name == "ld.lld" || Name.equals_insensitive("ld.lld.exe")))
    Args.push_back("--threads=1");
  llvm::append_range(Args, Objects);
  // This CLI command runs one linker synchronously. LLD matches script
  // selectors against the spelling of each object argument.
  SmallString<128> Previous;
  if (auto EC = sys::fs::current_path(Previous))
    return errorCodeToError(EC);
  if (auto EC = sys::fs::set_current_path(Directory))
    return createFileError(Directory, EC);
  std::string Detail;
  int Status =
      sys::ExecuteAndWait(Driver, Args, std::nullopt, {}, 0, 0, &Detail);
  if (auto EC = sys::fs::set_current_path(Previous))
    return createFileError(Previous, EC);
  if (Status)
    return createStringError("ELF linker exited with status %d: %s", Status,
                             Detail.c_str());
  return Error::success();
}

Expected<fs::path> linkDirectory(const fs::path &Work, const fs::path &Base,
                                 const std::vector<std::string> &Objects) {
  // A relative input may live above the manifest, for example ../lib/a.o.
  // Give those paths enough parents inside the private copy of the inputs.
  size_t Parents = 0;
  for (const std::string &Name : Objects) {
    if (!StringRef(Name).contains(".."))
      continue;
    const fs::path Path = fs::u8path(Name).lexically_normal();
    if (!Path.has_root_path())
      Parents = std::max(Parents, size_t(std::count(Path.begin(), Path.end(),
                                                    fs::path(".."))));
  }
  fs::path Directory = Work / "inputs";
  if (!Parents)
    return Directory;
  std::error_code EC;
  fs::path Ancestor = fs::canonical(Base.empty() ? fs::path(".") : Base, EC);
  if (EC)
    return createFileError(pathToUTF8(Base), EC);
  // Use the actual ancestor names so a sibling and the current directory
  // still name different files when both contain a unit.o.
  SmallVector<fs::path, 4> Components;
  for (size_t I = 0; I != Parents; ++I) {
    Components.push_back(Ancestor.has_relative_path() ? Ancestor.filename()
                                                      : fs::path("_"));
    Ancestor = Ancestor.parent_path();
  }
  for (const fs::path &Component : llvm::reverse(Components))
    Directory /= Component;
  return Directory;
}

Error publish(StringRef Bytes, StringRef Output, fs::perms Permissions) {
  using namespace neverd::support::atomic_output;
  auto Temp = sys::fs::TempFile::create(Output + ".tmp-%%%%%%");
  if (!Temp)
    return Temp.takeError();
  raw_fd_ostream Stream(Temp->FD, false);
  Stream << Bytes;
  Stream.flush();
  if (Stream.has_error()) {
    auto EC = Stream.error();
    Stream.clear_error();
    return joinErrors(errorCodeToError(EC), discardTemporaryOutput(*Temp));
  }
  return closeAndCommitTemporaryOutput(
      *Temp, Output, OutputMode::ReplaceExisting, Permissions);
}

Error relink(StringRef Output) {
  const bool Inplace = PatchStrat == InplaceMode;
  auto M = readManifest(PatchRelink, Inplace);
  if (!M)
    return M.takeError();
  auto Driver = resolveLinker(PatchLinkerPath);
  if (!Driver)
    return Driver.takeError();
  std::optional<std::string> OriginalDriver;
  if (PatchOriginalLinkerPath.getNumOccurrences()) {
    auto Path = resolveLinker(PatchOriginalLinkerPath);
    if (!Path)
      return Path.takeError();
    OriginalDriver.emplace(std::move(*Path));
  }
  auto SourceELF = readInput(InputFile);
  if (!SourceELF)
    return SourceELF.takeError();
  const MemoryBuffer &Input = *SourceELF->Bytes;
  // Apply the same structural and ISA/ABI checks as an ordinary ELF load.
  if (Error E = ELFLoader().validateBuffer(Input.getMemBufferRef()))
    return createFileError(InputFile, std::move(E));
  auto Old = inspect(Input, *M);
  if (!Old)
    return createFileError(InputFile, Old.takeError());

  SmallString<128> Temp;
  if (auto EC = sys::fs::createUniqueDirectory("neverd-relink", Temp))
    return errorCodeToError(EC);
  scope_exit Cleanup([&] { sys::fs::remove_directories(Temp); });
  if (auto EC = sys::fs::make_absolute(Temp))
    return createFileError(Temp, EC);
  const fs::path Work = fs::u8path(Temp.str().str());
  const fs::path Base = fs::u8path(PatchRelink.getValue()).parent_path();
  const auto Source = [&](StringRef P) { return Base / fs::u8path(P.str()); };
  const std::string Layout = pathToUTF8(Work / "layout.ld");
  const std::string Candidate = pathToUTF8(Work / "image.elf");
  if (Error E = copyInput(Source(M->Layout), Work / "layout.ld"))
    return E;
  auto Inputs = linkDirectory(Work, Base, M->Objects);
  if (!Inputs)
    return Inputs.takeError();
  const fs::path &Directory = *Inputs;
  std::error_code EC;
  fs::create_directories(Directory, EC);
  if (EC)
    return createFileError(pathToUTF8(Directory), EC);
  std::vector<std::string> Objects;
  fs::path Selected;
  size_t OtherBytes = 0, OriginalBytes = 0;
  for (const std::string &Name : M->Objects) {
    const fs::path Path = fs::u8path(Name);
    fs::path Staged = Directory / Path;
    std::string Argument = Name;
    // Keep absolute inputs, option-like filenames and repeated aliases in
    // distinct private slots. Substitution applies to one manifest entry.
    if (Path.has_root_path() || Name.front() == '-' || Name.front() == '@' ||
        sys::fs::exists(pathToUTF8(Staged))) {
      Staged = Work / std::to_string(Objects.size()) / Path.filename();
      Argument = pathToUTF8(Staged);
    }
    if (Staged.parent_path() != Directory) {
      fs::create_directories(Staged.parent_path(), EC);
      if (EC)
        return createFileError(pathToUTF8(Staged.parent_path()), EC);
    }
    if (Error E = copyInput(Source(Name), Staged))
      return E;
    Objects.push_back(std::move(Argument));
    const bool IsSelected = Name == M->Original;
    auto Size =
        checkedLinkInputSize(pathToUTF8(Staged), IsSelected ? M->Function : "",
                             !IsSelected && Old->Layout.Runtime);
    if (!Size)
      return Size.takeError();
    if (IsSelected) {
      Selected = Staged;
      OriginalBytes = *Size;
    } else {
      OtherBytes = SaturatingAdd(OtherBytes, *Size);
    }
  }
  const auto Link = [&](StringRef Linker, size_t SelectedBytes) {
    const size_t WorkBytes = std::max(Input.getBufferSize(),
                                      SaturatingAdd(OtherBytes, SelectedBytes));
    return linkImage(Linker, Layout, Candidate, Objects, pathToUTF8(Directory),
                     WorkBytes, Old->Layout, *M);
  };
  if (Error E = Link(OriginalDriver ? *OriginalDriver : *Driver, OriginalBytes))
    return E;
  if (Error E = verifyBaseline(Candidate, Input.getBuffer()))
    return E;
  // A successful replacement link must create its own output at this path.
  if (auto EC = sys::fs::remove(Candidate))
    return createFileError(Candidate, EC);

  if (Error E = copyInput(Source(M->Replacement), Selected))
    return E;
  auto ReplacementBytes =
      checkedLinkInputSize(pathToUTF8(Selected), M->Function);
  if (!ReplacementBytes)
    return ReplacementBytes.takeError();
  if (!Inplace)
    if (Error E = copyInput(Source(M->SectionLayout), Work / "layout.ld"))
      return E;
  if (Error E = Link(*Driver, *ReplacementBytes))
    return E;
  auto Product = readFile(Candidate);
  if (!Product)
    return Product.takeError();
  auto New = inspect(**Product, *M);
  if (!New)
    return New.takeError();
  if (Error E = verifyProduct(*Old, *New, Input.getBuffer(),
                              (*Product)->getBuffer(), *M, Inplace))
    return E;
  return publish((*Product)->getBuffer(), Output, SourceELF->Permissions);
}

} // namespace

int runRelinkPatch() {
  for (const auto &[Name, Opt] : cl::getRegisteredOptions(PatchCmd)) {
    if (Opt->getNumOccurrences() && Opt != &InputFile && Opt != &OutputFile &&
        Opt != &PatchRelink && Opt != &PatchLinkerPath &&
        Opt != &PatchOriginalLinkerPath && Opt != &PatchStrat &&
        Opt != &Verbose) {
      WithColor::error() << "--relink cannot be combined with --" << Name
                         << "\n";
      return 1;
    }
  }
  const std::string Output = patchOutputPath();
  if (Error E = relink(Output)) {
    WithColor::error() << toString(std::move(E)) << "\n";
    return 1;
  }
  outs() << "Relinked MIPS ELF: " << Output << "\n";
  return 0;
}

} // namespace neverd::cli

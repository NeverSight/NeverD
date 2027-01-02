//===- COFFInspector.cpp - PE and COFF field inspection ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// \file
// Preserve PE file offsets, RVAs and VAs through object inspection.
//
//===----------------------------------------------------------------------===//

#include "../../object/ObjectInspectorInternal.h"
#include "PEHybrid.h"
#include "PEResources.h"

#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/COFFLoaderUtils.h"
#include "neverd/loader/COFF/PEProgramExports.h"
#include "neverd/object/Limits.h"
#include "neverd/object/PELayout.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Object/COFF.h"
#include "llvm/TargetParser/Triple.h"

#include <algorithm>

using namespace llvm;
using namespace llvm::object;
namespace neverd::object {
namespace {

constexpr StringLiteral kOrder("little");
constexpr StringLiteral kDirectoryNames[] = {
    "Export table",
    "Import table",
    "Resources",
    "Exception table",
    "Certificate table",
    "Base relocations",
    "Debug",
    "Architecture",
    "Global pointer",
    "TLS",
    "Load configuration",
    "Bound imports",
    "Import address table",
    "Delay imports",
    "CLR",
};

using Mapping = coff_loader::detail::RawBackedSectionRange;

void peAddress(Report &Out, Field &Row, ArrayRef<Mapping> Sections,
               uint64_t ImageBase, uint32_t RVA, uint32_t Size) {
  if (!RVA || !Size) {
    Row.Status = "absent";
    return;
  }
  Out.target(Row, Coordinate::RVA, RVA, Size);
  auto Physical = coff_loader::detail::resolveUniqueRawBackedFileOffset(
      Sections, Out.data().size(), RVA, Size);
  if (!Physical) {
    auto Reason = toString(Physical.takeError());
    Row.Status =
        StringRef(Reason).contains("overlap") ? "ambiguous" : "unmapped";
    Row.Description += ". " + Reason;
    return;
  }
  Out.storage(Row, *Physical, Size);
  if (RVA <= UINT64_MAX - ImageBase)
    Out.target(Row, Coordinate::VA, ImageBase + RVA, Size);
}

// The metadata writer requires separate header and section storage.
// The inspector's fixed-width field copy is a separate operation.
bool supportsMetadata(const COFFObjectFile &Obj) {
  const auto Machine = coff_loader::objectArchitecture(Obj);
  return Machine == Arch::X86 || Machine == Arch::X64 || Machine == Arch::ARM ||
         Machine == Arch::AArch64;
}

bool separateHeaders(const COFFObjectFile &Obj, ArrayRef<Mapping> Sections) {
  const uint64_t Size = Obj.is64() ? Obj.getPE32PlusHeader()->SizeOfHeaders
                                   : Obj.getPE32Header()->SizeOfHeaders;
  const auto *Header = Obj.getCOFFHeader();
  const auto End = reinterpret_cast<const char *>(Header + 1) -
                   Obj.getData().data() + Header->SizeOfOptionalHeader +
                   Sections.size() * sizeof(coff_section);
  return Size >= End && Size <= Obj.getData().size() &&
         llvm::all_of(Sections, [Size](const Mapping &Section) {
           return !Section.RawSize || Section.FileOffset >= Size;
         });
}

template <typename Header>
void peHeader(const Header &PE, Report &Out, ArrayRef<Mapping> Sections,
              const COFFObjectFile &Obj) {
  Out.Summary["image_base"] = hex(PE.ImageBase);
  Out.Summary["entry_rva"] = PE.AddressOfEntryPoint
                                 ? json::Value(hex(PE.AddressOfEntryPoint))
                                 : json::Value(nullptr);
  if (!Out.wants("headers"))
    return;
#define PE_FIELD(F, Desc)                                                      \
  Out.field("pe.optional." #F, #F, PE.F, &PE.F, sizeof(PE.F), kOrder, Desc)
  PE_FIELD(Magic, "PE optional-header kind");
  PE_FIELD(MajorLinkerVersion, "Linker major version");
  PE_FIELD(MinorLinkerVersion, "Linker minor version");
  PE_FIELD(SizeOfCode, "Total code size");
  PE_FIELD(SizeOfInitializedData, "Total initialized data size");
  PE_FIELD(SizeOfUninitializedData, "Total uninitialized data size");
  PE_FIELD(BaseOfCode, "RVA of the code base");
  if constexpr (requires { PE.BaseOfData; })
    PE_FIELD(BaseOfData, "RVA of the initialized data base");
  PE_FIELD(ImageBase, "Preferred image base");
  PE_FIELD(SectionAlignment, "Section alignment in memory");
  PE_FIELD(FileAlignment, "Section alignment on disk");
  PE_FIELD(MajorOperatingSystemVersion, "Required OS major version");
  PE_FIELD(MinorOperatingSystemVersion, "Required OS minor version");
  const bool CanEdit = supportsMetadata(Obj) && separateHeaders(Obj, Sections);
  const auto ImageVersion = [&](StringRef Name, const auto &Part,
                                StringRef Description) {
    Field Row{("pe.optional." + Name).str(), Name.str(), hex(Part),
              Description.str()};
    Row.Encoding = Out.fileSpan(&Part, sizeof(Part));
    Row.ByteOrder = kOrder;
    Row.Editable = CanEdit && Row.Encoding.has_value();
    Row.Evidence["edit_format"] = "uint16";
    Out.add(std::move(Row));
  };
  ImageVersion("MajorImageVersion", PE.MajorImageVersion,
               "Image major version");
  ImageVersion("MinorImageVersion", PE.MinorImageVersion,
               "Image minor version");
  PE_FIELD(MajorSubsystemVersion, "Subsystem major version");
  PE_FIELD(MinorSubsystemVersion, "Subsystem minor version");
  PE_FIELD(Win32VersionValue, "Reserved Win32 version value");
  PE_FIELD(SizeOfImage, "Image size in memory");
  PE_FIELD(SizeOfHeaders, "File extent of the headers");
  PE_FIELD(CheckSum, "Image checksum");
  PE_FIELD(Subsystem, "Subsystem identifier");
  PE_FIELD(DLLCharacteristics, "Image characteristic bits");
  PE_FIELD(SizeOfStackReserve, "Reserved stack size");
  PE_FIELD(SizeOfStackCommit, "Committed stack size");
  PE_FIELD(SizeOfHeapReserve, "Reserved heap size");
  PE_FIELD(SizeOfHeapCommit, "Committed heap size");
  PE_FIELD(LoaderFlags, "Reserved loader bits");
  PE_FIELD(NumberOfRvaAndSize, "Declared directory count");
#undef PE_FIELD
  Field Entry{"pe.optional.AddressOfEntryPoint", "AddressOfEntryPoint",
              hex(PE.AddressOfEntryPoint), "Entry point RVA"};
  Entry.Encoding =
      Out.fileSpan(&PE.AddressOfEntryPoint, sizeof(PE.AddressOfEntryPoint));
  Entry.ByteOrder = kOrder;
  peAddress(Out, Entry, Sections, PE.ImageBase, PE.AddressOfEntryPoint, 1);
  if (Entry.Status == "ok") {
    Entry.Disassembly =
        llvm::any_of(Obj.sections(), [&](const SectionRef &Ref) {
          const auto &SH = *Obj.getCOFFSection(Ref);
          return (SH.Characteristics & COFF::IMAGE_SCN_MEM_EXECUTE) &&
                 PE.AddressOfEntryPoint >= SH.VirtualAddress &&
                 PE.AddressOfEntryPoint - SH.VirtualAddress <
                     getPESectionContentSize(SH.VirtualSize, SH.SizeOfRawData);
        });
  }
  Out.add(std::move(Entry));
}

template <typename Header> void coffHeader(const Header &COFF, Report &Out) {
#define COFF_FIELD(F, Desc)                                                    \
  Out.field("coff.header." #F, #F, COFF.F, &COFF.F, sizeof(COFF.F), kOrder,    \
            Desc)
  COFF_FIELD(Machine, "Machine identifier");
  COFF_FIELD(NumberOfSections, "Declared number of section headers");
  COFF_FIELD(TimeDateStamp, "COFF timestamp");
  COFF_FIELD(PointerToSymbolTable, "Physical symbol table offset");
  COFF_FIELD(NumberOfSymbols,
             "Number of symbol records, including auxiliary records");
  if constexpr (requires { COFF.Characteristics; }) {
    COFF_FIELD(SizeOfOptionalHeader, "File width of the optional header");
    COFF_FIELD(Characteristics, "COFF characteristic bits");
  } else {
    COFF_FIELD(Version, "BigObj version");
  }
#undef COFF_FIELD
}

void peDirectories(const COFFObjectFile &Obj, Report &Out,
                   ArrayRef<Mapping> Sections) {
  const auto DirCount =
      Obj.is64() ? uint32_t(Obj.getPE32PlusHeader()->NumberOfRvaAndSize)
                 : uint32_t(Obj.getPE32Header()->NumberOfRvaAndSize);
  const auto Fixed = Obj.is64() ? sizeof(pe32plus_header) : sizeof(pe32_header);
  const auto Available = Obj.getCOFFHeader()->SizeOfOptionalHeader;
  const auto Count =
      Available >= Fixed
          ? std::min<size_t>(DirCount,
                             (Available - Fixed) / sizeof(data_directory))
          : 0;
  if (Count < DirCount)
    Out.diagnostic("pe.directory_table_truncated",
                   "Declared data directory count exceeds the optional header");
  for (size_t Index = 0; Index < Count && !Out.stopped(); ++Index) {
    const auto *Dir = Obj.getDataDirectory(Index);
    if (!Dir)
      break;
    const bool Certificate = Index == COFF::CERTIFICATE_TABLE;
    const auto Label = Index < std::size(kDirectoryNames)
                           ? kDirectoryNames[Index].str()
                           : "Directory " + std::to_string(Index);
    const uint32_t Location = Dir->RelativeVirtualAddress;
    const uint32_t Size = Dir->Size;
    const std::string ID = "pe.directory." + std::to_string(Index);
    Field Row{ID, Label, hex(Location),
              Certificate ? "Certificate table physical file offset"
                          : "Data directory relative virtual address"};
    Row.Encoding = Out.fileSpan(Dir, sizeof(*Dir));
    Row.ByteOrder = kOrder;
    if (!Location && !Size) {
      Row.Status = "absent";
    } else if (Certificate) {
      if (!Location || !Size)
        Row.Status = "malformed";
      else
        Out.storage(Row, Location, Size);
    } else {
      peAddress(Out, Row, Sections, Obj.getImageBase(), Location, Size);
    }
    Out.add(std::move(Row));
  }
}

void userMetadata(const COFFObjectFile &Obj, bool PE, Report &Out) {
  constexpr StringRef Magic("NeverD\1\0", 8);
  constexpr uint64_t Width = 8;
  const auto Data = Obj.getData();
  const auto Size = Magic.size() + Width;
  const bool Qualified = supportsMetadata(Obj);
  const auto add = [&](uint64_t At, llvm::StringRef FieldID) {
    if (At > Data.size() || Size > Data.size() - At ||
        !Data.substr(At, Size).starts_with(Magic))
      return;
    Field Row{FieldID.str(), "NeverD User Metadata", "",
              "Eight user-owned bytes in the NeverD metadata record"};
    Row.Encoding = Out.fileSpan(At + Magic.size(), Width);
    Row.Value = toHex(Data.substr(At + Magic.size(), Width), true);
    Row.Editable = Qualified;
    Out.add(std::move(Row));
  };
  if (PE) {
    // For the linked image profile the opt-in record is a final overlay
    // trailer. Directories with separately stored bytes and COFF line/symbol
    // inventories can also own overlay storage and disqualify this profile.
    if (Data.size() < Size || !Obj.getCOFFHeader() ||
        Obj.getCOFFHeader()->PointerToSymbolTable)
      return;
    const auto *Debug = Obj.getDataDirectory(COFF::DEBUG_DIRECTORY);
    const auto *Cert = Obj.getDataDirectory(COFF::CERTIFICATE_TABLE);
    if ((Debug && (Debug->RelativeVirtualAddress || Debug->Size)) ||
        (Cert && (Cert->RelativeVirtualAddress || Cert->Size)))
      return;
    const uint64_t At = Data.size() - Size;
    const auto Headers = Obj.is64()
                             ? uint32_t(Obj.getPE32PlusHeader()->SizeOfHeaders)
                             : uint32_t(Obj.getPE32Header()->SizeOfHeaders);
    if (At < Headers)
      return;
    for (const auto &S : Obj.sections()) {
      const auto *Header = Obj.getCOFFSection(S);
      if (Out.stopped() || Header->PointerToRelocations ||
          Header->PointerToLinenumbers ||
          uint64_t(Header->PointerToRawData) + Header->SizeOfRawData > At)
        return;
    }
    add(At, "pe.metadata.trailer");
    return;
  }

  if (!Obj.getCOFFHeader() || Obj.getCOFFHeader()->PointerToSymbolTable)
    return;
  for (const auto &S : Obj.sections()) {
    if (Out.stopped())
      return;
    const auto *Header = Obj.getCOFFSection(S);
    if (StringRef(Header->Name, sizeof(Header->Name)).split('\0').first !=
            ".ndmeta" ||
        !(Header->Characteristics & COFF::IMAGE_SCN_LNK_REMOVE) ||
        (Header->Characteristics &
         (COFF::IMAGE_SCN_MEM_EXECUTE | COFF::IMAGE_SCN_CNT_CODE |
          COFF::IMAGE_SCN_LNK_COMDAT)) ||
        Header->SizeOfRawData != Size)
      continue;
    const uint64_t At = Header->PointerToRawData;
    bool Unique = true;
    for (const auto &Other : Obj.sections()) {
      if (Out.stopped())
        return;
      const auto *Range = Obj.getCOFFSection(Other);
      const auto HeaderSpan = Out.fileSpan(Range, sizeof(*Range));
      const uint64_t Start = Range->PointerToRawData;
      const uint64_t End = Start + Range->SizeOfRawData;
      if (!HeaderSpan || At < HeaderSpan->Start + HeaderSpan->Size ||
          Range->PointerToRelocations || Range->PointerToLinenumbers ||
          (Range != Header && Start < At + Size && At < End)) {
        Unique = false;
        break;
      }
    }
    if (Unique)
      add(At, "coff.metadata." + std::to_string(Obj.getSectionID(S)));
  }
}

Error peImports(const COFFObjectFile &Obj, Report &Out,
                ArrayRef<Mapping> Sections) {
  BinaryImage Image;
  Image.Format = BinaryFormat::COFF;
  Image.Bits = Obj.is64() ? Bitness::Bits64 : Bitness::Bits32;
  Image.Base = Obj.getImageBase();
  // The processor the loader reads the image as.
  Image.Arch = coff_loader::objectArchitecture(Obj);
  coff_loader::parseImports(Obj, Image);
  for (const auto &Diagnostic : Image.LoadDiagnostics)
    Out.diagnostic(Diagnostic.Code, Diagnostic.Message);
  for (const auto &Import : Image.Imports) {
    if (Out.stopped())
      break;
    const uint32_t RVA = Import.IATAddr - Image.Base;
    Field Row{"pe.import." + hex(RVA), Import.Module + "!" + Import.Name,
              hex(RVA), "Import address table slot"};
    if (auto Symbol = unrealSymbolEvidence(Import.Name, "import_prefix"))
      Row.Evidence["unreal_symbol"] = std::move(*Symbol);
    peAddress(Out, Row, Sections, Image.Base, RVA, Image.getPointerSize());
    Out.add(std::move(Row));
  }
  return Error::success();
}

Error peExports(const COFFObjectFile &Obj, Report &Out,
                ArrayRef<Mapping> Sections) {
  const auto *Directory = Obj.getDataDirectory(COFF::EXPORT_TABLE);
  if (!Directory || (!Directory->Size && !Directory->RelativeVirtualAddress))
    return Error::success();
  auto Exports = readPEProgramExports(arrayRefFromStringRef(Obj.getData()));
  if (!Exports) {
    Out.diagnostic("pe.export_directory_invalid",
                   toString(Exports.takeError()));
    return Error::success();
  }
  for (const auto &Export : Exports->Entries) {
    if (Out.stopped())
      break;
    std::string Names;
    for (const auto &Name : Export.Names) {
      if (!Names.empty())
        Names += ", ";
      Names += Name;
    }
    Field Row{"pe.export." + std::to_string(Export.Ordinal),
              Names.empty() ? "Ordinal " + std::to_string(Export.Ordinal)
                            : std::move(Names),
              hex(Export.RVA), "Export address table entry"};
    json::Array Symbols;
    for (const auto &Name : Export.Names)
      if (auto Symbol = unrealSymbolEvidence(Name, "export_prefix"))
        Symbols.push_back(std::move(*Symbol));
    if (!Symbols.empty())
      Row.Evidence["unreal_symbols"] = std::move(Symbols);
    if (Export.Kind == PEExportKind::Forwarder)
      Row.Description = "Forwarded to " + Export.Forwarder;
    else if (Export.Kind == PEExportKind::Hole)
      Row.Status = "absent";
    else
      peAddress(Out, Row, Sections, Obj.getImageBase(), Export.RVA, 1);
    Out.add(std::move(Row));
  }
  return Error::success();
}

/// The CHPE metadata of an ARM64EC or ARM64X image, as the loader reads
/// it: what machine each range of its code is for, where its x64 thunks
/// lead, and the auxiliary IAT slots its ARM64EC code calls imports through.
Error peHybrid(const COFFObjectFile &Obj, Report &Out,
               ArrayRef<Mapping> Sections) {
  BinaryImage Image;
  Image.Format = BinaryFormat::COFF;
  Image.Bits = Obj.is64() ? Bitness::Bits64 : Bitness::Bits32;
  Image.Base = Obj.getImageBase();
  Image.Arch = coff_loader::objectArchitecture(Obj);
  if (Error Failure = coff_loader::readHybridMetadata(Obj, Image, Image.Base)) {
    Out.diagnostic("pe.hybrid_metadata_invalid", toString(std::move(Failure)));
    return Error::success();
  }
  coff_loader::parseImports(Obj, Image);
  coff_loader::readHybridImportSlots(Obj, Image, Image.Base);
  static const char *const Machines[] = {"ARM64", "ARM64EC", "x64"};
  for (const HybridCodeRange &Range : Image.HybridCodeRanges) {
    if (Out.stopped())
      return Error::success();
    const uint64_t RVA = Range.Start - Image.Base;
    const uint64_t Size = Range.End - Range.Start;
    Field Row{"pe.hybrid.code." + hex(RVA),
              Machines[static_cast<unsigned>(Range.Kind)], hex(Size),
              Range.Kind == HybridCodeKind::Amd64
                  ? "Code for x64, which the image's x64 view reads"
                  : "Code the image's AArch64 view reads"};
    peAddress(Out, Row, Sections, Image.Base, RVA, Size);
    Out.add(std::move(Row));
  }
  for (const auto &[Thunk, Code] : Image.HybridRedirections) {
    if (Out.stopped())
      return Error::success();
    const uint64_t RVA = Thunk - Image.Base;
    Field Row{"pe.hybrid.redirect." + hex(RVA), "x64 thunk",
              hex(Code - Image.Base),
              "Leads x64 callers to the ARM64EC code at this RVA"};
    peAddress(Out, Row, Sections, Image.Base, RVA, 1);
    Out.add(std::move(Row));
  }
  for (const auto &[Mirror, Slot] : Image.HybridAuxiliaryImportSlots) {
    if (Out.stopped())
      return Error::success();
    const Import *Imp = Image.findImportAt(Mirror);
    const uint64_t RVA = Mirror - Image.Base;
    Field Row{"pe.hybrid.aux." + hex(RVA),
              Imp ? Imp->Module + "!" + Imp->Name : std::string("Import"),
              hex(Slot - Image.Base),
              "Auxiliary IAT slot ARM64EC code calls through, mirroring the "
              "IAT slot at this RVA"};
    peAddress(Out, Row, Sections, Image.Base, RVA, Image.getPointerSize());
    Out.add(std::move(Row));
  }
  return Error::success();
}

/// Text for a field's value: at most a field's bytes, cut at a character.
std::string fieldText(StringRef Text) {
  if (Text.size() <= object::limits::kMaxFieldBytes)
    return Text.str();
  size_t End = object::limits::kMaxFieldBytes;
  while (End && (static_cast<unsigned char>(Text[End]) & 0xC0) == 0x80)
    --End;
  return Text.take_front(End).str();
}

std::string resourceType(const coff_loader::ResourceKey &Type) {
  if (Type.Id)
    if (const StringRef Name = coff_loader::resourceTypeName(*Type.Id);
        !Name.empty())
      return Name.str();
  return Type.text();
}

std::string version(uint32_t MS, uint32_t LS) {
  return std::to_string(MS >> 16) + "." + std::to_string(MS & 0xFFFF) + "." +
         std::to_string(LS >> 16) + "." + std::to_string(LS & 0xFFFF);
}

// Only the fixed version words in ordinary, uniquely owned read-only data
// are candidates. A decoded resource does not by itself prove ownership.
bool versionStorage(const COFFObjectFile &Obj, ArrayRef<Mapping> Sections,
                    const coff_loader::ResourceLeaf &Leaf,
                    ArrayRef<uint8_t> Bytes) {
  auto At = coff_loader::detail::resolveUniqueRawBackedFileOffset(
      Sections, Obj.getData().size(), Leaf.DataRVA, Leaf.Size);
  if (!At) {
    consumeError(At.takeError());
    return false;
  }
  if (Obj.getData().data() + *At !=
      reinterpret_cast<const char *>(Bytes.data()))
    return false;
  const auto *Resources = Obj.getDataDirectory(COFF::RESOURCE_TABLE);
  if (Leaf.DataRVA < Resources->RelativeVirtualAddress ||
      uint64_t(Leaf.DataRVA) + Leaf.Size >
          uint64_t(Resources->RelativeVirtualAddress) + Resources->Size)
    return false;
  bool Found = false;
  for (const auto &Section : Obj.sections()) {
    const auto &Header = *Obj.getCOFFSection(Section);
    const uint64_t Begin = Header.PointerToRawData;
    if (Begin + Header.SizeOfRawData <= *At || Begin >= *At + Leaf.Size)
      continue;
    if (Found || (Header.Characteristics &
                  (COFF::IMAGE_SCN_MEM_EXECUTE | COFF::IMAGE_SCN_CNT_CODE |
                   COFF::IMAGE_SCN_MEM_WRITE)))
      return false;
    Found = true;
  }
  return Found;
}

/// The resources of a PE image, as its resource tree lists them, and the
/// text of its version information, string tables, message tables and
/// manifests.
Error peResources(const COFFObjectFile &Obj, Report &Out,
                  ArrayRef<Mapping> Sections) {
  auto Leaves =
      coff_loader::readResources(Obj, object::limits::kMaxResourceEntries);
  if (!Leaves) {
    Out.diagnostic("pe.resources_invalid", toString(Leaves.takeError()));
    return Error::success();
  }
  // Version resources for different languages may disagree.
  const bool SingleVersion =
      Out.wants("version") &&
      std::count_if(Leaves->begin(), Leaves->end(),
                    [](const auto &R) { return R.Type.Id == 16u; }) == 1;
  const bool CanEdit = Out.wants("version") && supportsMetadata(Obj) &&
                       separateHeaders(Obj, Sections);
  const uint64_t Base = Obj.getImageBase();
  uint64_t Index = 0;
  for (const coff_loader::ResourceLeaf &Leaf : *Leaves) {
    if (Out.stopped())
      return Error::success();
    const uint64_t Current = Index++;
    const std::string Path = resourceType(Leaf.Type) + "/" + Leaf.Name.text() +
                             "/" + Leaf.Language.text();
    if (Out.wants("resources")) {
      Field Row{"pe.resource." + std::to_string(Current), Path, hex(Leaf.Size),
                "Resource data of type, name and language " + Path +
                    ", code page " + std::to_string(Leaf.CodePage)};
      peAddress(Out, Row, Sections, Base, Leaf.DataRVA, Leaf.Size);
      Out.add(std::move(Row));
      continue;
    }
    const std::optional<uint32_t> Type = Leaf.Type.Id;
    const bool Wanted = (Type == 16u && Out.wants("version")) ||
                        (Type == 6u && Out.wants("strings")) ||
                        (Type == 11u && Out.wants("messages")) ||
                        (Type == 24u && Out.wants("manifests")) ||
                        (Type == 5u && Out.wants("dialogs")) ||
                        (Type == 4u && Out.wants("menus")) ||
                        (Type == 9u && Out.wants("accelerators"));
    if (!Wanted)
      continue;
    ArrayRef<uint8_t> Bytes;
    if (Error Failure = Obj.getRvaAndSizeAsBytes(Leaf.DataRVA, Leaf.Size, Bytes,
                                                 "resource data")) {
      Out.diagnostic("pe.resource_unmapped",
                     Path + ": " + toString(std::move(Failure)));
      continue;
    }
    const std::string Key = std::to_string(Current);
    const std::string Language = Leaf.Language.text();
    if (*Type == 16u) {
      auto Info = coff_loader::decodeVersionInfo(Bytes);
      if (!Info) {
        Out.diagnostic("pe.version_invalid",
                       Path + ": " + toString(Info.takeError()));
        continue;
      }
      if (SingleVersion)
        inspectUnrealModule(Out, *Info);
      if (const auto &F = Info->Fixed) {
        const bool Writable =
            CanEdit && versionStorage(Obj, Sections, Leaf, Bytes);
        const auto Version = [&](StringRef Name, uint32_t MS, uint32_t LS,
                                 uint32_t Offset, StringRef Description) {
          Field Row{"pe.version." + Key + "." + Name.str(), Name.str(),
                    version(MS, LS), Description.str()};
          Row.Encoding = Out.fileSpan(Bytes.data() + Offset, 8);
          Row.ByteOrder = kOrder;
          Row.Editable = Writable && Row.Encoding.has_value();
          Row.Evidence["edit_format"] = "version";
          Out.add(std::move(Row));
        };
        Version("FileVersion", F->FileVersionMS, F->FileVersionLS,
                F->FileVersionOffset, "Fixed file version");
        Version("ProductVersion", F->ProductVersionMS, F->ProductVersionLS,
                F->ProductVersionOffset, "Fixed product version");
        Out.add({"pe.version." + Key + ".FileFlags", "FileFlags",
                 hex(F->FileFlags & F->FileFlagsMask), "Fixed file flags"});
        Out.add({"pe.version." + Key + ".FileOS", "FileOS", hex(F->FileOS),
                 "Operating system the file is for"});
        Out.add({"pe.version." + Key + ".FileType", "FileType",
                 hex(F->FileType), "Kind of file"});
      }
      uint64_t Entry = 0;
      for (const coff_loader::VersionString &S : Info->Strings)
        Out.add({"pe.version." + Key + ".string." + std::to_string(Entry++),
                 S.Key, fieldText(S.Value),
                 "Version string of table " + S.Table});
      for (const auto &[Lang, CodePage] : Info->Translations)
        Out.add({"pe.version." + Key + ".translation." + hex(Lang) + "." +
                     hex(CodePage),
                 "Translation", hex(Lang) + " " + hex(CodePage),
                 "Language and code page the version information names"});
    } else if (*Type == 6u) {
      if (!Leaf.Name.Id) {
        Out.diagnostic("pe.string_table_invalid",
                       Path + ": a string table block is named, not numbered");
        continue;
      }
      auto Strings = coff_loader::decodeStringTable(*Leaf.Name.Id, Bytes);
      if (!Strings) {
        Out.diagnostic("pe.string_table_invalid",
                       Path + ": " + toString(Strings.takeError()));
        continue;
      }
      for (const auto &[Id, Text] : *Strings)
        Out.add({"pe.string." + Language + "." + std::to_string(Id),
                 std::to_string(Id), fieldText(Text),
                 "String table entry, language " + Language});
    } else if (*Type == 11u) {
      auto Messages = coff_loader::decodeMessageTable(
          Bytes, object::limits::kMaxResourceMessages);
      if (!Messages) {
        Out.diagnostic("pe.message_table_invalid",
                       Path + ": " + toString(Messages.takeError()));
        continue;
      }
      for (const auto &[Id, Text] : *Messages)
        Out.add({"pe.message." + Language + "." + hex(Id), hex(Id),
                 fieldText(Text), "Message table entry, language " + Language});
    } else if (*Type == 5u) {
      auto D =
          coff_loader::decodeDialog(Bytes, object::limits::kMaxDialogControls);
      if (!D) {
        Out.diagnostic("pe.dialog_invalid",
                       Path + ": " + toString(D.takeError()));
        continue;
      }
      const std::string Name = Leaf.Name.text();
      Out.add({"pe.dialog." + Key, Name, fieldText(D->Title),
               "Dialog " + Name + ", " + std::to_string(D->Width) + " by " +
                   std::to_string(D->Height) + " units, " +
                   std::to_string(D->Controls.size()) + " controls" +
                   (D->Font.empty() ? "" : ", font " + D->Font)});
      uint64_t Control = 0;
      for (const coff_loader::DialogControl &C : D->Controls)
        Out.add({"pe.dialog." + Key + ".control." + std::to_string(Control++),
                 Name + "/" + std::to_string(C.Id), fieldText(C.Text),
                 C.Class + " control of dialog " + Name + " at " +
                     std::to_string(C.X) + "," + std::to_string(C.Y)});
    } else if (*Type == 4u) {
      auto Items = coff_loader::decodeMenu(Bytes, object::limits::kMaxMenuItems,
                                           object::limits::kMaxMenuDepth);
      if (!Items) {
        Out.diagnostic("pe.menu_invalid",
                       Path + ": " + toString(Items.takeError()));
        continue;
      }
      const std::string Name = Leaf.Name.text();
      uint64_t Item = 0;
      for (const coff_loader::MenuItem &M : *Items)
        Out.add(
            {"pe.menu." + Key + "." + std::to_string(Item++),
             fieldText(M.Separator
                           ? StringRef(M.Path).rtrim().str() + " (separator)"
                           : M.Path),
             M.Id ? std::to_string(*M.Id) : std::string(),
             std::string(M.Popup ? "Submenu" : "Item") + " of menu " + Name});
    } else if (*Type == 9u) {
      auto Table = coff_loader::decodeAccelerators(Bytes);
      if (!Table) {
        Out.diagnostic("pe.accelerators_invalid",
                       Path + ": " + toString(Table.takeError()));
        continue;
      }
      const std::string Name = Leaf.Name.text();
      uint64_t Entry = 0;
      for (const coff_loader::Accelerator &A : *Table) {
        // FVIRTKEY names a virtual key; otherwise the key is a character.
        std::string Keys;
        if (A.Flags & 0x08)
          Keys += "Ctrl+";
        if (A.Flags & 0x10)
          Keys += "Alt+";
        if (A.Flags & 0x04)
          Keys += "Shift+";
        if (!(A.Flags & 0x01) && A.Key >= 0x20 && A.Key < 0x7F)
          Keys += "'" + std::string(1, char(A.Key)) + "'";
        else
          Keys += (A.Flags & 0x01 ? "VK " : "") + hex(A.Key);
        Out.add({"pe.accelerator." + Key + "." + std::to_string(Entry++), Keys,
                 std::to_string(A.Id),
                 "Accelerator of table " + Name + ", command id"});
      }
    } else {
      Field Row{
          "pe.manifest." + Key, Path,
          fieldText(StringRef(reinterpret_cast<const char *>(Bytes.data()),
                              Bytes.size())),
          "Manifest, " + std::to_string(Bytes.size()) + " bytes"};
      peAddress(Out, Row, Sections, Base, Leaf.DataRVA, Leaf.Size);
      Out.add(std::move(Row));
    }
  }
  return Error::success();
}

} // namespace

Error inspectCOFF(const COFFObjectFile &Obj, Report &Out) {
  const bool PE = Obj.getPE32Header() || Obj.getPE32PlusHeader();
  Out.Summary["format"] = PE ? "pe" : "coff";
  Out.Summary["profile"] = Obj.getPE32PlusHeader()     ? "pe32+"
                           : Obj.getPE32Header()       ? "pe32"
                           : Obj.getCOFFBigObjHeader() ? "bigobj"
                                                       : "coff";
  Out.Summary["file_kind"] = PE ? "image" : "object";
  const auto Architecture = coff_loader::objectArchitecture(Obj);
  Out.Summary["architecture"] = Architecture == Arch::RISCV32 ? "riscv32"
                                : Architecture == Arch::RISCV64
                                    ? "riscv64"
                                    : Triple::getArchTypeName(Obj.getArch());
  if (const auto *Image = Obj.getPE32Header())
    Out.Summary["subsystem"] = hex(Image->Subsystem);
  else if (const auto *Image = Obj.getPE32PlusHeader())
    Out.Summary["subsystem"] = hex(Image->Subsystem);
  Out.Summary["byte_order"] = kOrder;
  const auto *Cert =
      PE ? Obj.getDataDirectory(COFF::CERTIFICATE_TABLE) : nullptr;
  Out.Summary["signature"] =
      Cert && (Cert->RelativeVirtualAddress || Cert->Size)
          ? "present_unverified"
          : "absent";

  if (Cert) {
    Out.CertificateDirectory = Out.fileSpan(Cert, sizeof(*Cert));
    const uint64_t At = Cert->RelativeVirtualAddress;
    const uint64_t EndOfHeaders =
        Obj.is64() ? uint32_t(Obj.getPE32PlusHeader()->SizeOfHeaders)
                   : uint32_t(Obj.getPE32Header()->SizeOfHeaders);
    if (At && Cert->Size && At >= EndOfHeaders && Out.CertificateDirectory &&
        At >=
            Out.CertificateDirectory->Start + Out.CertificateDirectory->Size &&
        Out.fileSpan(At, Cert->Size))
      Out.CertificateOffset = At;
  }
  Out.tables({{"headers", "Headers"},
              {"sections", "Sections"},
              {"symbols", "Symbols"},
              {"relocations", "Relocations"},
              {"metadata", "User Metadata"}});
  if (PE)
    Out.tables({{"directories", "Data Directories"},
                {"imports", "Imports"},
                {"exports", "Exports"},
                {"overlay", "File Overlay"}});
  const bool Hybrid = PE && Obj.getCHPEMetadata() &&
                      (Obj.getMachine() == COFF::IMAGE_FILE_MACHINE_ARM64EC ||
                       Obj.getMachine() == COFF::IMAGE_FILE_MACHINE_ARM64X);
  if (Hybrid)
    Out.tables({{"hybrid", "Hybrid Code"}});
  const data_directory *ResourceTable =
      PE ? Obj.getDataDirectory(COFF::RESOURCE_TABLE) : nullptr;
  const bool Resources = ResourceTable &&
                         ResourceTable->RelativeVirtualAddress &&
                         ResourceTable->Size;
  if (Resources)
    Out.tables({{"resources", "Resources"},
                {"version", "Version Information"},
                {"strings", "String Tables"},
                {"messages", "Message Tables"},
                {"manifests", "Manifests"},
                {"dialogs", "Dialogs"},
                {"menus", "Menus"},
                {"accelerators", "Accelerators"}});
  const bool WantsResources =
      Resources &&
      (Out.wants("resources") || Out.wants("version") || Out.wants("strings") ||
       Out.wants("messages") || Out.wants("manifests") ||
       Out.wants("dialogs") || Out.wants("menus") || Out.wants("accelerators"));

  std::vector<Mapping> Sections;
  if (PE && (Out.wants("headers") || Out.wants("directories") ||
             Out.wants("imports") || Out.wants("exports") ||
             Out.wants("hybrid") || WantsResources)) {
    for (const auto &Sec : Obj.sections()) {
      if (Out.stopped())
        return Error::success();
      const auto *Header = Obj.getCOFFSection(Sec);
      Sections.push_back({Header->VirtualAddress, Header->VirtualSize,
                          Header->PointerToRawData, Header->SizeOfRawData});
    }
  }
  if (const auto *Optional = Obj.getPE32PlusHeader())
    peHeader(*Optional, Out, Sections, Obj);
  else if (const auto *Optional = Obj.getPE32Header())
    peHeader(*Optional, Out, Sections, Obj);

  if (PE && !Out.Selection &&
      (Out.wants("headers") || Out.wants("version") || Out.wants(""))) {
    inspectUnrealFingerprint(Out);
    const uint64_t ImageBase =
        Obj.is64() ? Obj.getPE32PlusHeader()->ImageBase
                   : uint64_t(Obj.getPE32Header()->ImageBase);
    std::vector<UnrealSectionView> UnrealSections;
    const auto RawFile = arrayRefFromStringRef(Out.data());
    for (const auto &Sec : Obj.sections()) {
      const auto *Header = Obj.getCOFFSection(Sec);
      if (!Header || Header->SizeOfRawData == 0)
        continue;
      if (Header->PointerToRawData >= RawFile.size())
        continue;
      const size_t Avail = std::min<size_t>(
          Header->SizeOfRawData, RawFile.size() - Header->PointerToRawData);
      const bool Exec =
          (Header->Characteristics & COFF::IMAGE_SCN_MEM_EXECUTE) != 0 ||
          (Header->Characteristics & COFF::IMAGE_SCN_CNT_CODE) != 0;
      UnrealSections.push_back(
          {Header->PointerToRawData, ImageBase + Header->VirtualAddress,
           RawFile.slice(Header->PointerToRawData, Avail), Exec, Obj.is64()});
    }
    inspectUnrealBinaryIdentity(Out, UnrealSections);
  }

  if (Out.wants("headers")) {
    if (auto *DOS = Obj.getDOSHeader()) {
      Out.field("pe.dos.AddressOfNewExeHeader", "AddressOfNewExeHeader",
                DOS->AddressOfNewExeHeader, &DOS->AddressOfNewExeHeader,
                sizeof(DOS->AddressOfNewExeHeader), kOrder, "PE header offset");
    }
    if (auto *Header = Obj.getCOFFHeader())
      coffHeader(*Header, Out);
    else if (auto *Header = Obj.getCOFFBigObjHeader())
      coffHeader(*Header, Out);
  } else if (Out.wants("metadata")) {
    userMetadata(Obj, PE, Out);
  } else if (PE && Out.wants("directories")) {
    peDirectories(Obj, Out, Sections);
  } else if (PE && Out.wants("imports")) {
    return peImports(Obj, Out, Sections);
  } else if (PE && Out.wants("exports")) {
    return peExports(Obj, Out, Sections);
  } else if (Hybrid && Out.wants("hybrid")) {
    return peHybrid(Obj, Out, Sections);
  } else if (WantsResources) {
    return peResources(Obj, Out, Sections);
  } else if (Out.wants("sections") || Out.wants("relocations") ||
             Out.wants("overlay")) {
    uint64_t OverlayStart = 0;
    if (Out.wants("overlay"))
      OverlayStart = Obj.is64()
                         ? uint32_t(Obj.getPE32PlusHeader()->SizeOfHeaders)
                         : uint32_t(Obj.getPE32Header()->SizeOfHeaders);
    for (const auto &Sec : Obj.sections()) {
      if (Out.stopped())
        return Error::success();
      const auto *Header = Obj.getCOFFSection(Sec);
      const auto ID = std::to_string(Obj.getSectionID(Sec));
      if (Out.wants("overlay")) {
        OverlayStart =
            std::max(OverlayStart, uint64_t(Header->PointerToRawData) +
                                       Header->SizeOfRawData);
        continue;
      }
      if (Out.wants("relocations")) {
        for (const auto &Rel : Sec.relocations()) {
          if (Out.stopped())
            return Error::success();
          const auto *Record = Obj.getCOFFRelocation(Rel);
          const auto Encoding = Out.fileSpan(Record, sizeof(*Record));
          if (!Encoding)
            return createStringError(inconvertibleErrorCode(),
                                     "COFF relocation lies outside the file");
          SmallString<32> Type;
          Rel.getTypeName(Type);
          Field Row{"coff.relocation." + hex(Encoding->Start), Type.str().str(),
                    hex(Rel.getOffset()), "Section-relative relocation offset"};
          Row.Encoding = Encoding;
          Row.ByteOrder = kOrder;
          Out.add(std::move(Row));
        }
        continue;
      }
      auto Name = Sec.getName();
      if (!Name)
        return Name.takeError();
      const uint64_t MappedSize =
          getPESectionContentSize(Header->VirtualSize, Header->SizeOfRawData);
      Field Row{"coff.section." + ID, Name->str(),
                hex(PE ? MappedSize : Sec.getSize()),
                "Section size. Flags: " + hex(Header->Characteristics) +
                    ". Raw size: " + hex(Header->SizeOfRawData)};
      Row.Encoding = Out.fileSpan(Header, sizeof(*Header));
      Row.ByteOrder = kOrder;
      if (Header->PointerToRawData)
        Out.storage(Row, Header->PointerToRawData, Header->SizeOfRawData);
      if (PE && MappedSize) {
        const uint64_t RVA = Header->VirtualAddress;
        Out.target(Row, Coordinate::RVA, RVA, MappedSize);
        if (RVA <= UINT64_MAX - Obj.getImageBase())
          Out.target(Row, Coordinate::VA, Obj.getImageBase() + RVA, MappedSize);
      }
      Out.add(std::move(Row));
    }
    if (OverlayStart && OverlayStart < Obj.getData().size()) {
      const uint64_t Size = Obj.getData().size() - OverlayStart;
      Field Row{"pe.overlay", "Trailing file data", hex(Size),
                "File bytes after all declared section data"};
      Out.storage(Row, OverlayStart, Size);
      Out.add(std::move(Row));
    }
  } else if (Out.wants("symbols")) {
    const auto Search = Out.symbolSearch("coff.symbol.");
    for (const auto &Symbol : Obj.symbols()) {
      if (Out.stopped())
        break;
      auto Name = Symbol.getName();
      if (!Name)
        return Name.takeError();
      const auto Raw = Obj.getCOFFSymbol(Symbol);
      Out.addSymbol(
          Search, Obj.getSymbolIndex(Raw), *Name, Raw.getValue(),
          [&](Field &Row) {
            Row.Encoding =
                Out.fileSpan(Raw.getRawPtr(), Obj.getSymbolTableEntrySize());
            Row.ByteOrder = kOrder;
          },
          [] { return "COFF symbol value"; });
    }
  }
  return Error::success();
}

} // namespace neverd::object

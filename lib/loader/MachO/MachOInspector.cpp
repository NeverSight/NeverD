//===- MachOInspector.cpp - Mach-O container and slice queries ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// \file
// Locate fields and their targets through the shared Mach-O readers.
//
//===----------------------------------------------------------------------===//

#include "../../object/ObjectInspectorInternal.h"
#include "MachOFileset.h"

#include "neverd/loader/MachO/MachOLoaderUtils.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Object/MachO.h"
#include "llvm/Object/MachOUniversal.h"
#include "llvm/Support/Errc.h"
#include "llvm/TargetParser/Triple.h"

using namespace llvm;
using namespace llvm::object;
namespace neverd::object {
namespace {

StringRef commandName(uint32_t Command) {
  switch (Command) {
#define HANDLE_LOAD_COMMAND(Name, Code, Layout)                                \
  case MachO::Name:                                                            \
    return #Name;
#include "llvm/BinaryFormat/MachO.def"
  default:
    return "Unknown load command";
  }
}

StringRef fixedName(const char *Name, unsigned Width) {
  return StringRef(Name, Width).split('\0').first;
}

template <typename Header>
void headers(const Header &H, Report &Out, const char *Data, StringRef Order) {
#define MACH_FIELD(F, Desc)                                                    \
  Out.field("macho.header." #F, #F, H.F, Data + offsetof(Header, F),           \
            sizeof(H.F), Order, Desc)
  MACH_FIELD(magic, "Mach-O magic");
  MACH_FIELD(cputype, "CPU type");
  MACH_FIELD(cpusubtype, "CPU subtype and capabilities");
  MACH_FIELD(filetype, "File kind");
  MACH_FIELD(ncmds, "Number of load commands");
  MACH_FIELD(sizeofcmds, "Byte extent of load commands");
  MACH_FIELD(flags, "Header flag bits");
  if constexpr (requires { H.reserved; })
    MACH_FIELD(reserved, "Reserved header field");
#undef MACH_FIELD
}

template <typename Section>
void section(const Section &S, const char *Storage, StringRef Key,
             StringRef Order, bool Relocatable, Report &Out) {
  const auto Type = S.flags & MachO::SECTION_TYPE;
  Field Row{Key.str(), fixedName(S.sectname, sizeof(S.sectname)).str(),
            hex(S.size),
            "Segment: " + fixedName(S.segname, sizeof(S.segname)).str() +
                ". Flags: " + hex(S.flags)};
  Row.Encoding = Out.fileSpan(Storage, sizeof(Section));
  Row.ByteOrder = Order;
  switch (Type) {
  case MachO::S_ZEROFILL:
  case MachO::S_GB_ZEROFILL:
  case MachO::S_THREAD_LOCAL_ZEROFILL:
    Row.Status = "memory_only";
    break;
  default:
    Out.storage(Row, S.offset, S.size);
    break;
  }
  if (!Relocatable)
    Out.target(Row, Coordinate::VA, S.addr, S.size);
  Out.add(std::move(Row));
}

template <typename Segment, typename Section>
void segment(const MachOObjectFile &Obj,
             const MachOObjectFile::LoadCommandInfo &LC, const Segment &S,
             uint64_t Index, StringRef Order, Report &Out) {
  const auto ID = std::to_string(Index);
  if (Out.wants("segments")) {
    Field Row{"macho.segment." + ID,
              fixedName(S.segname, sizeof(S.segname)).str(), hex(S.vmsize),
              "Memory size. File size: " + hex(S.filesize) +
                  ". Initial protection: " + hex(S.initprot)};
    Row.Encoding = Out.fileSpan(LC.Ptr, sizeof(Segment));
    Row.ByteOrder = Order;
    Out.storage(Row, S.fileoff, S.filesize);
    if (!Obj.isRelocatableObject())
      Out.target(Row, Coordinate::VA, S.vmaddr, S.vmsize);
    Out.add(std::move(Row));
  }
  if (!Out.wants("sections"))
    return;
  for (unsigned I = 0; I < S.nsects && !Out.stopped(); ++I) {
    const char *Raw = LC.Ptr + sizeof(Segment) + I * sizeof(Section);
    const auto Key = "macho.section." + ID + "." + std::to_string(I);
    if constexpr (std::is_same_v<Section, MachO::section_64>)
      section(Obj.getSection64(LC, I), Raw, Key, Order,
              Obj.isRelocatableObject(), Out);
    else
      section(Obj.getSection(LC, I), Raw, Key, Order, Obj.isRelocatableObject(),
              Out);
  }
}

Error symbols(const MachOObjectFile &Obj, Report &Out, StringRef Order) {
  const auto Search = Out.symbolSearch("macho.symbol.");
  const auto SymbolTable = Obj.getSymtabLoadCommand();
  const auto Width =
      Obj.is64Bit() ? sizeof(MachO::nlist_64) : sizeof(MachO::nlist);
  for (const auto &Symbol : Obj.symbols()) {
    if (Out.stopped())
      break;
    auto Name = Symbol.getName();
    if (!Name)
      return Name.takeError();
    const auto Ref = Symbol.getRawDataRefImpl();
    const auto Index = Obj.getSymbolIndex(Ref);
    const uint64_t Value = Obj.is64Bit()
                               ? Obj.getSymbol64TableEntry(Ref).n_value
                               : Obj.getSymbolTableEntry(Ref).n_value;
    Out.addSymbol(
        Search, Index, *Name, Value,
        [&](Field &Row) {
          StringRef EvidenceName = *Name;
          if (EvidenceName.starts_with("_"))
            EvidenceName = EvidenceName.drop_front();
          if (auto Evidence = unrealItaniumSymbolEvidence(
                  EvidenceName, "itanium_symbol_prefix"))
            Row.Evidence["unreal_symbol"] = std::move(*Evidence);
          const auto At = uint64_t(SymbolTable.symoff) + Width * Index;
          if (At <= Obj.getData().size() && Width <= Obj.getData().size() - At)
            Row.Encoding = Out.fileSpan(Obj.getData().data() + At, Width);
          Row.ByteOrder = Order;
        },
        [] { return "Mach-O symbol value"; });
  }
  return Error::success();
}

Error relocations(const MachOObjectFile &Obj, Report &Out, StringRef Order) {
  for (const auto &S : Obj.sections()) {
    if (Out.stopped())
      break;
    const auto Ref = S.getRawDataRefImpl();
    const auto RelOff = Obj.is64Bit() ? Obj.getSection64(Ref).reloff
                                      : Obj.getSection(Ref).reloff;
    uint64_t At = RelOff;
    constexpr unsigned Width = sizeof(MachO::any_relocation_info);
    for (const auto &Rel : S.relocations()) {
      if (Out.stopped())
        return Error::success();
      if (At > Obj.getData().size() || Width > Obj.getData().size() - At)
        return createStringError(inconvertibleErrorCode(),
                                 "Mach-O relocation lies outside its slice");
      auto Encoding = Out.fileSpan(Obj.getData().data() + At, Width);
      SmallString<32> Type;
      Rel.getTypeName(Type);
      Field Row{"macho.relocation." + hex(Encoding->Start), Type.str().str(),
                hex(Rel.getOffset()), "Section-relative relocation offset"};
      Row.Encoding = Encoding;
      Row.ByteOrder = Order;
      Out.add(std::move(Row));
      At += Width;
    }
  }
  return Error::success();
}

template <class T, class S>
bool noteOverlapsSegment(const MachOObjectFile &Obj,
                         const MachOObjectFile::LoadCommandInfo &LC,
                         const T &Seg, uint64_t Begin, uint64_t Size) {
  const auto overlaps = [&](uint64_t At, uint64_t Length) {
    return Length && (At <= Begin ? Begin - At < Length : At - Begin < Size);
  };
  if (overlaps(Seg.fileoff, Seg.filesize))
    return true;
  for (unsigned I = 0; I < Seg.nsects; ++I) {
    const S Section = [&] {
      if constexpr (std::is_same_v<S, MachO::section_64>)
        return Obj.getSection64(LC, I);
      else
        return Obj.getSection(LC, I);
    }();
    if (overlaps(Section.reloff,
                 uint64_t(Section.nreloc) * sizeof(MachO::any_relocation_info)))
      return true;
  }
  return false;
}

bool editableNote(const MachOObjectFile &Obj,
                  const MachOObjectFile::LoadCommandInfo &Owner,
                  const MachO::note_command &Note, Report &Out) {
  const auto Name = fixedName(Note.data_owner, sizeof(Note.data_owner));
  const uint64_t CommandsEnd =
      Obj.is64Bit()
          ? sizeof(MachO::mach_header_64) +
                uint64_t(Obj.getHeader64().sizeofcmds)
          : sizeof(MachO::mach_header) + uint64_t(Obj.getHeader().sizeofcmds);
  if (Name != "NeverD" || !Note.size || Note.offset < CommandsEnd ||
      Note.offset > Obj.getData().size() ||
      Note.size > Obj.getData().size() - Note.offset)
    return false;
  const auto overlaps = [&](uint64_t At, uint64_t Length) {
    return Length && (At <= Note.offset ? Note.offset - At < Length
                                        : At - Note.offset < Note.size);
  };
  for (const auto &LC : Obj.load_commands()) {
    if (Out.stopped())
      return false;
    switch (LC.C.cmd) {
    case MachO::LC_SEGMENT:
      if (noteOverlapsSegment<MachO::segment_command, MachO::section>(
              Obj, LC, Obj.getSegmentLoadCommand(LC), Note.offset, Note.size))
        return false;
      break;
    case MachO::LC_SEGMENT_64:
      if (noteOverlapsSegment<MachO::segment_command_64, MachO::section_64>(
              Obj, LC, Obj.getSegment64LoadCommand(LC), Note.offset, Note.size))
        return false;
      break;
    case MachO::LC_SYMTAB: {
      const auto Table = Obj.getSymtabLoadCommand();
      if (overlaps(Table.stroff, Table.strsize) ||
          overlaps(Table.symoff, uint64_t(Table.nsyms) *
                                     (Obj.is64Bit() ? sizeof(MachO::nlist_64)
                                                    : sizeof(MachO::nlist))))
        return false;
      break;
    }
    case MachO::LC_NOTE: {
      if (LC.Ptr != Owner.Ptr) {
        const auto Other = Obj.getNoteLoadCommand(LC);
        if (overlaps(Other.offset, Other.size))
          return false;
      }
      break;
    }
    // These records either describe file ranges already inventoried above
    // or keep their complete data within the load command itself.
    case MachO::LC_MAIN:
    case MachO::LC_UUID:
    case MachO::LC_BUILD_VERSION:
    case MachO::LC_VERSION_MIN_MACOSX:
    case MachO::LC_VERSION_MIN_IPHONEOS:
    case MachO::LC_VERSION_MIN_TVOS:
    case MachO::LC_VERSION_MIN_WATCHOS:
    case MachO::LC_SOURCE_VERSION:
      break;
    default:
      return false;
    }
  }
  return true;
}

bool isDylibCommand(uint32_t C) {
  switch (C) {
  case MachO::LC_ID_DYLIB:
  case MachO::LC_LOAD_DYLIB:
  case MachO::LC_LOAD_WEAK_DYLIB:
  case MachO::LC_REEXPORT_DYLIB:
  case MachO::LC_LAZY_LOAD_DYLIB:
  case MachO::LC_LOAD_UPWARD_DYLIB:
    return true;
  default:
    return false;
  }
}

} // namespace

static void machoEntry(const MachOObjectFile &Obj,
                       const MachOObjectFile::LoadCommandInfo &LC, Field &Row,
                       Report &Out) {
  const auto Offset = Obj.getEntryPointCommand(LC).entryoff;
  const auto AddSegment = [&](const auto &Segment) {
    if (StringRef(Segment.segname, sizeof(Segment.segname)).split('\0').first !=
        "__TEXT")
      return;
    if (Row.Status == "ok") {
      Row.Status = "ambiguous";
      return;
    }
    if (Row.Status == "ambiguous" || Offset >= Segment.vmsize ||
        Offset >= Segment.filesize || Segment.vmaddr > UINT64_MAX - Offset ||
        Segment.fileoff > UINT64_MAX - Offset ||
        Segment.fileoff + Offset >= Obj.getData().size())
      return;
    Row.Status = "ok";
    Out.target(Row, Coordinate::VA, Segment.vmaddr + Offset, 1);
    Out.storage(Row, Segment.fileoff + Offset, 1);
    Row.Disassembly = bool(Segment.initprot & MachO::VM_PROT_EXECUTE);
  };
  Row.Status = "unmapped";
  for (const auto &Command : Obj.load_commands()) {
    if (Command.C.cmd == MachO::LC_SEGMENT_64)
      AddSegment(Obj.getSegment64LoadCommand(Command));
    else if (Command.C.cmd == MachO::LC_SEGMENT)
      AddSegment(Obj.getSegmentLoadCommand(Command));
  }
  if (Row.Status == "ambiguous") {
    Row.Target.clear();
    Row.Disassembly = false;
  }
}

Error inspectMachO(const MachOObjectFile &Obj, Report &Out) {
  Out.Summary["format"] = "macho";
  Out.Summary["profile"] = Obj.is64Bit() ? "macho64" : "macho32";
  Out.Summary["file_kind"] = Obj.isRelocatableObject() ? "object" : "image";
  const auto CPU =
      Obj.is64Bit() ? Obj.getHeader64().cputype : Obj.getHeader().cputype;
  const auto Sub =
      Obj.is64Bit() ? Obj.getHeader64().cpusubtype : Obj.getHeader().cpusubtype;
  const char *CPUDefault = nullptr, *ArchFlag = nullptr;
  const auto Triple =
      MachOObjectFile::getArchTriple(CPU, Sub, &CPUDefault, &ArchFlag);
  Out.Summary["architecture"] =
      ArchFlag ? std::string(ArchFlag) : Triple.getArchName().str();
  const StringRef Order = Obj.isLittleEndian() ? "little" : "big";
  Out.Summary["byte_order"] = Order;
  Out.Summary["signature"] = "absent";
  Out.tables({{"headers", "Headers"},
              {"load_commands", "Load Commands"},
              {"segments", "Segments"},
              {"sections", "Sections"},
              {"dylibs", "Dynamic Libraries"},
              {"symbols", "Symbols"},
              {"relocations", "Relocations"},
              {"notes", "Notes"}});
  // A file set's images, each of which loads on its own.
  const bool Fileset = macho_loader::isFileset(Obj);
  if (Fileset)
    Out.tables({{"images", "File Set Images"}});
  if (Out.wants("headers") || Out.wants("")) {
    std::vector<UnrealSectionView> UnrealSections;
    const auto RawFile = arrayRefFromStringRef(Obj.getData());
    for (const auto &Sec : Obj.sections()) {
      const uint64_t Addr = Sec.getAddress();
      const uint64_t Size = Sec.getSize();
      uint64_t Off = 0;
      uint32_t Flags = 0;
      if (Obj.is64Bit()) {
        const auto S = Obj.getSection64(Sec.getRawDataRefImpl());
        Off = S.offset;
        Flags = S.flags;
      } else {
        const auto S = Obj.getSection(Sec.getRawDataRefImpl());
        Off = S.offset;
        Flags = S.flags;
      }
      if (Size == 0 || Off >= RawFile.size())
        continue;
      const size_t Avail = std::min<size_t>(Size, RawFile.size() - Off);
      const bool Exec =
          (Flags & (MachO::S_ATTR_PURE_INSTRUCTIONS |
                    MachO::S_ATTR_SOME_INSTRUCTIONS)) != 0;
      UnrealSections.push_back(
          {Off, Addr, RawFile.slice(Off, Avail), Exec, Obj.is64Bit()});
    }
    inspectUnrealBinaryIdentity(Out, UnrealSections);
  }
  if (Out.wants("headers")) {
    if (Obj.is64Bit())
      headers(Obj.getHeader64(), Out, Obj.getData().data(), Order);
    else
      headers(Obj.getHeader(), Out, Obj.getData().data(), Order);
  }
  uint64_t Index = 0;
  for (const auto &LC : Obj.load_commands()) {
    if (Out.stopped())
      return Error::success();
    const auto Current = Index++;
    if (LC.C.cmd == MachO::LC_CODE_SIGNATURE)
      Out.Summary["signature"] = "present_unverified";
    if (LC.C.cmd == MachO::LC_MAIN)
      Out.Summary["entry_offset"] = hex(Obj.getEntryPointCommand(LC).entryoff);
    if (LC.C.cmd == MachO::LC_SEGMENT) {
      segment<MachO::segment_command, MachO::section>(
          Obj, LC, Obj.getSegmentLoadCommand(LC), Current, Order, Out);
    } else if (LC.C.cmd == MachO::LC_SEGMENT_64) {
      segment<MachO::segment_command_64, MachO::section_64>(
          Obj, LC, Obj.getSegment64LoadCommand(LC), Current, Order, Out);
    }
    if (Out.wants("load_commands")) {
      const auto Name = commandName(LC.C.cmd);
      Field Row{"macho.command." + std::to_string(Current), Name.str(),
                hex(LC.C.cmd), "Load command. Size: " + hex(LC.C.cmdsize)};
      Row.Encoding = Out.fileSpan(LC.Ptr, LC.C.cmdsize);
      Row.ByteOrder = Order;
      if (LC.C.cmd == MachO::LC_CODE_SIGNATURE) {
        const auto Signature = Obj.getLinkeditDataLoadCommand(LC);
        Out.storage(Row, Signature.dataoff, Signature.datasize);
      }
      if (LC.C.cmd == MachO::LC_MAIN)
        machoEntry(Obj, LC, Row, Out);
      Out.add(std::move(Row));
    } else if (Out.wants("dylibs") && isDylibCommand(LC.C.cmd)) {
      const auto Dylib = Obj.getDylibIDLoadCommand(LC);
      if (Dylib.dylib.name >= LC.C.cmdsize)
        return createStringError(inconvertibleErrorCode(),
                                 "Bad dylib name offset");
      const auto Name =
          StringRef(LC.Ptr, LC.C.cmdsize).drop_front(Dylib.dylib.name);
      const auto End = Name.find('\0');
      if (End == StringRef::npos)
        return createStringError(inconvertibleErrorCode(),
                                 "Unterminated dylib name");
      Field Row{"macho.dylib." + std::to_string(Current),
                Name.take_front(End).str(), hex(Dylib.dylib.current_version),
                commandName(LC.C.cmd).str() + ". Compatibility version: " +
                    hex(Dylib.dylib.compatibility_version)};
      Row.Encoding = Out.fileSpan(LC.Ptr, LC.C.cmdsize);
      Row.ByteOrder = Order;
      Out.add(std::move(Row));
    } else if (Fileset && Out.wants("images") &&
               LC.C.cmd == MachO::LC_FILESET_ENTRY) {
      if (LC.C.cmdsize < sizeof(MachO::fileset_entry_command))
        return createStringError(inconvertibleErrorCode(),
                                 "Short LC_FILESET_ENTRY");
      const auto Entry = Obj.getFilesetEntryLoadCommand(LC);
      if (Entry.entry_id.offset < sizeof(Entry) ||
          Entry.entry_id.offset >= LC.C.cmdsize)
        return createStringError(inconvertibleErrorCode(),
                                 "Bad file set image id offset");
      const auto Id =
          StringRef(LC.Ptr, LC.C.cmdsize).drop_front(Entry.entry_id.offset);
      const auto End = Id.find('\0');
      if (End == StringRef::npos)
        return createStringError(inconvertibleErrorCode(),
                                 "Unterminated file set image id");
      Field Row{"macho.image." + std::to_string(Current),
                Id.take_front(End).str(), hex(Entry.vmaddr),
                "Image of the file set, whose header is at file offset " +
                    hex(Entry.fileoff) +
                    "; it loads on its own "
                    "(archive_member)"};
      Row.Encoding = Out.fileSpan(LC.Ptr, LC.C.cmdsize);
      Row.ByteOrder = Order;
      Out.add(std::move(Row));
    } else if (Out.wants("notes") && LC.C.cmd == MachO::LC_NOTE) {
      const auto Note = Obj.getNoteLoadCommand(LC);
      Field Row{"macho.note." + std::to_string(Current),
                fixedName(Note.data_owner, sizeof(Note.data_owner)).str(),
                hex(Note.size), "Mach-O note owned data size"};
      Row.Encoding = Out.fileSpan(LC.Ptr, LC.C.cmdsize);
      Row.ByteOrder = Order;
      Out.storage(Row, Note.offset, Note.size);
      Out.add(std::move(Row));
      if (editableNote(Obj, LC, Note, Out)) {
        const auto Data = Obj.getData().substr(Note.offset, Note.size);
        Field Contents{"macho.note." + std::to_string(Current) + ".data",
                       "NeverD Note Data", hex(Note.size),
                       "User-owned note payload"};
        Contents.Encoding = Out.fileSpan(Data.data(), Note.size);
        const auto Arch = Out.Summary.getString("architecture");
        Contents.Editable = Arch == "x86_64" || Arch == "arm64";
        Out.add(std::move(Contents));
      }
    }
  }
  if (Out.wants("symbols"))
    return symbols(Obj, Out, Order);
  if (Out.wants("relocations"))
    return relocations(Obj, Out, Order);
  return Error::success();
}

Error inspectUniversal(const MachOUniversalBinary &Obj,
                       const json::Object &Request, Report &Out) {
  Out.tables({{"slices", "Universal Slices"}});
  const bool Wide = Obj.getMagic() == MachO::FAT_MAGIC_64;
  const auto Width =
      Wide ? sizeof(MachO::fat_arch_64) : sizeof(MachO::fat_arch);
  Out.Summary["container"] = Wide ? "macho-universal64" : "macho-universal";
  const auto Selected = Request.getInteger("slice");
  const auto Default = macho_loader::chooseUniversalSlice(Obj);
  const auto Index = Selected ? std::optional<size_t>(*Selected) : Default;
  if (Default)
    Out.Summary["loader_default_slice"] = *Default;
  json::Array Slices;
  bool SignedContainer = false;
  uint64_t I = 0;
  for (const auto &Slice : Obj.objects()) {
    if (Out.stopped())
      return Error::success();
    const auto At = sizeof(MachO::fat_header) + Width * I;
    if (At > Obj.getData().size() || Width > Obj.getData().size() - At)
      return createStringError(inconvertibleErrorCode(),
                               "Truncated universal Mach-O slice directory");
    if (Out.wants("notes") ||
        Request.getBoolean("check_container_signatures") == true) {
      auto Binary = Slice.getAsObjectFile();
      if (!Binary)
        return Binary.takeError();
      for (const auto &LC : (*Binary)->load_commands())
        SignedContainer |= LC.C.cmd == MachO::LC_CODE_SIGNATURE;
    }
    Slices.push_back(json::Object{{"index", I},
                                  {"architecture", Slice.getArchFlagName()},
                                  {"file_offset", hex(Slice.getOffset())},
                                  {"size", hex(Slice.getSize())},
                                  {"alignment_exponent", Slice.getAlign()}});
    if (Out.wants("slices")) {
      Field Row{"macho.slice." + std::to_string(I), Slice.getArchFlagName(),
                hex(Slice.getSize()), "Selected architecture slice extent"};
      Row.Encoding = Out.fileSpan(Obj.getData().data() + At, Width);
      Row.ByteOrder = "big";
      Out.storage(Row, Slice.getOffset(), Slice.getSize());
      Out.add(std::move(Row));
    }
    ++I;
  }
  Out.Summary["slices"] = std::move(Slices);
  if (SignedContainer)
    Out.Summary["container_signature"] = "present_unverified";
  if (!Index || *Index >= I) {
    if (Selected)
      return createStringError(errc::invalid_argument, "Unknown Mach-O slice");
    Out.Summary["format"] = "macho";
    Out.diagnostic("macho.no_readable_slice", "No readable object slice");
    return Error::success();
  }
  auto It = Obj.begin_objects();
  for (size_t N = 0; N < *Index; ++N)
    ++It;
  auto Slice = It->getAsObjectFile();
  if (!Slice)
    return Slice.takeError();
  if (It->getOffset() > Obj.getData().size() ||
      It->getSize() > Obj.getData().size() - It->getOffset())
    return createStringError(inconvertibleErrorCode(),
                             "Slice lies outside its container");
  const auto Bounds =
      Out.fileSpan(Obj.getData().data() + It->getOffset(), It->getSize());
  if (!Bounds)
    return createStringError(inconvertibleErrorCode(),
                             "Slice lies outside the file");
  Out.Selection = Span{Coordinate::Slice, Bounds->Start, Bounds->Size};
  Out.Summary["slice"] = json::Object{{"index", *Index},
                                      {"file_offset", hex(Bounds->Start)},
                                      {"size", hex(Bounds->Size)},
                                      {"architecture", It->getArchFlagName()}};
  return inspectMachO(**Slice, Out);
}

} // namespace neverd::object

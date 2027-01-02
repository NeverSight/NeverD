//===- ELFInspector.cpp - On-disk ELF structure inspection ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// \file
// Inspect the ELF class and byte order admitted by the shared object reader.
//
//===----------------------------------------------------------------------===//

#include "../../object/ObjectInspectorInternal.h"

#include "neverd/sbf/SBFConstants.h"

#include "llvm/Object/ELFObjectFile.h"
#include "llvm/TargetParser/Triple.h"

#include <algorithm>

using namespace llvm;
using namespace llvm::object;
namespace neverd::object {
namespace {

std::string segmentName(uint32_t Type) {
  switch (Type) {
  case ELF::PT_NULL:
    return "PT_NULL";
  case ELF::PT_LOAD:
    return "PT_LOAD";
  case ELF::PT_DYNAMIC:
    return "PT_DYNAMIC";
  case ELF::PT_INTERP:
    return "PT_INTERP";
  case ELF::PT_NOTE:
    return "PT_NOTE";
  case ELF::PT_PHDR:
    return "PT_PHDR";
  case ELF::PT_TLS:
    return "PT_TLS";
  case ELF::PT_GNU_EH_FRAME:
    return "PT_GNU_EH_FRAME";
  case ELF::PT_GNU_STACK:
    return "PT_GNU_STACK";
  case ELF::PT_GNU_RELRO:
    return "PT_GNU_RELRO";
  default:
    return hex(Type);
  }
}

template <class ELFT> class ELFInspector {
  LLVM_ELF_IMPORT_TYPES_ELFT(ELFT)

  const ELFFile<ELFT> &Obj;
  Report &Out;
  const Elf_Ehdr &Header;
  const StringRef Order =
      ELFT::Endianness == endianness::little ? "little" : "big";

  void headers() {
    for (unsigned I = 0; I < ELF::EI_ABIVERSION + 1; ++I) {
      constexpr StringLiteral Names[] = {
          "EI_MAG0", "EI_MAG1",    "EI_MAG2",  "EI_MAG3",      "EI_CLASS",
          "EI_DATA", "EI_VERSION", "EI_OSABI", "EI_ABIVERSION"};
      Out.field("elf.ident." + std::to_string(I), Names[I], Header.e_ident[I],
                &Header.e_ident[I], 1, Order, "ELF identification byte");
    }
#define ELF_FIELD(F, Desc)                                                     \
  Out.field("elf.header." #F, #F, Header.F, &Header.F, sizeof(Header.F),       \
            Order, Desc)
    ELF_FIELD(e_type, "Object file type");
    ELF_FIELD(e_machine, "Machine identifier");
    ELF_FIELD(e_version, "Object format version");
    entry();
    ELF_FIELD(e_phoff, "Program header table file offset");
    ELF_FIELD(e_shoff, "Section header table file offset");
    ELF_FIELD(e_flags, "Machine-specific flag bits");
    ELF_FIELD(e_ehsize, "ELF header size");
    ELF_FIELD(e_phentsize, "Program header entry size");
    ELF_FIELD(e_phnum, "Encoded program header count");
    ELF_FIELD(e_shentsize, "Section header entry size");
    ELF_FIELD(e_shnum, "Encoded section header count");
    ELF_FIELD(e_shstrndx, "Encoded section-name string table index");
#undef ELF_FIELD
  }

  void entry() {
    const uint64_t Address = Header.e_entry;
    Field Row{"elf.header.e_entry", "e_entry", hex(Address),
              "Declared virtual entry address"};
    Row.Encoding = Out.fileSpan(&Header.e_entry, sizeof(Header.e_entry));
    Row.ByteOrder = Order;
    if (Header.e_type == ELF::ET_REL || !Address) {
      Row.Status = "absent";
      Out.add(std::move(Row));
      return;
    }
    Out.target(Row, Coordinate::VA, Address, 1);
    auto Headers = Obj.program_headers();
    if (!Headers) {
      Out.diagnostic("elf.program_headers", toString(Headers.takeError()));
      Row.Status = "malformed";
      Out.add(std::move(Row));
      return;
    }
    const Elf_Phdr *Owner = nullptr;
    for (const auto &PH : *Headers) {
      if (PH.p_type != ELF::PT_LOAD || Address < PH.p_vaddr ||
          Address - PH.p_vaddr >= PH.p_memsz)
        continue;
      if (Owner) {
        Row.Status = "ambiguous";
        Out.add(std::move(Row));
        return;
      }
      Owner = &PH;
    }
    Row.Status = "unmapped";
    if (Owner) {
      const auto Offset = Address - Owner->p_vaddr;
      if (Offset < Owner->p_filesz && Owner->p_offset <= UINT64_MAX - Offset &&
          uint64_t(Owner->p_offset) + Offset < Obj.getBufSize()) {
        Out.storage(Row, uint64_t(Owner->p_offset) + Offset, 1);
        Row.Status = "ok";
        Row.Disassembly = Header.e_machine != sbf::kELFMachineBPF &&
                          Header.e_machine != sbf::kELFMachineSBPF &&
                          (Owner->p_flags & ELF::PF_X);
      } else if (Offset >= Owner->p_filesz) {
        Row.Status = "memory_only";
      }
    }
    Out.add(std::move(Row));
  }

  Error segments() {
    auto Headers = Obj.program_headers();
    if (!Headers)
      return Headers.takeError();
    uint64_t Index = 0;
    for (const auto &PH : *Headers) {
      if (Out.stopped())
        return Error::success();
      Field Row{"elf.segment." + std::to_string(Index++),
                segmentName(PH.p_type), hex(PH.p_memsz),
                "Memory size. File size: " + hex(PH.p_filesz) + ". Flags: " +
                    hex(PH.p_flags) + ". Alignment: " + hex(PH.p_align)};
      Row.Encoding = Out.fileSpan(&PH, sizeof(PH));
      Row.ByteOrder = Order;
      Out.storage(Row, PH.p_offset, PH.p_filesz);
      if (PH.p_type == ELF::PT_LOAD) {
        Out.target(Row, Coordinate::VA, PH.p_vaddr, PH.p_memsz);
        if (PH.p_filesz > PH.p_memsz)
          Row.Status = "malformed";
      }
      Out.add(std::move(Row));
      if (PH.p_type == ELF::PT_LOAD && PH.p_memsz > PH.p_filesz &&
          PH.p_filesz <= UINT64_MAX - PH.p_vaddr) {
        Field Tail{"elf.segment." + std::to_string(Index - 1) + ".zero_fill",
                   "Zero-filled tail", hex(PH.p_memsz - PH.p_filesz),
                   "Memory initialized by the loader"};
        Tail.Status = "memory_only";
        Out.target(Tail, Coordinate::VA, uint64_t(PH.p_vaddr) + PH.p_filesz,
                   PH.p_memsz - PH.p_filesz);
        Out.add(std::move(Tail));
      }
    }
    return Error::success();
  }

  Error sections(ArrayRef<Elf_Shdr> Headers) {
    auto Strings = Obj.getSectionStringTable(Headers);
    if (!Strings)
      return Strings.takeError();
    for (const auto &SH : Headers) {
      if (Out.stopped())
        break;
      auto Name = Obj.getSectionName(SH, *Strings);
      if (!Name)
        return Name.takeError();
      const auto Index = &SH - Headers.data();
      Field Row{"elf.section." + std::to_string(Index), Name->str(),
                hex(SH.sh_size),
                getELFSectionTypeName(Header.e_machine, SH.sh_type).str() +
                    ". Flags: " + hex(SH.sh_flags) +
                    ". Alignment: " + hex(SH.sh_addralign)};
      Row.Encoding = Out.fileSpan(&SH, sizeof(SH));
      Row.ByteOrder = Order;
      if (SH.sh_type == ELF::SHT_NOBITS)
        Row.Status = "memory_only";
      else if (SH.sh_type != ELF::SHT_NULL)
        Out.storage(Row, SH.sh_offset, SH.sh_size);
      if (Header.e_type != ELF::ET_REL && (SH.sh_flags & ELF::SHF_ALLOC))
        Out.target(Row, Coordinate::VA, SH.sh_addr, SH.sh_size);
      Out.add(std::move(Row));
    }
    return Error::success();
  }

  Error symbols(ArrayRef<Elf_Shdr> Headers) {
    for (const auto &SH : Headers) {
      if (Out.stopped())
        break;
      if (SH.sh_type != ELF::SHT_SYMTAB && SH.sh_type != ELF::SHT_DYNSYM)
        continue;
      auto Table = Obj.symbols(&SH);
      if (!Table)
        return Table.takeError();
      auto Strings = Obj.getStringTableForSymtab(SH, Headers);
      if (!Strings)
        return Strings.takeError();
      const auto Prefix =
          "elf.symbol." + std::to_string(&SH - Headers.data()) + ".";
      const auto Search = Out.symbolSearch(Prefix);
      for (const auto &Symbol : *Table) {
        if (Out.stopped())
          return Error::success();
        auto Name = Symbol.getName(*Strings);
        if (!Name)
          return Name.takeError();
        Out.addSymbol(
            Search, &Symbol - Table->data(), *Name, Symbol.st_value,
            [&](Field &Row) {
              if (auto Evidence = unrealItaniumSymbolEvidence(
                      *Name, "itanium_symbol_prefix"))
                Row.Evidence["unreal_symbol"] = std::move(*Evidence);
              Row.Encoding = Out.fileSpan(&Symbol, sizeof(Symbol));
              Row.ByteOrder = Order;
              if (Header.e_type != ELF::ET_REL &&
                  Symbol.st_shndx != ELF::SHN_UNDEF &&
                  Symbol.st_shndx < ELF::SHN_LORESERVE &&
                  Symbol.getType() != ELF::STT_TLS && Symbol.st_size)
                Out.target(Row, Coordinate::VA, Symbol.st_value,
                           Symbol.st_size);
            },
            [&] {
              return "Symbol value. Type: " + hex(Symbol.getType()) +
                     ". Binding: " + hex(Symbol.getBinding()) +
                     ". Section index: " + hex(Symbol.st_shndx);
            });
      }
    }
    return Error::success();
  }

  template <typename Rel> void relocationRows(ArrayRef<Rel> Entries) {
    for (const auto &Entry : Entries) {
      if (Out.stopped())
        break;
      auto Encoding = Out.fileSpan(&Entry, sizeof(Entry));
      if (!Encoding)
        continue;
      const auto Type = Entry.getType(Obj.isMips64EL());
      auto Name = getELFRelocationTypeName(Header.e_machine, Type);
      Field Row{"elf.relocation." + hex(Encoding->Start), Name.str(),
                hex(Entry.r_offset),
                "Relocation offset. Symbol index: " +
                    hex(Entry.getSymbol(Obj.isMips64EL()))};
      if constexpr (requires { Entry.r_addend; })
        Row.Description += ". Encoded addend: " + hex(Entry.r_addend);
      Row.Encoding = Encoding;
      Row.ByteOrder = Order;
      Out.add(std::move(Row));
    }
  }

  Error relocations(ArrayRef<Elf_Shdr> Headers) {
    for (const auto &SH : Headers) {
      if (Out.stopped())
        break;
      switch (SH.sh_type) {
      case ELF::SHT_REL: {
        auto Entries = Obj.rels(SH);
        if (!Entries)
          return Entries.takeError();
        relocationRows(*Entries);
        break;
      }
      case ELF::SHT_RELA: {
        auto Entries = Obj.relas(SH);
        if (!Entries)
          return Entries.takeError();
        relocationRows(*Entries);
        break;
      }
      case ELF::SHT_RELR:
      case ELF::SHT_CREL:
      case ELF::SHT_ANDROID_REL:
      case ELF::SHT_ANDROID_RELA: {
        Field Row{"elf.relocations." + std::to_string(&SH - Headers.data()),
                  getELFSectionTypeName(Header.e_machine, SH.sh_type).str(),
                  hex(SH.sh_size), "Packed relocation stream"};
        Row.Encoding = Out.fileSpan(&SH, sizeof(SH));
        Row.Status = "unsupported_encoding";
        Out.storage(Row, SH.sh_offset, SH.sh_size);
        Out.add(std::move(Row));
        break;
      }
      }
    }
    return Error::success();
  }

  Error dynamic() {
    auto Table = Obj.dynamicEntries();
    if (!Table)
      return Table.takeError();
    for (const auto &Entry : *Table) {
      if (Out.stopped())
        break;
      auto Encoding = Out.fileSpan(&Entry, sizeof(Entry));
      if (!Encoding)
        continue;
      Field Row{"elf.dynamic." + hex(Encoding->Start), hex(Entry.getTag()),
                hex(Entry.getVal()), "Dynamic table tag and encoded value"};
      Row.Encoding = Encoding;
      Row.ByteOrder = Order;
      Out.add(std::move(Row));
    }
    return Error::success();
  }

  /// Own the first structured editor's field admission here. Competing
  /// sections and linked metadata cannot share its file bytes or identity.
  Expected<bool> editableNote(const Elf_Shdr &Note, ArrayRef<Elf_Shdr> All) {
    const bool IsSBF = Header.e_machine == sbf::kELFMachineBPF ||
                       Header.e_machine == sbf::kELFMachineSBPF;
    if ((IsSBF ? !Out.SBFLayout : Header.e_type != ELF::ET_REL) ||
        (Note.sh_flags & (ELF::SHF_ALLOC | ELF::SHF_COMPRESSED |
                          ELF::SHF_LINK_ORDER | ELF::SHF_INFO_LINK)) ||
        Note.sh_link || Note.sh_info || Note.sh_addralign != 4)
      return false;
    const uint64_t Index = &Note - All.data();
    const uint64_t Begin = Note.sh_offset;
    const uint64_t Size = Note.sh_size;
    const auto overlaps = [Begin, Size](uint64_t At, uint64_t Length) {
      return Length && (At <= Begin ? Begin - At < Length : At - Begin < Size);
    };
    if (!Out.fileSpan(Begin, Size) || overlaps(0, sizeof(Header)) ||
        overlaps(Header.e_shoff, All.size() * sizeof(Elf_Shdr)))
      return false;
    auto Programs = Obj.program_headers();
    if (!Programs)
      return Programs.takeError();
    if (overlaps(Header.e_phoff, Programs->size() * sizeof(Elf_Phdr)))
      return false;
    for (const auto &PH : *Programs) {
      if (overlaps(PH.p_offset, PH.p_filesz))
        return false;
    }
    for (const auto &Other : All) {
      if (Out.stopped() || Other.sh_link == Index ||
          (((Other.sh_flags & ELF::SHF_INFO_LINK) ||
            Other.sh_type == ELF::SHT_REL || Other.sh_type == ELF::SHT_RELA ||
            Other.sh_type == ELF::SHT_CREL) &&
           Other.sh_info == Index))
        return false;
      if (&Other != &Note && Other.sh_type != ELF::SHT_NULL &&
          Other.sh_type != ELF::SHT_NOBITS &&
          overlaps(Other.sh_offset, Other.sh_size))
        return false;
      if (Other.sh_type == ELF::SHT_GROUP ||
          Other.sh_type == ELF::SHT_SYMTAB_SHNDX)
        return false;
      if (Other.sh_type == ELF::SHT_SYMTAB ||
          Other.sh_type == ELF::SHT_DYNSYM) {
        auto Table = Obj.symbols(&Other);
        if (!Table)
          return Table.takeError();
        for (const auto &Symbol : *Table)
          if (Out.stopped() || Symbol.st_shndx == Index)
            return false;
      }
    }
    return true;
  }

  Error notes(ArrayRef<Elf_Shdr> Headers) {
    auto Strings = Obj.getSectionStringTable(Headers);
    if (!Strings)
      return Strings.takeError();
    for (const auto &SH : Headers) {
      if (Out.stopped())
        break;
      if (SH.sh_type != ELF::SHT_NOTE)
        continue;
      auto SectionName = Obj.getSectionName(SH, *Strings);
      if (!SectionName)
        return SectionName.takeError();
      if ((SH.sh_flags & ELF::SHF_COMPRESSED) || SH.sh_addralign > 8 ||
          (SH.sh_addralign & (SH.sh_addralign - 1))) {
        Out.diagnostic("elf.note_layout_unsupported",
                       "Cannot locate an exact note descriptor on disk");
        continue;
      }
      bool Writable = false;
      if (*SectionName == ".note.neverd") {
        auto Eligible = editableNote(SH, Headers);
        if (!Eligible)
          return Eligible.takeError();
        Writable = *Eligible;
      }
      Error Err = Error::success();
      const auto Alignment = std::max<uint64_t>(SH.sh_addralign, 4);
      uint64_t Index = 0;
      for (const auto &Note : Obj.notes(SH, Err)) {
        if (Out.stopped())
          break;
        const auto Data = Note.getDesc(Alignment);
        Field Row{"elf.note." + std::to_string(&SH - Headers.data()) + "." +
                      std::to_string(Index++),
                  Note.getName().str(), hex(Note.getType()),
                  SectionName->str()};
        if (!Data.empty()) {
          Row.Encoding = Out.fileSpan(Data.data(), Data.size());
          Row.Editable = Row.Encoding && Writable &&
                         Note.getName() == "NeverD" &&
                         Note.getName().data()[Note.getName().size()] == 0 &&
                         Note.getType() == 1;
        }
        Out.add(std::move(Row));
      }
      if (Err)
        return Err;
    }
    return Error::success();
  }

public:
  ELFInspector(const ELFFile<ELFT> &Obj, Report &Out)
      : Obj(Obj), Out(Out), Header(Obj.getHeader()) {}

  Error inspect() {
    Out.Summary["profile"] = std::string(ELFT::Is64Bits ? "elf64-" : "elf32-") +
                             (Order == "little" ? "le" : "be");
    switch (Header.e_type) {
    case ELF::ET_REL:
      Out.Summary["file_kind"] = "object";
      break;
    case ELF::ET_EXEC:
      Out.Summary["file_kind"] = "executable";
      break;
    case ELF::ET_DYN:
      Out.Summary["file_kind"] = "shared";
      break;
    case ELF::ET_CORE:
      Out.Summary["file_kind"] = "core";
      break;
    default:
      Out.Summary["file_kind"] = "unknown";
      break;
    }
    Out.Summary["entry_va"] = Header.e_entry ? json::Value(hex(Header.e_entry))
                                             : json::Value(nullptr);
    Out.Summary["byte_order"] = Order;
    if (!Out.Selection && (Out.wants("headers") || Out.wants(""))) {
      std::vector<UnrealSectionView> UnrealSections;
      const auto RawFile = arrayRefFromStringRef(Out.data());
      if (auto Table = Obj.sections()) {
        for (const auto &SH : *Table) {
          if (SH.sh_type == ELF::SHT_NOBITS || SH.sh_size == 0 ||
              SH.sh_offset >= RawFile.size())
            continue;
          const size_t Avail = std::min<size_t>(
              SH.sh_size, RawFile.size() - SH.sh_offset);
          const bool Exec = (SH.sh_flags & ELF::SHF_EXECINSTR) != 0;
          UnrealSections.push_back(
              {SH.sh_offset, SH.sh_addr,
               RawFile.slice(SH.sh_offset, Avail), Exec, ELFT::Is64Bits});
        }
      }
      inspectUnrealBinaryIdentity(Out, UnrealSections);
    }
    if (Out.wants("headers")) {
      headers();
      return Error::success();
    }
    if (Out.wants("segments"))
      return segments();
    if (Out.wants("dynamic"))
      return dynamic();
    if (!Out.hasTable())
      return Error::success();
    auto Table = Obj.sections();
    if (!Table)
      return Table.takeError();
    if (Table->empty())
      return Error::success();
    if (Out.wants("sections"))
      return sections(*Table);
    if (Out.wants("symbols"))
      return symbols(*Table);
    if (Out.wants("notes"))
      return notes(*Table);
    return relocations(*Table);
  }
};

} // namespace

static void registerELFTables(Report &Out) {
  Out.tables({{"headers", "Headers"},
              {"segments", "Program Headers"},
              {"sections", "Section Headers"},
              {"symbols", "Symbols"},
              {"relocations", "Relocations"},
              {"dynamic", "Dynamic Entries"},
              {"notes", "Notes"}});
}

Error inspectELF64LE(StringRef Bytes, Report &Out) {
  auto Parsed = ELFFile<ELF64LE>::create(Bytes);
  if (!Parsed)
    return Parsed.takeError();
  registerELFTables(Out);
  return ELFInspector(*Parsed, Out).inspect();
}

Error inspectELF(const ELFObjectFileBase &Obj, Report &Out) {
  Out.Summary["format"] = "elf";
  Out.Summary["architecture"] = Triple::getArchTypeName(Obj.getArch());
  registerELFTables(Out);
  if (const auto *ELF = dyn_cast<ELF32LEObjectFile>(&Obj))
    return ELFInspector(ELF->getELFFile(), Out).inspect();
  if (const auto *ELF = dyn_cast<ELF32BEObjectFile>(&Obj))
    return ELFInspector(ELF->getELFFile(), Out).inspect();
  if (const auto *ELF = dyn_cast<ELF64LEObjectFile>(&Obj))
    return ELFInspector(ELF->getELFFile(), Out).inspect();
  return ELFInspector(cast<ELF64BEObjectFile>(Obj).getELFFile(), Out).inspect();
}

} // namespace neverd::object

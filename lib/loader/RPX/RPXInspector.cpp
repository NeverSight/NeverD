//===- RPXInspector.cpp - Object Inspector report of Wii U modules --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A Wii U module (RPX or RPL) for the Object Inspector: its header and the
/// record that says how to load it, its sections with what each expands to
/// and whether its bytes are those of its checksum, the functions and
/// variables it imports by library and those it exports, its symbols and its
/// relocations; and the expanded bytes of one section for extraction.
//===----------------------------------------------------------------------===//

#include "../../object/ObjectInspectorInternal.h"

#include "neverd/loader/RPX/RPXModule.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Object/ELF.h"

#include <string>

using namespace llvm;

namespace neverd::object {
namespace {

constexpr StringLiteral kOrder = "big";

Error failed(const Twine &Message) {
  return createStringError(inconvertibleErrorCode(), Message);
}

std::string sectionTypeName(uint32_t Type) {
  switch (Type) {
  case rpx::Exports:
    return "Exports";
  case rpx::Imports:
    return "Imports";
  case rpx::Checksums:
    return "Checksums";
  case rpx::FileInformation:
    return "File information";
  default:
    return llvm::object::getELFSectionTypeName(ELF::EM_PPC, Type).str();
  }
}

std::string relocationTypeName(uint32_t Type) {
  switch (Type) {
  case rpx::EmbeddedSmallData21:
    return "R_PPC_EMB_SDA21";
  case rpx::PCRelativeHighAdjusted:
    return "R_PPC_GHS_REL16_HA";
  case rpx::PCRelativeHigh:
    return "R_PPC_GHS_REL16_HI";
  case rpx::PCRelativeLow:
    return "R_PPC_GHS_REL16_LO";
  default:
    return llvm::object::getELFRelocationTypeName(ELF::EM_PPC, Type).str();
  }
}

/// A field of the file header or of the record that says how to load the
/// module, by its offset in that structure.
struct StoredField {
  StringLiteral Name;
  unsigned At;
  unsigned Width;
  StringLiteral Description;
};

constexpr StoredField kFileHeader[] = {
    {"e_type", 0x10, 2, "Object file type"},
    {"e_machine", 0x12, 2, "Machine identifier"},
    {"e_version", 0x14, 4, "Object format version"},
    {"e_entry", 0x18, 4, "Address the module starts at"},
    {"e_shoff", 0x20, 4, "Section header table file offset"},
    {"e_flags", 0x24, 4, "Machine-specific flag bits"},
    {"e_shentsize", 0x2E, 2, "Section header entry size"},
    {"e_shnum", 0x30, 2, "Section header count"},
    {"e_shstrndx", 0x32, 2, "Section-name string table index"},
};

constexpr StoredField kFileInformation[] = {
    {"magic", 0x00, 4, "Signature and version of the record"},
    {"text_size", 0x04, 4, "Memory for code"},
    {"text_align", 0x08, 4, "Alignment of the code"},
    {"data_size", 0x0C, 4, "Memory for data"},
    {"data_align", 0x10, 4, "Alignment of the data"},
    {"loader_size", 0x14, 4, "Memory for what only the loader reads"},
    {"loader_align", 0x18, 4, "Alignment of what only the loader reads"},
    {"temporary_size", 0x1C, 4, "Memory the loader needs while it loads"},
    {"trampoline_adjustment", 0x20, 4, "Room kept back for call stubs"},
    {"small_data_base", 0x24, 4, "Address r13 holds, or zero"},
    {"small_data2_base", 0x28, 4, "Address r2 holds, or zero"},
    {"stack_size", 0x2C, 4, "Stack of the program's first thread"},
    {"file_name", 0x30, 4, "Offset of the module's file name, or zero"},
    {"flags", 0x34, 4, "Bit 1 marks a program (RPX)"},
    {"heap_size", 0x38, 4, "Heap of the program"},
    {"tags", 0x3C, 4, "Offset of the module's tags, or zero"},
    {"minimum_sdk", 0x40, 4, "Oldest system version it runs under"},
    {"compression_level", 0x44, 4, "Level its sections are compressed with"},
    {"trampoline_addition", 0x48, 4, "Room added for call stubs"},
    {"file_info_pad", 0x4C, 4, "Padding of the record"},
    {"sdk_version", 0x50, 4, "Version of the tools that made it"},
    {"sdk_revision", 0x54, 4, "Revision of the tools that made it"},
    {"tls_module_index", 0x58, 2, "Index of its thread-local storage"},
    {"tls_align_shift", 0x5A, 2, "Alignment of its thread-local storage"},
    {"runtime_file_size", 0x5C, 4, "Size of auxiliary data it brings"},
};

/// A name of the module as JSON takes it.
std::string text(StringRef Name) {
  return json::isUTF8(Name) ? Name.str() : json::fixUTF8(Name);
}

uint64_t valueOf(ArrayRef<uint8_t> Bytes) {
  uint64_t Value = 0;
  for (const uint8_t Byte : Bytes)
    Value = Value << 8 | Byte;
  return Value;
}

/// Add \p Fields of a structure of the file whose bytes are \p Bytes.
void addFields(Report &Out, StringRef Prefix, ArrayRef<StoredField> Fields,
               ArrayRef<uint8_t> Bytes) {
  for (const StoredField &F : Fields) {
    if (Bytes.size() < F.At + F.Width)
      break;
    const ArrayRef<uint8_t> At = Bytes.slice(F.At, F.Width);
    Out.field((Prefix + F.Name).str(), F.Name, valueOf(At), At.data(), F.Width,
              kOrder, F.Description);
  }
}

void headers(const rpx::Module &M, Report &Out) {
  const ArrayRef<uint8_t> File = arrayRefFromStringRef(Out.data());
  addFields(Out, "rpx.header.", kFileHeader, File);
  // The last section is the module's record of how to load it.
  const rpx::Section &S = M.Sections.back();
  addFields(Out, "rpx.information.", kFileInformation,
            File.slice(S.FileOffset, S.FileSize));
}

void sections(const rpx::Module &M, Report &Out) {
  constexpr unsigned kTableAt = 0x20, kRecordBytes = 40;
  const uint64_t Table =
      valueOf(arrayRefFromStringRef(Out.data()).slice(kTableAt, 4));
  StringSet<> Seen;
  for (size_t I = 0; I < M.Sections.size(); ++I) {
    const rpx::Section &S = M.Sections[I];
    std::string Kind = sectionTypeName(S.Type) + ". Flags: " + hex(S.Flags);
    if (S.isCompressed() && S.FileSize)
      Kind += ". Compressed to " + hex(S.FileSize) + " bytes";
    Field Row{"rpx.section." + std::to_string(I), S.Name, hex(S.Size),
              std::move(Kind)};
    Row.Encoding = Out.fileSpan(Table + I * kRecordBytes, kRecordBytes);
    Row.ByteOrder = kOrder;
    Row.Evidence = json::Object{{"index", static_cast<int64_t>(I)}};
    if (!S.Intact) {
      Row.Status = "damaged";
      Out.diagnostic("rpx.checksum",
                     "The bytes of " + text(S.Name) +
                         " are not those the file has a checksum of");
    }
    if (S.Type == ELF::SHT_NOBITS)
      Row.Status = "memory_only";
    else if (!S.isCompressed())
      Out.storage(Row, S.FileOffset, S.FileSize);
    if (S.isAllocated())
      Out.target(Row, Coordinate::VA, S.Address, S.Size);
    // The first of a name goes by it, any other by its index.
    const bool Named = Seen.insert(S.Name).second && json::isUTF8(S.Name);
    if (!S.Data.empty())
      Row.Evidence["extract_member"] =
          Named ? json::Value(S.Name) : json::Value(static_cast<int64_t>(I));
    Out.add(std::move(Row));
  }
}

void imports(const rpx::Module &M, Report &Out) {
  for (size_t I = 0; I < M.Imports.size() && !Out.stopped(); ++I) {
    const rpx::ImportedSymbol &S = M.Imports[I];
    Field Row{"rpx.import." + std::to_string(I), S.Name, hex(S.Address),
              (S.IsThreadLocal ? "Thread-local variable of "
               : S.IsFunction  ? "Function of "
                               : "Variable of ") +
                  S.Library};
    Row.Evidence = json::Object{{"module", text(S.Library)}};
    Out.add(std::move(Row));
  }
}

void exports(const rpx::Module &M, Report &Out) {
  for (size_t I = 0; I < M.Exports.size() && !Out.stopped(); ++I) {
    const rpx::ExportedSymbol &S = M.Exports[I];
    Field Row{"rpx.export." + std::to_string(I), S.Name, hex(S.Address),
              S.IsThreadLocal ? "Offset into the thread-local storage"
              : S.IsFunction  ? "Function"
                              : "Variable"};
    if (!S.IsThreadLocal)
      Out.target(Row, Coordinate::VA, S.Address, 1);
    Out.add(std::move(Row));
  }
}

void symbols(const rpx::Module &M, Report &Out) {
  const auto Search = Out.symbolSearch("rpx.symbol.");
  for (size_t I = 0; I < M.Symbols.size() && !Out.stopped(); ++I) {
    const rpx::Symbol &S = M.Symbols[I];
    Out.addSymbol(
        Search, I, S.Name, S.Address,
        [&](Field &Row) {
          Row.ByteOrder = kOrder;
          if (S.Section != ELF::SHN_UNDEF && S.Section < M.Sections.size() &&
              S.Kind != ELF::STT_TLS && S.Size)
            Out.target(Row, Coordinate::VA, S.Address, S.Size);
        },
        [&] {
          return "Symbol value. Type: " + hex(S.Kind) +
                 ". Binding: " + hex(S.Binding) +
                 ". Section index: " + hex(S.Section);
        });
  }
}

void relocations(const rpx::Module &M, Report &Out) {
  for (size_t I = 0; I < M.Relocations.size() && !Out.stopped(); ++I) {
    const rpx::Relocation &R = M.Relocations[I];
    const rpx::Symbol &S = M.Symbols[R.Symbol];
    Field Row{"rpx.relocation." + std::to_string(I), relocationTypeName(R.Type),
              hex(R.Address),
              "Address changed. Symbol: " +
                  (S.Name.empty() ? hex(R.Symbol) : S.Name) +
                  ". Addend: " + hex(static_cast<uint32_t>(R.Addend))};
    Out.target(Row, Coordinate::VA, R.Address, 1);
    Out.add(std::move(Row));
  }
}

} // namespace

Error inspectRPX(StringRef File, Report &Out) {
  Expected<rpx::Module> M = rpx::readRPX(arrayRefFromStringRef(File));
  if (!M)
    return M.takeError();
  Out.Summary["format"] = "rpx";
  Out.Summary["profile"] = M->Info.IsProgram ? "rpx" : "rpl";
  Out.Summary["architecture"] = "powerpc";
  Out.Summary["file_kind"] = M->Info.IsProgram ? "executable" : "shared";
  Out.Summary["entry_va"] =
      M->Entry ? json::Value(hex(M->Entry)) : json::Value(nullptr);
  Out.Summary["byte_order"] = kOrder;
  for (const std::string &Remark : M->Remarks)
    Out.diagnostic("rpx.symbol", Remark);
  Out.tables({{"headers", "Headers"},
              {"sections", "Section Headers"},
              {"imports", "Imports"},
              {"exports", "Exports"},
              {"symbols", "Symbols"},
              {"relocations", "Relocations"}});
  if (Out.wants("headers"))
    headers(*M, Out);
  else if (Out.wants("sections"))
    sections(*M, Out);
  else if (Out.wants("imports"))
    imports(*M, Out);
  else if (Out.wants("exports"))
    exports(*M, Out);
  else if (Out.wants("symbols"))
    symbols(*M, Out);
  else if (Out.wants("relocations"))
    relocations(*M, Out);
  return Error::success();
}

Expected<std::vector<uint8_t>> extractRPXSection(StringRef File,
                                                 const json::Value &Member) {
  Expected<rpx::Module> M = rpx::readRPX(arrayRefFromStringRef(File));
  if (!M)
    return M.takeError();
  rpx::Section *Chosen = nullptr;
  if (const std::optional<int64_t> Index = Member.getAsInteger()) {
    if (*Index < 0 || uint64_t(*Index) >= M->Sections.size())
      return failed("The sections table lists no section " + Twine(*Index));
    Chosen = &M->Sections[*Index];
  } else if (const std::optional<StringRef> Name = Member.getAsString()) {
    const auto Found = find_if(
        M->Sections, [&](const rpx::Section &S) { return S.Name == *Name; });
    if (Found == M->Sections.end())
      return failed("The module has no section " + *Name);
    Chosen = &*Found;
  } else {
    return failed("Choose a module's section by its name or its index in the "
                  "sections table");
  }
  if (Chosen->Data.empty())
    return failed("Section " + Chosen->Name + " has no bytes in the file");
  return std::move(Chosen->Data);
}

} // namespace neverd::object

//===- VitaInspector.cpp - Object Inspector report of Vita modules --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A PlayStation Vita module for the Object Inspector: the headers of its ELF
/// file, what it is signed as and what its own record says, its segments with
/// how the file stores each, the functions and variables it imports by library
/// and those it exports, and its relocations; and the expanded bytes of one
/// segment for extraction. An encrypted module has its headers in plain.
//===----------------------------------------------------------------------===//

#include "../../object/ObjectInspectorInternal.h"

#include "neverd/loader/Vita/VitaModule.h"
#include "neverd/loader/Vita/VitaNames.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Object/ELF.h"

#include <iterator>
#include <string>

using namespace llvm;

namespace neverd::object {
namespace {

constexpr StringLiteral kOrder = "little";

/// Set in the address of a function in Thumb code.
constexpr uint32_t kThumbBit = 1;

Error failed(const Twine &Message) {
  return createStringError(inconvertibleErrorCode(), Message);
}

std::string segmentTypeName(uint32_t Type) {
  switch (Type) {
  case ELF::PT_NULL:
    return "PT_NULL";
  case ELF::PT_LOAD:
    return "PT_LOAD";
  case ELF::PT_ARM_EXIDX:
    return "PT_ARM_EXIDX";
  case vita::kRelocationSegment:
    return "PT_SCE_RELA";
  default:
    return hex(Type);
  }
}

StringRef kindName(vita::SymbolKind Kind) {
  switch (Kind) {
  case vita::SymbolKind::Function:
    return "Function";
  case vita::SymbolKind::Variable:
    return "Variable";
  case vita::SymbolKind::ThreadLocal:
    return "Thread-local variable";
  }
  return "";
}

/// A name of the module as JSON takes it.
std::string text(StringRef Name) {
  return json::isUTF8(Name) ? Name.str() : json::fixUTF8(Name);
}

/// Which library a symbol is of. The system asks each module for exports that
/// are of none.
std::string ownerOf(const vita::Library &L, bool IsImport) {
  if (!L.Name.empty())
    return " of " + text(L.Name);
  return IsImport ? " of a library without a name" : " the system asks for";
}

/// A field of the ELF header, by its offset there.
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
    {"e_entry", 0x18, 4, "Segment and offset of the module's own record"},
    {"e_phoff", 0x1C, 4, "Program header table offset in the ELF file"},
    {"e_shoff", 0x20, 4, "Section header table offset in the ELF file"},
    {"e_flags", 0x24, 4, "Machine-specific flag bits"},
    {"e_phentsize", 0x2A, 2, "Program header entry size"},
    {"e_phnum", 0x2C, 2, "Program header count"},
};

void fileHeader(const vita::Headers &File, Report &Out) {
  const ArrayRef<uint8_t> Bytes =
      arrayRefFromStringRef(Out.data()).drop_front(File.HeaderOffset);
  for (const StoredField &F : kFileHeader) {
    const ArrayRef<uint8_t> At = Bytes.slice(F.At, F.Width);
    uint64_t Value = 0;
    for (const uint8_t Byte : llvm::reverse(At))
      Value = Value << 8 | Byte;
    Out.field(("vita.header." + F.Name).str(), F.Name, Value, At.data(),
              F.Width, kOrder, F.Description);
  }
}

void addValue(Report &Out, StringRef ID, StringRef Name, std::string Value,
              StringRef Description,
              std::optional<vita::AddressRange> Target = std::nullopt) {
  Field Row{ID.str(), Name.str(), std::move(Value), Description.str()};
  if (Target)
    Out.target(Row, Coordinate::VA, Target->Begin, Target->End - Target->Begin);
  Out.add(std::move(Row));
}

void signature(const vita::Signature &S, Report &Out) {
  addValue(Out, "vita.signature.authority", "authority", hex(S.Authority),
           "Who may run it and what it may do, by the system's numbers");
  addValue(Out, "vita.signature.vendor", "vendor", hex(S.Vendor),
           "Who it is from, by the system's numbers");
  addValue(Out, "vita.signature.program_type", "program_type",
           hex(S.ProgramType), "What kind of program it is signed as");
  addValue(Out, "vita.signature.program_version", "program_version",
           hex(S.ProgramVersion), "Version it is signed as");
}

void moduleRecord(const vita::Information &Info, Report &Out) {
  addValue(Out, "vita.module.name", "name", text(Info.Name),
           "Name of the module");
  addValue(Out, "vita.module.version", "version",
           utostr(Info.MajorVersion) + "." + utostr(Info.MinorVersion),
           "Version of the module");
  addValue(Out, "vita.module.attributes", "attributes", hex(Info.Attributes),
           "How the module may be loaded and stopped");
  addValue(Out, "vita.module.record_format", "record_format", hex(Info.Format),
           "Version of the record the module describes itself with");
  addValue(Out, "vita.module.fingerprint", "fingerprint", hex(Info.Fingerprint),
           "Number that tells builds of the module apart");
  const auto AddPlace = [&](StringRef ID, StringRef Name,
                            const std::optional<uint32_t> &At,
                            StringRef Description) {
    if (At)
      addValue(Out, ID, Name, hex(*At & ~kThumbBit),
               (Description + (*At & kThumbBit ? ", in Thumb code" : "")).str(),
               vita::AddressRange{*At & ~kThumbBit, (*At & ~kThumbBit) + 1});
  };
  AddPlace("vita.module.start", "start", Info.Start, "Where it starts");
  AddPlace("vita.module.stop", "stop", Info.Stop, "Where it stops");
  const auto AddRange = [&](StringRef ID, StringRef Name,
                            const vita::AddressRange &Range,
                            StringRef Description) {
    if (!Range.empty())
      addValue(Out, ID, Name, hex(Range.End - Range.Begin), Description, Range);
  };
  AddRange("vita.module.unwind_index", "unwind_index", Info.UnwindIndex,
           "Bytes of the index of how to unwind its functions");
  AddRange("vita.module.unwind_table", "unwind_table", Info.UnwindTable,
           "Bytes of the table of how to unwind its functions");
  AddRange("vita.module.thread_local_image", "thread_local_image",
           Info.ThreadLocalImage, "Bytes a thread's own variables start with");
  if (Info.ThreadLocalSize)
    addValue(Out, "vita.module.thread_local_size", "thread_local_size",
             hex(Info.ThreadLocalSize), "Memory of a thread's own variables");
}

void segments(const vita::Headers &File, Report &Out) {
  constexpr unsigned kRecordBytes = 32;
  for (size_t I = 0; I < File.Segments.size() && !Out.stopped(); ++I) {
    const vita::Segment &S = File.Segments[I];
    const std::string ID = "vita.segment." + std::to_string(I);
    std::string Kind = (S.isLoaded() ? "Memory size. File size: "
                                     : "Size as it expands. File size: ") +
                       hex(S.FileSize) + ". Flags: " + hex(S.Flags) +
                       ". Alignment: " + hex(S.Alignment);
    if (S.IsCompressed)
      Kind += ". Compressed";
    if (S.IsEncrypted)
      Kind += ". Encrypted";
    Field Row{ID, segmentTypeName(S.Type),
              hex(S.isLoaded() ? S.MemorySize : S.InitialSize),
              std::move(Kind)};
    Row.Encoding = Out.fileSpan(File.ProgramHeadersOffset + I * kRecordBytes,
                                kRecordBytes);
    Row.ByteOrder = kOrder;
    Row.Evidence = json::Object{{"index", static_cast<int64_t>(I)}};
    if (S.InitialSize) {
      Out.storage(Row, S.FileOffset, S.FileSize);
      if (S.IsEncrypted)
        Row.Status = "encrypted";
      else
        Row.Evidence["extract_member"] = static_cast<int64_t>(I);
    }
    if (S.isLoaded())
      Out.target(Row, Coordinate::VA, S.Address, S.MemorySize);
    Out.add(std::move(Row));
    if (S.isLoaded() && S.MemorySize > S.InitialSize) {
      const uint32_t Size = S.MemorySize - S.InitialSize;
      Field Tail{ID + ".zero_fill", "Zero-filled tail", hex(Size),
                 "Memory initialized by the loader"};
      Tail.Status = "memory_only";
      Out.target(Tail, Coordinate::VA, uint64_t(S.Address) + S.InitialSize,
                 Size);
      Out.add(std::move(Tail));
    }
  }
}

void symbols(ArrayRef<vita::Library> Libraries, StringRef Prefix, bool IsImport,
             Report &Out) {
  uint64_t Index = 0;
  for (const vita::Library &L : Libraries)
    for (const vita::LibrarySymbol &S : L.Symbols) {
      if (Out.stopped())
        return;
      const uint32_t At =
          S.Address & ~(S.Kind == vita::SymbolKind::Function ? kThumbBit : 0u);
      std::string Kind = kindName(S.Kind).str() + ownerOf(L, IsImport) +
                         ". Number: " + hex(S.NID);
      if (!S.Uses.empty())
        Kind += ". Relocated uses: " + utostr(S.Uses.size());
      Field Row{(Prefix + Twine(Index++)).str(), text(vita::symbolName(L, S)),
                At ? hex(At) : "", std::move(Kind)};
      Row.Evidence =
          json::Object{{"library", text(L.Name)}, {"number", hex(S.NID)}};
      if (L.NID)
        Row.Evidence["library_number"] = hex(*L.NID);
      if (At)
        Out.target(Row, Coordinate::VA, At, 1);
      Out.add(std::move(Row));
    }
}

void relocations(const vita::Module &M, Report &Out) {
  for (size_t I = 0; I < M.Relocations.size() && !Out.stopped(); ++I) {
    const vita::Relocation &R = M.Relocations[I];
    Field Row{"vita.relocation." + std::to_string(I),
              llvm::object::getELFRelocationTypeName(ELF::EM_ARM, R.Type).str(),
              hex(R.Address), "Address changed. Target: " + hex(R.Target)};
    if (!R.IsApplied)
      Row.Status = "not_applied";
    Out.target(Row, Coordinate::VA, R.Address, 1);
    Out.add(std::move(Row));
  }
}

/// The module's own record, its libraries and its relocations. Only a module
/// that can be read has them.
void contents(const vita::Module &M, Report &Out) {
  if (Out.wants("headers"))
    moduleRecord(M.Info, Out);
  else if (Out.wants("imports"))
    symbols(M.Imports, "vita.import.", /*IsImport=*/true, Out);
  else if (Out.wants("exports"))
    symbols(M.Exports, "vita.export.", /*IsImport=*/false, Out);
  else if (Out.wants("relocations"))
    relocations(M, Out);
}

} // namespace

Error inspectVita(StringRef File, Report &Out) {
  const ArrayRef<uint8_t> Bytes = arrayRefFromStringRef(File);
  Expected<vita::Headers> Headers = vita::readVitaHeaders(Bytes);
  if (!Headers)
    return Headers.takeError();
  Out.Summary["format"] = "vita";
  Out.Summary["profile"] = Headers->Signed ? "self" : "elf";
  Out.Summary["architecture"] =
      Headers->Machine == ELF::EM_ARM ? json::Value("arm") : nullptr;
  Out.Summary["file_kind"] =
      Headers->Type == vita::FixedProgram ? "executable" : "image";
  Out.Summary["entry_va"] = nullptr;
  Out.Summary["byte_order"] = kOrder;
  Out.tables({{"headers", "Headers"},
              {"segments", "Program Headers"},
              {"imports", "Imports"},
              {"exports", "Exports"},
              {"relocations", "Relocations"}});
  // The headers say what they can of a module that cannot be read.
  std::optional<vita::Module> Read;
  if (const std::optional<std::string> Reason =
          vita::unreadableReason(*Headers)) {
    Out.diagnostic("vita.unreadable",
                   "Only the headers can be read: " + *Reason);
  } else {
    Expected<vita::Module> M = vita::readVitaModule(Bytes);
    if (!M)
      return M.takeError();
    Read = std::move(*M);
    if (Read->Info.Start)
      Out.Summary["entry_va"] = hex(*Read->Info.Start & ~kThumbBit);
  }
  if (Out.wants("headers")) {
    fileHeader(*Headers, Out);
    if (Headers->Signed)
      signature(*Headers->Signed, Out);
  } else if (Out.wants("segments")) {
    segments(Read ? Read->File : *Headers, Out);
  }
  if (Read)
    contents(*Read, Out);
  return Error::success();
}

Expected<std::vector<uint8_t>> extractVitaSegment(StringRef File,
                                                  const json::Value &Member) {
  const ArrayRef<uint8_t> Bytes = arrayRefFromStringRef(File);
  Expected<vita::Headers> Headers = vita::readVitaHeaders(Bytes);
  if (!Headers)
    return Headers.takeError();
  const std::optional<int64_t> Index = Member.getAsInteger();
  if (!Index)
    return failed("Choose a module's segment by its index in the segments "
                  "table");
  if (*Index < 0 || uint64_t(*Index) >= Headers->Segments.size())
    return failed("The segments table lists no segment " + Twine(*Index));
  const vita::Segment &S = Headers->Segments[*Index];
  if (!S.InitialSize)
    return failed("Segment " + Twine(*Index) + " has no bytes in the file");
  if (S.IsEncrypted)
    return failed("Segment " + Twine(*Index) +
                  " is encrypted, and only the console has the key");
  return vita::readVitaSegment(Bytes, *Headers, static_cast<size_t>(*Index));
}

} // namespace neverd::object

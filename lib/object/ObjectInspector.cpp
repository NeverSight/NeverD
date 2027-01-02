//===- ObjectInspector.cpp - Shared on-disk artifact reports -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// \file
// Common query boundary, physical byte access and format dispatch.
//
//===----------------------------------------------------------------------===//

#include "ObjectInspectorInternal.h"

#include "neverd/evm/bytecode/EVMBytecode.h"
#include "neverd/loader/Apple/Img4.h"
#include "neverd/loader/Archive/StaticLibrary.h"
#include "neverd/loader/ELF/SBFELFLoader.h"
#include "neverd/loader/ESP/ESPAppImage.h"
#include "neverd/loader/ISO/ISO9660.h"
#include "neverd/loader/MachO/DyldSharedCache.h"
#include "neverd/loader/NE/NEModule.h"
#include "neverd/loader/PSX/PSXDisc.h"
#include "neverd/loader/PSX/PSXExecutable.h"
#include "neverd/loader/RPX/RPXModule.h"
#include "neverd/loader/Raw/RawLoader.h"
#include "neverd/loader/Vita/VitaModule.h"
#include "neverd/loader/XBE/XBEModule.h"
#include "neverd/loader/XBE/XboxDisc.h"
#include "neverd/object/Limits.h"
#include "neverd/support/FilePath.h"
#include "neverd/support/LoadProgress.h"
#include "neverd/support/NumericInput.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/BinaryFormat/Magic.h"
#include "llvm/Object/Archive.h"
#include "llvm/Object/COFF.h"
#include "llvm/Object/ELFObjectFile.h"
#include "llvm/Object/MachO.h"
#include "llvm/Object/MachOUniversal.h"
#include "llvm/Support/Errc.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"

#include <algorithm>
#include <charconv>
#include <limits>
#include <numeric>

using namespace llvm;
using namespace llvm::object;
namespace neverd::object {
namespace {

constexpr size_t kHexWidth = 2 + std::numeric_limits<uint64_t>::digits / 4;

StringRef hexText(uint64_t Value, char (&Text)[kHexWidth]) {
  Text[0] = '0';
  Text[1] = 'x';
  const auto End = std::to_chars(Text + 2, Text + kHexWidth, Value, 16).ptr;
  return {Text, static_cast<size_t>(End - Text)};
}

StringRef coordinateName(Coordinate Kind) {
  switch (Kind) {
  case Coordinate::File:
    return "file";
  case Coordinate::Slice:
    return "slice";
  case Coordinate::Member:
    return "member";
  case Coordinate::Decoded:
    return "decoded";
  case Coordinate::RVA:
    return "rva";
  case Coordinate::VA:
    return "va";
  case Coordinate::VM:
    return "vm";
  case Coordinate::PC:
    return "pc";
  }
  llvm_unreachable("unknown coordinate");
}

std::optional<Span> parseSpan(const json::Object &Obj) {
  const auto Kind = Obj.getString("kind");
  const auto Start = Obj.getString("start");
  const auto Size = Obj.getString("size");
  const auto Owner = Obj.getString("source");
  if (!Kind || !Start || !Size || (Obj.get("source") && !Owner))
    return std::nullopt;
  const auto Offset = parseUnsignedDecimalOrHex(*Start);
  const auto Length = parseUnsignedDecimalOrHex(*Size);
  if (!Offset || !Length || !*Length ||
      *Length - 1 > std::numeric_limits<uint64_t>::max() - *Offset)
    return std::nullopt;
  for (auto Space : {Coordinate::File, Coordinate::Slice, Coordinate::Member,
                     Coordinate::Decoded, Coordinate::RVA, Coordinate::VA,
                     Coordinate::VM, Coordinate::PC})
    if (*Kind == coordinateName(Space))
      return Span{Space, *Offset, *Length, Owner.value_or("").str()};
  return std::nullopt;
}

bool intersects(const Span &A, const Span &B) {
  if (A.Kind != B.Kind || !A.Size || !B.Size ||
      ((A.Kind == Coordinate::File || !A.Source.empty()) &&
       A.Source != B.Source))
    return false;
  return A.Start <= B.Start ? B.Start - A.Start < A.Size
                            : A.Start - B.Start < B.Size;
}

json::Object capabilities() {
  json::Array Rows;
#define NEVERD_OBJECT_PROFILE(Kind, Container, Profile, Arch, FileKind,        \
                              Inspect, Extract, Preview, Write, Scope)         \
  Rows.push_back(json::Object{{"input_kind", Kind},                            \
                              {"container", Container},                        \
                              {"profile", Profile},                            \
                              {"architecture", Arch},                          \
                              {"file_kind", FileKind},                         \
                              {"inspect", Inspect},                            \
                              {"extract", Extract},                            \
                              {"edit-preview", Preview},                       \
                              {"write", Write},                                \
                              {"scope", Scope}});
#include "neverd/object/InspectorCapabilities.def"
  for (auto &Value : Rows) {
    auto &Profile = *Value.getAsObject();
    if (Profile.getString("input_kind") != "web")
      continue;
    const auto Name = Profile.getString("profile");
    if (!NEVERD_INSPECTOR_WEB ||
        (Name == "direct-js" && !NEVERD_INSPECTOR_JS) ||
        (Name == "asar" && !NEVERD_INSPECTOR_ASAR)) {
      for (const auto Key : {"inspect", "extract", "edit-preview", "write"})
        Profile[Key] = false;
      Profile["scope"] =
          "Required offline Web reader is disabled in this build";
    }
  }
  return json::Object{{"schema_version", 1},
                      {"status", "ok"},
                      {"capabilities", std::move(Rows)}};
}

Error inspectRaw(llvm::StringRef File, const json::Object &Request,
                 Report &Out) {
  const auto *Options = Request.getObject("mapping");
  if (!Options)
    return createStringError(errc::invalid_argument,
                             "Raw input requires an explicit mapping");
  const auto Arch = Options->getString("architecture");
  const auto Processor = Arch ? parseRawProcessor(*Arch) : std::nullopt;
  const auto Number = [](const json::Value &Field) {
    if (const auto N = Field.getAsString())
      return parseUnsignedDecimalOrHex(*N);
    return Field.getAsUINT64();
  };
  const auto parse = [&](StringRef Key,
                         uint64_t Default) -> std::optional<uint64_t> {
    if (const auto *Field = Options->get(Key))
      return Number(*Field);
    return Default;
  };
  const auto Base = parse("base", 0);
  const auto Offset = parse("file_offset", 0);
  const auto Size = parse("size", 0);
  const auto Entry = parse("entry", Base.value_or(0));
  if (!Processor || !Options->get("base") || !Base || !Offset || !Size ||
      !Entry)
    return createStringError(errc::invalid_argument,
                             "Raw mapping requires a supported architecture, "
                             "base and valid extents");
  RawLoadOptions Config;
  Config.TheArch = Processor->first;
  Config.Mode = Processor->second;
  Config.Base = *Base;
  Config.Offset = *Offset;
  Config.Size = *Size;
  if (Options->get("entry"))
    Config.Entry = *Entry;
  if (const auto *Field = Options->get("vectors")) {
    const auto Vectors = Field->getAsBoolean();
    if (!Vectors)
      return createStringError(errc::invalid_argument,
                               "vectors must be a boolean");
    Config.Vectors = *Vectors;
  }
  if (const auto *Field = Options->get("additional_entries")) {
    const auto *Entries = Field->getAsArray();
    if (!Entries)
      return createStringError(errc::invalid_argument,
                               "additional_entries must be an array");
    for (const auto &Item : *Entries) {
      const auto Address = Number(Item);
      if (!Address)
        return createStringError(errc::invalid_argument,
                                 "expected an unsigned entry address");
      Config.AdditionalEntries.push_back(*Address);
    }
  }
  auto Mapping = resolveRawMapping(Config, arrayRefFromStringRef(File));
  if (!Mapping)
    return Mapping.takeError();
  Out.Summary["format"] = "raw";
  Out.Summary["profile"] = "explicit-mapping";
  Out.Summary["architecture"] = Arch->str();
  Out.Summary["file_kind"] = "image";
  Out.Summary["entry_va"] = hex(Mapping->Entry);
  if (Mapping->CodeOffset)
    Out.Summary["code_start_va"] = hex(Config.Base + Mapping->CodeOffset);
  if (Mapping->Header == RawHeader::GameBoyAdvance ||
      Mapping->Header == RawHeader::GameBoyAdvanceMultiboot) {
    reportGameBoyAdvanceMapping(Out, Config.Offset, *Mapping);
    return Error::success();
  }
  Out.tables({{"segments", "Declared Mapping"}});
  if (Out.wants("segments")) {
    Field Row{"raw.mapping", "Raw Image Mapping", hex(Mapping->Size),
              "User-declared file-to-virtual mapping"};
    Out.storage(Row, Config.Offset, Mapping->Size);
    Out.target(Row, Coordinate::VA, Config.Base, Mapping->Size);
    Out.add(std::move(Row));
  }
  return Error::success();
}

json::Object cacheStorage(const std::filesystem::path &Path, const Span &Range,
                          StopProbe Stop) {
  const auto Index = parseUnsignedDecimalOrHex(
      StringRef(Range.Source)
          .drop_front(StringLiteral("dyld.subcache.").size()));
  if (!Index || !*Index)
    return failure("invalid_range", "Expected a validated dyld subcache index");
  LoadProgress Progress;
  Progress.Stop = [](void *User) -> int {
    const auto &Probe = *static_cast<StopProbe *>(User);
    return Probe && Probe();
  };
  Progress.StopUser = &Stop;
  try {
    auto Cache = macho_loader::DyldSharedCache::open(Path, Progress);
    if (!Cache)
      return failure("input_unavailable", toString(Cache.takeError()));
    const macho_loader::DyldCacheMapping *Owner = nullptr;
    for (const auto &Map : Cache->mappings()) {
      if (Map.FileIndex != *Index || Range.Start < Map.FileOffset ||
          Range.Start - Map.FileOffset >= Map.Size ||
          Range.Size > Map.Size - (Range.Start - Map.FileOffset))
        continue;
      if (Owner)
        return failure("ambiguous_range",
                       "Multiple dyld mappings own the subcache bytes");
      Owner = &Map;
    }
    if (Owner) {
      const auto At = Owner->Address + (Range.Start - Owner->FileOffset);
      if (const auto Data = Cache->readBytes(At, Range.Size))
        return json::Object{{"schema_version", 1},
                            {"status", "ok"},
                            {"range", spanJSON(Range)},
                            {"bytes", toHex(*Data, true)}};
    }
    return failure("invalid_range",
                   "Range is outside a validated dyld subcache mapping");
  } catch (const LoadCancelled &) {
    return failure("cancelled", "Cache inspection cancelled");
  }
}

Error inspectCache(const std::filesystem::path &Path,
                   const json::Object &Request, Report &Out) {
  LoadProgress Progress;
  Progress.Stop = [](void *User) -> int {
    return static_cast<Report *>(User)->stopped();
  };
  Progress.StopUser = &Out;
  auto Cache = macho_loader::DyldSharedCache::open(Path, Progress);
  if (!Cache)
    return Cache.takeError();
  Out.Summary["format"] = "dyld-cache";
  Out.Summary["profile"] = "shared-cache";
  Out.Summary["architecture"] = "arm64e";
  Out.Summary["file_kind"] = "cache";
  Out.Summary["base_va"] = hex(Cache->baseAddress());
  Out.tables({{"images", "Cached Images"},
              {"mappings", "Cache Mappings"},
              {"segments", "Selected Image Segments"},
              {"sections", "Selected Image Sections"}});
  if (Out.wants("images")) {
    size_t Index = 0;
    for (const auto &Image : Cache->images()) {
      if (Out.stopped())
        break;
      Field Row{"dyld.image." + std::to_string(Index++), Image.Path,
                hex(Image.Address), "Image header cache address"};
      Out.target(Row, Coordinate::VA, Image.Address, 1);
      Out.add(std::move(Row));
    }
  } else if (Out.wants("mappings")) {
    size_t Index = 0;
    for (const auto &Map : Cache->mappings()) {
      if (Out.stopped())
        break;
      Field Row{"dyld.mapping." + std::to_string(Index++), "Cache Mapping",
                hex(Map.Size), "Validated cache file and virtual mapping"};
      Out.target(Row, Coordinate::VA, Map.Address, Map.Size);
      if (Map.FileIndex == 0)
        Out.storage(Row, Map.FileOffset, Map.Size);
      else
        Row.Target.push_back(
            {Coordinate::File, Map.FileOffset, Map.Size,
             "dyld.subcache." + std::to_string(Map.FileIndex)});
      Out.add(std::move(Row));
    }
  } else if (Out.wants("segments") || Out.wants("sections")) {
    const auto Member = Request.getInteger("member").value_or(0);
    if (Member < 0 || uint64_t(Member) >= Cache->images().size())
      return createStringError(errc::invalid_argument,
                               "Unknown dyld cache image index");
    auto Layout = Cache->readImageLayout(Member);
    if (!Layout)
      return Layout.takeError();
    Out.Summary["image"] = Cache->images()[Member].Path;
    size_t Index = 0;
    const auto add = [&](StringRef Name, uint64_t At, uint64_t Size,
                         uint64_t FileOffset, uint64_t FileSize) {
      Field Row{"dyld.image." + std::to_string(Member) + "." +
                    std::to_string(Index++),
                Name.str(), hex(Size),
                "File offset in the selected Mach-O image"};
      Out.target(Row, Coordinate::VA, At, Size);
      Out.target(Row, Coordinate::Member, FileOffset, FileSize);
      const auto *Map = Cache->mappingFor(At);
      if (Map && FileSize && FileSize <= Map->Size - (At - Map->Address)) {
        const auto Offset = Map->FileOffset + (At - Map->Address);
        if (!Map->FileIndex)
          Out.storage(Row, Offset, FileSize);
        else
          Row.Target.push_back(
              {Coordinate::File, Offset, FileSize,
               "dyld.subcache." + std::to_string(Map->FileIndex)});
      }
      Out.add(std::move(Row));
    };
    if (Out.wants("segments"))
      for (const auto &S : Layout->Segments) {
        if (Out.stopped())
          break;
        add(S.Name, S.Address, S.Size, S.FileOffset, S.FileSize);
      }
    else
      for (const auto &S : Layout->Sections) {
        if (Out.stopped())
          break;
        add(S.Name, S.VA, S.Size, S.FileOff, S.FileSz);
      }
  }
  return Error::success();
}

Error inspectObject(const Binary &Object, const json::Object &Request,
                    Report &Out);

Error inspectArchive(const Archive &ArchiveFile, const json::Object &Request,
                     Report &Out) {
  Out.Summary["format"] = "archive";
  Out.Summary["profile"] = ArchiveFile.isThin() ? "thin-ar" : "ar";
  Out.Summary["file_kind"] = "container";
  Out.tables({{"members", "Members"}});
  if (const auto *Member = Request.get("member");
      Member && !Out.wants("members")) {
    auto Child =
        selectArchiveMember(ArchiveFile, Member, [&] { return Out.stopped(); });
    if (!Child)
      return Child.takeError();
    auto Nested = createBinary(*Child);
    if (!Nested)
      return Nested.takeError();
    if (isa<Archive>(Nested->get()))
      return createStringError(
          errc::not_supported,
          "Select an extracted archive to inspect its own members");
    const auto Storage =
        Out.fileSpan(Child->getBufferStart(), Child->getBufferSize());
    if (!Storage)
      return createStringError(inconvertibleErrorCode(),
                               "Member bytes leave the container");
    Out.Selection = Span{Coordinate::Member, Storage->Start, Storage->Size};
    Out.Summary["container"] = "archive";
    Out.Summary["member"] = *Member;
    return inspectObject(**Nested, Request, Out);
  }
  if (!Out.wants("members"))
    return Error::success();
  Error Iteration = Error::success();
  uint64_t Index = 0;
  for (const auto &Member : ArchiveFile.children(Iteration)) {
    if (Out.stopped()) {
      consumeError(std::move(Iteration));
      return Error::success();
    }
    auto Name = Member.getName();
    if (!Name) {
      consumeError(std::move(Iteration));
      return Name.takeError();
    }
    auto Size = Member.getSize();
    if (!Size) {
      consumeError(std::move(Iteration));
      return Size.takeError();
    }
    Field Row{archive::memberID(Member.getChildOffset()), Name->str(),
              hex(*Size), "Archive member size"};
    Row.Evidence = json::Object{{"index", Index++}};
    if (!ArchiveFile.isThin()) {
      Row.Evidence["extract_member"] = Index - 1;
      if (auto Bytes = Member.getBuffer())
        Row.Encoding = Out.fileSpan(Bytes->data(), Bytes->size());
      else {
        consumeError(std::move(Iteration));
        return Bytes.takeError();
      }
    } else {
      Row.Status = "external";
    }
    Out.add(std::move(Row));
  }
  return Iteration;
}

Error inspectObject(const Binary &Object, const json::Object &Request,
                    Report &Out) {
  if (const auto *COFF = dyn_cast<COFFObjectFile>(&Object))
    return inspectCOFF(*COFF, Out);
  if (const auto *ELF = dyn_cast<ELFObjectFileBase>(&Object))
    return inspectELF(*ELF, Out);
  if (const auto *MachO = dyn_cast<MachOObjectFile>(&Object))
    return inspectMachO(*MachO, Out);
  if (const auto *Universal = dyn_cast<MachOUniversalBinary>(&Object))
    return inspectUniversal(*Universal, Request, Out);
  if (const auto *Library = dyn_cast<Archive>(&Object))
    return inspectArchive(*Library, Request, Out);
  return createStringError(errc::not_supported, "Unsupported object container");
}

} // namespace

Expected<MemoryBufferRef> selectArchiveMember(const Archive &Library,
                                              const json::Value *Member,
                                              StopProbe Stop) {
  if (!Member || Library.isThin())
    return createStringError(errc::invalid_argument,
                             "Choose a physically stored archive member");
  // A load reads a member as this chooses it.
  const auto Choice = archive::parseMemberChoice(*Member);
  if (!Choice)
    return createStringError(errc::invalid_argument,
                             "Expected a member id, name or index");
  auto Members = archive::listMembers(Library, Stop);
  if (!Members)
    return Members.takeError();
  auto Selected = archive::selectMember(*Members, *Choice);
  if (!Selected)
    return Selected.takeError();
  return MemoryBufferRef((*Selected)->Bytes, Library.getFileName());
}

std::string hex(uint64_t Value) {
  char Text[kHexWidth];
  return hexText(Value, Text).str();
}

json::Object spanJSON(const Span &Loc) {
  json::Object Result{{"kind", coordinateName(Loc.Kind)},
                      {"start", hex(Loc.Start)},
                      {"size", hex(Loc.Size)}};
  if (!Loc.Source.empty())
    Result["source"] = Loc.Source;
  return Result;
}

json::Object failure(StringRef Code, StringRef Message) {
  return json::Object{{"schema_version", 1},
                      {"status", Code == "cancelled" ? "cancelled" : "error"},
                      {"diagnostic", json::Object{{"code", Code.str()},
                                                  {"message", Message.str()}}}};
}

Report::Report(StringRef File, const Query &Request, StopProbe Stop)
    : File(File), Request(Request), Stop(Stop) {
  Summary["file_size"] = hex(File.size());
}

std::optional<Span> Report::fileSpan(const void *Start, uint64_t Size) const {
  const auto Base = reinterpret_cast<uintptr_t>(File.data());
  const auto Address = reinterpret_cast<uintptr_t>(Start);
  if (Address < Base)
    return std::nullopt;
  return fileSpan(uint64_t(Address - Base), Size);
}

std::optional<Span> Report::fileSpan(uint64_t Start, uint64_t Size) const {
  if (Start > File.size() || Size > File.size() - Start)
    return std::nullopt;
  return Span{Coordinate::File, Start, Size};
}

void Report::target(Field &Row, Coordinate Kind, uint64_t Start,
                    uint64_t Size) const {
  if (Size && Size - 1 <= std::numeric_limits<uint64_t>::max() - Start)
    Row.Target.push_back({Kind, Start, Size});
  else if (Size)
    Row.Status = "malformed";
}

void Report::storage(Field &Row, uint64_t LocalOffset, uint64_t Size) const {
  if (!Size)
    return;
  const Span Region =
      Selection.value_or(Span{Coordinate::File, 0, File.size()});
  if (LocalOffset > Region.Size || Size > Region.Size - LocalOffset) {
    Row.Status = "truncated";
    return;
  }
  target(Row, Coordinate::File, Region.Start + LocalOffset, Size);
  if (Selection)
    target(Row, Region.Kind, LocalOffset, Size);
}

void Report::field(StringRef ID, StringRef Name, uint64_t Value,
                   const void *Storage, uint64_t Width, StringRef Order,
                   StringRef Description) {
  Field Row{ID.str(), Name.str(), hex(Value), Description.str()};
  Row.Encoding = fileSpan(Storage, Width);
  Row.ByteOrder = Order;
  add(std::move(Row));
}

bool Report::orderedBefore(FieldKey A, FieldKey B) const {
  int Order = 0;
  if (Request.Sort == "name")
    Order = A.Name.compare_insensitive(B.Name);
  else if (Request.Sort == "value") {
    const auto First = A.NumericValue;
    const auto Second = B.NumericValue;
    if (First && Second)
      Order = *First < *Second ? -1 : (*First > *Second ? 1 : 0);
    else if (First || Second)
      Order = First ? -1 : 1;
    else
      Order = A.Value.compare(B.Value);
  } else {
    Order = A.ID.compare(B.ID);
  }
  if (!Order)
    return A.ID < B.ID;
  return Request.Descending ? Order > 0 : Order < 0;
}

bool Report::matchesText(FieldKey Key, bool SearchMatched) const {
  if (!Request.FieldID.empty() && Key.ID != Request.FieldID)
    return false;
  if (!Request.SelectedName.empty() && Key.Name != Request.SelectedName &&
      Key.ID != Request.SelectedName)
    return false;
  return SearchMatched || Request.Search.empty() ||
         Key.Name.contains_insensitive(Request.Search) ||
         Key.ID.contains_insensitive(Request.Search) ||
         Key.Value.contains_insensitive(Request.Search);
}

bool Report::matchesRange(const Field &Row) const {
  if (!Request.Range)
    return true;
  const auto MatchesRange = [&](const Span &Location) {
    return intersects(*Request.Range, Location);
  };
  const auto Relative = relativeEncoding(Row.Encoding);
  return (Row.Encoding && MatchesRange(*Row.Encoding)) ||
         (Relative && MatchesRange(*Relative)) ||
         llvm::any_of(Row.Target, MatchesRange);
}

void Report::add(Field Row) {
  if (!matchesText(Row.key()) || !matchesRange(Row))
    return;
  if (Request.Sort == "value")
    Row.NumericValue = parseUnsignedDecimalOrHex(Row.Value);
  keep(Row.key(), [&] { return std::move(Row); });
}

SymbolSearch Report::symbolSearch(StringRef IDPrefix) const {
  const StringRef Search = Request.Search;
  const bool CountOffPage = !Request.Range && Request.Sort.empty() &&
                            Request.FieldID.empty() &&
                            Request.SelectedName.empty();
  if (Search.empty() || IDPrefix.contains_insensitive(Search) ||
      StringRef("0x").contains_insensitive(Search))
    return {IDPrefix, SymbolSearchMode::All, CountOffPage};
  // Apply a selective range before testing the remaining text fields.
  if (Request.Range)
    return {IDPrefix, SymbolSearchMode::AnyField, false};

  // A decimal suffix can match a digit-only query or extend a suffix
  // of the prefix through the last non-digit in the query.
  const auto LastNonDigit = Search.find_last_not_of("0123456789");
  const bool MatchID =
      LastNonDigit == StringRef::npos ||
      IDPrefix.ends_with_insensitive(Search.take_front(LastNonDigit + 1));
  const bool MatchValue =
      Search.size() <= kHexWidth &&
      Search.find_first_not_of("0123456789abcdefABCDEFxX") == StringRef::npos;
  if (MatchID || MatchValue)
    return {IDPrefix, SymbolSearchMode::AnyField, false};
  return {IDPrefix, SymbolSearchMode::NameOnly, CountOffPage};
}

void Report::addSymbol(SymbolSearch Search, uint64_t Index, StringRef Name,
                       uint64_t Value, function_ref<void(Field &)> Locate,
                       function_ref<std::string()> Describe) {
  if (Search.Mode == SymbolSearchMode::NameOnly) {
    // Numbered symbols often share a long prefix. Before folding it, look
    // for the final digit at a position where the full filter could end.
    const StringRef Filter = Request.Search;
    if (isDigit(Filter.back()) &&
        Name.find(Filter.back(), Filter.size() - 1) == StringRef::npos)
      return;
    if (!Name.contains_insensitive(Filter))
      return;
  }
  if (Search.CountOffPage &&
      (Matches < Request.Offset || Rows.size() == Request.Limit)) {
    ++Matches;
    return;
  }

  std::optional<Field> Located;
  if (Request.Range) {
    Located.emplace();
    Locate(*Located);
    if (!matchesRange(*Located))
      return;
  }

  SmallString<32> ID(Search.IDPrefix);
  char IndexText[std::numeric_limits<uint64_t>::digits10 + 1];
  const auto IndexEnd =
      std::to_chars(IndexText, IndexText + sizeof(IndexText), Index).ptr;
  ID += StringRef(IndexText, static_cast<size_t>(IndexEnd - IndexText));
  char ValueText[kHexWidth];
  const FieldKey Key{ID, Name, hexText(Value, ValueText), Value};
  if (!matchesText(Key, Search.Mode != SymbolSearchMode::AnyField))
    return;
  keep(Key, [&] {
    Field Row = Located ? std::move(*Located) : Field{};
    if (!Located)
      Locate(Row);
    Row.ID = Key.ID.str();
    Row.Name = Key.Name.str();
    Row.Value = Key.Value.str();
    Row.Description = Describe();
    Row.NumericValue = Value;
    return Row;
  });
}

auto Report::rowOrder() const {
  return [this](size_t A, size_t B) {
    return orderedBefore(Rows[A].key(), Rows[B].key());
  };
}

void Report::buildRowHeap() {
  RowHeap.resize(Rows.size());
  std::iota(RowHeap.begin(), RowHeap.end(), size_t{0});
  std::make_heap(RowHeap.begin(), RowHeap.end(), rowOrder());
}

void Report::keep(FieldKey Key, function_ref<Field()> Materialize) {
  const auto Index = Matches++;
  if (Request.Sort.empty()) {
    if (Index >= Request.Offset && Rows.size() < Request.Limit)
      Rows.push_back(Materialize());
    return;
  }
  // Keep the requested prefix. Rows stay in their slots while the heap
  // reorders their indices.
  if (Rows.size() < Request.Offset + Request.Limit) {
    Rows.push_back(Materialize());
    // Native symbol IDs include the table and entry index, so their heap
    // can be built in one pass. Other tables can have equivalent keys:
    // keep their incremental heap order at page boundaries.
    if (!wants("symbols")) {
      RowHeap.push_back(Rows.size() - 1);
      std::push_heap(RowHeap.begin(), RowHeap.end(), rowOrder());
    }
    return;
  }
  if (RowHeap.empty())
    buildRowHeap();
  if (!orderedBefore(Key, Rows[RowHeap.front()].key()))
    return;
  std::pop_heap(RowHeap.begin(), RowHeap.end(), rowOrder());
  Rows[RowHeap.back()] = Materialize();
  std::push_heap(RowHeap.begin(), RowHeap.end(), rowOrder());
}

void Report::diagnostic(StringRef Code, StringRef Message) {
  Diagnostics.push_back(
      json::Object{{"code", Code.str()}, {"message", Message.str()}});
}

void Report::tables(std::initializer_list<TableInfo> Entries) {
  for (auto Table : Entries) {
    HasTable |= wants(Table.ID);
    Tables.push_back(json::Object{{"id", Table.ID}, {"name", Table.Name}});
  }
}

std::optional<Span>
Report::relativeEncoding(const std::optional<Span> &Loc) const {
  if (!Loc || !Selection || Loc->Start < Selection->Start ||
      Loc->Start - Selection->Start > Selection->Size ||
      Loc->Size > Selection->Size - (Loc->Start - Selection->Start))
    return std::nullopt;
  return Span{Selection->Kind, Loc->Start - Selection->Start, Loc->Size};
}

// A stored-field copy changes the encoding of this row, never the bytes
// its value points to. Keep this separate from the metadata-only writer:
// existing clients must not acquire broader write authority by accident.
StringRef Report::copyFormat(const Field &Row) const {
  if (!Row.Encoding || Row.Encoding->Kind != Coordinate::File ||
      !Row.Encoding->Source.empty() || !Row.Encoding->Size ||
      Row.Encoding->Size > object::limits::kMaxFieldBytes ||
      Summary.get("container"))
    return {};
  const auto Format = Summary.getString("format");
  if (Format != "pe" && Format != "coff" && Format != "elf" &&
      Format != "macho")
    return {};
  const auto &Loc = *Row.Encoding;
  if (Summary.getString("signature") == "present_unverified" &&
      (!CertificateOffset || Loc.Start + Loc.Size > *CertificateOffset))
    return {};
  if (CertificateDirectory &&
      Loc.Start < CertificateDirectory->Start + CertificateDirectory->Size &&
      Loc.Start + Loc.Size > CertificateDirectory->Start)
    return {};
  if (wants("headers") &&
      (Row.ByteOrder == "little" || Row.ByteOrder == "big") &&
      (Loc.Size == 1 || Loc.Size == 2 || Loc.Size == 4 || Loc.Size == 8))
    return "uint";
  if (wants("version") && Row.Editable)
    return "version";
  if (wants("sections") || wants("segments") || wants("directories") ||
      wants("symbols") || wants("relocations") || wants("dynamic") ||
      wants("load_commands") || wants("dylibs"))
    return "record";
  return {};
}

json::Object Report::encodeField(const Field &Row) const {
  json::Array Locations, Targets;
  json::Value Bytes(nullptr);
  if (Row.Encoding) {
    const auto &Loc = *Row.Encoding;
    Locations.push_back(spanJSON(Loc));
    if (auto Relative = relativeEncoding(Row.Encoding))
      Locations.push_back(spanJSON(*Relative));
    if (Loc.Source.empty() && Loc.Start <= File.size() &&
        Loc.Size <= File.size() - Loc.Start)
      Bytes =
          toHex(File.substr(Loc.Start,
                            std::min(Loc.Size, object::limits::kInlineBytes)),
                /*LowerCase=*/true);
  }
  for (const auto &Loc : Row.Target)
    Targets.push_back(spanJSON(Loc));
  const auto Text = [](StringRef Value) {
    return json::isUTF8(Value) ? Value.str() : json::fixUTF8(Value);
  };
  json::Object Result{
      {"id", Text(Row.ID)},
      {"name", Text(Row.Name)},
      {"value", Text(Row.Value)},
      {"description", Text(Row.Description)},
      {"encoding", std::move(Locations)},
      {"target", std::move(Targets)},
      {"bytes", std::move(Bytes)},
      {"byte_order", Row.ByteOrder},
      {"status", Row.Status},
      {"disassembly",
       Row.Disassembly && Summary.getString("container") != "archive"},
      {"editable",
       Row.Editable && Summary.getString("container") != "archive" &&
           Summary.getString("signature") != "present_unverified" &&
           Summary.getString("container_signature") != "present_unverified"}};
  if (const auto Format = copyFormat(Row); !Format.empty())
    Result["copy_edit"] =
        json::Object{{"table", Request.Table}, {"format", Format}};
  if (!Row.Evidence.empty())
    Result["evidence"] = json::Object(Row.Evidence);
  return Result;
}

json::Object Report::finish() {
  if (stopped())
    return failure("cancelled", "Object inspection cancelled");
  if (!Request.Table.empty() && !hasTable())
    return failure("unsupported_table", Request.Table);
  json::Array Page;
  size_t First = 0;
  if (!Request.Sort.empty()) {
    First = std::min<uint64_t>(Request.Offset, Rows.size());
    if (First < Rows.size()) {
      if (RowHeap.empty())
        buildRowHeap();
      // Extract only the visible page from the retained prefix.
      for (size_t End = RowHeap.size(); End > First; --End)
        std::pop_heap(RowHeap.begin(), RowHeap.begin() + End, rowOrder());
    }
  }
  for (size_t Index = First; Index < Rows.size(); ++Index) {
    if (stopped())
      return failure("cancelled", "Object inspection cancelled");
    Page.push_back(encodeField(Rows[RowHeap.empty() ? Index : RowHeap[Index]]));
  }
  return json::Object{{"schema_version", 1},
                      {"status", "ok"},
                      {"summary", std::move(Summary)},
                      {"tables", std::move(Tables)},
                      {"table", Request.Table},
                      {"offset", Request.Offset},
                      {"total", Matches},
                      {"rows", std::move(Page)},
                      {"diagnostics", std::move(Diagnostics)}};
}

Expected<Query> readQuery(const json::Object &Request) {
  const auto Offset = Request.getInteger("offset").value_or(0);
  const auto Limit =
      Request.getInteger("limit").value_or(object::limits::kPageSize);
  const auto Sort = Request.getString("sort").value_or("");
  const auto Table = Request.getString("table").value_or("");
  const auto Section = Request.getString("section");
  const auto Segment = Request.getString("segment");
  const auto *Range = Request.getObject("range");
  const auto RangeFilter = Range ? parseSpan(*Range) : std::nullopt;
  if ((Request.get("offset") && !Request.getInteger("offset")) ||
      (Request.get("limit") && !Request.getInteger("limit")) ||
      (Request.get("range") && !RangeFilter) ||
      (Request.get("slice") && Request.getInteger("slice").value_or(-1) < 0) ||
      (Request.get("table") && !Request.getString("table")) ||
      (Request.get("search") && !Request.getString("search")) ||
      (Request.get("field") && !Request.getString("field")) ||
      (Request.get("section") && !Section) ||
      (Request.get("segment") && !Segment) || (Section && Segment) ||
      (Request.get("sort") && !Request.getString("sort")) ||
      (Request.get("descending") && !Request.getBoolean("descending")) ||
      (!Sort.empty() && Sort != "name" && Sort != "value" && Sort != "id") ||
      Limit <= 0 || Limit > object::limits::kMaxPageRows || Offset < 0 ||
      Offset > INT64_MAX - Limit)
    return createStringError(errc::invalid_argument,
                             "Invalid object table query");

  const auto Name = Table == "sections"   ? Section
                    : Table == "segments" ? Segment
                                          : std::nullopt;
  return Query{Table.str(),
               Request.getString("search").value_or("").str(),
               Request.getString("field").value_or("").str(),
               Name.value_or("").str(),
               Sort.str(),
               Request.getBoolean("descending").value_or(false),
               static_cast<uint64_t>(Offset),
               static_cast<unsigned>(Limit),
               RangeFilter};
}

json::Object inspectNative(const std::filesystem::path &Path,
                           const json::Object &Request, StopProbe Stop) {
  const auto Action = Request.getString("action").value_or("inspect");
  sys::fs::file_status Status;
  if (auto EC = sys::fs::status(pathToUTF8(Path), Status))
    return failure("input_unavailable", EC.message());
  if (!sys::fs::is_regular_file(Status))
    return failure("unsupported_input", "Expected a local regular file");
  auto Bytes = MemoryBuffer::getFile(pathToUTF8(Path), /*IsText=*/false,
                                     /*RequiresNullTerminator=*/false);
  if (!Bytes)
    return failure("input_unavailable", Bytes.getError().message());
  const auto File = (*Bytes)->getBuffer();
  if (Action == "bytes") {
    const auto *Range = Request.getObject("range");
    const auto Span = Range ? parseSpan(*Range) : std::nullopt;
    if (!Span || Span->Kind != Coordinate::File ||
        Span->Size > object::limits::kMaxByteRequest)
      return failure("invalid_range", "Expected a bounded physical file range");
    if (!Span->Source.empty()) {
      if (StringRef(Span->Source).starts_with("dyld.subcache.") &&
          macho_loader::DyldSharedCache::hasMagic(File))
        return cacheStorage(Path, *Span, Stop);
      return failure(
          "unsupported_range",
          "Select the independently stored member to read its bytes");
    }
    if (Span->Start > File.size() || Span->Size > File.size() - Span->Start)
      return failure("invalid_range", "Expected a bounded physical file range");
    return json::Object{{"schema_version", 1},
                        {"status", "ok"},
                        {"range", spanJSON(*Span)},
                        {"bytes", toHex(File.substr(Span->Start, Span->Size),
                                        /*LowerCase=*/true)}};
  }

  return inspectNativeBuffer((*Bytes)->getMemBufferRef(), Request, Stop);
}

json::Object
inspectTables(const json::Object &Request, StopProbe Stop,
              function_ref<json::Object(const json::Object &)> InspectPage) {
  if (!Request.get("tables"))
    return InspectPage(Request);
  const auto *IDs = Request.getArray("tables");
  if (Request.get("table"))
    return failure("invalid_request", "Select either table or tables");
  if (!IDs || IDs->empty() || IDs->size() > object::limits::kMaxTablePages)
    return failure("invalid_request",
                   "Expected a nonempty array of up to " +
                       std::to_string(object::limits::kMaxTablePages) +
                       " table names");
  SmallVector<StringRef> Names;
  for (const auto &ID : *IDs) {
    const auto Name = ID.getAsString();
    if (!Name || Name->empty() || llvm::is_contained(Names, *Name))
      return failure("invalid_request",
                     "Expected distinct non-empty table names");
    Names.push_back(*Name);
  }
  auto Selection = Request;
  Selection.erase("tables");
  json::Object Combined;
  json::Array Pages;
  for (const auto Name : Names) {
    if (Stop && Stop())
      return failure("cancelled", "Object inspection cancelled");
    Selection["table"] = Name;
    auto Page = InspectPage(Selection);
    if (Page.getString("status") != "ok")
      return Page;
    if (Pages.empty()) {
      auto *Summary = Page.get("summary");
      auto *Tables = Page.get("tables");
      if (!Summary || !Tables)
        return failure("invalid_report",
                       "The inspector returned an incomplete table");
      Combined["schema_version"] = 1;
      Combined["status"] = "ok";
      Combined["summary"] = std::move(*Summary);
      Combined["tables"] = std::move(*Tables);
    }
    Page.erase("summary");
    Page.erase("tables");
    Pages.push_back(std::move(Page));
  }
  Combined["pages"] = std::move(Pages);
  return Combined;
}

static json::Object inspectNativePage(MemoryBufferRef Buffer,
                                      const json::Object &Request,
                                      StopProbe Stop,
                                      GameBoyAdvanceInspector &Cartridge) {
  const auto File = Buffer.getBuffer();
  auto Filter = readQuery(Request);
  if (!Filter)
    return failure("invalid_request", toString(Filter.takeError()));
  Report Out(File, *Filter, Stop);
  if (const auto ID = Buffer.getBufferIdentifier(); !ID.empty())
    Out.InputPath = std::filesystem::path(std::u8string(ID.begin(), ID.end()));
  const auto InputKind = Request.getString("input_kind");
  if ((Request.get("input_kind") && !InputKind) ||
      (InputKind &&
       !llvm::is_contained({"native", "raw", "dyld-cache", "elf", "sbf", "evm"},
                           *InputKind)))
    return failure("unsupported_input", "Unknown artifact input kind");
  const auto Magic = identify_magic(File);
  // The pictures and sounds of the PlayStation within a file of any kind.
  if (Out.wants("media") && InputKind != "raw") {
    if (std::optional<std::string> Why = mediaScanRefusal(File))
      return failure("unsupported_input", *Why);
    Out.Summary["format"] = "media-scan";
    Out.Summary["file_kind"] = "scan";
    if (auto Issue = inspectPlayStationMediaScan(File, Out))
      return failure("malformed", toString(std::move(Issue)));
    return Out.finish();
  }
  if (InputKind == "raw") {
    if (auto Issue = inspectRaw(File, Request, Out))
      return failure("invalid_mapping", toString(std::move(Issue)));
    return Out.finish();
  }
  // The low half of the reset branch displacement can look like a COFF
  // machine number. Check the complete header as the loader does.
  if ((!InputKind || InputKind == "native") &&
      (Magic == file_magic::unknown || Magic == file_magic::coff_object))
    if (auto Report = Cartridge.inspect(Out))
      return std::move(*Report);
  if (InputKind == "dyld-cache" ||
      macho_loader::DyldSharedCache::hasMagic(File)) {
    const auto ID = Buffer.getBufferIdentifier();
    const auto Path =
        std::filesystem::path(std::u8string(ID.begin(), ID.end()));
    try {
      if (auto Issue = inspectCache(Path, Request, Out))
        return failure(Out.stopped() ? "cancelled" : "malformed",
                       toString(std::move(Issue)));
    } catch (const LoadCancelled &) {
      return failure("cancelled", "Cache inspection cancelled");
    }
    return Out.finish();
  }
  // LLVM also identifies compact JSON objects as possible TAPI stubs.
  // Let the metadata reader check the filename and the actual declaration.
  if ((!InputKind || InputKind == "native") &&
      (Magic == file_magic::unknown ||
       (Magic == file_magic::tapi_file && File.starts_with("{"))))
    if (auto Unreal = inspectUnreal(Buffer, Request, Out))
      return std::move(*Unreal);
  if (InputKind == "evm" ||
      (!InputKind && Magic == file_magic::unknown &&
       evm::matchEVMInput(std::filesystem::path(std::u8string(
                              Buffer.getBufferIdentifier().begin(),
                              Buffer.getBufferIdentifier().end())),
                          File) == evm::EVMInputMatch::Bytecode)) {
    if (auto Issue = inspectEVM(Buffer, Request, Out))
      return failure("malformed", toString(std::move(Issue)));
    return Out.finish();
  }
  bool Supported = false;
  if (InputKind != "elf" && isSBFELF(arrayRefFromStringRef(File), Supported)) {
    if (!Supported)
      return failure("unsupported_profile", "Unsupported SBF ELF version");
    if (auto Issue = inspectSBF(Buffer, Request, Out))
      return failure("malformed", toString(std::move(Issue)));
    return Out.finish();
  }
  if (InputKind == "sbf")
    return failure("invalid_selection", "Expected an SBF ELF artifact");
  // A segmented (NE) module begins with a DOS stub as a PE image does, and
  // neither LLVM's readers nor this inspector read the rest.
  if (ne::hasNEHeader(arrayRefFromStringRef(File)))
    return failure("unsupported_input",
                   "A segmented (NE) module for 16-bit Windows or OS/2: "
                   "neverd ne lists its structure and 16-bit code; the "
                   "object inspector does not read it");
  // A console's executable or a chip's app image: the loader maps it for
  // the decompiler, and neither LLVM's readers nor this inspector read it.
  if (xbe::hasXBEHeader(arrayRefFromStringRef(File)))
    return failure("unsupported_input",
                   "An original Xbox executable (XBE): neverd decompile "
                   "loads its sections and kernel imports; the object "
                   "inspector does not read it");
  if (psx::hasPSXHeader(arrayRefFromStringRef(File)))
    return failure("unsupported_input",
                   "A PlayStation executable (PS-X EXE): neverd decompile "
                   "loads its program; the object inspector does not read "
                   "it");
  // A disc image's files: an Xbox disc first, whose game partition an
  // image of the whole disc holds after a video partition of ISO 9660.
  const bool XboxDisc = xbe::hasXboxDisc(arrayRefFromStringRef(File));
  if (XboxDisc || iso9660::hasVolumeDescriptor(arrayRefFromStringRef(File))) {
    if (Request.get("member") && !Out.wants("files"))
      return failure("invalid_selection",
                     "Extract a disc image's file to inspect it on its own");
    if (auto Issue =
            XboxDisc ? inspectXboxDisc(File, Out) : inspectISO9660(File, Out))
      return failure("malformed", toString(std::move(Issue)));
    return Out.finish();
  }
  if (img4::isImg4(arrayRefFromStringRef(File))) {
    if (Request.get("member"))
      return failure("invalid_selection",
                     "Extract the payload to inspect it on its own");
    if (auto Issue = inspectImg4(File, Out))
      return failure("malformed", toString(std::move(Issue)));
    return Out.finish();
  }
  if (isXAStream(File)) {
    if (auto Issue = inspectXAStream(File, Out))
      return failure("malformed", toString(std::move(Issue)));
    return Out.finish();
  }
  if (isPlayStationMedia(File)) {
    if (auto Issue = inspectPlayStationMedia(File, Out))
      return failure("malformed", toString(std::move(Issue)));
    return Out.finish();
  }
  if (isPlayStationPackage(File)) {
    if (Request.get("member"))
      return failure("invalid_selection",
                     "Extract a package's entry to inspect it on its own");
    if (auto Issue = inspectPlayStationPackage(File, Out))
      return failure("malformed", toString(std::move(Issue)));
    return Out.finish();
  }
  if (esp::isAppImage(arrayRefFromStringRef(File)))
    return failure("unsupported_input",
                   "An ESP app image: neverd decompile loads its segments; "
                   "the object inspector does not read it");
  // A Wii U module is an ELF file whose sections LLVM's reader cannot
  // follow: compressed, and of types of the console's own.
  if (InputKind != "elf" && rpx::hasRPXHeader(arrayRefFromStringRef(File))) {
    if (Request.get("member"))
      return failure("invalid_selection",
                     "Extract a module's section to inspect it on its own");
    if (auto Issue = inspectRPX(File, Out))
      return failure("malformed", toString(std::move(Issue)));
    return Out.finish();
  }
  // A PlayStation Vita module is an ELF file, often inside a signed one,
  // whose imports, exports and relocations are the console's own.
  if (InputKind != "elf" && vita::hasVitaHeader(arrayRefFromStringRef(File))) {
    if (Request.get("member"))
      return failure("invalid_selection",
                     "Extract a module's segment to inspect it on its own");
    if (auto Issue = inspectVita(File, Out))
      return failure("malformed", toString(std::move(Issue)));
    return Out.finish();
  }
  auto Binary = createBinary(Buffer);
  if (!Binary) {
    return failure(Magic == file_magic::unknown ? "unsupported_input"
                                                : "malformed",
                   toString(Binary.takeError()));
  }
  if (Request.get("slice") && !isa<MachOUniversalBinary>(Binary->get()))
    return failure("invalid_selection",
                   "Slice selection requires universal Mach-O");
  if (auto Issue = inspectObject(**Binary, Request, Out))
    return failure(Out.stopped() ? "cancelled" : "malformed",
                   toString(std::move(Issue)));
  return Out.finish();
}

json::Object inspectNativeBuffer(MemoryBufferRef Buffer,
                                 const json::Object &Request, StopProbe Stop) {
  GameBoyAdvanceInspector Cartridge(Buffer.getBuffer());
  return inspectTables(Request, Stop, [&](const json::Object &Page) {
    return inspectNativePage(Buffer, Page, Stop, Cartridge);
  });
}

json::Object inspect(const std::filesystem::path &Path,
                     const json::Object &Request, StopProbe Stop) {
  if (Stop && Stop())
    return failure("cancelled", "Object inspection cancelled");
  if (const auto *Schema = Request.get("schema_version");
      Schema && Schema->getAsInteger() != 1)
    return failure("invalid_request",
                   "Expected object inspector schema version 1");
  const auto Action = Request.getString("action");
  if (Request.get("action") && !Action)
    return failure("invalid_request", "Expected a string action");
  if (Request.get("tables") && Action && Action != "inspect")
    return failure("invalid_request",
                   "Only inspection accepts a list of tables");
  if (Action == "capabilities")
    return capabilities();
  if (Path.empty())
    return failure("invalid_request", "A local input path is required");
  if (!Action || *Action == "inspect" || *Action == "bytes")
    return inspectNative(Path, Request, Stop);
  if (*Action == "extract")
    return extractNative(Path, Request, Stop);
  if (*Action == "prepare" || *Action == "preview" || *Action == "apply")
    return editNative(Path, Request, Stop);
  return failure("invalid_request", "Unknown object inspector action");
}

} // namespace neverd::object

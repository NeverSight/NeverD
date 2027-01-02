//===- ObjectInspectorInternal.h - Shared artifact query model -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// \file
// Coordinates and page collection shared by the object readers.
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_OBJECTINSPECTORINTERNAL_H
#define NEVERD_LOADER_OBJECTINSPECTORINTERNAL_H

#include "neverd/object/ObjectInspector.h"
#include "neverd/object/UnrealBuildIdentity.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/Object/Binary.h"
#include "llvm/Support/Error.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace llvm::object {
class Archive;
class COFFObjectFile;
class ELFObjectFileBase;
class MachOObjectFile;
class MachOUniversalBinary;
} // namespace llvm::object

namespace neverd {
struct RawMapping;
} // namespace neverd

namespace neverd::coff_loader {
struct VersionInfo;
} // namespace neverd::coff_loader

namespace neverd::object {

enum class Coordinate { File, Slice, Member, Decoded, RVA, VA, VM, PC };

struct Span {
  Coordinate Kind;
  uint64_t Start;
  uint64_t Size;
  std::string Source;
};

struct FieldKey {
  llvm::StringRef ID;
  llvm::StringRef Name;
  llvm::StringRef Value;
  std::optional<uint64_t> NumericValue;
};

struct Field {
  std::string ID;
  std::string Name;
  std::string Value;
  std::string Description;
  std::optional<Span> Encoding;
  std::vector<Span> Target;
  llvm::StringRef ByteOrder;
  std::string Status = "ok";
  bool Disassembly = false;
  bool Editable = false;
  llvm::json::Object Evidence;
  std::optional<uint64_t> NumericValue;

  FieldKey key() const { return {ID, Name, Value, NumericValue}; }
};

enum class SymbolSearchMode { All, NameOnly, AnyField };

struct SymbolSearch {
  llvm::StringRef IDPrefix;
  SymbolSearchMode Mode;
  bool CountOffPage;
};

struct Query {
  std::string Table;
  std::string Search;
  std::string FieldID;
  std::string SelectedName;
  std::string Sort;
  bool Descending = false;
  uint64_t Offset = 0;
  unsigned Limit = 0;
  std::optional<Span> Range;
};

struct TableInfo {
  llvm::StringRef ID;
  llvm::StringRef Name;
};

/// File and selected image may be the same view, or the latter a bounded
/// window into the former. All physical ranges are rooted in File.
class Report {
public:
  Report(llvm::StringRef File, const Query &Request, StopProbe Stop);

  void add(Field Row);
  SymbolSearch symbolSearch(llvm::StringRef IDPrefix) const;
  /// The reader still validates every symbol. Build its display fields and
  /// locators only when selection or sorting needs them.
  void addSymbol(SymbolSearch Search, uint64_t Index, llvm::StringRef Name,
                 uint64_t Value, llvm::function_ref<void(Field &)> Locate,
                 llvm::function_ref<std::string()> Describe);
  void field(llvm::StringRef ID, llvm::StringRef Name, uint64_t Value,
             const void *Storage, uint64_t Width, llvm::StringRef Order,
             llvm::StringRef Description = {});
  std::optional<Span> fileSpan(const void *Start, uint64_t Size) const;
  std::optional<Span> fileSpan(uint64_t Start, uint64_t Size) const;
  void target(Field &, Coordinate Kind, uint64_t Start, uint64_t Size) const;
  void storage(Field &, uint64_t LocalOffset, uint64_t Size) const;
  void diagnostic(llvm::StringRef Code, llvm::StringRef Message);
  void tables(std::initializer_list<TableInfo> Entries);
  void pageTotal(uint64_t Count) { Matches = Count; }
  llvm::json::Object finish();
  bool wants(llvm::StringRef Table) const { return Request.Table == Table; }
  bool stopped() const { return Stop && Stop(); }
  bool hasTable() const { return HasTable; }
  llvm::StringRef data() const { return File; }

  llvm::json::Object Summary;
  std::optional<Span> Selection;
  std::filesystem::path InputPath;
  bool SBFLayout = false;
  // A signed PE's certificate bytes and the directory that locates them
  // are not editable object records.
  std::optional<Span> CertificateDirectory;
  std::optional<uint64_t> CertificateOffset;

private:
  std::optional<Span> relativeEncoding(const std::optional<Span> &) const;
  llvm::StringRef copyFormat(const Field &) const;
  llvm::json::Object encodeField(const Field &) const;
  bool matchesText(FieldKey, bool SearchMatched = false) const;
  bool matchesRange(const Field &) const;
  bool orderedBefore(FieldKey, FieldKey) const;
  auto rowOrder() const;
  void buildRowHeap();
  void keep(FieldKey, llvm::function_ref<Field()> Materialize);
  llvm::StringRef File;
  const Query &Request;
  StopProbe Stop;
  llvm::json::Array Diagnostics, Tables;
  uint64_t Matches = 0;
  std::vector<Field> Rows;
  std::vector<std::size_t> RowHeap;
  bool HasTable = false;
};

/// Batch selections share their input, but each page applies the
/// original query's range, sort and paging independently.
llvm::json::Object
inspectTables(const llvm::json::Object &Request, StopProbe Stop,
              llvm::function_ref<llvm::json::Object(const llvm::json::Object &)>
                  InspectPage);

llvm::Expected<Query> readQuery(const llvm::json::Object &Request);
std::string hex(uint64_t Value);
llvm::json::Object spanJSON(const Span &);
llvm::json::Object failure(llvm::StringRef Code, llvm::StringRef Message);

std::optional<llvm::json::Object>
inspectUnreal(llvm::MemoryBufferRef, const llvm::json::Object &, Report &);
void inspectUnrealFingerprint(Report &);
std::optional<llvm::json::Object> unrealSymbolEvidence(llvm::StringRef Symbol,
                                                        llvm::StringRef Lane);
std::optional<llvm::json::Object>
unrealItaniumSymbolEvidence(llvm::StringRef Symbol, llvm::StringRef Lane);
void inspectUnrealModule(Report &, const coff_loader::VersionInfo &);
void inspectUnrealBinaryIdentity(
    Report &Out, llvm::ArrayRef<UnrealSectionView> Sections,
    llvm::ArrayRef<UnrealEvidence> ExtraEvidence = {});

llvm::Error inspectCOFF(const llvm::object::COFFObjectFile &, Report &);
llvm::Error inspectEVM(llvm::MemoryBufferRef, const llvm::json::Object &,
                       Report &);
llvm::Error inspectELF(const llvm::object::ELFObjectFileBase &, Report &);
llvm::Error inspectSBF(llvm::MemoryBufferRef, const llvm::json::Object &,
                       Report &);
llvm::Error inspectELF64LE(llvm::StringRef, Report &);
llvm::Error inspectMachO(const llvm::object::MachOObjectFile &, Report &);
llvm::Error inspectUniversal(const llvm::object::MachOUniversalBinary &,
                             const llvm::json::Object &Request, Report &);
/// A PARAM.SFO, a PlayStation 3, PSP or PS Vita package ("\x7FPKG") or a
/// PlayStation 4 package ("\x7FCNT"), by its magic; its report; and the
/// bytes of one of a package's entries, in \p Copy when decrypted.
bool isPlayStationPackage(llvm::StringRef File);
llvm::Error inspectPlayStationPackage(llvm::StringRef File, Report &);
llvm::Expected<llvm::StringRef>
extractPlayStationPackageFile(llvm::StringRef File,
                              const llvm::json::Value &Member,
                              std::vector<uint8_t> &Copy);
/// A PlayStation picture (TIM) or sound (VAG) by its header; its report;
/// the pictures and sounds the media table finds within any file; and the
/// PNG or WAV file one decodes to, by its palette or, \p WithinFile, by its
/// index in the media table.
bool isPlayStationMedia(llvm::StringRef File);
llvm::Error inspectPlayStationMedia(llvm::StringRef File, Report &);
llvm::Error inspectPlayStationMediaScan(llvm::StringRef File, Report &);
/// Why the media table does not read \p File: an image of raw sectors, or
/// a stream of XA sectors, whose framing lies between their data.
std::optional<std::string> mediaScanRefusal(llvm::StringRef File);
llvm::Expected<std::vector<uint8_t>>
decodePlayStationMedia(llvm::StringRef File, const llvm::json::Value &Member,
                       bool WithinFile);
/// An Image4 container (IMG4, IM4P, IM4M or IM4R) and its payload, decoded
/// ("payload" or 0) or as the file keeps it ("stored").
llvm::Error inspectImg4(llvm::StringRef File, Report &);
llvm::Expected<std::vector<uint8_t>>
extractImg4Payload(llvm::StringRef File, const llvm::json::Value &Member);
/// A stream of CD-ROM XA sectors, as sector bodies of 2336 bytes or raw
/// sectors of 2352, by every subheader; its audio channels; and the WAV
/// file one decodes to, by its index in the channels table.
bool isXAStream(llvm::StringRef File);
llvm::Error inspectXAStream(llvm::StringRef File, Report &);
llvm::Expected<std::vector<uint8_t>>
decodeXAChannel(llvm::StringRef File, const llvm::json::Value &Member);
/// A Wii U module: its headers, sections, imports, exports, symbols and
/// relocations; and the bytes of the section \p Member names, by its name or
/// by its index in the sections table, expanded where the file compresses
/// them.
llvm::Error inspectRPX(llvm::StringRef File, Report &);
llvm::Expected<std::vector<uint8_t>>
extractRPXSection(llvm::StringRef File, const llvm::json::Value &Member);
/// Report a validated ARM mapping within the user's selected file window.
void reportGameBoyAdvanceMapping(Report &, uint64_t FileOffset,
                                 const RawMapping &);

/// The bytes and the save library evidence belong to one open input.
class GameBoyAdvanceInspector {
public:
  explicit GameBoyAdvanceInspector(llvm::StringRef File) : File(File) {}
  std::optional<llvm::json::Object> inspect(Report &);

private:
  struct Marker {
    std::size_t Index, Offset, Size;
  };
  bool scanLibraries(const Report &);
  llvm::StringRef File;
  llvm::StringRef SaveType;
  std::vector<Marker> Markers;
};

/// A PlayStation Vita module: its headers, segments, imports, exports and
/// relocations, or the headers and segments of an encrypted one; and the bytes
/// of the segment \p Member names by its index, expanded where the file
/// compresses them.
llvm::Error inspectVita(llvm::StringRef File, Report &);
llvm::Expected<std::vector<uint8_t>>
extractVitaSegment(llvm::StringRef File, const llvm::json::Value &Member);
/// The files of an ISO 9660 image or of an Xbox disc image's XDVDFS volume.
llvm::Error inspectISO9660(llvm::StringRef File, Report &);
llvm::Error inspectXboxDisc(llvm::StringRef File, Report &);
/// The bytes of the file \p Member names, by its path or by its index in
/// the files table: a part of \p File where the image holds them in one
/// run, else a copy kept in \p Copy.
llvm::Expected<llvm::StringRef>
extractISO9660File(llvm::StringRef File, const llvm::json::Value &Member,
                   std::vector<uint8_t> &Copy);
llvm::Expected<llvm::StringRef>
extractXboxDiscFile(llvm::StringRef File, const llvm::json::Value &Member);

llvm::json::Object inspectNativeBuffer(llvm::MemoryBufferRef Buffer,
                                       const llvm::json::Object &Request,
                                       StopProbe Stop);
llvm::Expected<llvm::MemoryBufferRef>
selectArchiveMember(const llvm::object::Archive &,
                    const llvm::json::Value *Member, StopProbe Stop);
llvm::json::Object extractNative(const std::filesystem::path &Path,
                                 const llvm::json::Object &, StopProbe Stop);
llvm::json::Object publishExtracted(llvm::StringRef Bytes,
                                    llvm::StringRef Destination,
                                    StopProbe Stop);

llvm::json::Object editNative(const std::filesystem::path &Path,
                              const llvm::json::Object &Request,
                              StopProbe Stop);

llvm::json::Object inspectNative(const std::filesystem::path &Path,
                                 const llvm::json::Object &Request,
                                 StopProbe Stop);

} // namespace neverd::object

#endif // NEVERD_LOADER_OBJECTINSPECTORINTERNAL_H

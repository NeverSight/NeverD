//===- UnrealInspector.cpp - Unreal file and version evidence -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Report file identity separately from package and module declarations.
///
//===----------------------------------------------------------------------===//

#include "../loader/COFF/PEResources.h"
#include "ObjectInspectorInternal.h"

#include "neverd/object/Limits.h"
#include "neverd/support/SHA256.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MemoryBufferRef.h"
#include "llvm/Support/Path.h"

#include <algorithm>
#include <iterator>
#include <limits>
#include <utility>

using namespace llvm;

namespace neverd::object {
namespace {

struct VersionDefault {
  StringLiteral Series;
  uint32_t Value;
  bool Disputed;
};

struct Fingerprint {
  uint64_t Size;
  StringLiteral Digest, Blob, Kind, Version;
  bool Control;
};

struct APISymbol {
  StringLiteral ID, Feature, Name, QualifiedName, Prefix, ItaniumPrefix;
};

struct GlobalSymbol {
  StringLiteral ID, Feature, Name, QualifiedName, Type, MSVCSymbol,
      ItaniumSymbol, MachOSymbol;
};

#ifdef NEVERD_UNREAL_DATABASE
#include "UnrealDatabase.inc"
#else
constexpr ArrayRef<VersionDefault> Defaults;
constexpr ArrayRef<Fingerprint> Files;
constexpr ArrayRef<APISymbol> APISymbols;
constexpr ArrayRef<GlobalSymbol> GlobalSymbols;
#endif

} // namespace

static std::optional<json::Object> globalSymbolEvidence(StringRef Symbol,
                                                        StringRef Lane,
                                                        bool Itanium) {
  for (const auto &Record : GlobalSymbols) {
    const StringLiteral &Spelling =
        Itanium ? Record.ItaniumSymbol : Record.MSVCSymbol;
    if (Symbol != Spelling)
      continue;
    std::string Match = Lane.str();
    if (StringRef(Match).ends_with("_prefix")) {
      Match.resize(Match.size() - (sizeof("_prefix") - 1));
      if (!StringRef(Match).ends_with("_symbol"))
        Match += "_symbol";
    }
    return json::Object{{"id", Record.ID.str()},
                        {"feature", Record.Feature.str()},
                        {"name", Record.Name.str()},
                        {"qualified_name", Record.QualifiedName.str()},
                        {"symbol_kind", "global"},
                        {"type", Record.Type.str()},
                        {"match", std::move(Match)}};
  }
  return std::nullopt;
}

static std::optional<json::Object> apiSymbolEvidence(StringRef Symbol,
                                                     StringRef Lane,
                                                     bool Itanium) {
  if (auto Evidence = globalSymbolEvidence(Symbol, Lane, Itanium))
    return Evidence;
  for (const auto &Record : APISymbols) {
    const StringLiteral &Prefix = Itanium ? Record.ItaniumPrefix : Record.Prefix;
    if (!Symbol.starts_with(Prefix))
      continue;
    return json::Object{{"id", Record.ID.str()},
                        {"feature", Record.Feature.str()},
                        {"name", Record.Name.str()},
                        {"qualified_name", Record.QualifiedName.str()},
                        {"symbol_kind", "function"},
                        {"match", Lane.str()}};
  }
  return std::nullopt;
}

std::optional<json::Object> unrealSymbolEvidence(StringRef Symbol,
                                                 StringRef Lane) {
  return apiSymbolEvidence(Symbol, Lane, false);
}

std::optional<json::Object> unrealItaniumSymbolEvidence(StringRef Symbol,
                                                        StringRef Lane) {
  return apiSymbolEvidence(Symbol, Lane, true);
}

void inspectUnrealFingerprint(Report &Out) {
  Out.Summary["unreal_database"] = std::size(Defaults) != 0;
  const StringRef File = Out.data();
  std::string Digest;
  for (const auto &Record : Files) {
    if (Record.Size != File.size())
      continue;
    if (Digest.empty())
      Digest = toHex(neverd::sha256(arrayRefFromStringRef(File)), true);
    if (Record.Digest != Digest)
      continue;
    json::Object Evidence{
        {"status", Record.Control ? "out_of_scope" : "exact_file"},
        {"kind", Record.Kind.str()},
        {"sha256", Digest},
        {"git_blob", Record.Blob.str()}};
    std::string Label = Record.Kind == "asset"            ? "Asset"
                        : Record.Kind == "legacy_package" ? "Legacy package"
                        : Record.Kind == "editor_module"  ? "Editor module"
                                                          : "Source manifest";
    if (!Record.Version.empty()) {
      Evidence["version"] = Record.Version.str();
      Label += " " + Record.Version.str();
    }
    if (Record.Control)
      Label += " (out of scope)";
    Out.Summary["unreal_file"] = std::move(Evidence);
    if (Out.wants("headers") || Out.wants("version"))
      Out.add({"unreal.file", "Unreal file fingerprint", Label,
               "Exact SHA-256 match for this file only: " + Digest});
    return;
  }
}

namespace {

void candidates(Report &Out, uint32_t Value, char Generation, bool Eligible) {
  std::string Labels;
  json::Array Series;
  bool Disputed = false;
  if (Eligible) {
    for (const auto &Default : Defaults) {
      if (Default.Series.front() != Generation || Default.Value != Value)
        continue;
      if (!Labels.empty())
        Labels += ", ";
      Labels += Default.Series.str();
      Series.push_back(Default.Series.str());
      Disputed |= Default.Disputed;
    }
  }
  const char *Status = "unknown";
  if (!Series.empty())
    Status = Disputed || Series.size() > 1 ? "ambiguous" : "candidate";
  Out.Summary["unreal_serialization"] =
      json::Object{{"status", Status},
                   {"candidates", std::move(Series)},
                   {"disputed", Disputed}};
  if (Out.wants("headers"))
    Out.add({"unreal.series", "Unreal serialization",
             Labels.empty() ? "unknown" : Labels + " (" + Status + ")",
             "Default package versions only. They do not establish the "
             "executable version."});
}

bool known(StringRef Series) {
  return std::any_of(std::begin(Defaults), std::end(Defaults),
                     [&](const auto &D) { return Series == D.Series; });
}

std::optional<json::Object> buildVersion(Report &Out) {
  auto File = Out.data();
  if (File.size() > limits::kMaxUnrealManifestBytes)
    return failure("malformed", "Unreal build manifest exceeds the size limit");
  File.consume_front("\xEF\xBB\xBF");
  auto Parsed = json::parse(File);
  if (!Parsed)
    return failure("malformed", toString(Parsed.takeError()));
  const auto *Root = Parsed->getAsObject();
  // A declared stub keeps its native reader even under this filename.
  if (Root && Root->get("tapi_tbd_version"))
    return std::nullopt;
  if (!Root || !Root->getString("BranchName"))
    return failure("unsupported_input",
                   "Expected an Unreal Build.version manifest");
  for (StringRef Key :
       {"MajorVersion", "MinorVersion", "PatchVersion", "Changelist"}) {
    auto N = Root->getInteger(Key);
    if (!N || *N < 0 || *N > std::numeric_limits<uint32_t>::max())
      return failure("malformed", "Invalid Unreal build version field");
  }
  const auto Series = std::to_string(*Root->getInteger("MajorVersion")) + "." +
                      std::to_string(*Root->getInteger("MinorVersion"));
  const auto Version =
      Series + "." + std::to_string(*Root->getInteger("PatchVersion"));
  const auto CL = *Root->getInteger("Changelist");
  const StringRef Branch = *Root->getString("BranchName");
  const auto BuildId = Root->getString("BuildId");
  Out.Summary["format"] = "unreal";
  Out.Summary["profile"] = "build-manifest";
  Out.Summary["file_kind"] = "metadata";
  Out.Summary["unreal_build"] =
      json::Object{{"status", known(Series) ? "build_declaration" : "unknown"},
                   {"version", Version},
                   {"changelist", CL ? json::Value(CL) : json::Value(nullptr)},
                   {"branch", Branch.empty() ? json::Value(nullptr)
                                             : json::Value(Branch.str())},
                   {"build_id", BuildId && !BuildId->empty()
                                    ? json::Value(BuildId->str())
                                    : json::Value(nullptr)}};
  Out.tables({{"headers", "Headers"}});
  if (Out.wants("headers")) {
    Out.add({"unreal.build.version", "Declared build", Version,
             "Build.version declaration for this manifest only"});
    Out.add({"unreal.build.changelist", "Changelist",
             CL ? std::to_string(CL) : "unspecified",
             "Zero does not identify a release build"});
    Out.add({"unreal.build.branch", "Declared branch",
             Branch.empty() ? "unspecified" : Branch.str(),
             "Build.version declaration for this manifest only"});
    Out.add({"unreal.build.id", "Declared Build ID",
             BuildId && !BuildId->empty() ? BuildId->str() : "unspecified",
             "Module compatibility identity, not a verified executable version"});
  }
  {
    UnrealBuildIdentity ManifestId;
    ManifestId.State = EngineBuildState::DeclaredOnly;
    UnrealEngineVersion Ver;
    Ver.Major = static_cast<uint16_t>(*Root->getInteger("MajorVersion"));
    Ver.Minor = static_cast<uint16_t>(*Root->getInteger("MinorVersion"));
    Ver.Patch = static_cast<uint16_t>(*Root->getInteger("PatchVersion"));
    if (CL > 0)
      Ver.Changelist = static_cast<uint32_t>(CL);
    if (!Branch.empty())
      Ver.Branch = Branch.str();
    UnrealEvidence Ev;
    Ev.Kind = UnrealEvidenceKind::AdjacentBuildManifest;
    Ev.Version = Ver;
    Ev.RawText = Ver.formatVersion();
    if (!Out.InputPath.empty())
      Ev.SourcePath = Out.InputPath.string();
    ManifestId.Version = std::move(Ver);
    if (BuildId && !BuildId->empty())
      ManifestId.DeclaredBuildId = BuildId->str();
    ManifestId.Evidence.push_back(std::move(Ev));
    Out.Summary["engine_build_identity"] = unrealBuildIdentityToJSON(ManifestId);
  }
  inspectUnrealFingerprint(Out);
  return Out.finish();
}

} // namespace

std::optional<json::Object> inspectUnreal(MemoryBufferRef Buffer,
                                          const json::Object &Request,
                                          Report &Out) {
  const StringRef File = Out.data();
  const bool Package = File.starts_with("\xc1\x83\x2a\x9e");
  if (!Package && !sys::path::filename(Buffer.getBufferIdentifier())
                       .equals_insensitive("Build.version"))
    return std::nullopt;
  if (Request.get("member") || Request.get("slice"))
    return failure("invalid_selection",
                   "Unreal metadata has no selectable member or slice");
  if (!Package)
    return buildVersion(Out);

  // FPackageFileSummary's minimum header. Only the little-endian version
  // prefix is inspected. Never treat a legacy package tag as proof of UDK.
  if (File.size() < 32)
    return failure("malformed", "Truncated Unreal package header");
  const auto Word = [&](size_t Offset) {
    return support::endian::read32le(File.data() + Offset);
  };
  const auto Legacy = static_cast<int32_t>(Word(4));
  Out.Summary["format"] = "unreal";
  Out.Summary["profile"] = "package-prefix";
  Out.Summary["file_kind"] = "asset";
  Out.Summary["byte_order"] = "little";
  Out.tables({{"headers", "Headers"}});
  const auto Add = [&](StringRef Name, int64_t Value, size_t Offset,
                       size_t Width) {
    if (!Out.wants("headers"))
      return;
    Field Row{"unreal." + Name.str(), Name.str(), std::to_string(Value),
              "Stored package version field"};
    Row.Encoding = Out.fileSpan(Offset, Width);
    Row.ByteOrder = "little";
    Out.add(std::move(Row));
  };
  if (Legacy >= 0) {
    Add("PackageVersion", Legacy & 0xffff, 4, 2);
    Add("LicenseeVersion", Legacy >> 16, 6, 2);
    candidates(Out, 0, '3', false);
  } else {
    if (Legacy < -9 || Legacy == -1)
      return failure("unsupported_profile",
                     "Unsupported Unreal package version layout");
    Add("LegacyFileVersion", Legacy, 4, 4);
    const bool HasUE5 = Legacy <= -8;
    // The -4 layout omits LegacyUE3Version.
    const size_t Pos = Legacy == -4 ? 8 : 12;
    if (Pos == 12 && Word(8) != 0 && Word(8) != 864)
      return failure("unsupported_profile",
                     "Nonstandard Unreal legacy version");
    const auto UE4 = Word(Pos);
    const auto UE5 = HasUE5 ? Word(Pos + 4) : 0;
    const size_t LicenseeAt = Pos + (HasUE5 ? 8 : 4);
    const auto Licensee = Word(LicenseeAt);
    Add("FileVersionUE4", UE4, Pos, 4);
    if (HasUE5)
      Add("FileVersionUE5", UE5, Pos + 4, 4);
    Add("LicenseeVersion", Licensee, LicenseeAt, 4);
    candidates(Out, HasUE5 ? UE5 : UE4, HasUE5 ? '5' : '4',
               !Licensee && UE4 && (!HasUE5 || (UE4 == 522 && UE5)));
  }
  inspectUnrealFingerprint(Out);
  return Out.finish();
}

void inspectUnrealModule(Report &Out, const coff_loader::VersionInfo &Info) {
  if (!Info.Fixed)
    return;
  std::optional<StringRef> Product;
  for (const auto &Entry : Info.Strings) {
    if (Entry.Key != "ProductVersion")
      continue;
    if (Product && *Product != Entry.Value)
      return;
    Product = Entry.Value;
  }
  if (!Product || !Product->consume_front("++UE"))
    return;
  const auto [Major, Tail] = Product->split("+Release-");
  const auto [Series, CL] = Tail.split("-CL-");
  if ((Major != "4" && Major != "5") || Series.split('.').first != Major ||
      !known(Series) || CL.empty() || CL.size() > 10 ||
      CL.find_first_not_of("0123456789") != StringRef::npos)
    return;
  const uint32_t MS = Info.Fixed->FileVersionMS;
  const std::string Fixed =
      std::to_string(MS >> 16) + "." + std::to_string(MS & 0xffff);
  const bool Agrees = Fixed == Series;
  Out.Summary["unreal_module"] =
      json::Object{{"status", Agrees ? "module_declaration" : "conflict"},
                   {"branch_series", Series.str()},
                   {"file_series", Fixed},
                   {"changelist", CL.str()}};
  Out.add({"unreal.module", "Unreal Engine module",
           Agrees ? Series.str() : "conflict: " + Series.str() + " / " + Fixed,
           "Release branch and fixed file version of this module only"});
}

void inspectUnrealBinaryIdentity(Report &Out,
                                 ArrayRef<UnrealSectionView> Sections,
                                 ArrayRef<UnrealEvidence> ExtraEvidence) {
  const auto FileBytes = arrayRefFromStringRef(Out.data());
  const std::filesystem::path *PathPtr =
      Out.InputPath.empty() ? nullptr : &Out.InputPath;
  const UnrealBuildIdentity Identity =
      detectUnrealBuildIdentity(Sections, FileBytes, ExtraEvidence, PathPtr);
  Out.Summary["engine_build_identity"] = unrealBuildIdentityToJSON(Identity);
  if (!Identity.ManifestError.empty())
    Out.diagnostic("unreal.manifest_invalid", Identity.ManifestError);
  if (!Out.wants("headers") && !Out.wants("version"))
    return;
  if (Identity.State == EngineBuildState::Unknown)
    return;
  std::string SummaryValue = formatUnrealBuildIdentitySummary(Identity);
  Out.add({"unreal.engine_identity", "Engine build identity", SummaryValue,
           "Static Unreal Engine build identity (separate from MSVC Rich header "
           "and module Build ID)"});
  if (Identity.MatchedRelease) {
    Out.add({"unreal.engine_identity.release", "Official Unreal release",
             Identity.MatchedRelease->Tag.str(),
             "Verified official release table match (" +
                 Identity.MatchedRelease->Source.str() + ")"});
  } else if (Identity.MatchedUDKRelease) {
    Out.add({"unreal.engine_identity.release", "Official UDK release",
             Identity.MatchedUDKRelease->Label.str(),
             "Verified official UDK release table match (" +
                 Identity.MatchedUDKRelease->Source.str() + ")"});
  }
  if (Identity.DeclaredBuildId) {
    Out.add({"unreal.engine_identity.build_id", "Declared module Build ID",
             *Identity.DeclaredBuildId,
             "Module compatibility token from Build.version, not a release version"});
  }
  for (size_t I = 0; I < Identity.Conflicts.size(); ++I) {
    Out.add({"unreal.engine_identity.conflict." + std::to_string(I),
             "Engine build conflict", Identity.Conflicts[I],
             "Conflicting Unreal Engine build evidence"});
  }
}

} // namespace neverd::object

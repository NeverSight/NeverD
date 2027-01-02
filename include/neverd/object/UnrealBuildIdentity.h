//===- UnrealBuildIdentity.h - Static Unreal Engine build ID ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Static Engine Build Identity detection for Unreal Engine 3/UDK, 4, and 5
/// PE, ELF, and Mach-O (including universal/fat) binaries across x86-64,
/// x86-32, AArch64, and ARMv7. Kept strictly separate from MSVC toolchain
/// (Rich header) identification, Unreal asset serialization versions, and
/// module Build IDs.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_OBJECT_UNREALBUILDIDENTITY_H
#define NEVERD_OBJECT_UNREALBUILDIDENTITY_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/JSON.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace neverd::object {

/// Overall classification of Engine Build Identity.
enum class EngineBuildState : uint8_t {
  /// No usable Unreal Engine version evidence was found.
  Unknown,
  /// Only a manifest declaration or unverified binary string/pattern was found
  /// with no official release table match and no corroborating binary+manifest
  /// agreement.
  DeclaredOnly,
  /// Binary evidence matches a verified official release table entry, or
  /// binary evidence and an adjacent Build.version manifest agree.
  Exact,
  /// Evidence sources disagree on version, patch, changelist, or branch.
  Conflict,
};

llvm::StringRef engineBuildStateName(EngineBuildState State);

/// Parsed Unreal Engine Version components (distinct from Serialization
/// Version and module Build ID).
struct UnrealEngineVersion {
  uint16_t Major = 0;
  uint16_t Minor = 0;
  std::optional<uint16_t> Patch;
  std::optional<uint32_t> Changelist;
  /// UE3/UDK GEngineVersion integer (e.g. 12791 for UDK-2015-02).
  std::optional<uint32_t> EngineVersion;
  std::string Branch;

  std::string formatVersion() const;
};

/// Source kind of a single piece of static Unreal version evidence.
enum class UnrealEvidenceKind : uint8_t {
  FullVersionStringUTF16,
  FullVersionStringASCII,
  EngineVersionStringsTripletX64,
  EngineVersionStringsTripletX86,
  EngineVersionStringsTripletARM64,
  FEngineVersionStoreX64,
  FEngineVersionStoreX86,
  FEngineVersionStoreARM64,
  BranchStringUTF16,
  BranchStringASCII,
  UE3BuildStringUTF16,
  UE3BuildStringASCII,
  PEVersionResource,
  AdjacentBuildManifest,
};

llvm::StringRef unrealEvidenceKindName(UnrealEvidenceKind Kind);

/// One piece of static evidence with its exact source location.
struct UnrealEvidence {
  UnrealEvidenceKind Kind = UnrealEvidenceKind::BranchStringASCII;
  UnrealEngineVersion Version;
  uint64_t Offset = 0;
  uint64_t Address = 0;
  bool HasAddress = false;
  std::string RawText;
  std::string BuildDate;
  std::string SourcePath;
};

/// One verified official Epic Games Launcher UE4/UE5 release entry.
struct OfficialUnrealRelease {
  uint16_t Major = 0;
  uint16_t Minor = 0;
  uint16_t Patch = 0;
  uint32_t Changelist = 0;
  llvm::StringLiteral Branch;
  llvm::StringLiteral Tag;
  llvm::StringLiteral Source;
};

/// One verified official UDK (Unreal Engine 3) release entry.
struct OfficialUDKRelease {
  uint32_t EngineVersion = 0;
  uint32_t Changelist = 0;
  llvm::StringLiteral Label;
  llvm::StringLiteral Source;
};

/// A mapped section view of an opened PE, ELF, or Mach-O binary.
struct UnrealSectionView {
  uint64_t FileOffset = 0;
  uint64_t VirtualAddress = 0;
  llvm::ArrayRef<uint8_t> Bytes;
  bool Executable = false;
  bool Is64Bit = true;
};

/// Resolved Engine Build Identity report for an opened artifact.
struct UnrealBuildIdentity {
  EngineBuildState State = EngineBuildState::Unknown;
  std::optional<UnrealEngineVersion> Version;
  const OfficialUnrealRelease *MatchedRelease = nullptr;
  const OfficialUDKRelease *MatchedUDKRelease = nullptr;
  /// Optional module BuildId declared by Build.version. Strictly a module
  /// compatibility token, never treated as an engine release version.
  std::optional<std::string> DeclaredBuildId;
  std::vector<UnrealEvidence> Evidence;
  std::vector<std::string> Conflicts;
  /// Non-empty when an adjacent Build.version existed but was malformed.
  std::string ManifestError;
};

/// All verified official UE4/UE5 release table entries.
llvm::ArrayRef<OfficialUnrealRelease> officialUnrealReleases();

/// All verified official UDK (UE3) release table entries.
llvm::ArrayRef<OfficialUDKRelease> officialUDKReleases();

/// Look up an exact official UE4/UE5 release by (Major, Minor, Patch,
/// Changelist) and optional Branch. Returns nullptr when no entry matches.
const OfficialUnrealRelease *
lookupOfficialUnrealRelease(uint16_t Major, uint16_t Minor, uint16_t Patch,
                            uint32_t Changelist,
                            llvm::StringRef Branch = {});

/// Look up an exact official UDK (UE3) release by Label/EngineVersion/Changelist.
/// Requires at least two agreeing identifiers (e.g. Label+Changelist,
/// Label+EngineVersion, or EngineVersion+Changelist) to return an exact match.
const OfficialUDKRelease *
lookupOfficialUDKRelease(llvm::StringRef Label,
                         std::optional<uint32_t> EngineVersion,
                         std::optional<uint32_t> Changelist);

/// Parse an Unreal Build.version JSON manifest into an evidence record.
/// Returns true on success; on failure sets OutError and leaves OutEvidence
/// unspecified. A manifest containing only BuildId without valid version fields
/// fails parsing and never turns BuildId into a version.
bool parseUnrealBuildManifest(llvm::StringRef Content,
                              UnrealEvidence &OutEvidence,
                              std::optional<std::string> &OutBuildId,
                              std::string &OutError);

/// Run the static Unreal Engine Build Identity cascade across an opened
/// binary's sections, optional extra evidence (such as PE VS_VERSION_INFO),
/// and an optional adjacent Build.version manifest next to BinaryPath.
UnrealBuildIdentity detectUnrealBuildIdentity(
    llvm::ArrayRef<UnrealSectionView> Sections,
    llvm::ArrayRef<uint8_t> FileBytes,
    llvm::ArrayRef<UnrealEvidence> ExtraEvidence = {},
    const std::filesystem::path *BinaryPath = nullptr);

/// Serialize an UnrealBuildIdentity to the shared ObjectInspector JSON schema.
llvm::json::Object
unrealBuildIdentityToJSON(const UnrealBuildIdentity &Identity);

/// Format a concise human-readable summary label (empty when Unknown).
std::string
formatUnrealBuildIdentitySummary(const UnrealBuildIdentity &Identity);

} // namespace neverd::object

#endif // NEVERD_OBJECT_UNREALBUILDIDENTITY_H

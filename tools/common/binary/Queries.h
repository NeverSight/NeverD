//===- Queries.h - Shared binary analysis queries -----------------*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Tool definitions, query dispatch, and result snapshots over one backend.
///
/// A result larger than an inline text is kept as a snapshot resource that a
/// client reads in pages of characters, at the revision it was taken.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_COMMON_BINARY_QUERIES_H
#define NEVERD_TOOLS_COMMON_BINARY_QUERIES_H

#include "Backend.h"
#include "ResourceLimits.h"
#include "Tools.h"

#include <cstddef>
#include <cstdint>
#include <list>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace neverd::binary_tools {
class Queries {
public:
  explicit Queries(Backend &Session, bool IncludeNavigation = false);
  Json listTools() const;
  /// Optional private desktop metadata, not part of the tool response.
  Json invoke(const Json &Name, const Json &Arguments,
              Json *Location = nullptr);
  Json listResources() const;
  Json readResource(const Json &URI);

  std::size_t snapshotCount() const { return Snapshots.size(); }
  std::size_t snapshotBytes() const { return CachedBytes; }

private:
  struct Snapshot {
    std::string URI, Text, MimeType, Encoding;
    Json Revision, ProjectID;
    std::size_t Characters = 0;
    /// The byte offset of every Stride-th character.
    std::vector<std::size_t> Marks;
    static constexpr std::size_t Stride = 4096;

    std::size_t byteAt(std::size_t Character) const;
  };

  Backend &Session;
  // One revision-bound numbering per session. Keep neither the source nor
  // an unbounded set of rendered pages.
  Json NumberingKey;
  reading::TemporaryNames Numbering;
  std::optional<std::size_t> BodyOffset;
  std::vector<const Tool *> Tools;
  /// Whether this session decodes with assumed ARM/Thumb modes, once asked.
  mutable std::optional<bool> AssumesModes;
  /// The modes the person who loaded the image asserted, read before the
  /// first assumption; null when none.
  std::optional<Json> AssertedModes;
  /// The modes the agent assumes, by entry key.
  Json AssumedModes = Json::object();
  /// The oldest first.
  std::list<Snapshot> Snapshots;
  std::size_t CachedBytes = 0;
  std::uint64_t SnapshotSerial = 0;

  Json callTool(const Tool &Selected, Json Arguments, Json *Location);
  /// A 32-bit ARM image NeverD loads by its own format, in a session of its
  /// own rather than a workbench's.
  bool offersModeAssumption() const;
  Json assumeModes(const Json &Arguments);
  Json overview(const Json &Arguments,
                const std::optional<std::string> &Revision);
  Json recordAt(const Json &Arguments,
                const std::optional<std::string> &Revision);
  /// A search's page of matches, filled across an immediate search's
  /// decoding steps, with each code match's function and an immediate's
  /// instruction.
  Json search(const Json &Arguments);
  /// The whole text of the C function the decompilation page \p Response
  /// is: the page, when it runs from the first line to the last.
  static std::optional<std::string> pagedFunction(const Json &Response);
  /// The whole text of the C function a decompilation page \p Response,
  /// asked for with \p Arguments, is part of, read at the page's revision;
  /// none for another representation or when it cannot be read.
  std::optional<std::string> wholeFunction(const Json &Arguments,
                                           const Json &Response);
  /// Resolve a named address. Return a refusal or an already completed
  /// indexed read; otherwise the caller issues the query at the address.
  std::optional<Json>
  prepareAddress(const std::string &Operation, Json &Arguments,
                 const std::optional<std::string> &Revision);
  /// The text inline, or a bounded snapshot link when it is too large to be.
  Json textResult(std::string Text, bool IsError, const Json &Response,
                  const char *MimeType = "text/plain",
                  const char *Encoding = "text");
  Json readSnapshot(const std::string &URI, std::string_view Path,
                    std::string_view Query);
};

} // namespace neverd::binary_tools

#endif // NEVERD_TOOLS_COMMON_BINARY_QUERIES_H

// Preserve interface spellings; resource values are defined by Limits.h.
namespace neverd::binary_tools {
inline constexpr std::size_t MaxResult =
    ::neverd::limits::binary_tools::kServerMaxResult;
inline constexpr std::size_t MaxCachedResults =
    ::neverd::limits::binary_tools::kServerMaxCachedResults;
inline constexpr std::size_t MaxSnapshots =
    ::neverd::limits::binary_tools::kServerMaxSnapshots;
} // namespace neverd::binary_tools

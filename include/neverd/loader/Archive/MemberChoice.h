//===- MemberChoice.h - The member of a static library ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Shared loader, CLI and SDK spellings for choosing the member of a static
/// library a load reads.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_ARCHIVE_MEMBERCHOICE_H
#define NEVERD_LOADER_ARCHIVE_MEMBERCHOICE_H

#include <cstdint>
#include <optional>
#include <string>

namespace neverd::archive {

/// The load options' key for the member of a static library a load reads,
/// and a project input's key for the member its files describe.
inline constexpr char kMemberKey[] = "archive_member";
/// What the project files of a member are named by, after the input's name
/// and before the digest of the member's key.
inline constexpr char kMemberProjectSuffix[] = ".member-";

/// A member as a load or an inspection chooses it: by its name, by its id
/// ("ar.member.0x" and the hexadecimal offset of its header in the file),
/// or by its position from 0.
struct MemberChoice {
  /// A name or an id; empty when Index chooses.
  std::string Name;
  std::optional<uint64_t> Index;

  bool empty() const { return Name.empty() && !Index; }
  bool operator==(const MemberChoice &Other) const {
    return Name == Other.Name && Index == Other.Index;
  }
};

} // namespace neverd::archive

#endif // NEVERD_LOADER_ARCHIVE_MEMBERCHOICE_H

//===- StackLayout.h - Reading generated C stack objects --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// One reversible spelling of generated frame records for the CLI and the
/// workbench. Coordinates are UTF-8 bytes and original zero-based rows. This
/// does not rewrite the engine's source, source maps or storage decisions.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_COMMON_READING_STACKLAYOUT_H
#define NEVERD_TOOLS_COMMON_READING_STACKLAYOUT_H

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace neverd::reading {

/// Recognize a generated record boundary, without validating its members.
/// A following local list may fold independently of the layout switch.
bool isStackDeclaration(std::string_view First, std::string_view Last);

/// Optional facts from the same complete C view. No evidence (including
/// whole-program output) permits indexing but never separating storage.
struct StackProof {
  int64_t Bytes = 0;
  int64_t ScalarBytes = 0;
  int64_t Offset = 0;
  int64_t Alignment = 0;
  // A whole-object proof never implies independent storage.
  bool Whole = false;
  int64_t ElementBytes = 0;

  struct Object {
    int64_t Offset;
    std::string Kind;
  };
  struct Zero {
    // Exact UTF-8 statement span and the bytes of the backing record.
    int64_t Begin, End, Offset, Bytes;
    // Optional complete run of ordinary Win64 pointers inside one slot.
    std::string Slot = {}, Record = {};
    std::vector<std::string> Pointers = {};
  };
  std::vector<Object> Objects = {};
  std::vector<Zero> Zeros = {};
};

struct StackEdit {
  size_t Begin, End;
  std::string Text;
  bool RemovesRow = false;
};

/// The name views borrow the original source. Edits are in source order,
/// disjoint, and never include the identifier when only its qualifier changes.
struct StackLayout {
  size_t Header = 0;
  bool Record = false;
  bool KeepStorage = false;
  std::string_view Storage, Array;
  std::map<std::string_view, std::vector<int>> Uses;
  std::vector<int> ArrayUses;
  std::vector<StackEdit> Edits;
};

/// Build a navigation plan for one unambiguous generated frame.
std::optional<StackLayout> stackLayout(std::string_view Source,
                                       const StackProof &Proof = {});

/// Apply the same edits to a C translation unit. Each function owns only
/// its own locals. Returns no string when nothing needs changing.
std::optional<std::string> compactStacks(std::string_view Source,
                                         const StackProof &Proof = {});

/// One stack identity in the same function's source-variable inventory.
/// The offset identifies storage, not the lifetime of a value in that slot.
struct StackSlotName {
  std::string Name;
  int64_t Offset;
  /// Width of an independently identified guard after a typed object.
  /// Zero for ordinary slots.
  int64_t GuardBytes = 0;
};

/// Show signed entry-SP coordinates on standalone locals. No membership
/// in a frame record, width, binding or line number changes.
std::optional<std::string>
nameStackOffsets(std::string_view Source,
                 const std::vector<StackSlotName> &Slots);

} // namespace neverd::reading

#endif // NEVERD_TOOLS_COMMON_READING_STACKLAYOUT_H

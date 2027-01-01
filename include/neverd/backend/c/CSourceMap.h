//===- CSourceMap.h - Sidecar mapping of emitted C to library evidence ----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_C_CSOURCEMAP_H
#define NEVERD_BACKEND_C_CSOURCEMAP_H

#include "neverd/backend/c/SourceVariableTypes.h"
#include "neverd/ir/SourceVariableEdits.h"
#include "neverd/ir/high/HighSourceMap.h"

#include <optional>
#include <string>
#include <vector>

namespace neverd {

struct CSourceSpan {
  /// Half-open UTF-8 byte offsets in the exact, complete emitted C text.
  size_t Begin = 0;
  size_t End = 0;
  bool operator==(const CSourceSpan &) const = default;
};

/// Where a top-level function definition begins in the emitted C text, its
/// leading comments included. A funclet body printed inside its parent's
/// definition is not a definition of its own.
struct CSourceDefinition {
  /// The function's entry, when the emitter knows it.
  std::optional<va_t> Entry;
  /// UTF-8 byte offset in the exact, complete emitted C text.
  size_t Begin = 0;
  bool operator==(const CSourceDefinition &) const = default;
};

/// A function or object the emitted C names, and the symbol its identifier
/// stands for, so that a reader of the text can name it as its source
/// language does.
struct CSourceName {
  enum class Kind : uint8_t { Function, Object, Type };
  Kind TheKind = Kind::Function;
  /// The C identifier the text spells.
  std::string Identifier;
  /// The symbol as the image spells it (the debug type name for Type); empty
  /// for a name the emitter made
  /// itself (`off_4010`) and for one several symbols share (an MSVC stem).
  std::string Symbol;
  /// The function's entry or the object's address, when the emitter knows it.
  std::optional<va_t> Address;
  bool operator==(const CSourceName &) const = default;
};

/// The program's local types an emitted unit defines (CRecordDefinitions):
/// the C, which the text holds once, and the types it defines and declares,
/// so that another language's spelling of the unit defines them as its own.
struct CSourceLocalTypes {
  std::string Text;
  std::vector<std::string> Types;
  std::vector<std::string> DeclaredTypes;
  std::vector<std::string> HeaderTypes;
  bool operator==(const CSourceLocalTypes &) const = default;
};

struct CSourceRegion {
  /// Index into CSourceMap::Recognitions, shared by both C routes.
  size_t Recognition = 0;
  std::vector<CSourceSpan> Spans;
  bool Mapped = false;
};

/// A surviving emission event's original instruction occurrences. This is
/// navigation evidence, not a complete dependency/provenance claim.
struct CSourceAnchor {
  va_t Function = 0;
  CSourceSpan Span;
  std::vector<sigs::LibraryOccurrence> Occurrences;
};

/// A nonvolatile zero fill emitted from an LLVM intrinsic, not a call
/// identified by its C spelling. Offsets are relative to the printed record.
struct CSourceFrameZero {
  va_t Function;
  CSourceSpan Span;
  uint64_t RecordBytes;
  uint64_t Offset;
  uint64_t Bytes;
  /// The declared containing member, not a claim that the fill covers
  /// any of its fields. Only a complete local type can establish that.
  struct Subrecord {
    std::string Slot, Type;
    uint64_t Offset, Bytes;
  };
  std::optional<Subrecord> Owner = {};
};

/// A virtual call's declaration under its receiver's static type. The native
/// call still loads its runtime target; this is not a proven direct edge.
struct CSourceVirtualCall {
  va_t Function = 0;
  va_t CallSite = 0;
  va_t Table = 0;
  va_t Slot = 0;
  uint64_t SlotOffset = 0;
  va_t Target = 0;
  std::string Symbol;
  std::string ReceiverType;
  bool operator==(const CSourceVirtualCall &) const = default;
};

/// Per-emission inputs and output, separate from lifted IR and from C text.
/// Input snapshots must outlive emission. Regions is replaced on every emit;
/// absence of a surviving, complete mapping leaves a region unfolded.
struct CSourceMap {
  const std::vector<sigs::LibraryRecognition> *Recognitions = nullptr;
  const HighSourceMap *HighSources = nullptr;
  /// Opt-in exact call-expression anchors for evidence views, including calls
  /// inlined into a return or argument. Ordinary navigation is unchanged.
  bool RecordCallExpressions = false;
  std::vector<CSourceRegion> Regions;
  /// Replaced on every emit; published only with byte-identical source text.
  std::vector<CSourceAnchor> Anchors;
  /// Presentation only. Published under the same byte-identity check.
  std::vector<CSourceFrameZero> FrameZeros;
  /// The top-level definitions in text order, replaced on every emit. Text
  /// before the first is the translation unit's prelude: includes, support
  /// types and declarations.
  std::vector<CSourceDefinition> Definitions;
  /// The functions and objects the text names, in identifier order, replaced
  /// on every emit.
  std::vector<CSourceName> Names;
  /// Replaced on emission; shared evidence for annotations and xrefs.
  std::vector<CSourceVirtualCall> VirtualCalls;
  /// The local types the text defines, replaced on every emit.
  std::optional<CSourceLocalTypes> LocalTypes;
  /// Emitter-owned variable identities, independently of presentation edits.
  SourceVariableInventory Variables;
  std::string VariableSnapshot;
  std::vector<std::string> StaleVariableTypes;
  std::vector<SourceVariableEditResult> VariableEditResults;
};

} // namespace neverd

#endif

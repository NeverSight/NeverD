#include "Listing.h"

#include "BrowseCache.h"
#include "Config.h"
#include "EngineSymbols.h"
#include "OperandFormatDetail.h"
#include "References.h"
#include "ResourceLimits.h"
#include "StringReferences.h"
#include "TablePage.h"
#include "TextFold.h"
#include "UnwindQuery.h"
#include "VirtualReferences.h"

#include "neverd/DataAccessWidths.h"
#include "neverd/sdk/NeverDCAPIDisasm.h"
#include "neverd/sdk/NeverDCAPIPersist.h"
#include "neverd/sdk/NeverDCAPIQuery.h"
#include "neverd/sdk/NeverDCAPISession.h"
#include "neverd/sdk/NeverDCAPISigs.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstring>
#include <deque>
#include <exception>
#include <limits>
#include <list>
#include <map>
#include <set>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace neverd::worker {
namespace {
void queryCheckpoint(const Listing::QueryControl &control, const char *phase,
                     std::uint64_t done, std::uint64_t total,
                     const char *detail) {
  if (done != total &&
      done % ::neverd::limits::worker::kListingQueryCheckpointRows)
    return;
  if (control.cancelled && control.cancelled())
    throw Error("cancelled", "Table query cancelled");
  if (control.progress)
    control.progress(phase, done, total, detail);
}

using CatalogQueryKey =
    std::tuple<std::uint64_t, std::string, std::string, bool>;

struct NameRow {
  std::uint64_t address;
  std::string_view name, kind;
};

using DisasmExFunction = const char *(*)(neverd_session_t, neverd_va_t, int,
                                         unsigned);
using FunctionDisasmFunction = const char *(*)(neverd_session_t, neverd_va_t,
                                               neverd_va_t, int, unsigned);
using CodeRefsFunction = const char *(*)(neverd_session_t, neverd_va_t, int);
using EmbeddedObjectsFunction = decltype(&neverd_embedded_objects_json);
using ImportSlotsFunction = const char *(*)(neverd_session_t);
using UnwindFrameFunction = unwind_query::Function;
using FunctionChunksFunction = const char *(*)(neverd_session_t);
using PointerRefsFunction = const char *(*)(neverd_session_t, neverd_va_t, int);
using MetadataVisitFunction = decltype(&neverd_visit_metadata_items);
using DiscoverFunctionsFunction = int (*)(neverd_session_t);
using PointerAtFunction = int (*)(neverd_session_t, neverd_va_t, neverd_va_t *,
                                  neverd_va_t *);
using DataSymbolsFunction = const char *(*)(neverd_session_t);
using DataSymbolPageFunction = const char *(*)(neverd_session_t, std::uint64_t,
                                               int);
using FunctionPresentationFunction = const char *(*)(neverd_session_t,
                                                     neverd_va_t);
using StringsExFunction = const char *(*)(neverd_session_t, const char *);
using StringsPageFunction = const char *(*)(neverd_session_t, const char *,
                                            neverd_va_t, int);
using ItemsFunction = const char *(*)(neverd_session_t);
using StringAtFunction = const char *(*)(neverd_session_t, neverd_va_t,
                                         const char *);
using DecodeTextFunction = const char *(*)(const unsigned char *, int,
                                           const char *);
using StringRefsFunction = const char *(*)(neverd_session_t, const char *,
                                           neverd_va_t, int);
using StringEncodingsFunction = const char *(*)();
using SwitchesFunction = const char *(*)(neverd_session_t, neverd_va_t, int);
using DemangleFunction = const char *(*)(const char *);
using TypeMemberFunction = const char *(*)(neverd_session_t, const char *,
                                           long long, unsigned long long,
                                           const char *);

constexpr int IndexStepFunctions = 2048;
/// AArch64's NOP, which pads code as zero words do.
constexpr std::uint32_t kAArch64Nop = 0xD503201F;
// Strings in these encodings are shown as plain bytes (`db`).
constexpr std::string_view PlainStringEncodings[] = {"ascii", "utf-8"};
constexpr char SeparatorRule[] = "; -------------------------------------------"
                                 "--------------------------------";
constexpr char SubroutineRule[] =
    "; =============== S U B R O U T I N E ======="
    "================================";
constexpr char AttributesLead[] = "; Attributes: ";
constexpr char UnwindOpen[] = "; __unwind {";
constexpr char UnwindClose[] = "; } // starts at ";
constexpr char ChunkStartLead[] = "; START OF FUNCTION CHUNK FOR ";
constexpr char ChunkEndLead[] = "; END OF FUNCTION CHUNK FOR ";
constexpr char SegmentRule[] = "; ============================================="
                               "==============================";
// A loader segment's remainder outside every section is mapped in pages.
constexpr std::uint64_t LoadSegmentAlignment = 0x1000;
// The section a classic listing assumes the data segment register holds.
constexpr char DataSectionName[] = ".data";
constexpr char SegmentRegistersLead[] = "es:nothing, ss:nothing, ds:";
constexpr char SegmentRegistersTail[] = ", fs:nothing, gs:nothing";

std::string takeString(const char *value) {
  if (!value)
    return {};
  std::string result(value, strnlen(value, MaxBackendBytes + 1));
  neverd_free_string(value);
  if (result.size() > MaxBackendBytes)
    throw Error("budget_exceeded", "Engine result exceeds the adapter budget");
  return result;
}
Json takeJson(const char *value) {
  const auto text = takeString(value);
  if (text.empty())
    return nullptr;
  try {
    return parseJson(text, MaxBackendBytes);
  } catch (const Error &) {
    throw Error("engine_error", "Engine returned malformed JSON");
  }
}
std::uint64_t jsonAddress(const Json &value) {
  if (!value.is_string())
    return 0;
  const auto &text = value.get_ref<const std::string &>();
  std::uint64_t result = 0;
  if (text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))
    std::from_chars(text.data() + 2, text.data() + text.size(), result, 16);
  return result;
}
std::uint64_t jsonCount(const Json &value) {
  if (value.is_number_unsigned())
    return value.get<std::uint64_t>();
  if (value.is_number_integer())
    return static_cast<std::uint64_t>(
        std::max<std::int64_t>(0, value.get<std::int64_t>()));
  return jsonAddress(value);
}
std::string upperHex(std::uint64_t value, unsigned width = 0) {
  char buffer[24];
  const auto end = std::to_chars(buffer, buffer + sizeof buffer, value, 16).ptr;
  std::string digits(buffer, end);
  std::transform(digits.begin(), digits.end(), digits.begin(),
                 [](unsigned char c) { return std::toupper(c); });
  if (digits.size() < width)
    digits.insert(0, width - digits.size(), '0');
  return digits;
}

enum class Flow : std::uint8_t {
  None,
  Call,
  IndirectCall,
  Jump,
  CondJump,
  IndirectJump,
  Return
};
Flow parseFlow(const std::string &kind) {
  if (kind == "call")
    return Flow::Call;
  if (kind == "icall")
    return Flow::IndirectCall;
  if (kind == "jump")
    return Flow::Jump;
  if (kind == "cjump")
    return Flow::CondJump;
  if (kind == "ijump")
    return Flow::IndirectJump;
  if (kind == "ret")
    return Flow::Return;
  return Flow::None;
}
std::string_view flowName(Flow flow) {
  switch (flow) {
  case Flow::Call:
    return "call";
  case Flow::IndirectCall:
    return "icall";
  case Flow::Jump:
    return "jump";
  case Flow::CondJump:
    return "cjump";
  case Flow::IndirectJump:
    return "ijump";
  case Flow::Return:
    return "ret";
  case Flow::None:
    break;
  }
  return {};
}
bool fallsThrough(Flow flow) {
  return flow != Flow::Jump && flow != Flow::IndirectJump &&
         flow != Flow::Return;
}
bool isBranch(Flow flow) {
  return flow == Flow::Jump || flow == Flow::CondJump;
}

#define NEVERD_CLASSIC_NAME(Id, Spelling)                                      \
  constexpr std::string_view Id = Spelling;
#define NEVERD_FUNCTION_ATTRIBUTE(Id, Spelling)                                \
  constexpr std::string_view Id = Spelling;
#define NEVERD_FRAME_NAME_PREFIX(Id, Prefix)                                   \
  constexpr std::string_view Id = Prefix;
#define NEVERD_SWITCH_TEXT(Id, Spelling)                                       \
  constexpr std::string_view Id = Spelling;
#include "ListingVocabulary.def"
#define NEVERD_DATA_ITEM_NAME(Id, Prefix)                                      \
  constexpr std::string_view Id = Prefix;
#define NEVERD_IMPORT_SLOT_SUFFIX(Suffix)                                      \
  constexpr std::string_view ImportSlotSuffix = Suffix;
#include "neverd/DataNames.def"

struct Region {
  std::uint64_t start = 0, end = 0, initializedEnd = 0, linear = 0;
  std::optional<std::uint64_t> fileOffset;
  std::string name;
  bool read = false, write = false, exec = false;
  std::uint64_t alignment = 1;
};
struct Function {
  std::uint64_t entry = 0, end = 0, size = 0;
  /// Display name; engineName is the engine's own spelling of it.
  std::string name, engineName;
  std::string prototype, prototypeName;
  bool library = false, exported = false;
  /// An executable veneer forwarding to an import (ELF PLT entry, stub).
  bool thunk = false;
  /// Only the entry instruction, not its embedded or virtual references.
  /// Rebuilding the function inventory discards the proof with its entry.
  bool entryWithoutRefs = false;
  /// For a part of a function's code apart from its body, a chunk, the
  /// entry of the function it belongs to.  A chunk has no name of its own.
  std::optional<std::uint64_t> chunkOf;
};
/// Where an instruction leaves the stack pointer (NEVERD_DISASM_STACK): its
/// value before the instruction plus delta, or base's value plus delta.
struct StackMove {
  std::int64_t delta = 0;
  std::string base;
  bool known = true;
};
struct Instruction {
  std::uint64_t address = 0;
  std::uint32_t size = 0;
  std::string mnemonic, operands, bytes;
  std::vector<unsigned> operandBits;
  Flow flow = Flow::None;
  std::optional<std::uint64_t> target;
  std::vector<std::pair<std::uint64_t, RefKind>> refs;
  std::map<std::uint64_t, std::uint8_t> accessWidths;
  /// Absent when the engine does not state stack moves.
  std::optional<StackMove> stackMove;
  /// The stack pointer's offset from its value at the function's entry
  /// before this instruction, when every path to it agrees.
  std::optional<std::int64_t> stackDelta;
  std::optional<std::int64_t> frameDelta;
};
/// An unwind frame a listing marks.
struct UnwindMark {
  std::uint64_t begin = 0, end = 0;
  std::string personality;
};
struct DecodedFunction {
  std::map<std::int64_t, std::string> manualNames;
  std::vector<Instruction> instructions;
  struct Boundary {
    std::uint64_t address;
    std::uint32_t size;
    Flow flow;
  };
  /// Larger bodies retain every proven boundary, but only a bounded prefix
  /// of detailed instructions. The rest are read from their engine pages.
  std::vector<Boundary> instructionIndex;
  std::vector<std::pair<std::uint64_t, std::uint64_t>> pageCursors;
  mutable std::vector<Instruction> instructionPage;
  std::set<std::uint64_t> labels;
  std::uint64_t entry = 0;
  std::uint64_t end = 0;
  std::optional<UnwindMark> unwind;
  std::string recoveryError;
  /// The frame register a prologue sets up, or empty.
  std::string_view frameRegister;
  /// The stack register, when the stack pointer is tracked.
  std::string_view stackRegister;
  /// The frame's base as an offset from the stack pointer at entry: the frame
  /// register's value, or the entry stack pointer without one.  Variables
  /// lie below it and arguments above the return address and saved frame
  /// pointer.
  std::int64_t frameBase = 0;
  bool semanticFrame = false;
  /// Stack variables by offset from the frame's base, with their bytes.
  std::map<std::int64_t, unsigned> frame;
};
/// An engine encoding as the listing uses it.
struct EncodingInfo {
  std::string spelling;
  unsigned unit = 1;
};
struct StringItem {
  /// The length counts bytes without the terminator, one code unit long.
  std::uint64_t address = 0, length = 0;
  std::string value, name;
  /// The engine's encoding name (neverd_string_encodings_json).
  std::string encoding;
  unsigned unit = 1;
};
struct ImportSlot {
  std::string name, module, label;
};
struct Reference {
  std::uint64_t to = 0, from = 0;
  RefKind kind = RefKind::Offset;
  /// The bytes a read or write accesses; 0 when the engine names none.
  std::uint8_t width = 0;
};
/// The finished reference index, in order of target and then source.  A
/// function's first view replaces the rows from its extent, so the rows are
/// held in blocks of addresses, by target and again by source, and a change
/// moves only the blocks it touches.
class ReferenceIndex {
public:
  using Rows = std::vector<Reference>;

  static bool before(const Reference &a, const Reference &b) {
    return a.to != b.to ? a.to < b.to : a.from < b.from;
  }

  /// \p sorted is in the index's order.
  void assign(const Rows &sorted) {
    clear();
    rows_ = sorted.size();
    for (const auto &row : sorted) {
      targets_[blockOf(row.to)].push_back(row);
      sources_[blockOf(row.from)].push_back(row);
    }
  }
  void clear() {
    targets_.clear();
    sources_.clear();
    rows_ = 0;
  }
  std::size_t size() const { return rows_; }

  /// Sources are grouped by page, not sorted within it. Match the exact
  /// instruction or data address without decoding a containing function.
  template <typename Each>
  void forSource(std::uint64_t address, Each each) const {
    const auto block = sources_.find(blockOf(address));
    if (block != sources_.end())
      for (const auto &row : block->second)
        if (row.from == address)
          each(row);
  }

  /// The rows that refer to \p address.
  std::pair<Rows::const_iterator, Rows::const_iterator>
  to(std::uint64_t address) const {
    static const Rows none;
    const auto block = targets_.find(blockOf(address));
    if (block == targets_.end())
      return {none.end(), none.end()};
    return {firstAfter(block->second, address, true),
            firstAfter(block->second, address, false)};
  }
  /// The first target after \p address.
  std::optional<std::uint64_t> targetAfter(std::uint64_t address) const {
    auto block = targets_.lower_bound(blockOf(address));
    if (block != targets_.end() && block->first == blockOf(address)) {
      const auto next = firstAfter(block->second, address, false);
      if (next != block->second.end())
        return next->to;
      ++block;
    }
    if (block == targets_.end())
      return std::nullopt;
    return block->second.front().to;
  }
  /// The last target at or before \p address.
  std::optional<std::uint64_t> targetAtOrBefore(std::uint64_t address) const {
    auto block = targets_.upper_bound(blockOf(address));
    if (block == targets_.begin())
      return std::nullopt;
    --block;
    if (block->first == blockOf(address)) {
      const auto next = firstAfter(block->second, address, false);
      if (next != block->second.begin())
        return std::prev(next)->to;
      if (block == targets_.begin())
        return std::nullopt;
      --block;
    }
    return block->second.back().to;
  }
  /// Each row, in the index's order.
  template <typename Each> void forEach(Each each) const {
    for (const auto &[key, rows] : targets_)
      for (const auto &row : rows)
        each(row);
  }
  /// Each row with a target from \p first up to \p end, in the index's order.
  template <typename Each>
  void forTargets(std::uint64_t first, std::uint64_t end, Each each) const {
    for (auto block = targets_.lower_bound(blockOf(first));
         block != targets_.end() && block->second.front().to < end; ++block)
      for (auto row = firstAfter(block->second, first, true);
           row != block->second.end() && row->to < end; ++row)
        each(*row);
  }
  /// Drops the rows from [\p first, \p end) that \p drop chooses.
  template <typename Drop>
  void eraseFrom(std::uint64_t first, std::uint64_t end, Drop drop) {
    if (first >= end)
      return;
    for (auto block = sources_.lower_bound(blockOf(first));
         block != sources_.end() && block->first <= blockOf(end - 1); ++block)
      std::erase_if(block->second, [&](const Reference &row) {
        if (row.from < first || row.from >= end || !drop(row))
          return false;
        eraseTarget(row);
        return true;
      });
  }
  /// Adds \p row after any row that orders the same.
  void insert(const Reference &row) {
    auto &rows = targets_[blockOf(row.to)];
    rows.insert(std::upper_bound(rows.begin(), rows.end(), row, before), row);
    sources_[blockOf(row.from)].push_back(row);
    ++rows_;
  }
  Rows flattened() const {
    Rows rows;
    rows.reserve(rows_);
    forEach([&](const Reference &row) { rows.push_back(row); });
    return rows;
  }

private:
  static std::uint64_t blockOf(std::uint64_t address) { return address >> 12; }
  /// The first of \p rows with a target after \p address, or from it on.
  static Rows::const_iterator
  firstAfter(const Rows &rows, std::uint64_t address, bool including) {
    return std::partition_point(
        rows.begin(), rows.end(), [&](const Reference &row) {
          return including ? row.to < address : row.to <= address;
        });
  }
  void eraseTarget(const Reference &row) {
    const auto block = targets_.find(blockOf(row.to));
    auto &rows = block->second;
    auto at = std::lower_bound(rows.begin(), rows.end(), row, before);
    while (at->kind != row.kind)
      ++at;
    rows.erase(at);
    --rows_;
    if (rows.empty())
      targets_.erase(block);
  }

  std::map<std::uint64_t, Rows> targets_, sources_;
  std::size_t rows_ = 0;
};
/// A jump table whole-program analysis recovered (neverd_switches_json).
struct SwitchTable {
  std::uint64_t jump = 0;
  std::optional<std::uint64_t> load, table;
  unsigned entrySize = 0;
  std::uint64_t stride = 0;
  /// How every slot stores its target, empty when the engine names no form.
  std::string form;
  /// The slots, and each target with the table indexes that select it.
  std::size_t entries = 0;
  std::map<std::uint64_t, std::vector<std::int64_t>> targets;
  /// The instructions that read the table's entries, and a two-level
  /// table's index entries, with the bytes each reads.
  std::vector<std::pair<std::uint64_t, unsigned>> loads;
  /// Where the bounds check sends a value the table does not cover, and the
  /// instruction that sets the flags it tests.
  std::optional<std::uint64_t> defaultTarget, guard;
};
/// A jump table slot whose form is known, and the target it holds.
struct SwitchSlot {
  std::uint64_t address = 0, target = 0;
  std::size_t table = 0;
};
/// The index table a two-level switch reads first (neverd_switches_json
/// "index"): its entry K holds the table slot of the switch's K-th target.
struct SwitchIndexRun {
  std::uint64_t address = 0, entries = 0;
  unsigned entrySize = 0;
  std::size_t table = 0;
  /// The largest slot an entry holds, whose spelling every entry pads to.
  std::uint64_t widest = 0;
};
/// The data directive of an item \p bytes wide; empty for other widths.
std::string_view dataDirective(unsigned bytes) {
  switch (bytes) {
  case 1:
    return "db";
  case 2:
    return "dw";
  case 4:
    return "dd";
  case 8:
    return "dq";
  }
  return {};
}

enum class ItemKind : std::uint8_t {
  Instruction,
  Byte,
  String,
  Align,
  Uninitialized,
  Slot,
  /// A data slot the loader relocated to hold a pointer.
  Pointer,
  /// A slot of a switch's jump table.
  SwitchEntry,
  /// A line of entries of a two-level switch's index table.
  SwitchIndex,
  /// A value of one to eight bytes the user defined.
  Data,
  /// A loader-decoded data structure, including its typed RVA fields.
  Metadata,
  /// A repeated padding byte in a gap between recovered code items.
  Repeat
};
struct Item {
  std::uint64_t start = 0, size = 1;
  ItemKind kind = ItemKind::Byte;
  int region = -1, function = -1;
  std::size_t index = 0;
  std::uint64_t alignment = 0;
  bool userCode = false;
  /// An instruction decoded in a function's extent that its recovered body
  /// does not reach, owned by no function.
  bool looseCode = false;
  bool pagedCode = false;
};
struct MetadataField {
  std::uint64_t offset = 0, size = 0, target = 0;
  std::string name, role;
};
struct MetadataItem {
  std::uint64_t address = 0, size = 0;
  std::string type;
  std::vector<MetadataField> fields;
};
/// An item the listing lays out from what it knows besides the bytes: a
/// named object as large as its symbol says, or data the code reads or
/// writes, as wide as those accesses.
struct AutoData {
  std::uint64_t size = 0;
};

struct Line {
  std::uint64_t item = 0, address = 0;
  std::uint64_t itemSize = 0;
  std::uint32_t sub = 0;
  AddressClass cls = AddressClass::Unexplored;
  const char *kind = "data";
  StyledText text;
  std::optional<std::uint64_t> target;
  std::string flow;
  int function = -1;
};

Json spansJson(const StyledText &text) {
  Json spans = Json::array();
  for (const auto &span : text.spans()) {
    Json entry = {span.start, span.length, static_cast<int>(span.role)};
    if (span.address)
      entry.push_back(hexAddress(*span.address));
    spans.push_back(std::move(entry));
  }
  return spans;
}

/// The code point of the UTF-8 sequence at \p at, advancing past it, or
/// nothing for a malformed sequence (which advances one byte).
std::optional<std::uint32_t> nextCodePoint(std::string_view text,
                                           std::size_t &at) {
  const auto byte = [&](std::size_t i) {
    return static_cast<unsigned char>(text[i]);
  };
  const unsigned char lead = byte(at);
  const unsigned length = lead < 0x80             ? 1
                          : (lead & 0xe0) == 0xc0 ? 2
                          : (lead & 0xf0) == 0xe0 ? 3
                          : (lead & 0xf8) == 0xf0 ? 4
                                                  : 0;
  if (!length || at + length > text.size()) {
    ++at;
    return std::nullopt;
  }
  std::uint32_t code = length == 1 ? lead : lead & (0x7f >> length);
  for (unsigned i = 1; i < length; ++i) {
    if ((byte(at + i) & 0xc0) != 0x80) {
      ++at;
      return std::nullopt;
    }
    code = code << 6 | (byte(at + i) & 0x3f);
  }
  static constexpr std::uint32_t Smallest[] = {0, 0, 0x80, 0x800, 0x10000};
  if (code < Smallest[length] || code > 0x10ffff ||
      (code >= 0xd800 && code <= 0xdfff)) {
    ++at;
    return std::nullopt;
  }
  at += length;
  return code;
}

/// A character a listing shows as itself: not a control, a formatting or
/// direction mark, a byte order mark or a private-use character.
bool isShownCharacter(std::uint32_t c) {
  return c >= 0x20 && c != 0x7f && !(c >= 0x80 && c < 0xa0) &&
         !(c >= 0x200b && c <= 0x200f) && !(c >= 0x202a && c <= 0x202e) &&
         !(c >= 0x2060 && c <= 0x206f) && c != 0xfeff &&
         !(c >= 0xe000 && c <= 0xf8ff) && c < 0xf0000;
}

/// A string as data operands: shown characters quoted, others as numbers
/// (`'caf',0E9h,' cr',0`), up to \p limit characters, then the terminator.
std::string escapeString(const std::string &value, std::size_t limit) {
  std::string result;
  bool quoted = false;
  std::size_t shown = 0;
  for (std::size_t at = 0; at < value.size();) {
    if (shown++ >= limit) {
      if (quoted)
        result += '\'';
      result += quoted ? ",..." : "...";
      return result;
    }
    const std::size_t start = at;
    const auto code = nextCodePoint(value, at);
    const std::uint32_t number =
        code ? *code : static_cast<unsigned char>(value[start]);
    if (code && isShownCharacter(*code) && *code != '\'') {
      if (!quoted) {
        if (!result.empty())
          result += ',';
        result += '\'';
        quoted = true;
      }
      result.append(value, start, at - start);
    } else {
      if (quoted) {
        result += '\'';
        quoted = false;
      }
      if (!result.empty())
        result += ',';
      result += x86Number(number);
    }
  }
  if (quoted)
    result += '\'';
  if (!result.empty())
    result += ',';
  result += '0';
  return result;
}

/// A string as a comment quotes it: C escapes in double quotes, cut after
/// CommentStringLength escaped characters (`"Calling appendChild() on a"...`).
std::string quoteString(const std::string &value) {
  std::string escaped;
  std::size_t characters = 0;
  bool cut = false;
  for (std::size_t at = 0; at < value.size();) {
    const std::size_t start = at;
    const auto code = nextCodePoint(value, at);
    std::string piece;
    if (!code) {
      piece = "\\x" + upperHex(static_cast<unsigned char>(value[start]), 2);
    } else if (*code == '"' || *code == '\\') {
      piece = std::string("\\") + static_cast<char>(*code);
    } else if (*code == '\n') {
      piece = "\\n";
    } else if (*code == '\t') {
      piece = "\\t";
    } else if (*code == '\r') {
      piece = "\\r";
    } else if (!isShownCharacter(*code)) {
      piece = *code < 0x100 ? "\\x" + upperHex(*code, 2)
                            : "\\u{" + upperHex(*code) + "}";
    } else {
      piece.assign(value, start, at - start);
    }
    // Every escape counts as its spelled characters, a character as one.
    const std::size_t width =
        piece.size() > 1 && piece[0] == '\\' ? piece.size() : 1;
    if (characters + width >
        ::neverd::limits::worker_config::kListingCommentStringLength) {
      cut = true;
      break;
    }
    characters += width;
    escaped += piece;
  }
  return "\"" + escaped + "\"" + (cut ? "..." : "");
}
} // namespace

struct Listing::Impl {
  neverd_session_t session;
  DisasmExFunction disasmEx = nullptr;
  FunctionDisasmFunction functionDisasm = nullptr;
  CodeRefsFunction codeRefs = nullptr;
  EmbeddedObjectsFunction embeddedObjects = nullptr;
  ImportSlotsFunction importSlots = nullptr;
  UnwindFrameFunction unwindFrame = nullptr;
  FunctionChunksFunction functionChunks = nullptr;
  PointerRefsFunction pointerRefs = nullptr;
  PointerRefsFunction candidatePointerRefs = nullptr;
  PointerRefsFunction metadataQuery = nullptr;
  MetadataVisitFunction metadataVisit = nullptr;
  FunctionPresentationFunction functionPresentation = nullptr;
  DiscoverFunctionsFunction discoverFunctions = nullptr;
  DiscoverFunctionsFunction discoverFunctionsStep = nullptr;
  decltype(&neverd_session_discover_functions_cancellable) discoverInPlace =
      nullptr;
  PointerAtFunction pointerAtQuery = nullptr;
  DataSymbolsFunction dataSymbols = nullptr;
  DataSymbolPageFunction dataSymbolPage = nullptr;
  StringsExFunction stringsEx = nullptr;
  StringsPageFunction stringsPage = nullptr;
  ItemsFunction itemsQuery = nullptr;
  /// neverd_operand_formats_json, which has the items query's signature.
  ItemsFunction operandFormatsQuery = nullptr;
  /// The user's operand formats by instruction address, by operand index.
  std::unordered_map<std::uint64_t, std::vector<NumberFormat>> numberFormats;
  /// neverd_local_type_member_json, which names structure offsets, and what
  /// it answered for each type, offset and access width, read again with the
  /// formats.
  TypeMemberFunction typeMember = nullptr;
  std::map<std::tuple<std::string, std::int64_t, unsigned>,
           std::optional<StructLanding>>
      landings;
  StructNamer structNamer;
  StringAtFunction stringAtQuery = nullptr;
  DecodeTextFunction decodeText = nullptr;
  /// The user's data items (neverd_items_json) by address: a value, a string
  /// or undefined bytes, over what analysis reads in them.
  struct UserItem {
    std::uint64_t size = 1;
    std::string kind, encoding, type;
    std::uint64_t elementSize = 0, count = 0, alignment = 0;
  };
  std::map<std::uint64_t, UserItem> userItems;
  std::map<std::string, Json> dataElementTypes;
  std::map<std::tuple<std::string, std::uint64_t, unsigned, bool>,
           std::optional<std::string>>
      enumValues;
  std::map<std::uint64_t, Json> stackFrames;
  std::map<std::uint64_t, Instruction> userInstructions;
  StringRefsFunction stringRefs = nullptr;
  SwitchesFunction switchesQuery = nullptr;
  DemangleFunction demangle = nullptr;
  /// Names as the engine demangles them, where that differs.
  std::unordered_map<std::string, std::string> demangledNames;
  /// The instructions referring to strings, and the string options and
  /// function count they were listed for.
  StringReferenceTable stringReferenceTable;
  std::optional<std::string> stringReferencesKey;
  /// Options for neverd_strings_ex_json, empty for the engine's defaults.
  std::string stringOptions;
  /// Encoding name -> how the listing spells and reads it.
  std::unordered_map<std::string, EncodingInfo> stringEncodings;
  /// Whether the engine's function detector has run for this image.
  bool discovered = false;
  bool discoveryFailed = false;
  bool allowSteppedDiscovery = false;
  bool discoveryListingPending = false;
  OperandDialect dialect = OperandDialect::Generic;
  bool wide = true, elf = false, macho = false;
  bool processorImage = false, functionRecovery = false;
  unsigned addressDigits = 16, pointerSize = 8;
  std::uint64_t imageEntry = 0;
  /// Code the loader runs on its own besides the entry (DT_INIT, DT_FINI).
  std::set<std::uint64_t> runtimeEntries;

  bool built = false;
  bool initialCatalog = true;
  bool initialPage = true;
  BrowseCache cache;
  std::string inventoryKey;
  int builtFunctionCount = -1;
  /// The names, or the user's items, changed since the listing was built:
  /// the next query reads them again over what the build scanned.
  bool namesStale = false;
  /// All that made the names stale since the last build is functions' names,
  /// and the generations those advanced, which views do not read.
  bool functionNamesStale = false;
  Listing::KeptFacts keptFacts;
  Listing::KeepFact keepFact;
  std::uint64_t functionNameGenerations = 0, nameBuilds = 0;
  std::uint64_t entryReferenceScans = 0;
  /// What the last full build read that names and the user's items do not
  /// change: the string scan, and the import, import slot and export rows.
  std::vector<StringItem> scannedStrings;
  /// The scan's strings in address order, and the furthest byte after each
  /// that it or one before it reaches: what a span shares with a string reads
  /// in one search (scannedStringsCover).
  std::vector<std::uint64_t> scannedStringAddresses, scannedStringReach;
  void indexScannedStrings() {
    std::vector<std::pair<std::uint64_t, std::uint64_t>> spans;
    spans.reserve(scannedStrings.size());
    for (const auto &string : scannedStrings)
      spans.emplace_back(string.address,
                         string.address + string.length + string.unit);
    std::sort(spans.begin(), spans.end());
    scannedStringAddresses.clear();
    scannedStringReach.clear();
    scannedStringAddresses.reserve(spans.size());
    scannedStringReach.reserve(spans.size());
    std::uint64_t reach = 0;
    for (const auto &[address, end] : spans) {
      reach = std::max(reach, end);
      scannedStringAddresses.push_back(address);
      scannedStringReach.push_back(reach);
    }
  }
  /// Whether a string of the scan shares a byte with [\p address, \p end).
  bool scannedStringsCover(std::uint64_t address, std::uint64_t end) const {
    const auto before = static_cast<std::size_t>(
        std::lower_bound(scannedStringAddresses.begin(),
                         scannedStringAddresses.end(), end) -
        scannedStringAddresses.begin());
    return before && scannedStringReach[before - 1] > address;
  }
  Json importRows, importSlotRows, exportRows;
  std::uint64_t generation = 1;
  std::vector<Region> regions;
  std::vector<Function> functions;
  /// Non-chunk functions, in address order, as indexes into functions.
  /// The functions operation pages this instead of a JSON index once it
  /// passes the function-index budget.
  std::vector<std::uint32_t> listedFunctions;
  // Retain only the latest query's compact row order. No whole-catalog JSON.
  std::optional<CatalogQueryKey> functionWindowKey, nameWindowKey;
  std::vector<std::uint32_t> functionWindowOrder;
  std::vector<NameRow> nameWindowRows;
  std::deque<std::string> nameWindowText;
  // Loader metadata changes with the image, not with function discovery.
  bool metadataBuilt = false;
  std::vector<MetadataItem> metadataItems;
  std::vector<std::uint64_t> metadataBoundaries;
  std::set<std::uint64_t> dataBoundaries;
  std::vector<Reference> metadataReferences;
  using MetadataRole =
      std::pair<std::pair<std::uint64_t, std::uint64_t>, std::string>;
  std::vector<MetadataRole> metadataRoles;
  bool embeddedBuilt = false;
  std::vector<Reference> embeddedReferences;
  // Keys may include a printable-text alias for a control-prefixed target;
  // each value keeps the exact relocation target in "to".
  std::map<std::pair<std::uint64_t, std::uint64_t>, Json> embeddedDetails;
  /// The first function listed under each name, and how many functions are
  /// not chunks, as functions held them at generation (namedFunction and
  /// indexState read them; a listing holds tens of thousands of functions).
  /// Names change only in a build, which advances generation first, and in
  /// functionRenamed, which keeps them.
  std::unordered_map<std::string, const Function *> functionsByName;
  /// The names more than one function was listed under when functionsByName
  /// was read, and any a rename gave a second function since: a name outside
  /// it is one function's.
  std::unordered_set<std::string> sharedFunctionNames;
  std::uint64_t functionsByNameGeneration = 0;
  mutable std::size_t ownFunctionCount = 0;
  mutable std::uint64_t ownFunctionCountGeneration = 0;
  std::unordered_map<std::uint64_t, std::string> dataNames;
  std::unordered_map<std::uint64_t, ImportSlot> slots;
  std::vector<StringItem> strings;
  /// The address each name of the listing leads to; the first address to
  /// take a name keeps it.
  std::unordered_map<std::string, std::uint64_t> listingNames;
  /// The names functions would show but for another that holds them.
  std::unordered_set<std::string> blockedDisplayNames;
  /// Executable import veneers and the import each forwards to.
  std::map<std::uint64_t, std::string> stubImports;
  /// Where an import's name leads, as its symbol and as code calls it: its
  /// thunk where it has one, else its slot.  Kept apart from listingNames,
  /// whose names display names must not take.
  std::map<std::string, std::uint64_t, std::less<>> importTargets;
  /// The other names the image exports a function under.
  std::map<std::string, std::uint64_t, std::less<>> exportAliases;
  /// Engine function name -> display name, where they differ.
  std::unordered_map<std::string, std::string> aliases;
  std::unordered_map<std::uint64_t, std::string> pdbDisplayNames;
  std::unordered_set<std::uint64_t> pdbFunctionNames;
  Json functionRowsCache;
  std::uint64_t functionRowsGeneration = 0;
  std::vector<std::uint64_t> namedData;
  /// The size each named object's symbol gives, where it gives one.
  std::unordered_map<std::uint64_t, std::uint64_t> dataSizes;
  /// The width of every read and write of each address the code reads or
  /// writes, by address; 0 where those widths differ.  Built with the index,
  /// as the engine builds the widths that name data in the C.
  DataAccessWidths accessWidths;
  /// The automatic data items by start; none overlaps another item.
  std::map<std::uint64_t, AutoData> autoData;
  /// Where a run of unwritten bytes stops: named data and the automatic
  /// items' starts and ends, sorted.
  std::vector<std::uint64_t> dataBounds;
  /// The alignment padding names, by its start and end.
  std::map<std::pair<std::uint64_t, std::uint64_t>, std::uint64_t> alignCache;
  /// Where code in a gap ends and its padding starts, keyed by both bounds:
  /// newly indexed references can shorten a gap without changing its start.
  std::map<std::pair<std::uint64_t, std::uint64_t>, std::uint64_t>
      looseGapCache;

  std::unordered_map<std::uint64_t, DecodedFunction> decoded;
  std::list<std::uint64_t> decodedOrder;

  enum class IndexState { Idle, Building, Ready, Unavailable };
  IndexState indexState = IndexState::Idle;
  /// What the scan gathers until the index is Ready.
  std::vector<Reference> references;
  ReferenceIndex referenceIndex;
  VirtualReferences virtualReferences;
  /// This session's scan was read from what an earlier one kept.
  bool scanKept = false;
  /// Recovered bodies replace a linear scan's references in their own extent.
  /// Keep these across decode-cache eviction and an unfinished background scan.
  struct RecoveredReferences {
    std::vector<std::pair<std::uint64_t, std::uint64_t>> ranges;
    std::vector<Reference> rows;

    void mergeRanges() {
      std::sort(ranges.begin(), ranges.end());
      std::vector<std::pair<std::uint64_t, std::uint64_t>> merged;
      for (const auto &range : ranges)
        if (!merged.empty() && range.first <= merged.back().second)
          merged.back().second = std::max(merged.back().second, range.second);
        else
          merged.push_back(range);
      ranges = std::move(merged);
    }

    bool contains(std::uint64_t address) const {
      const auto next =
          std::upper_bound(ranges.begin(), ranges.end(), address,
                           [](std::uint64_t value, const auto &range) {
                             return value < range.first;
                           });
      return next != ranges.begin() && address < std::prev(next)->second;
    }
  };
  std::map<std::uint64_t, RecoveredReferences> recoveredReferences;
  /// Exact decoded bytes, separately from the envelope used for layout.
  /// Several functions can share code; ambiguous ownership stays unresolved.
  std::map<std::uint64_t, std::map<std::uint64_t, std::uint32_t>>
      recoveredInstructions;
  std::uint32_t maxRecoveredInstructionSize = 0;
  std::optional<std::uint64_t> indexCursor;
  std::size_t indexDone = 0, indexTotal = 0;
  std::string indexError;

  /// The jump tables whole-program analysis recovered, their slots and
  /// index tables in address order, where each slot and index table starts
  /// and ends, the switch of each table, load and dispatch, and the
  /// references the tables add to the index.
  std::vector<SwitchTable> switches;
  std::vector<SwitchSlot> switchSlots;
  std::vector<SwitchIndexRun> switchIndexRuns;
  std::vector<std::uint64_t> switchBoundaries;
  /// The switch whose cases reach each address, whose bounds check sends
  /// values its table does not cover to each address, and whose bounds check
  /// each compare is; and the image-relative table each load reads.
  std::unordered_map<std::uint64_t, std::size_t> switchCases, switchDefaults,
      switchGuards;
  std::unordered_map<std::uint64_t, OperandFacts::ImageRelative>
      switchLoadOperands;
  /// Each switch table read, by the load and the table it reads: switch
  /// recovery's, which a function body's own references do not supersede.
  std::set<std::pair<std::uint64_t, std::uint64_t>> switchReads;
  std::unordered_map<std::uint64_t, std::size_t> switchTables, switchLoads,
      switchJumps;
  std::vector<Reference> switchReferences;
  std::string switchError;

  int opcodeBytes = 0;

  explicit Impl(neverd_session_t s) : session(s) {
    disasmEx = engineSymbol<DisasmExFunction>("neverd_disasm_json_ex");
    functionDisasm =
        engineSymbol<FunctionDisasmFunction>("neverd_function_disasm_json");
    codeRefs = engineSymbol<CodeRefsFunction>("neverd_code_refs_json");
    embeddedObjects =
        engineSymbol<EmbeddedObjectsFunction>("neverd_embedded_objects_json");
    importSlots = engineSymbol<ImportSlotsFunction>("neverd_import_slots_json");
    unwindFrame = unwind_query::function();
    functionChunks =
        engineSymbol<FunctionChunksFunction>("neverd_function_chunks_json");
    pointerRefs = engineSymbol<PointerRefsFunction>("neverd_pointer_refs_json");
    candidatePointerRefs =
        engineSymbol<PointerRefsFunction>("neverd_candidate_pointer_refs_json");
    metadataQuery =
        engineSymbol<PointerRefsFunction>("neverd_metadata_items_json");
    metadataVisit =
        engineSymbol<MetadataVisitFunction>("neverd_visit_metadata_items");
    functionPresentation = engineSymbol<FunctionPresentationFunction>(
        "neverd_function_presentation_json");
    discoverFunctions = engineSymbol<DiscoverFunctionsFunction>(
        "neverd_session_discover_functions");
    discoverFunctionsStep = engineSymbol<DiscoverFunctionsFunction>(
        "neverd_session_discover_functions_step");
    pointerAtQuery = engineSymbol<PointerAtFunction>("neverd_pointer_at");
    stringsEx = engineSymbol<StringsExFunction>("neverd_strings_ex_json");
    stringsPage = engineSymbol<StringsPageFunction>("neverd_strings_page_json");
    itemsQuery = engineSymbol<ItemsFunction>("neverd_items_json");
    operandFormatsQuery =
        engineSymbol<ItemsFunction>("neverd_operand_formats_json");
    typeMember =
        engineSymbol<TypeMemberFunction>("neverd_local_type_member_json");
    if (typeMember)
      structNamer = [this](std::string_view type, std::int64_t offset,
                           unsigned bytes) {
        return structLanding(type, offset, bytes);
      };
    stringAtQuery = engineSymbol<StringAtFunction>("neverd_string_at");
    decodeText = engineSymbol<DecodeTextFunction>("neverd_decode_text_json");
    stringRefs = engineSymbol<StringRefsFunction>("neverd_string_refs_json");
    switchesQuery = engineSymbol<SwitchesFunction>("neverd_switches_json");
    demangle = engineSymbol<DemangleFunction>("neverd_demangle");
    if (const auto encodings = engineSymbol<StringEncodingsFunction>(
            "neverd_string_encodings_json"))
      if (const auto rows = takeJson(encodings()); rows.is_array())
        for (const auto &row : rows)
          stringEncodings[row.value("name", std::string())] = {
              row.value("spelling", std::string()),
              static_cast<unsigned>(std::max<std::uint64_t>(
                  1, jsonCount(row.value("unit", Json()))))};
    dataSymbols = engineSymbol<DataSymbolsFunction>("neverd_data_symbols_json");
    dataSymbolPage =
        engineSymbol<DataSymbolPageFunction>("neverd_data_symbols_page_json");
  }

  //===--------------------------------------------------------------------===//
  // Indexes
  //===--------------------------------------------------------------------===//

  /// Let the engine add the functions its detector finds without lifting.
  /// The next build sees the longer function list.  A failure leaves the list
  /// as the image states it; the engine reports why.
  void discover() {
    if (discovered)
      return;
    discovered = true;
    if (discoverFunctions && discoverFunctions(session) < 0) {
      discoveryFailed = true;
      indexState = IndexState::Unavailable;
      indexError = takeString(neverd_last_error(session));
    }
  }

  void build() {
    const int count = neverd_func_count(session);
    if (built && count == builtFunctionCount) {
      if (namesStale)
        rebuildNames(count);
      discoveryListingPending = false;
      return;
    }
    built = true;
    namesStale = false;
    functionNamesStale = false;
    builtFunctionCount = count;
    ++generation;
    const auto arch = takeString(neverd_session_arch_name(session));
    const auto format = takeString(neverd_session_format_name(session));
    processorImage = format == "Plugin";
    functionRecovery = processorImage || (arch != "evm" && arch != "sbf");
    dialect = processorImage ? OperandDialect::Generic : operandDialect(arch);
    const int bits = neverd_session_bitness(session);
    wide = bits != 32 && bits != 16;
    addressDigits = wide ? 16 : 8;
    pointerSize = wide ? 8 : 4;
    elf = format.find("ELF") != std::string::npos;
    macho = format.find("Mach") != std::string::npos;
    buildRegions();
    buildMetadata();
    const bool initialFunctions = initialCatalog && !discovered;
    buildFunctions(count);
    buildInventoryKey();
    buildNames(/*Rescan=*/true);
    buildDataBoundaries();
    decoded.clear();
    decodedOrder.clear();
    recoveredReferences.clear();
    recoveredInstructions.clear();
    maxRecoveredInstructionSize = 0;
    alignCache.clear();
    looseGapCache.clear();
    applyDisplayNames();
    // The deferred table demangles every name. Past the index budget the
    // functions operation pages listedFunctions instead, so the cache must
    // not build that table in the background.
    if (initialFunctions && cache.writable() &&
        cacheWholeTable(listedFunctions.size()))
      cache.defer("initial-functions-" + std::to_string(count),
                  [this, catalog = functions] {
                    const auto bytes = Json::to_cbor(functionTable(catalog));
                    return std::string(bytes.begin(), bytes.end());
                  });
    discoveryListingPending = false;
  }

  bool cacheWholeTable(std::size_t count) const {
    // Stepped discovery replaces the opening catalog. Building and copying
    // every demangled row for a single viewport can cost more than discovery.
    using namespace ::neverd::limits::worker;
    return count <= kEngineMaxFunctionRows &&
           (!allowSteppedDiscovery ||
            count <= kEngineExecuteImplFunctionsLimitSizeFieldMax);
  }

  void buildInventoryKey() {
    std::string inventory;
    for (const auto &function : functions) {
      for (const auto value :
           {function.entry, function.size, function.chunkOf.value_or(0)})
        for (unsigned byte = 0; byte < 8; ++byte)
          inventory.push_back(static_cast<char>(value >> (byte * 8)));
    }
    inventoryKey = BrowseCache::digest(inventory);
  }

  /// Read the names and the user's items again over what the last build
  /// scanned, by the build's own steps.  Decoding again sets the extents of
  /// functions without a size, as it did after the build.
  void rebuildNames(int count) {
    ++nameBuilds;
    namesStale = false;
    ++generation;
    if (functionNamesStale)
      ++functionNameGenerations;
    functionNamesStale = false;
    buildFunctions(count);
    buildInventoryKey();
    buildNames(/*Rescan=*/false);
    buildDataBoundaries();
    decoded.clear();
    decodedOrder.clear();
    recoveredReferences.clear();
    recoveredInstructions.clear();
    maxRecoveredInstructionSize = 0;
    alignCache.clear();
    looseGapCache.clear();
    applyDisplayNames();
  }

  //===--------------------------------------------------------------------===//
  // Display names
  //===--------------------------------------------------------------------===//

  /// Classic names for functions the engine leaves generic: import thunks
  /// after their import, the image entry point, and main as passed to the C
  /// runtime's start routine.  Engine, symbol and user names always win.
  void readPresentation(Function &function) {
    if (!functionPresentation)
      return;
    const auto value = takeJson(functionPresentation(session, function.entry));
    if (!value.is_object())
      return;
    function.thunk |= value.value("thunk", false);
    function.prototype = value.value("prototype", std::string());
    function.prototypeName = value.value("prototype_name", std::string());
  }

  void addMetadata(MetadataItem item) {
    for (const auto &field : item.fields) {
      metadataReferences.push_back(
          {field.target, item.address + field.offset, RefKind::Offset});
      metadataRoles.emplace_back(
          std::pair{item.address + field.offset, field.target}, field.role);
      metadataBoundaries.push_back(field.target);
    }
    metadataBoundaries.push_back(item.address);
    metadataBoundaries.push_back(item.address + item.size);
    metadataItems.push_back(std::move(item));
  }

  void buildMetadata() {
    if (metadataBuilt)
      return;
    metadataItems.clear();
    metadataBoundaries.clear();
    metadataReferences.clear();
    metadataRoles.clear();
    if (const auto saved = cache.read("metadata")) {
      try {
        const auto document = Json::from_cbor(*saved, true, false);
        if (document.is_array() && document.size() == 2 &&
            document.at(0).is_array() && document.at(1).is_binary()) {
          const auto &layouts = document.at(0);
          const auto &bytes = document.at(1).get_binary();
          std::vector<MetadataItem> templates;
          for (const auto &layout : layouts) {
            MetadataItem item;
            item.type = layout.at(0).get<std::string>();
            item.size = layout.at(1).get<std::uint64_t>();
            for (const auto &field : layout.at(2))
              item.fields.push_back({field.at(0).get<std::uint64_t>(),
                                     field.at(1).get<std::uint64_t>(), 0,
                                     field.at(2).get<std::string>(),
                                     field.at(3).get<std::string>()});
            templates.push_back(std::move(item));
          }
          std::size_t cursor = 0;
          const auto number = [&]() {
            if (bytes.size() - cursor < 8)
              throw Error("cache_invalid", "Truncated metadata cache row");
            std::uint64_t value = 0;
            for (unsigned i = 0; i < 8; ++i)
              value |= std::uint64_t(bytes[cursor++]) << (i * 8);
            return value;
          };
          while (cursor < bytes.size()) {
            const auto address = number();
            auto item = templates.at(number());
            item.address = address;
            for (auto &field : item.fields)
              field.target = number();
            addMetadata(std::move(item));
          }
          finishMetadata();
          return;
        }
        throw Error("cache_invalid", "Invalid metadata cache document");
      } catch (const std::exception &error) {
        cache.reject(error.what());
        metadataItems.clear();
        metadataBoundaries.clear();
        metadataReferences.clear();
        metadataRoles.clear();
      }
    }
    if (!metadataVisit && !metadataQuery)
      return;
    for (std::optional<std::uint64_t> cursor = 0; cursor;) {
      if (metadataVisit) {
        struct Context {
          Impl &listing;
          std::exception_ptr error;
        } context{*this, {}};
        const auto consume =
            [](void *opaque, const neverd_metadata_item_v1 *record) noexcept {
              auto &context = *static_cast<Context *>(opaque);
              try {
                MetadataItem item;
                item.address = record->address;
                item.size = record->size;
                item.type = record->type;
                item.fields.reserve(record->field_count);
                for (std::size_t i = 0; i < record->field_count; ++i) {
                  const auto &field = record->fields[i];
                  item.fields.push_back({field.offset, field.size, field.target,
                                         field.name, field.role});
                }
                context.listing.addMetadata(std::move(item));
                return 1;
              } catch (...) {
                context.error = std::current_exception();
                return 0;
              }
            };
        neverd_va_t next = 0;
        const auto count = metadataVisit(
            session, *cursor, ::neverd::limits::worker::kListingPointerPage,
            consume, &context, &next);
        if (context.error)
          std::rethrow_exception(context.error);
        if (count < 0)
          throw Error("engine_error", takeString(neverd_last_error(session)));
        cursor = next ? std::optional<std::uint64_t>(next) : std::nullopt;
        continue;
      }
      const auto page = takeJson(metadataQuery(
          session, *cursor, ::neverd::limits::worker::kListingPointerPage));
      if (!page.is_object())
        return;
      cursor.reset();
      for (const auto &row : page.at("items")) {
        MetadataItem item;
        item.address = jsonAddress(row.at("address"));
        item.size = row.at("size").get<std::uint64_t>();
        item.type = row.at("type").get<std::string>();
        for (const auto &field : row.at("fields")) {
          MetadataField value{field.at("offset").get<std::uint64_t>(),
                              field.at("size").get<std::uint64_t>(),
                              jsonAddress(field.at("target")),
                              field.at("name").get<std::string>(),
                              field.at("role").get<std::string>()};
          item.fields.push_back(std::move(value));
        }
        addMetadata(std::move(item));
      }
      if (!page.at("next_address").is_null())
        cursor = jsonAddress(page.at("next_address"));
    }
    finishMetadata();
    cache.defer("metadata", [this] {
      Json layouts = Json::array();
      std::map<std::string, std::uint64_t> known;
      std::vector<std::uint8_t> bytes;
      const auto number = [&](std::uint64_t value) {
        for (unsigned i = 0; i < 8; ++i)
          bytes.push_back(static_cast<std::uint8_t>(value >> (i * 8)));
      };
      for (const auto &item : metadataItems) {
        Json fields = Json::array();
        for (const auto &field : item.fields)
          fields.push_back({field.offset, field.size, field.name, field.role});
        Json layout = {item.type, item.size, std::move(fields)};
        const auto [found, added] =
            known.try_emplace(layout.dump(), layouts.size());
        if (added)
          layouts.push_back(std::move(layout));
        number(item.address);
        number(found->second);
        for (const auto &field : item.fields)
          number(field.target);
      }
      const auto encoded =
          Json::to_cbor(Json::array({layouts, Json::binary(bytes)}));
      return std::string(encoded.begin(), encoded.end());
    });
  }

  void finishMetadata() {
    const auto order = [](const auto &a, const auto &b) {
      return a.first < b.first;
    };
    if (!std::is_sorted(metadataRoles.begin(), metadataRoles.end(), order))
      std::stable_sort(metadataRoles.begin(), metadataRoles.end(), order);
    metadataRoles.erase(std::unique(metadataRoles.begin(), metadataRoles.end(),
                                    [](const auto &a, const auto &b) {
                                      return a.first == b.first;
                                    }),
                        metadataRoles.end());
    std::sort(metadataBoundaries.begin(), metadataBoundaries.end());
    metadataBoundaries.erase(
        std::unique(metadataBoundaries.begin(), metadataBoundaries.end()),
        metadataBoundaries.end());
    metadataBuilt = true;
  }

  const std::string *metadataRole(std::uint64_t from, std::uint64_t to) const {
    const auto key = std::pair{from, to};
    const auto found =
        std::lower_bound(metadataRoles.begin(), metadataRoles.end(), key,
                         [](const MetadataRole &role, const auto &key) {
                           return role.first < key;
                         });
    return found != metadataRoles.end() && found->first == key ? &found->second
                                                               : nullptr;
  }

  void buildEmbeddedReferences() {
    if (embeddedBuilt)
      return;
    embeddedReferences.clear();
    embeddedDetails.clear();
    if (embeddedObjects) {
      const char *raw = embeddedObjects(session);
      if (!raw)
        throw Error("engine_error", takeString(neverd_last_error(session)));
      for (const auto &object : takeJson(raw))
        for (auto detail : object.at("refs")) {
          if (!detail.at("from").is_string() || !detail.at("to").is_string())
            continue;
          const auto from = jsonAddress(detail.at("from"));
          const auto to = jsonAddress(detail.at("to"));
          detail["embedded_object"] = object.at("file_offset");
          detail["provenance"] = "embedded_elf_relocation";
          embeddedReferences.push_back({to, from, RefKind::EmbeddedOffset});
          // A real target takes precedence over a printable-prefix alias
          // installed by an earlier relocation at the same source.
          embeddedDetails.insert_or_assign(std::pair{from, to}, detail);
          if (const auto text = detail.value("string_address", Json());
              text.is_string() && jsonAddress(text) > to) {
            const auto start = jsonAddress(text);
            detail["text_prefix_target"] = detail.at("to");
            detail["description"] =
                detail.at("description").get<std::string>() +
                "; text starts at " + hexAddress(start);
            embeddedReferences.push_back(
                {start, from, RefKind::EmbeddedOffset});
            embeddedDetails.emplace(std::pair{from, start}, std::move(detail));
          }
        }
    }
    embeddedBuilt = true;
  }

  const MetadataItem *metadataAt(std::uint64_t address) const {
    const auto next =
        std::upper_bound(metadataItems.begin(), metadataItems.end(), address,
                         [](std::uint64_t at, const MetadataItem &item) {
                           return at < item.address;
                         });
    if (next == metadataItems.begin())
      return nullptr;
    const auto &item = *std::prev(next);
    return address - item.address < item.size ? &item : nullptr;
  }

  void buildDataBoundaries() {
    dataBoundaries.clear();
    for (const auto &[address, name] : dataNames)
      dataBoundaries.insert(address);
    for (const auto &[address, item] : userItems) {
      dataBoundaries.insert(address);
      dataBoundaries.insert(address + item.size);
    }
  }

  void clipGap(std::uint64_t address, std::uint64_t &start,
               std::uint64_t &end) const {
    const auto clip = [&](const auto &boundaries, auto next) {
      if (next != boundaries.end())
        end = std::min(end, *next);
      if (next != boundaries.begin())
        start = std::max(start, *std::prev(next));
    };
    clip(metadataBoundaries,
         std::upper_bound(metadataBoundaries.begin(), metadataBoundaries.end(),
                          address));
    clip(dataBoundaries, dataBoundaries.upper_bound(address));
    clip(switchBoundaries, std::upper_bound(switchBoundaries.begin(),
                                            switchBoundaries.end(), address));
    if (indexState == IndexState::Ready) {
      if (const auto next = referenceIndex.targetAfter(address))
        end = std::min(end, *next);
      if (const auto last = referenceIndex.targetAtOrBefore(address))
        start = std::max(start, *last);
    }
  }

  void repeatItem(Item &item, std::uint64_t start, std::uint64_t end,
                  std::uint64_t address) const {
    const auto chunk = ::neverd::limits::worker::kListingMaxRepeatBytes;
    const auto first = start + (address - start) / chunk * chunk;
    const auto size = std::min(chunk, end - first);
    std::vector<unsigned char> bytes(size);
    if (neverd_read_bytes(session, first, bytes.data(),
                          static_cast<int>(size)) != static_cast<int>(size))
      return;
    const auto value = bytes[address - first];
    std::size_t begin = address - first, finish = begin + 1;
    while (begin && bytes[begin - 1] == value)
      --begin;
    while (finish < bytes.size() && bytes[finish] == value)
      ++finish;
    if (finish - begin < ::neverd::limits::worker::kListingMinRepeatBytes)
      return;
    item.kind = ItemKind::Repeat;
    item.start = first + begin;
    item.size = finish - begin;
  }

  void applyDisplayNames() {
    blockedDisplayNames.clear();
    const auto rename = [&](Function &function, std::string name) {
      if (!parseDummyName(function.name))
        return false;
      if (listingNames.contains(name)) {
        blockedDisplayNames.insert(std::move(name));
        return false;
      }
      function.name = std::move(name);
      return true;
    };
    for (auto &function : functions)
      if (const auto name = pdbDisplayNames.find(function.entry);
          name != pdbDisplayNames.end() &&
          pdbFunctionNames.contains(function.entry) &&
          parseDummyName(function.name))
        rename(function, name->second);
    for (const auto &[stub, import] : stubImports)
      if (auto *function = functionAtEntry(stub))
        if (rename(*function, thunkName(import)))
          function->thunk = true;
    // Linker stubs the import table does not map (ELF .plt.got entries) jump
    // through an import's slot.
    for (std::size_t index = 0; index < functions.size(); ++index) {
      auto &function = functions[index];
      const int region = regionIndex(function.entry);
      if (function.thunk || region < 0 || !parseDummyName(function.name) ||
          !isStubRegion(regions[region].name))
        continue;
      if (const auto import = slotJumpTarget(static_cast<int>(index)))
        if (rename(function, thunkName(*import))) {
          function.thunk = true;
          importTargets.insert_or_assign(*import, function.entry);
        }
    }
    // Loader-run initialization and termination code.
    for (const auto &region : regions)
      if (auto *function = functionAtEntry(region.start))
        if (const auto name = sectionFunctionName(region.name); !name.empty())
          rename(*function, std::string(name));
    const auto entry = neverd_session_entry_addr(session);
    imageEntry = entry;
    runtimeEntries.clear();
    std::string entryName(EntryFunctionName);
    if (const auto rows = takeJson(neverd_entrypoints_json(session));
        rows.is_array())
      for (const auto &row : rows) {
        const auto type = row.value("type", std::string());
        if (type == "entry")
          entryName = row.value("suggested_name", entryName);
#define NEVERD_RUNTIME_ENTRY_TYPE(Type)                                        \
  if (type == Type)                                                            \
    runtimeEntries.insert(jsonAddress(row.value("addr", Json())));
#include "ListingVocabulary.def"
      }
    if (auto *function = functionAtEntry(entry)) {
      rename(*function, entryName);
      readPresentation(*function);
      if (function->thunk && entryName != EntryFunctionName &&
          functionPresentation) {
        const auto value = takeJson(functionPresentation(session, entry));
        if (value.is_object() && value.contains("thunk_target"))
          if (auto *target =
                  functionAtEntry(jsonAddress(value.at("thunk_target"))))
            rename(*target, function->name + "_0");
      }
    }
    aliases.clear();
    for (const auto &function : functions)
      if (function.name != function.engineName) {
        listingNames.emplace(function.name, function.entry);
        aliases.emplace(function.engineName, function.name);
      }
  }

  /// Record where the import \p row names leads, under its symbol and its C
  /// name; an earlier target stays.
  void noteImportTarget(const Json &row, std::uint64_t target) {
    for (const char *field : {"name", "c_name"})
      if (auto name = row.value(field, std::string()); !name.empty())
        importTargets.emplace(std::move(name), target);
  }

  /// The executable name of an import's veneer: ELF PLT entries take a
  /// leading underscore; Mach-O symbols already carry one; other thunks are
  /// jump stubs.
  std::string thunkName(const std::string &import) const {
    if (elf)
      return "_" + import;
    if (macho)
      return import;
    return "j_" + import;
  }

  static bool isStubRegion(std::string_view section) {
    static constexpr std::string_view Prefixes[] = {
#define NEVERD_STUB_SECTION_PREFIX(Prefix) Prefix,
#include "ListingVocabulary.def"
    };
    for (const auto prefix : Prefixes)
      if (section.starts_with(prefix))
        return true;
    return false;
  }

  static std::string_view sectionFunctionName(std::string_view section) {
    static constexpr std::pair<std::string_view, std::string_view> Names[] = {
#define NEVERD_SECTION_FUNCTION_NAME(Section, Name) {Section, Name},
#include "ListingVocabulary.def"
    };
    for (const auto &[name, function] : Names)
      if (section == name)
        return function;
    return {};
  }

  /// The import whose slot a stub's first real instruction jumps through.
  std::optional<std::string> slotJumpTarget(int index) {
    for (const auto &instruction : decode(index).instructions) {
      if (instruction.flow == Flow::None &&
          (instruction.mnemonic == "endbr64" ||
           instruction.mnemonic == "endbr32" || instruction.mnemonic == "nop"))
        continue;
      if (instruction.flow != Flow::IndirectJump &&
          instruction.flow != Flow::Jump)
        return std::nullopt;
      const auto import = calledImport(instruction);
      return import.empty() ? std::nullopt : std::optional<std::string>(import);
    }
    return std::nullopt;
  }

  const Function *functionNamed(std::string_view name) const {
    for (const auto &function : functions)
      if (function.name == name)
        return &function;
    return nullptr;
  }

  /// functionNamed() of a built listing, from an index of its names.  A
  /// build renames functions as it goes, so it asks functionNamed() itself.
  const Function *namedFunction(const std::string &name) {
    if (functionsByNameGeneration != generation) {
      functionsByName.clear();
      sharedFunctionNames.clear();
      functionsByName.reserve(functions.size());
      for (const auto &function : functions)
        if (!functionsByName.try_emplace(function.name, &function).second)
          sharedFunctionNames.insert(function.name);
      functionsByNameGeneration = generation;
    }
    const auto found = functionsByName.find(name);
    return found == functionsByName.end() ? nullptr : found->second;
  }

  std::size_t ownFunctions() const {
    if (ownFunctionCountGeneration != generation) {
      ownFunctionCount = static_cast<std::size_t>(std::count_if(
          functions.begin(), functions.end(),
          [](const auto &function) { return !function.chunkOf; }));
      ownFunctionCountGeneration = generation;
    }
    return ownFunctionCount;
  }

  /// The import an instruction transfers to: a direct call to a veneer or an
  /// indirect call through an import slot.
  std::string calledImport(const Instruction &instruction) const {
    if (instruction.target) {
      if (auto it = stubImports.find(*instruction.target);
          it != stubImports.end())
        return it->second;
      if (auto it = slots.find(*instruction.target); it != slots.end())
        return it->second.name;
    }
    for (const auto &[address, kind] : instruction.refs)
      if (kind == RefKind::Read)
        if (auto it = slots.find(address); it != slots.end())
          return it->second.name;
    return {};
  }

  void buildRegions() {
    regions.clear();
    struct Range {
      std::uint64_t start = 0, end = 0, initializedEnd = 0, alignment = 1;
      std::string name, flags;
      std::optional<std::uint64_t> fileOffset;
    };
    std::vector<Range> sections, segments;
    if (const auto rows = takeJson(neverd_sections_json(session));
        rows.is_array())
      for (const auto &row : rows) {
        const auto start = jsonAddress(row.value("va", Json()));
        const auto size = jsonCount(row.value("size", Json()));
        if (!start || !size ||
            size > std::numeric_limits<std::uint64_t>::max() - start)
          continue;
        const auto fileSize = jsonCount(row.value("file_sz", Json()));
        const auto initializedSize =
            jsonCount(row.value("materialized_sz", Json(fileSize)));
        Range range{start,
                    start + size,
                    start + std::min(size, initializedSize),
                    std::max<std::uint64_t>(
                        1, jsonCount(row.value("alignment", Json()))),
                    row.value("name", std::string()),
                    row.value("flags", std::string()),
                    std::nullopt};
        if (fileSize && row.contains("file_off"))
          range.fileOffset = jsonCount(row["file_off"]);
        sections.push_back(std::move(range));
      }
    if (const auto rows = takeJson(neverd_segments_json(session));
        rows.is_array())
      for (const auto &row : rows) {
        const auto start = jsonAddress(row.value("va", Json()));
        const auto size = jsonCount(row.value("size", Json()));
        if (!size || size > std::numeric_limits<std::uint64_t>::max() - start)
          continue;
        segments.push_back({start, start + size, start + size, 1,
                            row.value("name", std::string()),
                            row.value("flags", std::string())});
      }
    const auto byStart = [](const Range &a, const Range &b) {
      return a.start < b.start;
    };
    std::sort(sections.begin(), sections.end(), byStart);
    std::sort(segments.begin(), segments.end(), byStart);
    std::vector<Range> pieces;
    // Sections name the mapped pieces; an uncovered remainder of a segment
    // keeps the loader-level name.
    for (const auto &segment : segments) {
      std::uint64_t cursor = segment.start;
      const std::string remainder = elf ? std::string("LOAD") : segment.name;
      const std::uint64_t remainderAlignment = elf ? LoadSegmentAlignment : 1;
      for (const auto &section : sections) {
        if (section.end <= cursor || section.start >= segment.end)
          continue;
        const auto start = std::max(section.start, cursor);
        const auto end = std::min(section.end, segment.end);
        if (start > cursor)
          pieces.push_back({cursor, start, start, remainderAlignment, remainder,
                            segment.flags});
        Range piece = section;
        if (piece.fileOffset)
          *piece.fileOffset += start - section.start;
        piece.start = start;
        piece.end = end;
        piece.initializedEnd = std::clamp(section.initializedEnd, start, end);
        if (piece.flags.empty())
          piece.flags = segment.flags;
        pieces.push_back(std::move(piece));
        cursor = end;
      }
      if (cursor < segment.end)
        pieces.push_back({cursor, segment.end, segment.end, remainderAlignment,
                          remainder, segment.flags});
    }
    if (segments.empty())
      pieces = sections;
    std::sort(pieces.begin(), pieces.end(), byStart);
    std::uint64_t linear = 0;
    for (const auto &piece : pieces) {
      if (!regions.empty() && piece.start < regions.back().end)
        continue; // Overlapping loader ranges: the first claim wins.
      Region region;
      region.start = piece.start;
      region.end = piece.end;
      region.initializedEnd = piece.initializedEnd;
      region.name = piece.name.empty() ? std::string("seg") : piece.name;
      region.read = piece.flags.find('R') != std::string::npos;
      region.write = piece.flags.find('W') != std::string::npos;
      region.exec = piece.flags.find('X') != std::string::npos;
      region.alignment = piece.alignment;
      region.fileOffset = piece.fileOffset;
      region.linear = linear;
      linear += region.end - region.start;
      regions.push_back(std::move(region));
    }
  }

  void buildFunctions(int count) {
    functions.clear();
    functions.reserve(std::max(count, 0));
    const bool cachedCatalog = initialCatalog && !discovered;
    initialCatalog = false;
    const auto key = "catalog-" + std::to_string(count);
    const auto saved = cachedCatalog ? cache.read(key) : std::nullopt;
    Json catalog = saved ? Json::from_cbor(*saved, true, false) : Json();
    bool restored = false;
    if (saved) {
      try {
        if (!catalog.is_array() ||
            catalog.size() != static_cast<std::size_t>(count))
          throw Error("cache_invalid", "Invalid function catalog cache");
        for (const auto &row : catalog) {
          Function function;
          function.entry = row.at(0).get<std::uint64_t>();
          function.size = row.at(1).get<std::uint64_t>();
          function.engineName = function.name = row.at(2).get<std::string>();
          functions.push_back(std::move(function));
        }
        restored = true;
      } catch (const std::exception &error) {
        cache.reject(error.what());
        functions.clear();
      }
    }
    if (!restored) {
      for (int index = 0; index < count; ++index) {
        Function function;
        function.entry = neverd_func_entry(session, index);
        function.size = static_cast<std::uint64_t>(
            std::max(0, neverd_func_size(session, index)));
        function.name = takeString(neverd_func_name(session, index));
        function.engineName = function.name;
        functions.push_back(std::move(function));
      }
    }
    if (cachedCatalog && !restored && cache.writable() &&
        static_cast<std::size_t>(std::max(count, 0)) <=
            ::neverd::limits::worker::kEngineMaxFunctionRows)
      cache.defer(key, [catalog = functions] {
        Json rows = Json::array();
        for (const auto &function : catalog)
          rows.push_back({function.entry, function.size, function.engineName});
        const auto bytes = Json::to_cbor(rows);
        return std::string(bytes.begin(), bytes.end());
      });
    std::stable_sort(
        functions.begin(), functions.end(),
        [](const Function &a, const Function &b) { return a.entry < b.entry; });
    functions.erase(std::unique(functions.begin(), functions.end(),
                                [](const Function &a, const Function &b) {
                                  return a.entry == b.entry;
                                }),
                    functions.end());
    addChunks();
    for (std::size_t i = 0; i < functions.size(); ++i) {
      auto &function = functions[i];
      const int region = regionIndex(function.entry);
      std::uint64_t bound =
          region >= 0 ? regions[region].end : function.entry + 1;
      if (i + 1 < functions.size())
        bound = std::min(bound, functions[i + 1].entry);
      function.end = function.size
                         ? std::min(bound, function.entry + function.size)
                         : bound;
      if (function.end <= function.entry)
        function.end = function.entry + 1;
    }
    // Only admitted identities classify library code. A byte candidate must
    // not hide an application routine as a library function in the workbench.
    if (const auto matches = takeJson(neverd_sig_matches_json(session));
        matches.is_array())
      for (const auto &match : matches) {
        const auto autoName = match.find("auto_name");
        if (autoName == match.end() || !autoName->is_string() ||
            autoName->get_ref<const std::string &>().empty())
          continue;
        if (auto *function =
                functionAtEntry(jsonAddress(match.value("addr", Json()))))
          function->library = true;
      }
    // A chunk is code of the kind its function is.
    for (auto &function : functions)
      if (function.chunkOf)
        if (const auto *owner = functionAtEntry(*function.chunkOf)) {
          function.library = owner->library;
          function.thunk = owner->thunk;
        }
    listedFunctions.clear();
    listedFunctions.reserve(functions.size());
    for (std::uint32_t index = 0; index < functions.size(); ++index)
      if (!functions[index].chunkOf)
        listedFunctions.push_back(index);
  }

  Json functionRow(const Function &function) {
    Json row = {{"name", function.name},
                {"address", hexAddress(function.entry)},
                {"size", function.end - function.entry},
                {"library", function.library},
                {"thunk", function.thunk},
                {"exported", function.exported}};
    if (function.engineName != function.name)
      row["engine_name"] = function.engineName;
    if (const auto &readable = demangledName(function.name); !readable.empty())
      row["demangled_name"] = readable;
    return row;
  }

  Json functionTable(const std::vector<Function> &catalog) {
    Json rows = Json::array();
    for (const auto &function : catalog)
      if (!function.chunkOf)
        rows.push_back(functionRow(function));
    return rows;
  }

  /// List the parts of functions that lie apart from their bodies, as the
  /// engine reports them, among the functions.  A part that overlaps a
  /// function, or whose function is not listed, stays out.
  void addChunks() {
    if (!functionChunks)
      return;
    const auto rows = takeJson(functionChunks(session));
    if (!rows.is_array())
      return;
    std::vector<Function> chunks;
    for (const auto &row : rows) {
      Function chunk;
      chunk.entry = jsonAddress(row.value("begin", Json()));
      const auto end = jsonAddress(row.value("end", Json()));
      const auto owner = jsonAddress(row.value("function", Json()));
      if (end <= chunk.entry || !functionAtEntry(owner))
        continue;
      // The first function at or after the chunk's start must begin past
      // it, and the one before it must end before it.
      auto next =
          std::lower_bound(functions.begin(), functions.end(), chunk.entry,
                           [](const Function &f, std::uint64_t value) {
                             return f.entry < value;
                           });
      if (next != functions.end() && next->entry < end)
        continue;
      if (next != functions.begin()) {
        const auto &previous = *std::prev(next);
        if (previous.size && previous.entry + previous.size > chunk.entry)
          continue;
      }
      chunk.size = end - chunk.entry;
      chunk.chunkOf = owner;
      chunks.push_back(std::move(chunk));
    }
    if (chunks.empty())
      return;
    functions.insert(functions.end(), std::make_move_iterator(chunks.begin()),
                     std::make_move_iterator(chunks.end()));
    std::stable_sort(
        functions.begin(), functions.end(),
        [](const Function &a, const Function &b) { return a.entry < b.entry; });
  }

  /// The function \p f is, or the one a chunk belongs to.
  const Function &ownerOf(int f) const {
    const Function &function = functions[f];
    if (function.chunkOf) {
      const auto it = std::lower_bound(
          functions.begin(), functions.end(), *function.chunkOf,
          [](const Function &f, std::uint64_t value) {
            return f.entry < value;
          });
      if (it != functions.end() && it->entry == *function.chunkOf)
        return *it;
    }
    return function;
  }

  void buildNames(bool Rescan) {
    dataNames.clear();
    slots.clear();
    stubImports.clear();
    importTargets.clear();
    exportAliases.clear();
    strings.clear();
    listingNames.clear();
    namedData.clear();
    dataSizes.clear();
    // Only names of data matter here; functions are listed already.
    const auto consumeDataSymbol = [&](const Json &row) {
      const auto address = jsonAddress(row.value("addr", Json()));
      auto name = row.value("name", std::string());
      if (!address || name.empty() || functionAtEntry(address))
        return;
      // The largest symbol at an address sizes its object.
      if (const auto size = jsonCount(row.value("size", Json())))
        dataSizes[address] = std::max(dataSizes[address], size);
      // A name that spells a string literal (MSVC's `??_C@`) gives way
      // to the string's own, as IDA names it.
      if (!row.value("literal", false))
        dataNames.emplace(address, std::move(name));
    };
    // Page the data symbols. One neverd_data_symbols_json result for an
    // image with millions of symbols exceeds the 32 MiB adapter, and the
    // listing then cannot be built at all.
    if (dataSymbolPage) {
      std::uint64_t cursor = 0;
      for (;;) {
        const auto page = takeJson(dataSymbolPage(
            session, cursor,
            ::neverd::limits::worker::kListingDataSymbolPageRows));
        if (!page.is_object())
          break;
        if (const auto rows = page.find("symbols"); rows != page.end())
          for (const auto &row : *rows)
            consumeDataSymbol(row);
        const auto next = page.value("next", Json());
        if (!next.is_number_integer() && !next.is_number_unsigned())
          break;
        const auto advanced = jsonCount(next);
        if (advanced <= cursor)
          throw Error("engine_error", "Data symbol page did not advance");
        cursor = advanced;
      }
    } else if (const auto rows =
                   takeJson(dataSymbols ? dataSymbols(session)
                                        : neverd_symbols_json(session));
               rows.is_array()) {
      for (const auto &row : rows)
        consumeDataSymbol(row);
    }
    for (const auto &[address, name] : pdbDisplayNames)
      if (!pdbFunctionNames.contains(address) && !functionAtEntry(address) &&
          regionIndex(address) >= 0 && !dataNames.contains(address))
        dataNames.emplace(address, name);
    if (Rescan) {
      importRows = takeJson(neverd_imports_json(session));
      importSlotRows = importSlots ? takeJson(importSlots(session)) : Json();
      exportRows = takeJson(neverd_exports_json(session));
    }
    if (const auto &rows = importRows; rows.is_array())
      for (const auto &row : rows) {
        const auto address = jsonAddress(row.value("iat_addr", Json()));
        auto name = row.value("name", std::string());
        if (!address || name.empty())
          continue;
        // Stubs come sorted; the first is the import's thunk.
        std::uint64_t thunk = 0;
        for (const auto &stub : row.value("stubs", Json::array()))
          if (const auto at = jsonAddress(stub)) {
            stubImports.emplace(at, name);
            if (!thunk)
              thunk = at;
          }
        noteImportTarget(row, thunk ? thunk : address);
        ImportSlot slot{name, row.value("module", std::string()),
                        elf ? name + std::string(ImportSlotSuffix) : name};
        listingNames.emplace(slot.label, address);
        slots.emplace(address, std::move(slot));
      }
    // Every exact import slot, including data-relocated GOT entries that the
    // import table does not list (ELF GLOB_DAT such as __libc_start_main).
    if (const auto &rows = importSlotRows; rows.is_array())
      for (const auto &row : rows) {
        const auto address = jsonAddress(row.value("addr", Json()));
        auto name = row.value("name", std::string());
        if (!address || name.empty() || slots.contains(address) ||
            functionAtEntry(address))
          continue;
        noteImportTarget(row, address);
        ImportSlot slot{name, std::string(),
                        elf ? name + std::string(ImportSlotSuffix) : name};
        listingNames.emplace(slot.label, address);
        slots.emplace(address, std::move(slot));
      }
    if (const auto &rows = exportRows; rows.is_array())
      for (const auto &row : rows) {
        const auto address = jsonAddress(row.value("addr", Json()));
        if (!address)
          continue;
        auto name = row.value("name", std::string());
        if (auto *function = functionAtEntry(address)) {
          function->exported = true;
          // Each name the image exports a function under finds it, as a
          // linker that folds identical functions exports several for one.
          if (!name.empty() && name != function->name)
            exportAliases.emplace(std::move(name), address);
        } else if (!name.empty()) {
          dataNames.emplace(address, std::move(name));
        }
      }
    const auto addString = [&](const Json &row) {
      StringItem item;
      item.address = jsonAddress(row.value("addr", Json()));
      item.length = jsonCount(row.value("length", Json()));
      item.value = row.value("value", std::string());
      item.encoding = row.value("encoding", std::string());
      if (auto it = stringEncodings.find(item.encoding);
          it != stringEncodings.end())
        item.unit = it->second.unit;
      if (item.address && item.length)
        strings.push_back(std::move(item));
    };
    const char *options =
        stringOptions.empty() ? nullptr : stringOptions.c_str();
    if (!Rescan) {
      strings = scannedStrings;
    } else if (stringsPage) {
      // Page by page, so no result outgrows the adapter however many
      // strings a large image holds.
      for (std::optional<std::uint64_t> cursor = 0; cursor;) {
        const auto page = takeJson(
            stringsPage(session, options, *cursor,
                        ::neverd::limits::worker::kListingStringPageRows));
        cursor.reset();
        if (!page.is_object())
          break;
        if (const auto rows = page.find("strings"); rows != page.end())
          for (const auto &row : *rows)
            addString(row);
        if (const auto next = page.value("next_addr", Json()); next.is_string())
          cursor = jsonAddress(next);
      }
    } else if (const auto rows = takeJson(
                   stringsEx ? stringsEx(session, options)
                             : neverd_strings_json(
                                   session, ::neverd::limits::worker::
                                                kListingStringScanMinimum));
               rows.is_array()) {
      strings.reserve(rows.size());
      for (const auto &row : rows)
        addString(row);
    }
    if (Rescan) {
      scannedStrings = strings;
      indexScannedStrings();
    }
    loadUserItems();
    loadNumberFormats();
    std::sort(strings.begin(), strings.end(),
              [](const StringItem &a, const StringItem &b) {
                return a.address < b.address;
              });
    std::unordered_map<std::string, unsigned> used;
    used.reserve(strings.size());
    listingNames.reserve(listingNames.size() + strings.size() +
                         dataNames.size() + functions.size());
    for (auto &item : strings) {
      if (auto it = dataNames.find(item.address); it != dataNames.end()) {
        item.name = it->second;
        continue;
      }
      const auto base = stringName(item);
      auto &count = used[base];
      item.name = count ? base + "_" + std::to_string(count - 1) : base;
      ++count;
      listingNames.emplace(item.name, item.address);
    }
    for (const auto &[address, name] : dataNames) {
      listingNames.emplace(name, address);
      namedData.push_back(address);
    }
    for (const auto &[address, table] : switchTables)
      listingNames.emplace(switchTableName(table), address);
    for (const auto &entry : slots)
      namedData.push_back(entry.first);
    std::sort(namedData.begin(), namedData.end());
    layoutAutoData();
  }

  /// Whether an item other than an automatic one covers a byte of
  /// [start, end): a switch slot, an import slot, a relocated pointer or a
  /// string, as autoItemAt finds them.
  bool coveredByItem(std::uint64_t start, std::uint64_t end) const {
    for (std::uint64_t at = start > pointerSize ? start - pointerSize + 1 : 0;
         at < end; ++at)
      if (slots.contains(at) || (at >= start && switchSlotAt(at)))
        return true;
    // A pointer is a slot wide, so one covering a byte covers an end.
    if (pointerAt(start) || pointerAt(end - 1) || stringAt(start))
      return true;
    const auto string =
        std::lower_bound(strings.begin(), strings.end(), start,
                         [](const StringItem &s, std::uint64_t value) {
                           return s.address < value;
                         });
    return string != strings.end() && string->address < end;
  }

  /// The widths of the code's reads and writes, from the index.
  void noteAccessWidths() {
    accessWidths.clear();
    referenceIndex.forEach([&](const Reference &reference) {
      if (reference.kind == RefKind::Read || reference.kind == RefKind::Write)
        accessWidths.add(reference.to, reference.width);
    });
  }

  /// The width of every access to \p address, 0 where they differ, or none
  /// when the code reads and writes no data there.
  std::optional<unsigned> accessWidthAt(std::uint64_t address) const {
    return accessWidths.at(address);
  }

  /// Lays out the automatic data items. A named object is as large as its
  /// symbol says, and data the code reads or writes as wide as those
  /// accesses. Written data holds only a value a directive spells, since an
  /// array's bytes show one by one; no item crosses another item or another
  /// name.
  void layoutAutoData() {
    autoData.clear();
    const auto fits = [&](std::uint64_t start, std::uint64_t size) {
      const int r = regionIndex(start);
      if (r < 0 || regions[r].exec || !size)
        return false;
      const Region &region = regions[r];
      const bool unwritten = start >= region.initializedEnd;
      if (!unwritten && dataDirective(static_cast<unsigned>(size)).empty())
        return false;
      const std::uint64_t end = start + size;
      if (end < start || end > (unwritten ? region.end : region.initializedEnd))
        return false;
      const auto named =
          std::upper_bound(namedData.begin(), namedData.end(), start);
      if (named != namedData.end() && *named < end)
        return false;
      const auto next = autoData.lower_bound(start);
      if (next != autoData.end() && next->first < end)
        return false;
      if (next != autoData.begin() &&
          std::prev(next)->first + std::prev(next)->second.size > start)
        return false;
      return unwritten || !coveredByItem(start, end);
    };
    std::vector<std::pair<std::uint64_t, std::uint64_t>> sized(
        dataSizes.begin(), dataSizes.end());
    std::sort(sized.begin(), sized.end());
    for (const auto &[address, size] : sized)
      if (fits(address, size))
        autoData.emplace(address, AutoData{size});
    for (const auto &[address, width] : accessWidths) {
      // Accesses of different widths take the widest.
      unsigned widest = width;
      if (!widest)
        for (auto [b, e] = referencesTo(address); b != e; ++b)
          if (b->kind == RefKind::Read || b->kind == RefKind::Write)
            widest = std::max<unsigned>(widest, b->width);
      if (!autoData.contains(address) && fits(address, widest))
        autoData.emplace(address, AutoData{widest});
    }
    dataBounds = namedData;
    for (const auto &[start, data] : autoData) {
      dataBounds.push_back(start);
      dataBounds.push_back(start + data.size);
    }
    std::sort(dataBounds.begin(), dataBounds.end());
    dataBounds.erase(std::unique(dataBounds.begin(), dataBounds.end()),
                     dataBounds.end());
  }

  /// The automatic data item covering \p address.
  const std::pair<const std::uint64_t, AutoData> *
  autoDataAt(std::uint64_t address) const {
    auto it = autoData.upper_bound(address);
    if (it == autoData.begin())
      return nullptr;
    --it;
    return address < it->first + it->second.size ? &*it : nullptr;
  }

  /// Where a structure offset lands in a local type, as the engine says: a
  /// member that holds the byte, or the record that holds padding there.
  std::optional<StructLanding>
  structLanding(std::string_view type, std::int64_t offset, unsigned bytes) {
    const auto key = std::make_tuple(std::string(type), offset, bytes);
    if (const auto known = landings.find(key); known != landings.end())
      return known->second;
    std::optional<StructLanding> landing;
    const auto answer = takeJson(
        typeMember(session, std::get<0>(key).c_str(), offset, bytes, nullptr));
    const auto fit =
        answer.is_object() ? answer.value("fit", std::string()) : std::string();
    const auto path = answer.is_object() ? answer.value("path", std::string())
                                         : std::string();
    // Bytes no member holds are named by the record that holds them, and
    // the type's own padding by nothing.
    if (!fit.empty() && fit != "outside" && (fit != "padding" || !path.empty()))
      landing = StructLanding{path, static_cast<std::int64_t>(jsonCount(
                                        answer.value("memberOffset", Json())))};
    landings.emplace(key, landing);
    return landing;
  }

  /// Read how the user shows instruction operands' numbers.
  void loadNumberFormats() {
    numberFormats.clear();
    enumValues.clear();
    landings.clear();
    if (!operandFormatsQuery)
      return;
    const auto rows = takeJson(operandFormatsQuery(session));
    if (!rows.is_array())
      return;
    for (const auto &row : rows) {
      auto &formats = numberFormats[jsonAddress(row.value("addr", Json()))];
      for (const auto &entry : row.value("operands", Json::array())) {
        const auto index = jsonCount(entry.value("operand", Json()));
        const auto base = parseNumberBase(entry.value("base", std::string()));
        if (!base || index > 7)
          continue;
        if (formats.size() <= index)
          formats.resize(index + 1);
        formats[index] = {*base, entry.value("negate", false),
                          entry.value("invert", false),
                          entry.value("type", std::string()),
                          entry.value("base", std::string()) == "enum"
                              ? (entry.value("flags", false) ? 1 : 0)
                              : entry.value("delta", std::int64_t(0))};
      }
    }
  }

  /// Read the user's data items. Their strings join the scan's, and replace
  /// what the scan read in their bytes.
  void readUserItems() {
    readUserItems(itemsQuery ? takeJson(itemsQuery(session)) : Json());
  }
  /// The user's items as \p rows hold them: the engine's, or the table a
  /// history committed of them.
  void readUserItems(const Json &rows) {
    userItems.clear();
    dataElementTypes.clear();
    userInstructions.clear();
    if (!itemsQuery)
      return;
    if (rows.is_array())
      for (const auto &row : rows) {
        const auto address = jsonAddress(row.value("addr", Json()));
        UserItem item;
        item.size = jsonCount(row.value("size", Json()));
        item.kind = row.value("kind", std::string());
        item.encoding = row.value("encoding", std::string());
        item.type = row.value("type", std::string());
        item.elementSize = row.value("element_size", std::uint64_t(0));
        item.count = row.value("count", std::uint64_t(0));
        item.alignment = row.value("alignment", std::uint64_t(0));
        if (address && item.size)
          userItems.emplace(address, std::move(item));
      }
  }
  void loadUserItems() {
    readUserItems();
    if (!itemsQuery)
      return;
    std::erase_if(strings, [&](const StringItem &string) {
      return userItemOverlapping(string.address, string.length + string.unit);
    });
    for (const auto &[address, item] : userItems) {
      if (item.kind != StringItemKind)
        continue;
      StringItem string;
      string.address = address;
      string.encoding = item.encoding;
      if (auto it = stringEncodings.find(item.encoding);
          it != stringEncodings.end())
        string.unit = it->second.unit;
      if (item.size <= string.unit)
        continue;
      string.length = item.size - string.unit;
      string.value = userStringText(address, string.length, item.encoding);
      strings.push_back(std::move(string));
    }
  }
  /// \p length bytes from \p address read in \p encoding: a byte that reads as
  /// nothing shows as its escape.
  /// The text of the user's string of \p length bytes at \p address: as the
  /// scan reads a string, so it shows the same way, else decoded.
  std::string userStringText(std::uint64_t address, std::uint64_t length,
                             const std::string &encoding) {
    if (stringAtQuery) {
      const Json options{{"encodings", Json::array({encoding})}};
      if (const auto row =
              takeJson(stringAtQuery(session, address, options.dump().c_str()));
          row.is_object() && jsonCount(row.value("length", Json())) == length)
        return row.value("value", std::string());
    }
    return decodedText(address, length, encoding);
  }

  std::string decodedText(std::uint64_t address, std::uint64_t length,
                          const std::string &encoding) {
    std::vector<unsigned char> bytes(
        std::min(length, ::neverd::limits::worker::kListingMaxDecoded));
    const int read = neverd_read_bytes(session, address, bytes.data(),
                                       static_cast<int>(bytes.size()));
    bytes.resize(read > 0 ? static_cast<std::size_t>(read) : 0);
    std::string text;
    const auto cells =
        decodeText
            ? takeJson(decodeText(bytes.data(), static_cast<int>(bytes.size()),
                                  encoding.c_str()))
            : Json();
    const auto decoded =
        cells.is_object() ? cells.value("cells", Json()) : Json();
    std::size_t unit = 1;
    if (auto it = stringEncodings.find(encoding); it != stringEncodings.end())
      unit = std::max<std::size_t>(1, it->second.unit);
    const bool bigEndian = encoding.find("BE") != std::string::npos;
    for (std::size_t i = 0; i < bytes.size(); ++i) {
      if (decoded.is_array() && i < decoded.size()) {
        if (decoded[i].is_string()) {
          text += decoded[i].get<std::string>();
          continue;
        }
      }
      // A control the scan keeps as itself, which shows as a number.
      if (i % unit == 0 && i + unit <= bytes.size()) {
        std::uint32_t code = 0;
        for (std::size_t b = 0; b < unit; ++b)
          code |= static_cast<std::uint32_t>(
                      bytes[i + (bigEndian ? unit - 1 - b : b)])
                  << (8 * b);
        if (code < 0x80) {
          text += static_cast<char>(code);
          i += unit - 1;
          continue;
        }
      }
      static constexpr char Hex[] = "0123456789ABCDEF";
      text += "\\x";
      text += Hex[bytes[i] >> 4];
      text += Hex[bytes[i] & 15];
    }
    return text;
  }
  /// The user item that shares a byte with [\p start, \p start + \p size).
  const std::pair<const std::uint64_t, UserItem> *
  userItemOverlapping(std::uint64_t start, std::uint64_t size) const {
    auto it = userItems.upper_bound(start);
    if (it != userItems.begin())
      if (const auto before = std::prev(it);
          before->first + before->second.size > start)
        return &*before;
    if (it != userItems.end() && it->first < start + size)
      return &*it;
    return nullptr;
  }

  /// Automatic string label: `a` followed by the capitalized words.
  /// The classic automatic name of a string: `a` and its words, each
  /// capitalized, up to StringNameLength characters; `asc_` and the address
  /// when it has no letters or digits.
  static std::string stringName(const StringItem &item) {
    std::string name = "a";
    bool wordStart = true;
    for (unsigned char c : item.value) {
      if (name.size() >=
          ::neverd::limits::worker_config::kListingStringNameLength)
        break;
      if (c < 0x80 && std::isalnum(c)) {
        name += wordStart ? static_cast<char>(std::toupper(c))
                          : static_cast<char>(std::tolower(c));
        wordStart = false;
      } else {
        wordStart = true;
      }
    }
    return name.size() == 1 ? "asc_" + upperHex(item.address) : name;
  }

  //===--------------------------------------------------------------------===//
  // Lookup
  //===--------------------------------------------------------------------===//

  int regionIndex(std::uint64_t address) const {
    auto it = std::upper_bound(
        regions.begin(), regions.end(), address,
        [](std::uint64_t value, const Region &r) { return value < r.start; });
    if (it == regions.begin())
      return -1;
    --it;
    return address < it->end ? static_cast<int>(it - regions.begin()) : -1;
  }
  /// The function that begins at \p address; a chunk begins none.
  Function *functionAtEntry(std::uint64_t address) {
    auto it = std::lower_bound(
        functions.begin(), functions.end(), address,
        [](const Function &f, std::uint64_t value) { return f.entry < value; });
    return it != functions.end() && it->entry == address && !it->chunkOf
               ? &*it
               : nullptr;
  }
  /// \p declared is the entry of the function whose extent contains the
  /// address. Among several recovered owners it wins only when it is one of
  /// them: code another entry jumps into stays in the body that reaches it
  /// from its own entry. Other owners of the same start remain ambiguous.
  std::optional<int>
  recoveredFunctionIndex(std::uint64_t address,
                         std::optional<std::uint64_t> declared = {}) const {
    std::optional<std::uint64_t> owner;
    bool ambiguous = false, declaredOwns = false;
    auto at = recoveredInstructions.upper_bound(address);
    const bool exact = recoveredInstructions.contains(address);
    while (at != recoveredInstructions.begin()) {
      --at;
      // A proven start wins over the operand bytes of a different decode
      // stream.
      if (exact && at->first != address)
        break;
      if (address - at->first >= maxRecoveredInstructionSize)
        break;
      for (const auto &[entry, size] : at->second) {
        if (address - at->first >= size)
          continue;
        declaredOwns |= declared == entry;
        ambiguous |= owner && *owner != entry;
        owner = entry;
      }
    }
    if (ambiguous) {
      if (!declaredOwns)
        return -1;
      owner = declared;
    }
    if (!owner)
      return std::nullopt;
    const auto it = std::lower_bound(
        functions.begin(), functions.end(), *owner,
        [](const Function &f, std::uint64_t value) { return f.entry < value; });
    return it != functions.end() && it->entry == *owner
               ? std::optional(static_cast<int>(it - functions.begin()))
               : std::nullopt;
  }

  int declaredFunctionIndex(std::uint64_t address) const {
    auto it = std::upper_bound(
        functions.begin(), functions.end(), address,
        [](std::uint64_t value, const Function &f) { return value < f.entry; });
    if (it == functions.begin())
      return -1;
    --it;
    return address < it->end ? static_cast<int>(it - functions.begin()) : -1;
  }
  /// The declared or recovered owner, and whether recovery supplied it.
  std::pair<int, bool> functionOwnerIndex(std::uint64_t address) const {
    const int index = declaredFunctionIndex(address);
    // Independent entries and explicit parts retain their identity, including
    // when another decode stream covers their entry's bytes.
    if (index < 0 ||
        (!functions[index].chunkOf && functions[index].entry != address))
      if (const auto recovered = recoveredFunctionIndex(
              address,
              index < 0 ? std::nullopt : std::optional(functions[index].entry)))
        return {*recovered, true};
    return {index, false};
  }
  /// Index of the function whose decoded extent contains \p address.
  int functionIndex(std::uint64_t address) {
    const auto [index, recovered] = functionOwnerIndex(address);
    if (recovered) {
      const int declared = declaredFunctionIndex(address);
      // Another body may have been viewed first. Establish whether the
      // declared body also reaches this instruction before resolving their
      // shared tail; navigation order must not select its owner.
      if (declared >= 0 && declared != index && !functions[declared].chunkOf) {
        decode(declared);
        return functionOwnerIndex(address).first;
      }
    }
    if (recovered || index < 0)
      return index;
    const auto &function = functions[index];
    // Decoding sets where an unsized body ends, and moves a sized one's end
    // before its padding.
    if (function.size) {
      decode(index);
      return address < function.end ? index : -1;
    }
    if (address != function.entry && address >= decode(index).end)
      return -1;
    return index;
  }
  /// Function extent without decoding, for coarse classification.
  int functionIndexCoarse(std::uint64_t address) const {
    return functionOwnerIndex(address).first;
  }
  const StringItem *stringAt(std::uint64_t address) const {
    auto it = std::upper_bound(strings.begin(), strings.end(), address,
                               [](std::uint64_t value, const StringItem &s) {
                                 return value < s.address;
                               });
    if (it == strings.begin())
      return nullptr;
    --it;
    return address < it->address + it->length + it->unit ? &*it : nullptr;
  }
  /// The listing spelling of a string's encoding: empty for the 8-bit
  /// encodings a listing shows as plain bytes.
  std::string_view encodingSpelling(const StringItem &string) const {
    if (string.unit == 1 && (string.encoding.empty() ||
                             string.encoding == PlainStringEncodings[0] ||
                             string.encoding == PlainStringEncodings[1]))
      return {};
    auto it = stringEncodings.find(string.encoding);
    return it == stringEncodings.end() ? std::string_view(string.encoding)
                                       : std::string_view(it->second.spelling);
  }

  std::vector<Instruction> instructionRows(const Json &rows) {
    std::vector<Instruction> result;
    if (!rows.is_array())
      return result;
    result.reserve(rows.size());
    const Json missing;
    const auto field = [&](const Json &row, const char *key) -> const Json & {
      const auto it = row.find(key);
      return it == row.end() ? missing : *it;
    };
    for (const auto &row : rows) {
      Instruction instruction;
      instruction.address = jsonAddress(field(row, "addr"));
      instruction.size =
          static_cast<std::uint32_t>(jsonCount(field(row, "size")));
      instruction.mnemonic = row.value("mnemonic", std::string());
      instruction.operands = row.value("op_str", std::string());
      instruction.bytes = row.value("bytes", std::string());
      instruction.operandBits =
          row.value("operand_bits", std::vector<unsigned>());
      instruction.flow = parseFlow(row.value("flow", std::string()));
      if (const auto target = row.find("target"); target != row.end())
        instruction.target = jsonAddress(*target);
      if (const auto refs = row.find("refs");
          refs != row.end() && refs->is_array())
        for (const auto &ref : *refs)
          if (auto kind = parseRefKind(ref.value("kind", std::string()))) {
            instruction.refs.push_back({jsonAddress(field(ref, "to")), *kind});
            const auto width = jsonCount(field(ref, "size"));
            if (width && width <= MaxDataAccessWidth)
              instruction.accessWidths[instruction.refs.back().first] =
                  static_cast<std::uint8_t>(width);
          }
      if (const auto sp = row.find("sp"); sp != row.end()) {
        StackMove move;
        move.known = sp->is_number_integer();
        if (move.known) {
          move.delta = sp->get<std::int64_t>();
          move.base = row.value("sp_base", std::string());
        }
        instruction.stackMove = std::move(move);
      }
      if (!instruction.size)
        break;
      result.push_back(std::move(instruction));
    }
    return result;
  }

  std::vector<Instruction> disassemble(std::uint64_t address,
                                       std::size_t count) {
    const char *raw =
        disasmEx
            ? disasmEx(session, address, static_cast<int>(count),
                       NEVERD_DISASM_FLOW | NEVERD_DISASM_STACK |
                           NEVERD_DISASM_OPERANDS)
            : neverd_disasm_json(session, address, static_cast<int>(count));
    return instructionRows(takeJson(raw));
  }

  /// A declared entry is already an instruction boundary. For an ordinary
  /// fall-through, check both sources of the SDK's recovered disassembly:
  /// the instruction's own lift and the entry's reference scan. If either
  /// has evidence, keep the normal owner/CFG path to resolve it.
  bool entryWithoutInstructionRefs(std::uint64_t address, bool reuse) {
    // A processor's linear listing need not have flow until CFG recovery.
    if (processorImage || !functionRecovery || !disasmEx || !codeRefs ||
        !functionDisasm || discoveryFailed || decoded.contains(address))
      return false;
    auto *function = functionAtEntry(address);
    // A discovered entry can have no recorded body size. Only consume
    // the first complete instruction, bounded by the next entry or region.
    if (!function || function->thunk)
      return false;
    if (reuse && function->entryWithoutRefs)
      return true;
    const int r = regionIndex(address);
    if (r < 0 || !regions[r].exec || address >= regions[r].initializedEnd)
      return false;
    const auto rows =
        takeJson(disasmEx(session, address, 1, NEVERD_DISASM_FLOW));
    if (!rows.is_array() || rows.size() != 1)
      return false;
    const auto &first = rows.front();
    // "unlifted" is also a flow. Never infer an empty answer from a
    // missing decode, an unsupported instruction or a partial boundary.
    if (first.contains("flow") || first.contains("target") ||
        first.contains("refs") || jsonAddress(first.at("addr")) != address)
      return false;
    const auto size = jsonCount(first.at("size"));
    if (!size || size > function->end - address ||
        size > regions[r].initializedEnd - address ||
        userItemOverlapping(address, size))
      return false;
    // The SDK limit counts functions, not instructions. Avoid repeating
    // this entire scan, but never memoize ambiguous or positive evidence.
    if (reuse)
      ++entryReferenceScans;
    const auto page = takeJson(codeRefs(session, address, 1));
    if (!page.is_object() || !page.contains("refs") ||
        !page.at("refs").is_array())
      return false;
    for (const auto &ref : page.at("refs"))
      if (jsonAddress(ref.at(0)) == address)
        return false;
    function->entryWithoutRefs = reuse;
    return true;
  }

  static bool validDisasmPage(const Json &value) {
    return value.is_object() && value.value("lift_complete", false) &&
           value.contains("instructions") &&
           value.at("instructions").is_array() &&
           value.contains("next_address");
  }
  static bool validFramePage(const Json &value) {
    return value.is_object() && value.value("valid", false) &&
           value.contains("instructions") &&
           value.at("instructions").is_array();
  }
  static std::string disasmFactsKey(std::uint64_t entry) {
    return "disasm:" + std::to_string(entry);
  }
  static std::string frameFactsKey(std::uint64_t owner,
                                   const std::string &options) {
    return "frame:" + std::to_string(owner) + ":" + options;
  }
  std::string stackFrameOptions(std::uint64_t owner) const {
    const auto policy = stackFrames.find(owner);
    return policy == stackFrames.end() ? "{}" : policy->second.dump();
  }
  /// What is kept under \p key, one page that \p valid takes or null.
  Json keptFact(const std::string &key, bool (*valid)(const Json &)) {
    if (!keptFacts)
      return nullptr;
    auto pages = keptFacts(key);
    if (pages.size() != 1)
      return nullptr;
    auto value = Json::parse(pages.front(), nullptr, false);
    return !value.is_discarded() && valid(value) ? value : Json();
  }

  /// Project the owning function's proved entry-SP coordinates. Frame aliases
  /// are instruction-specific; an unknown or overwritten register cannot keep
  /// the preceding alias. This also handles noncanonical prologues and chunks.
  bool buildSemanticFrame(DecodedFunction &body, std::uint64_t owner) {
    using Inspect =
        const char *(*)(neverd_session_t, neverd_va_t, const char *);
    const auto inspect = engineSymbol<Inspect>("neverd_stack_frame_json");
    if (!wide || pointerSize != 8 || !inspect)
      return false;
    const auto options = stackFrameOptions(owner);
    auto flow = keptFact(frameFactsKey(owner, options), validFramePage);
    if (flow.is_null())
      flow = cache.query(
          "frame-" + inventoryKey + "-" + std::to_string(owner) + "-" + options,
          [&] { return takeJson(inspect(session, owner, options.c_str())); },
          validFramePage);
    if (flow.is_null())
      return false;
    const auto &rows = flow.at("instructions");
    if (rows.empty() || !rows.front().contains("frame_before"))
      return false;
    body.semanticFrame = true;
    body.stackRegister = "rsp";
    std::optional<std::int64_t> preferredFrame;
    std::map<std::uint64_t, std::pair<std::optional<std::int64_t>,
                                      std::optional<std::int64_t>>>
        coordinates;
    for (const auto &row : rows) {
      const auto number = [&](const char *key) -> std::optional<std::int64_t> {
        return row.at(key).is_number_integer()
                   ? std::optional(row.at(key).get<std::int64_t>())
                   : std::nullopt;
      };
      const auto frame = number("frame_before");
      const auto address = jsonAddress(row.at("address"));
      coordinates.emplace(address, std::pair{number("before"), frame});
      if (!preferredFrame && frame && address >= owner)
        preferredFrame = frame;
    }
    for (auto &instruction : body.instructions) {
      if (const auto point = coordinates.find(instruction.address);
          point != coordinates.end()) {
        instruction.stackDelta = point->second.first;
        instruction.frameDelta = point->second.second;
      }
      if (body.frameRegister.empty() && instruction.frameDelta) {
        body.frameRegister = "rbp";
        body.frameBase = preferredFrame.value_or(*instruction.frameDelta);
      }
    }
    std::map<std::int64_t, unsigned> accesses;
    for (const auto &instruction : body.instructions) {
      auto access = instruction.frameDelta
                        ? x86FrameAccess(instruction.operands, "rbp")
                        : std::nullopt;
      auto coordinate = instruction.frameDelta;
      if (!access && instruction.stackDelta) {
        access = x86FrameAccess(instruction.operands, "rsp");
        coordinate = instruction.stackDelta;
      }
      if (!access || !coordinate)
        continue;
      const auto entryOffset = *coordinate + access->offset;
      // Return-address storage and a conventional pushed frame pointer keep
      // their ABI roles. Other observed negative slots may hold saved state.
      if ((entryOffset >= 0 && entryOffset < pointerSize) ||
          (body.frameBase == -static_cast<std::int64_t>(pointerSize) &&
           entryOffset == body.frameBase))
        continue;
      auto &size = accesses[entryOffset - body.frameBase];
      size = std::max(size, access->size);
    }
    std::int64_t covered = std::numeric_limits<std::int64_t>::min();
    for (const auto &[offset, size] : accesses) {
      if (offset < covered)
        continue;
      const auto bytes = std::max(1u, size);
      body.frame.emplace(offset, bytes);
      covered = offset + bytes;
    }
    if (const auto policy = stackFrames.find(owner);
        policy != stackFrames.end())
      for (const auto &variable :
           policy->second.value("variables", Json::array())) {
        const auto offset =
            variable.at("offset").get<std::int64_t>() - body.frameBase;
        body.manualNames[offset] = variable.at("name").get<std::string>();
        body.frame[offset] = variable.at("bytes").get<unsigned>();
      }
    return true;
  }

  void buildFrame(DecodedFunction &body) const {
    const auto &instructions = body.instructions;
    std::size_t first =
        std::lower_bound(instructions.begin(), instructions.end(), body.entry,
                         [](const Instruction &i, std::uint64_t address) {
                           return i.address < address;
                         }) -
        instructions.begin();
    while (first < instructions.size() &&
           (instructions[first].mnemonic == "endbr64" ||
            instructions[first].mnemonic == "endbr32"))
      ++first;
    if (first + 1 < instructions.size() &&
        instructions[first].mnemonic == "push" &&
        instructions[first + 1].mnemonic == "mov") {
#define NEVERD_X86_FRAME_REGISTER(Name, PrologueSource)                        \
  if (instructions[first].operands == Name &&                                  \
      instructions[first + 1].operands ==                                      \
          std::string(Name) + ", " + PrologueSource)                           \
    body.frameRegister = Name;
#include "ListingVocabulary.def"
    }
    // The pushed frame pointer sits between the return address and the
    // frame register's value.
    if (!body.frameRegister.empty())
      body.frameBase = -static_cast<std::int64_t>(pointerSize);
    trackStack(body);
    if (body.frameRegister.empty() && body.stackRegister.empty())
      return;
    // Offset -> bytes of its widest access, or zero.
    std::map<std::int64_t, unsigned> accesses;
    for (const auto &instruction : instructions) {
      std::optional<FrameAccess> access;
      if (!body.frameRegister.empty())
        access = x86FrameAccess(instruction.operands, body.frameRegister);
      if (const auto depth = stackDepth(body, instruction); !access && depth)
        if ((access = x86FrameAccess(instruction.operands, body.stackRegister)))
          access->offset -= *depth;
      // The saved frame pointer and return address are not variables.
      if (!access ||
          (access->offset >= 0 && access->offset < argumentBase(body)))
        continue;
      auto &size = accesses[access->offset];
      size = std::max(size, access->size);
    }
    std::int64_t covered = std::numeric_limits<std::int64_t>::min();
    for (const auto &[offset, size] : accesses) {
      if (offset < covered)
        continue;
      const unsigned bytes = std::max(1u, size);
      body.frame.emplace(offset, bytes);
      covered = offset + static_cast<std::int64_t>(bytes);
    }
  }

  /// The stack pointer's offset from its entry value before each instruction,
  /// carried from the entry along fallthrough and direct branches inside the
  /// body with the engine's stack moves.  An instruction that paths reach
  /// with different offsets, or after a move the engine cannot state, gets
  /// none, and neither do instructions only an indirect jump reaches.  Only
  /// code with 8-byte pointers is tracked: there a callee returns with the
  /// stack pointer its caller had, while a 32-bit callee may also pop its
  /// arguments.
  void trackStack(DecodedFunction &body) const {
    auto &instructions = body.instructions;
    if (!wide || instructions.empty() ||
        std::any_of(instructions.begin(), instructions.end(),
                    [](const Instruction &i) { return !i.stackMove; }))
      return;
#define NEVERD_X86_STACK_REGISTER(Name, PointerBytes)                          \
  if (PointerBytes == pointerSize)                                             \
    body.stackRegister = Name;
#include "ListingVocabulary.def"
    if (body.stackRegister.empty())
      return;
    enum class State : std::uint8_t { Unseen, Known, Conflicting };
    std::vector<State> state(instructions.size(), State::Unseen);
    std::vector<std::int64_t> delta(instructions.size(), 0);
    std::vector<std::size_t> work;
    const auto reach = [&](std::size_t index,
                           std::optional<std::int64_t> value) {
      if (state[index] == State::Conflicting ||
          (state[index] == State::Known && value && delta[index] == *value))
        return;
      state[index] = state[index] == State::Unseen && value
                         ? State::Known
                         : State::Conflicting;
      if (value)
        delta[index] = *value;
      work.push_back(index);
    };
    const auto indexOf =
        [&](std::uint64_t address) -> std::optional<std::size_t> {
      const auto it =
          std::lower_bound(instructions.begin(), instructions.end(), address,
                           [](const Instruction &i, std::uint64_t value) {
                             return i.address < value;
                           });
      if (it == instructions.end() || it->address != address)
        return std::nullopt;
      return static_cast<std::size_t>(it - instructions.begin());
    };
    const auto entry = indexOf(body.entry);
    if (!entry)
      return;
    reach(*entry, 0);
    while (!work.empty()) {
      const auto index = work.back();
      work.pop_back();
      const Instruction &instruction = instructions[index];
      const StackMove &move = *instruction.stackMove;
      std::optional<std::int64_t> after;
      if (move.known && move.base.empty() && state[index] == State::Known)
        after = delta[index] + move.delta;
      // Relative to the frame register, wherever the stack pointer was.
      else if (move.known && !move.base.empty() &&
               move.base == body.frameRegister)
        after = body.frameBase + move.delta;
      const auto next = [&] {
        if (index + 1 < instructions.size())
          reach(index + 1, after);
      };
      const auto branch = [&] {
        if (instruction.target)
          if (const auto to = indexOf(*instruction.target))
            reach(*to, after);
      };
      switch (instruction.flow) {
      case Flow::Return:
      case Flow::IndirectJump:
        break;
      case Flow::Jump:
        branch();
        break;
      case Flow::CondJump:
        branch();
        next();
        break;
      default:
        next();
        break;
      }
    }
    for (std::size_t index = 0; index < instructions.size(); ++index)
      if (state[index] == State::Known)
        instructions[index].stackDelta = delta[index];
  }

  /// The distance from the stack pointer down from the frame's base before
  /// \p instruction, when it is known and the instruction's operands address
  /// the stack as it is before the instruction: one that does not move the
  /// stack pointer.
  std::optional<std::int64_t> stackDepth(const DecodedFunction &body,
                                         const Instruction &instruction) const {
    if (body.stackRegister.empty() || !instruction.stackDelta ||
        !instruction.stackMove || !instruction.stackMove->known ||
        !instruction.stackMove->base.empty() ||
        instruction.stackMove->delta != 0)
      return std::nullopt;
    const std::int64_t depth = body.frameBase - *instruction.stackDelta;
    if (depth < 0)
      return std::nullopt;
    return depth;
  }

  /// Frame offset of the first stack argument: above the return address and
  /// the saved frame pointer, if any.
  std::int64_t argumentBase(const DecodedFunction &body) const {
    return static_cast<std::int64_t>(pointerSize) - body.frameBase;
  }

  std::string frameName(const DecodedFunction &body,
                        std::int64_t offset) const {
    if (const auto It = body.manualNames.find(offset);
        It != body.manualNames.end())
      return It->second;
    if (offset >= 0 && offset + body.frameBase < 0)
      return std::string(SavedPrefix) + upperHex(offset);
    return offset < 0 ? std::string(LocalPrefix) + upperHex(-offset)
                      : std::string(ArgumentPrefix) +
                            upperHex(offset - argumentBase(body));
  }

  /// The frame variable that \p offset falls in.
  std::optional<FrameSlot> frameSlot(const DecodedFunction &body,
                                     std::int64_t offset) const {
    auto next = body.frame.upper_bound(offset);
    if (next == body.frame.begin())
      return std::nullopt;
    const auto &[start, size] = *std::prev(next);
    if (offset >= start + static_cast<std::int64_t>(size))
      return std::nullopt;
    return FrameSlot{frameName(body, start), offset - start, size};
  }

  Json recoveredPage(std::uint64_t entry, std::uint64_t cursor) {
    return cache.query(
        "disasm-" + inventoryKey + "-" + std::to_string(entry) + "-" +
            std::to_string(cursor),
        [&] {
          return takeJson(
              functionDisasm(session, entry, cursor,
                             ::neverd::limits::worker::kListingMaxDecodeChunk,
                             NEVERD_DISASM_FLOW | NEVERD_DISASM_STACK |
                                 NEVERD_DISASM_OPERANDS));
        },
        [](const Json &value) {
          return value.is_object() && value.value("lift_complete", false) &&
                 value.contains("instructions") &&
                 value.at("instructions").is_array() &&
                 value.contains("next_address");
        });
  }

  const DecodedFunction &decode(int index) {
    auto &function = functions[index];
    if (auto it = decoded.find(function.entry); it != decoded.end())
      return it->second;
    // The recovered body can change boundaries and outlive decode eviction.
    function.entryWithoutRefs = false;
    readPresentation(function);
    DecodedFunction body;
    body.entry = function.entry;
    std::uint64_t cursor = function.entry;
    std::uint64_t furthestTarget = 0;
    bool stop = false;
    // Presentation has proved a forwarding entry's transfer. Recovering its
    // callee's CFG just to trim it back to this instruction delays browsing
    // and cannot contribute a frame to the forwarding entry.
    const bool forwarding = function.thunk && !function.chunkOf;
    bool recovered = functionDisasm && functionRecovery && !forwarding;
    bool complete = true;
    RecoveredReferences recoveredRows;
    if (recovered) {
      // A distant chunk projects its owner's recovered CFG. Selecting the
      // chunk as an entry can publish a transient independent function and
      // invalidate the listing again on the next owner selection.
      const auto entry = ownerOf(index).entry;
      cursor = 0; // A continuation may precede its function's entry.
      std::optional<std::uint64_t> previousAddress;
      const auto kept = keptFacts ? keptFacts(disasmFactsKey(entry))
                                  : std::vector<std::string>();
      for (std::size_t keptPage = 0;;) {
        Json page;
        if (keptPage < kept.size()) {
          page = Json::parse(kept[keptPage++], nullptr, false);
          if (page.is_discarded() || !validDisasmPage(page))
            page = nullptr;
        }
        if (page.is_null())
          page = recoveredPage(entry, cursor);
        if (page.is_null()) {
          const auto reason = takeString(neverd_last_error(session));
          if (previousAddress)
            throw Error("analysis_failed", reason);
          // A rejected semantic lift still has bytes the user can inspect
          // and repair. Keep the ordinary decoder and mark its lack of CFG
          // authority explicitly instead of making the listing inaccessible.
          body.recoveryError = reason;
          recovered = false;
          break;
        }
        complete &= page.value("lift_complete", false);
        auto chunk = instructionRows(page.at("instructions"));
        bool firstInPage = true;
        for (auto &instruction : chunk) {
          if (instruction.address < cursor ||
              (previousAddress && instruction.address <= *previousAddress) ||
              instruction.size == 0 ||
              instruction.address > UINT64_MAX - instruction.size)
            throw Error("analysis_failed",
                        "Invalid recovered instruction page");
          previousAddress = instruction.address;
          if (function.chunkOf && (instruction.address < function.entry ||
                                   instruction.address >= function.end))
            continue;
          // A synthetic tail-call block names the callee's entry but owns
          // none of its instruction bytes. All other recovered instructions
          // retain their frame, including code beyond another entry's range.
          const auto *other = functionAtEntry(instruction.address);
          if (other && other->entry != function.entry)
            continue;
          if (firstInPage) {
            body.pageCursors.emplace_back(instruction.address, cursor);
            firstInPage = false;
          }
          body.instructionIndex.push_back(
              {instruction.address, instruction.size, instruction.flow});
          recoveredRows.ranges.emplace_back(
              instruction.address, instruction.address + instruction.size);
          if (instruction.target) {
            const auto kind = instruction.flow == Flow::Call ? RefKind::Call
                              : instruction.flow == Flow::CondJump
                                  ? RefKind::CondJump
                                  : RefKind::Jump;
            recoveredRows.rows.push_back(
                {*instruction.target, instruction.address, kind});
            if (isBranch(instruction.flow) &&
                *instruction.target != function.entry)
              body.labels.insert(*instruction.target);
          }
          for (const auto &ref : instruction.refs)
            recoveredRows.rows.push_back(
                {ref.first, instruction.address, ref.second,
                 instruction.accessWidths.contains(ref.first)
                     ? instruction.accessWidths.at(ref.first)
                     : std::uint8_t{0}});
          if (body.instructions.size() <
              ::neverd::limits::worker::kListingMaxRecoveredInstructions)
            body.instructions.push_back(std::move(instruction));
        }
        const auto next = page.at("next_address");
        if (next.is_null())
          break;
        const auto nextAddress = jsonAddress(next);
        if (!previousAddress || nextAddress <= *previousAddress)
          throw Error("analysis_failed",
                      "Invalid recovered instruction cursor");
        cursor = nextAddress;
      }
      stop = recovered;
      cursor = function.entry;
      for (const auto &instruction : body.instructionIndex)
        if (instruction.address >= function.entry &&
            instruction.address < function.end)
          cursor = std::max(cursor, instruction.address + instruction.size);
    }
    // An unsized body usually ends within a few dozen instructions; growing
    // chunks keep the engine from lifting far past its terminator.
    std::size_t chunkSize =
        forwarding      ? 1
        : function.size ? ::neverd::limits::worker::kListingMaxDecodeChunk
                        : ::neverd::limits::worker::kListingFirstUnsizedChunk;
    while (!stop && cursor < function.end) {
      const std::size_t requested = chunkSize;
      auto chunk = disassemble(cursor, requested);
      chunkSize = std::min(::neverd::limits::worker::kListingMaxDecodeChunk,
                           chunkSize * 2);
      if (chunk.empty())
        break;
      for (auto &instruction : chunk) {
        if (instruction.address != cursor ||
            instruction.address >= function.end) {
          stop = true;
          break;
        }
        if (instruction.target && *instruction.target > instruction.address &&
            *instruction.target < function.end && isBranch(instruction.flow))
          furthestTarget = std::max(furthestTarget, *instruction.target);
        cursor = instruction.address + instruction.size;
        const Flow flow = instruction.flow;
        body.instructions.push_back(std::move(instruction));
        // An unsized function's body ends at a terminator that no earlier
        // branch jumps beyond.
        if ((forwarding || !function.size) && !fallsThrough(flow) &&
            cursor > furthestTarget) {
          stop = true;
          break;
        }
      }
      if (chunk.size() < requested)
        break;
    }
    // A pure forwarding entry owns the transfer instruction, even when the
    // loader's unwind range also covers padding or the original function.
    // Keep the runtime range in the engine; trim only this listing identity.
    if (function.thunk) {
      const auto head = std::lower_bound(
          body.instructions.begin(), body.instructions.end(), function.entry,
          [](const Instruction &i, std::uint64_t at) {
            return i.address < at;
          });
      if (head != body.instructions.end() && head->address == function.entry &&
          (head->flow == Flow::Jump || head->flow == Flow::IndirectJump)) {
        Instruction transfer = *head;
        cursor = transfer.address + transfer.size;
        body.instructions = {std::move(transfer)};
        std::erase_if(body.instructionIndex, [&](const auto &instruction) {
          return instruction.address != function.entry;
        });
        std::erase_if(recoveredRows.ranges, [&](const auto &range) {
          return range.first != function.entry;
        });
        std::erase_if(recoveredRows.rows, [&](const auto &reference) {
          return reference.from != function.entry;
        });
        function.end = std::min(function.end, cursor);
      }
    }
    body.end = body.instructions.empty() ? function.entry + 1 : cursor;
    const auto untrimmedEnd = body.end;
    if (!function.size)
      function.end =
          std::max(function.entry + 1, std::min(function.end, body.end));
    else if (!processorImage &&
             body.instructionIndex.size() <= body.instructions.size() &&
             trimPadding(body)) {
      function.end = body.end;
      const auto padding = [&](std::uint64_t address) {
        return address >= body.end && address < untrimmedEnd;
      };
      std::erase_if(body.instructionIndex,
                    [&](const auto &i) { return padding(i.address); });
      std::erase_if(recoveredRows.ranges,
                    [&](const auto &range) { return padding(range.first); });
      std::erase_if(recoveredRows.rows,
                    [&](const auto &ref) { return padding(ref.from); });
    }
    if (recovered) {
      auto &overlay = recoveredReferences[function.entry];
      overlay = std::move(recoveredRows);
      overlay.ranges.emplace_back(function.entry,
                                  std::max(function.end, body.end));
      for (const auto &instruction : body.instructionIndex) {
        if (complete) {
          recoveredInstructions[instruction.address][ownerOf(index).entry] =
              instruction.size;
          maxRecoveredInstructionSize =
              std::max(maxRecoveredInstructionSize, instruction.size);
        }
      }
      overlay.mergeRanges();
      if (indexState == IndexState::Ready) {
        const auto superseded = [&](const Reference &reference) {
          if (metadataRole(reference.from, reference.to))
            return false;
          // These facts are owned by relocated storage and switch recovery,
          // not the instruction scan whose results this body supersedes.
          if (reference.kind == RefKind::IndirectJump &&
              switchJumps.contains(reference.from))
            return false;
          if (reference.kind == RefKind::Read &&
              switchReads.contains({reference.from, reference.to}))
            return false;
          if (reference.kind == RefKind::Offset) {
            if (switchTables.contains(reference.from))
              return false;
            if (const auto slot = pointerAt(reference.from);
                slot && slot->target == reference.to)
              return false;
          }
          return true;
        };
        for (const auto &range : overlay.ranges)
          referenceIndex.eraseFrom(range.first, range.second, superseded);
        auto rows = overlay.rows;
        std::sort(rows.begin(), rows.end(), ReferenceIndex::before);
        for (const auto &row : rows)
          if (row.kind != RefKind::Read ||
              !switchReads.contains({row.from, row.to}))
            referenceIndex.insert(row);
      }
    }
    for (const auto &instruction : body.instructions)
      if (instruction.target && isBranch(instruction.flow) &&
          *instruction.target != function.entry)
        body.labels.insert(*instruction.target);
    // So does any instruction other code refers to, as a classic listing
    // names every location something refers to: a branch from another
    // function, or an address taken, as a catch funclet returns its
    // parent's continuation (`lea rax, loc_1400012AA`).
    if (indexState == IndexState::Ready)
      referenceIndex.forTargets(function.entry + 1, body.end,
                                [&](const Reference &reference) {
                                  body.labels.insert(reference.to);
                                });
    if (!forwarding && dialect == OperandDialect::X86 &&
        !buildSemanticFrame(body, ownerOf(index).entry) && !function.chunkOf)
      buildFrame(body);
    if (const auto Frame = stackFrames.find(function.entry);
        !body.semanticFrame && Frame != stackFrames.end()) {
      using Inspect =
          const char *(*)(neverd_session_t, neverd_va_t, const char *);
      if (const auto inspect =
              engineSymbol<Inspect>("neverd_stack_frame_json")) {
        if (const auto *raw = inspect(session, function.entry,
                                      Frame->second.dump().c_str())) {
          const auto flow = takeJson(raw);
          std::map<std::uint64_t, std::optional<std::int64_t>> offsets;
          for (const auto &row : flow.at("instructions"))
            offsets[parseAddress(row.at("address").get<std::string>())] =
                row.at("before").is_number_integer()
                    ? std::optional(row.at("before").get<std::int64_t>())
                    : std::nullopt;
          for (auto &insn : body.instructions)
            insn.stackDelta = offsets[insn.address];
          body.frame.clear();
          for (const auto &access : flow.at("accesses")) {
            const auto offset =
                access.at("offset").get<std::int64_t>() - body.frameBase;
            auto &bytes = body.frame[offset];
            bytes = std::max(bytes, access.at("bytes").get<unsigned>());
          }
          for (const auto &variable :
               Frame->second.value("variables", Json::array()))
            body.manualNames[variable.at("offset").get<std::int64_t>() -
                             body.frameBase] =
                variable.at("name").get<std::string>();
        }
      }
    }
    body.unwind = unwindAt(function.entry);
    // Only real instruction boundaries can carry labels.
    for (auto it = body.labels.begin(); it != body.labels.end();) {
      const auto contains = [&](const auto &instructions) {
        const auto at =
            std::lower_bound(instructions.begin(), instructions.end(), *it,
                             [](const auto &i, std::uint64_t value) {
                               return i.address < value;
                             });
        return at != instructions.end() && at->address == *it;
      };
      const bool present = body.instructionIndex.empty()
                               ? contains(body.instructions)
                               : contains(body.instructionIndex);
      it = present ? std::next(it) : body.labels.erase(it);
    }
    if (body.instructionIndex.size() <= body.instructions.size()) {
      body.instructionIndex = decltype(body.instructionIndex){};
      body.pageCursors = decltype(body.pageCursors){};
    }
    decodedOrder.push_front(function.entry);
    if (decodedOrder.size() >
        ::neverd::limits::worker::kListingDecodeCacheFunctions) {
      decoded.erase(decodedOrder.back());
      decodedOrder.pop_back();
    }
    return decoded.emplace(function.entry, std::move(body)).first->second;
  }

  /// End a sized body after its last instruction that a return or a jump
  /// leaves: the int3 traps and no-ops a compiler pads it with, which pdata
  /// ranges cover, read as padding outside the function, as in IDA.  Padding
  /// a branch of the body reaches stays in it.  Returns whether it trimmed.
  bool trimPadding(DecodedFunction &body) const {
    auto &instructions = body.instructions;
    const auto at = [&](std::uint64_t address) {
      return std::lower_bound(instructions.begin(), instructions.end(), address,
                              [](const Instruction &i, std::uint64_t value) {
                                return i.address < value;
                              });
    };
    // This is the main extent's padding, not a suffix of every recovered
    // fragment sorted by address. Remote fragments keep their own boundaries.
    const auto first = at(body.entry), last = at(body.end);
    auto padding = last;
    while (padding != first && isPaddingMnemonic(std::prev(padding)->mnemonic))
      --padding;
    if (padding == first || padding == last ||
        fallsThrough(std::prev(padding)->flow))
      return false;
    const std::uint64_t end = padding->address;
    for (const auto &instruction : instructions)
      if (instruction.target && *instruction.target >= end &&
          *instruction.target < body.end)
        return false;
    instructions.erase(padding, last);
    body.end = end;
    return true;
  }

  /// End of the function preceding \p address, or the region start.
  std::uint64_t previousCodeEnd(std::uint64_t address, const Region &region) {
    auto it = std::upper_bound(
        functions.begin(), functions.end(), address,
        [](std::uint64_t value, const Function &f) { return value < f.entry; });
    if (it == functions.begin())
      return region.start;
    const int index = static_cast<int>((it - 1) - functions.begin());
    if (!functions[index].size)
      decode(index);
    return std::clamp(functions[index].end, region.start, region.end);
  }
  std::uint64_t nextFunctionStart(std::uint64_t address,
                                  const Region &region) const {
    auto it = std::upper_bound(
        functions.begin(), functions.end(), address,
        [](std::uint64_t value, const Function &f) { return value < f.entry; });
    return it != functions.end() ? std::min(it->entry, region.end) : region.end;
  }

  /// Alignment of a gap filled only by padding, or zero.
  /// The boundary a gap of [start, end) pads to: the largest power of two
  /// that end is a multiple of and the gap is shorter than; 0 when none.
  static std::uint64_t gapAlignment(std::uint64_t start, std::uint64_t end) {
    if (end <= start)
      return 0;
    const std::uint64_t length = end - start;
    std::uint64_t limit =
        ::neverd::limits::worker::kListingClassicAlignmentLimit;
    while (limit <= length &&
           limit < ::neverd::limits::worker::kListingMaxAlignment)
      limit *= 2;
    for (std::uint64_t candidate = limit; candidate >= 2; candidate /= 2)
      if (end % candidate == 0 && length < candidate)
        return candidate;
    return 0;
  }

  /// Whether the fixed-width instruction at \p start decodes, decoding it
  /// once.
  /// The run of zero words around \p word within [\p low, \p high), up to the
  /// largest alignment on each side; empty unless \p word is zero.
  std::pair<std::uint64_t, std::uint64_t>
  zeroWords(std::uint64_t word, std::uint64_t low, std::uint64_t high) {
    const std::uint64_t span = ::neverd::limits::worker::kListingMaxAlignment;
    if (word < low || word >= high || high - word < 4)
      return {word, word};
    const std::uint64_t first =
        word - std::min(span, (word - low) & ~std::uint64_t{3});
    const std::uint64_t last =
        word + std::min(span, (high - word) & ~std::uint64_t{3});
    std::vector<unsigned char> bytes(last - first);
    if (neverd_read_bytes(session, first, bytes.data(),
                          static_cast<int>(bytes.size())) !=
        static_cast<int>(bytes.size()))
      return {word, word};
    const auto zero = [&](std::uint64_t at) {
      const unsigned char *p = bytes.data() + (at - first);
      return !(p[0] | p[1] | p[2] | p[3]);
    };
    if (!zero(word))
      return {word, word};
    std::uint64_t start = word, end = word + 4;
    while (start > first && zero(start - 4))
      start -= 4;
    while (end < last && zero(end))
      end += 4;
    return {start, end};
  }

  /// Shows the zero words around \p address within [\p low, \p high) as
  /// the padding they are up to an alignment, or else as data; false unless
  /// the word at \p address is zero.
  bool zeroWordsItem(Item &item, std::uint64_t address, std::uint64_t low,
                     std::uint64_t high) {
    const auto [start, end] = zeroWords(address & ~std::uint64_t{3}, low, high);
    if (end <= start)
      return false;
    if (const auto alignment = paddingAlignment(start, end)) {
      item.kind = ItemKind::Align;
      item.start = start;
      item.size = end - start;
      item.alignment = alignment;
    } else
      repeatItem(item, start, end, address);
    return true;
  }

  /// Whether \p instruction, decoded at \p at, is what a word no body reaches
  /// holds as code: a 4-byte instruction, but not UDF, as which a zero or a
  /// small constant reads.
  static bool looseInstruction(const Instruction &instruction,
                               std::uint64_t at) {
    return instruction.address == at && instruction.size == 4 &&
           instruction.mnemonic != "udf";
  }
  bool decodesLoose(std::uint64_t start) {
    if (const auto it = userInstructions.find(start);
        it != userInstructions.end())
      return looseInstruction(it->second, start);
    auto instructions = disassemble(start, 1);
    if (instructions.empty() || !looseInstruction(instructions.front(), start))
      return false;
    userInstructions.emplace(start, std::move(instructions.front()));
    return true;
  }
  /// \p item as the instruction holding \p address, which decodesLoose
  /// decoded: code no function's recovered body reaches.
  static void looseItem(Item &item, std::uint64_t address) {
    item.kind = ItemKind::Instruction;
    item.function = -1;
    item.start = address & ~std::uint64_t{3};
    item.size = 4;
    item.looseCode = true;
  }
  /// Where the instructions of the gap [start, end) between two AArch64
  /// functions end and the zero words or NOPs that align the next one start,
  /// or start when not every word before that padding is code.  Zero words
  /// among the code, which zeroWordsItem shows, pad or hold a zero; NOPs that
  /// align nothing are code.
  std::uint64_t looseGapCodeEnd(std::uint64_t start, std::uint64_t end) {
    if (dialect != OperandDialect::AArch64 || start % 4 || end % 4 ||
        end <= start)
      return start;
    if (auto it = looseGapCache.find({start, end}); it != looseGapCache.end())
      return it->second;
    std::vector<std::uint32_t> words((end - start) / 4);
    const int bytes = static_cast<int>(words.size() * 4);
    if (neverd_read_bytes(session, start,
                          reinterpret_cast<unsigned char *>(words.data()),
                          bytes) != bytes)
      return start;
    const auto wordAt = [&](std::uint64_t at) {
      return words[(at - start) / 4];
    };
    std::uint64_t padding = end;
    while (padding > start &&
           (wordAt(padding - 4) == 0 || wordAt(padding - 4) == kAArch64Nop))
      padding -= 4;
    if (padding != end && !paddingAlignment(padding, end))
      padding = end;
    bool code = padding > start;
    for (std::uint64_t at = start; code && at < padding;) {
      const std::uint64_t count = std::min<std::uint64_t>(
          (padding - at) / 4, ::neverd::limits::worker::kListingMaxDecodeChunk);
      const std::uint64_t from = at;
      for (auto &instruction : disassemble(at, count)) {
        if (at - from == 4 * count ||
            (wordAt(at) != 0 && !looseInstruction(instruction, at)))
          break;
        if (wordAt(at) != 0)
          userInstructions.try_emplace(at, std::move(instruction));
        at += 4;
      }
      code = at - from == 4 * count;
    }
    const std::uint64_t codeEnd = code ? padding : start;
    looseGapCache.emplace(std::pair(start, end), codeEnd);
    return codeEnd;
  }

  std::uint64_t paddingAlignment(std::uint64_t start, std::uint64_t end) {
    if (end <= start)
      return 0;
    if (auto it = alignCache.find({start, end}); it != alignCache.end())
      return it->second;
    std::uint64_t alignment = gapAlignment(start, end);
    const std::uint64_t length = end - start;
    if (alignment) {
      std::vector<unsigned char> bytes(length);
      const int read = neverd_read_bytes(session, start, bytes.data(),
                                         static_cast<int>(length));
      bool uniform = read == static_cast<int>(length);
      for (std::uint64_t i = 1; uniform && i < length; ++i)
        uniform = bytes[i] == bytes[0];
      const bool paddingByte =
          uniform && (bytes[0] == 0xcc || bytes[0] == 0x90 || bytes[0] == 0);
      if (!paddingByte) {
        // Multi-byte no-op sequences pad between functions as well.
        std::uint64_t cursor = start;
        for (const auto &instruction : disassemble(start, 64)) {
          if (instruction.address != cursor ||
              !isPaddingMnemonic(instruction.mnemonic))
            break;
          cursor += instruction.size;
          if (cursor >= end)
            break;
        }
        if (cursor != end)
          alignment = 0;
      }
    }
    alignCache.emplace(std::pair(start, end), alignment);
    return alignment;
  }

  std::optional<Item> itemAt(std::uint64_t address) {
    // The user's items come first, and what analysis reads in their bytes
    // gives way to them.
    if (const auto *user = userItemOverlapping(address, 1)) {
      const int r = regionIndex(address);
      if (r < 0)
        return std::nullopt;
      Item item;
      item.region = r;
      if (regions[r].exec)
        item.function = functionIndex(address);
      const auto &[start, row] = *user;
      const auto *string =
          row.kind == StringItemKind ? stringAt(start) : nullptr;
      if (row.kind == CodeItemKind) {
        item.kind = ItemKind::Instruction;
        item.start = start;
        item.size = row.size;
        item.userCode = true;
      } else if (row.kind == UndefinedItemKind ||
                 (row.kind == StringItemKind &&
                  (!string || string->address != start))) {
        item.start = address;
      } else if (string) {
        item.kind = ItemKind::String;
        item.start = start;
        item.size = row.size;
        item.index = static_cast<std::size_t>(string - strings.data());
      } else if (row.kind == "alignment") {
        item.kind = ItemKind::Align;
        item.start = start;
        item.size = row.size;
        item.alignment = row.alignment;
      } else {
        item.kind = ItemKind::Data;
        item.start =
            row.kind == "array"
                ? start + (address - start) / row.elementSize * row.elementSize
                : start;
        item.size = row.kind == "array" ? row.elementSize : row.size;
      }
      return item;
    }
    auto item = autoItemAt(address);
    if (item && item->size > 1 &&
        userItemOverlapping(item->start, item->size)) {
      if (item->kind == ItemKind::Uninitialized) {
        // An unwritten span stops at the user's items.
        std::uint64_t start = item->start, end = item->start + item->size;
        const auto next = userItems.upper_bound(address);
        if (next != userItems.end() && next->first < end)
          end = next->first;
        if (next != userItems.begin())
          if (const auto previous = std::prev(next);
              previous->first + previous->second.size > start)
            start = previous->first + previous->second.size;
        item->start = start;
        item->size = end - start;
      } else {
        item->kind = ItemKind::Byte;
        item->start = address;
        item->size = 1;
      }
    }
    return item;
  }
  std::optional<Item> autoItemAt(std::uint64_t address) {
    const int r = regionIndex(address);
    if (r < 0)
      return std::nullopt;
    const Region &region = regions[r];
    Item item;
    item.region = r;
    item.start = address;
    if (const auto *metadata = metadataAt(address);
        metadata && metadata->address >= region.start &&
        metadata->size <= region.end - metadata->address) {
      item.kind = ItemKind::Metadata;
      item.start = metadata->address;
      item.size = metadata->size;
      return item;
    }
    if (address >= region.initializedEnd) {
      if (const auto *data = autoDataAt(address)) {
        item.kind =
            dataDirective(static_cast<unsigned>(data->second.size)).empty()
                ? ItemKind::Uninitialized
                : ItemKind::Data;
        item.start = data->first;
        item.size = data->second.size;
        return item;
      }
      // Unwritten bytes run from one named or laid out item to the next.
      std::uint64_t start = region.initializedEnd, end = region.end;
      auto next =
          std::upper_bound(dataBounds.begin(), dataBounds.end(), address);
      if (next != dataBounds.end() && *next < end)
        end = *next;
      if (next != dataBounds.begin() && *(next - 1) >= start)
        start = *(next - 1);
      item.kind = ItemKind::Uninitialized;
      item.start = start;
      item.size = end - start;
      // A short run nothing refers to between two laid out items aligns
      // the second.
      if (const auto *before = start ? autoDataAt(start - 1) : nullptr;
          before && before->first + before->second.size == start &&
          end < region.end) {
        auto [b, e] = referencesTo(start);
        if (b == e)
          if (const auto alignment = gapAlignment(start, end)) {
            item.kind = ItemKind::Align;
            item.alignment = alignment;
          }
      }
      return item;
    }
    if (region.exec) {
      if (const int f = functionIndex(address); f >= 0) {
        const auto &body = decode(f);
        item.function = f;
        if (!body.instructionIndex.empty()) {
          auto at = std::upper_bound(body.instructionIndex.begin(),
                                     body.instructionIndex.end(), address,
                                     [](std::uint64_t value, const auto &i) {
                                       return value < i.address;
                                     });
          if (at != body.instructionIndex.begin()) {
            --at;
            if (address < at->address + at->size) {
              item.kind = ItemKind::Instruction;
              item.start = at->address;
              item.size = at->size;
              item.index = at - body.instructionIndex.begin();
              item.pagedCode = item.index >= body.instructions.size();
              return item;
            }
          }
        }
        auto it = std::upper_bound(
            body.instructions.begin(), body.instructions.end(), address,
            [](std::uint64_t value, const Instruction &i) {
              return value < i.address;
            });
        const auto next = it;
        if (it != body.instructions.begin()) {
          --it;
          if (address < it->address + it->size) {
            item.kind = ItemKind::Instruction;
            item.start = it->address;
            item.size = it->size;
            item.index =
                static_cast<std::size_t>(it - body.instructions.begin());
            return item;
          }
          // Padding the body jumps over, as before an aligned loop, aligns
          // the instruction after it, as between functions.
          const auto start = it->address + it->size;
          if (next != body.instructions.end() && next->address > start)
            if (const auto alignment = paddingAlignment(start, next->address)) {
              item.kind = ItemKind::Align;
              item.start = start;
              item.size = next->address - start;
              item.alignment = alignment;
              return item;
            }
        }
        // A recovered switch's table that its function's range also covers,
        // as MSVC's unwind record covers the table after the code, lists as
        // that table, and the padding up to it aligns it, as between
        // functions.  Only slots and index tables the engine proved qualify.
        if (asSwitchStorage(item, region, address))
          return item;
        if (const auto table = switchStorageFrom(address);
            table && *table < functions[f].end &&
            (next == body.instructions.end() || next->address >= *table)) {
          std::uint64_t start =
              next == body.instructions.begin()
                  ? functions[f].entry
                  : std::prev(next)->address + std::prev(next)->size;
          // Padding between two tables aligns the second.
          if (const auto boundary = std::upper_bound(
                  switchBoundaries.begin(), switchBoundaries.end(), address);
              boundary != switchBoundaries.begin() &&
              *std::prev(boundary) > start)
            start = *std::prev(boundary);
          if (start <= address &&
              tablePaddingItem(item, start, *table, address))
            return item;
        }
        if (dialect == OperandDialect::AArch64) {
          const std::uint64_t word = address & ~std::uint64_t{3};
          // Zero words the body does not reach read as UDF #0, which no one
          // writes as code: they pad up to what follows, as between a vector
          // table's entries, or hold a zero.
          const std::uint64_t holeStart =
              next == body.instructions.begin()
                  ? functions[f].entry
                  : std::prev(next)->address + std::prev(next)->size;
          const std::uint64_t holeEnd = next == body.instructions.end()
                                            ? functions[f].end
                                            : next->address;
          if (zeroWordsItem(item, address, holeStart, holeEnd))
            return item;
          // A fixed-width instruction the body does not reach, as an
          // unresolved jump table's target or an alternative a boot-time
          // patch copies in, is code all the same: it shows decoded, in no
          // function.
          if (decodesLoose(word)) {
            looseItem(item, address);
            return item;
          }
        }
        return item; // An undecoded byte inside a function.
      }
      // A table between functions, as MSVC places one after its function.
      if (asSwitchStorage(item, region, address))
        return item;
      std::uint64_t gapStart = previousCodeEnd(address, region);
      std::uint64_t gapEnd =
          std::min(nextFunctionStart(address, region), region.initializedEnd);
      // A short gap with a function on either side, as the code a boot-time
      // patch copies in sits after the function it patches.
      const bool betweenFunctions =
          gapStart > region.start && gapEnd < region.initializedEnd &&
          gapEnd - gapStart <=
              ::neverd::limits::worker::kListingMaxLooseGapBytes;
      // A string between functions, as MSVC's literals sit among the code
      // of a kernel's sections; the padding around it aligns it.
      if (gapStart <= address && address < gapEnd) {
        if (const auto *string = stringAt(address);
            string && string->address >= gapStart &&
            string->address + string->length + string->unit <= gapEnd) {
          item.kind = ItemKind::String;
          item.start = string->address;
          item.size = string->length + string->unit;
          item.index = static_cast<std::size_t>(string - strings.data());
          return item;
        }
        const auto next =
            std::upper_bound(strings.begin(), strings.end(), address,
                             [](std::uint64_t value, const StringItem &s) {
                               return value < s.address;
                             });
        if (next != strings.end() && next->address < gapEnd)
          gapEnd = next->address;
        if (next != strings.begin())
          if (const auto &before = *std::prev(next);
              before.address + before.length + before.unit > gapStart)
            gapStart = before.address + before.length + before.unit;
      }
      if (gapStart <= address && address < gapEnd) {
        clipGap(address, gapStart, gapEnd);
        if (const auto alignment = paddingAlignment(gapStart, gapEnd)) {
          item.kind = ItemKind::Align;
          item.start = gapStart;
          item.size = gapEnd - gapStart;
          item.alignment = alignment;
        } else if (const auto table = switchStorageFrom(gapEnd);
                   table && *table == gapEnd &&
                   tablePaddingItem(item, gapStart, gapEnd, address)) {
          // Padding up to a switch table, or a trap byte before it.
        } else if (const std::uint64_t codeEnd =
                       betweenFunctions ? looseGapCodeEnd(gapStart, gapEnd)
                                        : gapStart;
                   codeEnd > gapStart) {
          if (address < codeEnd) {
            if (!zeroWordsItem(item, address, gapStart, codeEnd))
              looseItem(item, address);
          } else {
            item.kind = ItemKind::Align;
            item.start = codeEnd;
            item.size = gapEnd - codeEnd;
            item.alignment = paddingAlignment(codeEnd, gapEnd);
          }
        } else
          repeatItem(item, gapStart, gapEnd, address);
      }
      return item;
    }
    if (asSwitchStorage(item, region, address))
      return item;
    for (std::uint64_t back = 0; back < pointerSize && back <= address; ++back)
      if (slots.contains(address - back) && address - back >= region.start) {
        item.kind = ItemKind::Slot;
        item.start = address - back;
        item.size =
            std::min<std::uint64_t>(pointerSize, region.end - item.start);
        return item;
      }
    if (const auto pointer = pointerAt(address);
        pointer && pointer->slot >= region.start &&
        pointer->slot + pointerSize <= region.end) {
      item.kind = ItemKind::Pointer;
      item.start = pointer->slot;
      item.size = pointerSize;
      return item;
    }
    if (const auto *data = autoDataAt(address)) {
      item.kind = ItemKind::Data;
      item.start = data->first;
      item.size = data->second.size;
      return item;
    }
    if (const auto *string = stringAt(address);
        string && string->address >= region.start &&
        string->address + string->length + string->unit <= region.end) {
      item.kind = ItemKind::String;
      item.start = string->address;
      item.size = string->length + string->unit;
      item.index = static_cast<std::size_t>(string - strings.data());
    }
    return item;
  }
  std::optional<Item> nextItem(const Item &item) {
    const auto end = item.start + item.size;
    // Two independently decoded streams can overlap. A preceding stream's
    // operand bytes must not make paging skip another proven start.
    if (item.kind == ItemKind::Instruction && !item.userCode) {
      const auto at = recoveredInstructions.upper_bound(item.start);
      if (at != recoveredInstructions.end() && at->first < end)
        if (auto next = itemAt(at->first); next && next->start == at->first)
          return next;
    }
    if (end < regions[item.region].end)
      return itemAt(end);
    for (std::size_t r = item.region + 1; r < regions.size(); ++r)
      if (auto next = itemAt(regions[r].start))
        return next;
    return std::nullopt;
  }
  std::optional<Item> previousItem(const Item &item) {
    if (item.start > regions[item.region].start) {
      auto at = recoveredInstructions.lower_bound(item.start);
      if (at != recoveredInstructions.begin()) {
        --at;
        if (item.start - at->first <= maxRecoveredInstructionSize)
          if (auto previous = itemAt(at->first);
              previous && previous->start == at->first &&
              previous->kind == ItemKind::Instruction &&
              previous->start + previous->size >= item.start)
            return previous;
      }
      return itemAt(item.start - 1);
    }
    for (int r = item.region - 1; r >= 0; --r)
      if (auto previous = itemAt(regions[r].end - 1))
        return previous;
    return std::nullopt;
  }

  //===--------------------------------------------------------------------===//
  // Names
  //===--------------------------------------------------------------------===//

  LocationName nameOf(std::uint64_t address, NameUse use,
                      std::string_view sizeKeyword) {
    if (auto *function = functionAtEntry(address))
      return {function->name,
              function->library                ? ListingRole::LibraryName
              : parseDummyName(function->name) ? ListingRole::DummyCodeName
                                               : ListingRole::CodeName,
              address};
    if (auto slot = slots.find(address); slot != slots.end())
      return {slot->second.label, ListingRole::ImportName, address};
    if (auto data = dataNames.find(address); data != dataNames.end())
      return {data->second, ListingRole::DataName, address};
    // The user's value is named by its size, as a sized operand names data.
    if (const auto user = userItems.find(address); user != userItems.end()) {
      if (const auto sized = dataNamePrefix(user->second.kind); !sized.empty())
        return {std::string(sized) + upperHex(address),
                ListingRole::DummyDataName, address};
      if (user->second.kind == UndefinedItemKind)
        return {std::string(UnknownNamePrefix) + upperHex(address),
                ListingRole::DummyDataName, address};
    }
    if (auto table = switchTables.find(address); table != switchTables.end())
      return {switchTableName(table->second), ListingRole::DummyDataName,
              address};
    // An index table is named by the width of its entries.
    if (const auto *run = switchIndexAt(address);
        run && run->address == address)
      if (const auto sized = dataNamePrefix(sizeKeywordOf(run->entrySize));
          !sized.empty())
        return {std::string(sized) + upperHex(address),
                ListingRole::DummyDataName, address};
    if (const auto *string = stringAt(address);
        string && string->address == address)
      return {string->name, ListingRole::DummyDataName, address};
    if (use != NameUse::Transfer && isPointerSlot(address))
      return {std::string(PointerNamePrefix) + upperHex(address),
              ListingRole::DummyDataName, address};
    const int region = regionIndex(address);
    if (region < 0)
      return {};
    if (regions[region].exec) {
      // Where a switch's bounds check sends what its table does not cover.
      if (const auto fallback = switchDefaults.find(address);
          fallback != switchDefaults.end())
        return {std::string(SwitchDefaultPrefix) +
                    upperHex(switches[fallback->second].jump),
                ListingRole::DummyCodeName, address};
      const int f = functionIndex(address);
      if (use == NameUse::Transfer || f >= 0)
        return {(f < 0                   ? std::string(UnknownNamePrefix)
                 : returnsAt(f, address) ? std::string("locret_")
                                         : std::string("loc_")) +
                    upperHex(address),
                ListingRole::DummyCodeName, address};
    }
    std::string prefix(UnknownNamePrefix);
    if (use == NameUse::Slot) {
      prefix = PointerNamePrefix;
    } else if (const auto width = accessWidthAt(address)) {
      // Data the code reads or writes takes one name wherever it appears,
      // as decompiled C names it: the width of those accesses, or unknown
      // where they differ.
      if (const auto sized = dataNamePrefix(sizeKeywordOf(*width));
          !sized.empty())
        prefix = std::string(sized);
    } else if (use == NameUse::Data) {
      if (const auto sized = dataNamePrefix(sizeKeyword); !sized.empty())
        prefix = std::string(sized);
    }
    return {prefix + upperHex(address), ListingRole::DummyDataName, address};
  }

  static bool isMarkedUnwindEncoding(std::string_view encoding) {
#define NEVERD_MARKED_UNWIND_ENCODING(Spelling)                                \
  if (encoding == Spelling)                                                    \
    return true;
#include "ListingVocabulary.def"
    return false;
  }

  /// A data slot the loader relocated to hold a pointer.
  struct PointerSlot {
    std::uint64_t slot = 0, target = 0;
  };
  std::optional<PointerSlot> pointerAt(std::uint64_t address) const {
    neverd_va_t slot = 0, target = 0;
    if (!pointerAtQuery || !pointerAtQuery(session, address, &slot, &target))
      return std::nullopt;
    return PointerSlot{slot, target};
  }
  bool isPointerSlot(std::uint64_t address) const {
    const auto pointer = pointerAt(address);
    return pointer && pointer->slot == address;
  }

  /// The marked unwind frame that covers \p address: every DWARF frame, and
  /// a frame of another format that names a handler.
  std::optional<UnwindMark> unwindAt(std::uint64_t address) {
    if (!unwindFrame)
      return std::nullopt;
    const auto frame = takeJson(unwindFrame(session, address));
    if (!frame.is_object())
      return std::nullopt;
    UnwindMark mark;
    mark.begin = jsonAddress(frame.value("begin", Json()));
    mark.end = jsonAddress(frame.value("end", Json()));
    mark.personality = frame.value("personality", std::string());
    if (mark.end <= mark.begin ||
        (!isMarkedUnwindEncoding(frame.value("encoding", std::string())) &&
         mark.personality.empty()))
      return std::nullopt;
    return mark;
  }

  /// Whether the instruction at \p address in function \p f returns.
  bool returnsAt(int f, std::uint64_t address) {
    const auto &body = decode(f);
    if (!body.instructionIndex.empty()) {
      const auto &instructions = body.instructionIndex;
      const auto it = std::lower_bound(
          instructions.begin(), instructions.end(), address,
          [](const auto &i, std::uint64_t value) { return i.address < value; });
      return it != instructions.end() && it->address == address &&
             it->flow == Flow::Return;
    }
    const auto &instructions = body.instructions;
    const auto it =
        std::lower_bound(instructions.begin(), instructions.end(), address,
                         [](const Instruction &i, std::uint64_t value) {
                           return i.address < value;
                         });
    return it != instructions.end() && it->address == address &&
           it->flow == Flow::Return;
  }

  std::string locationText(std::uint64_t address) {
    if (metadataAt(address)) {
      const auto region = regionIndex(address);
      return (region < 0 ? "?" : regions[region].name) + ":" +
             upperHex(address, addressDigits);
    }
    if (const int f = functionIndexCoarse(address); f >= 0) {
      // A chunk's code reads as its function's, before or after the entry.
      const auto &function = ownerOf(f);
      if (address == function.entry)
        return function.name;
      return address > function.entry
                 ? function.name + "+" + upperHex(address - function.entry)
                 : function.name + "-" + upperHex(function.entry - address);
    }
    const int region = regionIndex(address);
    if (region < 0)
      return "?:" + upperHex(address, addressDigits);
    // A named or referenced item reads by its name, like `.got:off_AC5AC0`
    // or `.rodata:jpt_16328`.
    if (dataNames.contains(address) || slots.contains(address) ||
        switchTables.contains(address) ||
        (isPointerSlot(address) &&
         referencesTo(address).first != referencesTo(address).second))
      return regions[region].name + ":" +
             nameOf(address, NameUse::Data, {}).text;
    return regions[region].name + ":" + upperHex(address, addressDigits);
  }

  std::pair<std::vector<Reference>::const_iterator,
            std::vector<Reference>::const_iterator>
  referencesTo(std::uint64_t address) const {
    return referenceIndex.to(address);
  }

  //===--------------------------------------------------------------------===//
  // Line formatting
  //===--------------------------------------------------------------------===//

  AddressClass classOf(const Item &item) const {
    switch (item.kind) {
    case ItemKind::Instruction:
      if (item.function < 0)
        return AddressClass::Instruction;
      return functions[item.function].thunk     ? AddressClass::External
             : functions[item.function].library ? AddressClass::LibraryFunction
                                                : AddressClass::RegularFunction;
    case ItemKind::Byte:
    case ItemKind::Repeat:
      return AddressClass::Unexplored;
    case ItemKind::Slot:
      return AddressClass::External;
    case ItemKind::String:
    case ItemKind::Align:
    case ItemKind::Uninitialized:
    case ItemKind::Pointer:
    case ItemKind::SwitchEntry:
    case ItemKind::SwitchIndex:
    case ItemKind::Data:
    case ItemKind::Metadata:
      return AddressClass::Data;
    }
    return AddressClass::Unexplored;
  }

  std::string prefixOf(std::uint64_t address, int region) const {
    return regions[region].name + ":" + upperHex(address, addressDigits);
  }

  StyledText lead(std::size_t width) const {
    StyledText text;
    if (width)
      text.append(std::string(width, ' '), ListingRole::Plain);
    return text;
  }

  void appendComment(StyledText &text, std::string_view comment,
                     ListingRole role, std::size_t base) {
    if (comment.empty())
      return;
    text.padTo(base + ::neverd::limits::worker_config::kListingCommentColumn);
    text.append("; ", role);
    text.append(comment, role);
  }

  /// "CODE XREF: sub_X+1A↑j" lines for references to \p address: code
  /// references first, then data references, each group under its heading.
  std::vector<StyledText> xrefComments(std::uint64_t address) {
    std::vector<StyledText> result;
    auto [begin, end] = referencesTo(address);
    std::size_t virtualTotal = 0;
    const auto virtualRows = virtualReferences.page(
        address, true, 0, ::neverd::limits::worker::kListingMaxXrefLines,
        virtualTotal);
    if (begin == end && virtualRows.empty())
      return result;
    const auto total = static_cast<std::size_t>(end - begin) + virtualTotal;
    for (const bool code : {true, false}) {
      bool heading = true;
      for (auto it = begin;
           it != end &&
           result.size() < ::neverd::limits::worker::kListingMaxXrefLines;
           ++it) {
        if (isCodeRef(it->kind) != code)
          continue;
        StyledText line;
        if (heading)
          line.append(code ? "CODE XREF: " : "DATA XREF: ", ListingRole::Xref);
        heading = false;
        line.append(locationText(it->from), ListingRole::Xref, it->from);
        line.append(it->from < address ? "↑" : "↓", ListingRole::Xref);
        line.append(std::string(1, refKindLetter(it->kind)), ListingRole::Xref);
        result.push_back(std::move(line));
      }
    }
    for (const auto &row : virtualRows) {
      if (result.size() >= ::neverd::limits::worker::kListingMaxXrefLines)
        break;
      const auto from = jsonAddress(row.at("from"));
      StyledText line;
      line.append(row.at("kind") == "vcall" ? "VIRTUAL XREF: "
                                            : "VIRTUAL SLOT XREF: ",
                  ListingRole::Xref);
      line.append(locationText(from), ListingRole::Xref, from);
      line.append(from < address ? "↑v" : "↓v", ListingRole::Xref);
      result.push_back(std::move(line));
    }
    if (total > result.size())
      result.back().append(" ...", ListingRole::Xref);
    return result;
  }

  void addLine(std::vector<Line> &out, const Item &item, std::uint64_t address,
               const char *kind, StyledText text,
               std::optional<std::uint64_t> target = std::nullopt) {
    Line line;
    line.item = item.start;
    line.itemSize = item.size;
    line.address = address;
    line.sub = 0;
    line.cls = classOf(item);
    line.function = item.function;
    line.kind = kind;
    line.text = std::move(text);
    line.target = target;
    out.push_back(std::move(line));
  }

  /// Name-column text followed by xref comments on continuation lines.
  void addNamedLine(std::vector<Line> &out, const Item &item, std::size_t base,
                    StyledText head, std::uint64_t address, const char *kind) {
    auto xrefs = xrefComments(address);
    if (!xrefs.empty()) {
      head.padTo(base + ::neverd::limits::worker_config::kListingCommentColumn);
      head.append("; ", ListingRole::Xref);
      head.append(xrefs.front());
    }
    addLine(out, item, item.start, kind, std::move(head));
    for (std::size_t i = 1; i < xrefs.size(); ++i) {
      StyledText more = lead(base);
      more.padTo(base + ::neverd::limits::worker_config::kListingCommentColumn);
      more.append("; ", ListingRole::Xref);
      more.append(xrefs[i]);
      addLine(out, item, item.start, "xref", std::move(more));
    }
  }

  std::string segmentDirectiveName(const Region &region) const {
    std::string name = region.name;
    for (auto &c : name)
      if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_')
        c = '_';
    return name;
  }

  void segmentHeader(std::vector<Line> &out, const Item &item,
                     std::size_t base) {
    const Region &region = regions[item.region];
    addLine(out, item, item.start, "separator", [&] {
      auto t = lead(
          base ? base - ::neverd::limits::worker_config::kListingNameColumnWidth
               : 0);
      t.append(SegmentRule, ListingRole::Separator);
      return t;
    }());
    addLine(out, item, item.start, "blank", {});
    const bool uninitialized = region.initializedEnd == region.start;
    StyledText type;
    type.append("; Segment type: ", ListingRole::AutoComment);
    type.append(region.exec       ? "Pure code"
                : uninitialized   ? "Uninitialized"
                : slotsIn(region) ? "Externs"
                                  : "Pure data",
                ListingRole::AutoComment);
    addLine(out, item, item.start, "comment", std::move(type));
    std::string permissions;
    for (const auto &[present, word] :
         {std::pair{region.read, "Read"}, std::pair{region.write, "Write"},
          std::pair{region.exec, "Execute"}})
      if (present)
        permissions += (permissions.empty() ? "" : "/") + std::string(word);
    StyledText access;
    access.append("; Segment permissions: ", ListingRole::AutoComment);
    access.append(permissions.empty() ? "None" : permissions,
                  ListingRole::AutoComment);
    addLine(out, item, item.start, "comment", std::move(access));
    // A registered ISA has logical PCs and a code region, not a native
    // segment model, pointer width or assembler calling convention.
    if (processorImage) {
      StyledText processor;
      processor.append("; Processor: ", ListingRole::AutoComment);
      processor.append(region.name, ListingRole::SegmentName);
      addLine(out, item, item.start, "comment", std::move(processor));
      return;
    }
    StyledText directive;
    directive.append(segmentDirectiveName(region), ListingRole::SegmentName);
    directive.padTo(::neverd::limits::worker_config::kListingNameColumnWidth);
    directive.append("segment ", ListingRole::Directive);
    std::string_view alignment;
#define NEVERD_SEGMENT_ALIGNMENT(Bytes, Spelling)                              \
  if (alignment.empty() && region.alignment >= Bytes)                          \
    alignment = Spelling;
#include "ListingVocabulary.def"
    directive.append(std::string(alignment), ListingRole::Directive);
    directive.append(" public '", ListingRole::Directive);
    directive.append(region.exec     ? "CODE"
                     : uninitialized ? "BSS"
                     : region.write  ? "DATA"
                                     : "CONST",
                     ListingRole::Directive);
    directive.append(wide ? "' use64" : "' use32", ListingRole::Directive);
    addLine(out, item, item.start, "directive", std::move(directive));
    if (dialect != OperandDialect::X86)
      return;
    // The segment registers the code assumes; data states only its origin.
    const auto assume = [&](std::string text) {
      StyledText line = lead(base);
      line.append("assume ", ListingRole::Directive);
      line.append(text, ListingRole::Directive);
      addLine(out, item, item.start, "directive", std::move(line));
    };
    assume("cs:" + segmentDirectiveName(region));
    if (region.start) {
      StyledText origin = lead(base);
      origin.append(";org ", ListingRole::AutoComment);
      origin.append(x86Number(region.start), ListingRole::AutoComment);
      addLine(out, item, item.start, "comment", std::move(origin));
    }
    if (region.exec)
      assume(SegmentRegistersLead + dataSegmentName() + SegmentRegistersTail);
  }

  /// The data segment register's assumed segment: the data section's, or
  /// nothing without one.
  std::string dataSegmentName() const {
    for (const auto &region : regions)
      if (region.name == DataSectionName)
        return segmentDirectiveName(region);
    return "nothing";
  }
  bool slotsIn(const Region &region) const {
    for (const auto &entry : slots)
      if (entry.first >= region.start && entry.first < region.end)
        return true;
    return false;
  }

  /// Opcode bytes column of \p width characters, or blanks.
  StyledText opcodeColumn(const Instruction &instruction,
                          std::size_t width) const {
    StyledText column;
    if (!width)
      return column;
    std::string spelled;
    const std::size_t count = instruction.bytes.size() / 2;
    const std::size_t shown =
        std::min<std::size_t>(count, static_cast<std::size_t>(opcodeBytes));
    for (std::size_t i = 0; i < shown; ++i) {
      spelled += static_cast<char>(std::toupper(instruction.bytes[2 * i]));
      spelled += static_cast<char>(std::toupper(instruction.bytes[2 * i + 1]));
      spelled += i + 1 == shown && count > shown ? '+' : ' ';
    }
    column.append(spelled, ListingRole::OpcodeBytes);
    column.padTo(width);
    return column;
  }

  StyledText instructionText(const Instruction &instruction, std::size_t base,
                             StyledText text = {},
                             const DecodedFunction *body = nullptr) {
    text.padTo(base);
    const auto classic = classicInstruction(
        dialect, instruction.mnemonic, instruction.operands, instruction.bytes);
    // Control transfers get their own role, like a source editor's control
    // keywords.
    text.append(classic.mnemonic, instruction.flow == Flow::None
                                      ? ListingRole::Mnemonic
                                      : ListingRole::FlowMnemonic);
    OperandFacts facts;
    facts.dialect = dialect;
    // Without its prefixes (`rep movsb`).
    const auto space = classic.mnemonic.rfind(' ');
    facts.mnemonic = std::string_view(classic.mnemonic)
                         .substr(space == std::string::npos ? 0 : space + 1);
    facts.address = instruction.address;
    facts.size = instruction.size;
    facts.wide = wide;
    facts.flow = flowName(instruction.flow);
    facts.target = instruction.target;
    facts.bytes = instruction.bytes;
    facts.operandBits = &instruction.operandBits;
    if (const auto formats = numberFormats.find(instruction.address);
        formats != numberFormats.end())
      facts.numberFormats = &formats->second;
    std::vector<NumberFormat> mappedFormats;
    std::vector<unsigned> mappedBits;
    if (!classic.operandIndices.empty()) {
      for (auto index : classic.operandIndices)
        mappedBits.push_back(index < instruction.operandBits.size()
                                 ? instruction.operandBits[index]
                                 : 0);
      facts.operandBits = &mappedBits;
    }
    if (facts.numberFormats && !classic.operandIndices.empty()) {
      for (auto index : classic.operandIndices)
        mappedFormats.push_back(index < facts.numberFormats->size()
                                    ? (*facts.numberFormats)[index]
                                    : NumberFormat{});
      facts.numberFormats = &mappedFormats;
    }
    OperandFacts::EnumNamer enums =
        [this](std::string_view type, std::uint64_t value, unsigned bits,
               bool flags) -> std::optional<std::string> {
      using FormatEnum = const char *(*)(neverd_session_t, const char *,
                                         const char *, unsigned, int);
      const auto key = std::make_tuple(std::string(type), value, bits, flags);
      if (const auto found = enumValues.find(key); found != enumValues.end())
        return found->second;
      const auto format = engineSymbol<FormatEnum>("neverd_enum_value_json");
      if (!format)
        return {};
      const auto reply =
          takeJson(format(session, std::string(type).c_str(),
                          hexAddress(value).c_str(), bits, flags));
      const auto text = reply.is_object()
                            ? std::optional(reply.value("text", std::string()))
                            : std::nullopt;
      if (enumValues.size() >=
          ::neverd::limits::worker::
              kListingInstructionTextEnumsEnumValuesSizeLimit)
        enumValues.clear();
      enumValues.emplace(key, text);
      return text;
    };
    facts.enums = &enums;
    if (structNamer)
      facts.structs = &structNamer;
    FrameNamer frame;
    if (body && !body->frame.empty()) {
      frame = [this, body](std::int64_t offset) {
        return frameSlot(*body, offset);
      };
      if (!body->semanticFrame || instruction.frameDelta) {
        facts.frameRegister = body->frameRegister;
        if (instruction.frameDelta)
          facts.frameDepth = body->frameBase - *instruction.frameDelta;
      }
      if (const auto depth = stackDepth(*body, instruction)) {
        facts.stackRegister = body->stackRegister;
        facts.stackDepth = *depth;
      }
      facts.frame = &frame;
    }
    for (const auto &[to, kind] : instruction.refs)
      facts.references.push_back(to);
    if (const auto table = switchLoadOperands.find(instruction.address);
        table != switchLoadOperands.end())
      facts.imageRelative = table->second;
    if (!classic.operands.empty()) {
      text.padTo(base + ::neverd::limits::worker_config::kListingMnemonicWidth);
      text.append(formatOperands(
          classic.operands, facts,
          [this](std::uint64_t address, NameUse use, std::string_view size) {
            return nameOf(address, use, size);
          }));
    }
    return text;
  }

  const Instruction &instructionOf(const Item &item) {
    if (item.pagedCode) {
      const auto &body = decode(item.function);
      const auto find = [&](const auto &instructions) {
        return std::lower_bound(instructions.begin(), instructions.end(),
                                item.start,
                                [](const Instruction &i, std::uint64_t value) {
                                  return i.address < value;
                                });
      };
      auto at = find(body.instructionPage);
      if (at == body.instructionPage.end() || at->address != item.start) {
        const auto cursor = std::upper_bound(
            body.pageCursors.begin(), body.pageCursors.end(), item.start,
            [](std::uint64_t value, const auto &page) {
              return value < page.first;
            });
        if (cursor == body.pageCursors.begin())
          throw Error("analysis_failed", "Missing recovered instruction page");
        const auto page = recoveredPage(ownerOf(item.function).entry,
                                        std::prev(cursor)->second);
        if (!page.is_object() || !page.contains("instructions"))
          throw Error("analysis_failed",
                      "Recovered instruction page unavailable");
        body.instructionPage = instructionRows(page.at("instructions"));
        at = find(body.instructionPage);
      }
      if (at == body.instructionPage.end() || at->address != item.start ||
          at->size != item.size)
        throw Error("analysis_failed", "Recovered instruction page changed");
      return *at;
    }
    if (!item.userCode && !item.looseCode)
      return decode(item.function).instructions[item.index];
    // P can subsequently give this code a function. Reuse the matching
    // instruction's tracked stack/frame facts once it has an owner.
    if (item.function >= 0) {
      const auto &body = decode(item.function);
      const auto instruction = std::lower_bound(
          body.instructions.begin(), body.instructions.end(), item.start,
          [](const Instruction &i, std::uint64_t address) {
            return i.address < address;
          });
      if (instruction != body.instructions.end() &&
          instruction->address == item.start && instruction->size == item.size)
        return *instruction;
    }
    auto it = userInstructions.find(item.start);
    if (it == userInstructions.end()) {
      auto instructions = disassemble(item.start, 1);
      if (instructions.empty() || instructions.front().address != item.start ||
          instructions.front().size != item.size)
        throw Error("invalid_request", "Cannot decode the defined code at " +
                                           hexAddress(item.start));
      it = userInstructions.emplace(item.start, std::move(instructions.front()))
               .first;
    }
    return it->second;
  }

  void instructionLines(std::vector<Line> &out, const Item &item,
                        std::size_t base) {
    const Function standalone;
    const DecodedFunction standaloneBody;
    const Function &function =
        item.function >= 0 ? functions[item.function] : standalone;
    const DecodedFunction &body =
        item.function >= 0 ? decode(item.function) : standaloneBody;
    const Instruction &instruction = instructionOf(item);
    const bool remote = item.function >= 0 && !function.chunkOf &&
                        (item.start < function.entry || item.start >= body.end);
    bool remoteStart = false;
    bool remoteEnd = false;
    if (remote) {
      const auto markEnds = [&](const auto &instructions) {
        const auto at = std::lower_bound(
            instructions.begin(), instructions.end(), item.start,
            [](const auto &i, std::uint64_t address) {
              return i.address < address;
            });
        if (at != instructions.end() && at->address == item.start) {
          remoteStart =
              at == instructions.begin() ||
              std::prev(at)->address + std::prev(at)->size != item.start ||
              item.start == body.end;
          remoteEnd = std::next(at) == instructions.end() ||
                      std::next(at)->address != item.start + item.size ||
                      item.start + item.size == function.entry;
        }
      };
      if (body.instructionIndex.empty())
        markEnds(body.instructions);
      else
        markEnds(body.instructionIndex);
    }
    if ((function.chunkOf && item.start == function.entry) || remoteStart) {
      // A chunk opens with its function's name, then its label; the code
      // before it brings the rule a jump or return ends with.
      const auto &owner = ownerOf(item.function);
      StyledText open =
          lead(base - ::neverd::limits::worker_config::kListingNameColumnWidth);
      open.append(ChunkStartLead, ListingRole::AutoComment);
      open.append(owner.name, ListingRole::CodeName, owner.entry);
      addLine(out, item, item.start, "comment", std::move(open));
      addLine(out, item, item.start, "blank", {});
      StyledText label =
          lead(base - ::neverd::limits::worker_config::kListingNameColumnWidth);
      label.append(nameOf(item.start, NameUse::Transfer, {}).text,
                   ListingRole::Label, item.start);
      label.append(":", ListingRole::Punctuation);
      addNamedLine(out, item,
                   base -
                       ::neverd::limits::worker_config::kListingNameColumnWidth,
                   std::move(label), item.start, "label");
    } else if (item.function >= 0 && item.start == function.entry) {
      // Function header: a rule, the attribute block (each ends with a blank
      // line), exports and the proc line with references.
      addLine(out, item, item.start, "blank", {});
      StyledText rule =
          lead(base - ::neverd::limits::worker_config::kListingNameColumnWidth);
      rule.append(SubroutineRule, ListingRole::Separator);
      addLine(out, item, item.start, "separator", std::move(rule));
      addLine(out, item, item.start, "blank", {});
      std::string attributes;
      for (const auto &[present, spelling] :
           {std::pair{function.library, LibraryAttribute},
            std::pair{function.thunk, ThunkAttribute},
            std::pair{!body.frameRegister.empty(), FrameAttribute}})
        if (present)
          attributes += (attributes.empty() ? "" : " ") + std::string(spelling);
      if (!attributes.empty()) {
        StyledText line = lead(
            base - ::neverd::limits::worker_config::kListingNameColumnWidth);
        line.append(AttributesLead + attributes, ListingRole::AutoComment);
        addLine(out, item, item.start, "comment", std::move(line));
      }
      if (!body.recoveryError.empty()) {
        StyledText line = lead(
            base - ::neverd::limits::worker_config::kListingNameColumnWidth);
        line.append("; Linear disassembly; control-flow recovery failed: " +
                        body.recoveryError,
                    ListingRole::AutoComment);
        addLine(out, item, item.start, "comment", std::move(line));
      }
      addLine(out, item, item.start, "blank", {});
      // A mangled name reads demangled above, where a classic listing puts
      // the prototype.
      auto prototype = function.prototype;
      if (!function.prototypeName.empty())
        if (const auto at = prototype.find(function.prototypeName + "(");
            at != std::string::npos)
          prototype.replace(at, function.prototypeName.size(), function.name);
      if (prototype.empty())
        prototype = demangledName(function.name);
      if (!prototype.empty()) {
        StyledText line = lead(
            base - ::neverd::limits::worker_config::kListingNameColumnWidth);
        line.append("; " + prototype, ListingRole::AutoComment);
        addLine(out, item, item.start, "comment", std::move(line));
      }
      // The entry point is public like every export.
      if (!processorImage &&
          (function.exported || function.entry == imageEntry ||
           runtimeEntries.contains(function.entry))) {
        StyledText publicLine = lead(base);
        publicLine.append("public ", ListingRole::Directive);
        publicLine.append(function.name, ListingRole::CodeName, function.entry);
        addLine(out, item, item.start, "directive", std::move(publicLine));
      }
      StyledText head =
          lead(base - ::neverd::limits::worker_config::kListingNameColumnWidth);
      head.append(function.name,
                  function.library ? ListingRole::LibraryName
                                   : ListingRole::CodeName,
                  function.entry);
      if (processorImage)
        head.append(":", ListingRole::Punctuation);
      else {
        head.padTo(base);
        head.append("proc near", ListingRole::Directive);
      }
      addNamedLine(out, item,
                   base -
                       ::neverd::limits::worker_config::kListingNameColumnWidth,
                   std::move(head), item.start, "header");
      if (!body.frame.empty()) {
        addLine(out, item, item.start, "blank", {});
        for (const auto &[offset, size] : body.frame) {
          StyledText line = lead(
              base - ::neverd::limits::worker_config::kListingNameColumnWidth);
          line.append(frameName(body, offset), ListingRole::Plain);
          line.padTo(base);
          line.append("= ", ListingRole::Punctuation);
          line.append(std::string(x86SizeKeyword(size)) + " ptr",
                      ListingRole::Keyword);
          // Offsets align on their sign: `-30h`, ` 10h`.
          line.append(offset < 0 ? " -" : "  ", ListingRole::Punctuation);
          line.append(x86Number(static_cast<std::uint64_t>(
                          offset < 0 ? -offset : offset)),
                      ListingRole::Number);
          addLine(out, item, item.start, "frame", std::move(line));
        }
        addLine(out, item, item.start, "blank", {});
      }
    } else if (body.labels.contains(item.start) ||
               (item.userCode && dataNames.contains(item.start))) {
      addLine(out, item, item.start, "blank", {});
      StyledText label =
          lead(base - ::neverd::limits::worker_config::kListingNameColumnWidth);
      label.append(nameOf(item.start, NameUse::Transfer, {}).text,
                   ListingRole::Label, item.start);
      label.append(":", ListingRole::Punctuation);
      addNamedLine(out, item,
                   base -
                       ::neverd::limits::worker_config::kListingNameColumnWidth,
                   std::move(label), item.start, "label");
    }
    if (body.unwind && body.unwind->begin == item.start) {
      StyledText open =
          lead(base - ::neverd::limits::worker_config::kListingNameColumnWidth);
      open.append(body.unwind->personality.empty()
                      ? std::string(UnwindOpen)
                      : std::string(UnwindOpen) + " // " +
                            body.unwind->personality,
                  ListingRole::AutoComment);
      addLine(out, item, item.start, "comment", std::move(open));
    }
    StyledText text = instructionText(
        instruction, base,
        opcodeColumn(
            instruction,
            base - ::neverd::limits::worker_config::kListingNameColumnWidth),
        item.pagedCode ? nullptr : &body);
    const auto comment =
        takeString(neverd_annotation_get(session, instruction.address));
    appendComment(text, comment, ListingRole::Comment,
                  base -
                      ::neverd::limits::worker_config::kListingNameColumnWidth);
    // Without a comment of its own, an instruction marks a switch's bounds
    // check, table load or dispatch, or quotes the string it refers to.
    const auto switchComment = [&]() -> std::string {
      const auto cases = [&](const SwitchTable &table) {
        return std::string(SwitchCasesLead) + std::to_string(table.entries) +
               std::string(SwitchCasesTail);
      };
      // The cases go on the compare of the bounds check, else where the
      // table is read: with no load of its own, at the dispatch.
      if (const auto guard = switchGuards.find(instruction.address);
          guard != switchGuards.end())
        return cases(switches[guard->second]);
      const auto load = switchLoads.find(instruction.address);
      const auto jump = switchJumps.find(instruction.address);
      if (load != switchLoads.end() || jump != switchJumps.end()) {
        const auto &table =
            switches[load != switchLoads.end() ? load->second : jump->second];
        const bool separateLoad = table.load && *table.load != table.jump;
        if (jump != switchJumps.end() && (table.guard || separateLoad))
          return std::string(SwitchJumpComment);
        if (!table.guard)
          return cases(table);
      }
      // A case's code names its switch and the cases it serves, and a
      // branch to it repeats that, as a classic listing repeats a location's
      // comment where code refers to it.
      if (auto mark = switchTargetComment(instruction.address); !mark.empty())
        return mark;
      if (instruction.target && (instruction.flow == Flow::Jump ||
                                 instruction.flow == Flow::CondJump))
        return switchTargetComment(*instruction.target);
      return {};
    };
    // What an instruction transfers to or refers to first, read demangled
    // when its name is mangled.
    const auto demangledOperand = [&]() -> std::string {
      std::optional<std::uint64_t> to = instruction.target;
      if (!to && !instruction.refs.empty())
        to = instruction.refs.front().first;
      if (!to)
        return {};
      return demangledName(nameOf(*to, NameUse::Transfer, {}).text);
    };
    if (comment.empty()) {
      if (const auto marked = switchComment(); !marked.empty()) {
        appendComment(
            text, marked, ListingRole::AutoComment,
            base - ::neverd::limits::worker_config::kListingNameColumnWidth);
      } else if (const auto readable = demangledOperand(); !readable.empty()) {
        appendComment(
            text, readable, ListingRole::AutoComment,
            base - ::neverd::limits::worker_config::kListingNameColumnWidth);
      } else {
        for (const auto &[to, kind] : instruction.refs)
          if (const auto *string = stringAt(to);
              string && string->address == to) {
            appendComment(
                text, quoteString(string->value), ListingRole::AutoComment,
                base -
                    ::neverd::limits::worker_config::kListingNameColumnWidth);
            break;
          }
      }
    }
    std::optional<std::uint64_t> target = instruction.target;
    if (!target && instruction.refs.size() == 1)
      target = instruction.refs.front().first;
    addLine(out, item, item.start, "insn", std::move(text), target);
    out.back().flow = std::string(flowName(instruction.flow));
    const std::uint64_t next = item.start + item.size;
    if (body.unwind && body.unwind->end > item.start &&
        body.unwind->end <= next) {
      StyledText close =
          lead(base - ::neverd::limits::worker_config::kListingNameColumnWidth);
      close.append(UnwindClose + upperHex(body.unwind->begin),
                   ListingRole::AutoComment);
      addLine(out, item, item.start, "comment", std::move(close));
    }
    if (item.function >= 0 && ((item.start >= function.entry &&
                                item.start < body.end && next >= body.end) ||
                               remoteEnd)) {
      // The footer belongs to the last instruction.  Code that no function
      // owns, padding or data follows a rule; a function brings its own.
      StyledText end =
          lead(base - ::neverd::limits::worker_config::kListingNameColumnWidth);
      if (function.chunkOf || remote) {
        const auto &owner = ownerOf(item.function);
        end.append(ChunkEndLead, ListingRole::AutoComment);
        end.append(owner.name, ListingRole::CodeName, owner.entry);
        addLine(out, item, item.start, "footer", std::move(end));
      } else if (!processorImage) {
        end.append(function.name, ListingRole::CodeName, function.entry);
        end.padTo(base);
        end.append("endp", ListingRole::Directive);
        addLine(out, item, item.start, "footer", std::move(end));
        addLine(out, item, item.start, "blank", {});
      }
      if (next < regions[item.region].end && !functionAtEntry(next)) {
        StyledText rule = lead(
            base - ::neverd::limits::worker_config::kListingNameColumnWidth);
        rule.append(SeparatorRule, ListingRole::Separator);
        addLine(out, item, item.start, "separator", std::move(rule));
      }
    } else if (!fallsThrough(instruction.flow)) {
      StyledText rule =
          lead(base - ::neverd::limits::worker_config::kListingNameColumnWidth);
      rule.append(SeparatorRule, ListingRole::Separator);
      addLine(out, item, item.start + item.size, "separator", std::move(rule));
    }
  }

  void dataLines(std::vector<Line> &out, const Item &item, std::size_t base) {
    const std::size_t nameBase =
        base - ::neverd::limits::worker_config::kListingNameColumnWidth;
    StyledText head = lead(nameBase);
    std::optional<std::uint64_t> target;
    std::string comment;
    const auto named = [&](ListingRole role) {
      const auto name = nameOf(item.start, NameUse::Data, {});
      const bool referenced = [&] {
        auto [b, e] = referencesTo(item.start);
        return b != e;
      }();
      if (role == ListingRole::Plain && !referenced &&
          !dataNames.contains(item.start))
        return;
      head.append(name.text, name.role, item.start);
    };
    switch (item.kind) {
    case ItemKind::Metadata: {
      const auto &record = *metadataAt(item.start);
      named(ListingRole::Plain);
      head.padTo(base);
      head.append(record.type, ListingRole::Keyword);
      head.append(" <", ListingRole::Punctuation);
      for (const auto &field : record.fields) {
        if (&field != &record.fields.front())
          head.append(", ", ListingRole::Punctuation);
        head.append("rva ", ListingRole::Keyword);
        const auto name = nameOf(field.target, NameUse::Address, {});
        head.append(name.text.empty() ? hexAddress(field.target) : name.text,
                    name.role, field.target);
      }
      head.append(">", ListingRole::Punctuation);
      break;
    }
    case ItemKind::Repeat: {
      named(ListingRole::Plain);
      head.padTo(base);
      head.append("db ", ListingRole::Directive);
      head.append(x86Number(item.size), ListingRole::Number);
      head.append(" dup(", ListingRole::Directive);
      unsigned char value = 0;
      neverd_read_bytes(session, item.start, &value, 1);
      head.append(x86Number(value), ListingRole::Number);
      head.append(")", ListingRole::Punctuation);
      break;
    }
    case ItemKind::Byte: {
      named(ListingRole::Plain);
      head.padTo(base);
      head.append("db", ListingRole::Directive);
      unsigned char value = 0;
      const bool mapped =
          neverd_read_bytes(session, item.start, &value, 1) == 1;
      head.padTo(base + 4);
      head.append(mapped ? x86Number(value) : std::string("?"),
                  ListingRole::Number);
      if (mapped && value >= 0x20 && value < 0x7f)
        comment = std::string(1, static_cast<char>(value));
      break;
    }
    case ItemKind::String: {
      const auto &string = strings[item.index];
      const auto spelling = encodingSpelling(string);
      if (spelling.empty()) {
        head.append(string.name, ListingRole::DummyDataName, item.start);
        head.padTo(base);
        head.append("db", ListingRole::Directive);
        head.padTo(base + 3);
      } else {
        // A string in another encoding names it on its own line, under a
        // label: `text "UTF-16LE", 'Wide',0`.
        StyledText label = lead(nameBase);
        label.append(string.name, ListingRole::DummyDataName, item.start);
        label.append(":", ListingRole::Punctuation);
        addNamedLine(out, item, nameBase, std::move(label), item.start,
                     "label");
        head.padTo(base);
        head.append("text ", ListingRole::Directive);
        head.append("\"" + std::string(spelling) + "\", ", ListingRole::String);
        head.append(
            escapeString(string.value,
                         ::neverd::limits::worker::kListingMaxStringDisplay),
            ListingRole::String);
        appendComment(head,
                      takeString(neverd_annotation_get(session, item.start)),
                      ListingRole::Comment, nameBase);
        addLine(out, item, item.start, "data", std::move(head));
        return;
      }
      head.append(
          escapeString(string.value,
                       ::neverd::limits::worker::kListingMaxStringDisplay),
          ListingRole::String);
      break;
    }
    case ItemKind::Slot: {
      const auto &slot = slots.at(item.start);
      head.append(slot.label, ListingRole::ImportName, item.start);
      head.padTo(base);
      head.append(pointerSize == 8 ? "dq" : "dd", ListingRole::Directive);
      head.padTo(base + 3);
      head.append("offset ", ListingRole::Keyword);
      head.append(slot.name, ListingRole::ImportName);
      if (!slot.module.empty())
        comment = slot.module;
      break;
    }
    case ItemKind::Pointer: {
      named(ListingRole::Plain);
      head.padTo(base);
      head.append(pointerSize == 8 ? "dq" : "dd", ListingRole::Directive);
      head.padTo(base + 3);
      head.append("offset ", ListingRole::Keyword);
      const auto to = pointerAt(item.start)->target;
      if (const auto name = nameOf(to, NameUse::Address, {});
          !name.text.empty())
        head.append(name.text, name.role, name.address);
      else
        head.append(dialect == OperandDialect::X86 ? x86Number(to)
                                                   : hexAddress(to),
                    ListingRole::Number);
      target = to;
      // A pointer to a string quotes it.
      if (const auto *string = stringAt(to); string && string->address == to)
        comment = quoteString(string->value);
      break;
    }
    case ItemKind::SwitchEntry: {
      // dd offset loc_164C0 - 27444h, as the engine verified every slot
      // stores its target.
      const SwitchSlot &slot = switchSlots[item.index];
      const SwitchTable &table = switches[slot.table];
      // The table is named whether or not an instruction names it.
      if (slot.address == table.table) {
        const auto name = nameOf(item.start, NameUse::Data, {});
        head.append(name.text, name.role, item.start);
      } else {
        named(ListingRole::Plain);
      }
      head.padTo(base);
      head.append(dataDirective(table.entrySize), ListingRole::Directive);
      head.padTo(base + 3);
      head.append(table.form == "image_relative" ? ImageRelativeKeyword
                                                 : std::string_view("offset "),
                  ListingRole::Keyword);
      if (const auto name = nameOf(slot.target, NameUse::Address, {});
          !name.text.empty())
        head.append(name.text, name.role, name.address);
      else
        head.append(dialect == OperandDialect::X86 ? x86Number(slot.target)
                                                   : hexAddress(slot.target),
                    ListingRole::Number);
      if (table.form == "table_relative") {
        head.append(" - ", ListingRole::Punctuation);
        head.append(dialect == OperandDialect::X86 ? x86Number(*table.table)
                                                   : hexAddress(*table.table),
                    ListingRole::Number);
      }
      target = slot.target;
      if (slot.address == table.table)
        comment = SwitchTableComment;
      break;
    }
    case ItemKind::SwitchIndex: {
      // db 0, 1, 2, 0: the table slots the cases select, as many a line as
      // a conventional listing groups, aligned on the widest.
      const SwitchIndexRun &run = switchIndexRuns[item.index];
      if (item.start == run.address) {
        const auto name = nameOf(item.start, NameUse::Data, {});
        head.append(name.text, name.role, item.start);
        comment = SwitchIndexComment;
      } else {
        named(ListingRole::Plain);
      }
      head.padTo(base);
      head.append(dataDirective(run.entrySize), ListingRole::Directive);
      head.padTo(base + 3);
      const auto number = [&](std::uint64_t value) {
        return dialect == OperandDialect::X86 ? x86Number(value)
                                              : hexAddress(value);
      };
      std::vector<unsigned char> bytes(item.size);
      const bool mapped = neverd_read_bytes(session, item.start, bytes.data(),
                                            static_cast<int>(bytes.size())) ==
                          static_cast<int>(bytes.size());
      const std::size_t width = number(run.widest).size();
      for (std::uint64_t at = 0; at < item.size; at += run.entrySize) {
        std::uint64_t value = 0;
        for (unsigned i = 0; mapped && i < run.entrySize; ++i)
          value |= std::uint64_t{bytes[at + i]} << (8 * i);
        const auto text = mapped ? number(value) : std::string("?");
        if (at)
          head.append(", ", ListingRole::Punctuation);
        if (text.size() < width)
          head.append(std::string(width - text.size(), ' '),
                      ListingRole::Plain);
        head.append(text, ListingRole::Number);
      }
      break;
    }
    case ItemKind::Data: {
      const auto *array = userItemOverlapping(item.start, 1);
      if (array && array->second.kind == "array") {
        const auto index =
            (item.start - array->first) / array->second.elementSize;
        const auto root = nameOf(array->first, NameUse::Data, {});
        head.append((root.text.empty() ? "array_" + upperHex(array->first)
                                       : root.text) +
                        "[" + std::to_string(index) + "]",
                    ListingRole::DataName, item.start);
        comment = "array element " + std::to_string(index) + " of " +
                  std::to_string(array->second.count);
        if (!array->second.type.empty()) {
          using TypeQuery =
              const char *(*)(neverd_session_t, const char *, const char *);
          const auto query = engineSymbol<TypeQuery>("neverd_local_type_json");
          auto [typeIt, fresh] =
              dataElementTypes.try_emplace(array->second.type);
          if (fresh && query)
            typeIt->second =
                takeJson(query(session, array->second.type.c_str(), nullptr));
          const auto &type = typeIt->second;
          const bool current =
              type.is_object() && jsonCount(type.value("size", Json())) ==
                                      array->second.elementSize;
          comment += current ? "; " + array->second.type
                             : "; stale element type: " + array->second.type;
          if (item.size > 8 || (item.size != 1 && item.size != 2 &&
                                item.size != 4 && item.size != 8)) {
            head.padTo(base);
            head.append(current ? array->second.type : "db",
                        ListingRole::Keyword);
            head.append(" <", ListingRole::Punctuation);
            unsigned char preview[8]{};
            const int shown =
                static_cast<int>(std::min<std::uint64_t>(item.size, 8));
            if (neverd_read_bytes(session, item.start, preview, shown) == shown)
              for (int i = 0; i < shown; ++i)
                head.append(x86Number(preview[i]) + " ", ListingRole::Number);
            head.append("...>", ListingRole::Punctuation);
            comment += "; " + std::to_string(item.size) + " bytes";
            break;
          }
        }
      } else
        named(ListingRole::Plain);
      head.padTo(base);
      head.append(dataDirective(static_cast<unsigned>(item.size)),
                  ListingRole::Directive);
      head.padTo(base + 3);
      unsigned char bytes[8] = {};
      const int size = static_cast<int>(std::min<std::uint64_t>(item.size, 8));
      // Bytes past the region's written part hold no value yet.
      if (item.start < regions[item.region].initializedEnd &&
          neverd_read_bytes(session, item.start, bytes, size) == size) {
        std::uint64_t value = 0;
        for (int i = 0; i < size; ++i)
          value |= static_cast<std::uint64_t>(bytes[i]) << (8 * i);
        head.append(dialect == OperandDialect::X86 ? x86Number(value)
                                                   : hexAddress(value),
                    ListingRole::Number);
      } else {
        head.append("?", ListingRole::Number);
      }
      break;
    }
    case ItemKind::Align:
      head.padTo(base);
      head.append("align ", ListingRole::Directive);
      head.append(dialect == OperandDialect::X86 ? x86Number(item.alignment)
                                                 : hexAddress(item.alignment),
                  ListingRole::Number);
      break;
    case ItemKind::Uninitialized:
      named(ListingRole::Plain);
      head.padTo(base);
      head.append("db", ListingRole::Directive);
      head.padTo(base + 3);
      if (item.size == 1) {
        head.append("?", ListingRole::Number);
      } else {
        head.append(x86Number(item.size), ListingRole::Number);
        head.append(" dup(?)", ListingRole::Directive);
      }
      break;
    case ItemKind::Instruction:
      return;
    }
    // Comments in order: the user's, the references, and the quoted string
    // a pointer shows unless the user commented it.
    struct Comment {
      StyledText text;
      const char *kind;
    };
    std::vector<Comment> comments;
    const auto user = takeString(neverd_annotation_get(session, item.start));
    if (!user.empty()) {
      StyledText text;
      text.append("; ", ListingRole::Comment);
      text.append(user, ListingRole::Comment);
      comments.push_back({std::move(text), "comment"});
    }
    for (auto &xref : xrefComments(item.start)) {
      StyledText text;
      text.append("; ", ListingRole::Xref);
      text.append(xref);
      comments.push_back({std::move(text), "xref"});
    }
    if (user.empty() && !comment.empty()) {
      StyledText text;
      text.append("; ", ListingRole::AutoComment);
      text.append(comment, ListingRole::AutoComment);
      comments.push_back({std::move(text), "comment"});
    }
    // The first comment shares the item's line when the item ends before
    // the comment column; past it, every comment takes a line of its own.
    std::size_t next = 0;
    if (!comments.empty() &&
        head.columns() <
            nameBase + ::neverd::limits::worker_config::kListingCommentColumn) {
      head.padTo(nameBase +
                 ::neverd::limits::worker_config::kListingCommentColumn);
      head.append(comments.front().text);
      next = 1;
    }
    addLine(out, item, item.start, "data", std::move(head), target);
    for (; next < comments.size(); ++next) {
      StyledText line = lead(nameBase);
      line.padTo(nameBase +
                 ::neverd::limits::worker_config::kListingCommentColumn);
      line.append(comments[next].text);
      addLine(out, item, item.start, comments[next].kind, std::move(line));
    }
  }

  std::vector<Line> itemLines(const Item &item) {
    std::vector<Line> lines;
    const std::size_t opcodeWidth =
        opcodeBytes > 0 ? static_cast<std::size_t>(opcodeBytes) * 3 : 0;
    const std::size_t base =
        opcodeWidth + ::neverd::limits::worker_config::kListingNameColumnWidth;
    if (item.start == regions[item.region].start)
      segmentHeader(lines, item, base);
    if (item.kind == ItemKind::Instruction)
      instructionLines(lines, item, base);
    else
      dataLines(lines, item, base);
    if (!processorImage && item.start + item.size >= regions[item.region].end) {
      StyledText ends =
          lead(base - ::neverd::limits::worker_config::kListingNameColumnWidth);
      ends.append(segmentDirectiveName(regions[item.region]),
                  ListingRole::SegmentName);
      ends.padTo(base);
      ends.append("ends", ListingRole::Directive);
      addLine(lines, item, item.start, "directive", std::move(ends));
      addLine(lines, item, item.start, "blank", {});
    }
    for (std::size_t i = 0; i < lines.size(); ++i)
      lines[i].sub = static_cast<std::uint32_t>(i);
    return lines;
  }

  Json lineJson(const Line &line) {
    const int region =
        regionIndex(line.address < regions.back().end ? line.address
                                                      : regions.back().end - 1);
    const int owner = region >= 0 ? region : regionIndex(line.item);
    Json json = {{"item", hexAddress(line.item)},
                 {"item_size", hexAddress(line.itemSize)},
                 {"address", hexAddress(line.address)},
                 {"sub", line.sub},
                 {"cls", static_cast<int>(line.cls)},
                 {"kind", line.kind},
                 {"prefix", prefixOf(line.address, owner >= 0 ? owner : 0)},
                 {"text", line.text.text()},
                 {"spans", spansJson(line.text)}};
    if (line.target)
      json["target"] = hexAddress(*line.target);
    if (!line.flow.empty())
      json["flow"] = line.flow;
    if (line.function >= 0 &&
        static_cast<std::size_t>(line.function) < functions.size()) {
      const auto &function = ownerOf(line.function);
      json["function"] = function.name;
      json["function_address"] = hexAddress(function.entry);
    }
    return json;
  }

  /// lineJson's document, written as text: its keys in the order the
  /// document keeps them.
  void lineText(JsonWriter &out, const Line &line) {
    const int region =
        regionIndex(line.address < regions.back().end ? line.address
                                                      : regions.back().end - 1);
    const int owner = region >= 0 ? region : regionIndex(line.item);
    out.beginObject();
    out.key("address");
    out.address(line.address);
    out.key("cls");
    out.number(std::int64_t(static_cast<int>(line.cls)));
    if (!line.flow.empty()) {
      out.key("flow");
      out.string(line.flow);
    }
    if (line.function >= 0 &&
        static_cast<std::size_t>(line.function) < functions.size()) {
      const auto &function = ownerOf(line.function);
      out.key("function");
      out.string(function.name);
      out.key("function_address");
      out.address(function.entry);
    }
    out.key("item");
    out.address(line.item);
    out.key("item_size");
    out.address(line.itemSize);
    out.key("kind");
    out.string(line.kind);
    out.key("prefix");
    out.string(prefixOf(line.address, owner >= 0 ? owner : 0));
    out.key("spans");
    out.beginArray();
    for (const auto &span : line.text.spans()) {
      out.beginArray();
      out.number(std::uint64_t(span.start));
      out.number(std::uint64_t(span.length));
      out.number(std::int64_t(static_cast<int>(span.role)));
      if (span.address)
        out.address(*span.address);
      out.endArray();
    }
    out.endArray();
    out.key("sub");
    out.number(std::uint64_t(line.sub));
    if (line.target) {
      out.key("target");
      out.address(*line.target);
    }
    out.key("text");
    out.string(line.text.text());
    out.endObject();
  }

  //===--------------------------------------------------------------------===//
  // Reference index
  //===--------------------------------------------------------------------===//

  void indexStep() {
    if (indexState == IndexState::Idle) {
      if (!codeRefs) {
        indexState = IndexState::Unavailable;
        indexError = "This engine does not publish direct references";
        return;
      }
      indexState = IndexState::Building;
      indexCursor = 0;
      indexDone = 0;
      indexTotal = functions.size();
      references.clear();
      referenceIndex.clear();
      accessWidths.clear();
      scanKept = readKeptScan();
      if (scanKept) {
        finishIndex();
        return;
      }
    }
    if (indexState != IndexState::Building)
      return;
    const char *raw = codeRefs(session, *indexCursor, IndexStepFunctions);
    if (!raw) {
      indexState = IndexState::Unavailable;
      indexError = takeString(neverd_last_error(session));
      references.clear();
      return;
    }
    const auto page = takeJson(raw);
    if (const auto rows = page.value("refs", Json()); rows.is_array())
      for (const auto &row : rows) {
        // A read or write may carry the bytes it accesses.
        if (!row.is_array() || row.size() < 3 || row.size() > 4 ||
            !row[2].is_string())
          continue;
        const auto kind = parseRefKind(row[2].get<std::string>());
        if (!kind)
          continue;
        const auto width = row.size() == 4 ? jsonCount(row[3]) : 0;
        references.push_back({jsonAddress(row[1]), jsonAddress(row[0]), *kind,
                              static_cast<std::uint8_t>(
                                  width <= MaxDataAccessWidth ? width : 0)});
      }
    const auto next = page.value("next_entry", Json());
    const auto previous = *indexCursor;
    if (next.is_string()) {
      indexCursor = jsonAddress(next);
      const auto from =
          std::lower_bound(functions.begin(), functions.end(), previous,
                           [](const Function &f, std::uint64_t value) {
                             return f.entry < value;
                           });
      const auto to =
          std::lower_bound(functions.begin(), functions.end(), *indexCursor,
                           [](const Function &f, std::uint64_t value) {
                             return f.entry < value;
                           });
      indexDone +=
          static_cast<std::size_t>(std::max<std::ptrdiff_t>(1, to - from));
      return;
    }
    keepScan();
    finishIndex();
  }

  /// What the code scan found depends on the image and on the functions it
  /// scanned, which the key names; a session that has read the rest of this
  /// identity's facts reads it as a scan would have found it.
  std::string scanFactsKey() const { return "references:" + inventoryKey; }

  /// Each row is the target, the source, the kind and the width.
  static constexpr std::size_t ScanRowBytes = 2 * sizeof(std::uint64_t) + 2;

  void keepScan() {
    if (!keepFact)
      return;
    std::string bytes(references.size() * ScanRowBytes, '\0');
    auto *at = bytes.data();
    for (const auto &row : references) {
      std::memcpy(at, &row.to, sizeof(row.to));
      std::memcpy(at + sizeof(row.to), &row.from, sizeof(row.from));
      at[2 * sizeof(std::uint64_t)] = static_cast<char>(row.kind);
      at[2 * sizeof(std::uint64_t) + 1] = static_cast<char>(row.width);
      at += ScanRowBytes;
    }
    keepFact(scanFactsKey(), std::move(bytes));
  }

  bool readKeptScan() {
    if (!keptFacts)
      return false;
    const auto pages = keptFacts(scanFactsKey());
    if (pages.size() != 1 || pages.front().size() % ScanRowBytes)
      return false;
    const auto &bytes = pages.front();
    references.resize(bytes.size() / ScanRowBytes);
    const auto *at = bytes.data();
    for (auto &row : references) {
      std::memcpy(&row.to, at, sizeof(row.to));
      std::memcpy(&row.from, at + sizeof(row.to), sizeof(row.from));
      row.kind = static_cast<RefKind>(
          static_cast<unsigned char>(at[2 * sizeof(std::uint64_t)]));
      if (refKindName(row.kind).empty()) {
        references.clear();
        return false;
      }
      row.width = static_cast<std::uint8_t>(at[2 * sizeof(std::uint64_t) + 1]);
      at += ScanRowBytes;
    }
    return true;
  }

  /// The scan's rows, whichever session found them, as the finished index.
  void finishIndex() {
    applyRecoveredReferences();
    // Each relocated data slot refers to its pointer. These storage facts
    // survive instruction recovery even for slots embedded inside code.
    for (auto query : {pointerRefs, candidatePointerRefs}) {
      if (!query)
        continue;
      for (std::optional<std::uint64_t> cursor = 0; cursor;) {
        const auto page = takeJson(query(
            session, *cursor, ::neverd::limits::worker::kListingPointerPage));
        cursor.reset();
        if (const auto rows = page.value("refs", Json()); rows.is_array())
          for (const auto &row : rows)
            if (row.is_array() && row.size() == 3)
              references.push_back({jsonAddress(row[1]), jsonAddress(row[0]),
                                    query == pointerRefs
                                        ? RefKind::Offset
                                        : RefKind::CandidateOffset});
        if (const auto next = page.value("next_slot", Json()); next.is_string())
          cursor = jsonAddress(next);
      }
    }
    indexState = IndexState::Ready;
    references.insert(references.end(), metadataReferences.begin(),
                      metadataReferences.end());
    buildEmbeddedReferences();
    references.insert(references.end(), embeddedReferences.begin(),
                      embeddedReferences.end());
    references.insert(references.end(), switchReferences.begin(),
                      switchReferences.end());
    sortReferences();
    referenceIndex.assign(references);
    references = {};
    indexDone = indexTotal;
    // Data the code reads or writes now takes its width.
    noteAccessWidths();
    layoutAutoData();
    // Labels and reference comments are now available.
    decoded.clear();
    decodedOrder.clear();
    ++generation;
  }

  /// Replace raw scan results with the recovered bodies already viewed.
  void applyRecoveredReferences() {
    RecoveredReferences covered;
    for (const auto &[entry, overlay] : recoveredReferences)
      covered.ranges.insert(covered.ranges.end(), overlay.ranges.begin(),
                            overlay.ranges.end());
    covered.mergeRanges();
    std::erase_if(references, [&](const Reference &reference) {
      return covered.contains(reference.from) &&
             reference.kind != RefKind::EmbeddedOffset &&
             !metadataRole(reference.from, reference.to);
    });
    for (const auto &[entry, overlay] : recoveredReferences)
      references.insert(references.end(), overlay.rows.begin(),
                        overlay.rows.end());
  }

  /// Orders the index by target, then source, without repeats.
  void sortReferences() {
    std::sort(references.begin(), references.end(), ReferenceIndex::before);
    references.erase(std::unique(references.begin(), references.end(),
                                 [](const Reference &a, const Reference &b) {
                                   return a.to == b.to && a.from == b.from &&
                                          a.kind == b.kind;
                                 }),
                     references.end());
  }

  //===--------------------------------------------------------------------===//
  // Switches
  //===--------------------------------------------------------------------===//

  /// Reads the jump tables of whole-program analysis, which name tables,
  /// lay out their slots, comment the load and the dispatch, and refer to
  /// every target from the dispatch and the table.  Without the query an
  /// engine has none; a failed query leaves none and its error.
  void loadSwitches() {
    switches.clear();
    switchSlots.clear();
    switchIndexRuns.clear();
    switchBoundaries.clear();
    switchCases.clear();
    switchDefaults.clear();
    switchGuards.clear();
    switchLoadOperands.clear();
    switchReads.clear();
    switchTables.clear();
    switchLoads.clear();
    switchJumps.clear();
    switchReferences.clear();
    switchError.clear();
    for (std::optional<std::uint64_t> cursor = 0; switchesQuery && cursor;) {
      const char *raw =
          switchesQuery(session, *cursor,
                        ::neverd::limits::worker::kListingSwitchPageFunctions);
      cursor.reset();
      if (!raw) {
        switchError = takeString(neverd_last_error(session));
        break;
      }
      const auto page = takeJson(raw);
      if (const auto rows = page.value("switches", Json()); rows.is_array())
        for (const auto &row : rows)
          addSwitch(row);
      if (const auto next = page.value("next_entry", Json()); next.is_string())
        cursor = jsonAddress(next);
    }
    // A slot or index table two switches share, or two cases of a
    // two-level table select, lists as the first switch's.
    std::stable_sort(switchSlots.begin(), switchSlots.end(),
                     [](const SwitchSlot &a, const SwitchSlot &b) {
                       return a.address < b.address;
                     });
    switchSlots.erase(std::unique(switchSlots.begin(), switchSlots.end(),
                                  [](const SwitchSlot &a, const SwitchSlot &b) {
                                    return a.address == b.address;
                                  }),
                      switchSlots.end());
    std::stable_sort(switchIndexRuns.begin(), switchIndexRuns.end(),
                     [](const SwitchIndexRun &a, const SwitchIndexRun &b) {
                       return a.address < b.address;
                     });
    switchIndexRuns.erase(
        std::unique(switchIndexRuns.begin(), switchIndexRuns.end(),
                    [](const SwitchIndexRun &a, const SwitchIndexRun &b) {
                      return a.address == b.address;
                    }),
        switchIndexRuns.end());
    for (const auto &slot : switchSlots) {
      switchBoundaries.push_back(slot.address);
      switchBoundaries.push_back(slot.address + switches[slot.table].entrySize);
    }
    for (const auto &run : switchIndexRuns) {
      switchBoundaries.push_back(run.address);
      switchBoundaries.push_back(run.address + run.entries * run.entrySize);
    }
    std::sort(switchBoundaries.begin(), switchBoundaries.end());
    switchBoundaries.erase(
        std::unique(switchBoundaries.begin(), switchBoundaries.end()),
        switchBoundaries.end());
    for (const auto &table : switches)
      for (const auto &[target, indexes] : table.targets) {
        switchReferences.push_back({target, table.jump, RefKind::IndirectJump});
        if (table.table)
          switchReferences.push_back({target, *table.table, RefKind::Offset});
        switchCases.emplace(target,
                            static_cast<std::size_t>(&table - switches.data()));
      }
    for (std::size_t t = 0; t < switches.size(); ++t) {
      if (switches[t].defaultTarget)
        switchDefaults.emplace(*switches[t].defaultTarget, t);
      if (switches[t].guard)
        switchGuards.emplace(*switches[t].guard, t);
    }
    // Each load reads the table its width says: a two-level table's index
    // table or its jump table, which no load names when both are as wide.
    // An image-relative table's load adds its relative address to the image
    // base, which its operand names.
    const std::uint64_t imageBase = neverd_session_base_addr(session);
    for (std::size_t t = 0; t < switches.size(); ++t) {
      const SwitchTable &table = switches[t];
      const auto run = std::find_if(
          switchIndexRuns.begin(), switchIndexRuns.end(),
          [&](const SwitchIndexRun &run) { return run.table == t; });
      if (run != switchIndexRuns.end() && run->entrySize == table.entrySize)
        continue;
      for (const auto &[load, bytes] : table.loads) {
        std::optional<std::uint64_t> read;
        if (run != switchIndexRuns.end() && bytes == run->entrySize)
          read = run->address;
        else if (table.table && !table.form.empty() && bytes == table.entrySize)
          read = *table.table;
        if (!read)
          continue;
        switchReferences.push_back({*read, load, RefKind::Read});
        switchReads.emplace(load, *read);
        if (table.form == "image_relative" && *read >= imageBase)
          switchLoadOperands.emplace(
              load, OperandFacts::ImageRelative{
                        static_cast<std::int64_t>(*read - imageBase), imageBase,
                        *read});
      }
    }
    if (indexState == IndexState::Ready) {
      references = referenceIndex.flattened();
      references.insert(references.end(), switchReferences.begin(),
                        switchReferences.end());
      sortReferences();
      referenceIndex.assign(references);
      references = {};
    }
    built = false;
    decoded.clear();
    decodedOrder.clear();
    ++generation;
  }

  void addSwitch(const Json &row) {
    SwitchTable table;
    table.jump = jsonAddress(row.value("jump", Json()));
    if (const auto load = row.value("load", Json()); load.is_string())
      table.load = jsonAddress(load);
    if (const auto base = row.value("table", Json()); base.is_string())
      table.table = jsonAddress(base);
    table.entrySize =
        static_cast<unsigned>(jsonCount(row.value("entry_size", Json())));
    table.stride = jsonCount(row.value("stride", Json()));
    if (const auto form = row.value("form", Json()); form.is_string())
      table.form = form.get<std::string>();
    // Slots are laid out only in a form the engine verified.
    const bool laidOut = table.table && !table.form.empty() &&
                         !dataDirective(table.entrySize).empty() &&
                         table.stride >= table.entrySize;
    std::vector<SwitchSlot> slots;
    std::uint64_t widest = 0;
    if (const auto targets = row.value("targets", Json()); targets.is_array())
      for (const auto &target : targets) {
        if (!target.is_array() || target.size() != 3 ||
            !target[1].is_number_integer())
          continue;
        const auto address = jsonAddress(target[0]);
        table.targets[address].push_back(target[1].get<std::int64_t>());
        ++table.entries;
        if (laidOut && target[2].is_number_unsigned()) {
          const auto slot = target[2].get<std::uint64_t>();
          widest = std::max(widest, slot);
          slots.push_back(
              {*table.table + slot * table.stride, address, switches.size()});
        }
      }
    if (!table.jump || table.targets.empty())
      return;
    if (const auto fallback = row.value("default", Json());
        fallback.is_string())
      table.defaultTarget = jsonAddress(fallback);
    if (const auto guard = row.value("guard", Json()); guard.is_string())
      table.guard = jsonAddress(guard);
    if (const auto loads = row.value("loads", Json()); loads.is_array())
      for (const auto &load : loads)
        if (load.is_array() && load.size() == 2 && load[0].is_string())
          table.loads.emplace_back(jsonAddress(load[0]),
                                   static_cast<unsigned>(jsonCount(load[1])));
    // A two-level table's index table lists with its slots, an entry for
    // each target.
    if (const auto run = row.value("index", Json());
        laidOut && run.is_object() && run.value("table", Json()).is_string()) {
      const auto size = jsonCount(run.value("entry_size", Json()));
      const auto entries = jsonCount(run.value("entries", Json()));
      if (!dataDirective(static_cast<unsigned>(size)).empty() &&
          jsonCount(run.value("stride", Json())) == size &&
          entries == table.entries)
        switchIndexRuns.push_back({jsonAddress(run.value("table", Json())),
                                   entries, static_cast<unsigned>(size),
                                   switches.size(), widest});
    }
    const std::size_t index = switches.size();
    switchJumps.emplace(table.jump, index);
    if (table.load)
      switchLoads.emplace(*table.load, index);
    if (table.table)
      switchTables.emplace(*table.table, index);
    switchSlots.insert(switchSlots.end(), slots.begin(), slots.end());
    switches.push_back(std::move(table));
  }

  /// The jump table slot holding \p address, if one does.
  const SwitchSlot *switchSlotAt(std::uint64_t address) const {
    auto it = std::upper_bound(switchSlots.begin(), switchSlots.end(), address,
                               [](std::uint64_t value, const SwitchSlot &slot) {
                                 return value < slot.address;
                               });
    if (it == switchSlots.begin())
      return nullptr;
    --it;
    return address - it->address < switches[it->table].entrySize ? &*it
                                                                 : nullptr;
  }

  /// The first jump table slot at or after \p address, if one is.
  const SwitchSlot *switchSlotFrom(std::uint64_t address) const {
    const auto it =
        std::lower_bound(switchSlots.begin(), switchSlots.end(), address,
                         [](const SwitchSlot &slot, std::uint64_t value) {
                           return slot.address < value;
                         });
    return it == switchSlots.end() ? nullptr : &*it;
  }

  /// Makes \p item the jump table slot holding \p address, when one does
  /// within \p region.
  bool asSwitchEntry(Item &item, const Region &region, std::uint64_t address) {
    const SwitchSlot *slot = switchSlotAt(address);
    if (!slot || slot->address < region.start ||
        slot->address + switches[slot->table].entrySize > region.end)
      return false;
    item.kind = ItemKind::SwitchEntry;
    item.start = slot->address;
    item.size = switches[slot->table].entrySize;
    item.index = static_cast<std::size_t>(slot - switchSlots.data());
    return true;
  }

  /// The index table holding \p address, if one does.
  const SwitchIndexRun *switchIndexAt(std::uint64_t address) const {
    auto it = std::upper_bound(
        switchIndexRuns.begin(), switchIndexRuns.end(), address,
        [](std::uint64_t value, const SwitchIndexRun &run) {
          return value < run.address;
        });
    if (it == switchIndexRuns.begin())
      return nullptr;
    --it;
    return address - it->address < it->entries * it->entrySize ? &*it : nullptr;
  }

  /// Makes \p item the line of index table entries holding \p address, when
  /// an index table within \p region holds it.
  bool asSwitchIndex(Item &item, const Region &region, std::uint64_t address) {
    const SwitchIndexRun *run = switchIndexAt(address);
    if (!run || run->address < region.start ||
        run->entries * run->entrySize > region.end - run->address)
      return false;
    const std::uint64_t line =
        ::neverd::limits::worker_config::kListingSwitchIndexEntriesPerLine *
        run->entrySize;
    item.kind = ItemKind::SwitchIndex;
    item.start = run->address + (address - run->address) / line * line;
    item.size = std::min(line, run->address + run->entries * run->entrySize -
                                   item.start);
    item.index = static_cast<std::size_t>(run - switchIndexRuns.data());
    return true;
  }

  /// Makes \p item the jump table slot or index table line holding
  /// \p address within \p region.
  bool asSwitchStorage(Item &item, const Region &region,
                       std::uint64_t address) {
    return asSwitchEntry(item, region, address) ||
           asSwitchIndex(item, region, address);
  }

  /// Makes \p item the padding of [\p start, \p end) up to a switch table at
  /// \p end that holds \p address: all of it aligns the table, or, after a
  /// trap byte such as the int3 MSVC leaves after a call that does not
  /// return, the rest does and the trap stays a byte.  False when the bytes
  /// do not pad.
  bool tablePaddingItem(Item &item, std::uint64_t start, std::uint64_t end,
                        std::uint64_t address) {
    std::uint64_t from = start;
    std::uint64_t alignment = paddingAlignment(start, end);
    unsigned char trap = 0;
    if (!alignment && dialect == OperandDialect::X86 && end - start > 1 &&
        neverd_read_bytes(session, start, &trap, 1) == 1 && trap == 0xcc) {
      from = start + 1;
      alignment = paddingAlignment(from, end);
    }
    if (!alignment)
      return false;
    if (address >= from) {
      item.kind = ItemKind::Align;
      item.start = from;
      item.size = end - from;
      item.alignment = alignment;
    }
    return true;
  }

  /// Where the first jump table slot or index table at or after \p address
  /// starts, if one does.
  std::optional<std::uint64_t> switchStorageFrom(std::uint64_t address) const {
    std::optional<std::uint64_t> first;
    if (const SwitchSlot *slot = switchSlotFrom(address))
      first = slot->address;
    const auto run = std::lower_bound(
        switchIndexRuns.begin(), switchIndexRuns.end(), address,
        [](const SwitchIndexRun &run, std::uint64_t value) {
          return run.address < value;
        });
    if (run != switchIndexRuns.end() && (!first || run->address < *first))
      first = run->address;
    return first;
  }

  /// \p name as the engine demangles it, or empty when it is not mangled.
  const std::string &demangledName(const std::string &name) {
    static const std::string none;
    if (!demangle || name.empty())
      return none;
    auto it = demangledNames.find(name);
    if (it == demangledNames.end()) {
      auto text = takeString(demangle(name.c_str()));
      it = demangledNames.emplace(name, text == name ? std::string() : text)
               .first;
    }
    return it->second;
  }

  /// "jumptable 000000014000609A cases 0,3,32", as a classic listing marks
  /// the code at \p address that a switch's cases or default reach: the
  /// dispatch, "default case" for the default, then each case value it
  /// serves, a run of three or more as a range.  Empty for other code.
  std::string switchTargetComment(std::uint64_t address) const {
    const auto fallback = switchDefaults.find(address);
    const auto served = switchCases.find(address);
    if (fallback == switchDefaults.end() && served == switchCases.end())
      return {};
    const SwitchTable &table =
        switches[fallback != switchDefaults.end() ? fallback->second
                                                  : served->second];
    std::string text =
        std::string(SwitchCaseLead) + upperHex(table.jump, addressDigits);
    if (fallback != switchDefaults.end())
      text += std::string(SwitchDefaultCase);
    const auto cases = table.targets.find(address);
    if (cases == table.targets.end())
      return text;
    std::vector<std::int64_t> values = cases->second;
    std::sort(values.begin(), values.end());
    values.erase(std::unique(values.begin(), values.end()), values.end());
    if (fallback != switchDefaults.end())
      text += ',';
    text += std::string(values.size() == 1 ? SwitchCaseOne : SwitchCaseMany);
    for (std::size_t i = 0; i < values.size();) {
      std::size_t last = i;
      while (last + 1 < values.size() && values[last + 1] == values[last] + 1)
        ++last;
      if (i)
        text += ',';
      if (last - i >= 2) {
        text += std::to_string(values[i]) + '-' + std::to_string(values[last]);
        i = last + 1;
      } else {
        text += std::to_string(values[i]);
        ++i;
      }
    }
    return text;
  }

  /// The name of the jump table at \p address: its prefix and dispatch.
  std::string switchTableName(std::size_t table) const {
    return std::string(SwitchTablePrefix) + upperHex(switches[table].jump);
  }

  /// The index of the string starting at \p address in the string list.
  std::optional<std::uint32_t> stringIndex(std::uint64_t address) const {
    const auto it =
        std::lower_bound(strings.begin(), strings.end(), address,
                         [](const StringItem &item, std::uint64_t value) {
                           return item.address < value;
                         });
    if (it == strings.end() || it->address != address)
      return std::nullopt;
    return static_cast<std::uint32_t>(it - strings.begin());
  }

  /// Lists the instructions that refer to strings, as the engine finds them
  /// under the current string options, once per options and function list.
  void loadStringReferences() {
    std::string key = stringOptions;
    key += '\0';
    key += std::to_string(builtFunctionCount);
    if (stringReferencesKey == key)
      return;
    if (!stringRefs)
      throw Error("unsupported", "This engine does not list string references");
    std::vector<StringReference> rows;
    for (std::optional<std::uint64_t> cursor = 0; cursor;) {
      const char *raw = stringRefs(
          session, stringOptions.empty() ? nullptr : stringOptions.c_str(),
          *cursor,
          ::neverd::limits::worker::kListingStringReferencePageFunctions);
      if (!raw)
        throw Error("engine_error", takeString(neverd_last_error(session)));
      const auto page = takeJson(raw);
      cursor.reset();
      // [from, to, string, text_offset, kind, via|null, instruction]
      for (const auto &row : page.value("refs", Json::array())) {
        const auto string = row.is_array() && row.size() == 7
                                ? stringIndex(jsonAddress(row[2]))
                                : std::nullopt;
        const auto kind = string && row[4].is_string()
                              ? parseRefKind(row[4].get<std::string>())
                              : std::nullopt;
        const auto offset =
            jsonCount(row.is_array() && row.size() == 7 ? row[3] : Json());
        // The engine names strings of the same options; another one, or
        // text past its end, is an engine error, not a row to drop.
        if (!kind || offset > strings[*string].value.size())
          throw Error("engine_error",
                      "String references name a string the listing lacks");
        rows.push_back({jsonAddress(row[0]), jsonAddress(row[1]),
                        row[5].is_null() ? 0 : jsonAddress(row[5]), *string,
                        static_cast<std::uint32_t>(offset), *kind});
      }
      if (const auto next = page.value("next_entry", Json()); next.is_string())
        cursor = jsonAddress(next);
    }
    stringReferenceTable.reset(std::move(rows));
    stringReferencesKey = std::move(key);
  }

  /// Whether \p instruction's operands use a register that names stack
  /// variables, so that showing it takes its function's frame.
  static bool usesStackVariables(const Instruction &instruction) {
    const std::string_view text = instruction.operands;
    for (std::size_t i = 0; i < text.size();) {
      if (!std::isalnum(static_cast<unsigned char>(text[i]))) {
        ++i;
        continue;
      }
      std::size_t end = i;
      while (end < text.size() &&
             std::isalnum(static_cast<unsigned char>(text[end])))
        ++end;
      const auto word = text.substr(i, end - i);
#define NEVERD_X86_FRAME_REGISTER(Name, PrologueSource)                        \
  if (word == Name)                                                            \
    return true;
#define NEVERD_X86_STACK_REGISTER(Name, PointerBytes)                          \
  if (word == Name)                                                            \
    return true;
#include "ListingVocabulary.def"
      i = end;
    }
    return false;
  }

  /// The instruction at \p address as text, without prefix or opcodes.  It
  /// decodes alone unless its operands need the function's frame.
  std::string instructionTextAt(std::uint64_t address) {
    const auto single = disassemble(address, 1);
    if (single.empty() || single.front().address != address)
      return {};
    std::string text;
    if (usesStackVariables(single.front())) {
      const auto item = itemAt(address);
      if (!item || item->kind != ItemKind::Instruction)
        return {};
      const auto *body = item->function >= 0 && !item->pagedCode
                             ? &decode(item->function)
                             : nullptr;
      text = instructionText(instructionOf(*item), 0, {}, body).text();
    } else {
      text = instructionText(single.front(), 0, {}).text();
    }
    text.erase(0, text.find_first_not_of(' '));
    return text;
  }

  const char *indexStateName() const {
    switch (indexState) {
    case IndexState::Idle:
      return "pending";
    case IndexState::Building:
      return "building";
    case IndexState::Ready:
      return "ready";
    case IndexState::Unavailable:
      return "unavailable";
    }
    return "unavailable";
  }
};

Listing::Listing(neverd_session_t session)
    : impl_(std::make_unique<Impl>(session)) {}
Listing::~Listing() { impl_->cache.flush(); }

void Listing::configureCache(std::filesystem::path folder,
                             std::function<Json()> identity, bool writable,
                             AtomicWriter writer) {
  impl_->cache.configure(std::move(folder), std::move(identity), writable,
                         writer);
}

bool Listing::cachePending() const { return impl_->cache.pending(); }
void Listing::flushCacheOne() { impl_->cache.flushOne(); }
void Listing::flushCache() { impl_->cache.flush(); }
Json Listing::cacheStats() const {
  auto stats = impl_->cache.stats();
  if (impl_->entryReferenceScans)
    stats["entry_reference_scans"] = impl_->entryReferenceScans;
  return stats;
}

std::uint64_t Listing::nameBuilds() const { return impl_->nameBuilds; }

std::uint64_t Listing::cacheGeneration() const {
  return impl_->cache.generation();
}

void Listing::setKeptFacts(KeptFacts kept, KeepFact keep) {
  impl_->keptFacts = std::move(kept);
  impl_->keepFact = std::move(keep);
}

std::vector<std::pair<std::string, std::vector<std::string>>>
Listing::factsToKeep(std::uint64_t entry,
                     const std::function<bool(const std::string &)> &wanted) {
  auto &d = *impl_;
  std::vector<std::pair<std::string, std::vector<std::string>>> facts;
  auto *function = d.functionAtEntry(entry);
  // A chunk's look asks what its owner's does.
  if (!function || function->chunkOf)
    return facts;
  d.readPresentation(*function);
  if (d.functionDisasm && d.functionRecovery && !function->thunk &&
      wanted(Impl::disasmFactsKey(entry))) {
    std::vector<std::string> pages;
    std::uint64_t cursor = 0;
    for (;;) {
      const auto text = takeString(d.functionDisasm(
          d.session, entry, cursor,
          ::neverd::limits::worker::kListingMaxDecodeChunk,
          NEVERD_DISASM_FLOW | NEVERD_DISASM_STACK | NEVERD_DISASM_OPERANDS));
      const auto page = Json::parse(text, nullptr, false);
      if (page.is_discarded() || !Impl::validDisasmPage(page)) {
        pages.clear();
        break;
      }
      pages.push_back(text);
      const auto next = page.at("next_address");
      if (next.is_null())
        break;
      const auto nextAddress = jsonAddress(next);
      if (nextAddress <= cursor) {
        pages.clear();
        break;
      }
      cursor = nextAddress;
    }
    if (!pages.empty())
      facts.emplace_back(Impl::disasmFactsKey(entry), std::move(pages));
  }
  using Inspect = const char *(*)(neverd_session_t, neverd_va_t, const char *);
  const auto options = d.stackFrameOptions(entry);
  if (const auto inspect = engineSymbol<Inspect>("neverd_stack_frame_json");
      inspect && d.wide && d.pointerSize == 8 &&
      wanted(Impl::frameFactsKey(entry, options))) {
    auto text = takeString(inspect(d.session, entry, options.c_str()));
    const auto page = Json::parse(text, nullptr, false);
    if (!page.is_discarded() && Impl::validFramePage(page))
      facts.emplace_back(Impl::frameFactsKey(entry, options),
                         std::vector<std::string>{std::move(text)});
  }
  return facts;
}

void Listing::setStackFrames(const Json &rows, const std::string &imageHash) {
  impl_->stackFrames.clear();
  for (const auto &row : rows)
    if (row.contains("stack_frame") &&
        row.at("stack_frame").value("input_sha256", std::string()) == imageHash)
      impl_->stackFrames[parseAddress(row.at("addr").get<std::string>())] =
          row.at("stack_frame");
}

void Listing::invalidate() {
  impl_->virtualReferences.clear();
  impl_->cache.invalidate();
  impl_->built = false;
  impl_->metadataBuilt = false;
  impl_->embeddedBuilt = false;
  impl_->stringReferencesKey.reset();
  ++impl_->generation;
}

void Listing::namesChanged() {
  impl_->cache.invalidate();
  impl_->namesStale = true;
  impl_->functionNamesStale = false;
  ++impl_->generation;
}

bool Listing::functionRenamed(std::uint64_t address) {
  auto &d = *impl_;
  // A build gives the image's entry and its stubs names of their own, and reads
  // each name it has given again: only a function that shows what the engine
  // calls it, and goes on to show a name the user gave it, changes nothing else
  // but the names its exports find it under.
  auto *function =
      d.built && !d.namesStale ? d.functionAtEntry(address) : nullptr;
  if (!function || function->thunk || function->name != function->engineName)
    return false;
  const auto index = neverd_func_find_by_addr(d.session, address);
  if (index < 0)
    return false;
  auto name = takeString(neverd_func_name(d.session, index));
  if (name.empty() || parseDummyName(name))
    return false;
  d.cache.invalidate();
  const auto previous = d.generation++;
  ++d.functionNameGenerations;
  auto old = std::exchange(function->name, name);
  function->engineName = std::move(name);
  if (function->exported && d.exportRows.is_array())
    for (const auto &row : d.exportRows)
      if (const auto at = row.find("addr");
          (at != row.end() ? jsonAddress(*at) : 0) == address)
        if (auto exported = row.value("name", std::string());
            !exported.empty() && exported != function->name)
          d.exportAliases.emplace(std::move(exported), address);
  if (d.functionsByNameGeneration == previous) {
    d.functionsByName.erase(old);
    // Another function of the name given up keeps it.
    if (d.sharedFunctionNames.contains(old))
      if (const auto *same = d.functionNamed(old))
        d.functionsByName.emplace(std::move(old), same);
    if (!d.functionsByName.try_emplace(function->name, function).second)
      d.sharedFunctionNames.insert(function->name);
    d.functionsByNameGeneration = d.generation;
  }
  if (d.ownFunctionCountGeneration == previous)
    d.ownFunctionCountGeneration = d.generation;
  if (d.functionRowsGeneration == previous && !d.functionRowsCache.is_null()) {
    auto &rows = d.functionRowsCache;
    const auto row = std::partition_point(
        rows.begin(), rows.end(), [&](const Json &candidate) {
          return parseAddress(candidate.at("address").get<std::string>()) <
                 address;
        });
    if (row != rows.end())
      *row = d.functionRow(*function);
    d.functionRowsGeneration = d.generation;
  }
  return true;
}

bool Listing::dataRenamed(std::uint64_t address, const std::string &name) {
  auto &d = *impl_;
  if (!d.built || d.namesStale || d.functionAtEntry(address) ||
      d.slots.contains(address) || d.switchTables.contains(address))
    return false;
  // A name among code stops what decoding finds there.
  const int region = d.regionIndex(address);
  if (region < 0 || d.regions[region].exec)
    return false;
  const auto shown = d.dataNames.find(address);
  const auto string =
      std::lower_bound(d.strings.begin(), d.strings.end(), address,
                       [](const StringItem &item, std::uint64_t value) {
                         return item.address < value;
                       });
  const bool isString = string != d.strings.end() && string->address == address;
  if (shown == d.dataNames.end()) {
    // A string takes its name in turn with the others, and a name ends an
    // automatic item it falls inside.
    if (isString)
      return false;
    if (const auto *item = d.autoDataAt(address);
        item && item->first != address)
      return false;
  } else {
    // A name given up goes to whatever else would hold it.
    const auto &old = shown->second;
    const auto held = d.listingNames.find(old);
    if (held == d.listingNames.end() || held->second != address ||
        d.blockedDisplayNames.contains(old))
      return false;
    for (const auto &[other, spelled] : d.dataNames)
      if (other != address && spelled == old)
        return false;
    for (const auto &[other, table] : d.switchTables)
      if (d.switchTableName(table) == old)
        return false;
  }
  d.cache.invalidate();
  const auto previous = d.generation++;
  ++d.functionNameGenerations;
  if (shown == d.dataNames.end()) {
    for (auto *bounds : {&d.namedData, &d.dataBounds}) {
      const auto at = std::lower_bound(bounds->begin(), bounds->end(), address);
      if (at == bounds->end() || *at != address)
        bounds->insert(at, address);
    }
    d.dataSizes.try_emplace(address, 0);
    d.alignCache.clear();
    d.looseGapCache.clear();
    d.dataNames.emplace(address, name);
  } else {
    d.listingNames.erase(shown->second);
    shown->second = name;
    if (isString)
      string->name = name;
  }
  d.listingNames.emplace(name, address);
  // What holds functions alone.
  if (d.functionsByNameGeneration == previous)
    d.functionsByNameGeneration = d.generation;
  if (d.ownFunctionCountGeneration == previous)
    d.ownFunctionCountGeneration = d.generation;
  if (d.functionRowsGeneration == previous)
    d.functionRowsGeneration = d.generation;
  return true;
}

bool Listing::dataItemsChanged(const Json *rows) {
  auto &d = *impl_;
  if (!d.built || d.namesStale)
    return false;
  const auto before = std::move(d.userItems);
  if (rows)
    d.readUserItems(*rows);
  else
    d.readUserItems();
  const auto same = [](const auto &a, const auto &b) {
    return a.size == b.size && a.kind == b.kind && a.encoding == b.encoding &&
           a.type == b.type && a.elementSize == b.elementSize &&
           a.count == b.count && a.alignment == b.alignment;
  };
  // What it holds of the bytes a row covers on either side: a string of the
  // scan, which comes and goes with the items over it, code, or a function.
  const auto plain = [&](std::uint64_t address, const auto &item) {
    if (item.kind == StringItemKind || item.kind == CodeItemKind)
      return false;
    const int region = d.regionIndex(address);
    if (region < 0 || d.regions[region].exec)
      return false;
    return !d.scannedStringsCover(address, address + item.size);
  };
  for (const auto &[address, item] : before)
    if (const auto now = d.userItems.find(address);
        (now == d.userItems.end() || !same(item, now->second)) &&
        !plain(address, item))
      return false;
  for (const auto &[address, item] : d.userItems)
    if (const auto was = before.find(address);
        (was == before.end() || !same(item, was->second)) &&
        !plain(address, item))
      return false;
  // What else reads the items reads them as it lays a line out; only code's
  // gaps keep where they stop.
  d.cache.invalidate();
  const auto previous = d.generation++;
  ++d.functionNameGenerations;
  if (d.functionsByNameGeneration == previous)
    d.functionsByNameGeneration = d.generation;
  if (d.ownFunctionCountGeneration == previous)
    d.ownFunctionCountGeneration = d.generation;
  if (d.functionRowsGeneration == previous)
    d.functionRowsGeneration = d.generation;
  return true;
}

void Listing::declarationsChanged(bool viewsReadIt) {
  auto &d = *impl_;
  d.virtualReferences.clear();
  d.cache.invalidate();
  d.decoded.clear();
  d.decodedOrder.clear();
  // The table holds nothing a declaration changes, and names stand.
  const auto previous = d.generation++;
  if (viewsReadIt)
    ++d.functionNameGenerations;
  if (d.functionRowsGeneration == previous)
    d.functionRowsGeneration = d.generation;
  if (d.functionsByNameGeneration == previous)
    d.functionsByNameGeneration = d.generation;
  if (d.ownFunctionCountGeneration == previous)
    d.ownFunctionCountGeneration = d.generation;
}

void Listing::setVirtualCalls(std::uint64_t entry, const Json &calls) {
  if (impl_->virtualReferences.replace(entry, calls))
    impl_->cache.invalidate();
}

bool Listing::hasVirtualCalls(std::uint64_t entry) const {
  return impl_->virtualReferences.contains(entry);
}

void Listing::functionNamesChanged() {
  impl_->cache.invalidate();
  impl_->functionNamesStale = !impl_->namesStale || impl_->functionNamesStale;
  impl_->namesStale = true;
  ++impl_->generation;
  ++impl_->functionNameGenerations;
}

void Listing::commentsChanged() { impl_->cache.invalidate(); }

void Listing::reloadNumberFormats() {
  impl_->cache.invalidate();
  impl_->dataElementTypes.clear();
  // A listing that is not built yet reads them as it builds.
  if (impl_->built)
    impl_->loadNumberFormats();
}

bool Listing::showsNumberFormats() {
  impl_->build();
  return neverd::worker::showsNumberFormats(impl_->dialect);
}

std::string_view Listing::operandSyntax() {
  impl_->build();
  switch (impl_->dialect) {
  case OperandDialect::AArch64:
  case OperandDialect::ARM:
    return "arm";
  case OperandDialect::SBF:
    return "sbf";
  case OperandDialect::EVM:
    return "evm";
  case OperandDialect::X86:
  case OperandDialect::Generic:
    break;
  }
  return {};
}

std::optional<operand_format_detail::SbfAccess>
Listing::ownAccess(std::uint64_t address, std::size_t operand) {
  auto &d = *impl_;
  d.build();
  const auto item = d.itemAt(address);
  if (d.dialect != OperandDialect::SBF || !item ||
      item->kind != ItemKind::Instruction || item->start != address)
    return std::nullopt;
  const auto &instruction = d.instructionOf(*item);
  return operand_format_detail::sbfOperandAccess(instruction.mnemonic,
                                                 instruction.operands, operand);
}

std::optional<std::vector<bool>>
Listing::numberOperands(std::uint64_t address) {
  auto &d = *impl_;
  d.build();
  const auto item = d.itemAt(address);
  if (!item || item->kind != ItemKind::Instruction || item->start != address)
    return std::nullopt;
  const auto &instruction = d.instructionOf(*item);
  return formattableOperands(instruction.operands, d.dialect,
                             instruction.mnemonic);
}

std::optional<std::vector<bool>>
Listing::structOperands(std::uint64_t address) {
  auto &d = *impl_;
  d.build();
  const auto item = d.itemAt(address);
  if (!item || item->kind != ItemKind::Instruction || item->start != address)
    return std::nullopt;
  const auto &instruction = d.instructionOf(*item);
  return neverd::worker::structOperands(instruction.operands, d.dialect,
                                        instruction.mnemonic);
}

bool Listing::namesStructOffsets() { return impl_->typeMember != nullptr; }

std::optional<std::size_t>
Listing::structOperand(std::uint64_t address, std::optional<std::size_t> asked,
                       std::optional<std::int64_t> *number) {
  auto &d = *impl_;
  d.build();
  const auto item = d.itemAt(address);
  if (!item || item->kind != ItemKind::Instruction || item->start != address)
    return std::nullopt;
  const auto &instruction = d.instructionOf(*item);
  const auto &operands = instruction.operands;
  const auto &mnemonic = instruction.mnemonic;
  const auto structs =
      neverd::worker::structOperands(operands, d.dialect, mnemonic);
  const auto numbers = formattableOperands(operands, d.dialect, mnemonic);
  std::optional<std::size_t> chosen;
  if (asked && *asked < structs.size() && structs[*asked])
    chosen = asked;
  for (std::size_t i = 0; !chosen && i < structs.size(); ++i)
    if (structs[i] && !(i < numbers.size() && numbers[i]))
      chosen = i;
  for (std::size_t i = structs.size(); !chosen && i-- > 0;)
    if (structs[i])
      chosen = i;
  if (chosen && number)
    *number = *chosen < numbers.size() && numbers[*chosen]
                  ? operandNumber(operands, *chosen, d.dialect, mnemonic)
                  : std::nullopt;
  return chosen;
}

void Listing::setStringOptions(std::string options) {
  if (impl_->stringOptions == options)
    return;
  impl_->stringOptions = std::move(options);
  invalidate();
}

void Listing::setPdbDisplayNames(const Json &names) {
  std::unordered_map<std::uint64_t, std::string> selected;
  std::unordered_set<std::uint64_t> functions;
  for (const auto &row : names) {
    const auto name = row.value("name", std::string());
    if (name.empty() ||
        name.size() >
            ::neverd::limits::worker::kListingSetPdbDisplayNamesNameSizeLimit ||
        std::any_of(name.begin(), name.end(),
                    [](unsigned char c) { return c < 0x20 || c == 0x7f; }))
      continue;
    const auto address = jsonAddress(row.at("address"));
    selected.emplace(address, name);
    if (row.value("function", false))
      functions.insert(address);
  }
  if (impl_->pdbDisplayNames == selected &&
      impl_->pdbFunctionNames == functions)
    return;
  impl_->pdbDisplayNames = std::move(selected);
  impl_->pdbFunctionNames = std::move(functions);
  namesChanged();
}

std::uint64_t Listing::generation() const { return impl_->generation; }
std::uint64_t Listing::viewGeneration() const {
  return impl_->generation - impl_->functionNameGenerations;
}

std::optional<std::string> Listing::pdbDataName(std::uint64_t address) {
  impl_->build();
  const auto imported = impl_->pdbDisplayNames.find(address);
  const auto shown = impl_->dataNames.find(address);
  if (imported != impl_->pdbDisplayNames.end() &&
      !impl_->pdbFunctionNames.contains(address) &&
      shown != impl_->dataNames.end() && shown->second == imported->second)
    return imported->second;
  return std::nullopt;
}

void Listing::setSteppedDiscovery(bool enabled) {
  impl_->allowSteppedDiscovery = enabled;
}

bool Listing::enableInPlaceDiscovery() {
  impl_->discoverInPlace = engineSymbol<decltype(impl_->discoverInPlace)>(
      "neverd_session_discover_functions_cancellable");
  return impl_->discoverInPlace != nullptr;
}

void Listing::discoverFunctions() {
  impl_->discover();
  // A separate failure while indexing references must not hide a valid list.
  if (impl_->discoveryFailed)
    throw Error("analysis_failed", impl_->indexError);
}

const char *Listing::functionInventory() const {
  if (impl_->discoveryFailed)
    return "failed";
  return impl_->discoverFunctions && impl_->discovered ? "discovered"
                                                       : "initial";
}

bool Listing::hasIdleWork() const {
  return (impl_->discoverFunctions && !impl_->discovered) ||
         impl_->discoveryListingPending ||
         impl_->indexState == Impl::IndexState::Idle ||
         impl_->indexState == Impl::IndexState::Building;
}

bool Listing::indexing() const {
  return impl_->discoveryListingPending ||
         impl_->indexState == Impl::IndexState::Building;
}

bool Listing::idleStep(std::function<bool()> requestWaiting) {
  // Function discovery comes first, so the reference index covers its
  // functions.
  if (!impl_->discovered) {
    if (impl_->discoverInPlace ||
        (impl_->allowSteppedDiscovery && impl_->discoverFunctionsStep)) {
      const auto waiting = [](void *context) -> int {
        const auto &probe =
            *static_cast<const std::function<bool()> *>(context);
        return probe && probe();
      };
      const auto status =
          impl_->discoverInPlace
              ? impl_->discoverInPlace(impl_->session, waiting, &requestWaiting)
              : impl_->discoverFunctionsStep(impl_->session);
      // The cancellable call returns a count (including zero) or -2 on
      // cancellation. The stepped API returns zero while its job runs.
      if (impl_->discoverInPlace ? status == -2 : status == 0)
        return false;
      impl_->discovered = true;
      if (status < 0) {
        impl_->discoveryFailed = true;
        impl_->indexState = Impl::IndexState::Unavailable;
        impl_->indexError = takeString(neverd_last_error(impl_->session));
        return true;
      }
    } else {
      impl_->discover();
      if (impl_->indexState == Impl::IndexState::Unavailable)
        return true;
    }
    // Publish discovery completion before rebuilding the derived listing.
    // A client waiting for the discovery snapshot to be released can now
    // submit its analysis snapshot without queuing behind that rebuild.
    impl_->discoveryListingPending = true;
    return true;
  }
  impl_->build();
  impl_->indexStep();
  return true;
}

Json Listing::indexState() const {
  Json state = {{"state", impl_->indexStateName()},
                {"discovery_complete", impl_->discovered},
                {"done", impl_->indexDone},
                {"total", impl_->indexTotal},
                {"scan_kept", impl_->scanKept},
                {"references", impl_->indexState == Impl::IndexState::Ready
                                   ? impl_->referenceIndex.size()
                                   : 0},
                {"generation", std::to_string(impl_->generation)}};
  // A listing not built yet lists nothing: a count of 0 would tell clients
  // that every function is gone.
  if (impl_->builtFunctionCount >= 0)
    state["functions"] = impl_->ownFunctions();
  if (!impl_->indexError.empty())
    state["error"] = impl_->indexError;
  return state;
}

Json Listing::page(const Json &payload,
                   std::shared_ptr<const EncodedJson> *encoded) {
  auto &d = *impl_;
  const bool initial = std::exchange(d.initialPage, false) && !d.discovered &&
                       d.decoded.empty() && d.recoveredReferences.empty();
  // Reuse the first bounded structured viewport before reconstructing the
  // whole browsing index. Later queries use the live listing. Only a page
  // produced from the untouched loader catalog is eligible for this shortcut.
  if (!initial)
    return uncachedPage(payload, encoded);
  const auto count = neverd_func_count(d.session);
  auto result = d.cache.query(
      "initial-page-" + std::to_string(count) + "-" + payload.dump(),
      [&] { return uncachedPage(payload); },
      [&](const Json &page) {
        return !d.discovered && neverd_func_count(d.session) == count &&
               page.is_object() && page.contains("lines") &&
               page.at("lines").is_array() && page.contains("anchor") &&
               page.at("anchor").is_number_integer() &&
               page.contains("at_start") && page.at("at_start").is_boolean() &&
               page.contains("at_end") && page.at("at_end").is_boolean();
      });
  result["generation"] = std::to_string(d.generation);
  result["index"] = indexState();
  return result;
}

struct Listing::PageWindow {
  std::vector<Line> reversed, forward;
  bool atStart = true, atEnd = true;
};

Json Listing::uncachedPage(const Json &payload,
                           std::shared_ptr<const EncodedJson> *encoded) {
  auto &d = *impl_;
  PageWindow window;
  if (!pageWindow(payload, window))
    return {{"lines", Json::array()},
            {"anchor", 0},
            {"at_start", true},
            {"at_end", true},
            {"generation", std::to_string(d.generation)}};
  const auto &reversed = window.reversed;
  const auto &forward = window.forward;
  const bool atStart = window.atStart, atEnd = window.atEnd;
  if (encoded) {
    // Its rows cost several times more built as a document than written as
    // the text a document prints.
    JsonWriter out;
    out.beginObject();
    out.key("anchor");
    out.number(std::uint64_t(reversed.size()));
    out.key("at_end");
    out.boolean(atEnd);
    out.key("at_start");
    out.boolean(atStart);
    out.key("generation");
    out.string(std::to_string(d.generation));
    out.key("index");
    out.value(indexState());
    out.key("lines");
    out.beginArray();
    for (auto it = reversed.rbegin(); it != reversed.rend(); ++it)
      d.lineText(out, *it);
    for (const auto &line : forward)
      d.lineText(out, line);
    out.endArray();
    out.endObject();
    *encoded = std::make_shared<const EncodedJson>(std::move(out));
    return Json(nullptr);
  }
  Json lines = Json::array();
  for (auto it = reversed.rbegin(); it != reversed.rend(); ++it)
    lines.push_back(d.lineJson(*it));
  const auto anchorIndex = lines.size();
  for (const auto &line : forward)
    lines.push_back(d.lineJson(line));
  return {{"lines", std::move(lines)},
          {"anchor", anchorIndex},
          {"at_start", atStart},
          {"at_end", atEnd},
          {"generation", std::to_string(d.generation)},
          {"index", indexState()}};
}

std::optional<ListingPage> Listing::pageLines(const Json &payload) {
  auto &d = *impl_;
  // The loader's first viewport, which page() keeps before the browsing index
  // is whole, answers that one read.
  if (d.initialPage && !d.discovered && d.decoded.empty() &&
      d.recoveredReferences.empty())
    return std::nullopt;
  PageWindow window;
  if (!pageWindow(payload, window))
    return std::nullopt;
  ListingPage page;
  page.anchor = window.reversed.size();
  page.atStart = window.atStart;
  page.atEnd = window.atEnd;
  page.generation = std::to_string(d.generation);
  page.index = indexState();
  page.lines.reserve(window.reversed.size() + window.forward.size());
  const auto add = [&](const Line &line) {
    JsonWriter out;
    d.lineText(out, line);
    page.lines.push_back(std::make_shared<const EncodedJson>(std::move(out)));
  };
  for (auto it = window.reversed.rbegin(); it != window.reversed.rend(); ++it)
    add(*it);
  for (const auto &line : window.forward)
    add(line);
  return page;
}

bool Listing::pageWindow(const Json &payload, PageWindow &window) {
  auto &d = *impl_;
  d.build();
  if (d.regions.empty())
    return false;
  d.opcodeBytes = static_cast<int>(
      sizeField(payload, "opcode_bytes", 0,
                ::neverd::limits::worker::kListingMaxOpcodeBytes));
  const auto before = sizeField(payload, "before", 0,
                                ::neverd::limits::worker::kListingMaxPageLines);
  auto after =
      sizeField(payload, "after",
                ::neverd::limits::worker::kListingPageAfterSizeFieldDefault,
                ::neverd::limits::worker::kListingMaxPageLines);
  std::uint64_t address =
      payload.contains("address")
          ? parseAddress(stringField(
                payload, "address", {},
                ::neverd::limits::worker::kListingPageAddressStringFieldMax))
          : d.regions.front().start;
  std::size_t sub =
      sizeField(payload, "sub", 0,
                ::neverd::limits::worker::kListingPageSubSubSizeFieldMax);
  // An unmapped address snaps to the following region (or the last one).
  if (d.regionIndex(address) < 0) {
    auto it = std::upper_bound(
        d.regions.begin(), d.regions.end(), address,
        [](std::uint64_t value, const Region &r) { return value < r.start; });
    address = it != d.regions.end() ? it->start : d.regions.back().end - 1;
    sub = 0;
  }
  auto anchor = d.itemAt(address);
  if (!anchor)
    throw Error("invalid_address", "Address is outside the mapped image");
  // A jump or an invalidated cursor may be in an unvisited fragment, or
  // inside a decoy instruction. Paging stays a presentation-only query.
  if (payload.contains("recover_address") && d.functionRecovery &&
      d.functionDisasm) {
    const auto target = parseAddress(stringField(payload, "recover_address"));
    const auto item = target == address ? anchor : d.itemAt(target);
    // A saved code item fixes its instruction bytes, not its function owner.
    // Navigation still needs the same bounded recovery as a source request;
    // explicit entries and non-code item overrides retain their identity.
    if (item && d.regions[item->region].exec &&
        (item->userCode || !d.userItemOverlapping(target, 1)) &&
        ((item->userCode && !d.functionAtEntry(target)) ||
         item->kind != ItemKind::Instruction || item->looseCode ||
         item->start != target)) {
      // An exact entry discovered by chunkOwner can return before the
      // listing sees it. A recovered fragment already has its owner's
      // instructions in this index and rebuilding would discard them.
      if (chunkOwner(target) == target && !d.functionAtEntry(target))
        d.build();
      anchor = d.itemAt(address);
      if (!anchor)
        throw Error("invalid_address", "Address is outside the mapped image");
    }
  }
  std::vector<Line> forward = d.itemLines(*anchor);
  // A sub-line past the item's last line continues with the next item, so a
  // client can page forward from its last loaded line.
  while (sub >= forward.size()) {
    auto following = d.nextItem(*anchor);
    if (!following) {
      sub = forward.empty() ? 0 : forward.size() - 1;
      break;
    }
    anchor = following;
    forward = d.itemLines(*anchor);
    sub = 0;
  }
  std::vector<Line> backward(forward.begin(), forward.begin() + sub);
  forward.erase(forward.begin(), forward.begin() + sub);
  if (const auto complete = payload.find("complete_anchor_item");
      complete != payload.end()) {
    if (!complete->is_boolean())
      throw Error("invalid_request", "complete_anchor_item must be boolean");
    if (complete->get<bool>())
      after = std::max(
          after, std::min(forward.size(),
                          ::neverd::limits::worker::kListingMaxPageLines));
  }
  std::optional<Item> next = anchor, previous = anchor;
  bool atEnd = false;
  bool atStart = sub == 0 && anchor->start == d.regions.front().start;
  while (forward.size() < after) {
    next = d.nextItem(*next);
    if (!next) {
      atEnd = true;
      break;
    }
    auto lines = d.itemLines(*next);
    for (auto &line : lines)
      forward.push_back(std::move(line));
  }
  if (!atEnd && !d.nextItem(next ? *next : *anchor))
    atEnd = forward.size() <= after;
  // Backward lines are collected newest-first, then reversed.
  std::vector<Line> reversed(backward.rbegin(), backward.rend());
  while (reversed.size() < before) {
    previous = d.previousItem(*previous);
    if (!previous) {
      atStart = true;
      break;
    }
    auto lines = d.itemLines(*previous);
    for (auto it = lines.rbegin(); it != lines.rend(); ++it)
      reversed.push_back(std::move(*it));
  }
  if (before && !atStart && reversed.empty() && sub == 0 &&
      !d.previousItem(*anchor))
    atStart = true;
  if (reversed.size() > before)
    reversed.resize(before);
  if (forward.size() > after)
    forward.resize(after);
  window.reversed = std::move(reversed);
  window.forward = std::move(forward);
  window.atStart = atStart;
  window.atEnd = atEnd;
  return true;
}

Json Listing::overview(const Json &payload) {
  auto &d = *impl_;
  if (d.discovered || !d.decoded.empty() || !d.recoveredReferences.empty())
    return uncachedOverview(payload);
  const auto count = neverd_func_count(d.session);
  auto result = d.cache.query(
      "initial-overview-" + std::to_string(count) + "-" + payload.dump(),
      [&] { return uncachedOverview(payload); },
      [&](const Json &value) {
        return !d.discovered && neverd_func_count(d.session) == count &&
               value.is_object() && value.contains("regions") &&
               value.at("regions").is_array() && value.contains("buckets") &&
               value.at("buckets").is_string();
      });
  result["generation"] = std::to_string(d.generation);
  return result;
}

Json Listing::uncachedOverview(const Json &payload) {
  auto &d = *impl_;
  d.build();
  const auto buckets = std::max<std::size_t>(
      1, sizeField(
             payload, "buckets",
             ::neverd::limits::worker::kListingOverviewBucketsSizeFieldDefault,
             ::neverd::limits::worker::kListingMaxOverviewBuckets));
  std::uint64_t total = 0;
  Json regions = Json::array();
  for (const auto &region : d.regions) {
    total += region.end - region.start;
    Json entry = {{"name", region.name},
                  {"start", hexAddress(region.start)},
                  {"end", hexAddress(region.end)},
                  {"initialized_end", hexAddress(region.initializedEnd)},
                  {"linear", hexAddress(region.linear)},
                  {"exec", region.exec}};
    if (region.fileOffset)
      entry["file_offset"] = hexAddress(*region.fileOffset);
    regions.push_back(std::move(entry));
  }
  std::string classes(buckets, '0');
  if (total) {
    const auto classify = [&](std::uint64_t linear) -> AddressClass {
      auto it = std::upper_bound(d.regions.begin(), d.regions.end(), linear,
                                 [](std::uint64_t value, const Region &r) {
                                   return value < r.linear;
                                 });
      if (it == d.regions.begin())
        return AddressClass::Unmapped;
      --it;
      const std::uint64_t address = it->start + (linear - it->linear);
      if (address >= it->end)
        return AddressClass::Unmapped;
      if (address >= it->initializedEnd)
        return AddressClass::Data;
      if (it->exec) {
        const int f = d.functionIndexCoarse(address);
        if (f < 0)
          return AddressClass::Unexplored;
        return d.functions[f].thunk     ? AddressClass::External
               : d.functions[f].library ? AddressClass::LibraryFunction
                                        : AddressClass::RegularFunction;
      }
      for (std::uint64_t back = 0; back < d.pointerSize && back <= address;
           ++back)
        if (d.slots.contains(address - back))
          return AddressClass::External;
      if (d.stringAt(address) || d.dataNames.contains(address))
        return AddressClass::Data;
      return AddressClass::Unexplored;
    };
    const auto rank = [](AddressClass cls) {
      switch (cls) {
      case AddressClass::LibraryFunction:
        return 6;
      case AddressClass::RegularFunction:
        return 5;
      case AddressClass::External:
        return 4;
      case AddressClass::Instruction:
        return 3;
      case AddressClass::Data:
        return 2;
      case AddressClass::Unexplored:
        return 1;
      case AddressClass::Unmapped:
        return 0;
      }
      return 0;
    };
    for (std::size_t b = 0; b < buckets; ++b) {
      AddressClass best = AddressClass::Unmapped;
      for (int s = 0; s < ::neverd::limits::worker::kListingOverviewSamples;
           ++s) {
        const long double position =
            (static_cast<long double>(b) +
             (s + 0.5L) / ::neverd::limits::worker::kListingOverviewSamples) /
            static_cast<long double>(buckets);
        const auto linear = std::min<std::uint64_t>(
            total - 1, static_cast<std::uint64_t>(position * total));
        const auto cls = classify(linear);
        if (rank(cls) > rank(best))
          best = cls;
      }
      classes[b] = static_cast<char>('0' + static_cast<int>(best));
    }
  }
  return {{"buckets", classes},
          {"total", hexAddress(total)},
          {"regions", std::move(regions)},
          {"generation", std::to_string(d.generation)}};
}

Json Listing::references(std::uint64_t address, const Json &payload,
                         bool reuseEntryScans) {
  auto &d = *impl_;
  const bool indexed = payload.value("source", "") == "index";
  if (indexed)
    discoverFunctions();
  else
    d.discover();
  d.build();
  d.buildEmbeddedReferences();
  const auto direction = stringField(
      payload, "direction", "to",
      ::neverd::limits::worker::kListingReferencesDirectionStringFieldMax);
  const auto offset =
      sizeField(payload, "offset", 0, std::numeric_limits<std::size_t>::max());
  const auto limit = std::max<std::size_t>(
      1, sizeField(
             payload, "limit",
             ::neverd::limits::worker::kListingReferencesLimitSizeFieldDefault,
             ::neverd::limits::worker::kListingMaxReferencePage));
  Json items = Json::array();
  std::size_t total = 0;
  // A printable-prefix alias enables reverse lookup by the text address;
  // it is not another outgoing relocation. Filter it before pagination.
  const auto embeddedAlias = [](std::uint64_t target, const Json &detail) {
    return target != jsonAddress(detail.at("to"));
  };
  const auto row = [&](std::uint64_t from, std::uint64_t to, RefKind kind) {
    const auto location = direction == "to" ? from : to;
    if (kind == RefKind::EmbeddedOffset) {
      auto item = d.embeddedDetails.at({from, to});
      item["address"] = hexAddress(location);
      item["kind"] = refKindName(kind);
      item["type"] = "e";
      item["text"] = item.at("description");
      item["function"] = "";
      return item;
    }
    const int f = d.metadataAt(location) ? -1 : d.functionIndexCoarse(location);
    Json item = {{"address", hexAddress(direction == "to" ? from : to)},
                 {"from", hexAddress(from)},
                 {"to", hexAddress(to)},
                 {"kind", refKindName(kind)},
                 {"type", std::string(1, refKindLetter(kind))},
                 {"text", d.locationText(direction == "to" ? from : to)},
                 {"function", f >= 0 ? d.ownerOf(f).name : std::string()}};
    if (f >= 0)
      item["function_address"] = hexAddress(d.ownerOf(f).entry);
    if (const auto *role = d.metadataRole(from, to)) {
      item["provenance"] = "metadata";
      item["metadata_role"] = *role;
    }
    return item;
  };
  if (direction == "to" || indexed) {
    // A computed target can be queried before its function was ever displayed.
    // Decode that owner first, so its recovered references supersede the raw
    // background scan regardless of navigation order.
    if (!indexed && d.functionDisasm && d.functionRecovery)
      (void)d.functionIndex(address);
    // An explicit request finishes the background index now; it is a
    // parallel decode of every function and completes quickly.
    while (d.indexState == Impl::IndexState::Idle ||
           d.indexState == Impl::IndexState::Building)
      d.indexStep();
    if (d.indexState == Impl::IndexState::Unavailable)
      throw Error("unsupported", d.indexError.empty()
                                     ? "References are unavailable"
                                     : d.indexError);
  }
  if (direction == "to") {
    auto [begin, end] = d.referencesTo(address);
    total = static_cast<std::size_t>(end - begin);
    for (auto it = begin + std::min(offset, total);
         it != end && items.size() < limit; ++it)
      items.push_back(row(it->from, it->to, it->kind));
  } else if (direction == "from" && indexed) {
    d.referenceIndex.forSource(address, [&](const Reference &ref) {
      if (ref.kind == RefKind::EmbeddedOffset &&
          embeddedAlias(ref.to, d.embeddedDetails.at({ref.from, ref.to})))
        return;
      if (total++ >= offset && items.size() < limit)
        items.push_back(row(ref.from, ref.to, ref.kind));
    });
  } else if (direction == "from") {
    if (const auto *record = d.metadataAt(address)) {
      total = record->fields.size();
      for (std::size_t i = std::min(offset, total);
           i < total && items.size() < limit; ++i) {
        const auto &field = record->fields[i];
        items.push_back(
            row(record->address + field.offset, field.target, RefKind::Offset));
      }
    } else if (!d.entryWithoutInstructionRefs(address, reuseEntryScans)) {
      std::vector<std::pair<std::uint64_t, RefKind>> refs;
      if (auto item = d.itemAt(address);
          item && item->kind == ItemKind::Instruction) {
        const auto &instruction = d.instructionOf(*item);
        if (instruction.target) {
          const auto kind = instruction.flow == Flow::Call ? RefKind::Call
                            : instruction.flow == Flow::Jump
                                ? RefKind::Jump
                                : RefKind::CondJump;
          refs.push_back({*instruction.target, kind});
        }
        for (const auto &ref : instruction.refs)
          refs.push_back(ref);
        address = instruction.address;
      } else if (auto slot = d.pointerAt(address)) {
        address = slot->slot;
        refs.push_back({slot->target, RefKind::Offset});
      } else if (d.candidatePointerRefs) {
        const auto page =
            takeJson(d.candidatePointerRefs(d.session, address, 1));
        for (const auto &candidate : page.at("refs"))
          if (jsonAddress(candidate[0]) == address)
            refs.push_back(
                {jsonAddress(candidate[1]), RefKind::CandidateOffset});
      }
      total = refs.size();
      for (std::size_t i = std::min(offset, total);
           i < total && items.size() < limit; ++i)
        items.push_back(row(address, refs[i].first, refs[i].second));
    }
    for (auto it = d.embeddedDetails.lower_bound({address, 0});
         it != d.embeddedDetails.end() && it->first.first == address; ++it) {
      if (embeddedAlias(it->first.second, it->second))
        continue;
      if (total >= offset && items.size() < limit)
        items.push_back(
            row(address, it->first.second, RefKind::EmbeddedOffset));
      ++total;
    }
  } else {
    throw Error("invalid_request", "direction must be to or from");
  }
  std::size_t virtualTotal = 0;
  const auto virtualRows = d.virtualReferences.page(
      address, direction == "to", offset > total ? offset - total : 0,
      limit - items.size(), virtualTotal);
  for (const auto &evidence : virtualRows) {
    const auto from = jsonAddress(evidence.at("from"));
    const auto to = jsonAddress(evidence.at("to"));
    const auto kind = *parseRefKind(evidence.at("kind").get<std::string>());
    auto item = row(from, to, kind);
    item.update(evidence);
    item["text"] = item["text"].get<std::string>() + " [virtual; " +
                   evidence.at("receiver_type").get<std::string>() + "; slot " +
                   evidence.at("slot_offset").get<std::string>() + "]";
    items.push_back(std::move(item));
  }
  total += virtualTotal;
  const bool complete = offset >= total || items.size() >= total - offset;
  return {{"items", std::move(items)},
          {"total", total},
          {"offset", offset},
          {"next_offset", complete ? Json(nullptr) : Json(offset + limit)},
          {"complete", complete},
          {"source", indexed ? "index" : "direct_references"},
          {"virtual_reference_coverage", "rendered_functions"}};
}

Json Listing::strings(const Json &payload) {
  auto &d = *impl_;
  d.build();
  const auto limit =
      sizeField(payload, "limit",
                ::neverd::limits::worker::kListingStringsLimitSizeFieldDefault,
                ::neverd::limits::worker::kListingStringsLimitSizeFieldMax);
  if (!limit)
    throw Error("invalid_request", "limit must be at least 1");
  const auto filter = foldText(stringField(payload, "filter"));
  const auto textLimit =
      payload.contains("text_limit")
          ? sizeField(
                payload, "text_limit",
                ::neverd::limits::worker::
                    kListingStringsTextLimitSizeFieldDefault,
                ::neverd::limits::worker::kListingStringsTextLimitSizeFieldMax)
          : std::numeric_limits<std::size_t>::max();
  if (!textLimit)
    throw Error("invalid_request",
                "String previews require a positive text_limit");
  const auto sort = stringField(
      payload, "sort", {},
      ::neverd::limits::worker::kListingStringsSortSortStringFieldMax);
  const bool descending = payload.value("descending", false);
  if (!sort.empty() && sort != "address" && sort != "length" &&
      sort != "type" && sort != "text")
    throw Error("invalid_request", "Unknown string sort field");
  Json items = Json::array();
  std::vector<std::size_t> order;
  const auto typeOf = [&](const auto &string) {
    const auto known = d.stringEncodings.find(string.encoding);
    const auto spelling = known == d.stringEncodings.end()
                              ? string.encoding
                              : known->second.spelling;
    return spelling.empty() ? std::string("C") : spelling;
  };
  for (std::size_t i = 0; i < d.strings.size(); ++i) {
    const auto &string = d.strings[i];
    // The classic type column: C for plain ASCII, else the encoding.
    const auto known = d.stringEncodings.find(string.encoding);
    const std::string spelling = known == d.stringEncodings.end()
                                     ? string.encoding
                                     : known->second.spelling;
    const std::string type = spelling.empty() ? std::string("C") : spelling;
    const auto address = hexAddress(string.address);
    if (!filter.empty() &&
        foldText(string.value).find(filter) == std::string::npos &&
        foldText(address).find(filter) == std::string::npos &&
        foldText(type).find(filter) == std::string::npos)
      continue;
    order.push_back(i);
  }
  if (!sort.empty()) {
    // Sort the complete filtered index, never just the returned page.
    const auto key =
        [&](std::size_t i) -> std::pair<std::uint64_t, std::string> {
      const auto &string = d.strings[i];
      if (sort == "address")
        return {string.address, {}};
      if (sort == "length")
        return {string.length, {}};
      return {0, foldText(sort == "type" ? typeOf(string) : string.value)};
    };
    std::vector<std::pair<std::pair<std::uint64_t, std::string>, std::size_t>>
        keyed;
    keyed.reserve(order.size());
    for (const auto i : order)
      keyed.emplace_back(key(i), i);
    std::stable_sort(
        keyed.begin(), keyed.end(), [&](const auto &a, const auto &b) {
          return descending ? a.first > b.first : a.first < b.first;
        });
    order.clear();
    for (const auto &entry : keyed)
      order.push_back(entry.second);
  }
  const auto total = order.size();
  const auto position =
      tablePagePosition(payload, total, limit,
                        [&](std::size_t index) -> std::optional<TableRowRange> {
                          return TableRowRange{d.strings[order[index]].address};
                        });
  const auto offset = position.offset;
  for (auto i = std::min(offset, total); i < total && items.size() < limit;
       ++i) {
    const auto &string = d.strings[order[i]];
    auto end = std::min(string.value.size(), textLimit);
    const bool truncated = end < string.value.size();
    if (truncated) {
      // Never split a UTF-8 code point at the byte bound.
      while (end &&
             (static_cast<unsigned char>(string.value[end]) & 0xC0) == 0x80)
        --end;
    }
    std::string text = string.value.substr(0, end);
    if (truncated)
      text += "\xe2\x80\xa6";
    items.push_back({{"address", hexAddress(string.address)},
                     {"length", string.length},
                     {"type", typeOf(string)},
                     {"text", std::move(text)},
                     {"text_truncated", truncated},
                     {"encoding", string.encoding}});
  }
  const bool complete = offset >= total || items.size() >= total - offset;
  Json result{{"items", std::move(items)},
              {"total", total},
              {"offset", offset},
              {"next_offset", complete ? Json(nullptr) : Json(offset + limit)},
              {"complete", complete}};
  position.annotate(result);
  return result;
}

Json Listing::stringReferences(const Json &payload) {
  auto &d = *impl_;
  d.discover();
  d.build();
  d.buildEmbeddedReferences();
  d.loadStringReferences();
  // The listing's text, names and instructions for the rows.
  class Source final : public StringReferenceSource {
  public:
    explicit Source(Impl &d) : d(d) {}
    std::string_view text(const StringReference &ref) const override {
      return std::string_view(d.strings[ref.string].value)
          .substr(ref.textOffset);
    }
    std::string_view encoding(const StringReference &ref) const override {
      return d.strings[ref.string].encoding;
    }
    std::string type(const StringReference &ref) const override {
      // The classic type column: C for plain ASCII, else the encoding.
      const auto &encoding = d.strings[ref.string].encoding;
      const auto known = d.stringEncodings.find(encoding);
      const std::string spelling =
          known == d.stringEncodings.end() ? encoding : known->second.spelling;
      return spelling.empty() ? std::string("C") : spelling;
    }
    std::optional<std::uint64_t>
    functionEntry(const StringReference &ref) const override {
      if (ref.kind == RefKind::EmbeddedOffset ||
          ref.kind == RefKind::CandidateOffset)
        return std::nullopt;
      const int f = d.functionIndexCoarse(ref.from);
      return f >= 0 ? std::optional(d.ownerOf(f).entry) : std::nullopt;
    }
    std::string_view functionName(const StringReference &ref) const override {
      if (ref.kind == RefKind::EmbeddedOffset ||
          ref.kind == RefKind::CandidateOffset)
        return {};
      const int f = d.functionIndexCoarse(ref.from);
      return f >= 0 ? std::string_view(d.ownerOf(f).name) : std::string_view();
    }
    std::string disassembly(std::uint64_t address) override {
      const auto embedded = d.embeddedDetails.lower_bound({address, 0});
      if (embedded != d.embeddedDetails.end() &&
          embedded->first.first == address)
        return embedded->second.at("description").get<std::string>();
      if (const int r = d.regionIndex(address); r >= 0 && !d.regions[r].exec)
        return d.locationText(address);
      return d.instructionTextAt(address);
    }

  private:
    Impl &d;
  } source(d);
  return d.stringReferenceTable.page(payload, source);
}

std::string Listing::nameAt(std::uint64_t address) {
  auto &d = *impl_;
  d.build();
  const int region = d.regionIndex(address);
  return d
      .nameOf(address,
              region >= 0 && d.regions[region].exec ? NameUse::Transfer
                                                    : NameUse::Data,
              {})
      .text;
}

std::optional<std::uint64_t> Listing::chunkOwner(std::uint64_t address) {
  auto &d = *impl_;
  d.discover();
  // Discovery can publish an entry absent from the caller's initial lookup.
  // Keep its identity before probing nearby functions for chunk ownership.
  if (neverd_func_find_by_addr(d.session, address) >= 0)
    return address;
  d.build();
  if (d.functionAtEntry(address))
    return address;
  if (const int f = d.functionIndex(address); f >= 0) {
    if (d.functions[f].chunkOf)
      return d.ownerOf(f).entry;
    // Operand coverage can be a decoy stream swallowing the real start.
    // Search for a proven start before accepting that weaker ownership.
    if (d.recoveredInstructions.contains(address))
      if (const auto found =
              d.recoveredFunctionIndex(address, d.functions[f].entry))
        return *found >= 0 ? std::optional(d.ownerOf(*found).entry)
                           : std::nullopt;
    // Bytecode and older engines retain their ordinary extent lookup.
    if (!d.functionDisasm || !d.functionRecovery)
      return d.ownerOf(f).entry;
  }
  if (!d.functionDisasm || !d.functionRecovery || d.regionIndex(address) < 0)
    return std::nullopt;
  const auto middle = std::lower_bound(
      d.functions.begin(), d.functions.end(), address,
      [](const Function &f, std::uint64_t value) { return f.entry < value; });
  auto left = middle, right = middle;
  for (std::size_t count = 0;
       count < ::neverd::limits::worker::kListingOwnerSearchFunctions;) {
    const auto before = left == d.functions.begin()
                            ? UINT64_MAX
                            : address - std::prev(left)->entry;
    const auto after =
        right == d.functions.end() ? UINT64_MAX : right->entry - address;
    if (std::min(before, after) >
        ::neverd::limits::worker::kListingOwnerSearchDistance)
      break;
    const auto candidate = before <= after ? --left : right++;
    if (candidate->chunkOf ||
        d.regionIndex(candidate->entry) != d.regionIndex(address))
      continue;
    ++count;
    (void)d.decode(static_cast<int>(candidate - d.functions.begin()));
  }
  const int declared = d.declaredFunctionIndex(address);
  const auto found = d.recoveredFunctionIndex(
      address,
      declared < 0 ? std::nullopt : std::optional(d.functions[declared].entry));
  return found && *found >= 0 ? std::optional(d.ownerOf(*found).entry)
                              : std::nullopt;
}

std::optional<std::uint64_t> Listing::resolveName(const std::string &name) {
  auto &d = *impl_;
  d.build();
  if (auto it = d.listingNames.find(name); it != d.listingNames.end())
    return it->second;
  // listingNames keeps only the names the listing gives functions; the others
  // show their engine's, a symbol's or the user's name.
  if (const auto *function = d.namedFunction(name))
    return function->entry;
  if (auto it = d.importTargets.find(name); it != d.importTargets.end())
    return it->second;
  if (auto it = d.exportAliases.find(name); it != d.exportAliases.end())
    return it->second;
  if (auto address = parseDummyName(name);
      address && d.regionIndex(*address) >= 0)
    return address;
  return std::nullopt;
}

namespace {
std::string_view itemKindName(ItemKind kind) {
  switch (kind) {
  case ItemKind::Instruction:
    return "instruction";
  case ItemKind::Byte:
    return "byte";
  case ItemKind::String:
    return "string";
  case ItemKind::Align:
    return "align";
  case ItemKind::Uninitialized:
    return "uninitialized";
  case ItemKind::Slot:
    return "slot";
  case ItemKind::Pointer:
    return "pointer";
  case ItemKind::SwitchEntry:
    return "switch_entry";
  case ItemKind::SwitchIndex:
    return "switch_index";
  case ItemKind::Data:
    return "data";
  case ItemKind::Metadata:
    return "metadata";
  case ItemKind::Repeat:
    return "repeat";
  }
  return "byte";
}
} // namespace

Json Listing::item(std::uint64_t address) {
  impl_->build();
  const auto item = impl_->itemAt(address);
  if (!item)
    return nullptr;
  Json result{{"start", hexAddress(item->start)},
              {"size", item->size},
              {"kind", itemKindName(item->kind)}};
  if (const auto *user = impl_->userItemOverlapping(item->start, 1)) {
    result["user"] = user->second.kind;
    result["definition_start"] = hexAddress(user->first);
    result["definition_size"] = user->second.size;
  }
  return result;
}

const std::string &Listing::stringOptions() const {
  return impl_->stringOptions;
}

void Listing::reindex() {
  impl_->indexState = Impl::IndexState::Idle;
  impl_->references.clear();
  impl_->referenceIndex.clear();
  impl_->accessWidths.clear();
  invalidate();
}

bool Listing::isImport(std::uint64_t address) {
  auto &d = *impl_;
  d.build();
  if (d.slots.contains(address))
    return true;
  const auto *function = d.functionAtEntry(address);
  return function && function->thunk;
}

Json Listing::blockLines(std::uint64_t start, std::uint64_t end) {
  auto &d = *impl_;
  d.build();
  Json lines = Json::array();
  const int f = d.functionIndex(start);
  if (f < 0)
    return lines;
  const auto &body = d.decode(f);
  const auto emit = [&](std::uint64_t address, const StyledText &text,
                        const char *kind) {
    lines.push_back({{"address", hexAddress(address)},
                     {"kind", kind},
                     {"text", text.text()},
                     {"spans", spansJson(text)}});
  };
  const auto &function = d.functions[f];
  if (start == function.entry && !function.chunkOf) {
    StyledText head;
    head.append(function.name,
                function.library ? ListingRole::LibraryName
                                 : ListingRole::CodeName,
                function.entry);
    if (d.processorImage)
      head.append(":", ListingRole::Punctuation);
    else
      head.append(" proc near", ListingRole::Directive);
    emit(start, head, "header");
  } else if (body.labels.contains(start) || start == function.entry) {
    StyledText label;
    label.append(d.nameOf(start, NameUse::Transfer, {}).text,
                 ListingRole::Label, start);
    label.append(":", ListingRole::Punctuation);
    emit(start, label, "label");
  }
  const auto emitInstruction = [&](const Instruction &instruction,
                                   const DecodedFunction *frame) {
    StyledText text = d.instructionText(instruction, 0, {}, frame);
    const auto comment =
        takeString(neverd_annotation_get(d.session, instruction.address));
    if (!comment.empty())
      d.appendComment(text, comment, ListingRole::Comment, 0);
    emit(instruction.address, text, "insn");
  };
  if (body.instructionIndex.empty()) {
    auto it =
        std::lower_bound(body.instructions.begin(), body.instructions.end(),
                         start, [](const Instruction &i, std::uint64_t value) {
                           return i.address < value;
                         });
    for (; it != body.instructions.end() && it->address < end; ++it)
      emitInstruction(*it, &body);
  } else {
    auto it = std::lower_bound(
        body.instructionIndex.begin(), body.instructionIndex.end(), start,
        [](const auto &i, std::uint64_t value) { return i.address < value; });
    for (; it != body.instructionIndex.end() && it->address < end; ++it) {
      Item item;
      item.start = it->address;
      item.size = it->size;
      item.function = f;
      item.index = it - body.instructionIndex.begin();
      item.pagedCode = item.index >= body.instructions.size();
      emitInstruction(d.instructionOf(item), item.pagedCode ? nullptr : &body);
    }
  }
  return lines;
}

const Json &Listing::functionRows() {
  auto &d = *impl_;
  if (d.built || d.discovered)
    return uncachedFunctionRows();
  const auto count = neverd_func_count(d.session);
  if (!d.functionRowsCache.is_null() &&
      d.functionRowsGeneration == d.generation &&
      d.functionRowsCache.size() == static_cast<std::size_t>(count))
    return d.functionRowsCache;
  auto rows = d.cache.query(
      "initial-functions-" + std::to_string(count),
      [&] { return Json(uncachedFunctionRows()); },
      [&](const Json &value) {
        return !d.discovered && neverd_func_count(d.session) == count &&
               value.is_array() &&
               value.size() == static_cast<std::size_t>(count);
      });
  d.functionRowsCache = std::move(rows);
  d.functionRowsGeneration = d.generation;
  return d.functionRowsCache;
}

const Json &Listing::uncachedFunctionRows() {
  auto &d = *impl_;
  d.build();
  // functionRows() is the whole demangled catalog. Past the budget the
  // functions operation reads functionWindow() instead.
  if (d.listedFunctions.size() >
      ::neverd::limits::worker::kEngineMaxFunctionRows)
    throw Error("budget_exceeded",
                "The function index exceeds one million entries");
  if (d.functionRowsGeneration != d.generation ||
      d.functionRowsCache.is_null()) {
    d.functionRowsCache = d.functionTable(d.functions);
    d.functionRowsGeneration = d.generation;
  }
  return d.functionRowsCache;
}

Listing::FunctionWindowStatus
Listing::functionWindow(const FunctionWindowRequest &request,
                        FunctionWindow &window, const QueryControl &control) {
  auto &d = *impl_;
  // Before discovery, use the saved table when one is expected. On larger
  // interactive opens, go straight to the bounded address window below.
  const auto counted = neverd_func_count(d.session);
  if (!d.built && !d.discovered && counted >= 0 &&
      d.cacheWholeTable(static_cast<std::size_t>(counted)))
    return FunctionWindowStatus::FitsIndex;
  const bool addressWindow =
      request.filter.empty() &&
      (request.sort.empty() || request.sort == "address");
  // A warm overview and first viewport can be answered without building
  // the listing. Preserve that property for the function pane between them.
  if (d.allowSteppedDiscovery && !d.discovered && d.initialPage &&
      counted > ::neverd::limits::worker::
                    kEngineExecuteImplFunctionsLimitSizeFieldMax &&
      addressWindow && !request.descending && !request.offset &&
      !request.hasSeek && !request.hasFrom) {
    const auto page = d.cache.query(
        "initial-function-window-" + std::to_string(counted) + "-" +
            std::to_string(request.limit),
        [&] {
          d.build();
          Json rows = Json::array();
          for (const auto index : d.listedFunctions) {
            if (rows.size() == request.limit)
              break;
            rows.push_back(d.functionRow(d.functions[index]));
          }
          return Json{{"total", d.listedFunctions.size()},
                      {"rows", std::move(rows)}};
        },
        [&](const Json &value) {
          if (!value.is_object() || !value.at("total").is_number_unsigned() ||
              !value.at("rows").is_array())
            return false;
          const auto total = value.at("total").get<std::size_t>();
          return total <= static_cast<std::size_t>(counted) &&
                 value.at("rows").size() == std::min(total, request.limit);
        });
    window.rows = page.at("rows");
    window.total = page.at("total").get<std::size_t>();
    window.offset = 0;
    return FunctionWindowStatus::Served;
  }
  d.build();
  const auto &listed = d.listedFunctions;
  // The resident index already has every entry in address order. Demangle
  // and publish just the requested rows, even when the full table would fit.
  if (!addressWindow &&
      listed.size() <= ::neverd::limits::worker::kEngineMaxFunctionRows)
    return FunctionWindowStatus::FitsIndex;
  if (request.hasSeek && (!request.limit || request.hasFrom))
    throw Error("invalid_request",
                "Address selection requires a positive limit and no cursor");
  if (!addressWindow) {
    const CatalogQueryKey key{d.generation, std::string(request.filter),
                              std::string(request.sort), request.descending};
    if (d.functionWindowKey != key) {
      const bool narrow =
          d.functionWindowKey &&
          std::get<0>(*d.functionWindowKey) == d.generation &&
          !std::get<1>(*d.functionWindowKey).empty() &&
          request.filter.find(std::get<1>(*d.functionWindowKey)) !=
              std::string_view::npos &&
          std::get<2>(*d.functionWindowKey) == request.sort &&
          std::get<3>(*d.functionWindowKey) == request.descending;
      const auto &candidates = narrow ? d.functionWindowOrder : listed;
      std::vector<std::uint32_t> order;
      if (request.filter.empty())
        order.reserve(candidates.size());
      const auto matches = [&](std::string_view value) {
        return foldText(value).find(request.filter) != std::string::npos;
      };
      for (std::size_t i = 0; i < candidates.size(); ++i) {
        queryCheckpoint(control, "search", i, candidates.size(),
                        "Searching functions");
        const auto &function = d.functions[candidates[i]];
        if (request.filter.empty() || matches(function.name) ||
            matches(function.engineName) ||
            matches(hexAddress(function.entry)) ||
            matches(d.demangledName(function.name)))
          order.push_back(candidates[i]);
      }
      queryCheckpoint(control, "search", candidates.size(), candidates.size(),
                      "Searching functions");
      if (!narrow && request.sort == "address") {
        if (request.descending)
          std::reverse(order.begin(), order.end());
      } else if (!narrow && !request.sort.empty()) {
        std::vector<std::pair<TableSortKey, std::uint32_t>> keyed;
        keyed.reserve(order.size());
        for (const auto index : order) {
          queryCheckpoint(control, "sort_keys", keyed.size(), order.size(),
                          "Preparing function order");
          const auto &function = d.functions[index];
          TableSortKey sortKey;
          if (request.sort == "size")
            sortKey.first = function.end - function.entry;
          else if (request.sort == "name")
            sortKey = tableTextSortKey(function.name);
          else if (request.sort == "engine_name" &&
                   function.engineName != function.name)
            sortKey = tableTextSortKey(function.engineName);
          else if (request.sort == "demangled_name")
            sortKey = tableTextSortKey(d.demangledName(function.name));
          keyed.emplace_back(std::move(sortKey), index);
        }
        std::uint64_t comparisons = 0;
        std::stable_sort(
            keyed.begin(), keyed.end(), [&](const auto &a, const auto &b) {
              queryCheckpoint(control, "sort", comparisons++, 0,
                              "Sorting functions");
              return request.descending ? b.first < a.first : a.first < b.first;
            });
        for (std::size_t i = 0; i < order.size(); ++i)
          order[i] = keyed[i].second;
      }
      d.functionWindowOrder = std::move(order);
      d.functionWindowKey = key;
    }
    const auto &order = d.functionWindowOrder;
    std::size_t start = 0;
    if (request.hasFrom)
      start = std::upper_bound(order.begin(), order.end(), request.from,
                               [&](std::uint64_t value, std::uint32_t index) {
                                 return request.descending
                                            ? value > d.functions[index].entry
                                            : value < d.functions[index].entry;
                               }) -
              order.begin();
    auto offset = request.offset;
    if (request.hasSeek) {
      const auto found =
          std::find_if(order.begin(), order.end(), [&](auto index) {
            return d.functions[index].entry == request.seek;
          });
      if (found == order.end())
        throw Error("not_found",
                    "No table row is at " + hexAddress(request.seek));
      window.selectedIndex = static_cast<std::size_t>(found - order.begin());
      window.selectedAddress = request.seek;
      offset = *window.selectedIndex / request.limit * request.limit;
    }
    window.total = order.size() - start;
    window.offset = offset;
    window.rows = Json::array();
    for (auto i = std::min(offset, window.total);
         i < window.total && window.rows.size() < request.limit; ++i)
      window.rows.push_back(d.functionRow(d.functions[order[start + i]]));
    return FunctionWindowStatus::Served;
  }
  // listedFunctions is address order. Descending address order reads it
  // backwards; an empty sort does not, even when descending is set.
  const bool reverse = request.sort == "address" && request.descending;
  const auto count = listed.size();
  const auto lower = [&](std::uint64_t address) {
    return std::lower_bound(listed.begin(), listed.end(), address,
                            [&](std::uint32_t index, std::uint64_t value) {
                              return d.functions[index].entry < value;
                            });
  };
  std::size_t start = 0;
  if (request.hasFrom) {
    if (reverse)
      start = count -
              static_cast<std::size_t>(lower(request.from) - listed.begin());
    else
      start = static_cast<std::size_t>(
          std::upper_bound(listed.begin(), listed.end(), request.from,
                           [&](std::uint64_t value, std::uint32_t index) {
                             return value < d.functions[index].entry;
                           }) -
          listed.begin());
  }
  const auto suffix = count - start;
  const auto place = [&](std::size_t ascending) -> std::optional<std::size_t> {
    if (reverse) {
      const auto descending = count - 1 - ascending;
      if (descending < start)
        return std::nullopt;
      return descending - start;
    }
    if (ascending < start)
      return std::nullopt;
    return ascending - start;
  };
  const auto entryOf = [&](std::size_t suffixIndex) -> const Function & {
    const auto ascending =
        reverse ? count - 1 - (start + suffixIndex) : start + suffixIndex;
    return d.functions[listed[ascending]];
  };
  auto offset = request.offset;
  if (request.hasSeek) {
    const auto it = lower(request.seek);
    if (it == listed.end() || d.functions[*it].entry != request.seek)
      throw Error("not_found",
                  "No table row is at " + hexAddress(request.seek));
    const auto at = place(static_cast<std::size_t>(it - listed.begin()));
    if (!at)
      throw Error("not_found",
                  "No table row is at " + hexAddress(request.seek));
    window.selectedIndex = *at;
    window.selectedAddress = request.seek;
    offset = *at / request.limit * request.limit;
  }
  Json rows = Json::array();
  for (auto index = std::min(offset, suffix);
       index < suffix && rows.size() < request.limit; ++index)
    rows.push_back(d.functionRow(entryOf(index)));
  window.rows = std::move(rows);
  window.total = suffix;
  window.offset = offset;
  return FunctionWindowStatus::Served;
}

Listing::NameWindowStatus
Listing::nameWindow(std::string_view filter, std::string_view sort,
                    bool descending, bool hasSeek, std::uint64_t seek,
                    std::size_t offset, std::size_t limit, NameWindow &window,
                    const QueryControl &control) {
  auto &d = *impl_;
  d.build();
  const auto total = d.listedFunctions.size() + d.dataNames.size() +
                     d.slots.size() + d.strings.size() + d.switchTables.size();
  if (total <= ::neverd::limits::worker::kEngineMaxFunctionRows)
    return NameWindowStatus::FitsIndex;
  if (hasSeek && !limit)
    throw Error("invalid_request",
                "Address selection requires a positive limit and no cursor");
  if (!filter.empty() || !sort.empty()) {
    const CatalogQueryKey key{d.generation, std::string(filter),
                              std::string(sort), descending};
    if (d.nameWindowKey != key) {
      std::vector<NameRow> rows;
      if (filter.empty())
        rows.reserve(total);
      std::deque<std::string> text;
      std::size_t done = 0;
      const auto add = [&](std::uint64_t address, std::string_view name,
                           std::string_view kind) {
        queryCheckpoint(control, "search", done++, total, "Searching names");
        if (filter.empty() || foldText(name).find(filter) != std::string::npos)
          rows.push_back({address, name, kind});
      };
      for (const auto index : d.listedFunctions) {
        const auto &function = d.functions[index];
        add(function.entry, function.name,
            function.thunk     ? "thunk"
            : function.library ? "library"
                               : "function");
      }
      for (const auto &[address, name] : d.dataNames)
        add(address, name, "data");
      for (const auto &[address, slot] : d.slots)
        add(address, slot.label, "import");
      for (const auto &string : d.strings)
        add(string.address, string.name, "string");
      for (const auto &[address, table] : d.switchTables) {
        text.push_back(d.switchTableName(table));
        add(address, text.back(), "data");
      }
      queryCheckpoint(control, "search", total, total, "Searching names");
      if (!sort.empty()) {
        std::vector<std::pair<TableSortKey, NameRow>> keyed;
        keyed.reserve(rows.size());
        for (const auto &row : rows) {
          queryCheckpoint(control, "sort_keys", keyed.size(), rows.size(),
                          "Preparing name order");
          TableSortKey sortKey;
          if (sort == "address")
            sortKey.first = row.address;
          else if (sort == "name")
            sortKey = tableTextSortKey(row.name);
          else if (sort == "kind")
            sortKey = tableTextSortKey(row.kind);
          keyed.emplace_back(std::move(sortKey), row);
        }
        std::uint64_t comparisons = 0;
        std::stable_sort(
            keyed.begin(), keyed.end(), [&](const auto &a, const auto &b) {
              queryCheckpoint(control, "sort", comparisons++, 0,
                              "Sorting names");
              return descending ? b.first < a.first : a.first < b.first;
            });
        for (std::size_t i = 0; i < rows.size(); ++i)
          rows[i] = keyed[i].second;
      }
      d.nameWindowRows = std::move(rows);
      d.nameWindowText.swap(text);
      d.nameWindowKey = key;
    }
    const auto &rows = d.nameWindowRows;
    if (hasSeek) {
      const auto found =
          std::find_if(rows.begin(), rows.end(),
                       [&](const auto &row) { return row.address == seek; });
      if (found == rows.end())
        throw Error("not_found", "No table row is at " + hexAddress(seek));
      window.selectedIndex = static_cast<std::size_t>(found - rows.begin());
      window.selectedAddress = seek;
      offset = *window.selectedIndex / limit * limit;
    }
    window.items = Json::array();
    for (auto i = std::min(offset, rows.size());
         i < rows.size() && window.items.size() < limit; ++i)
      window.items.push_back({{"name", rows[i].name},
                              {"address", hexAddress(rows[i].address)},
                              {"kind", rows[i].kind}});
    window.total = rows.size();
    window.offset = offset;
    return NameWindowStatus::Served;
  }
  if (hasSeek) {
    const auto begin = d.listedFunctions.begin();
    const auto found =
        std::lower_bound(begin, d.listedFunctions.end(), seek,
                         [&](std::uint32_t index, std::uint64_t value) {
                           return d.functions[index].entry < value;
                         });
    std::optional<std::size_t> selected;
    if (found != d.listedFunctions.end() && d.functions[*found].entry == seek) {
      selected = static_cast<std::size_t>(found - begin);
    } else {
      auto index = d.listedFunctions.size();
      const auto scan = [&](auto &&entries, auto &&addressOf) {
        if (selected)
          return;
        for (const auto &entry : entries) {
          if (addressOf(entry) == seek) {
            selected = index;
            return;
          }
          ++index;
        }
      };
      scan(d.dataNames, [](const auto &entry) { return entry.first; });
      scan(d.slots, [](const auto &entry) { return entry.first; });
      scan(d.strings, [](const auto &entry) { return entry.address; });
      scan(d.switchTables, [](const auto &entry) { return entry.first; });
    }
    if (!selected)
      throw Error("not_found", "No table row is at " + hexAddress(seek));
    window.selectedIndex = *selected;
    window.selectedAddress = seek;
    offset = *selected / limit * limit;
  }
  window.items = Json::array();
  std::size_t cursor = 0;
  const auto take = [&](std::size_t count, auto &&emit) {
    if (window.items.size() < limit && offset < cursor + count) {
      const auto first = offset > cursor ? offset - cursor : 0;
      for (auto local = first; local < count && window.items.size() < limit;
           ++local)
        window.items.push_back(emit(local));
    }
    cursor += count;
  };
  const auto takeMap = [&](const auto &entries, auto &&emit) {
    const auto count = entries.size();
    if (window.items.size() < limit && offset < cursor + count) {
      const auto first = offset > cursor ? offset - cursor : 0;
      std::size_t local = 0;
      for (const auto &entry : entries) {
        if (local >= first)
          window.items.push_back(emit(entry));
        ++local;
        if (window.items.size() >= limit)
          break;
      }
    }
    cursor += count;
  };
  take(d.listedFunctions.size(), [&](std::size_t local) {
    const auto &function = d.functions[d.listedFunctions[local]];
    const char *kind = function.thunk     ? "thunk"
                       : function.library ? "library"
                                          : "function";
    return Json{{"name", function.name},
                {"address", hexAddress(function.entry)},
                {"kind", kind}};
  });
  takeMap(d.dataNames, [](const auto &entry) {
    return Json{{"name", entry.second},
                {"address", hexAddress(entry.first)},
                {"kind", "data"}};
  });
  takeMap(d.slots, [](const auto &entry) {
    return Json{{"name", entry.second.label},
                {"address", hexAddress(entry.first)},
                {"kind", "import"}};
  });
  take(d.strings.size(), [&](std::size_t local) {
    const auto &string = d.strings[local];
    return Json{{"name", string.name},
                {"address", hexAddress(string.address)},
                {"kind", "string"}};
  });
  takeMap(d.switchTables, [&](const auto &entry) {
    return Json{{"name", d.switchTableName(entry.second)},
                {"address", hexAddress(entry.first)},
                {"kind", "data"}};
  });
  window.total = total;
  window.offset = offset;
  return NameWindowStatus::Served;
}

void Listing::build() { impl_->build(); }
bool Listing::standing() const {
  const auto &d = *impl_;
  return d.built && !d.namesStale &&
         neverd_func_count(d.session) == d.builtFunctionCount;
}

const std::unordered_map<std::string, std::string> &Listing::functionAliases() {
  impl_->build();
  return impl_->aliases;
}

Json Listing::names() {
  auto &d = *impl_;
  d.build();
  Json items = Json::array();
  for (const auto &function : d.functions)
    if (!function.chunkOf)
      items.push_back({{"name", function.name},
                       {"address", hexAddress(function.entry)},
                       {"kind", function.thunk     ? "thunk"
                                : function.library ? "library"
                                                   : "function"}});
  std::vector<std::pair<std::uint64_t, const std::string *>> data;
  data.reserve(d.dataNames.size());
  for (const auto &[address, name] : d.dataNames)
    data.emplace_back(address, &name);
  std::sort(data.begin(), data.end());
  for (const auto &[address, name] : data)
    items.push_back(
        {{"name", *name}, {"address", hexAddress(address)}, {"kind", "data"}});
  for (const auto &[address, slot] : d.slots)
    items.push_back({{"name", slot.label},
                     {"address", hexAddress(address)},
                     {"kind", "import"}});
  for (const auto &string : d.strings)
    items.push_back({{"name", string.name},
                     {"address", hexAddress(string.address)},
                     {"kind", "string"}});
  for (const auto &[address, table] : d.switchTables)
    items.push_back({{"name", d.switchTableName(table)},
                     {"address", hexAddress(address)},
                     {"kind", "data"}});
  return items;
}

void Listing::loadSwitches() { impl_->loadSwitches(); }

Json Listing::regions() {
  auto &d = *impl_;
  d.build();
  Json items = Json::array();
  for (const auto &region : d.regions) {
    std::string flags;
    flags += region.read ? 'R' : '-';
    flags += region.write ? 'W' : '-';
    flags += region.exec ? 'X' : '-';
    items.push_back({{"name", region.name},
                     {"address", hexAddress(region.start)},
                     {"start", hexAddress(region.start)},
                     {"end", hexAddress(region.end)},
                     {"size", hexAddress(region.end - region.start)},
                     {"initialized_end", hexAddress(region.initializedEnd)},
                     {"flags", flags},
                     {"alignment", region.alignment},
                     {"class", region.exec                             ? "CODE"
                               : region.initializedEnd == region.start ? "BSS"
                               : region.write ? "DATA"
                                              : "CONST"}});
  }
  return items;
}

Json Listing::assemblySymbols(std::uint64_t address) {
  impl_->build();
  Json result = Json::object();
  const auto item = impl_->itemAt(address);
  if (!item || item->function < 0)
    return result;
  const auto &body = impl_->decode(item->function);
  std::set<std::string> ambiguous;
  for (const auto &[offset, bytes] : body.frame) {
    const auto name = impl_->frameName(body, offset);
    if (ambiguous.contains(name))
      continue;
    if (result.contains(name) && result[name] != offset) {
      result.erase(name);
      ambiguous.insert(name);
    } else {
      result[name] = offset;
    }
  }
  return result;
}

} // namespace neverd::worker

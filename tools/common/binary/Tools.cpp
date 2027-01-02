//===- Tools.cpp - Shared binary tools and what they return ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The tool catalog, argument checks, and the model-facing result shapes.
///
//===----------------------------------------------------------------------===//

#include "Tools.h"

#include "../reading/Reading.h"
#include "ARMModes.h"
#include "ResourceLimits.h"

#include "neverd/sdk/AssemblyView.h"
#include "neverd/sdk/Limits.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <map>
#include <set>
#include <string_view>

namespace neverd::binary_tools {
namespace {
using Ordered = nlohmann::ordered_json;
using limits::binary_tools::DefaultOverviewRows;
using limits::binary_tools::MaxFunctionSize;

//===----------------------------------------------------------------------===//
// The catalog
//===----------------------------------------------------------------------===//

Json integer(std::int64_t Minimum, std::int64_t Maximum) {
  return {{"type", "integer"}, {"minimum", Minimum}, {"maximum", Maximum}};
}

Tool listedTool(const char *Name, const char *Operation,
                const char *Description, Json Schema) {
  // Guard page continuations, addresses and copies of a module read at
  // an earlier revision against intervening analysis.
  auto &Properties = Schema.at("properties");
  if (Properties.contains("offset") || Properties.contains("address") ||
      Properties.contains("ir"))
    Properties["expected_revision"] = {{"type", "string"}};
  Json Listed{{"name", Name},
              {"description", Description},
              {"inputSchema", std::move(Schema)},
              {"annotations",
               {{"readOnlyHint", true},
                {"destructiveHint", false},
                {"idempotentHint", true},
                {"openWorldHint", false}}}};
  return {Operation, std::move(Listed)};
}

Tool tool(const char *Name, const char *Operation, const char *Description,
          Json Properties = Json::object(),
          std::vector<std::string> Required = {},
          std::vector<std::string> OneOf = {}) {
  Json Schema{{"type", "object"},
              {"properties", std::move(Properties)},
              {"additionalProperties", false}};
  if (!Required.empty())
    Schema["required"] = std::move(Required);
  for (const auto &Key : OneOf)
    Schema["oneOf"].push_back({{"required", Json::array({Key})}});
  return listedTool(Name, Operation, Description, std::move(Schema));
}

/// A bounded page, with what else the tool takes.
Json page(Json Properties = Json::object()) {
  Json Page{
      {"offset", integer(0, 2147483647)},
      {"limit",
       integer(
           1,
           ::neverd::limits::binary_tools::kToolsPagePageLimitIntegerMaximum)}};
  Page.update(Properties);
  return Page;
}

const Json Filter{
    {"type", "string"},
    {"maxLength", ::neverd::limits::binary_tools::kToolsFilterMaxLength}};
// A function or import by name, or by exact hexadecimal address.
const Json Node{
    {"type", "string"},
    {"minLength", 1},
    {"maxLength", ::neverd::limits::binary_tools::kToolsNodeMaxLength}};
const Json Flag{{"type", "boolean"}};
const Json CodeFormat{{"type", "string"}, {"enum", {"text", "json"}}};

Json nodes() {
  return {{"type", "array"},
          {"items", Node},
          {"maxItems", ::neverd::limits::binary_tools::kToolsNodesMaxItems}};
}

std::vector<Tool> catalog() {
  const auto Depth = integer(
      1, ::neverd::limits::binary_tools::kToolsCatalogDepthIntegerMaximum);
  std::vector<Tool> Tools{
      tool("project_metadata", "metadata",
           "Read metadata for the explicitly opened NeverD input."),
      tool("inspect_binary_overview", "binary_overview",
           "Identify an object and discover its document readers. A native "
           "image also has entry points, a section sample, currently known "
           "function count and top function/import rows. Use list_functions "
           "for discovery.",
           {{"limit", integer(1, DefaultOverviewRows)}}),
      tool("inspect_binary", "binary_layout",
           "Read the engine's headers, sections, segments, exports or "
           "relocations. "
           "Table views support offset, limit and a name filter. Sections "
           "include "
           "the virtual address, on-disk offset, sizes and permissions.",
           page({{"view",
                  {{"type", "string"},
                   {"enum",
                    {"headers", "sections", "segments", "exports",
                     "relocations"}}}},
                 {"filter", Filter}}),
           {"view"}),
      tool(
          "read_file_bytes", "file_bytes",
          "Read original input bytes by 0x-prefixed file offset, including "
          "headers and unmapped data. Returns hex data and the next file "
          "offset.",
          {{"file_offset",
            {{"type", "string"}, {"maxLength", 18}, {"format", "file-offset"}}},
           {"size", integer(1, ::neverd::limits::binary_tools::
                                   kToolsCatalogReadBytesSizeIntegerMaximum)}},
          {"file_offset"}),
      tool("list_functions", "functions",
           "Read a function page filtered by name, size or classification. "
           "Preserve the revision and filters across pages.",
           page({{"filter", Filter},
                 {"sort",
                  {{"type", "string"}, {"enum", {"address", "name", "size"}}}},
                 {"descending", Flag},
                 {"min_size", integer(0, MaxFunctionSize)},
                 {"max_size", integer(0, MaxFunctionSize)},
                 {"category",
                  {{"type", "string"},
                   {"enum", {"regular", "library", "thunk", "exported"}}}}})),
      tool("read_disassembly", "disasm",
           "Read an instruction window at an address (0x... or a name). "
           "Optionally match a mnemonic or operand text within that window; "
           "next_address continues to the next window. Use format=json "
           "for a single JSON object with a text field.",
           {{"address", address()},
            {"format", CodeFormat},
            {"mnemonic", Filter},
            {"operand_contains", Filter},
            {"limit",
             integer(1, ::neverd::limits::binary_tools::
                            kToolsCatalogReadDisassemblyLimitIntegerMaximum)}},
           {"address"}),
      tool(
          "list_script_code", ScriptListOperation,
          "List functions (default) or archive components, optionally by "
          "name filter. For matching lines use part=matches, view=source "
          "or instructions and a nonempty literal filter. Matches ignore "
          "case. Read a hit with read_script_code using its id as function, "
          "its row offset, view and component (default member if omitted). "
          "IDs are not addresses. Continue this list at next_offset.",
          page({{"part",
                 {{"type", "string"},
                  {"enum", {"components", "functions", "matches"}}}},
                {"component", integer(0, std::numeric_limits<int>::max())},
                {"filter", Filter},
                {"view",
                 {{"type", "string"}, {"enum", {"source", "instructions"}}}}})),
      tool("read_script_code", ScriptCodeOperation,
           "Read one function from list_script_code by numeric component "
           "and function id. Defaults to the document root. Request source "
           "or original VM instructions explicitly with view. If omitted, "
           "read source when available, otherwise instructions. Offset counts "
           "lines or instruction rows, not addresses. Continue at next_offset.",
           page({{"component", integer(0, std::numeric_limits<int>::max())},
                 {"function", integer(0, std::numeric_limits<int>::max())},
                 {"view",
                  {{"type", "string"}, {"enum", {"source", "instructions"}}}},
                 {"format", CodeFormat}})),
      tool("list_python_code", PythonListOperation,
           "List this Python bytecode input's code objects (the module, "
           "each function, class body and comprehension) by name and id, "
           "with how far NeverD reads each: reconstructed_source or "
           "disassembly_only.",
           page({{"filter", Filter}})),
      tool("read_python_code", PythonCodeOperation,
           "Read this Python bytecode input, or one code object of it by "
           "name or id: its source where NeverD reconstructs it, else its "
           "instructions, each operand with what it stands for (constant, "
           "name, local, comparison) and the constants listed after. "
           "Continue at next_offset.",
           {{"function", Node},
            {"offset", integer(0, std::numeric_limits<int>::max())},
            {"limit",
             integer(1, ::neverd::limits::binary_tools::
                            kToolsCatalogReadPythonCodeLimitIntegerMaximum)},
            {"format", CodeFormat}}),
      tool("list_wasm_module", WasmModuleOperation,
           "Inspect WebAssembly functions (default, filter by name), data, "
           "summary counts, imports, exports, types, tables, elements or tags. "
           "Use function_index including imports for instructions, exceptions, "
           "calls, direct callers or a direct path to target_index. Use flow "
           "to trace arguments, results and memory, fields for memory only. "
           "Optional max_depth for path, flow and fields. Check "
           "analysis_complete. "
           "Part slot requires slot, optional table and known env.tableBase "
           "as table_base. Initial state only. Continue at next_offset.",
           page({{"part",
                  {{"type", "string"},
                   {"enum",
                    {"functions", "data", "summary", "imports", "exports",
                     "types", "tables", "elements", "tags", "slot",
                     "instructions", "calls", "exceptions", "callers", "path",
                     "flow", "fields"}}}},
                 {"function_index", integer(0, UINT32_MAX)},
                 {"target_index", integer(0, UINT32_MAX)},
                 {"reuse_summaries", {{"type", "boolean"}}},
                 {"max_depth", Depth},
                 {"table", integer(0, UINT32_MAX)},
                 {"slot", integer(0, UINT32_MAX)},
                 {"table_base", integer(0, UINT32_MAX)},
                 {"filter", Filter}})),
      tool("read_wasm_source", WasmSourceOperation,
           "Read the C NeverD recovers from this WebAssembly module, or "
           "from one definition by function name or exact function_index. "
           "Set infer_fields to project candidate fields with offset names. "
           "Use list_wasm_module for indices, instructions and calls. The C "
           "reads linear memory at "
           "plain addresses, the data segments' addresses. left_out names "
           "a function the C leaves out and why. Continue at next_offset.",
           {{"function", Node},
            {"function_index", integer(0, UINT32_MAX)},
            {"infer_fields", {{"type", "boolean"}}},
            {"offset", integer(0, std::numeric_limits<int>::max())},
            {"limit",
             integer(1, ::neverd::limits::binary_tools::
                            kToolsCatalogReadWasmSourceLimitIntegerMaximum)},
            {"format", CodeFormat}}),
      tool(
          arm_modes::AssumeOperation, arm_modes::AssumeOperation,
          "Decode functions of this 32-bit ARM image as ARM or Thumb code "
          "for this session only, where the image does not record the "
          "mode. Read each entry's bytes first. Adds to or changes earlier "
          "assumptions; an empty list drops them. Nothing is saved: name "
          "each assumed mode in your answer.",
          {{"modes",
            {{"type", "array"},
             {"maxItems", ::neverd::limits::binary_tools::
                              kToolsCatalogAssumeArmModesMaxItems},
             {"items",
              {{"type", "object"},
               {"properties",
                {{"address",
                  {{"type", "string"}, {"maxLength", 18}, {"format", "hex64"}}},
                 {"mode", {{"type", "string"}, {"enum", {"arm", "thumb"}}}}}},
               {"additionalProperties", false},
               {"required", {"address", "mode"}}}}}}},
          {"modes"}),
      tool(
          "read_decompilation", "decompile",
          "Read one function's pseudocode (source: its own language; or "
          "C, Rust, Go) or IR. Read-only views: fast for a quick single-body "
          "approximation; asm for original instructions in the function's "
          "language (naked view, Go comment block), asm-c to force C. "
          "Append -att for native x86 AT&T, including fallback in Go. "
          "Resolved names are comments, not changed operands. Omit "
          "source_options for read-only views. Source starts at the "
          "definition; prelude=true "
          "adds includes and declarations. C is "
          "abbreviated as the header's legend says; exact=true gives the "
          "engine's spelling. Returns a JSON header followed by code. With "
          "format=json the code is in the text field of one JSON object. "
          "source_options.symbolic toggles source simplification; for llvmc "
          "custom optimization supply llvm_passes, a subset run in engine "
          "order. Options are request-local; repeat them for each page.",
          page({{"limit",
                 integer(
                     1, ::neverd::limits::binary_tools::
                            kToolsCatalogReadDecompilationLimitIntegerMaximum)},
                {"address", address()},
                {"format", CodeFormat},
                {"source_options", sourceOptionsSchema()},
                {"prelude", Flag},
                {"exact", Flag},
                {"representation", decompilationRepresentationSchema()}}),
          {"address"}),
      tool("read_bytes", "bytes",
           "Read up to 4096 mapped bytes at a virtual address.",
           {{"address", address()},
            {"size", integer(1, ::neverd::limits::binary_tools::
                                    kToolsCatalogReadBytesSizeIntegerMaximum)}},
           {"address"}),
      tool(
          "list_xrefs", "xrefs",
          "Read references at a virtual address. source=index uses the "
          "reference index at that exact address without preparing a new CFG. "
          "It can miss targets requiring further recovery.",
          page({{"address", address()},
                {"source", {{"type", "string"}, {"enum", {"direct", "index"}}}},
                {"direction", {{"type", "string"}, {"enum", {"to", "from"}}}}}),
          {"address"}),
      tool("list_strings", "strings",
           "Read a bounded string page; filter matches text or address. Long "
           "texts are cut to text_limit bytes (default 200) with an "
           "ellipsis.",
           page({{"filter", Filter},
                 {"text_limit",
                  integer(
                      1,
                      ::neverd::limits::binary_tools::
                          kToolsCatalogListStringsTextLimitIntegerMaximum)}})),
      tool("read_cfg", "cfg", "Read the control-flow graph for one function.",
           {{"address", address()}}, {"address"}),
      tool("read_cfg_summary", "cfg_summary",
           "Read a function's basic-block and edge counts without returning "
           "the entire control-flow graph.",
           {{"address", address()}}, {"address"}),
      tool("read_function_type", "function_type",
           "Read a function's declaration, parameter types and ABI locations.",
           {{"address", address()}}, {"address"}),
      tool("read_stack_frame", "stack_frame",
           "Read a function's stack frame, slots, available types and offsets.",
           {{"address", address()}}, {"address"}),
      tool("read_source_variables", "source_variables",
           "Read named source variables and their storage for one function.",
           {{"address", address()},
            {"representation",
             {{"type", "string"}, {"enum", {"c", "source", "llvmc"}}}}},
           {"address"}),
      tool("list_local_types", "local_types",
           "List named local types and their origins, filtered by name.",
           {{"filter", Filter}, {"origin", Filter}}),
      tool("read_local_type", "local_type",
           "Read a named type from the project, including a record's "
           "fields, sizes and layout when known. Supply an address to read "
           "the member bytes from the mapped image.",
           {{"name", Node}, {"address", address()}}, {"name"}),
      tool("read_unwind_frame", "unwind_frame",
           "Read unwind metadata covering the exact address, including the "
           "frame rules available for that address.",
           {{"address", address()}}, {"address"}),
      tool("list_imports", "imports",
           "Read imported symbols by module; filter matches name or module.",
           page({{"filter", Filter}})),
      tool("find_string_references", "string_references",
           "Find instructions and data slots referring to matching strings. "
           "candidate_offset marks inferred pointer-table entries. Filter by "
           "text, function or address.",
           page({{"filter", Filter}})),
      tool("find_call_paths", "call_paths",
           "Call paths from one function or import to another (name or 0x "
           "address), through optional via waypoints in order; shortest "
           "first. data_refs also follows taken addresses.",
           {{"from", Node},
            {"to", Node},
            {"via", nodes()},
            {"exclude", nodes()},
            {"max_depth", Depth},
            {"shortest_only", Flag},
            {"data_refs", Flag},
            {"max_paths",
             integer(1, ::neverd::limits::binary_tools::
                            kToolsCatalogFindCallPathsMaxPathsIntegerMaximum)}},
           {"from", "to"}),
      tool("list_call_tree", "call_tree",
           "What a function (name or 0x address) calls, or with callers what "
           "calls it, to max_depth levels (default 1). Give the root as "
           "address or function.",
           {{"function", Node},
            {"address", Node},
            {"callers", Flag},
            {"max_depth", Depth},
            {"data_refs", Flag},
            {"exclude", nodes()}},
           {}, {"address", "function"}),
      tool("trace_register", "register_flow",
           "Follow a register at one instruction of a function, over its "
           "original instructions: where the value it reads there comes "
           "from (definitions), what reads the value it leaves (uses), the "
           "one static value it holds (value), or which registers the "
           "instruction reads and writes (registers, the default).",
           {{"address", address()},
            {"instruction", address()},
            {"register",
             {{"type", "string"},
              {"minLength", 1},
              {"maxLength",
               ::neverd::limits::binary_tools::kToolsRegisterMaxLength}}},
            {"kind",
             {{"type", "string"},
              {"enum", {"registers", "definitions", "uses", "value"}}}}},
           {"address", "instruction"}),
      tool("list_classes", "classes",
           "C++ classes the binary's run-time type information describes, "
           "found without symbols: each class's bases and virtual tables, "
           "with the function in each slot. Filter matches the class name.",
           page({{"filter", Filter}})),
      tool(
          "list_call_arguments", "call_arguments",
          "What each caller passes a function: the C line of every "
          "reference to it and, for a call, its arguments, as the callers' "
          "decompiled C spells them.",
          {{"address", address()},
           {"max_callers", integer(1, ::neverd::sdk::kMaxCallArgumentCallers)}},
          {"address"}),
      tool("search", "search",
           "Find hex bytes (\"48 89 e5\"; ?? matches any byte and 4? "
           "any of 0x40-0x4F), text, an immediate operand "
           "(\"0x40000000\") or a sequence of instructions (\"mov reg64, "
           "imm; ...4; call ->malloc\": steps parted by ;, each a mnemonic "
           "with operands reg, reg64, imm, mem, a number, the operand's "
           "text or ->NAME for a called function or import, and ...N for "
           "up to N instructions between), in address order; "
           "from=next_address continues.",
           {{"kind",
             {{"type", "string"},
              {"enum", {"bytes", "text", "immediate", "instructions"}}}},
            {"pattern", {{"type", "string"}, {"minLength", 1}}},
            {"from", {{"type", "string"}}},
            {"limit", integer(1, ::neverd::limits::binary_tools::
                                     kToolsCatalogSearchLimitIntegerMaximum)},
            {"case_sensitive", Flag}},
           {"kind", "pattern"}),
  };
  for (const auto &Query : analysisQueries())
    Tools.push_back(
        listedTool(Query.Name, Query.Name, Query.Description, Query.Schema));
  return Tools;
}

std::vector<Tool> workbenchCatalog() {
  std::vector<Tool> Tools{
      tool("current_selection", "selection",
           "Read the current selection in the attached GUI session."),
      tool("navigate_gui", "navigate",
           "Navigate the attached GUI to an explicit virtual address.",
           {{"address", address()}}, {"address"}),
      tool("highlight_gui", "highlight",
           "Highlight an explicit address in the attached GUI.",
           {{"address", address()}}, {"address"}),
  };
  // Navigation changes what the workbench shows.
  for (auto &Navigation : Tools)
    if (Navigation.Operation != "selection")
      Navigation.Listed["annotations"]["readOnlyHint"] = false;
  return Tools;
}

//===----------------------------------------------------------------------===//
// Argument checks
//===----------------------------------------------------------------------===//

/// The characters, that is Unicode code points, a JSON Schema length counts.
std::size_t characters(std::string_view Text) {
  return static_cast<std::size_t>(
      std::count_if(Text.begin(), Text.end(), [](char Byte) {
        return (static_cast<unsigned char>(Byte) & 0xC0) != 0x80;
      }));
}

bool within(const Json &Value, std::int64_t Minimum, std::int64_t Maximum) {
  if (Value.is_number_unsigned()) {
    const auto Number = Value.get<std::uint64_t>();
    return Maximum >= 0 && Number <= static_cast<std::uint64_t>(Maximum) &&
           (Minimum <= 0 || Number >= static_cast<std::uint64_t>(Minimum));
  }
  const auto Number = Value.get<std::int64_t>();
  return Minimum <= Number && Number <= Maximum;
}

/// Whether \p Text names an address: exactly 0x and 1-16 hexadecimal
/// digits, or a name, which neither starts with 0x nor holds a line break.
bool namesAddress(std::string_view Text) {
  if (hexAddress(Text))
    return true;
  const bool Hex =
      Text.size() >= 2 && Text[0] == '0' && (Text[1] == 'x' || Text[1] == 'X');
  return !Text.empty() && !Hex &&
         Text.find_first_of("\r\n") == std::string_view::npos &&
         Text.find("\xE2\x80\xA8") == std::string_view::npos &&
         Text.find("\xE2\x80\xA9") == std::string_view::npos;
}

bool fits(const Json &Value, const Json &Rule) {
  const auto &Type = Rule.at("type").get_ref<const std::string &>();
  if (Type == "object") {
    try {
      validate(Value, Rule);
      return true;
    } catch (const QueryError &) {
      return false;
    }
  }
  if (Type == "integer")
    return Value.is_number_integer() &&
           within(Value, Rule.at("minimum").get<std::int64_t>(),
                  Rule.at("maximum").get<std::int64_t>());
  if (Type == "boolean")
    return Value.is_boolean();
  if (Type == "array") {
    if (!Value.is_array() ||
        Value.size() > Rule.at("maxItems").get<std::size_t>())
      return false;
    return std::all_of(Value.begin(), Value.end(), [&](const Json &Item) {
      return fits(Item, Rule.at("items"));
    });
  }
  if (!Value.is_string())
    return false;
  const auto &Text = Value.get_ref<const std::string &>();
  if (Text.find('\0') != std::string::npos)
    return false;
  const auto Length = characters(Text);
  if (Length < Rule.value("minLength", std::size_t(0)) ||
      Length > Rule.value("maxLength",
                          limits::binary_tools::kQueryDefaultStringLength))
    return false;
  if (const auto Enum = Rule.find("enum");
      Enum != Rule.end() &&
      std::find(Enum->begin(), Enum->end(), Value) == Enum->end())
    return false;
  if (const auto Format = Rule.find("format"); Format != Rule.end()) {
    if (*Format == "address" && !namesAddress(Text))
      return false;
    if ((*Format == "file-offset" || *Format == "hex64") && !hexAddress(Text))
      return false;
    if (*Format == "hex-bytes" && !hexBytes(Text))
      return false;
  }
  return true;
}

//===----------------------------------------------------------------------===//
// Result shapes
//===----------------------------------------------------------------------===//

/// Whether a value is null, an empty string, or an empty array or object.
template <typename J> bool blank(const J &Value) {
  if (Value.is_string())
    return Value.template get_ref<const std::string &>().empty();
  return Value.is_null() ||
         ((Value.is_array() || Value.is_object()) && Value.empty());
}

/// A value as a line of text shows it: a string as itself.
std::string display(const Json &Value) {
  return Value.is_string() ? Value.get<std::string>() : Value.dump();
}

/// A string member, empty when absent or null.
std::string textOf(const Json &Object, const char *Key) {
  const auto &Value = member(Object, Key);
  return Value.is_null() ? std::string() : display(Value);
}

std::string rstrip(std::string Text) {
  while (!Text.empty() &&
         std::string_view(" \t\n\r\f\v").find(Text.back()) != std::string::npos)
    Text.pop_back();
  return Text;
}

std::string encode(const Ordered &Value) {
  return Value.dump(-1, ' ', false, Ordered::error_handler_t::replace);
}

std::string join(const std::vector<std::string> &Lines) {
  std::string Text;
  for (const auto &Line : Lines) {
    if (&Line != &Lines.front())
      Text += '\n';
    Text += Line;
  }
  return Text;
}

/// The value without null, empty-string, empty-list and empty-object
/// members.
Ordered pruned(const Ordered &Value) {
  if (Value.is_object()) {
    Ordered Kept = Ordered::object();
    for (const auto &[Key, Item] : Value.items())
      if (auto Child = pruned(Item); !blank(Child))
        Kept[Key] = std::move(Child);
    return Kept;
  }
  if (Value.is_array()) {
    Ordered Items = Ordered::array();
    for (const auto &Item : Value)
      Items.push_back(pruned(Item));
    return Items;
  }
  return Value;
}

void copy(const Json &Payload, Ordered &Out,
          std::initializer_list<const char *> Keys) {
  for (const char *Key : Keys)
    if (Payload.contains(Key))
      Out[Key] = Ordered(Payload[Key]);
}

// A JSON list split across file pages is no longer a usable table. For
// wide pages shorten the result at a row boundary and let the caller follow
// next_offset. Never split a name, change the total or drop a single row.
std::string documentTable(Ordered Page) {
  auto Text = encode(Page);
  while (Text.size() > limits::binary_tools::kDocumentTableBytes) {
    auto &Rows = Page.at("rows");
    if (Rows.size() < 2)
      break;
    Rows.erase(Rows.begin() + Rows.size() / 2, Rows.end());
    Page["next_offset"] = Page.at("offset").get<std::size_t>() + Rows.size();
    Page["complete"] = false;
    Text = encode(Page);
  }
  return Text;
}

std::string code(Ordered Header, const std::string &Text, bool AsJSON = false) {
  if (AsJSON) {
    Header["text"] = Text;
    return encode(Header);
  }
  return encode(Header) + "\n" + Text;
}

template <typename Row>
Ordered table(const Json &Payload, Ordered Out,
              std::initializer_list<const char *> Columns, Row MakeRow) {
  copy(Payload, Out, {"total", "offset", "next_offset", "complete"});
  Out["columns"] = Ordered::array();
  for (const char *Column : Columns)
    Out["columns"].push_back(Column);
  Ordered Rows = Ordered::array();
  if (const auto &Items = member(Payload, "items"); Items.is_array())
    for (const auto &Item : Items)
      if (Item.is_object())
        Rows.push_back(MakeRow(Item));
  Out["rows"] = std::move(Rows);
  return Out;
}

Ordered column(const Json &Item, const char *Key) {
  return Ordered(member(Item, Key));
}

// One row a class: its bases, then its virtual tables, each slot as the
// name of its function where the function list has one.
Ordered classes(const Json &Payload, Ordered Out) {
  return table(
      Payload, std::move(Out), {"name", "abi", "typeinfo", "bases", "vtables"},
      [](const Json &Item) {
        Ordered Bases = Ordered::array();
        if (const auto &List = member(Item, "bases"); List.is_array())
          for (const auto &Base : List) {
            const auto &Name = member(Base, "name");
            std::string Text = Name.is_string() ? Name.get<std::string>() : "";
            if (truthy(member(Base, "virtual")))
              Text = "virtual " + Text;
            Bases.push_back(std::move(Text));
          }
        Ordered Tables = Ordered::array();
        if (const auto &List = member(Item, "vtables"); List.is_array())
          for (const auto &Table : List) {
            Ordered Slots = Ordered::array();
            if (const auto &Each = member(Table, "slots"); Each.is_array())
              for (const auto &Slot : Each)
                Slots.push_back(Ordered(truthy(member(Slot, "name"))
                                            ? member(Slot, "name")
                                        : truthy(member(Slot, "function"))
                                            ? member(Slot, "function")
                                            : member(Slot, "symbol")));
            Tables.push_back(Ordered{{"address", column(Table, "address")},
                                     {"offset", column(Table, "offset")},
                                     {"slots", std::move(Slots)}});
          }
        return Ordered::array({column(Item, "name"), column(Item, "abi"),
                               column(Item, "typeinfo"), std::move(Bases),
                               std::move(Tables)});
      });
}

// What each caller passes: one row a reference, with the call it makes
// where it makes one, else its line or why the caller has no C.
Ordered callArguments(const Json &Payload, Ordered Out) {
  copy(Payload, Out, {"callee", "callers", "complete"});
  Out["columns"] = Ordered::array({"caller", "site", "call", "arguments"});
  Ordered Rows = Ordered::array();
  if (const auto &Calls = member(Payload, "calls"); Calls.is_array())
    for (const auto &Call : Calls) {
      if (!Call.is_object())
        continue;
      const char *Spelled = truthy(member(Call, "call"))   ? "call"
                            : truthy(member(Call, "line")) ? "line"
                                                           : "error";
      Rows.push_back(Ordered::array(
          {truthy(member(Call, "caller_name")) ? column(Call, "caller_name")
                                               : column(Call, "caller"),
           column(Call, "site"), column(Call, Spelled),
           column(Call, "arguments")}));
    }
  Out["rows"] = std::move(Rows);
  return Out;
}

// Project bookkeeping of the workbench in a metadata payload.
bool bookkeeping(const std::string &Key) {
  // What the worker counts of its own work for the workbench's tests and
  // timings, and whether a writer may add analysis sections: nothing about
  // the input, and nothing a reader of these answers acts on.
  static const std::set<std::string_view> Counters{
      "analysis_sections_supported",
      "browse_cache",
      "following_reads",
      "local_type_names_prepared",
      "names_prepared",
      "prepared_views_given",
      "prepared_views_made",
      "store_keeps_settled",
      "view_store_name_reads"};
  return Key == "analysis_state" || Key == "dirty" || Key == "read_only" ||
         Key == "load_options" || Key == "project" || Counters.contains(Key) ||
         Key.starts_with("listing_") || Key.starts_with("named_view_");
}

Ordered metadata(const Json &Payload, Ordered Out) {
  // The input's hash, which the worker names beside the project's and an
  // older worker only with it, shows once, last.
  const auto &Hash =
      truthy(member(Payload, "sha256"))
          ? member(Payload, "sha256")
          : member(member(member(Payload, "project"), "input"), "sha256");
  Ordered Kept = Ordered::object();
  for (const auto &[Key, Value] : Payload.items()) {
    if (!bookkeeping(Key) && Key != "sha256")
      Kept[Key] = Ordered(Value);
    // Of the load choice, what changes how code is decoded is shown: the
    // function modes asserted for a 32-bit ARM image.
    if (Key == "load_options")
      if (const auto Modes = arm_modes::asserted(Payload); !Modes.is_null())
        Kept["arm_function_modes"] = Ordered(Modes);
  }
  const auto Shown = pruned(Kept);
  for (const auto &[Key, Value] : Shown.items())
    Out[Key] = Value;
  if (truthy(Hash))
    Out["sha256"] = Ordered(Hash);
  return Out;
}

Ordered functions(const Json &Payload, Ordered Out) {
  return table(Payload, std::move(Out), {"address", "name", "size", "flags"},
               [](const Json &Item) {
                 std::string Flags;
                 for (const char *Flag : {"library", "thunk", "exported"})
                   if (truthy(member(Item, Flag)))
                     Flags += (Flags.empty() ? "" : ",") + std::string(Flag);
                 return Ordered::array({column(Item, "address"),
                                        column(Item, "name"),
                                        column(Item, "size"), Flags});
               });
}

Ordered strings(const Json &Payload, Ordered Out) {
  return table(Payload, std::move(Out), {"address", "type", "length", "text"},
               [](const Json &Item) {
                 return Ordered::array(
                     {column(Item, "address"), column(Item, "type"),
                      column(Item, "length"), column(Item, "text")});
               });
}

Ordered xrefs(const Json &Payload, Ordered Out, const std::string &Direction) {
  if (member(Payload, "source") == "index")
    copy(Payload, Out, {"source", "virtual_reference_coverage"});
  const char *Other = Direction == "from" ? "to" : "from";
  return table(Payload, std::move(Out), {Other, "kind", "location"},
               [&](const Json &Item) {
                 const auto &Text = member(Item, "text");
                 return Ordered::array(
                     {Ordered(Item.contains(Other) ? Item[Other]
                                                   : member(Item, "address")),
                      column(Item, "kind"),
                      Ordered(truthy(Text) ? Text : member(Item, "function"))});
               });
}

Ordered imports(const Json &Payload, Ordered Out) {
  // Names resolve wherever a tool takes an address, so a page groups them
  // by module rather than repeating module and slot on every row.
  copy(Payload, Out, {"total", "offset", "next_offset", "complete"});
  Ordered Modules = Ordered::object();
  if (const auto &Items = member(Payload, "items"); Items.is_array())
    for (const auto &Item : Items)
      if (Item.is_object()) {
        const auto &Module = member(Item, "module");
        auto &Names = Modules[truthy(Module) ? display(Module) : std::string()];
        if (Names.is_null())
          Names = Ordered::array();
        Names.push_back(column(Item, "name"));
      }
  Out["modules"] = std::move(Modules);
  return Out;
}

/// A display preview of at most \p Limit UTF-8 bytes, as the worker cuts
/// string texts.
Json cut(const Json &Text, std::size_t Limit = DefaultStringTextLimit) {
  if (!Text.is_string() || Text.get_ref<const std::string &>().size() <= Limit)
    return Text;
  const auto &Whole = Text.get_ref<const std::string &>();
  std::size_t End = Limit;
  // A character the limit splits is left out whole.
  while (End > 0 && (static_cast<unsigned char>(Whole[End]) & 0xC0) == 0x80)
    --End;
  return Whole.substr(0, End) + "\xE2\x80\xA6";
}

Ordered stringReferences(const Json &Payload, Ordered Out) {
  return table(
      Payload, std::move(Out),
      {"address", "function", "kind", "text", "via", "function_address"},
      [](const Json &Item) {
        return Ordered::array(
            {column(Item, "address"), column(Item, "function"),
             column(Item, "kind"), Ordered(cut(member(Item, "text"))),
             column(Item, "via"), column(Item, "function_address")});
      });
}

std::string disassembly(const Json &Payload, Ordered Out, bool AsJSON) {
  std::vector<std::string> Lines;
  if (const auto &Items = member(Payload, "items"); Items.is_array())
    for (const auto &Item : Items) {
      auto Line =
          rstrip(textOf(Item, "address") + "  " + textOf(Item, "mnemonic") +
                 " " + textOf(Item, "operands"));
      if (const auto &Comment = member(Item, "comment"); truthy(Comment))
        Line += "  ; " + display(Comment);
      Lines.push_back(std::move(Line));
    }
  copy(Payload, Out, {"address", "next_address", "complete", "stopped"});
  return code(std::move(Out), join(Lines), AsJSON);
}

std::string decompilation(const Json &Payload, Ordered Out, bool Exact,
                          bool AsJSON, const reading::TemporaryNames *Numbers) {
  Out["address"] = Ordered(member(Payload, "address"));
  const auto &Dialect = member(Payload, "dialect");
  const auto &Representation = member(Payload, "representation");
  const bool Reading = isReadingView(Payload);
  Out["representation"] =
      Ordered(Reading || !truthy(Dialect) ? Representation : Dialect);
  if (truthy(member(Payload, "source_options")))
    copy(Payload, Out, {"source_options"});
  if (Representation == "fast")
    copy(Payload, Out, {"mapping_status", "reason", "left_out"});
  else if (Reading)
    copy(Payload, Out, {"dialect", "mapping_status", "partial"});
  for (const char *Key :
       {"control_flow", "body_offset", "prelude_lines", "offset", "total_lines",
        "next_offset", "complete", "unread"}) {
    const auto &Value = member(Payload, Key);
    if (!(Value.is_null() || (Value.is_array() && Value.empty()) ||
          (Value.is_string() && Value.get_ref<const std::string &>().empty())))
      Out[Key] = Ordered(Value);
  }
  const auto &Body = member(Payload, "text");
  std::string Text = Body.is_string() ? Body.get<std::string>() : "";
  // LLVM-C spells the same fixed-width types.
  if (!Exact &&
      (Out["representation"] == "c" || Out["representation"] == "llvmc") &&
      !Text.empty()) {
    // The same C in fewer tokens; the legend lists every abbreviation.
    auto View = Numbers ? reading::readingPage(Text, *Numbers)
                        : reading::readingView(Text);
    Text = std::move(View.Text);
    if (!View.Legend.empty())
      Out["legend"] = View.Legend;
  }
  return code(std::move(Out), Text, AsJSON);
}

Ordered cfg(const Json &Payload, Ordered Out) {
  copy(Payload, Out, {"name", "entry", "complete", "control_flow"});
  Ordered Nodes = Ordered::array(), Edges = Ordered::array();
  if (const auto &All = member(Payload, "nodes"); All.is_array())
    for (const auto &Node : All) {
      Ordered Lines = Ordered::array();
      if (const auto &Disassembly = member(Node, "disasm");
          Disassembly.is_array())
        for (const auto &Line : Disassembly)
          Lines.push_back(Line.is_string() ? Ordered(rstrip(Line))
                                           : Ordered(Line));
      Nodes.push_back(Ordered::array(
          {column(Node, "id"), column(Node, "start"), column(Node, "end"),
           column(Node, "insn_count"), std::move(Lines)}));
    }
  if (const auto &All = member(Payload, "edges"); All.is_array())
    for (const auto &Edge : All)
      Edges.push_back(Ordered::array(
          {column(Edge, "from"), column(Edge, "to"), column(Edge, "type")}));
  Out["nodes"] = std::move(Nodes);
  Out["edges"] = std::move(Edges);
  Out["node_columns"] =
      Ordered::array({"id", "start", "end", "insn_count", "disasm"});
  return Out;
}

Ordered search(const Json &Payload, Ordered Out, const std::string &Kind) {
  copy(Payload, Out,
       {"complete", "next_address", "coverage", "building", "decoded_bytes",
        "progress_address", "undecoded_ranges"});
  // A text match shows the text it is in; a code match, its function, and
  // for an immediate its instruction, for a sequence the instructions its
  // steps took.
  const bool Text = Kind == "text", Immediate = Kind == "immediate",
             Sequence = Kind == "instructions";
  Out["columns"] =
      Text        ? Ordered::array({"address", "context"})
      : Immediate ? Ordered::array({"address", "function", "instruction"})
      : Sequence  ? Ordered::array({"address", "function", "instructions"})
                  : Ordered::array({"address", "function"});
  Ordered Rows = Ordered::array();
  if (const auto &Items = member(Payload, "items"); Items.is_array())
    for (const auto &Item : Items) {
      Ordered Row = Ordered::array({column(Item, "address")});
      for (const char *Field : Text ? std::vector{"context"}
                               : Immediate
                                   ? std::vector{"function", "instruction"}
                               : Sequence ? std::vector{"function", "context"}
                                          : std::vector{"function"})
        Row.push_back(column(Item, Field));
      Rows.push_back(std::move(Row));
    }
  Out["rows"] = std::move(Rows);
  return Out;
}

std::string lower(std::string Text) {
  std::transform(Text.begin(), Text.end(), Text.begin(), [](unsigned char C) {
    return static_cast<char>(C >= 'A' && C <= 'Z' ? C - 'A' + 'a' : C);
  });
  return Text;
}

/// How a path or tree names each node: a function by name and address, an
/// import by name; an automatic sub_ name already spells its address.
class Labels {
  std::map<std::string, std::string> Named;

public:
  explicit Labels(const Json &Payload) {
    const auto &Nodes = member(Payload, "nodes");
    if (!Nodes.is_array())
      return;
    for (const auto &Node : Nodes) {
      const auto Address = textOf(Node, "address");
      const auto &Given = member(Node, "name");
      const auto Name = truthy(Given) ? display(Given) : Address;
      if (member(Node, "kind") == "import")
        Named[Address] = Name + "@import";
      else if (lower(Name) ==
               "sub_" + lower(Address.size() > 2 ? Address.substr(2) : ""))
        Named[Address] = Name;
      else
        Named[Address] = Name + "@" + Address;
    }
  }
  std::string operator()(const Json &Address) const {
    if (Address.is_string())
      if (const auto It = Named.find(Address.get<std::string>());
          It != Named.end())
        return It->second;
    return display(Address);
  }
};

std::string callPaths(const Json &Payload, Ordered Out) {
  const Labels Label(Payload);
  Out["max_depth"] = Ordered(member(Payload, "max_depth"));
  std::vector<std::string> Lines;
  if (const auto &Segments = member(Payload, "segments"); Segments.is_array())
    for (const auto &Segment : Segments) {
      const auto Head = Label(member(Segment, "from")) + " -> " +
                        Label(member(Segment, "to"));
      const auto &Shortest = member(Segment, "shortest");
      if (Shortest.is_null()) {
        Lines.push_back(Head + ": no path either way");
        continue;
      }
      auto Line = Head + ": shortest " + display(Shortest) + ", " +
                  display(member(Segment, "node_count")) + " nodes on paths";
      if (truthy(member(Segment, "reversed")))
        Line += ", only reversed";
      if (Segment.contains("complete") && !truthy(Segment["complete"]))
        Line += ", more paths not listed";
      Lines.push_back(std::move(Line));
      if (const auto &Paths = member(Segment, "paths"); Paths.is_array())
        for (const auto &Path : Paths) {
          std::string Steps;
          if (Path.is_array())
            for (const auto &Step : Path)
              Steps += (Steps.empty() ? "" : " -> ") + Label(Step);
          Lines.push_back("  " + Steps);
        }
    }
  return code(Out, join(Lines));
}

std::string callTree(const Json &Payload, Ordered Out) {
  const Labels Label(Payload);
  const bool Callees = member(Payload, "direction") == "callees";
  copy(Payload, Out, {"direction", "depth_limited", "complete"});
  const auto &Nodes = member(Payload, "nodes");
  std::map<std::string, std::int64_t> Depth;
  if (Nodes.is_array())
    for (const auto &Node : Nodes) {
      const auto &Level = member(Node, "depth");
      Depth[textOf(Node, "address")] =
          Level.is_number_integer() ? Level.get<std::int64_t>() : 0;
    }
  std::map<std::string, std::vector<std::string>> Children;
  std::set<std::string> Placed;
  if (const auto &Edges = member(Payload, "edges"); Edges.is_array())
    for (const auto &Edge : Edges) {
      if (!Edge.is_array() || Edge.size() < 2 || !Edge[0].is_string() ||
          !Edge[1].is_string())
        continue;
      const auto &Near = Edge[Callees ? 0 : 1].get_ref<const std::string &>();
      const auto &Far = Edge[Callees ? 1 : 0].get_ref<const std::string &>();
      const auto NearDepth = Depth.find(Near), FarDepth = Depth.find(Far);
      if (NearDepth != Depth.end() && FarDepth != Depth.end() &&
          FarDepth->second == NearDepth->second + 1 &&
          Placed.insert(Far).second)
        Children[Near].push_back(Far);
    }
  std::vector<std::string> Lines;
  // Each level is one deeper than its parent's, so the walk ends.
  auto Walk = [&](auto &Self, const std::string &At,
                  std::size_t Indent) -> void {
    Lines.push_back(std::string(2 * Indent, ' ') + Label(Json(At)));
    if (const auto It = Children.find(At); It != Children.end())
      for (const auto &Child : It->second)
        Self(Self, Child, Indent + 1);
  };
  if (Nodes.is_array() && !Nodes.empty())
    Walk(Walk, textOf(Nodes[0], "address"), 0);
  return code(Out, join(Lines));
}
} // namespace

const Json &member(const Json &Object, const char *Key) {
  static const Json Absent;
  if (!Object.is_object())
    return Absent;
  const auto It = Object.find(Key);
  return It == Object.end() ? Absent : *It;
}

bool truthy(const Json &Value) {
  if (Value.is_boolean())
    return Value.get<bool>();
  if (Value.is_number())
    return Value.get<double>() != 0;
  return !blank(Value);
}

// An exact hexadecimal address, or a name a function, import or label goes
// by: the "address" format, which validate() checks.
Json address() {
  return {{"type", "string"},
          {"maxLength", ::neverd::limits::binary_tools::kToolsAddressMaxLength},
          {"format", "address"}};
}

Json decompilationRepresentationSchema() {
  return {{"type", "string"},
          {"enum",
           {"source", "fast", "asm", "asm-att", "asm-c", "asm-c-att", "c",
            "rust", "go", "llvmc", "low", "med", "high", "llvm"}}};
}

bool isReadingView(const Json &Payload) {
  const auto &View = member(Payload, "representation");
  if (View == "fast")
    return true;
  return View.is_string() &&
         sdk::isAssemblyView(View.get_ref<const std::string &>());
}

Json sourceOptionsSchema() {
  const Json Optimization{
      {"type", "string"},
      {"enum", {"basic", "O0", "O1", "O2", "O3", "custom"}}};
  const Json Pass{{"type", "string"},
                  {"enum", {"instcombine", "early-cse", "simplifycfg", "dce"}}};
  const Json Passes{
      {"type", "array"},
      {"maxItems", sdk::kNeverDCAPIDecompileReadSourceOptionsPassesSizeLimit},
      {"items", Pass}};
  return {{"type", "object"},
          {"additionalProperties", false},
          {"properties",
           {{"symbolic", Flag},
            {"llvm_control_flow", Flag},
            {"llvm_optimization", Optimization},
            {"llvm_passes", Passes}}}};
}

const std::vector<Tool> &projectTools() {
  static const auto Tools = catalog();
  return Tools;
}

const std::vector<Tool> &workbenchTools() {
  static const auto Tools = workbenchCatalog();
  return Tools;
}

void validate(const Json &Arguments, const Json &Schema) {
  if (!Arguments.is_object())
    throw QueryError{-32602, "arguments must be an object"};
  const auto &Properties = Schema.at("properties");
  for (const auto &Item : Arguments.items())
    if (!Properties.contains(Item.key()))
      throw QueryError{-32602, "Unknown tool argument: " + Item.key()};
  if (const auto Required = Schema.find("required"); Required != Schema.end())
    for (const auto &Name : *Required)
      if (!Arguments.contains(Name.get_ref<const std::string &>()))
        throw QueryError{-32602, "Missing required tool argument: " +
                                     Name.get<std::string>()};
  if (const auto Alts = Schema.find("oneOf"); Alts != Schema.end()) {
    size_t Present = 0;
    std::string Names;
    for (const auto &Alt : *Alts) {
      const auto &Name =
          Alt.at("required").at(0).get_ref<const std::string &>();
      Present += Arguments.contains(Name);
      if (!Names.empty())
        Names += ", ";
      Names += Name;
    }
    if (Present != 1)
      throw QueryError{-32602, "Give exactly one tool argument from: " + Names};
  }
  for (const auto &Item : Arguments.items())
    if (!fits(Item.value(), Properties.at(Item.key())))
      throw QueryError{-32602, "Invalid argument: " + Item.key()};
}

bool hexAddress(std::string_view Text) {
  if (Text.size() < 3 || Text.size() > 18 || Text.substr(0, 2) != "0x")
    return false;
  return std::all_of(Text.begin() + 2, Text.end(), [](char C) {
    return (C >= '0' && C <= '9') || (C >= 'a' && C <= 'f') ||
           (C >= 'A' && C <= 'F');
  });
}

/// Whether \p Bytes is well-formed UTF-8: no overlong forms, surrogates or
/// code points above U+10FFFF.
bool validUTF8(std::string_view Bytes) {
  for (std::size_t I = 0; I < Bytes.size();) {
    const auto Lead = static_cast<unsigned char>(Bytes[I]);
    const unsigned Length = Lead < 0x80   ? 1
                            : Lead < 0xC2 ? 0
                            : Lead < 0xE0 ? 2
                            : Lead < 0xF0 ? 3
                            : Lead < 0xF5 ? 4
                                          : 0;
    if (!Length || I + Length > Bytes.size())
      return false;
    std::uint32_t Point = Length == 1 ? Lead : Lead & (0x3F >> (Length - 1));
    for (unsigned K = 1; K < Length; ++K) {
      const auto Next = static_cast<unsigned char>(Bytes[I + K]);
      if ((Next & 0xC0) != 0x80)
        return false;
      Point = Point << 6 | (Next & 0x3F);
    }
    if ((Length == 3 &&
         (Point < 0x800 || (Point >= 0xD800 && Point < 0xE000))) ||
        (Length == 4 && (Point < 0x10000 || Point > 0x10FFFF)))
      return false;
    I += Length;
  }
  return true;
}

/// A guest report as an agent reads it: captured streams as text when they
/// are UTF-8 without NUL, else still as hexadecimal bytes, and only the last
/// system calls, since the counters already give their number.
Ordered emulation(const Json &Payload, Ordered Out) {
  using limits::binary_tools::kQueryEmulateServiceRecords;
  for (const auto &[Key, Value] : Payload.items()) {
    if (Key == "type" || Key == "protocol_major" || Key == "request_id" ||
        Key == "operation" || Key == "analysis_state" || Key == "project_id")
      continue;
    if ((Key == "stdout_hex" || Key == "stderr_hex") && Value.is_string() &&
        hexBytes(Value.get_ref<const std::string &>())) {
      const auto &Hex = Value.get_ref<const std::string &>();
      std::string Bytes;
      for (std::size_t I = 0; I < Hex.size(); I += 2)
        Bytes += static_cast<char>(std::stoi(Hex.substr(I, 2), nullptr, 16));
      if (Bytes.find('\0') == std::string::npos && validUTF8(Bytes)) {
        Out[Key.substr(0, Key.size() - 4)] = Bytes;
        continue;
      }
    }
    if (Key == "services" && Value.is_array() &&
        Value.size() > kQueryEmulateServiceRecords) {
      Out["services_omitted"] = Value.size() - kQueryEmulateServiceRecords;
      Out[Key] =
          Ordered(Json(Value.end() - kQueryEmulateServiceRecords, Value.end()));
      continue;
    }
    Out[Key] = Ordered(Value);
  }
  return Out;
}

bool hexBytes(std::string_view Text) {
  return Text.size() % 2 == 0 &&
         std::all_of(Text.begin(), Text.end(), [](char C) {
           return (C >= '0' && C <= '9') || (C >= 'a' && C <= 'f') ||
                  (C >= 'A' && C <= 'F');
         });
}

std::pair<std::string, bool>
compactResult(const std::string &Operation, const Json &Arguments,
              const Json &Response, const reading::TemporaryNames *Numbers) {
  if (!Response.is_object())
    return {Response.dump(-1, ' ', false, Json::error_handler_t::replace),
            true};
  Ordered Out{{"revision", Ordered(member(Response, "revision"))}};
  const auto &Status = member(Response, "status");
  if (Status != "ok" && Status != "success") {
    Out["status"] = Ordered(Status);
    Out["error"] = Ordered(member(Response, "error"));
    return {encode(pruned(Out)), true};
  }
  // The formatters borrow their input. Don't deep-copy the worker's rows,
  // references and name tables just to read a code page's header and text.
  const auto &Value = member(Response, "payload");
  Json Wrapped;
  if (!Value.is_object())
    Wrapped = Value.is_null() ? Json::object() : Json{{"value", Value}};
  const auto &Payload = Value.is_object() ? Value : Wrapped;
  if (Operation == "metadata")
    return {encode(metadata(Payload, std::move(Out))), false};
  if (Operation == "functions")
    return {encode(functions(Payload, std::move(Out))), false};
  if (Operation == "strings")
    return {encode(strings(Payload, std::move(Out))), false};
  if (Operation == "imports")
    return {encode(imports(Payload, std::move(Out))), false};
  if (Operation == "string_references")
    return {encode(stringReferences(Payload, std::move(Out))), false};
  if (Operation == "call_arguments")
    return {encode(callArguments(Payload, std::move(Out))), false};
  if (Operation == "classes")
    return {encode(classes(Payload, std::move(Out))), false};
  if (Operation == "xrefs") {
    if (member(Arguments, "source") == "index" &&
        member(Payload, "source") != "index")
      return {"This backend did not return indexed references", true};
    const auto &Direction = member(Arguments, "direction");
    return {encode(xrefs(Payload, std::move(Out),
                         Direction.is_string() ? Direction.get<std::string>()
                                               : "to")),
            false};
  }
  if (Operation == "cfg")
    return {encode(cfg(Payload, std::move(Out))), false};
  if (Operation == "disasm")
    return {disassembly(Payload, std::move(Out),
                        member(Arguments, "format") == "json"),
            false};
  if (Operation == "decompile")
    return {decompilation(Payload, std::move(Out),
                          truthy(member(Arguments, "exact")),
                          member(Arguments, "format") == "json", Numbers),
            false};
  if (isDocumentOperation(Operation)) {
    copy(Payload, Out,
         {"language", "dialect", "component", "component_name", "offset",
          "next_offset", "complete"});
    if (Operation == ScriptListOperation) {
      copy(Payload, Out, {"part", "view", "total", "columns", "rows"});
      return {documentTable(std::move(Out)), false};
    }
    copy(Payload, Out,
         {"function", "name", "view", "status", "total_lines", "original_line",
          "diagnostics"});
    return {code(std::move(Out),
                 Payload.at("text").get_ref<const std::string &>(),
                 member(Arguments, "format") == "json"),
            false};
  }
  if (Operation == PythonListOperation) {
    copy(Payload, Out, {"status"});
    return {encode(table(Payload, std::move(Out),
                         {"id", "name", "first_line", "status", "instructions"},
                         [](const Json &Item) {
                           return Ordered::array(
                               {column(Item, "id"), column(Item, "name"),
                                column(Item, "first_line"),
                                column(Item, "status"),
                                column(Item, "instructions")});
                         })),
            false};
  }
  if (Operation == PythonCodeOperation) {
    copy(Payload, Out,
         {"function", "status", "offset", "total_lines", "next_offset",
          "complete", "diagnostics"});
    const auto &Body = member(Payload, "text");
    return {code(std::move(Out),
                 Body.is_string() ? Body.get<std::string>() : "",
                 member(Arguments, "format") == "json"),
            false};
  }
  if (Operation == WasmModuleOperation) {
    copy(Payload, Out, {"part"});
    if (member(Payload, "part") != "functions" &&
        member(Payload, "part") != "data") {
      for (const auto &[Name, Value] : Payload.items())
        Out[Name] = Ordered(Value);
      return {encode(Out), false};
    }
    if (member(Payload, "part") == "data")
      return {encode(table(Payload, std::move(Out),
                           {"index", "address", "size", "file_offset", "bytes"},
                           [](const Json &Item) {
                             return Ordered::array({column(Item, "index"),
                                                    column(Item, "address"),
                                                    column(Item, "size"),
                                                    column(Item, "file_offset"),
                                                    column(Item, "bytes")});
                           })),
              false};
    return {encode(table(Payload, std::move(Out),
                         {"index", "name", "body_size", "code_offset"},
                         [](const Json &Item) {
                           return Ordered::array({column(Item, "index"),
                                                  column(Item, "name"),
                                                  column(Item, "body_size"),
                                                  column(Item, "code_offset")});
                         })),
            false};
  }
  if (Operation == WasmSourceOperation) {
    copy(Payload, Out,
         {"function", "function_index", "offset", "total_lines", "next_offset",
          "complete", "left_out", "left_out_total"});
    const auto &Body = member(Payload, "text");
    return {code(std::move(Out),
                 Body.is_string() ? Body.get<std::string>() : "",
                 member(Arguments, "format") == "json"),
            false};
  }
  if (Operation == "call_paths")
    return {callPaths(Payload, std::move(Out)), false};
  if (Operation == "call_tree")
    return {callTree(Payload, std::move(Out)), false};
  if (Operation == "emulate_process")
    return {encode(emulation(Payload, std::move(Out))),
            member(Payload, "ok") == false};
  if (Operation == "search") {
    const auto &Kind = member(Arguments, "kind");
    return {encode(search(Payload, std::move(Out),
                          Kind.is_string() ? Kind.get<std::string>() : "")),
            false};
  }
  // Worker transport and session fields an agent never acts on.
  for (const auto &[Key, Value] : Payload.items())
    if (Key != "type" && Key != "protocol_major" && Key != "request_id" &&
        Key != "operation" && Key != "analysis_state" && Key != "project_id")
      Out[Key] = Ordered(Value);
  const bool FailedAnalysis =
      member(Payload, "ok") == false && findAnalysisQuery(Operation);
  return {encode(Out), FailedAnalysis};
}

} // namespace neverd::binary_tools

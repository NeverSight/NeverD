#include "Engine.h"

#include "BrowseCache.h"
#include "CodeEdits.h"
#include "ComparisonService.h"
#include "Contributions.h"
#include "EngineSymbols.h"
#include "GraphSnapshot.h"
#include "InputBytes.h"
#include "InterpreterRecoveryView.h"
#include "LineageService.h"
#include "Listing.h"
#include "OperandFormat.h"
#include "PageCodec.h"
#include "PageDelta.h"
#include "ProcessorPlugins.h"
#include "ProjectHistory.h"
#include "ResourceLimits.h"
#include "TablePage.h"
#include "TextFold.h"
#include "UnwindQuery.h"
#include "common/binary/ARMModes.h"
#include "common/binary/Tools.h"

#include "neverd/loader/COFF/HybridView.h"
#include "neverd/loader/MachO/UniversalSliceLoad.h"
#include "neverd/sdk/AssemblyView.h"
#include "neverd/sdk/Limits.h"
#include "neverd/sdk/NeverDCAPICSupport.h"
#include "neverd/sdk/NeverDCAPIDisasm.h"
#include "neverd/sdk/NeverDCAPIPersist.h"
#include "neverd/sdk/NeverDCAPIQuery.h"
#include "neverd/sdk/NeverDCAPISafety.h"
#include "neverd/sdk/NeverDCAPISession.h"
#include "neverd/sdk/NeverDCAPISigs.h"
#include "neverd/support/FileStamp.h"
#include "neverd/support/ProjectFiles.h"
#include "neverd/support/ProjectWriteLock.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <span>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_map>
#ifdef _WIN32
// std::min, std::max and numeric_limits<>::max() must not meet the macros.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace neverd::worker {
namespace fs = std::filesystem;
namespace {
using AddAnalysisSection = int (*)(neverd_session_t, const char *,
                                   const unsigned char *, size_t);
using RemoveAnalysisSection = int (*)(neverd_session_t, const char *);
using AnalysisSections = const char *(*)(neverd_session_t, int);
using ImportAnalysisSections = int (*)(neverd_session_t, const char *);
constexpr std::size_t MaxAnalysisSectionBytes =
    neverd::sdk::kMaxAnalysisSectionBytes;
constexpr std::size_t MaxAnalysisSectionState =
    neverd::sdk::kMaxAnalysisSectionStateBytes;

std::string_view peDisplayProcessor(std::string_view processor) {
  if (processor == "aarch64")
    return "ARM64";
  if (processor == "x86_64")
    return "AMD64";
  if (processor == "x86")
    return "80386";
  if (processor == "riscv32")
    return "RISC-V 32";
  if (processor == "riscv64")
    return "RISC-V 64";
  return processor;
}

// Describe a file the engine has identified as PE from its EFI subsystem and,
// for a Linux boot image, the architecture's Image magic in the DOS header.
std::string efiImageDisplayName(std::string_view processor,
                                const fs::path &path) {
  std::ifstream input(path, std::ios::binary);
  const auto read = [&input](std::uint32_t offset,
                             std::span<unsigned char> bytes) {
    input.seekg(offset);
    return static_cast<bool>(
        input.read(reinterpret_cast<char *>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size())));
  };
  constexpr std::size_t optionalHeaderOffset = 24;
  constexpr std::size_t subsystemOffset = 68;
  const auto word = [](const unsigned char *bytes) {
    return static_cast<std::uint16_t>(bytes[0] | (unsigned(bytes[1]) << 8));
  };
  std::array<unsigned char, 64> dos{};
  if (!read(0, dos) || std::memcmp(dos.data(), "MZ", 2) != 0)
    return {};
  const std::uint32_t peOffset =
      word(dos.data() + 0x3c) | (std::uint32_t(word(dos.data() + 0x3e)) << 16);

  std::array<unsigned char, optionalHeaderOffset + subsystemOffset + 2> pe{};
  if (peOffset < dos.size() || !read(peOffset, pe) ||
      std::memcmp(pe.data(), "PE\0\0", 4) != 0 ||
      word(pe.data() + 20) < subsystemOffset + 2)
    return {};
  const auto magic = word(pe.data() + optionalHeaderOffset);
  if (magic != 0x10b && magic != 0x20b)
    return {};

  const auto machine = word(pe.data() + 4);
  std::string_view kind;
  switch (word(pe.data() + optionalHeaderOffset + subsystemOffset)) {
  case 10: // EFI application
    if (processor == "aarch64" && magic == 0x20b && machine == 0xaa64 &&
        std::memcmp(dos.data() + 0x38, "ARM\x64", 4) == 0)
      return "Linux ARM64 Image (EFI)";
    if (((processor == "riscv32" && magic == 0x10b && machine == 0x5032) ||
         (processor == "riscv64" && magic == 0x20b && machine == 0x5064)) &&
        std::memcmp(dos.data() + 0x38, "RSC\x05", 4) == 0)
      return "Linux RISC-V Image (EFI)";
    kind = "UEFI Application";
    break;
  case 11:
    kind = "UEFI Boot Service Driver";
    break;
  case 12:
    kind = "UEFI Runtime Driver";
    break;
  case 13:
    kind = "UEFI ROM";
    break;
  default:
    return {};
  }
  return std::string(kind) + " (" + std::string(peDisplayProcessor(processor)) +
         ")";
}

int cancellationRequested(void *context) {
  const auto &probe = *static_cast<const std::function<bool()> *>(context);
  return probe && probe();
}

std::vector<unsigned char> sectionBytes(const std::string &hex) {
  if (hex.empty() || hex.size() % 2 || hex.size() / 2 > MaxAnalysisSectionBytes)
    throw Error("invalid_request", "Invalid analysis section byte count");
  const auto digit = [](char value) -> unsigned {
    if (value >= '0' && value <= '9')
      return unsigned(value - '0');
    if (value >= 'a' && value <= 'f')
      return unsigned(value - 'a' + 10);
    if (value >= 'A' && value <= 'F')
      return unsigned(value - 'A' + 10);
    throw Error("invalid_request", "Analysis bytes must be hexadecimal pairs");
  };
  std::vector<unsigned char> bytes;
  bytes.reserve(hex.size() / 2);
  for (std::size_t i = 0; i < hex.size(); i += 2)
    bytes.push_back(
        static_cast<unsigned char>((digit(hex[i]) << 4) | digit(hex[i + 1])));
  return bytes;
}

fs::path analysisSectionPath(fs::path path) {
  return project_files::path(path, project_files::File::AnalysisSections);
}

fs::path analysisSectionReadPath(const fs::path &path) {
  auto current = analysisSectionPath(path);
  if (fs::exists(current))
    return current;
  auto legacy = path;
  legacy +=
      project_files::describe(project_files::File::AnalysisSections).Legacy;
  return fs::exists(legacy) ? legacy : current;
}
// A signature source is external to the image. Never silently replay a
// different file/tree into a replica of an already loaded project.
Json signatureStamp(const fs::path &path) {
  const auto stamp = fileStamp(path);
  if (!stamp)
    return nullptr;
  Json files = Json::object();
  for (const auto &[name, identity] : *stamp)
    files[name] = {identity.first, identity.second};
  return files;
}

// A completed document never mutates. Monotone bounds let later pages seek
// directly to their rows/names without allocating a second navigation index.
// Both ends must be ordered: nested spans can have ordered starts alone.
bool orderedViewItems(const Json &view, const char *field, const char *beginKey,
                      const char *endKey) {
  const auto items = view.find(field);
  if (items == view.end() || !items->is_array())
    return false;
  std::size_t previousBegin = 0, previousEnd = 0;
  for (const auto &item : *items) {
    const auto begin = item.value(beginKey, std::size_t{0});
    const auto end = item.value(endKey, std::size_t{0});
    if (begin < previousBegin || end < previousEnd)
      return false;
    previousBegin = begin;
    previousEnd = end;
  }
  return true;
}

// Unordered or nested metadata retains its producer order. Cache only its
// numeric bounds so each later page avoids rereading JSON fields for every
// item.
using ViewBounds = std::vector<std::pair<std::size_t, std::size_t>>;
ViewBounds viewBounds(const Json &view, const char *field, const char *beginKey,
                      const char *endKey, bool ordered) {
  ViewBounds result;
  const auto items = view.find(field);
  if (ordered || items == view.end() || !items->is_array())
    return result;
  result.reserve(items->size());
  for (const auto &item : *items)
    result.emplace_back(item.value(beginKey, std::size_t{0}),
                        item.value(endKey, std::size_t{0}));
  return result;
}

// Point rows use an inclusive lower bound; byte spans use an exclusive end.
// The items are read in place.
std::vector<const Json *> viewItemsOnPage(const Json &items, bool ordered,
                                          const char *beginKey,
                                          const char *endKey, bool points,
                                          std::size_t begin, std::size_t end,
                                          const ViewBounds *bounds = nullptr) {
  std::vector<const Json *> selected;
  if (bounds && !bounds->empty()) {
    for (std::size_t i = 0; i < bounds->size(); ++i) {
      const auto [start, last] = (*bounds)[i];
      if (start < end && (points ? last >= begin : last > begin))
        selected.push_back(&items[i]);
    }
    return selected;
  }
  auto first = items.begin();
  if (ordered)
    first = std::partition_point(first, items.end(), [&](const auto &item) {
      const auto last = item.value(endKey, std::size_t{0});
      return points ? last < begin : last <= begin;
    });
  for (auto it = first; it != items.end(); ++it) {
    const auto start = it->value(beginKey, std::size_t{0});
    if (ordered && start >= end)
      break;
    const auto last = points ? start : it->value(endKey, std::size_t{0});
    if (start < end && (points ? last >= begin : last > begin))
      selected.push_back(&*it);
  }
  return selected;
}

using IRViewFunction = const char *(*)(neverd_session_t, neverd_va_t,
                                       const char *, std::size_t, std::size_t);
using StringEncodingsFunction = const char *(*)();
using DecodeTextFunction = const char *(*)(const unsigned char *, int,
                                           const char *);
auto safetyScanFunction() {
  return engineSymbol<decltype(&neverd_session_scan_json)>(
      "neverd_session_scan_json");
}
using X87CapabilitiesFunction = const char *(*)(neverd_session_t);
auto instructionIRFunction() {
  return engineSymbol<decltype(&neverd_instruction_ir_json)>(
      "neverd_instruction_ir_json");
}
X87CapabilitiesFunction x87CapabilitiesFunction() {
  return engineSymbol<X87CapabilitiesFunction>("neverd_x87_capabilities_json");
}
// Additive C ABI capability: the built-in instruction reference.
using InstructionHelpFunction = const char *(*)(neverd_session_t, const char *,
                                                const char *, const char *);
InstructionHelpFunction instructionHelpFunction() {
  return engineSymbol<InstructionHelpFunction>("neverd_instruction_help_json");
}
// Additive C ABI capability: the built-in LowIR and MedIR operation reference.
using IRHelpFunction = const char *(*)(neverd_session_t, const char *,
                                       const char *);
IRHelpFunction irHelpFunction() {
  return engineSymbol<IRHelpFunction>("neverd_ir_help_json");
}
using IRHelpListFunction = const char *(*)(neverd_session_t, const char *);
IRHelpListFunction irHelpListFunction() {
  return engineSymbol<IRHelpListFunction>("neverd_ir_help_list_json");
}
// Additive C ABI capability: the files of the C support library.
auto supportFileFunction() {
  return engineSymbol<decltype(&neverd_c_support_file)>(
      "neverd_c_support_file");
}
// Additive C ABI capabilities for strings in more than ASCII.
/// The engine's string encodings, or an empty array from an older engine.
const Json &stringEncodings() {
  static const Json encodings = [] {
    const auto function =
        engineSymbol<StringEncodingsFunction>("neverd_string_encodings_json");
    if (!function)
      return Json::array();
    const char *raw = function();
    Json parsed = Json::parse(raw ? raw : "[]", nullptr, false);
    neverd_free_string(raw);
    return parsed.is_array() ? parsed : Json::array();
  }();
  return encodings;
}
// Additive C ABI capability: the user's function edits.
using FunctionEditFunction = int (*)(neverd_session_t, neverd_va_t);
using SessionJsonFunction = const char *(*)(neverd_session_t);
using SessionLoadFunction = int (*)(neverd_session_t);
struct FunctionEditFunctions {
  FunctionEditFunction create, remove;
  SessionJsonFunction rows;
  SessionLoadFunction load;
  explicit operator bool() const { return create && remove && rows && load; }
};
const FunctionEditFunctions &functionEdits() {
  static const FunctionEditFunctions functions{
      engineSymbol<FunctionEditFunction>("neverd_func_create"),
      engineSymbol<FunctionEditFunction>("neverd_func_delete"),
      engineSymbol<SessionJsonFunction>("neverd_functions_json"),
      engineSymbol<SessionLoadFunction>("neverd_functions_load")};
  return functions;
}
// Additive C ABI capability: what the user states of a function, as IDA's
// Edit function does.
using FunctionStateFunction = int (*)(neverd_session_t, neverd_va_t,
                                      const char *);
using FunctionAttributesFunction = const char *(*)(neverd_session_t,
                                                   neverd_va_t);
struct FunctionAttributeFunctions {
  FunctionStateFunction edit;
  FunctionAttributesFunction attributes;
  explicit operator bool() const { return edit && attributes; }
};
const FunctionAttributeFunctions &functionAttributes() {
  static const FunctionAttributeFunctions functions{
      engineSymbol<FunctionStateFunction>("neverd_func_edit"),
      engineSymbol<FunctionAttributesFunction>("neverd_func_attributes_json")};
  return functions;
}
// Additive C ABI capability: the user's data items.
using ItemSetFunction = int (*)(neverd_session_t, neverd_va_t, const char *);
using StringAtFunction = const char *(*)(neverd_session_t, neverd_va_t,
                                         const char *);
struct DataItemFunctions {
  ItemSetFunction set;
  SessionJsonFunction rows;
  SessionLoadFunction load;
  StringAtFunction stringAt;
  explicit operator bool() const { return set && rows && load && stringAt; }
};
const DataItemFunctions &dataItems() {
  static const DataItemFunctions functions{
      engineSymbol<ItemSetFunction>("neverd_item_set"),
      engineSymbol<SessionJsonFunction>("neverd_items_json"),
      engineSymbol<SessionLoadFunction>("neverd_items_load"),
      engineSymbol<StringAtFunction>("neverd_string_at")};
  return functions;
}
// Additive C ABI capability: how the user shows operands' numbers.
using OperandFormatSetFunction = int (*)(neverd_session_t, neverd_va_t, int,
                                         const char *);
struct OperandFormatFunctions {
  OperandFormatSetFunction set;
  SessionJsonFunction rows;
  SessionLoadFunction load;
  explicit operator bool() const { return set && rows && load; }
};
const OperandFormatFunctions &operandFormats() {
  static const OperandFormatFunctions functions{
      engineSymbol<OperandFormatSetFunction>("neverd_operand_format_set"),
      engineSymbol<SessionJsonFunction>("neverd_operand_formats_json"),
      engineSymbol<SessionLoadFunction>("neverd_operand_formats_load")};
  return functions;
}
// Additive C ABI capability: the loader the user chose for a file, which the
// engine reads again from the input's load options sidecar.
using LoadOptionsSetFunction = int (*)(neverd_session_t, const char *);
struct LoadOptionsFunctions {
  LoadOptionsSetFunction set;
  SessionJsonFunction json;
  explicit operator bool() const { return set && json; }
};
const LoadOptionsFunctions &loadOptions() {
  static const LoadOptionsFunctions functions{
      engineSymbol<LoadOptionsSetFunction>("neverd_session_set_load_options"),
      engineSymbol<SessionJsonFunction>("neverd_session_load_options_json")};
  return functions;
}
/// The PDB a PE names and where it is, before or after the PE is open.
using PdbReferenceFunction = const char *(*)(const char *, const char *);
// Additive C ABI capability: the program's local types.
using LocalTypesFunction = const char *(*)(neverd_session_t, const char *);
// neverd_local_types_forget: the session and a JSON list of names.
using LocalTypeNamesFunction = const char *(*)(neverd_session_t, const char *);
// The user's type declarations beside the input, as the engine reads them.
using LocalTypeFunction = const char *(*)(neverd_session_t, const char *,
                                          const char *);
/// Whether the next load searches for the PDB a PE names.
using PdbSearchFunction = void (*)(neverd_session_t, int);
/// The DWARF of an ELF or Mach-O image and where it is, before or after the
/// image is open.
using DwarfReferenceFunction = const char *(*)(const char *);
/// Whether the next load reads the DWARF of an ELF or Mach-O image.
using DwarfSearchFunction = void (*)(neverd_session_t, int);
/// An image's static symbol table and the first names it holds, before or
/// after the image is open.
using SymbolTableReferenceFunction = const char *(*)(const char *);
/// Whether the next load reads the image's static symbol table.
using SymbolTableFunction = void (*)(neverd_session_t, int);
/// The linker MAP beside an input and how it holds against the image, before
/// the image is open.
using MapReferenceFunction = const char *(*)(const char *);
/// Whether the next load reads the MAP beside the image.
using MapSearchFunction = void (*)(neverd_session_t, int);
/// The MAP a user chose, read against the open image.
using MapInspectFunction = const char *(*)(neverd_session_t, const char *);
/// Load a MAP into the open image, unchecked or not.
using MapLoadFunction = int (*)(neverd_session_t, const char *, int);
/// Load a DWARF file into the open image.
using DwarfLoadFunction = int (*)(neverd_session_t, const char *);

using IdentifyFunction = const char *(*)(const char *);
IdentifyFunction identifyFunction() {
  static const auto function =
      engineSymbol<IdentifyFunction>("neverd_identify_json");
  return function;
}
IRViewFunction irViewFunction() {
  // Additive C ABI capability: an older matching engine can still run the GUI.
  static const auto function =
      engineSymbol<IRViewFunction>("neverd_ir_view_json");
  return function;
}
/// neverd_cxx_classes_json, which an older matching engine lacks.
using CxxClassesFunction = const char *(*)(neverd_session_t);
CxxClassesFunction cxxClassesFunction() {
  static const auto function =
      engineSymbol<CxxClassesFunction>("neverd_cxx_classes_json");
  return function;
}
/// neverd_call_arguments_json, which an older matching engine lacks.
using CallArgumentsFunction = const char *(*)(neverd_session_t, neverd_va_t,
                                              int);
CallArgumentsFunction callArgumentsFunction() {
  static const auto function =
      engineSymbol<CallArgumentsFunction>("neverd_call_arguments_json");
  return function;
}
using IRViewExFunction = const char *(*)(neverd_session_t, neverd_va_t,
                                         const char *, size_t, size_t,
                                         const char *);
IRViewExFunction irViewExFunction() {
  static const auto function =
      engineSymbol<IRViewExFunction>("neverd_ir_view_ex_json");
  return function;
}
SessionJsonFunction headersFunction() {
  static const auto function =
      engineSymbol<SessionJsonFunction>("neverd_headers_json");
  return function;
}
/// neverd_call_paths_json and neverd_call_tree_json, which an older engine
/// lacks.
using GraphQueryFunction = const char *(*)(neverd_session_t, const char *);
GraphQueryFunction callPathsFunction() {
  static const auto function =
      engineSymbol<GraphQueryFunction>("neverd_call_paths_json");
  return function;
}
GraphQueryFunction callTreeFunction() {
  static const auto function =
      engineSymbol<GraphQueryFunction>("neverd_call_tree_json");
  return function;
}
/// Every "0x..." string in \p value spelled as the protocol spells addresses.
/// Field \p key of \p object in lowercase hex, where it is an address.
void lowercaseAddressField(Json &object, const char *key) {
  if (!object.is_object())
    return;
  const auto field = object.find(key);
  if (field == object.end() || !field->is_string())
    return;
  const auto &text = field->get_ref<const std::string &>();
  if (text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X') &&
      std::all_of(text.begin() + 2, text.end(),
                  [](unsigned char c) { return std::isxdigit(c); }))
    *field = hexAddress(parseAddress(text));
}
void lowercaseAddresses(Json &value) {
  if (value.is_string()) {
    auto text = value.get<std::string>();
    if (text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))
      value = hexAddress(parseAddress(text));
  } else if (value.is_array() || value.is_object()) {
    for (auto &item : value)
      lowercaseAddresses(item);
  }
}
/// Engine code text under workbench function names: every identifier token
/// that is an engine name with a display alias, outside string and character
/// literals.  \p shift receives (old byte offset, delta) for each edit.
template <typename Lookup>
std::optional<std::string>
renameIdentifiers(const std::string &text,
                  std::vector<std::pair<std::size_t, std::ptrdiff_t>> &shift,
                  Lookup lookup) {
  const auto identifierStart = [](unsigned char c) {
    return std::isalpha(c) || c == '_';
  };
  const auto identifierPart = [](unsigned char c) {
    return std::isalnum(c) || c == '_';
  };
  std::optional<std::string> out;
  std::size_t copied = 0;
  std::size_t i = 0;
  while (i < text.size()) {
    const unsigned char c = static_cast<unsigned char>(text[i]);
    if (c == '"' || c == '\'') {
      std::size_t j = i + 1;
      while (j < text.size() && text[j] != static_cast<char>(c) &&
             text[j] != '\n')
        j += text[j] == '\\' ? 2 : 1;
      i = std::min(text.size(), j + 1);
      continue;
    }
    if (identifierStart(c) &&
        (i == 0 || !identifierPart(static_cast<unsigned char>(text[i - 1])))) {
      std::size_t j = i + 1;
      while (j < text.size() &&
             identifierPart(static_cast<unsigned char>(text[j])))
        ++j;
      const std::string_view word(text.data() + i, j - i);
      if (const auto *alias = lookup(word)) {
        if (!out) {
          out.emplace();
          out->reserve(text.size());
        }
        out->append(text, copied, i - copied);
        out->append(*alias);
        copied = j;
        shift.emplace_back(i, static_cast<std::ptrdiff_t>(alias->size()) -
                                  static_cast<std::ptrdiff_t>(word.size()));
      }
      i = j;
      continue;
    }
    ++i;
  }
  if (out)
    out->append(text, copied, text.size() - copied);
  return out;
}

const std::string *findAlias(const CodeEdits::FunctionAliases &aliases,
                             std::string_view word) {
  const auto it = aliases.find(std::string(word));
  return it == aliases.end() ? nullptr : &it->second;
}

std::string
renameIdentifiers(const std::string &text,
                  const CodeEdits::FunctionAliases &aliases,
                  std::vector<std::pair<std::size_t, std::ptrdiff_t>> &shift) {
  if (auto renamed = renameIdentifiers(
          text, shift, [&](auto word) { return findAlias(aliases, word); }))
    return std::move(*renamed);
  return text;
}

/// A byte offset of the original text in the renamed text.
std::size_t shiftedOffset(
    std::size_t offset,
    const std::vector<std::pair<std::size_t, std::ptrdiff_t>> &shift) {
  std::ptrdiff_t delta = 0;
  for (const auto &[at, change] : shift) {
    if (at >= offset)
      break;
    delta += change;
  }
  return static_cast<std::size_t>(static_cast<std::ptrdiff_t>(offset) + delta);
}

fs::path utf8Path(const std::string &text) {
  return fs::path(std::u8string(reinterpret_cast<const char8_t *>(text.data()),
                                text.size()));
}
void canonicalizeAddresses(Json &value) {
  if (value.is_array()) {
    for (auto &item : value)
      canonicalizeAddresses(item);
  } else if (value.is_object()) {
    for (auto it = value.begin(); it != value.end(); ++it) {
      const auto &key = it.key();
      if (key == "addresses" && it->is_array()) {
        for (auto &address : *it)
          if (address.is_string()) {
            auto &text = address.get_ref<std::string &>();
            text = hexAddress(parseAddress(text));
          }
      } else if ((key == "addr" || key == "va" || key == "address" ||
                  key == "start" || key == "end" || key == "entry" ||
                  key == "iat_addr" || key == "from" || key == "to" ||
                  unwind_query::isAddressField(key)) &&
                 it->is_string()) {
        auto &text = it->get_ref<std::string &>();
        if (text.starts_with("0x") || text.starts_with("0X"))
          text = hexAddress(parseAddress(text));
      } else
        canonicalizeAddresses(*it);
    }
  }
}
std::string ownedString(const char *value) {
  std::unique_ptr<const char, decltype(&neverd_free_string)> owned(
      value, neverd_free_string);
  if (!value)
    return {};
  const auto size = strnlen(value, MaxBackendBytes + 1);
  if (size > MaxBackendBytes)
    throw Error("budget_exceeded",
                "Engine result exceeds the 32 MiB adapter budget");
  return std::string(value, size);
}
/// \p text folded for comparisons that ignore case, in any script.
std::string folded(const std::string &text) { return foldText(text); }

/// Conservative retained-size accounting: include container capacity, string
/// capacity and tree-node overhead, not just the serialized text's size. A
/// value beyond the cache budget remains readable but is not retained.
std::size_t namedViewJsonBytes(const Json &value, unsigned depth = 0) {
  constexpr auto OverBudget =
      ::neverd::limits::worker::kEngineMaxNamedViewCacheBytes + 1;
  if (depth > ::neverd::limits::worker::kEngineNamedViewJsonBytesDepthLimit)
    return OverBudget;
  std::size_t bytes = sizeof(Json);
  const auto add = [&](std::size_t count) {
    bytes =
        count > ::neverd::limits::worker::kEngineMaxNamedViewCacheBytes - bytes
            ? OverBudget
            : bytes + count;
    return bytes <= ::neverd::limits::worker::kEngineMaxNamedViewCacheBytes;
  };
  if (value.is_string()) {
    if (!add(sizeof(Json::string_t)) ||
        !add(value.get_ref<const Json::string_t &>().capacity() + 1))
      return OverBudget;
  } else if (value.is_array()) {
    const auto &array = value.get_ref<const Json::array_t &>();
    if (!add(sizeof(Json::array_t)) ||
        array.capacity() >
            ::neverd::limits::worker::kEngineMaxNamedViewCacheBytes /
                sizeof(Json) ||
        !add(array.capacity() * sizeof(Json)))
      return OverBudget;
    for (const auto &item : array)
      if (!add(namedViewJsonBytes(item, depth + 1)))
        return OverBudget;
  } else if (value.is_object()) {
    if (!add(sizeof(Json::object_t)))
      return OverBudget;
    for (const auto &[key, item] : value.get_ref<const Json::object_t &>())
      if (!add(sizeof(Json::object_t::value_type) + 4 * sizeof(void *)) ||
          !add(key.capacity() + 1) || !add(namedViewJsonBytes(item, depth + 1)))
        return OverBudget;
  }
  return bytes;
}

enum class PageAddressMatch { Exact, SegmentRange, RegionRange };

/// A page of \p items; a filter keeps the rows where one of \p searchFields
/// contains it, ignoring the case of ASCII letters.
Json page(const Json &items, const Json &payload,
          std::initializer_list<const char *> searchFields = {},
          PageAddressMatch addressMatch = PageAddressMatch::Exact) {
  const auto limit =
      sizeField(payload, "limit",
                ::neverd::limits::worker::kEnginePageLimitSizeFieldDefault,
                ::neverd::limits::worker::kEnginePageLimitSizeFieldMax);
  if (!limit)
    throw Error("invalid_request", "limit must be at least 1");
  const auto filter = folded(stringField(payload, "filter"));
  Json selected = Json::array();
  std::vector<std::size_t> order;
  const bool locating = payload.contains("seek_address");
  const auto requestedOffset =
      sizeField(payload, "offset", 0, std::numeric_limits<std::size_t>::max());
  std::size_t total = 0;
  for (std::size_t index = 0; index < items.size(); ++index) {
    const auto &item = items[index];
    if (!filter.empty() &&
        std::none_of(searchFields.begin(), searchFields.end(),
                     [&](const char *field) {
                       const auto it = item.find(field);
                       return it != item.end() && it->is_string() &&
                              folded(it->get<std::string>()).find(filter) !=
                                  std::string::npos;
                     }))
      continue;
    if (locating)
      order.push_back(index);
    else if (total >= requestedOffset && selected.size() < limit)
      selected.push_back(item);
    ++total;
  }
  const auto position = tablePagePosition(
      payload, total, limit,
      [&](std::size_t index) -> std::optional<TableRowRange> {
        const auto &item = items[order[index]];
        const char *key =
            addressMatch == PageAddressMatch::RegionRange ? "start" : "address";
        if (!item.contains(key) || !item[key].is_string())
          return std::nullopt;
        TableRowRange row{parseAddress(item[key].get<std::string>())};
        if (addressMatch == PageAddressMatch::RegionRange) {
          const auto end = parseAddress(item.at("end").get<std::string>());
          if (end < row.start)
            throw Error("invalid_image", "A region has an invalid end");
          row.size = end - row.start;
        } else if (addressMatch == PageAddressMatch::SegmentRange) {
          const auto &size = item.at("size");
          if (size.is_number_unsigned() ||
              (size.is_number_integer() && size.get<std::int64_t>() >= 0))
            row.size = size.get<std::uint64_t>();
          else if (size.is_string())
            row.size = parseAddress(size.get<std::string>());
          else
            throw Error("invalid_image", "A segment has an invalid size");
        }
        return row;
      });
  const auto offset = position.offset;
  if (locating)
    for (auto index = std::min(offset, total);
         index < total && selected.size() < limit; ++index)
      selected.push_back(items[order[index]]);
  const bool complete = offset >= total || selected.size() >= total - offset;
  Json result{{"items", std::move(selected)},
              {"total", total},
              {"offset", offset},
              {"next_offset", complete ? Json(nullptr) : Json(offset + limit)},
              {"complete", complete}};
  position.annotate(result);
  return result;
}

TableSortKey tableValueSortKey(const Json &row, const std::string &field) {
  const auto it = row.find(field);
  if (it == row.end())
    return {};
  if (it->is_number_unsigned())
    return {it->get<std::uint64_t>(), {}};
  if (it->is_number_integer())
    return {static_cast<std::uint64_t>(it->get<std::int64_t>()), {}};
  if (it->is_string())
    return tableTextSortKey(it->get_ref<const std::string &>());
  return {};
}

/// Sort table rows by {"sort": field, "descending": bool}.  Hex address
/// strings compare numerically; other strings case-insensitively.
void sortItems(Json &items, const Json &payload) {
  const auto field = stringField(
      payload, "sort", {},
      ::neverd::limits::worker::kEngineSortItemsFieldSortStringFieldMax);
  if (field.empty() || !items.is_array())
    return;
  const bool descending = payload.value("descending", false);
  std::vector<std::pair<TableSortKey, Json>> keyed;
  keyed.reserve(items.size());
  for (auto &item : items)
    keyed.emplace_back(tableValueSortKey(item, field), std::move(item));
  std::stable_sort(keyed.begin(), keyed.end(),
                   [&](const auto &a, const auto &b) {
                     return descending ? b.first < a.first : a.first < b.first;
                   });
  items = Json::array();
  for (auto &entry : keyed)
    items.push_back(std::move(entry.second));
}

// Replace one sidecar atomically with \p body. Each sidecar is a separate
// durable file; this is intentionally not advertised as a transaction
// spanning both files.
void atomicWriteControlled(const fs::path &path, const std::string &body,
                           const std::function<void()> &beforePublish) {
  static std::atomic<std::uint64_t> sequence{0};
  // A project file's folder, which its first write creates.
  std::error_code folder;
  fs::create_directories(path.parent_path(), folder);
  fs::path temporary = path;
  temporary +=
      ".tmp-" +
      std::to_string(
          std::chrono::steady_clock::now().time_since_epoch().count()) +
      "-" + std::to_string(sequence++);
  const auto preparePublication = [&] {
    try {
      if (beforePublish)
        beforePublish();
    } catch (...) {
      std::error_code ignored;
      fs::remove(temporary, ignored);
      throw;
    }
  };
#ifdef _WIN32
  const auto fail = [&](const char *operation, DWORD code) {
    DeleteFileW(temporary.c_str());
    const auto utf8 = path.generic_u8string();
    throw Error("save_failed", std::string(operation) + " for " +
                                   std::string(utf8.begin(), utf8.end()) +
                                   " (Win32 error " + std::to_string(code) +
                                   ")");
  };
  HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr,
                            CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE)
    fail("Cannot create sidecar temporary file", GetLastError());
  DWORD written = 0;
  const bool success =
      WriteFile(file, body.data(), static_cast<DWORD>(body.size()), &written,
                nullptr) &&
      written == body.size() && FlushFileBuffers(file);
  const auto writeError = success ? ERROR_SUCCESS : GetLastError();
  CloseHandle(file);
  if (!success)
    fail("Cannot write sidecar temporary file",
         writeError == ERROR_SUCCESS ? ERROR_WRITE_FAULT : writeError);
  // A snapshot reader or filesystem scanner may briefly deny deletion of the
  // old file. Retain the flushed temporary and retry only sharing-related
  // failures, with a bound; never fall back to deleting the committed file.
  const auto deadline =
      std::chrono::steady_clock::now() +
      std::chrono::seconds(
          ::neverd::limits::worker::kEngineAtomicWriteDeadlineSeconds);
  for (;;) {
    preparePublication();
    if (MoveFileExW(temporary.c_str(), path.c_str(),
                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
      break;
    const auto code = GetLastError();
    if ((code != ERROR_SHARING_VIOLATION && code != ERROR_LOCK_VIOLATION &&
         code != ERROR_ACCESS_DENIED) ||
        std::chrono::steady_clock::now() >= deadline)
      fail("Cannot atomically replace sidecar", code);
    std::this_thread::sleep_for(std::chrono::milliseconds(
        ::neverd::limits::worker::kEngineAtomicWriteMilliseconds));
  }
#else
  int descriptor =
      ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
  if (descriptor < 0)
    throw Error("save_failed", "Cannot create sidecar temporary file");
  std::size_t offset = 0;
  bool success = true;
  while (offset < body.size()) {
    const auto count =
        ::write(descriptor, body.data() + offset, body.size() - offset);
    if (count < 0 && errno == EINTR)
      continue;
    if (count <= 0) {
      success = false;
      break;
    }
    offset += static_cast<std::size_t>(count);
  }
  if (::fsync(descriptor) != 0)
    success = false;
  if (::close(descriptor) != 0)
    success = false;
  if (success)
    preparePublication();
  if (!success || ::rename(temporary.c_str(), path.c_str()) != 0) {
    ::unlink(temporary.c_str());
    throw Error("save_failed", "Cannot atomically replace sidecar");
  }
  int directory = ::open(path.parent_path().c_str(), O_RDONLY | O_CLOEXEC);
  if (directory >= 0) {
    (void)::fsync(directory);
    ::close(directory);
  }
#endif
}
void atomicWrite(const fs::path &path, const std::string &body) {
  atomicWriteControlled(path, body, {});
}
} // namespace

void Engine::NamedView::spill() {
  storage = std::make_shared<ViewStorage>();
  auto &text = value.at("text").get_ref<std::string &>();
  storedText = storage->append(text);
  std::string().swap(text);
  if (!original.empty()) {
    storedOriginal = storage->append(original);
    std::string().swap(original);
  }
  for (const auto &page : enginePages)
    storedEnginePages.push_back(storage->append(page));
  std::vector<std::string>().swap(enginePages);
  for (const char *field :
       {"rows", "references", "source_names", "code_names"}) {
    auto array = value.find(field);
    if (array == value.end() || !array->is_array() || array->empty())
      continue;
    const bool points = std::string_view(field) == "rows" ||
                        std::string_view(field) == "references";
    auto &chunks = storedItems[field];
    for (std::size_t start = 0; start < array->size();) {
      const auto end =
          start +
          std::min(array->size() - start,
                   ::neverd::limits::worker::kEngineStoredViewChunkItems);
      Json items = Json::array();
      std::size_t begin = std::numeric_limits<std::size_t>::max(), last = 0;
      for (; start < end; ++start) {
        auto &item = (*array)[start];
        begin = std::min(
            begin, item.value(points ? "line" : "begin_byte", std::size_t{0}));
        last = std::max(
            last, item.value(points ? "line" : "end_byte", std::size_t{0}));
        items.push_back(std::move(item));
      }
      chunks.push_back({begin, last, storage->append(items.dump())});
    }
    *array = Json::array();
  }
  for (auto *bounds :
       {&rowBounds, &referenceBounds, &sourceNameBounds, &codeNameBounds})
    ViewBounds().swap(*bounds);
}

Json Engine::NamedView::itemsOnPage(const std::string &field, std::size_t begin,
                                    std::size_t end) const {
  const bool points = field == "rows" || field == "references";
  const bool ordered = field == "rows"           ? orderedRows
                       : field == "references"   ? orderedReferences
                       : field == "source_names" ? orderedSourceNames
                                                 : orderedCodeNames;
  const auto select = [&](const Json &items,
                          const ViewBounds *bounds = nullptr) {
    Json selected = Json::array();
    for (const Json *item : viewItemsOnPage(
             items, ordered, points ? "line" : "begin_byte",
             points ? "line" : "end_byte", points, begin, end, bounds))
      selected.push_back(*item);
    return selected;
  };
  if (const auto found = storedItems.find(field); found != storedItems.end()) {
    const auto &chunks = found->second;
    auto first = chunks.begin();
    if (ordered)
      first = std::partition_point(first, chunks.end(), [&](const auto &chunk) {
        return points ? chunk.end < begin : chunk.end <= begin;
      });
    Json result = Json::array();
    for (auto it = first; it != chunks.end(); ++it) {
      if (ordered && it->begin >= end)
        break;
      if (it->begin >= end || (points ? it->end < begin : it->end <= begin))
        continue;
      auto selected = select(Json::parse(storage->read(it->record)));
      for (auto &item : selected)
        result.push_back(std::move(item));
    }
    return result;
  }
  const auto *bounds = field == "rows"           ? &rowBounds
                       : field == "references"   ? &referenceBounds
                       : field == "source_names" ? &sourceNameBounds
                                                 : &codeNameBounds;
  return select(value.at(field), bounds);
}

Json Engine::NamedView::editView(const Json &request) const {
  Json result = value;
  if (storage)
    result["text"] = storage->read(storedText);
  const auto kind = request.value("kind", std::string());
  if (kind == "name" && storedItems.contains("code_names"))
    result["code_names"] =
        itemsOnPage("code_names", 0, std::numeric_limits<std::size_t>::max());
  if ((kind == "comment" || kind == "number") && storedItems.contains("rows")) {
    const auto line = request.value("line", std::size_t{0});
    result["rows"] = itemsOnPage("rows", line, line + (line != SIZE_MAX));
  }
  return result;
}

class ProjectLock {
public:
  explicit ProjectLock(const fs::path &binary) : guard_(binary) {
    if (!guard_)
      throw Error("project_locked",
                  "Cannot acquire the sidecar writer lock: " + guard_.error());
  }

private:
  neverd::ProjectWriteLock guard_;
};

Engine::Engine() : Engine(CacheLimits{}) {}

Engine::Engine(CacheLimits limits)
    : cacheLimits_(limits), session_(neverd_session_create()),
      contributions_(std::make_unique<Contributions>()) {
  if (!session_)
    throw Error("engine_unavailable", "Cannot create NeverD session");
  // Names this process's documents apart from another's.
  std::random_device entropy;
  instanceTag_ = std::to_string(entropy()) + std::to_string(entropy());
}
Engine::~Engine() {
  writeStoreKeeps();
  listing_.reset();
  neverd_session_destroy(session_);
}
std::string Engine::version() { return ownedString(neverd_version_number()); }
bool Engine::reportsInstructionIR() {
  return instructionIRFunction() != nullptr;
}
bool Engine::reportsUnwindFrames() {
  return unwind_query::function() != nullptr;
}
bool Engine::supportsSafetyScan() { return safetyScanFunction() != nullptr; }

bool Engine::reportsX87Capabilities() {
  return x87CapabilitiesFunction() != nullptr;
}
bool Engine::reportsInstructionHelp() {
  return instructionHelpFunction() != nullptr;
}
bool Engine::reportsIRHelp() {
  return irHelpFunction() != nullptr && irHelpListFunction() != nullptr;
}
bool Engine::reportsSupportFiles() { return supportFileFunction() != nullptr; }
bool Engine::recoversInterpreterSource() {
  return interpreter_recovery::function() != nullptr;
}
std::string Engine::error() const {
  return ownedString(neverd_last_error(session_));
}
void Engine::requireLoaded() const {
  if (!neverd_session_is_loaded(session_))
    throw Error("not_loaded", "Open a binary first");
}
void Engine::requireWriter() const {
  requireLoaded();
  if (readOnly_ || !lock_)
    throw Error("read_only", "This session is read-only");
}
bool Engine::keepsFunctionEdits() { return static_cast<bool>(functionEdits()); }
bool Engine::statesFunctionAttributes() {
  return keepsFunctionEdits() && static_cast<bool>(functionAttributes());
}
bool Engine::keepsDataItems() { return static_cast<bool>(dataItems()); }
bool Engine::identifiesFiles() { return identifyFunction() != nullptr; }
bool Engine::findsCallPaths() {
  return callPathsFunction() && callTreeFunction();
}
bool Engine::loadsPdbFiles() {
  using Inspect = const char *(*)(neverd_session_t, const char *);
  using Load = int (*)(neverd_session_t, const char *);
  return engineSymbol<Inspect>("neverd_session_inspect_pdb_json") &&
         engineSymbol<Load>("neverd_session_load_pdb");
}
bool Engine::listsLocalTypes() {
  return engineSymbol<LocalTypesFunction>("neverd_local_types_json") &&
         engineSymbol<LocalTypeFunction>("neverd_local_type_json") &&
         engineSymbol<LocalTypesFunction>("neverd_local_types_source");
}
bool Engine::typesFunctions() {
  using Declaration =
      const char *(*)(neverd_session_t, neverd_va_t, const char *);
  return statesFunctionAttributes() &&
         engineSymbol<Declaration>("neverd_func_type_json");
}
bool Engine::fitsLocalTypes() {
  using Member = const char *(*)(neverd_session_t, const char *, long long,
                                 unsigned long long, const char *);
  return listsLocalTypes() &&
         engineSymbol<LocalTypesFunction>("neverd_local_types_fit_json") &&
         engineSymbol<Member>("neverd_local_type_member_json");
}
bool Engine::declaresLocalTypes() {
  return listsLocalTypes() &&
         engineSymbol<LocalTypeFunction>("neverd_local_types_declare") &&
         engineSymbol<LocalTypeNamesFunction>("neverd_local_types_forget") &&
         engineSymbol<SessionJsonFunction>("neverd_type_declarations_json") &&
         engineSymbol<SessionLoadFunction>("neverd_type_declarations_load");
}
bool Engine::choosesTypeLibraries() {
  return engineSymbol<SessionJsonFunction>("neverd_type_libraries_json") &&
         engineSymbol<LocalTypesFunction>("neverd_type_libraries_set") &&
         engineSymbol<SessionLoadFunction>("neverd_type_libraries_load");
}
bool Engine::preparesFastView() {
  return engineSymbol<SessionLoadFunction>("neverd_prepare_fast_view");
}
bool Engine::findsPdbFiles() {
  return engineSymbol<PdbReferenceFunction>("neverd_pdb_reference_json") &&
         engineSymbol<PdbSearchFunction>("neverd_session_set_pdb_search");
}
bool Engine::findsDwarf() {
  return engineSymbol<DwarfReferenceFunction>("neverd_dwarf_reference_json") &&
         engineSymbol<DwarfSearchFunction>("neverd_session_set_dwarf_search");
}
bool Engine::findsSymbolTables() {
  return engineSymbol<SymbolTableReferenceFunction>(
             "neverd_symbol_table_reference_json") &&
         engineSymbol<SymbolTableFunction>("neverd_session_set_symbol_table");
}
bool Engine::findsMapFiles() {
  return engineSymbol<MapReferenceFunction>("neverd_map_reference_json") &&
         engineSymbol<MapSearchFunction>("neverd_session_set_map_search");
}
bool Engine::loadsMapFiles() {
  return engineSymbol<MapInspectFunction>("neverd_session_inspect_map_json") &&
         engineSymbol<MapLoadFunction>("neverd_session_load_map");
}
bool Engine::loadsDwarfFiles() {
  return static_cast<bool>(
      engineSymbol<DwarfLoadFunction>("neverd_session_load_dwarf"));
}
bool Engine::keepsOperandFormats() {
  return static_cast<bool>(operandFormats());
}
bool Engine::reloadUserState(bool bytePatchesChanged) {
  reloadCodeEdits();
  const bool annotations = neverd_annotations_load(session_) == 0;
  const bool renames = neverd_renames_load(session_) == 0;
  const bool functions = reloadFunctionEdits();
  const bool items = reloadDataItems();
  const bool operands = reloadOperandFormats();
  const bool types = reloadTypeDeclarations();
  const bool patches = reloadBytePatches(bytePatchesChanged);
  return annotations && renames && functions && items && operands && types &&
         patches;
}
bool Engine::reloadOperandFormats() {
  const auto &formats = operandFormats();
  if (!formats)
    return true;
  const auto before = operandFormatRows();
  if (formats.load(session_) != 0)
    return false;
  if (operandFormatRows() != before)
    operandFormatsChanged();
  return true;
}
void Engine::namesChanged() {
  imageFactsRevision_.reset();
  forgetNamedViews();
  graphs_.clear();
  if (listing_)
    listing_->namesChanged();
  textKey_.clear();
  textCache_.clear();
  textLines_.clear();
  functionOrderKey_.clear();
  functionOrder_.clear();
}
void Engine::dataNameChanged() {
  imageFactsRevision_.reset();
  forgetNamedViews();
  graphs_.clear();
  textKey_.clear();
  textCache_.clear();
  textLines_.clear();
}
void Engine::dataItemsChanged() { forgetGraphsAndText(); }
void Engine::forgetGraphsAndText() {
  graphs_.clear();
  textKey_.clear();
  textCache_.clear();
  textLines_.clear();
}
void Engine::functionNamesChanged(bool unnamed) {
  imageFactsRevision_.reset();
  graphs_.clear();
  if (listing_ && unnamed)
    listing_->functionNamesChanged();
  textKey_.clear();
  textCache_.clear();
  textLines_.clear();
  functionOrderKey_.clear();
  functionOrder_.clear();
}
int Engine::functionIndex(std::uint64_t address) {
  // Explicit entries keep their identity. Otherwise use the same bounded
  // recovered ownership as navigation before preparing a function view.
  const int index = neverd_func_find_by_addr(session_, address);
  if (index >= 0)
    return index;
  if (const auto owner = listing().chunkOwner(address))
    return neverd_func_find_by_addr(session_, *owner);
  return -1;
}
std::uint64_t Engine::functionEntry(std::uint64_t address) {
  const int index = functionIndex(address);
  return index >= 0 ? neverd_func_entry(session_, index) : address;
}
Json Engine::functionGraph(std::uint64_t address) {
  // A graph reads the function's LowIR alone; a source or IR view of the
  // same function then continues its analysis.
  prepareFunction(address, "cfg");
  return backendJson(neverd_cfg_json(session_, address), true);
}
Json Engine::keptFunctionGraph(std::uint64_t address) {
  (void)listing();
  const auto kept = keptListingFacts(graphFactsKey(address));
  if (kept.size() == 1) {
    auto graph = Json::parse(kept.front(), nullptr, false);
    if (validFunctionGraph(graph))
      return graph;
  }
  if (viewRead_ == ViewRead::KeptOnly)
    throw Error("not_kept", "No session has kept this graph");
  return functionGraph(address);
}
void Engine::commentsChanged() {
  forgetNamedViews();
  graphs_.clear();
  // Cached pages contain comments; a page rendered now must not be stored or
  // found under the identity read before this edit.
  if (listing_)
    listing_->commentsChanged();
  textKey_.clear();
  textCache_.clear();
  textLines_.clear();
}
void Engine::operandFormatsChanged() {
  // Graph nodes hold formatted lines; pseudocode does not show the formats.
  graphs_.clear();
  if (listing_)
    listing_->reloadNumberFormats();
}
Json Engine::operandFormatRows() const {
  const auto &formats = operandFormats();
  return formats ? backendJson(formats.rows(session_)) : Json::array();
}
bool Engine::restoreOperandFormats(const Json &committed) noexcept {
  const auto &formats = operandFormats();
  if (!formats || !committed.is_array())
    return false;
  try {
    const auto keyed = [](const Json &rows) {
      std::map<std::uint64_t, const Json *> byAddress;
      for (const auto &row : rows)
        byAddress[parseAddress(row.at("addr").get<std::string>())] = &row;
      return byAddress;
    };
    const Json now = operandFormatRows();
    const auto want = keyed(committed), have = keyed(now);
    static const Json none = Json::object();
    std::set<std::uint64_t> addresses;
    for (const auto &[address, row] : want)
      addresses.insert(address);
    for (const auto &[address, row] : have)
      addresses.insert(address);
    for (const auto address : addresses) {
      const auto &row = want.contains(address) ? *want.at(address) : none;
      const auto &held = have.contains(address) ? *have.at(address) : none;
      if (row == held)
        continue;
      // Each operand as the committed row shows it, and the listing's own
      // number for one it does not.
      std::map<int, Json> shown;
      for (const auto &operand : held.value("operands", Json::array()))
        shown[operand.at("operand").get<int>()] = nullptr;
      for (const auto &operand : row.value("operands", Json::array())) {
        Json format = operand;
        format.erase("operand");
        shown[operand.at("operand").get<int>()] = std::move(format);
      }
      for (const auto &[operand, format] : shown)
        if (formats.set(session_, address, operand,
                        format.is_null() ? nullptr : format.dump().c_str()) !=
            0)
          return false;
    }
    return operandFormatRows() == committed;
  } catch (...) {
    return false;
  }
}
bool Engine::reloadDataItems() {
  const auto &items = dataItems();
  if (!items)
    return true;
  const auto before = dataItemRows();
  if (items.load(session_) != 0)
    return false;
  if (dataItemRows() != before)
    namesChanged();
  return true;
}
Json Engine::dataItemRows() const {
  const auto &items = dataItems();
  return items ? backendJson(items.rows(session_)) : Json::array();
}
bool Engine::restoreDataItems(const Json &committed) noexcept {
  using ItemClearFunction = int (*)(neverd_session_t, neverd_va_t);
  static const auto clear =
      engineSymbol<ItemClearFunction>("neverd_item_clear");
  const auto &items = dataItems();
  if (!items || !clear || !committed.is_array())
    return false;
  try {
    const auto keyed = [](const Json &rows) {
      std::map<std::uint64_t, const Json *> byAddress;
      for (const auto &row : rows)
        byAddress[parseAddress(row.at("addr").get<std::string>())] = &row;
      return byAddress;
    };
    const Json now = dataItemRows();
    const auto want = keyed(committed), have = keyed(now);
    // What the edit set or changed goes first; the committed rows it took
    // away share no byte with one another.
    for (const auto &[address, row] : have)
      if (const auto kept = want.find(address);
          (kept == want.end() || *kept->second != *row) &&
          clear(session_, address) != 0)
        return false;
    for (const auto &[address, row] : want)
      if (const auto held = have.find(address);
          (held == have.end() || *held->second != *row) &&
          items.set(session_, address, row->dump().c_str()) != 0)
        return false;
    return dataItemRows() == committed;
  } catch (...) {
    return false;
  }
}
bool Engine::restoreFunctionEdits(const Json &committed) noexcept {
  try {
    return takeFunctionRows(functionEditRows(), committed);
  } catch (...) {
    return false;
  }
}
void Engine::catchUpWrites() noexcept {
  if (history_)
    try {
      history_->finishWrites();
    } catch (...) {
      // A write that fails leaves the files behind the history.
    }
}
bool Engine::reloadFunctionEdits() {
  const auto &edits = functionEdits();
  if (!edits)
    return true;
  const auto before = functionEditRows();
  if (edits.load(session_) != 0)
    return false;
  const auto after = functionEditRows();
  if (functionRowsRead(before, false) != functionRowsRead(after, false))
    functionsChanged();
  else if (functionRowsRead(before, true) != functionRowsRead(after, true))
    declarationsChanged();
  return true;
}
Json Engine::typeDeclarationRows() const {
  if (!declaresLocalTypes())
    return Json::array();
  static const auto rows =
      engineSymbol<SessionJsonFunction>("neverd_type_declarations_json");
  Json declared = backendJson(rows(session_));
  if (!declared.is_array())
    throw Error("engine_error", "Engine returned malformed type declarations");
  for (std::size_t i = 0; i < declared.size(); ++i)
    declared[i]["addr"] = hexAddress(i);
  return declared;
}
Json Engine::typeDeclarationRowsAfter(const Json &committed) const {
  using RangeFunction = const char *(*)(neverd_session_t, size_t, size_t);
  static const auto range =
      engineSymbol<RangeFunction>("neverd_type_declarations_range_json");
  if (!range || !committed.is_array())
    return typeDeclarationRows();
  Json added = backendJson(
      range(session_, committed.size(), std::numeric_limits<size_t>::max()));
  if (!added.is_array() || added.size() != 1 || !added[0].is_object())
    return typeDeclarationRows();
  Json declared = committed;
  added[0]["addr"] = hexAddress(committed.size());
  declared.push_back(std::move(added[0]));
  return declared;
}
bool Engine::reloadTypeDeclarations() {
  if (!declaresLocalTypes() || !history_ ||
      typeDeclarationRows() == history_->committedTable("types"))
    return true;
  static const auto load =
      engineSymbol<SessionLoadFunction>("neverd_type_declarations_load");
  if (load(session_) != 0)
    return false;
  analyzed_ = false;
  preparedFunction_.reset();
  operandFormatsChanged();
  return true;
}
Json Engine::functionEditRows() const {
  const auto &edits = functionEdits();
  return edits ? backendJson(edits.rows(session_)) : Json::array();
}
void Engine::functionsChanged() {
  analyzed_ = false;
  preparedFunction_.reset();
  if (listing_)
    listing_->reindex();
  invalidate();
}
Json Engine::functionRowsRead(const Json &rows, bool declarations) {
  Json read = Json::array();
  for (auto row : rows) {
    for (const char *note : {"library", "static", "color"})
      row.erase(note);
    if (!declarations)
      row.erase("type");
    // A row always names its address.
    if (row.size() > 1)
      read.push_back(std::move(row));
  }
  return read;
}
void Engine::declarationsChanged(bool viewsReadIt) {
  analyzed_ = false;
  preparedFunction_.reset();
  if (!viewsReadIt)
    forgetNamedViews();
  graphs_.clear();
  textKey_.clear();
  textCache_.clear();
  textLines_.clear();
  functionOrderKey_.clear();
  functionOrder_.clear();
  if (listing_)
    listing_->declarationsChanged(viewsReadIt);
}
void Engine::invalidate() {
  computedStrings_.reset();
  forgetNamedViews();
  graphs_.clear();
  if (listing_) {
    bool frames =
        std::any_of(codeEdits_.begin(), codeEdits_.end(), [](const Json &row) {
          return row.contains("stack_frame");
        });
    listing_->setStackFrames(codeEdits_, frames ? inputHash() : std::string());
    listing_->invalidate();
  }
  textKey_.clear();
  textCache_.clear();
  textLines_.clear();
  functionOrderKey_.clear();
  functionOrder_.clear();
}
void Engine::unindexNamedView(NamedViewPosition position) {
  if (const auto key = namedViewsByKey_.find((*position)->key);
      key != namedViewsByKey_.end() && key->second == position)
    namedViewsByKey_.erase(key);
  if (const auto source = namedViewsBySource_.find((*position)->sourceKey);
      source != namedViewsBySource_.end() && source->second == position)
    namedViewsBySource_.erase(source);
}
void Engine::forgetNamedViews() {
  imageFactsRevision_.reset();
  // The newest are those whose pages clients most likely keep.
  std::size_t kept = 0;
  for (auto &document : namedViews_)
    if (kept++ < ::neverd::limits::worker::kEngineMaxPreviousViews)
      keepPreviousView(std::move(document));
    else
      releases_.retire(std::move(document));
  namedViews_.clear();
  namedViewsByKey_.clear();
  namedViewsBySource_.clear();
  archivedViewsBySource_.clear();
  archivedViewStorage_.reset();
  namedViewBytes_ = 0;
  encodedPageBytes_ = 0;
  ++namedViewsEpoch_;
  viewEdits_.clear();
  restartRenderAhead();
}

void Engine::settleNamedViews() {
  if (listing_)
    syncNamedViews();
  imageFactsHeld_ = imageFactsRevision_ == revision_;
  cacheGenerationBefore_ = listing_ ? listing_->cacheGeneration() : 0;
}

void Engine::keepNamedViewsThrough(std::uint64_t address,
                                   std::vector<std::string> names,
                                   bool pagesStale, ViewEditKind kind) {
  if (viewEdits_.size() == ::neverd::limits::worker::kEngineMaxViewEdits)
    viewEdits_.pop_front();
  viewEdits_.push_back({address, std::move(names), pagesStale, kind});
  ++viewEditCount_;
}

namespace {
bool identifierByte(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         (c >= '0' && c <= '9') || c == '_';
}

/// Adds to \p hashes those of the identifiers \p text spells in [begin, end),
/// each read whole where it crosses either bound.
void spellIdentifiers(std::string_view text, std::size_t begin, std::size_t end,
                      std::vector<std::uint64_t> &hashes) {
  while (begin > 0 && identifierByte(text[begin - 1]))
    --begin;
  while (end < text.size() && identifierByte(text[end]))
    ++end;
  for (std::size_t at = begin; at < end;) {
    if (!identifierByte(text[at])) {
      ++at;
      continue;
    }
    const auto first = at;
    while (at < end && identifierByte(text[at]))
      ++at;
    hashes.push_back(static_cast<std::uint64_t>(
        std::hash<std::string_view>{}(text.substr(first, at - first))));
  }
}
} // namespace

void Engine::readViewEdits(const std::string &sourceKey) {
  const auto found = namedViewsBySource_.find(sourceKey);
  const auto archived = archivedViewsBySource_.find(sourceKey);
  const bool cold = found == namedViewsBySource_.end();
  if (cold && archived == archivedViewsBySource_.end())
    return;
  const auto held = cold ? archived->second : *found->second;
  const auto &document = *held;
  const auto unread = viewEditCount_ - document.viewEditsRead;
  if (!unread)
    return;
  const auto &reads = document.reads;
  const auto text = document.value.find("text");
  std::size_t read = 0;
  bool readEnough = false;
  const auto identifierChar = [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
  };
  const auto hashOf = [](std::string_view token) {
    return static_cast<std::uint64_t>(std::hash<std::string_view>{}(token));
  };
  const auto reaches = [&](const ViewEdit &edit) {
    if (!document.readsKnown || document.storage ||
        std::binary_search(reads.begin(), reads.end(), edit.address) ||
        text == document.value.end() || !text->is_string())
      return true;
    // A name a token of the text spells may now resolve there.
    const std::string_view spelled = text->get_ref<const std::string &>();
    for (const auto &name : edit.names) {
      if (name.empty())
        continue;
      if (!std::all_of(name.begin(), name.end(), identifierChar)) {
        // Spelled otherwise than as one identifier: wherever it is.
        read += spelled.size();
        readEnough =
            read > ::neverd::limits::worker::kEngineMaxViewEditTextBytes;
        if (readEnough || spelled.find(name) != std::string_view::npos)
          return true;
        continue;
      }
      if (!document.spelledRead) {
        spellIdentifiers(spelled, 0, spelled.size(), document.spelled);
        std::sort(document.spelled.begin(), document.spelled.end());
        document.spelled.erase(
            std::unique(document.spelled.begin(), document.spelled.end()),
            document.spelled.end());
        document.spelledRead = true;
      }
      if (std::binary_search(document.spelled.begin(), document.spelled.end(),
                             hashOf(name)))
        return true;
    }
    return false;
  };
  // Behind what is remembered, it may read anything.  Decoration writes
  // again what reaches it but for the pages; comments and names alone it
  // writes into a copy (CodeEdits::takeComments, takeFunctionNames,
  // takeDataNames).  A data's name its pages spell: one that builds again from
  // them goes back to what is kept.
  bool stale = unread > viewEdits_.size(), decorated = false;
  if (!stale)
    for (auto edit = viewEdits_.end() - static_cast<std::ptrdiff_t>(unread);
         edit != viewEdits_.end() && !stale; ++edit) {
      const bool dataName = edit->kind == ViewEditKind::DataName;
      if (!edit->pagesStale && !dataName && decorated && document.othersReached)
        continue;
      if (!reaches(*edit))
        continue;
      if (edit->pagesStale || readEnough ||
          (dataName && document.othersReached)) {
        stale = true;
        continue;
      }
      decorated = true;
      if (edit->kind == ViewEditKind::Comment)
        document.commentsReached = true;
      else if (edit->kind == ViewEditKind::FunctionName)
        document.renamedFunctions.push_back(edit->address);
      else if (dataName)
        document.renamedData.push_back(edit->address);
      else
        document.othersReached = true;
    }
  if (stale) {
    if (cold)
      archivedViewsBySource_.erase(archived);
    else
      dropNamedView(found->second);
    return;
  }
  if (decorated)
    if (const auto key = namedViewsByKey_.find(document.key);
        key != namedViewsByKey_.end())
      namedViewsByKey_.erase(key);
  document.viewEditsRead = viewEditCount_;
}

void Engine::dropNamedView(NamedViewPosition position) {
  archivedViewsBySource_.erase((*position)->sourceKey);
  unindexNamedView(position);
  namedViewBytes_ -= (*position)->bytes;
  encodedPageBytes_ -= (*position)->pageBytes;
  keepPreviousView(std::move(*position));
  namedViews_.erase(position);
}

void Engine::namedViewsTakeRevision(bool storesStand) {
  forgetEncodedPages();
  namedViewsRevision_ = revision_;
  if (listing_)
    namedViewsGeneration_ = listing_->generation();
  if (imageFactsHeld_)
    imageFactsRevision_ = revision_;
  // What such an edit changed no store is kept under (renderStoreIdentity).
  if (storesStand && listing_ && rendersSayTheirReads()) {
    const auto generation = listing_->cacheGeneration();
    if (rendersStoreGeneration_ == cacheGenerationBefore_)
      rendersStoreGeneration_ = generation;
    if (factsStoreGeneration_ == cacheGenerationBefore_)
      factsStoreGeneration_ = generation;
  }
  // What the job has rendered reads as far as its reads say.
  restartRenderAhead();
}

void Engine::archiveNamedView(
    const std::shared_ptr<const NamedView> &document) {
  if (!cacheLimits_.archiveEvictedViews ||
      archivedViewsBySource_.contains(document->sourceKey))
    return;
  if (!archivedViewStorage_)
    archivedViewStorage_ = std::make_shared<ViewStorage>();
  // Keep the engine's undecorated pages, not its mutable pipeline or a second
  // parsed document. All cold views share one temporary file/descriptor.
  auto archived = std::make_shared<NamedView>();
  archived->sourceKey = document->sourceKey;
  archived->viewEditsRead = document->viewEditsRead;
  archived->engineRepresentation = document->engineRepresentation;
  archived->reads = document->reads;
  archived->readsKnown = document->readsKnown;
  archived->renderReads = document->renderReads;
  archived->storage = archivedViewStorage_;
  if (!document->original.empty())
    archived->storedOriginal = archived->storage->append(document->original);
  else if (document->storedOriginal.size)
    archived->storedOriginal = archived->storage->append(
        document->storage->read(document->storedOriginal));
  if (document->storage) {
    for (const auto &record : document->storedEnginePages)
      archived->storedEnginePages.push_back(
          archived->storage->append(document->storage->read(record)));
  } else {
    for (const auto &page : document->enginePages)
      archived->storedEnginePages.push_back(archived->storage->append(page));
  }
  archivedViewsBySource_.emplace(archived->sourceKey, std::move(archived));
}

void Engine::sourceDisplayChanged(std::string_view viewPrefix) {
  if (viewPrefix.empty() && computedStrings_)
    computedStrings_->ordered = false;
  // Encoded pages carry the old revision. Their original documents still
  // stand: only the affected source needs decorating again.
  const bool held = imageFactsRevision_ == revision_;
  ++revision_;
  if (held)
    imageFactsRevision_ = revision_;
  ++sourceDisplayRevisions_;
  namedViewsRevision_ = revision_;
  forgetEncodedPages();
  decorateNamedViewsAgain(viewPrefix);
}

void Engine::decorateNamedViewsAgain(std::string_view viewPrefix) {
  for (const auto &document : namedViews_) {
    if (!document->sourceKey.starts_with(viewPrefix))
      continue;
    document->othersReached = true;
    if (!viewPrefix.empty())
      namedViewsByKey_.erase(document->key);
  }
  if (viewPrefix.empty())
    namedViewsByKey_.clear();
}

void Engine::forgetEncodedPages() {
  for (const auto &document : namedViews_) {
    document->pages.clear();
    document->pageBytes = 0;
  }
  encodedPageBytes_ = 0;
}

Json Engine::namedViewEngineOptions(std::uint64_t address,
                                    const std::string &representation,
                                    const Json &options,
                                    const Json *variableEdits,
                                    const Json *callTypes,
                                    const Json *stackFrame, Json &stale) {
  Json engineOptions = options;
  std::optional<std::string> typeImage;
  auto currentTypeImage = [&](const Json &type) {
    if (!typeImage)
      typeImage = inputHash();
    return type.value("input_sha256", std::string()) == *typeImage;
  };
  const auto row = codeEditRow(address);
  const auto route = representation == "source" ? "c" : representation;
  const auto edits =
      row.is_object()
          ? row.value("views", Json::object()).value(route, Json::object())
          : Json::object();
  if (stackFrame || (row.is_object() && row.contains("stack_frame"))) {
    const auto &Frame = stackFrame ? *stackFrame : row.at("stack_frame");
    if (currentTypeImage(Frame))
      engineOptions["stack_frame"] = Frame;
    else
      stale.push_back(
          "A saved stack correction belongs to a different input image; "
          "reset or reapply it");
  }
  const auto calls = callTypes         ? *callTypes
                     : row.is_object() ? row.value("call_types", Json::object())
                                       : Json::object();
  Json bindings = Json::array();
  for (const auto &[id, type] : calls.items()) {
    if (!currentTypeImage(type)) {
      stale.push_back(
          "A saved call-site declaration belongs to a different input image; "
          "reset or reapply it");
      continue;
    }
    Json binding = type;
    binding["id"] = id;
    bindings.push_back(std::move(binding));
  }
  if (!bindings.empty())
    engineOptions["call_types"] = std::move(bindings);
  const auto associations = variableEdits
                                ? *variableEdits
                                : edits.value("variable_edits", Json::array());
  bool Foreign = false;
  for (const auto &Association : associations)
    Foreign |= !currentTypeImage(Association);
  if (Foreign)
    stale.push_back(
        "Saved variable associations belong to a different input image; "
        "reset or reapply them");
  else if (!associations.empty())
    engineOptions["variable_edits"] = associations;
  Json types = Json::array();
  const Json variableTypes = edits.value("variable_types", Json::object());
  for (const auto &[id, type] : variableTypes.items()) {
    if (!currentTypeImage(type)) {
      stale.push_back(id +
                      ": the saved type belongs to a different input image");
      continue;
    }
    Json binding = type;
    binding["id"] = id;
    binding["function"] = hexAddress(address);
    types.push_back(std::move(binding));
  }
  for (const auto &row : codeEdits_)
    if (row.contains("object_type")) {
      if (!currentTypeImage(row.at("object_type"))) {
        if (stale.empty())
          stale.push_back(
              "Saved object types belong to a different input image");
        continue;
      }
      Json binding = row.at("object_type");
      binding["function"] = hexAddress(address);
      binding["address"] = row.at("addr");
      binding["id"] =
          "global:" +
          std::to_string(parseAddress(row.at("addr").get<std::string>()));
      binding["snapshot"] = "";
      types.push_back(std::move(binding));
    }
  if (!types.empty())
    engineOptions["variable_types"] = std::move(types);
  return engineOptions;
}

Json Engine::originalCallSites(std::uint64_t address) {
  const auto view = irViewFunction();
  if (!view)
    throw Error("unsupported",
                "The engine does not expose original call occurrences");
  prepareFunction(address, "call_sites");
  auto sites = backendJson(view(session_, address, "call_sites", 0, 1));
  if (!sites.contains("source_calls") || !sites.contains("call_snapshot"))
    throw Error("unsupported", "Original call analysis is unavailable");
  return sites;
}

std::string Engine::engineViewPage(std::uint64_t address,
                                   const std::string &representation,
                                   std::size_t next, bool sourceView,
                                   const Json &engineOptions,
                                   const std::string &optionText) {
  const auto view = irViewFunction();
  const auto extended = irViewExFunction();
  return backendText(
      sourceView && extended && !engineOptions.empty()
          ? extended(session_, address, representation.c_str(), next,
                     ::neverd::limits::worker::kEngineEnginePageLines,
                     optionText.c_str())
          : view(session_, address, representation.c_str(), next,
                 ::neverd::limits::worker::kEngineEnginePageLines),
      true);
}

void Engine::primeSourcePage(std::uint64_t address) {
  if (!irViewFunction())
    return;
  try {
    (void)engineViewPage(address, "source", 0, true, Json::object(), "{}");
  } catch (const Error &) {
    // Some functions can be analyzed even when their source cannot be emitted.
  }
}

void Engine::syncNamedViews() {
  const auto generation = listing().viewGeneration();
  if (namedViewsRevision_ != revision_ ||
      namedViewsListingGeneration_ != generation) {
    forgetNamedViews();
    namedViewsRevision_ = revision_;
    namedViewsListingGeneration_ = generation;
  }
  // Decoration reads what else the listing's generation says, as functions'
  // names: each document builds again from its pages.
  if (namedViewsGeneration_ != listing().generation()) {
    decorateNamedViewsAgain();
    namedViewsGeneration_ = listing().generation();
  }
}

std::string Engine::namedViewSourceKey(std::uint64_t address,
                                       const std::string &representation,
                                       const std::string &optionText) {
  return hexAddress(address) + ":" + representation + ":" +
         std::to_string(listing().viewGeneration()) + ":" + optionText;
}

std::shared_ptr<const Engine::NamedView>
Engine::namedView(std::uint64_t address, const std::string &representation,
                  const Json &options, const Json *variableEdits,
                  const Json *callTypes, const Json *stackFrame) {
  const auto view = irViewFunction();
  const auto extended = irViewExFunction();
  if (!options.is_object() ||
      options.dump().size() >
          ::neverd::limits::worker::kEngineNamedViewOptionsDumpSizeLimit)
    throw Error("invalid_request", "source_options must be a bounded object");
  if (!options.empty() && !extended)
    throw Error("unsupported", "This engine does not support source options");
  if (!view)
    return nullptr;
  const bool sourceView = representation == "c" || representation == "llvmc" ||
                          representation == "source" ||
                          representation == "cpp" || representation == "rust" ||
                          representation == "go";
  const bool recovery = options.contains(interpreter_recovery::kCapability);
  std::optional<neverd_devirtualize_options_v10> recoveryOptions;
  if (recovery) {
    recoveryOptions = interpreter_recovery::options(options, representation);
    if (!interpreter_recovery::function())
      throw Error("unsupported",
                  "This engine does not support interpreter source recovery");
  }
  if (!sourceView && !options.empty())
    throw Error("invalid_request", "Source options require a source view");
  Json staleVariableTypes = Json::array();
  const Json engineOptions =
      sourceView && !recovery
          ? namedViewEngineOptions(address, representation, options,
                                   variableEdits, callTypes, stackFrame,
                                   staleVariableTypes)
          : options;
  // The edited source can be the first valid source view of this function.
  // Prepare its machine occurrences before the SDK applies the call contract.
  const std::string_view prepareView = engineOptions.contains("call_types")
                                           ? std::string_view("call_sites")
                                           : std::string_view(representation);
  const auto optionText = engineOptions.dump();
  (void)listing().functionAliases();
  const auto cacheKey = [&] {
    syncNamedViews();
    return hexAddress(address) + ":" + representation + ":" +
           std::to_string(namedViewsEpoch_) + ":" +
           std::to_string(listing().viewGeneration()) + ":" + optionText;
  };
  const auto lookupKey = cacheKey();
  const auto sourceKey =
      namedViewSourceKey(address, representation, optionText);
  readViewEdits(sourceKey);
  if (const auto cached = namedViewsByKey_.find(lookupKey);
      cached != namedViewsByKey_.end()) {
    namedViews_.splice(namedViews_.begin(), namedViews_, cached->second);
    // An unrelated declaration may clear the reference index while this
    // document's reads still hold. Restore it once, not on each source page.
    if (!listing().hasVirtualCalls(address))
      keepVirtualCalls(namedViews_.front()->value);
    return namedViews_.front();
  }
  std::shared_ptr<const NamedView> reused;
  const auto bySource = namedViewsBySource_.find(sourceKey);
  if (bySource != namedViewsBySource_.end() &&
      (!(*bySource->second)->original.empty() ||
       !(*bySource->second)->enginePages.empty() ||
       (*bySource->second)->storage))
    reused = *bySource->second;
  else if (const auto archived = archivedViewsBySource_.find(sourceKey);
           archived != archivedViewsBySource_.end())
    reused = archived->second;
  // Comments and names alone reached it since decoration: they are written
  // into a copy of it as decoration writes them, data's names first, as the
  // engine text decoration reads spells them.
  if (reused && !reused->storage && sourceView && !recovery &&
      !reused->othersReached &&
      (reused->commentsReached || !reused->renamedFunctions.empty() ||
       !reused->renamedData.empty())) {
    const bool named = !reused->renamedFunctions.empty();
    // One patch says what it wrote, which a page of the document it is made
    // of then reads (changedPage); and where the read being answered names a
    // page of that document, which no one else holds, it is written into the
    // document itself: no other read can name a page of it for the document
    // it was to be compared with.
    const bool one = int(!reused->renamedData.empty()) + int(named) +
                         int(reused->commentsReached) ==
                     1;
    const auto held = bySource->second;
    const bool take = one && !checkViewChanges_ &&
                      clientDocument_ == reused->id && reused.use_count() == 2;
    const auto fieldsBefore = reused->value.size();
    const auto textBefore =
        reused->value.at("text").get_ref<const std::string &>().size();
    const bool endedLine =
        textBefore &&
        reused->value.at("text").get_ref<const std::string &>().back() == '\n';
    Json &taken = const_cast<NamedView &>(*reused).value;
    Json full = take ? Json(std::move(taken)) : Json(reused->value);
    // A patch that refuses, or does not return, leaves the view as it was.
    struct Restore {
      Json *value, *into;
      ~Restore() {
        if (into)
          *into = std::move(*value);
      }
    } restore{&full, take ? &taken : nullptr};
    DocumentChange change;
    CodeEdits::ViewChange *const wrote = one ? &change.wrote : nullptr;
    std::optional<CodeEdits::EngineText> respelled;
    bool tookData = true;
    if (!reused->renamedData.empty()) {
      tookData = false;
      // What each is called now where that is a spelling alone, as the engine
      // says it of the render the pages came from (renderedAheadPages); the
      // rest its text spells already.
      const auto renamedNow =
          reused->engineText ? userReadsRenamed(reused->renderReads) : Json();
      if (renamedNow.is_array()) {
        auto renamedData = reused->renamedData;
        std::sort(renamedData.begin(), renamedData.end());
        renamedData.erase(std::unique(renamedData.begin(), renamedData.end()),
                          renamedData.end());
        Json rows = Json::array();
        for (const auto &row : renamedNow)
          if (std::binary_search(
                  renamedData.begin(), renamedData.end(),
                  parseAddress(row.at("addr").get<std::string>())))
            rows.push_back(row);
        if (rows.size() == renamedData.size())
          respelled = CodeEdits::takeDataNames(full, *reused->engineText, rows,
                                               codeEditRow(address),
                                               representation, wrote);
        tookData = respelled.has_value();
      }
    }
    if (tookData &&
        (!named || CodeEdits::takeFunctionNames(full, reused->renamedFunctions,
                                                imageFacts(), wrote)) &&
        (!reused->commentsReached ||
         CodeEdits::takeComments(full, address, reused->definitionLine,
                                 imageFacts(), wrote))) {
      if (take) {
        // The patch is written: the document it was holds nothing now and is
        // no page's base, whatever becomes of the one being made.
        restore.into = nullptr;
        unindexNamedView(held);
        namedViewBytes_ -= (*held)->bytes;
        encodedPageBytes_ -= (*held)->pageBytes;
        releases_.retire(std::move(*held));
        namedViews_.erase(held);
        ++documentsTaken_;
      }
      // A page's own statement of a function's name, as a kept page's.
      if (named)
        change.stated = currentNamesInView(full);
      auto document = std::make_shared<NamedView>();
      document->id = ++namedViewIds_;
      document->enginePages = reused->enginePages;
      document->engineRepresentation = reused->engineRepresentation;
      document->original = reused->original;
      document->reads = reused->reads;
      document->readsKnown = reused->readsKnown;
      document->definitionLine = reused->definitionLine;
      // The identifiers its text spells: those of the text it is a copy of,
      // and those of what the patch wrote, which the texts differ in alone.
      if (reused->spelledRead) {
        const std::string_view after =
            full.at("text").get_ref<const std::string &>();
        std::size_t prefix = 0, suffix = 0;
        if (take) {
          // The text it was is this one now: what the patch wrote lies
          // between the first span it says and the last.
          const auto &spans = change.wrote.text;
          prefix = spans.empty() ? after.size() : spans.front().begin;
          suffix = spans.empty() ? 0 : textBefore - spans.back().end;
        } else {
          const std::string_view before =
              reused->value.at("text").get_ref<const std::string &>();
          const auto common = std::min(before.size(), after.size());
          while (prefix < common && before[prefix] == after[prefix])
            ++prefix;
          while (suffix < common - prefix &&
                 before[before.size() - 1 - suffix] ==
                     after[after.size() - 1 - suffix])
            ++suffix;
        }
        document->spelled = reused->spelled;
        spellIdentifiers(after, prefix, after.size() - suffix,
                         document->spelled);
        std::sort(document->spelled.begin(), document->spelled.end());
        document->spelled.erase(
            std::unique(document->spelled.begin(), document->spelled.end()),
            document->spelled.end());
        document->spelledRead = true;
      }
      document->engineText =
          respelled ? std::make_shared<const CodeEdits::EngineText>(
                          std::move(*respelled))
                    : reused->engineText;
      document->renderReads = reused->renderReads;
      document->pagesRenamed =
          reused->pagesRenamed || document->engineText != reused->engineText;
      commentPatches_ += reused->commentsReached;
      namePatches_ += named;
      dataNamePatches_ += document->engineText != reused->engineText;
      // What the patch wrote, by the lines of the document it was made of,
      // which this one has as many of.
      if (one && full.size() == fieldsBefore) {
        const auto &text = full.at("text").get_ref<const std::string &>();
        const bool endsLine = !text.empty() && text.back() == '\n';
        const auto lineCount = static_cast<std::size_t>(
                                   std::count(text.begin(), text.end(), '\n')) +
                               1 - endsLine;
        auto lines =
            endsLine == endedLine && lineCount == reused->lines.size()
                ? changedLines(change.wrote, reused->lines, textBefore, text)
                : std::nullopt;
        if (lines) {
          change.lines = std::move(*lines);
          change.from = reused->id;
          document->change =
              std::make_shared<const DocumentChange>(std::move(change));
        }
      }
      return keepNamedView(std::move(document), std::move(full), lookupKey,
                           sourceKey, cacheKey() == lookupKey);
    }
  }
  // Its pages spell a data's name it has not taken: it builds again from what
  // is kept, which respells it, or from the engine.
  if (reused && bySource != namedViewsBySource_.end() &&
      (reused->pagesRenamed || !reused->renamedData.empty())) {
    dropNamedView(bySource->second);
    reused = nullptr;
  }
  Json original;
  if (reused && !reused->original.empty())
    original = Json::parse(reused->original);
  else if (reused && reused->storedOriginal.size)
    original = Json::parse(reused->storage->read(reused->storedOriginal));
  keptRenamed_ = nullptr;
  keptReads_.clear();
  // A first visit to a function rendered ahead reads those pages.
  const std::vector<std::string> renderedPages =
      reused || recovery
          ? std::vector<std::string>()
          : renderedAheadPages(address, representation, optionText, sourceKey);
  // The engine's pages of the same source build the document again as they
  // built it the first time.
  const std::vector<std::string> *replay =
      reused && reused->original.empty() ? &reused->enginePages
      : !renderedPages.empty()           ? &renderedPages
                                         : nullptr;
  if (viewRead_ == ViewRead::KeptOnly && original.is_null() && !replay)
    throw Error("not_kept", "No session has kept this view");
  // A hit answers from its finished document without pretending the mutable
  // Session still holds this function. Graph/IR requests prepare it normally.
  if (original.is_null() && !replay && !recovery) {
    ++namedViewRenders_;
    prepareFunction(address, prepareView);
  }
  // Whole-program VM preparation can analyze(), invalidating the listing and
  // advancing the revision. Rebuild aliases and stamp the prepared context;
  // never keep an alias reference across that invalidation.
  // Preparation may also discover this function and create its display
  // alias. Decide whether an IR view needs renaming only after that step,
  // so the first page and subsequent pages use the same presentation.
  if (listing().functionAliases().empty() && !sourceView)
    return nullptr;
  const auto key = cacheKey();
  auto document = std::make_shared<NamedView>();
  document->id = ++namedViewIds_;
  {
    // The whole function, from as many engine pages as it fills: the engine
    // emits it once and pages it from there.
    Json full = std::move(original);
    if (full.is_null() && recovery) {
      const char *report = nullptr;
      const char *source = interpreter_recovery::function()(
          session_, address, &*recoveryOptions, &report);
      const bool hasSource = source != nullptr;
      std::unique_ptr<const char, decltype(&neverd_free_string)> ownedReport(
          report, neverd_free_string);
      auto text = ownedString(source);
      auto evidence = Json::parse(ownedString(ownedReport.release()));
      if (!evidence.is_object())
        throw Error("unavailable", "Interpreter recovery returned no report");
      const bool available =
          hasSource && !text.empty() && evidence.value("complete", false);
      if (!available)
        text.clear();
      full = {{"schema_version", 1},
              {"address", hexAddress(address)},
              {"representation", representation},
              {"dialect", "c"},
              {"mapping_status", "unmapped_recovery_source"},
              {"text", std::move(text)},
              {"rows", Json::array()},
              {"library_regions", Json::array()},
              {"code_names", Json::array()},
              {"source_names", Json::array()},
              {"references", Json::array()},
              {"offset", 0},
              {"byte_offset", 0},
              {"complete", true},
              {"next_offset", nullptr},
              {"source_available", available},
              {"recovery_report", std::move(evidence)}};
    }
    auto backendRepresentation =
        replay && reused ? reused->engineRepresentation : representation;
    std::vector<std::string> enginePages;
    for (std::size_t next = 0;
         full.is_null() || !full.value("complete", false);) {
      std::string text;
      if (replay) {
        const bool stored =
            reused && reused->storage && replay == &reused->enginePages;
        const auto count =
            stored ? reused->storedEnginePages.size() : replay->size();
        if (enginePages.size() >= count)
          return nullptr;
        text = stored ? reused->storage->read(
                            reused->storedEnginePages[enginePages.size()])
                      : (*replay)[enginePages.size()];
      } else
        text = engineViewPage(address, backendRepresentation, next, sourceView,
                              engineOptions, optionText);
      auto page = parsedBackendText(text);
      if (replay && next == 0) {
        const bool respelled = !keptRenamed_.is_null();
        if (!keptPageReadsCurrentNames(page) ||
            (respelled && !CodeEdits::respell(page, keptRenamed_))) {
          if (viewRead_ == ViewRead::KeptOnly)
            throw Error("not_kept", "A kept view reads a name since changed");
          replay = nullptr;
          prepareFunction(address, prepareView);
          text = engineViewPage(address, backendRepresentation, next,
                                sourceView, engineOptions, optionText);
          page = parsedBackendText(text);
        } else if (respelled)
          // The document builds again from the page that reads as it does.
          text = page.dump();
      }
      // Older page APIs offer HighC but not the automatic source dialect.
      // Keep the Pseudocode action useful, with the actual dialect reported.
      if (!replay && next == 0 && options.empty() &&
          representation == "source" && page.is_object() &&
          !page.contains("text") &&
          page.value("mapping_status", std::string()) ==
              "unsupported_representation") {
        backendRepresentation = "c";
        text =
            backendText(view(session_, address, "c", next,
                             ::neverd::limits::worker::kEngineEnginePageLines),
                        true);
        page = parsedBackendText(text);
      }
      if (!page.is_object() || !page.contains("text") ||
          !page["text"].is_string() || !page.contains("rows") ||
          !page["rows"].is_array() ||
          page.value("offset", std::size_t{0}) != next)
        return nullptr;
      if (sourceView) {
        if (full.is_null())
          enginePages.push_back(std::move(text));
        else {
          // Only the first page contributes whole-function metadata below.
          // Retaining its repeated copies on every page can evict a document
          // that otherwise fits, rebuilding the whole source on each scroll.
          // Keep exactly the fields the merge and its replay read.
          for (auto item = page.begin(); item != page.end();)
            if (item.key() == "text" || item.key() == "rows" ||
                item.key() == "source_names" || item.key() == "references" ||
                item.key() == "offset" || item.key() == "complete" ||
                item.key() == "next_offset")
              ++item;
            else
              item = page.erase(item);
          enginePages.push_back(page.dump());
        }
      }
      const bool complete = page.value("complete", false);
      const Json following = page.value("next_offset", Json());
      if (full.is_null()) {
        full = std::move(page);
      } else {
        full["text"].get_ref<std::string &>() +=
            page["text"].get_ref<const std::string &>();
        for (auto &row : page["rows"])
          full["rows"].push_back(std::move(row));
        // A spelled page names the source names on it alone, and an LLVM IR
        // page the globals on its lines.
        for (const char *field : {"source_names", "references"})
          if (auto names = page.find(field);
              names != page.end() && names->is_array() &&
              full.contains(field) && full[field].is_array())
            for (auto &name : *names)
              full[field].push_back(std::move(name));
      }
      if (complete)
        break;
      if (!following.is_number_unsigned() ||
          following.get<std::size_t>() <= next)
        return nullptr;
      next = following.get<std::size_t>();
    }
    full["complete"] = true;
    full["next_offset"] = nullptr;
    full["representation"] = representation;
    full["source_options"] = options;
    if (replay)
      currentNamesInView(full);
    if (representation == "source" && backendRepresentation == "c")
      full["dialect"] = "c";
    if (sourceView && !enginePages.empty()) {
      if (!replay && backendRepresentation == representation)
        keepVisitedRender(address, representation, optionText, enginePages);
      document->enginePages = std::move(enginePages);
      document->engineRepresentation = backendRepresentation;
      // What the render the pages came from read.
      document->renderReads = replay == &renderedPages ? keptReads_
                              : replay                 ? reused->renderReads
                                                       : userReads();
    } else if (sourceView)
      document->original = full.dump();
    for (const auto &reason : staleVariableTypes)
      full["stale_variable_types"].push_back(reason);
    if (sourceView && !recovery)
      CodeEdits::spellIdentifierSymbols(full);
    // The resolver below runs other operations, so the decoration names
    // functions from a copy of the listing's display names.
    auto displayNames = CodeEdits::FunctionAliases(listing().functionAliases());
    if (sourceView && !pdbDisplayNames_.empty()) {
      const auto &source = full.at("text").get_ref<const std::string &>();
      for (const auto &name : full.value("source_names", Json::array())) {
        if (!name.contains("address") || !name.at("address").is_string())
          continue;
        const auto begin = name.value("begin_byte", std::size_t{0});
        const auto end = name.value("end_byte", std::size_t{0});
        if (end <= begin || end > source.size())
          continue;
        if (const auto alias = listing().pdbDataName(
                parseAddress(name.at("address").get<std::string>())))
          displayNames.emplace(source.substr(begin, end - begin), *alias);
      }
    }
    if (reused && reused->readsKnown) {
      document->reads = reused->reads;
      document->readsKnown = true;
    } else if (sourceView && !recovery) {
      // What the render its pages came from read, kept or this one: every
      // address whose name or declaration the session's results asked since
      // they were last let go of, which holds this function's.
      noteRenderReads(*document, document->renderReads);
    }
    // What a data's new name respells, of an engine document of C on one
    // page, as respell reads its kept page (renderedAheadPages).
    std::shared_ptr<CodeEdits::EngineText> engineText;
    if (sourceView && !recovery && document->enginePages.size() == 1)
      engineText =
          std::make_shared<CodeEdits::EngineText>(CodeEdits::engineText(full));
    if (sourceView && !recovery)
      CodeEdits::decorate(
          full, codeEditRow(address), address, representation, imageFacts(),
          displayNames,
          [this](const std::string &name) -> std::optional<std::uint64_t> {
            // The address the resolve operation answers, without describing
            // the function there; a query it refuses names nothing.
            if (name.empty() ||
                name.size() >
                    ::neverd::limits::worker::kEngineNamedViewNameSizeLimit ||
                name.find('\0') != std::string::npos)
              return std::nullopt;
            try {
              requireLoaded();
              analyzeBeforeFunctionQueries();
              if (name.starts_with("0x") || name.starts_with("0X"))
                return parseAddress(name);
              if (const auto named = resolvedName(name))
                return named->second;
              return std::nullopt;
            } catch (const Error &) {
              return std::nullopt;
            }
          },
          &document->definitionLine, engineText.get());
    document->engineText = std::move(engineText);
    if (document->readsKnown)
      noteDecorationReads(*document, full, address);
    std::vector<std::pair<std::size_t, std::ptrdiff_t>> shift;
    if (!sourceView) {
      full["text"] = renameIdentifiers(full["text"].get<std::string>(),
                                       listing().functionAliases(), shift);
      // A global's name reads as the renamed text spells it.
      if (auto references = full.find("references");
          references != full.end() && references->is_array())
        for (auto &reference : *references)
          if (reference.contains("name") && reference["name"].is_string()) {
            std::vector<std::pair<std::size_t, std::ptrdiff_t>> unused;
            reference["name"] =
                renameIdentifiers(reference["name"].get<std::string>(),
                                  listing().functionAliases(), unused);
          }
    }
    const std::size_t base = full.value("byte_offset", std::size_t{0});
    if (auto regions = full.find("library_regions");
        regions != full.end() && regions->is_array())
      for (auto &region : *regions)
        if (auto spans = region.find("spans");
            spans != region.end() && spans->is_array())
          for (auto &span : *spans)
            for (const char *field : {"begin_byte", "end_byte"})
              if (span.contains(field) && span[field].is_number_unsigned() &&
                  span[field].get<std::size_t>() >= base)
                span[field] =
                    base +
                    shiftedOffset(span[field].get<std::size_t>() - base, shift);
    if (auto names = full.find("source_names");
        names != full.end() && names->is_array())
      for (auto &name : *names)
        for (const char *field : {"begin_byte", "end_byte"})
          if (name.contains(field) && name[field].is_number_unsigned() &&
              name[field].get<std::size_t>() >= base)
            name[field] =
                base +
                shiftedOffset(name[field].get<std::size_t>() - base, shift);
    // Renames before the definition move where it begins, not its line; so
    // too where the lines after it begin.
    for (const auto &[region, field] : {std::pair{"prelude", "end_byte"},
                                        std::pair{"epilogue", "begin_byte"}})
      if (auto bounds = full.find(region);
          bounds != full.end() && bounds->is_object() &&
          bounds->contains(field) && (*bounds)[field].is_number_unsigned() &&
          (*bounds)[field].get<std::size_t>() >= base)
        (*bounds)[field] =
            base +
            shiftedOffset((*bounds)[field].get<std::size_t>() - base, shift);
    // If resolving source names changed the listing while decorating this
    // document, it remains usable for this response but is not reusable yet.
    const bool reusable = cacheKey() == key;
    return keepNamedView(std::move(document), std::move(full), key, sourceKey,
                         reusable);
  }
  return document;
}

void Engine::keepVirtualCalls(const Json &full) {
  if (full.contains("virtual_calls")) {
    const auto representation = full.value("representation", "");
    if (representation == "c" || representation == "source" ||
        representation == "cpp" || representation == "rust" ||
        representation == "go")
      listing().setVirtualCalls(
          parseAddress(full.at("address").get<std::string>()),
          full.at("virtual_calls"));
  }
}

std::shared_ptr<const Engine::NamedView>
Engine::keepNamedView(std::shared_ptr<NamedView> document, Json full,
                      const std::string &key, const std::string &sourceKey,
                      bool reusable) {
  // A replay from the render store carries the same evidence as a fresh
  // render. Preview declarations are not the session's committed facts.
  if (reusable)
    keepVirtualCalls(full);
  {
    const auto &text = full["text"].get_ref<const std::string &>();
    document->lines.push_back(0);
    for (auto at = text.find('\n');
         at != std::string::npos && at + 1 < text.size();
         at = text.find('\n', at + 1))
      document->lines.push_back(at + 1);
    document->orderedRows = orderedViewItems(full, "rows", "line", "line");
    document->orderedReferences =
        orderedViewItems(full, "references", "line", "line");
    document->orderedSourceNames =
        orderedViewItems(full, "source_names", "begin_byte", "end_byte");
    document->orderedCodeNames =
        orderedViewItems(full, "code_names", "begin_byte", "end_byte");
    document->rowBounds =
        viewBounds(full, "rows", "line", "line", document->orderedRows);
    document->referenceBounds = viewBounds(full, "references", "line", "line",
                                           document->orderedReferences);
    document->sourceNameBounds =
        viewBounds(full, "source_names", "begin_byte", "end_byte",
                   document->orderedSourceNames);
    document->codeNameBounds =
        viewBounds(full, "code_names", "begin_byte", "end_byte",
                   document->orderedCodeNames);
    document->value = std::move(full);
    document->key = key;
    document->viewEditsRead = viewEditCount_;
    document->sourceKey = sourceKey;
    if (!reusable)
      return document;
    auto jsonBytes = namedViewJsonBytes(document->value);
    std::size_t originalBytes = document->original.capacity();
    for (const auto &page : document->enginePages)
      originalBytes += page.capacity();
    if (jsonBytes > cacheLimits_.namedViewBytes ||
        originalBytes > cacheLimits_.namedViewBytes - jsonBytes) {
      document->spill();
      jsonBytes = namedViewJsonBytes(document->value);
    }
    auto overhead =
        sizeof(NamedView) + 8 * sizeof(void *) + document->key.capacity() + 1 +
        document->sourceKey.capacity() + 1 + document->original.capacity() + 1 +
        document->engineRepresentation.capacity() + 1 +
        document->enginePages.capacity() * sizeof(std::string);
    overhead +=
        document->storedEnginePages.capacity() * sizeof(ViewStorage::Record);
    if (document->storage)
      overhead += sizeof(ViewStorage) + 2 * sizeof(void *);
    for (const auto &[field, chunks] : document->storedItems)
      overhead += sizeof(decltype(document->storedItems)::value_type) +
                  4 * sizeof(void *) + field.capacity() + 1 +
                  chunks.capacity() * sizeof(NamedView::ItemChunk);
    for (const auto &page : document->enginePages)
      overhead += page.capacity() + 1;
    if (const auto &engine = document->engineText) {
      overhead += sizeof(CodeEdits::EngineText) + engine->text.capacity() + 1 +
                  engine->sourceNames.capacity() *
                      sizeof(decltype(engine->sourceNames)::value_type);
      if (engine->globals) {
        overhead +=
            engine->globals->capacity() * sizeof(CodeEdits::EngineText::Global);
        for (const auto &global : *engine->globals)
          overhead += global.name.capacity() + 1;
      }
    }
    overhead += document->renderReads.capacity() + 1;
    if (const auto &change = document->change)
      overhead +=
          sizeof(DocumentChange) +
          change->lines.capacity() *
              sizeof(decltype(change->lines)::value_type) +
          change->wrote.text.capacity() * sizeof(CodeEdits::ViewChange::Span) +
          (change->wrote.codeNames.capacity() +
           change->wrote.sourceNames.capacity()) *
              sizeof(CodeEdits::ViewChange::Moved) +
          (change->wrote.rows.capacity() + change->wrote.names.capacity()) *
              sizeof(std::size_t) +
          (change->wrote.identity ? change->wrote.identity->capacity() + 1 : 0);
    for (const auto *bounds :
         {&document->rowBounds, &document->referenceBounds,
          &document->sourceNameBounds, &document->codeNameBounds}) {
      if (overhead > cacheLimits_.namedViewBytes ||
          bounds->capacity() > (cacheLimits_.namedViewBytes - overhead) /
                                   sizeof(ViewBounds::value_type)) {
        archiveNamedView(document);
        return document;
      }
      overhead += bounds->capacity() * sizeof(ViewBounds::value_type);
    }
    if (jsonBytes <= cacheLimits_.namedViewBytes &&
        overhead <= cacheLimits_.namedViewBytes - jsonBytes &&
        document->lines.capacity() <=
            (cacheLimits_.namedViewBytes - jsonBytes - overhead) /
                sizeof(std::size_t)) {
      document->bytes = jsonBytes + overhead +
                        document->lines.capacity() * sizeof(std::size_t);
      if (const auto same = namedViewsBySource_.find(sourceKey);
          same != namedViewsBySource_.end()) {
        const auto it = same->second;
        unindexNamedView(it);
        namedViewBytes_ -= (*it)->bytes;
        encodedPageBytes_ -= (*it)->pageBytes;
        keepPreviousView(std::move(*it));
        namedViews_.erase(it);
      }
      while (
          !namedViews_.empty() &&
          (namedViews_.size() >=
               ::neverd::limits::worker::kEngineMaxNamedViews ||
           document->bytes > cacheLimits_.namedViewBytes - namedViewBytes_)) {
        archiveNamedView(namedViews_.back());
        unindexNamedView(std::prev(namedViews_.end()));
        namedViewBytes_ -= namedViews_.back()->bytes;
        encodedPageBytes_ -= namedViews_.back()->pageBytes;
        releases_.retire(std::move(namedViews_.back()));
        namedViews_.pop_back();
      }
      // Keep completed documents ahead of optional encoded pages. Loading a
      // document may retire pages, but cannot exceed the shared byte limit.
      if (encodedPageBytes_ >
          cacheLimits_.namedViewBytes - namedViewBytes_ - document->bytes)
        forgetEncodedPages();
      namedViews_.push_front(document);
      namedViewsByKey_[document->key] = namedViews_.begin();
      namedViewsBySource_[sourceKey] = namedViews_.begin();
      namedViewBytes_ += document->bytes;
    } else
      archiveNamedView(document);
  }
  return document;
}

namespace {
/// A code page the 8 MiB frame can carry, with the response envelope left
/// beside it. Metadata that does not fit is omitted; the text stays.
bool codePageFitsFrame(const EncodedJson &encoded) {
  return encoded.text().size() <
         MaxFrameBytes - ::neverd::limits::worker::kEngineCodePageFrameEnvelope;
}
void dropUnpaintedCodeMetadata(Json &page) {
  for (const char *field : {"source_variables", "library_regions",
                            "source_calls", "identifier_symbols"})
    if (page.contains(field))
      page[field] = Json::array();
}
void keepFirstRowAddress(Json &page) {
  if (!page.contains("rows") || !page["rows"].is_array())
    return;
  for (auto &row : page["rows"]) {
    if (!row.contains("addresses") || !row["addresses"].is_array() ||
        row["addresses"].size() <= 1)
      continue;
    Json kept = Json::array();
    kept.push_back(row["addresses"].front());
    row["addresses"] = std::move(kept);
  }
}
} // namespace

void Engine::keepPreviousView(std::shared_ptr<const NamedView> document) {
  if (!document)
    return;
  const auto bytes = document->bytes;
  if (!bytes || bytes > ::neverd::limits::worker::kEngineMaxPreviousViewBytes) {
    releases_.retire(std::move(document));
    return;
  }
  // Its encoded pages answer nothing a delta reads.
  document->pages.clear();
  document->pageBytes = 0;
  previousViews_.push_back(std::move(document));
  previousViewBytes_ += bytes;
  while (previousViews_.size() >
             ::neverd::limits::worker::kEngineMaxPreviousViews ||
         previousViewBytes_ >
             ::neverd::limits::worker::kEngineMaxPreviousViewBytes) {
    previousViewBytes_ -= previousViews_.front()->bytes;
    releases_.retire(std::move(previousViews_.front()));
    previousViews_.pop_front();
  }
}

std::optional<std::array<std::uint64_t, 3>>
Engine::pageName(const std::string &etag) const {
  // instanceTag_-document-start-end, as namedViewPage names a page.
  if (!etag.starts_with(instanceTag_ + "-"))
    return std::nullopt;
  std::string_view rest(etag);
  rest.remove_prefix(instanceTag_.size() + 1);
  std::array<std::uint64_t, 3> parts{};
  for (std::size_t part = 0; part < 3; ++part) {
    const auto dash = part < 2 ? rest.find('-') : rest.size();
    if (dash == std::string_view::npos || dash == 0)
      return std::nullopt;
    const auto field = rest.substr(0, dash);
    const auto [end, error] =
        std::from_chars(field.data(), field.data() + field.size(), parts[part]);
    if (error != std::errc() || end != field.data() + field.size())
      return std::nullopt;
    rest.remove_prefix(part < 2 ? dash + 1 : dash);
  }
  return parts;
}

std::optional<Engine::NamedPage> Engine::namedPage(const std::string &etag,
                                                   bool previous) const {
  const auto parts = pageName(etag);
  if (!parts)
    return std::nullopt;
  const NamedView *found = nullptr;
  for (const auto &document : namedViews_)
    if (document->id == (*parts)[0])
      found = document.get();
  for (const auto &document : previousViews_)
    if (previous && !found && document->id == (*parts)[0])
      found = document.get();
  if (!found)
    return std::nullopt;
  return NamedPage{found, (*parts)[1], (*parts)[2]};
}

bool Engine::holdsPageOf(const std::string &etag) const {
  if (namedPage(etag, false))
    return true;
  // A patch written into the document a page names leaves that document
  // behind, and says what it wrote of it (DocumentChange): a view of more
  // pages than one reads its second through that, as its first was read.
  const auto parts = pageName(etag);
  if (!parts)
    return false;
  return std::any_of(
      namedViews_.begin(), namedViews_.end(), [&](const auto &document) {
        return document->change && document->change->from == (*parts)[0];
      });
}

std::optional<PageSource>
Engine::keptClientPage(const std::string &etag) const {
  const auto page = namedPage(etag, true);
  if (!page || page->document->value.contains("recovery_report"))
    return std::nullopt;
  const auto &found = *page->document;
  const auto &text = found.value.at("text").get_ref<const std::string &>();
  const auto size = found.storage ? found.storedText.size : text.size();
  const std::size_t total = size ? found.lines.size() : 0;
  if (page->start > page->end || page->end > total)
    return std::nullopt;
  return namedViewLines(found, page->start, page->end, page->start == 0);
}

PageSource Engine::namedViewLines(const NamedView &document, std::size_t start,
                                  std::size_t end, bool first) const {
  const auto &namedView_ = document.value;
  const auto &namedViewLines_ = document.lines;
  const auto &text = namedView_.at("text").get_ref<const std::string &>();
  const auto textSize =
      document.storage ? document.storedText.size : text.size();
  const std::size_t total = textSize ? namedViewLines_.size() : 0;
  const auto startByte = start < namedViewLines_.size() && textSize != 0
                             ? namedViewLines_[start]
                             : textSize;
  const auto endByte =
      end < namedViewLines_.size() ? namedViewLines_[end] : textSize;
  PageSource page;
  for (const auto &[field, value] : namedView_.items())
    if (field != "text" && field != "rows" &&
        (field != "recovery_report" || first) &&
        !((field == "source_names" || field == "code_names" ||
           field == "references") &&
          value.is_array()))
      page.value(field, value);
  if (document.storage) {
    page.own("text",
             document.storage->read({document.storedText.offset + startByte,
                                     endByte - startByte}));
    page.own("rows", document.itemsOnPage("rows", start, end));
    if (namedView_.contains("references") &&
        namedView_.at("references").is_array())
      page.own("references", document.itemsOnPage("references", start, end));
  } else {
    page.text("text",
              std::string_view(text).substr(startByte, endByte - startByte));
    page.items("rows", viewItemsOnPage(namedView_.at("rows"),
                                       document.orderedRows, "line", "line",
                                       true, start, end, &document.rowBounds));
    if (const auto references = namedView_.find("references");
        references != namedView_.end() && references->is_array()) {
      page.items("references",
                 viewItemsOnPage(*references, document.orderedReferences,
                                 "line", "line", true, start, end,
                                 &document.referenceBounds));
    }
  }
  const std::size_t base = namedView_.value("byte_offset", std::size_t{0});
  for (const char *field : {"source_names", "code_names"}) {
    if (!namedView_.contains(field) || !namedView_.at(field).is_array())
      continue;
    if (document.storage) {
      page.own(field,
               document.itemsOnPage(field, base + startByte, base + endByte));
      continue;
    }
    const bool ordered = std::string_view(field) == "source_names"
                             ? document.orderedSourceNames
                             : document.orderedCodeNames;
    page.items(field, viewItemsOnPage(namedView_.at(field), ordered,
                                      "begin_byte", "end_byte", false,
                                      base + startByte, base + endByte,
                                      std::string_view(field) == "source_names"
                                          ? &document.sourceNameBounds
                                          : &document.codeNameBounds));
  }
  page.own("offset", start);
  page.own("byte_offset", base + startByte);
  page.own("total_lines", total);
  page.own("complete", end == total);
  page.own("next_offset", end == total ? Json(nullptr) : Json(end));
  return page;
}

std::optional<Json>
Engine::namedViewPage(std::uint64_t address, const std::string &representation,
                      std::size_t offset, std::size_t limit,
                      std::size_t wholeDocumentLimit, const Json &options,
                      EncodedPayload *encoded, const std::string *ifNoneMatch,
                      bool pageDelta, const Json *request) {
  // The document whose page the client names for what changed of it: a patch
  // may be written into it (namedView).
  const auto named = pageDelta && ifNoneMatch && !ifNoneMatch->empty()
                         ? pageName(*ifNoneMatch)
                         : std::nullopt;
  struct Client {
    std::optional<std::uint64_t> &document;
    ~Client() { document.reset(); }
  } client{clientDocument_};
  if (named)
    clientDocument_ = (*named)[0];
  const auto document = namedView(address, representation, options);
  clientDocument_.reset();
  if (!document)
    return std::nullopt;
  const auto &namedView_ = document->value;
  const auto &namedViewLines_ = document->lines;
  const auto &text = namedView_["text"].get_ref<const std::string &>();
  const std::size_t textSize =
      document->storage ? document->storedText.size : text.size();
  const std::size_t total = textSize == 0 ? 0 : namedViewLines_.size();
  const auto start = std::min(offset, total);
  if (!offset && total <= wholeDocumentLimit &&
      textSize <= ::neverd::limits::worker::kEngineMaxCodePageBytes)
    limit = total;
  auto end = start + std::min(limit, total - start);
  const auto byteAt = [&](std::size_t line) {
    return line < namedViewLines_.size() ? namedViewLines_[line] : textSize;
  };
  while (end > start && byteAt(end) - byteAt(start) >
                            ::neverd::limits::worker::kEngineMaxCodePageBytes)
    --end;
  if (end == start && start < total)
    throw Error("budget_exceeded", "A code line exceeds the page byte budget");
  // The same lines of the same document read the same: the client keeps them.
  const auto etag = instanceTag_ + "-" + std::to_string(document->id) + "-" +
                    std::to_string(start) + "-" + std::to_string(end);
  // A kept-only read a client makes again names this page and asks for what
  // changed of it.
  served_.reset();
  if (request && ifNoneMatch && request->value("kept_only", false)) {
    Json next = *request;
    next["if_none_match"] = etag;
    next["page_delta"] = true;
    served_ = ServedPage{document, std::move(next)};
  }
  if (ifNoneMatch && *ifNoneMatch == etag)
    return Json{{"unchanged", true},
                {"etag", etag},
                {"project_id", projectId_},
                {"revision", revision()}};
  // The same lines of the document a patch made this one of read what the
  // patch wrote (changedPage); any other page the client keeps, of a
  // document this worker still has, reads what changed from it, both pages
  // read in place from their documents.
  const bool said = named && document->change &&
                    (*named)[0] == document->change->from &&
                    (*named)[1] == start && (*named)[2] == end &&
                    !namedView_.contains("recovery_report");
  std::optional<PageSource> kept;
  if (!said && pageDelta && ifNoneMatch && !ifNoneMatch->empty() &&
      !namedView_.contains("recovery_report"))
    kept = keptClientPage(*ifNoneMatch);
  if (encoded)
    for (auto it = document->pages.begin(); it != document->pages.end(); ++it)
      if (it->start == start && it->end == end) {
        *encoded = it->value;
        document->pages.splice(document->pages.begin(), document->pages, it);
        return Json(nullptr);
      }
  const auto lines = namedViewLines(*document, start, end, offset == 0);
  std::optional<Json> whole;
  std::optional<Json> delta;
  if (said) {
    delta = changedPage(lines, document->value, document->lines,
                        *document->change, start, end);
    if (delta) {
      ++changesSaid_;
      if (checkViewChanges_) {
        // The document it was made of is still here: its page with the
        // patch's account applied is this page, or the account is wrong.
        const auto base = keptClientPage(*ifNoneMatch);
        if (base) {
          const auto applied = applyPageDelta(base->json(), *delta);
          if (!applied || *applied != lines.json())
            throw Error("engine_error",
                        "What a patch says it wrote does not make the page");
        }
      }
    } else {
      kept = keptClientPage(*ifNoneMatch);
    }
  }
  if (!delta && kept)
    delta = neverd::worker::pageDelta(*kept, lines);
  if (delta) {
    const auto bytes = delta->dump().size();
    if (bytes > ::neverd::limits::worker::kEngineSmallPageDeltaBytes)
      whole = lines.json();
    if (!whole || bytes * 2 <= whole->dump().size())
      return Json{{"delta", std::move(*delta)},
                  {"base", *ifNoneMatch},
                  {"etag", etag},
                  {"project_id", projectId_},
                  {"revision", revision()}};
  }
  Json page = whole ? std::move(*whole) : lines.json();
  page["project_id"] = projectId_;
  page["revision"] = revision();
  if (ifNoneMatch)
    page["etag"] = etag;
  // One encode on the path that already fits. A page rejected by the frame
  // keeps its text: first without the unpainted metadata, then with one
  // address on each row.
  auto encodedPage = std::make_shared<EncodedJson>(page);
  if (!codePageFitsFrame(*encodedPage)) {
    dropUnpaintedCodeMetadata(page);
    encodedPage = std::make_shared<EncodedJson>(page);
  }
  if (!codePageFitsFrame(*encodedPage)) {
    keepFirstRowAddress(page);
    encodedPage = std::make_shared<EncodedJson>(page);
  }
  if (encoded) {
    // A page owns only already-serialized payload data. The response envelope
    // still supplies the current request id, project and cancellation state.
    *encoded = std::move(encodedPage);
    const auto bytes = (*encoded)->storageBytes() +
                       sizeof(NamedView::EncodedPage) + 6 * sizeof(void *);
    if (codePageFitsFrame(**encoded) && !namedViews_.empty() &&
        namedViews_.front() == document &&
        bytes <= ::neverd::limits::worker::kEngineMaxEncodedBytes &&
        bytes <= cacheLimits_.namedViewBytes - namedViewBytes_) {
      if (encodedPageBytes_ >
              ::neverd::limits::worker::kEngineMaxEncodedBytes - bytes ||
          encodedPageBytes_ >
              cacheLimits_.namedViewBytes - namedViewBytes_ - bytes)
        forgetEncodedPages();
      if (document->pages.size() >=
          ::neverd::limits::worker::kEngineMaxEncodedPages) {
        const auto removed = document->pages.back().bytes;
        document->pages.pop_back();
        document->pageBytes -= removed;
        encodedPageBytes_ -= removed;
      }
      document->pages.push_front({start, end, *encoded, bytes});
      document->pageBytes += bytes;
      encodedPageBytes_ += bytes;
    }
    return Json(nullptr);
  }
  return page;
}

void Engine::analyze() {
  if (analyzed_)
    return;
  // A restricted single-function pipeline must not stand in for the image.
  neverd_session_restrict_function(session_, 0);
  preparedFunction_.reset();
  if (!neverd_session_analyze(session_))
    throw Error("analysis_failed", error());
  analyzed_ = true;
  invalidate();
  if (listing_)
    listing_->loadSwitches();
  ++revision_;
}
void Engine::prepareFunction(std::uint64_t address,
                             std::string_view representation) {
  // FAST owns its function facts. Preparing the full pipeline here would
  // make even an independently rendered leaf wait for unrelated analysis.
  if (representation == "fast")
    return;
  // Kept renders do not answer this request.  A graph reads the function's
  // LowIR, which no summary changes.
  if (summariesDeferred_ && representation != "cfg" &&
      representation != "call_sites" && renderFailedAddress_ != address) {
    summariesDeferred_ = false;
    restartSummaries();
  }
  if (analyzed_ || preparedFunction_ == address)
    return;
  // VM images analyze the whole program as one unit.
  const auto arch = folded(ownedString(neverd_session_arch_name(session_)));
  if (arch == "evm" || arch == "sbf") {
    analyze();
    return;
  }
  // A failed switch may have already discarded the preceding pipeline.
  // Never leave its old address marked prepared after the call fails.
  preparedFunction_.reset();
  textKey_.clear();
  const auto prepareStart = std::chrono::steady_clock::now();
  // Preparation shares the decompiler's entry/handler checks but emits no
  // discarded PlainC text before the requested source, IR or CFG view.
  using PrepareFunction = int (*)(neverd_session_t, neverd_va_t);
  static const auto prepare =
      engineSymbol<PrepareFunction>("neverd_prepare_function");
  using PrepareView = int (*)(neverd_session_t, neverd_va_t, const char *);
  static const auto prepareView =
      engineSymbol<PrepareView>("neverd_prepare_function_view");
  if (prepare || prepareView) {
    const std::string view =
        representation.empty() ? "source" : std::string(representation);
    bool ready = prepareView ? prepareView(session_, address, view.c_str())
                             : prepare(session_, address);
    // An engine that predates the graph's own view prepares the analysis
    // the IR views share.
    if (!ready && prepareView && view == "cfg" &&
        error() == "invalid function view")
      ready = prepareView(session_, address, "low");
    if (!ready) {
      const auto message = error();
      throw Error("analysis_failed",
                  message.empty() ? "Function analysis failed" : message);
    }
  } else {
    // Older engines expose preparation through their decompiler alone.
    // Preserve its behavior: an unavailable source need not mean missing IR.
    (void)ownedString(neverd_decompile(session_, address));
  }
  preparedFunction_ = address;
  if (!renderingAhead_) {
    requestPrepared_ = address;
    requestPrepareTime_ = std::chrono::steady_clock::now() - prepareStart;
  }
}
Listing &Engine::newListing() {
  listing_ = std::make_unique<Listing>(session_);
  listing_->setSteppedDiscovery(steppedDiscovery_);
  listing_->setStringOptions(stringOptions_);
  listing_->setPdbDisplayNames(pdbDisplayNames_);
  const bool frames =
      std::any_of(codeEdits_.begin(), codeEdits_.end(),
                  [](const Json &row) { return row.contains("stack_frame"); });
  listing_->setStackFrames(codeEdits_, frames ? inputHash() : std::string());
  listing_->setKeptFacts(
      [this](const std::string &key) { return keptListingFacts(key); },
      [this](const std::string &key, std::string bytes) {
        keepListingFact(key, std::move(bytes));
      });
  if (browseCacheEnabled_ && !projectFolder().empty())
    listing_->configureCache(
        utf8Path(projectFolder()), [this] { return browseCacheIdentity(); },
        !readOnly_, atomicWrite);
  if (analyzed_)
    listing_->loadSwitches();
  return *listing_;
}

void Engine::resetDebugAnalysis() {
  analyzed_ = false;
  preparedFunction_.reset();
  // The owner must have an idle discovery job before it replies. A large
  // workbench waits for that job before issuing its first listing read.
  // Replicas and manual sessions keep their lazy listing.
  if (backgroundAnalysis_)
    newListing();
  else
    listing_.reset();
}

Listing &Engine::listing() {
  requireLoaded();
  if (!listing_)
    newListing();
  return *listing_;
}

void Engine::discoverFunctions() { listing().discoverFunctions(); }

const char *Engine::functionInventory() const {
  return listing_ ? listing_->functionInventory() : "initial";
}

bool Engine::hasIdleWork() const {
  if ((summaryWorkPending() || prefillPending() || renderAheadPending() ||
       localTypeNamesPending_) &&
      neverd_session_is_loaded(session_))
    return true;
  if (!listing_ || !neverd_session_is_loaded(session_))
    return false;
  return listing_->cachePending() ||
         (backgroundAnalysis_ &&
          (listing_->hasIdleWork() || warmState_ == WarmState::Pending ||
           warmState_ == WarmState::Running));
}
bool Engine::idleStep(std::function<bool()> requestWaiting) {
  writeStoreKeeps();
  // What background work changes no answer read before it holds for.
  forgetPreparedViews();
  if (!hasIdleWork())
    return false;
  if (listing_ && listing_->cachePending()) {
    listing_->flushCacheOne();
    return true;
  }
  // Once after a request or another step, either of which may have read the
  // local types or changed them, or the image's symbols; it costs nothing
  // while the names hold or the session has not read its types.
  if (localTypeNamesPending_) {
    localTypeNamesPending_ = false;
    prepareLocalTypeNames();
    prepareNames();
    return true;
  }
  localTypeNamesPending_ = true;
  // The listing and its reference index come first; preparing functions
  // only shortens later decompiles.
  if (listing_ && backgroundAnalysis_) {
    if (listing_->hasIdleWork())
      return listing_->idleStep(std::move(requestWaiting));
    if (warmState_ == WarmState::Pending || warmState_ == WarmState::Running) {
      warmStep();
      return true;
    }
  }
  if (openingListingPreparation_) {
    // A stepped SDK job would briefly own another copy of the large image.
    // Let requests interrupt discovery instead and build the aliases only
    // after the catalog stops changing.
    static const auto discover =
        engineSymbol<decltype(&neverd_session_discover_functions_cancellable)>(
            "neverd_session_discover_functions_cancellable");
    if (!summaryDiscovered_ && discover) {
      const int status =
          discover(session_, cancellationRequested, &requestWaiting);
      if (status == -2)
        return false;
      summaryDiscovered_ = true;
      return true;
    }
    openingListingPreparation_ = false;
    (void)listing().functionAliases();
    return true;
  }
  return summaryStep();
}
void Engine::prepareLocalTypeNames() {
  using Prepare = int (*)(neverd_session_t);
  static const auto prepare =
      engineSymbol<Prepare>("neverd_local_types_prepare");
  if (prepare && neverd_session_is_loaded(session_) && prepare(session_))
    ++localTypeNamesPrepared_;
}
void Engine::prepareNames() {
  using Prepare = int (*)(neverd_session_t);
  static const auto prepare = engineSymbol<Prepare>("neverd_names_prepare");
  if (prepare && neverd_session_is_loaded(session_) && prepare(session_))
    ++namesPrepared_;
}
bool Engine::summaryWorkPending() const {
  return summaryState_ == SummaryState::Pending ||
         summaryState_ == SummaryState::Preparing ||
         summaryState_ == SummaryState::Solving;
}
bool Engine::rendersSayTheirReads() const {
  static const bool says =
      engineSymbol<SessionJsonFunction>("neverd_user_reads") &&
      engineSymbol<SessionJsonFunction>(
          "neverd_user_facts_analysis_reads_json");
  return says;
}

Json Engine::userFactsAnalysisReads() const {
  static const auto reads = engineSymbol<SessionJsonFunction>(
      "neverd_user_facts_analysis_reads_json");
  return backendJson(reads(session_), true);
}

std::string Engine::renderReads() {
  const auto reads = userReads();
  return reads.empty() ? std::string() : compressPage(reads);
}

std::string Engine::userReads() {
  static const auto reads =
      engineSymbol<SessionJsonFunction>("neverd_user_reads");
  return reads ? ownedString(reads(session_)) : std::string();
}

Json Engine::userReadsRenamed(const std::string &reads) {
  using Renamed = const char *(*)(neverd_session_t, const char *);
  static const auto renamed =
      engineSymbol<Renamed>("neverd_user_reads_renamed_json");
  if (!renamed || reads.empty())
    return nullptr;
  const char *text = renamed(session_, reads.c_str());
  return text ? backendJson(text) : Json();
}

bool Engine::renderReadsHold(const std::string &compact) {
  using Hold = int (*)(neverd_session_t, const char *);
  static const auto hold = engineSymbol<Hold>("neverd_user_reads_hold");
  if (compact.empty() || !hold)
    return true;
  const auto reads = decompressPage(compact);
  return reads && hold(session_, reads->c_str()) != 0;
}

Json Engine::renderReadsRenamed(const std::string &compact) {
  const auto reads = decompressPage(compact);
  return reads ? userReadsRenamed(*reads) : Json();
}

void Engine::restartSummaries() {
  // The engine may have dropped them with the analysis a change drops; a
  // run of the job finds kept ones at once.  What renders read moves only
  // where it held them: a job still under way had given them nothing.
  if (summaryState_ == SummaryState::Ready)
    ++summariesEpoch_;
  summaryState_ = summaryJob_ ? SummaryState::Pending : SummaryState::Off;
  summaryCursor_ = 0;
  slowWarmPage_.reset();
  slowWarmDuration_ = {};
  summaryDiscovered_ = false;
  summaryError_.clear();
  prefillState_ = PrefillState::Off;
  prefillCursor_ = 0;
  prefillPrepared_ = 0;
}
bool Engine::prefillPending() const {
  return summaryState_ == SummaryState::Ready &&
         prefillState_ == PrefillState::Pending;
}
void Engine::prefillStep() {
  using PrefillFunction = const char *(*)(neverd_session_t, int, int);
  static const auto prefill =
      engineSymbol<PrefillFunction>("neverd_prefill_callees_json");
  if (!prefill) {
    prefillState_ = PrefillState::Unavailable;
    return;
  }
  // A step reads one batch of callees together, as a decompile's read-ahead
  // does, and stays as short as one.
  constexpr int PrefillStepCallees = 32;
  const char *raw =
      prefill(session_, static_cast<int>(prefillCursor_), PrefillStepCallees);
  if (!raw) {
    prefillState_ = PrefillState::Unavailable;
    return;
  }
  const auto page = backendJson(raw);
  if (!page.value("available", false)) {
    prefillState_ = PrefillState::Unavailable;
    return;
  }
  prefillPrepared_ += page.value("prepared", std::uint64_t{0});
  const auto next = page.value("next", Json());
  if (next.is_number_unsigned() || next.is_number_integer())
    prefillCursor_ = next.get<std::uint64_t>();
  else
    prefillState_ = PrefillState::Done;
}
bool Engine::summaryStep() {
  // A request that comes during a step waits for it: a step runs once the
  // reader has paused, and the solve, the longest, once they have for longer.
  namespace limits = ::neverd::limits::worker;
  const auto idle = std::chrono::steady_clock::now() - lastRequest_;
  if (idle <
      std::chrono::milliseconds(summaryState_ == SummaryState::Solving
                                    ? limits::kSummarySolveHoldOffMilliseconds
                                    : limits::kSummaryStepHoldOffMilliseconds))
    return false;
  if (prefillPending()) {
    try {
      prefillStep();
    } catch (const std::exception &) {
      // Reading ahead only shortens later decompiles; they read the rest.
      prefillState_ = PrefillState::Unavailable;
    }
    return true;
  }
  if (renderAheadPending())
    return renderAheadStep();
  if (!summaryWorkPending())
    return true;
  // A step that fails ends the job with its error rather than retrying it
  // at every idle moment.
  try {
    return summaryJobStep();
  } catch (const std::exception &failure) {
    summaryState_ = SummaryState::Unavailable;
    summaryError_ = failure.what();
  }
  return true;
}
bool Engine::summaryJobStep() {
  using WarmFunction = const char *(*)(neverd_session_t, neverd_va_t, int);
  static const auto warm =
      engineSymbol<WarmFunction>("neverd_warm_functions_json");
  if (!warm) {
    summaryState_ = SummaryState::Unavailable;
    return true;
  }
  if (summaryState_ == SummaryState::Solving) {
    prepareCallSummaries();
    return true;
  }
  // Summaries describe the functions the session lists. Discovery adds the
  // functions the detector finds, which retires summaries solved before:
  // the listing discovers them in the background, and the first address no
  // listed function starts at (functionIndex) does at once, as a replica's
  // decompile of a function the owner discovered does. Discover them first,
  // a step at a time, so the solve is of the inventory the replica keeps;
  // discovery is idempotent, and those later find nothing new.
  if (!summaryDiscovered_) {
    using DiscoverFunction = int (*)(neverd_session_t);
    static const auto step = engineSymbol<DiscoverFunction>(
        "neverd_session_discover_functions_step");
    static const auto discover =
        engineSymbol<DiscoverFunction>("neverd_session_discover_functions");
    const int status = step       ? step(session_)
                       : discover ? discover(session_)
                                  : 1;
    // Pending: the next idle step polls again. A failure leaves the
    // listing's discovery to report it; the summaries are still solved.
    if (status == 0)
      return false;
    summaryDiscovered_ = true;
  }
  if (summariesDeferred_) {
    summaryState_ = SummaryState::Deferred;
    return true;
  }
  // The solve reads each function's facts, which a page at a time keeps
  // each step as short as warming's.
  summaryState_ = SummaryState::Preparing;
  const auto start = std::chrono::steady_clock::now();
  const char *raw =
      warm(session_, summaryCursor_,
           ::neverd::limits::worker::kSummaryPreparationFunctions);
  const auto elapsed = std::chrono::steady_clock::now() - start;
  if (!raw) {
    summaryState_ = SummaryState::Unavailable;
    summaryError_ = error();
    return true;
  }
  const auto page = backendJson(raw);
  // The engine says at the first page whether it solves this image's
  // summaries; preparing the rest would serve nothing.
  if (!page.value("available", false) || !page.value("call_summaries", false)) {
    summaryState_ = SummaryState::Unavailable;
    return true;
  }
  if (elapsed > slowWarmDuration_ &&
      elapsed >= std::chrono::milliseconds(
                     ::neverd::limits::worker::kSlowWarmPageMilliseconds)) {
    slowWarmDuration_ = elapsed;
    slowWarmPage_ = summaryCursor_;
  }
  const auto next = page.value("next_entry", Json());
  if (next.is_string())
    summaryCursor_ = parseAddress(next.get<std::string>());
  else
    summaryState_ = SummaryState::Solving;
  return true;
}

Json Engine::prepareCallSummaries() {
  using PrepareFunction = const char *(*)(neverd_session_t);
  static const auto prepare =
      engineSymbol<PrepareFunction>("neverd_prepare_call_summaries_json");
  if (!prepare)
    throw Error("unsupported", "This engine cannot prepare call summaries");
  auto result = backendJson(prepare(session_), true);
  if (result.value("ready", false)) {
    summaryState_ = SummaryState::Ready;
    ++summariesEpoch_;
    forgetDecompiledViews();
    // The replica's own job reads ahead the callees its decompiles read; an
    // explicit request only solves.
    if (summaryJob_ && prefillState_ == PrefillState::Off)
      prefillState_ = PrefillState::Pending;
  } else {
    summaryState_ = SummaryState::Unavailable;
  }
  return result;
}
void Engine::forgetDecompiledViews() {
  // The image's settled call-body facts can refine the observations' entry
  // register proposals too; a catalogue belongs to the same analysis facts.
  computedStrings_.reset();
  forgetNamedViews();
  graphs_.clear();
  textKey_.clear();
  textCache_.clear();
  textLines_.clear();
}
Json Engine::summaryJson() const {
  static constexpr const char *Names[] = {"off",     "pending", "preparing",
                                          "solving", "ready",   "unavailable",
                                          "deferred"};
  Json state = {{"state", Names[static_cast<int>(summaryState_)]}};
  if (!summaryError_.empty())
    state["error"] = summaryError_;
  if (prefillState_ != PrefillState::Off) {
    static constexpr const char *Prefill[] = {"off", "pending", "done",
                                              "unavailable"};
    state["prefill"] = {{"state", Prefill[static_cast<int>(prefillState_)]},
                        {"prepared", prefillPrepared_}};
  }
  return state;
}
void Engine::restartWarming() {
  warmState_ = warmFunctions_ ? WarmState::Pending : WarmState::Off;
  warmCursor_ = 0;
  warmPrepared_ = 0;
  warmFull_ = false;
  warmError_.clear();
}
void Engine::warmStep() {
  using WarmFunction = const char *(*)(neverd_session_t, neverd_va_t, int);
  static const auto warm =
      engineSymbol<WarmFunction>("neverd_warm_functions_json");
  if (!warm) {
    warmState_ = WarmState::Unavailable;
    return;
  }
  warmState_ = WarmState::Running;
  // A step holds the session until its builds finish, so it takes only as
  // many functions as the engine builds at once.
  constexpr int WarmStepFunctions = 4;
  const char *raw = warm(session_, warmCursor_, WarmStepFunctions);
  if (!raw) {
    warmState_ = WarmState::Unavailable;
    warmError_ = error();
    return;
  }
  const auto page = backendJson(raw);
  if (!page.value("available", false)) {
    warmState_ = WarmState::Unavailable;
    return;
  }
  warmPrepared_ += page.value("prepared", std::size_t{0});
  warmFull_ = warmFull_ || page.value("full", false);
  const auto next = page.value("next_entry", Json());
  if (next.is_string())
    warmCursor_ = parseAddress(next.get<std::string>());
  else
    warmState_ = warmFull_ ? WarmState::Full : WarmState::Complete;
}
Json Engine::warmJson() const {
  static constexpr const char *Names[] = {"off",      "pending", "running",
                                          "complete", "full",    "unavailable"};
  Json state = {{"state", Names[static_cast<int>(warmState_)]},
                {"prepared", warmPrepared_}};
  if (!warmError_.empty())
    state["error"] = warmError_;
  return state;
}
Json Engine::backgroundState() const {
  if (!listing_)
    return summaryState_ == SummaryState::Off
               ? Json(nullptr)
               : Json{{"call_summaries", summaryJson()}};
  auto state = listing_->indexState();
  state["warm"] = warmJson();
  if (summaryState_ != SummaryState::Off)
    state["call_summaries"] = summaryJson();
  if (renderAheadState_ != RenderAheadState::Off || renderStore_ || factsStore_)
    state["render_ahead"] = renderAheadJson();
  return state;
}
Json Engine::backendJson(const char *owned, bool checkError) const {
  return parsedBackendText(backendText(owned, checkError));
}
std::string Engine::backendText(const char *owned, bool checkError) const {
  auto text = ownedString(owned);
  if (checkError) {
    auto diagnostic = error();
    if (!diagnostic.empty())
      throw Error(diagnostic.find("budget") != std::string::npos
                      ? "budget_exceeded"
                      : "engine_error",
                  diagnostic);
  }
  if (text.empty())
    throw Error("engine_error",
                error().empty() ? "Engine returned no result" : error());
  return text;
}
Json Engine::parsedBackendText(const std::string &text) const {
  try {
    auto value = transport::parseBackendJson(text);
    canonicalizeAddresses(value);
    return value;
  } catch (const Json::exception &) {
    throw Error("engine_error", "Engine returned malformed JSON");
  }
}
std::string Engine::checkedInputPath(const char *changed) const {
  const auto input = ownedString(neverd_session_file_path(session_));
  const auto path = utf8Path(input);
  if (fs::file_size(path) != loadedSize_ ||
      fs::last_write_time(path) != loadedTime_)
    throw Error("input_changed", changed);
  return input;
}
ProjectHistory &Engine::history() {
  const auto input = checkedInputPath(
      "Input changed while the Session was open; reopen it before editing");
  if (!history_) {
    const auto arch = folded(ownedString(neverd_session_arch_name(session_)));
    if (arch == "evm" || arch == "sbf")
      analyze();
    // Hashing lives behind the C ABI; the worker gains no LLVM linkage.  The
    // loader's own hash costs nothing, where an older engine's dashboard
    // hashes the whole input again.
    static const auto inputHash =
        engineSymbol<SessionJsonFunction>("neverd_session_input_sha256");
    const auto hash = inputHash ? ownedString(inputHash(session_))
                                : backendJson(neverd_dashboard_json(session_))
                                      .value("hashes", Json::object())
                                      .value("sha256", std::string());
    history_ = std::make_unique<ProjectHistory>(
        utf8Path(input), hash, version(), readOnly_, atomicWrite);
    // What the record says, the input's name, size and hash, holds while the
    // session keeps the input: once recorded, a later commit records it again.
    history_->onCommit([this, recorded = false]() mutable {
      if (!recorded)
        recorded = recordProject();
    });
    if (history_->recovered()) {
      if (!reloadUserState())
        throw Error("recovery_required",
                    "Recovered files could not be reloaded into the Session");
      dirty_ = false;
      invalidate();
      ++revision_;
    }
    history_->verifyLoadedState(loadedHistoryState(*history_));
  }
  return *history_;
}
std::string Engine::reviewRevision() {
  if (dirty_)
    throw Error("unsaved_changes", "Review requires clean annotations");
  auto &store = history();
  store.finishWrites();
  using Hash = const char *(*)(const unsigned char *, size_t);
  static const auto digest = engineSymbol<Hash>("neverd_sha256_hex");
  if (!digest)
    throw Error("unsupported", "This engine cannot identify saved history");
  const auto text = store.reviewDocument();
  return ownedString(digest(
      reinterpret_cast<const unsigned char *>(text.data()), text.size()));
}

Json Engine::metadata() const {
  requireLoaded();
  const auto arch = ownedString(neverd_session_arch_name(session_));
  const bool deferred =
      !analyzed_ && (folded(arch) == "evm" || folded(arch) == "sbf");
  // The language whose runtime built the image, as the engine read it.
  const auto headers = headersFunction()
                           ? backendJson(headersFunction()(session_))
                           : Json::object();
  using DiagnosticsFunction = const char *(*)(neverd_session_t);
  static const auto diagnosticsFunction =
      engineSymbol<DiagnosticsFunction>("neverd_session_load_diagnostics_json");
  Json diagnostics = Json::array();
  if (diagnosticsFunction) {
    const auto text = ownedString(diagnosticsFunction(session_));
    const auto parsed = Json::parse(text, nullptr, false);
    if (parsed.is_array())
      diagnostics = parsed;
  }
  const auto debug = headers.value("debug_info", Json::object());
  const auto symbol =
      headers.value("dynamic", Json::object()).value("pdb_symbol", Json());
  const bool mayDownload = debug.value("enabled", false) &&
                           debug.value("kind", "none") != "pdb" &&
                           pdbInput_.is_null() && loadsPdbFiles();
  const auto format = ownedString(neverd_session_format_name(session_));
  std::string formatDisplay;
  if (format == "PE" &&
      headers.value("target_profile", Json::object()).value("system", "") ==
          "uefi") {
    formatDisplay = loadedEfiDisplay_;
    if (formatDisplay.empty())
      formatDisplay = "UEFI (" + std::string(peDisplayProcessor(arch)) + ")";
  }
  auto reports = headers.value("processor_reports", Json::object());
  return {{"path", ownedString(neverd_session_file_path(session_))},
          {"architecture", arch},
          {"format", format},
          {"format_display", std::move(formatDisplay)},
          {"processor_plugin", headers.value("processor_plugin", "")},
          {"processor_reports", std::move(reports)},
          {"bitness", neverd_session_bitness(session_)},
          {"file_size", std::to_string(neverd_session_file_size(session_))},
          // The input's identity, which links name it by.
          {"sha256", inputHash()},
          // The project folder beside the input, and which build its files
          // describe: a project made for another build may not match.
          {"project", projectJson()},
          {"base_address", hexAddress(neverd_session_base_addr(session_))},
          {"entry_address", hexAddress(neverd_session_entry_addr(session_))},
          {"loader_diagnostics", std::move(diagnostics)},
          {"pdb", pdbInput_},
          {"pdb_download", mayDownload ? symbol : Json()},
          {"dwarf", dwarfInput_},
          {"map", mapInput_},
          {"symbols", symbolsInput_},
          // What the load read: {"enabled","kind","path","files"}, kind
          // "dwarf", "pdb", "map" or "none", and every file read, the PDB or
          // DWARF before a MAP.
          {"debug_info", debug},
          {"function_count",
           deferred ? Json(nullptr) : Json(neverd_func_count(session_))},
          {"segment_count", neverd_session_segment_count(session_)},
          {"section_count", neverd_session_section_count(session_)},
          {"import_count", neverd_session_import_count(session_)},
          {"export_count", neverd_session_export_count(session_)},
          {"symbol_count", neverd_session_symbol_count(session_)},
          {"language", headers.value("language", Json::object())},
          {"analyzed", analyzed_},
          {"analysis_sections_supported",
           engineSymbol<AddAnalysisSection>("neverd_analysis_section_add") !=
               nullptr},
          {"analysis_state", analyzed_ ? "complete" : "not_analyzed"},
          {"read_only", readOnly_},
          {"browse_cache", listing_ ? listing_->cacheStats() : Json()},
          {"listing_facts", listingFactsJson()},
          {"listing_name_builds", listing_ ? listing_->nameBuilds() : 0},
          {"named_view_comment_patches", commentPatches_},
          {"prepared_views_made", preparedMade_},
          {"prepared_views_given", preparedGiven_},
          {"following_reads", followingReads_},
          {"listing_pages_unchanged", listingPagesUnchanged_},
          {"listing_page_deltas", listingPageDeltas_},
          {"named_view_name_patches", namePatches_},
          {"named_view_data_name_patches", dataNamePatches_},
          {"named_view_changes_said", changesSaid_},
          {"named_view_documents_taken", documentsTaken_},
          {"store_keeps_settled", storeKeepsSettled_},
          {"named_view_renders", namedViewRenders_},
          {"declared_render_hits", declaredRenderHits_},
          {"view_store_name_reads", viewStoreNameReads_},
          {"local_type_names_prepared", localTypeNamesPrepared_},
          {"names_prepared", namesPrepared_},
          {"dirty", dirty_},
          // How the file was read: for a binary file, its processor,
          // placement and platform, and whether detection chose the platform.
          {"load_options", loadOptions()
                               ? backendJson(loadOptions().json(session_))
                               : Json::object()}};
}

std::string Engine::inputHash() const {
  static const auto hash =
      engineSymbol<SessionJsonFunction>("neverd_session_input_sha256");
  return hash ? ownedString(hash(session_))
              : backendJson(neverd_dashboard_json(session_))
                    .value("hashes", Json::object())
                    .value("sha256", std::string());
}

Json Engine::userState() const {
  return {{"annotations", backendJson(neverd_annotations_json(session_))},
          {"renames", backendJson(neverd_renames_json(session_))},
          {"functions", functionEditRows()},
          {"items", dataItemRows()},
          {"patches", bytePatchRows()},
          {"operands", operandFormatRows()},
          {"code_edits", codeEdits_}};
}

Json Engine::loadedHistoryState(const ProjectHistory &store) const {
  auto state = userState();
  state["types"] = declaresLocalTypes() ? typeDeclarationRows()
                                        : store.committedTable("types");
  return state;
}

void Engine::reloadCodeEdits() {
  codeEdits_ = readCodeEdits(ownedString(neverd_session_file_path(session_)));
}

void Engine::persistTableEdit(ProjectHistory &store, const std::string &table,
                              Json rows) {
  if (writeBehind_)
    store.persistTableLater(table, std::move(rows));
  else
    store.persistTable(table, std::move(rows));
}

bool Engine::recordProject() {
  // The engine records which build of the input the project's files describe;
  // an older engine keeps no record, and a record that fails fails no edit.
  static const auto record =
      engineSymbol<SessionLoadFunction>("neverd_project_record");
  return !record || record(session_) == 0;
}

const std::string &Engine::projectFolder() const {
  // A session that has none yet, as before it loads, is asked again.
  if (!projectFolder_ || projectFolder_->empty()) {
    const auto project = projectJson();
    const auto folder =
        project.is_object() ? project.find("folder") : project.end();
    projectFolder_ = folder != project.end() && folder->is_string()
                         ? folder->get<std::string>()
                         : std::string();
  }
  return *projectFolder_;
}

Json Engine::projectJson() const {
  static const auto project =
      engineSymbol<SessionJsonFunction>("neverd_project_json");
  if (!project)
    return nullptr;
  const auto text = ownedString(project(session_));
  if (text.empty())
    return nullptr;
  try {
    return Json::parse(text);
  } catch (const Json::exception &) {
    return nullptr;
  }
}

bool Engine::localTypesChanged() {
  if (!declaresLocalTypes())
    return false;
  static const auto rows =
      engineSymbol<SessionJsonFunction>("neverd_type_declarations_json");
  const fs::path path = project_files::path(
      utf8Path(ownedString(neverd_session_file_path(session_))),
      project_files::File::Types);
  Json onDisk = Json::array();
  if (fs::exists(path)) {
    if (fs::file_size(path) >
        ::neverd::limits::worker::kEngineMaxDeclarationBytes)
      throw Error("resource_limit", "Local types sidecar exceeds 4 MiB");
    std::ifstream input(path, std::ios::binary);
    if (!input)
      throw Error("load_failed", "Cannot read the local types sidecar");
    const std::string text((std::istreambuf_iterator<char>(input)), {});
    try {
      onDisk =
          parseJson(text, ::neverd::limits::worker::kEngineMaxDeclarationBytes);
    } catch (const Error &) {
      // A file that does not parse differs; loading it reports why.
      return true;
    }
  }
  return onDisk != backendJson(rows(session_));
}

fs::path Engine::typeLibrariesPath() const {
  return project_files::path(
      utf8Path(ownedString(neverd_session_file_path(session_))),
      project_files::File::TypeLibraries);
}

std::optional<Json> Engine::typeLibrariesOnDisk() {
  const fs::path path = typeLibrariesPath();
  Json onDisk = {{"added", Json::array()}, {"removed", Json::array()}};
  if (!fs::exists(path))
    return onDisk;
  if (fs::file_size(path) >
      ::neverd::limits::worker::kEngineMaxDeclarationBytes)
    throw Error("resource_limit", "The type libraries file exceeds 4 MiB");
  std::ifstream input(path, std::ios::binary);
  if (!input)
    throw Error("load_failed", "Cannot read the type libraries file");
  const std::string text((std::istreambuf_iterator<char>(input)), {});
  try {
    const Json read =
        parseJson(text, ::neverd::limits::worker::kEngineMaxDeclarationBytes);
    if (!read.is_object())
      return std::nullopt;
    for (const char *key : {"added", "removed"})
      if (read.contains(key))
        onDisk[key] = read.at(key);
  } catch (const Error &) {
    return std::nullopt;
  }
  return onDisk;
}

bool Engine::typeLibrariesChanged() {
  if (!choosesTypeLibraries())
    return false;
  // A file that does not parse differs; loading it reports why.
  const std::optional<Json> onDisk = typeLibrariesOnDisk();
  return !onDisk || *onDisk != typeLibraryChoice_;
}

Json Engine::readCodeEdits(const std::string &binary) {
  const auto path =
      project_files::path(utf8Path(binary), project_files::File::Code);
  if (!fs::exists(path))
    return Json::array();
  if (fs::file_size(path) >
      ::neverd::limits::worker::kEngineReadCodeEditsFsFileSizePathLimit)
    throw Error("resource_limit", "Code edit sidecar exceeds 16 MiB");
  std::ifstream input(path, std::ios::binary);
  if (!input)
    throw Error("load_failed", "Cannot read code edit sidecar");
  const std::string text((std::istreambuf_iterator<char>(input)), {});
  auto rows = parseJson(text, 16 * 1024 * 1024);
  if (!rows.is_array() ||
      rows.size() > ::neverd::limits::worker::kEngineReadCodeEditsRowsSizeLimit)
    throw Error("invalid_request", "Invalid code edit table");
  for (const auto &row : rows)
    CodeEdits::validateRow(row);
  std::set<std::uint64_t> addresses;
  for (const auto &row : rows)
    if (!addresses.insert(parseAddress(row.at("addr").get<std::string>()))
             .second)
      throw Error("invalid_request", "Duplicate function in code edit table");
  return rows;
}

Json Engine::codeEditRow(std::uint64_t address) const {
  for (const auto &row : codeEdits_)
    if (parseAddress(row.at("addr").get<std::string>()) == address)
      return row;
  return nullptr;
}

Json Engine::analysisSnapshot() { return analysisSnapshot(userState()); }

Json Engine::analysisSnapshot(Json state, const Json *declared) {
  requireLoaded();
  // A declined PDB names no file to have changed.
  if (pdbInput_.contains("path") &&
      signatureStamp(utf8Path(pdbInput_.at("path").get<std::string>())) !=
          pdbInput_.at("stamp"))
    throw Error("input_changed", "Loaded PDB changed; load it again");
  for (const auto &input : signatureInputs_)
    if (signatureStamp(utf8Path(input.at("path").get<std::string>())) !=
        input.at("stamp"))
      throw Error("input_changed", "Loaded signatures changed; reload them");
  for (const Json *input : {&dwarfInput_, &mapInput_})
    if (input->contains("path") && !input->value("stamp", Json()).is_null() &&
        signatureStamp(utf8Path(input->at("path").get<std::string>())) !=
            input->at("stamp"))
      throw Error("input_changed",
                  "A loaded debug file changed; load it again");
  auto options = openOptions_;
  if (loadOptions()) {
    const auto actual = backendJson(loadOptions().json(session_));
    const auto loader = actual.value("loader", std::string());
    if (actual.contains("arm_function_modes"))
      options["arm_function_modes"] = actual.at("arm_function_modes");
    if (actual.contains("archive_member"))
      options["archive_member"] = actual.at("archive_member");
    if (actual.contains(::neverd::coff_loader::kHybridViewKey))
      options[::neverd::coff_loader::kHybridViewKey] =
          actual.at(::neverd::coff_loader::kHybridViewKey);
    if (actual.contains(::neverd::macho_loader::kSliceKey))
      options[::neverd::macho_loader::kSliceKey] =
          actual.at(::neverd::macho_loader::kSliceKey);
    if (loader == "binary" || loader == "evm" || loader == "plugin")
      for (const char *key : {"loader", "plugin", "processor", "base", "offset",
                              "size", "entry", "platform"})
        if (actual.contains(key))
          options[key] = actual.at(key);
  }
  options["path"] = ownedString(neverd_session_file_path(session_));
  options["analysis"] = false;
  options["warm"] = false;
  options["read_only"] = true;
  Json analysisSections = nullptr;
  if (const auto query =
          engineSymbol<AnalysisSections>("neverd_analysis_sections_json")) {
    // The replica takes the additions' bytes from this reply, two hexadecimal
    // digits a byte: refuse what one frame cannot carry before encoding it.
    std::uint64_t bytes = 0;
    const auto sectionInfo = backendJson(query(session_, 0), true);
    for (const auto &section : sectionInfo.at("sections"))
      bytes += section.at("size").get<std::uint64_t>();
    if (bytes > MaxFrameBytes / 2)
      throw Error("budget_exceeded", "Background analysis cannot carry " +
                                         std::to_string(bytes) +
                                         " bytes of analysis sections in one " +
                                         std::to_string(MaxFrameBytes >> 20) +
                                         " MiB worker frame");
    analysisSections = backendJson(query(session_, 1), true);
  }
  return {{"schema", 1},
          {"open", options},
          {"input_sha256", inputHash()},
          {"state", std::move(state)},
          {"declared_types", !declaresLocalTypes() ? Json::array()
                             : declared            ? *declared
                                                   : typeDeclarationRows()},
          {"analysis_sections", std::move(analysisSections)},
          {"signatures", signatureInputs_},
          {"pdb", pdbInput_},
          {"dwarf", dwarfInput_},
          {"map", mapInput_},
          {"symbols", symbolsInput_},
          {"string_options", stringOptions_.empty()
                                 ? Json::object()
                                 : Json::parse(stringOptions_)}};
}

Json Engine::browseCacheIdentity() {
  return browseCacheIdentity(analysisSnapshot(), {});
}

Json Engine::browseCacheIdentity(
    Json identity, const std::vector<project_files::File> &unread) {
  // Execution/presentation choices do not change the loaded analysis input.
  // A writer's completed facts are also usable by a read-only consumer.
  identity["open"] = loadOptions() ? backendJson(loadOptions().json(session_))
                                   : Json::object();
  // Whole-program analysis changes function rows and frames without always
  // changing the function count those documents are checked against. Every
  // change of this flag invalidates the listing, which reads it again.
  identity["analyzed"] = analyzed_;
  Json shared = Json::object();
  if (projectFolder().empty())
    throw Error("cache_unavailable", "The project has no folder");
  const auto folder = utf8Path(projectFolder());
  for (const auto &file : project_files::Files) {
    if (!file.Shared || file.Id == project_files::File::Manifest ||
        file.Id == project_files::File::Bookmarks ||
        std::find(unread.begin(), unread.end(), file.Id) != unread.end())
      continue;
    const auto path = folder / std::string(file.Path);
    if (!fs::exists(path))
      continue;
    std::ifstream input(path, std::ios::binary);
    if (!input)
      throw Error("cache_unavailable", "Cannot read project cache identity");
    // As it is when opened: a queued edit may replace it at any moment.
    const std::string bytes((std::istreambuf_iterator<char>(input)), {});
    shared[std::string(file.Path)] = BrowseCache::digest(bytes);
  }
  identity["shared"] = std::move(shared);
  if (headersFunction()) {
    // What the headers say of the debug files reads the same while the
    // session holds the debug inputs it loaded.
    auto inputs = pdbInput_.dump() + '\n' + dwarfInput_.dump() + '\n' +
                  mapInput_.dump() + '\n' + symbolsInput_.dump();
    if (!debugInfo_ || debugInfoInputs_ != inputs) {
      debugInfo_ = backendJson(headersFunction()(session_))
                       .value("debug_info", Json::object());
      debugInfoInputs_ = std::move(inputs);
    }
    const auto &debug = *debugInfo_;
    identity["debug"] = debug;
    for (const auto &file : debug.value("files", Json::array())) {
      const auto path = file.is_string() ? file.get<std::string>()
                                         : file.value("path", std::string());
      if (!path.empty())
        identity["debug_stamps"][path] = signatureStamp(utf8Path(path));
    }
  }
  return identity;
}

namespace {
// A verified selection can be applied during the initial PE load. Only the
// displayed name count is reusable. Never substitute a cache hit for the
// loader's own image, machine, layout and PDB identity checks.
Json openWithPdb(neverd_session_t next, const std::string &input,
                 const Json &selection, bool writable, bool useCache) {
  const auto select = engineSymbol<decltype(&neverd_session_set_pdb_path)>(
      "neverd_session_set_pdb_path");
  const auto inspect = engineSymbol<decltype(&neverd_session_inspect_pdb_json)>(
      "neverd_session_inspect_pdb_json");
  const auto kind =
      engineSymbol<SessionJsonFunction>("neverd_session_debug_info_kind");
  const auto loadedPath =
      engineSymbol<SessionJsonFunction>("neverd_session_debug_info_path");
  if (!select || !inspect || !kind || !loadedPath ||
      selection.contains("download") ||
      selection.value("mode", Json("verified")) != "verified")
    return nullptr;
  const auto path = stringField(
      selection, "path", {},
      ::neverd::limits::worker::
          kEngineExecuteImplPdbLoadPdbInspectPathPathStringFieldMax);
  const auto file = utf8Path(path);
  if (path.empty() || !fs::is_regular_file(file))
    return nullptr;
  const auto stamp = signatureStamp(file);
  if (stamp.is_null())
    return nullptr;
  select(next, path.c_str());
  if (!neverd_session_load(next, input.c_str()) ||
      ownedString(kind(next)) != "pdb" ||
      utf8Path(ownedString(loadedPath(next))) != file)
    return nullptr;
  BrowseCache cache;
  const auto hash =
      engineSymbol<SessionJsonFunction>("neverd_session_input_sha256");
  if (useCache && hash) {
    const auto digest = ownedString(hash(next));
    if (!digest.empty())
      cache.configure(
          project_files::folder(utf8Path(input)),
          [digest, stamp] { return Json{{"input", digest}, {"pdb", stamp}}; },
          writable, atomicWrite);
  }
  const auto count = cache.query(
      "verified-pdb-name-count",
      [&]() -> Json {
        const auto details = Json::parse(
            ownedString(inspect(next, path.c_str())), nullptr, false);
        if (!details.is_object() || !details.value("verified", false) ||
            !details.contains("name_count"))
          return nullptr;
        return details.at("name_count");
      },
      [](const Json &value) {
        return value.is_number_unsigned() && value != 0;
      });
  if (!count.is_number_unsigned() || count == 0 ||
      signatureStamp(file) != stamp)
    return nullptr;
  cache.flush();
  return {{"path", path},
          {"mode", "verified"},
          {"verified", true},
          {"name_count", count},
          {"stamp", stamp}};
}
} // namespace

Json Engine::pdbFile(const Json &p, PdbAction action) {
  if (action != PdbAction::Inspect && p.contains("download")) {
    if (!p.at("download").is_object() ||
        p.value("mode", "verified") != "verified")
      throw Error("invalid_request",
                  "Downloaded PDBs require strict verification");
    // Another client may have loaded a PDB while the HTTP request was in
    // flight. Do not replace its selection with the downloaded file.
    if (metadata().at("pdb_download") != p.at("download"))
      throw Error("input_changed",
                  "This symbol download no longer applies to the loaded file");
  }
  using Inspect = const char *(*)(neverd_session_t, const char *);
  using Load = int (*)(neverd_session_t, const char *);
  using LoadEx = int (*)(neverd_session_t, const char *, int);
  const auto inspect = engineSymbol<Inspect>("neverd_session_inspect_pdb_json");
  const auto load = engineSymbol<Load>("neverd_session_load_pdb");
  const auto loadEx = engineSymbol<LoadEx>("neverd_session_load_pdb_ex");
  if (!inspect || !load)
    throw Error("unsupported", "This engine cannot load a selected PDB");
  const auto path = stringField(
      p, "path", {},
      ::neverd::limits::worker::
          kEngineExecuteImplPdbLoadPdbInspectPathPathStringFieldMax);
  if (path.empty())
    throw Error("invalid_request", "Select a PDB file first");
  if (!fs::is_regular_file(utf8Path(path)))
    throw Error("pdb_load_failed", "The selected PDB is not a regular file");
  const auto stamp = signatureStamp(utf8Path(path));
  if (p.contains("stamp") && p.at("stamp") != stamp)
    throw Error("input_changed", "The selected PDB changed; select it again");
  // The stamped owner already counted the names. This count is for
  // display only. The SDK's strict load below still validates the PDB
  // against this PE and its machine and section layout.
  const bool replay =
      action == PdbAction::Restore && p.value("mode", "") == "verified" &&
      p.value("verified", false) && p.contains("stamp") &&
      p.contains("name_count") && p.at("name_count").is_number_unsigned();
  Json symbols;
  bool verified = false;
  std::size_t count = 0;
  if (replay) {
    verified = true;
    count = p.at("name_count").get<std::size_t>();
  } else {
    const auto text = ownedString(inspect(session_, path.c_str()));
    if (text.empty())
      throw Error("pdb_load_failed", error());
    symbols = Json::parse(text, nullptr, false);
    if (!symbols.is_object() || !symbols.contains("names"))
      throw Error("pdb_load_failed", "Invalid PDB inspection result");
    verified = symbols.value("verified", false);
    count = symbols.value("name_count", symbols.at("names").size());
    if (signatureStamp(utf8Path(path)) != stamp)
      throw Error("input_changed", "The selected PDB changed while reading it");
  }
  Json result{{"path", path},
              {"verified", verified},
              {"supports_unverified_analysis", loadEx != nullptr},
              {"name_count", count},
              {"stamp", stamp}};
  if (action == PdbAction::Inspect)
    return result;
  const auto mode = stringField(
      p, "mode", "verified",
      ::neverd::limits::worker::
          kEngineExecuteImplPdbLoadPdbInspectModeModeStringFieldMax);
  if (mode != "verified" && mode != "analysis" && mode != "display")
    throw Error("invalid_request", "PDB mode is verified, analysis or display");
  if (!verified && mode == "verified")
    throw Error(
        "pdb_identity_missing",
        "The PE has no PDB identity; confirm using this PDB for analysis");
  const bool forAnalysis = verified || mode == "analysis";
  if (forAnalysis) {
    if (!verified && !loadEx)
      throw Error("unsupported",
                  "This engine cannot use an unverified PDB for analysis");
    const bool loaded = verified ? load(session_, path.c_str()) != 0
                                 : loadEx(session_, path.c_str(), 1) != 0;
    if (!loaded)
      throw Error("pdb_load_failed", error());
    if (replay && signatureStamp(utf8Path(path)) != stamp)
      throw Error("input_changed", "The selected PDB changed while loading it");
    pdbDisplayNames_ = Json::array();
    resetDebugAnalysis();
  } else {
    pdbDisplayNames_ = std::move(symbols.at("names"));
    if (listing_)
      listing_->setPdbDisplayNames(pdbDisplayNames_);
  }
  pdbInput_ = {{"path", path},
               {"mode", verified ? "verified" : mode},
               {"verified", verified},
               {"name_count", count},
               {"stamp", stamp}};
  invalidate();
  ++revision_;
  result["function_count"] = neverd_func_count(session_);
  result["mode"] = pdbInput_.at("mode");
  result["analysis"] = forAnalysis;
  result["loaded"] = true;
  return result;
}

Json Engine::restoreAnalysis(const Json &snapshot) {
  // This operation only initializes a fresh process. It cannot replace the
  // writable owner's project or commit anything to its sidecars/history.
  if (!projectId_.empty() || snapshot.value("schema", 0) != 1 ||
      !snapshot.contains("open") || !snapshot.contains("state"))
    throw Error("invalid_request",
                "Analysis restore needs a fresh worker and a snapshot");
  for (const char *flag : {"prepare_views", "defer_view_preparation"})
    if (snapshot.contains(flag) && !snapshot.at(flag).is_boolean())
      throw Error("invalid_request", std::string(flag) + " must be boolean");
  auto options = snapshot.at("open");
  // A replica opens the project's files: an owner's write still on its way
  // gets there first.
  if (!snapshot.value("written", true) && options.contains("path"))
    awaitOwnerWrite(options.at("path").get<std::string>(), snapshot);
  options["read_only"] = true;
  options["analysis"] = false;
  // Restored edits and chosen debug inputs must precede eager preparation.
  options["prepare_views"] = false;
  // Do not search for a companion before replaying the owner's explicit
  // selection. The replica loads it after checking the committed edits.
  const auto pdb = snapshot.value("pdb", Json());
  const bool pdbDeclined =
      pdb.is_object() && pdb.value("mode", Json("")) == "none";
  if (!pdb.is_null())
    options["pdb"] = {{"mode", "none"}};
  // And the DWARF, the MAP and the symbol table it declined; the files it
  // chose load below, once the project's edits are checked.
  for (const char *input : {"dwarf", "map", "symbols"})
    if (const auto answer = snapshot.value(input, Json());
        answer.is_object() && answer.value("mode", Json("")) == "none")
      options[input] = answer;
  const bool processorImage =
      execute("open", options).value("format", "") == "Plugin";
  if (inputHash() != snapshot.at("input_sha256").get<std::string>())
    throw Error("input_changed",
                "The analysis input differs from the open project");
  if (const auto sections = snapshot.value("analysis_sections", Json());
      !sections.is_null()) {
    const auto import = engineSymbol<ImportAnalysisSections>(
        "neverd_analysis_sections_import_json");
    const auto query =
        engineSymbol<AnalysisSections>("neverd_analysis_sections_json");
    if (!import || !query)
      throw Error("invalid_analysis_section",
                  "Cannot restore the owner's analysis image additions");
    // An owner without additions, over a replica its open gave none, leaves
    // nothing to import: importing copies the image and retires the
    // replica's analysis, which every background start would pay.
    const auto carried = sections.find("sections");
    const bool none =
        carried != sections.end() && carried->is_array() && carried->empty() &&
        backendJson(query(session_, 0), true).at("sections").empty();
    if (!none) {
      if (!import(session_, sections.dump().c_str()))
        throw Error("invalid_analysis_section",
                    "Cannot restore the owner's analysis image additions");
      newListing();
      invalidate();
    }
  }
  auto actual = userState();
  auto expected = snapshot.at("state");
  // A rename's original spelling is derived from the names the image has, and
  // the owner's PDB and signatures are applied below, after this check. As in
  // ProjectHistory::verifyLoadedState, only the user's values identify edits.
  for (auto *state : {&actual, &expected})
    if (auto renames = state->find("renames");
        renames != state->end() && renames->is_array())
      for (auto &row : *renames)
        if (row.is_object())
          row.erase("original");
  // Committed edits have one writer. Loading them is safe only when they
  // still match the version exported by that writer. A racing edit causes
  // rejection; the GUI retires this replica on the new owner revision.
  for (const char *table :
       {"renames", "functions", "items", "operands", "code_edits", "patches"})
    if (actual.at(table) != ((std::string_view(table) == "code_edits" ||
                              std::string_view(table) == "patches")
                                 ? expected.value(table, Json::array())
                                 : expected.at(table)))
      throw Error("stale_snapshot",
                  "Project edits changed while opening analysis");
  for (const auto &row : actual.at("annotations"))
    neverd_annotation_set(session_,
                          parseAddress(row.at("addr").get<std::string>()), "");
  for (const auto &row : expected.at("annotations"))
    neverd_annotation_set(
        session_, parseAddress(row.at("addr").get<std::string>()),
        row.at("text").get_ref<const std::string &>().c_str());
  if (!pdb.is_null() && !pdbDeclined)
    pdbFile(pdb, PdbAction::Restore);
  // The DWARF and MAP files the owner loaded by choice load here the same
  // way, after its PDB, which outranks a MAP.
  for (const char *input : {"dwarf", "map"})
    if (const auto chosen = snapshot.value(input, Json());
        chosen.is_object() && chosen.contains("path"))
      execute(std::string(input) + "_load", chosen);
  for (const auto &input : snapshot.at("signatures")) {
    const auto path = utf8Path(input.at("path").get<std::string>());
    if (signatureStamp(path) != input.at("stamp"))
      throw Error("input_changed", "Loaded signatures changed; reload them");
    execute("signatures_load", input);
    if (signatureStamp(path) != input.at("stamp"))
      throw Error("input_changed",
                  "Signatures changed during analysis restore");
  }
  execute("string_options", snapshot.at("string_options"));
  // Automatic companions are also inputs, even when the owner did not choose
  // them through pdb_load/dwarf_load. Keep their loaded-file stamps too.
  restoredDebugInputs_ = Json::array();
  if (headersFunction())
    for (const auto &file : backendJson(headersFunction()(session_))
                                .value("debug_info", Json::object())
                                .value("files", Json::array()))
      if (file.contains("path") && file.at("path").is_string() &&
          !file.at("path").get_ref<const std::string &>().empty()) {
        const auto path = file.at("path").get<std::string>();
        restoredDebugInputs_.push_back(
            {{"path", path}, {"stamp", signatureStamp(utf8Path(path))}});
      }
  // A replica that serves the workbench's decompiles solves the image's
  // call summaries in idle time.  That is this client's request, not the
  // owner's state, which later name updates compare.
  restoredSnapshot_ = snapshot;
  declaredRender_.reset();
  restoredSnapshot_.erase("call_summaries");
  restoredSnapshot_.erase("render_ahead");
  restoredSnapshot_.erase("render_store");
  restoredSnapshot_.erase("prepare_views");
  restoredSnapshot_.erase("defer_view_preparation");
  // A processor supplies neither native call summaries nor an identity for
  // on-disk native render caches. Its file may change between registrations.
  summaryJob_ = !processorImage && snapshot.value("call_summaries", false);
  renderAheadRequested_ =
      !processorImage && snapshot.value("render_ahead", false);
  renderStoreMode_ = processorImage
                         ? std::string()
                         : snapshot.value("render_store", std::string());
  openRenderStore(renderStoreMode_);
  restartSummaries();
  restartRenderAhead();
  if (!processorImage && snapshot.value("prepare_views", false)) {
    openingViewWarmup_ =
        summariesDeferred_ && snapshot.value("defer_view_preparation", false);
    if (!openingViewWarmup_)
      prepareViews();
  }
  return metadata();
}

void Engine::prepareViews(std::function<bool()> requestWaiting) {
  using WarmFunction = const char *(*)(neverd_session_t, neverd_va_t, int);
  const auto warm = engineSymbol<WarmFunction>("neverd_warm_functions_json");
  if (!warm)
    throw Error("unsupported", "This engine cannot prepare source views");
  // One page also prepares the image-wide widths, types and symbol names.
  // Later selections reuse those exact facts; no full-program C is emitted.
  auto page =
      summariesDeferred_ ? keptWarmPage(renderStore_.get()) : std::nullopt;
  if (page && requestWaiting) {
    // Publishing newly discovered entries invalidates call-graph facts built
    // against the old inventory. Settle it before warming the recorded entry.
    static const auto discover =
        engineSymbol<decltype(&neverd_session_discover_functions_cancellable)>(
            "neverd_session_discover_functions_cancellable");
    if (discover) {
      if (discover(session_, cancellationRequested, &requestWaiting) < 0)
        return;
      summaryDiscovered_ = true;
      if (requestWaiting())
        return;
    }
  }
  if (loadProgress_)
    loadProgress_("prepare_views", 0, 0, "Preparing shared view indexes");
  static const auto initial =
      engineSymbol<SessionJsonFunction>("neverd_warm_initial_view_json");
  if (!page && initial) {
    const auto warmed = backendJson(initial(session_), true);
    const auto selected = warmed.find("initial_entry");
    if (summaryJob_ && renderAheadRequested_ && renderStoreMode_ == "write" &&
        selected != warmed.end() && selected->is_string())
      page = parseAddress(selected->get_ref<const std::string &>());
  } else {
    // The store identifies one entry. Its neighbours belong to the paged
    // summary job and need no call-graph preparation for this view.
    (void)backendJson(
        warm(session_, page.value_or(0),
             ::neverd::limits::worker::kInitialViewPreparationFunctions),
        true);
  }
  if (page) {
    const int index = neverd_func_find_by_addr(session_, *page);
    const int size = index >= 0 ? neverd_func_size(session_, index) : 0;
    if (index >= 0 && neverd_func_entry(session_, index) == *page && size > 0 &&
        static_cast<std::uint64_t>(size) <=
            ::neverd::limits::worker::kRenderAheadMaxFunctionBytes)
      openingSourcePreparation_ = *page;
  }
  // Avoid blocking an unrelated F5 with a speculative lift of the PE entry.
  openingListingPreparation_ = !page && summaryJob_ && renderAheadRequested_ &&
                               pdbInput_.is_object() &&
                               pdbInput_.value("verified", false);
  if (loadProgress_)
    loadProgress_("prepare_views", 1, 1, "Shared view indexes ready");
}

bool Engine::comparesBinaries() { return ComparisonService::supported(); }

bool Engine::projectHolds(const std::string &path, const Json &snapshot) {
  if (ProjectHistory::recoveryPending(utf8Path(path)))
    return false;
  auto committed = ProjectHistory::readState(utf8Path(path));
  if (committed.at("code_edits").size() >
      ::neverd::limits::worker::kEngineReadCodeEditsRowsSizeLimit)
    throw Error("invalid_request", "Invalid code edit table");
  auto expected = ProjectHistory::normalizedState(snapshot.at("state"));
  // What the owner has declared.  Anything else on disk is a foreign edit.
  expected["types"] = snapshot.value("declared_types", committed.at("types"));
  for (auto *state : {&committed, &expected}) {
    for (auto &rename : state->at("renames"))
      rename.erase("original");
    // The owner stages comments before it saves them, and takes a foreign one
    // into its next snapshot.
    state->erase("annotations");
  }
  return committed == expected;
}

void Engine::awaitOwnerWrite(const std::string &path, const Json &snapshot) {
  namespace limits = ::neverd::limits::worker;
  const auto deadline =
      std::chrono::steady_clock::now() +
      std::chrono::milliseconds(limits::kEngineReplicaAwaitWriteMilliseconds);
  while (!projectHolds(path, snapshot)) {
    if (std::chrono::steady_clock::now() >= deadline)
      throw Error("stale_snapshot",
                  "The owner's edits have not reached the project's files");
    std::this_thread::sleep_for(std::chrono::milliseconds(
        limits::kEngineReplicaAwaitWritePollMilliseconds));
  }
}

bool Engine::takeFunctionRows(const Json &before, const Json &after) {
  const auto &attributes = functionAttributes();
  if (!attributes)
    return false;
  std::map<std::uint64_t, const Json *> was, now;
  for (const auto &row : before)
    was[parseAddress(row.at("addr").get<std::string>())] = &row;
  for (const auto &row : after)
    now[parseAddress(row.at("addr").get<std::string>())] = &row;
  std::set<std::uint64_t> addresses;
  for (const auto &[address, row] : was)
    addresses.insert(address);
  for (const auto &[address, row] : now)
    addresses.insert(address);
  static const Json none = Json::object();
  for (const auto address : addresses) {
    const auto &old = was.contains(address) ? *was.at(address) : none;
    const auto &row = now.contains(address) ? *now.at(address) : none;
    if (old == row)
      continue;
    // Whether a function starts there the edit of its statements leaves.
    if (old.value("state", Json()) != row.value("state", Json()))
      return false;
    Json stated = Json::object();
    for (const auto &[field, value] : row.items())
      if (field != "addr" && field != "state")
        stated[field] = value;
    for (const auto &[field, value] : old.items())
      if (field != "addr" && field != "state" && !stated.contains(field))
        stated[field] = nullptr;
    if (!stated.empty() &&
        attributes.edit(session_, address, stated.dump().c_str()) != 0)
      return false;
  }
  return functionEditRows() == after;
}

Engine::NameTaken Engine::takeName(std::uint64_t address, const Json &before,
                                   const Json &after) {
  using RenameTake = int (*)(neverd_session_t, neverd_va_t, const char *);
  static const auto take = engineSymbol<RenameTake>("neverd_rename_take");
  const bool named = after.is_object();
  const std::string name =
      named ? after.value("renamed", std::string()) : std::string();
  const std::string original = named ? after.value("original", std::string())
                               : before.is_object()
                                   ? before.value("original", std::string())
                                   : std::string();
  const int index = neverd_func_find_by_addr(session_, address);
  if ((take ? take(session_, address, named ? name.c_str() : nullptr)
            : neverd_renames_load(session_)) != 0)
    throw Error("reload_failed", "Rename was saved but could not be reloaded",
                {{"saved", true}});
  // What it is called now, and what a view may spell of it: that, the name
  // the engine has for it, and the one given up.
  const std::string &shown = named ? name : original;
  const std::vector<std::string> spellings{
      shown, original,
      before.is_object() ? before.value("renamed", std::string())
                         : std::string()};
  // As the engine's row now reads; a name given up reads every row again.
  using RenameOriginal = const char *(*)(neverd_session_t, neverd_va_t);
  static const auto engineOriginal =
      engineSymbol<RenameOriginal>("neverd_rename_original");
  if (named && imageFactsHeld_ && engineOriginal)
    imageFacts_.renamed(address, ownedString(engineOriginal(session_, address)),
                        name);
  else
    imageFactsHeld_ = false;
  const bool functionInPlace = listing_ && listing_->functionRenamed(address);
  // Data that goes back to an automatic name holds no name of the listing's.
  const bool dataInPlace = !functionInPlace && listing_ && index < 0 &&
                           (named || !parseDummyName(original)) &&
                           listing_->dataRenamed(address, shown);
  if (functionInPlace) {
    // Decoration reads a function's name.
    functionNamesChanged(false);
    keepNamedViewsThrough(address, spellings, false,
                          ViewEditKind::FunctionName);
    return NameTaken::Function;
  }
  if (dataInPlace) {
    // The pages of what read it spell a name of data, which the engine text
    // its decoration read respells.
    imageFactsRevision_.reset();
    forgetGraphsAndText();
    keepNamedViewsThrough(address, spellings, false, ViewEditKind::DataName);
    return NameTaken::Data;
  }
  namesChanged();
  return NameTaken::Again;
}

bool Engine::takeNames(const std::map<std::uint64_t, std::string> &before,
                       const std::map<std::uint64_t, std::string> &after) {
  using RenameTake = int (*)(neverd_session_t, neverd_va_t, const char *);
  static const auto take = engineSymbol<RenameTake>("neverd_rename_take");
  if (!take)
    return false;
  // Row by row, as the owner took them, while no row takes a name another gave
  // up: a step through two rows of one name would not read as the table does.
  std::set<std::string> givenUp;
  for (const auto &[address, name] : before)
    if (const auto now = after.find(address);
        now == after.end() || now->second != name)
      givenUp.insert(name);
  for (const auto &[address, name] : after)
    if (const auto was = before.find(address);
        (was == before.end() || was->second != name) && givenUp.contains(name))
      return false;
  for (const auto &[address, name] : before)
    if (!after.contains(address) && take(session_, address, nullptr) != 0)
      return false;
  for (const auto &[address, name] : after)
    if (const auto was = before.find(address);
        (was == before.end() || was->second != name) &&
        take(session_, address, name.c_str()) != 0)
      return false;
  // What the engine now holds is the table, or the table is read again.
  std::map<std::uint64_t, std::string> taken;
  for (const auto &row : backendJson(neverd_renames_json(session_)))
    taken.emplace(parseAddress(row.at("addr").get<std::string>()),
                  row.at("renamed").get<std::string>());
  return taken == after;
}

Json Engine::updateAnalysisNames(const Json &snapshot) {
  requireLoaded();
  if (!readOnly_ || restoredSnapshot_.is_null())
    throw Error("invalid_request",
                "Only a restored analysis replica can update names");
  auto before = restoredSnapshot_;
  auto after = snapshot;
  // These are read as a view is emitted and decorated, or under the options of
  // its own function's view, and by nothing the replica has analyzed.  A
  // declaration is read by the decompiler alone, and the engine lets go of what
  // read it.
  for (auto *value : {&before, &after}) {
    auto &state = value->at("state");
    for (const char *table :
         {"code_edits", "renames", "annotations", "operands", "items"})
      state.erase(table);
    state["functions"] = functionRowsRead(state.at("functions"), false);
    value->erase("declared_types");
    value->erase("written");
  }
  if (before != after)
    throw Error("stale_snapshot", "Analysis changed; restore a fresh replica");
  // Check the retained inputs as well as the new writer-owned sidecar before
  // changing anything. This operation never writes owner files or history.
  (void)analysisSnapshot();
  for (const auto &input : restoredDebugInputs_)
    if (signatureStamp(utf8Path(input.at("path").get<std::string>())) !=
        input.at("stamp"))
      throw Error("input_changed",
                  "A loaded debug file changed; restore analysis again");
  const auto path = checkedInputPath();
  // An owner that answered before its write reached the disk says so: the
  // replica takes what changed as the owner did, and reads the disk only for
  // what it cannot take so, once the write is there (awaitOwnerWrite).
  const bool inMemory = !snapshot.value("written", true);
  bool onDisk = false;
  if (!inMemory) {
    if (ProjectHistory::recoveryPending(utf8Path(path)))
      throw Error("stale_snapshot",
                  "Project edits require transaction recovery");
    if (!projectHolds(path, snapshot))
      throw Error("stale_snapshot",
                  "Project edits changed while updating analysis");
    onDisk = true;
  }
  if (typeLibrariesChanged())
    throw Error("stale_snapshot",
                "Project edits changed while updating analysis");
  const auto readDisk = [&] {
    if (!onDisk)
      awaitOwnerWrite(path, snapshot);
    onDisk = true;
  };
  const Json expectedTypes = snapshot.contains("declared_types")
                                 ? snapshot.at("declared_types")
                                 : typeDeclarationRows();
  const auto renamedNow = [](const Json &state) {
    std::map<std::uint64_t, std::string> names;
    for (const auto &row : state.value("renames", Json::array()))
      names.emplace(parseAddress(row.at("addr").get<std::string>()),
                    row.at("renamed").get<std::string>());
    return names;
  };
  const auto &previous = restoredSnapshot_.at("state");
  const auto &next = snapshot.at("state");
  const auto oldNames = renamedNow(previous);
  const auto newNames = renamedNow(next);
  const auto oldComments = previous.value("annotations", Json::array());
  const bool commented =
      oldComments != next.value("annotations", Json::array());
  const bool itemsChanged = previous.value("items", Json::array()) !=
                            next.value("items", Json::array());
  const bool formatsChanged = previous.value("operands", Json::array()) !=
                              next.value("operands", Json::array());
  const bool typesChanged =
      declaresLocalTypes() && typeDeclarationRows() != expectedTypes;
  const auto oldFunctions = previous.value("functions", Json::array());
  const auto newFunctions = next.value("functions", Json::array());
  const bool declared =
      typesChanged || functionRowsRead(oldFunctions, true) !=
                          functionRowsRead(newFunctions, true);
  // A function's name is applied to its pages as they are decorated, and data's
  // is spelled in the pages that name it, whichever those are.
  bool dataRenamed = false, unnamed = false;
  for (const auto *one : {&oldNames, &newNames})
    for (const auto &[address, name] : *one) {
      const auto *other = one == &oldNames ? &newNames : &oldNames;
      const auto same = other->find(address);
      if (same == other->end() && one == &oldNames)
        unnamed = true;
      if ((same == other->end() || same->second != name) &&
          neverd_func_find_by_addr(session_, address) < 0)
        dataRenamed = true;
    }
  // Each name that changed, as the listing can take it where it stands: a
  // function's as the owner's takes it, and data's.
  const auto namesInPlace = [&] {
    if (!listing_ || unnamed)
      return false;
    for (const auto &[address, name] : newNames) {
      const auto before = oldNames.find(address);
      if (before != oldNames.end() && before->second == name)
        continue;
      if (!(neverd_func_find_by_addr(session_, address) >= 0
                ? listing_->functionRenamed(address)
                : listing_->dataRenamed(address, name)))
        return false;
    }
    return true;
  };
  // What analysis reads of the declarations, before this update states them:
  // where it reads the same after, the declarations reach only the views that
  // read them, as an owner's edit does (keepNamedViewsThrough).
  std::optional<Json> analysisBefore;
  if (declared && !typesChanged && rendersSayTheirReads())
    analysisBefore = userFactsAnalysisReads();
  codeEdits_ = next.value("code_edits", Json::array());
  restoredSnapshot_ = snapshot;
  imageFactsRevision_.reset();
  if (oldNames != newNames && !takeNames(oldNames, newNames)) {
    readDisk();
    if (neverd_renames_load(session_) != 0)
      throw Error("stale_snapshot", "Cannot read the project's names again");
  }
  if (formatsChanged) {
    readDisk();
    if (!reloadOperandFormats())
      throw Error("stale_snapshot", "Cannot read the project's formats again");
  }
  if (itemsChanged && dataItems()) {
    readDisk();
    if (dataItems().load(session_) != 0)
      throw Error("stale_snapshot", "Cannot read the project's items again");
  }
  if (declared && functionEdits() &&
      !takeFunctionRows(oldFunctions, newFunctions)) {
    readDisk();
    if (functionEdits().load(session_) != 0)
      throw Error("stale_snapshot",
                  "Cannot read the project's functions again");
  }
  if (typesChanged) {
    readDisk();
    if (engineSymbol<SessionLoadFunction>("neverd_type_declarations_load")(
            session_) != 0)
      throw Error("stale_snapshot", "Cannot read the project's types again");
  }
  if (commented) {
    for (const auto &row : oldComments)
      neverd_annotation_set(
          session_, parseAddress(row.at("addr").get<std::string>()), "");
    for (const auto &row : next.value("annotations", Json::array()))
      neverd_annotation_set(
          session_, parseAddress(row.at("addr").get<std::string>()),
          row.at("text").get_ref<const std::string &>().c_str());
    graphs_.clear();
    textKey_.clear();
    textCache_.clear();
    textLines_.clear();
    if (listing_)
      listing_->commentsChanged();
  }
  if (dataRenamed || itemsChanged || declared) {
    // The pages of other data, or of whatever read a declaration.
    const bool deferred = summariesDeferred_;
    renderAheadCursor_ = 0;
    // The user's edits start the job over as often as they come.
    renderAheadStarts_ = 0;
    // What the store keeps answers while what each render read holds; the job
    // renders again what does not.
    writeStoreKeeps();
    const bool sameStore = !renderStoreMode_.empty() && renderStore_ &&
                           renderStore_->keeps(storeNames().renders);
    renderAheadVerifying_ = sameStore && (dataRenamed || declared);
    using HeldFunction = int (*)(neverd_session_t);
    static const auto held =
        engineSymbol<HeldFunction>("neverd_call_summaries_held");
    const bool summariesHeld = held && held(session_) != 0;
    if (!sameStore) {
      openRenderStore(renderStoreMode_);
      summariesDeferred_ = summariesDeferred_ && deferred;
      if (declared)
        summariesDeferred_ = false;
    }
    if (!summariesHeld && !summariesDeferred_ && (declared || deferred))
      restartSummaries();
    if (declared) {
      const bool viewsReadIt =
          analysisBefore && userFactsAnalysisReads() == *analysisBefore;
      if (viewsReadIt) {
        // Each function whose declaration changed, as its row reads.
        std::map<std::uint64_t, Json> was, now;
        for (const auto &row : functionRowsRead(oldFunctions, true))
          was[parseAddress(row.at("addr").get<std::string>())] = row;
        for (const auto &row : functionRowsRead(newFunctions, true))
          now[parseAddress(row.at("addr").get<std::string>())] = row;
        std::set<std::uint64_t> changed;
        for (const auto *rows : {&was, &now})
          for (const auto &[address, row] : *rows) {
            const auto &other = rows == &was ? now : was;
            const auto same = other.find(address);
            if (same == other.end() || same->second != row)
              changed.insert(address);
          }
        for (const auto address : changed)
          keepNamedViewsThrough(address, {}, true);
      }
      declarationsChanged(viewsReadIt);
      // The job renders again what no longer reads as it rendered it, as it
      // does once every view went.
      if (viewsReadIt)
        restartRenderAhead();
    }
    if (dataRenamed || itemsChanged) {
      // Names and data items, each as the listing can take it.
      const bool inPlace =
          namesInPlace() && (!itemsChanged || listing_->dataItemsChanged());
      if (!inPlace)
        namesChanged();
      else if (dataRenamed)
        dataNameChanged();
      else
        dataItemsChanged();
    } else if (oldNames != newNames)
      functionNamesChanged(!namesInPlace());
  } else if (oldNames != newNames)
    // As the owner's listing takes a function's new name.
    functionNamesChanged(!namesInPlace());
  sourceDisplayChanged();
  // A render made under a declaration answers while the store's inputs read
  // as they did then; what it read itself it says (DeclaredRender).
  if (declaredRender_ && renderInputsDigest() != declaredRender_->inputs)
    declaredRender_.reset();
  return {{"updated", true}};
}

bool Engine::callSummariesHeld() {
  using HeldFunction = int (*)(neverd_session_t);
  static const auto held =
      engineSymbol<HeldFunction>("neverd_call_summaries_held");
  return held && held(session_) != 0;
}

Json Engine::prepareUnderDeclaration(std::uint64_t entry,
                                     const std::string &declaration) {
  namespace limits = ::neverd::limits::worker;
  Json result{
      {"address", hexAddress(entry)}, {"prepared", false}, {"rendered", false}};
  const auto declined = [&](const std::string &why) {
    result["reason"] = why;
    return result;
  };
  // An owner states what the user gives; a replica renders what it would read
  // like, and reads as the owner does again at its next update.
  if (!readOnly_ || restoredSnapshot_.is_null())
    return declined(
        "only an analysis replica renders a declaration not stated");
  using Declaration =
      const char *(*)(neverd_session_t, neverd_va_t, const char *);
  static const auto check = engineSymbol<Declaration>("neverd_func_type_json");
  const auto &attributes = functionAttributes();
  if (!check || !attributes || !functionEdits() || !rendersSayTheirReads())
    return declined("this engine renders no declaration ahead of its edit");
  // It reads, and hides no prototype analysis reads: stating one lets go of
  // the call summaries, which giving the declaration back cannot restore.
  const Json reply = parsedBackendText(ownedString(check(
      session_, entry, Json{{"declaration", declaration}}.dump().c_str())));
  if (!reply.is_object() || reply.contains("problems"))
    return declined("the declaration does not read");
  if (reply.value("hides_prototype", true))
    return declined("the declaration hides a prototype analysis reads");
  // The declaration the user gave the function, if any, to give back.
  Json before = nullptr;
  for (const auto &row : functionEditRows())
    if (parseAddress(row.at("addr").get<std::string>()) == entry)
      before = row.value("type", Json());
  if (before.is_string() &&
      before.get_ref<const std::string &>() == declaration)
    return declined("the function has that declaration already");
  Json stale = Json::array();
  const auto engineOptions = namedViewEngineOptions(
      entry, "source", Json::object(), nullptr, nullptr, nullptr, stale);
  const auto optionText = engineOptions.dump();
  const auto analysisBefore = userFactsAnalysisReads();
  const bool heldBefore = callSummariesHeld();
  if (attributes.edit(session_, entry,
                      Json{{"type", declaration}}.dump().c_str()) != 0)
    return declined("the engine does not take the declaration: " + error());
  std::vector<std::string> pages;
  try {
    prepareFunction(entry, "source");
    std::size_t textBytes = 0;
    for (std::size_t next = 0;;) {
      auto text = engineViewPage(entry, "source", next, true, engineOptions,
                                 optionText);
      const auto page = parsedBackendText(text);
      if (!page.is_object() || !page.contains("text") ||
          !page["text"].is_string() || !page.contains("rows") ||
          !page["rows"].is_array() ||
          page.value("offset", std::size_t{0}) != next) {
        pages.clear();
        break;
      }
      textBytes += page["text"].get_ref<const std::string &>().size();
      pages.push_back(compressPage(text));
      if (page.value("complete", false))
        break;
      const Json following = page.value("next_offset", Json());
      if (!following.is_number_unsigned() ||
          following.get<std::size_t>() <= next ||
          textBytes > limits::kRenderAheadMaxSourceBytes) {
        pages.clear();
        break;
      }
      next = following.get<std::size_t>();
    }
    // What the render read, before giving the declaration back forgets it.
    if (!pages.empty())
      pages.insert(pages.begin(), renderReads());
  } catch (const std::exception &) {
    // The view after the edit renders it.
    pages.clear();
  }
  // The function's declaration back as it was: the replica reads as its owner
  // until the user states this one.
  if (attributes.edit(session_, entry, Json{{"type", before}}.dump().c_str()) !=
      0) {
    // A replica that cannot read as its owner does is restored afresh.
    restoredSnapshot_ = nullptr;
    declaredRender_.reset();
    throw Error("stale_snapshot", "Cannot give the function's declaration "
                                  "back; restore a fresh replica");
  }
  declarationsChanged(true);
  if (userFactsAnalysisReads() != analysisBefore ||
      callSummariesHeld() != heldBefore) {
    // What analysis read moved after all: it starts over, as after an update.
    restartSummaries();
    declaredRender_.reset();
    return declined("the declaration moved what analysis reads");
  }
  result["prepared"] = true;
  if (pages.empty())
    return result;
  declaredRender_ = DeclaredRender{
      entry,           "source",   optionText,      renderInputsDigest(),
      summariesEpoch_, heldBefore, std::move(pages)};
  result["rendered"] = true;
  return result;
}

void Engine::loadAnalysisSections(neverd_session_t session,
                                  const fs::path &path) {
  const auto sidecar = analysisSectionReadPath(path);
  if (!fs::exists(sidecar))
    return;
  const auto add =
      engineSymbol<AddAnalysisSection>("neverd_analysis_section_add");
  if (!add)
    throw Error("unsupported",
                "The engine cannot load saved analysis sections");
  const auto size = fs::file_size(sidecar);
  if (size > MaxAnalysisSectionState)
    throw Error("budget_exceeded",
                "Analysis section sidecar exceeds its byte limit");
  std::ifstream input(sidecar, std::ios::binary);
  if (!input)
    throw Error("load_failed", "Cannot read analysis section sidecar");
  std::string text(static_cast<std::size_t>(size), '\0');
  input.read(text.data(), static_cast<std::streamsize>(text.size()));
  if (!input || input.peek() != std::char_traits<char>::eof())
    throw Error("load_failed",
                "Analysis section sidecar changed while reading");
  if (const auto import = engineSymbol<ImportAnalysisSections>(
          "neverd_analysis_sections_import_json")) {
    if (text.find('\0') != std::string::npos)
      throw Error("load_failed", "Embedded NUL in analysis section sidecar");
    if (!import(session, text.c_str()))
      throw Error("load_failed", ownedString(neverd_last_error(session)));
    return;
  }
  // Compatibility with the first additive section API: import only into the
  // unpublished next session. New engines own state validation in the SDK.
  const auto document = parseJson(text, MaxAnalysisSectionState);
  const auto dashboard =
      Json::parse(ownedString(neverd_dashboard_json(session)));
  if (document.value("schema", "") != "neverd.analysis-sections.v1" ||
      document.value("sample_sha256", "") !=
          dashboard.at("hashes").at("sha256").get<std::string>() ||
      !document.contains("sections") || !document["sections"].is_array() ||
      document["sections"].size() > neverd::sdk::kMaxAnalysisSections)
    throw Error("load_failed",
                "Saved analysis sections do not match the loaded input");
  for (auto section : document["sections"]) {
    const auto bytes = sectionBytes(
        stringField(section, "data_hex", {}, MaxAnalysisSectionState));
    if (!section.contains("size") || section["size"] != bytes.size())
      throw Error("load_failed", "Saved analysis section byte count differs");
    section.erase("size");
    section.erase("data_hex");
    if (!add(session, section.dump().c_str(), bytes.data(), bytes.size()))
      throw Error("load_failed", ownedString(neverd_last_error(session)));
  }
}

void Engine::saveAnalysisSections() {
  const auto query =
      engineSymbol<AnalysisSections>("neverd_analysis_sections_json");
  if (!query)
    return;
  const auto text = ownedString(query(session_, 1));
  if (text.empty())
    throw Error("save_failed", error());
  auto document = parseJson(text, MaxAnalysisSectionState);
  const auto path = analysisSectionPath(
      utf8Path(ownedString(neverd_session_file_path(session_))));
  if (document.at("sections").empty() && !fs::exists(path))
    return;
  if (!document.contains("sample_sha256"))
    document["sample_sha256"] =
        backendJson(neverd_dashboard_json(session_)).at("hashes").at("sha256");
  if (document.dump().size() > MaxAnalysisSectionState)
    throw Error("budget_exceeded",
                "Analysis section sidecar exceeds its byte limit");
  if (const auto ec = project_files::prepare(
          utf8Path(ownedString(neverd_session_file_path(session_)))))
    throw Error("save_failed", ec.message());
  atomicWrite(path, sidecarText(document));
}

void Engine::changedAnalysisSections() {
  analyzed_ = false;
  preparedFunction_.reset();
  dirty_ = true;
  sectionsDirty_ = true;
  ++revision_;
  newListing();
  invalidate();
}

Json Engine::execute(const std::string &operation, const Json &p) {
  return executeImpl(operation, p, nullptr);
}

Engine::Reply Engine::executeResponse(const std::string &operation,
                                      const Json &p) {
  // A change to the project can drop the engine's prepared functions; a
  // change of a local name or number base drops nothing it prepared.
  const auto before = revision_ - sourceDisplayRevisions_;
  struct RestartOnChange {
    Engine &engine;
    std::uint64_t before;
    ~RestartOnChange() {
      engine.lastRequest_ = std::chrono::steady_clock::now();
      engine.localTypeNamesPending_ = true;
      if (engine.revision_ - engine.sourceDisplayRevisions_ != before) {
        engine.restartWarming();
        engine.restartSummaries();
      }
    }
  } restart{*this, before};
  viewEditsAtRequest_ = viewEditCount_;
  requestRevision_ = revision_;
  served_.reset();
  writeStoreKeeps();
  if (auto prepared = preparedAnswer(operation, p))
    return std::move(*prepared);
  Reply reply;
  reply.value = executeImpl(operation, p, &reply.encoded);
  if (served_)
    keepServed(std::move(*std::exchange(served_, std::nullopt)));
  return reply;
}

void Engine::forgetPreparedViews() {
  if (preparedViews_.empty())
    return;
  releases_.retire(std::make_shared<const std::vector<PreparedView>>(
      std::exchange(preparedViews_, {})));
}

std::optional<Engine::Reply>
Engine::preparedAnswer(const std::string &operation, const Json &p) {
  if (preparedViews_.empty())
    return std::nullopt;
  // An answer made for the state the read finds, and for this read.
  if (preparedRevision_ != revision_ || !listing_ ||
      listing_->viewGeneration() != preparedGeneration_) {
    forgetPreparedViews();
    return std::nullopt;
  }
  if (operation != "decompile")
    return std::nullopt;
  const auto request = p.dump();
  const auto made = std::find_if(
      preparedViews_.begin(), preparedViews_.end(),
      [&](const PreparedView &view) { return view.request == request; });
  if (made == preparedViews_.end())
    return std::nullopt;
  Reply reply{std::move(made->reply), {}};
  if (made->served)
    keepServed(std::move(*made->served));
  preparedViews_.erase(made);
  ++preparedGiven_;
  return reply;
}

void Engine::keepServed(ServedPage served) {
  served.document->nextRead = std::move(served.next);
  served.document->servedAt = ++servedPages_;
  served.document->servedRevision = revision_;
}

std::optional<Engine::Reply> Engine::followingRead(const Json &p) {
  const auto etag = p.find("if_none_match");
  if (etag == p.end() || !etag->is_string())
    throw Error("invalid_request",
                "A read that follows names its page with if_none_match");
  // What this worker holds reads in place, a patch the request's own view
  // edits make included: the reply saves the client the read after it.  What
  // it does not hold, the client reads itself.
  if (!holdsPageOf(etag->get_ref<const std::string &>()))
    return std::nullopt;
  if (auto prepared = preparedAnswer("decompile", p))
    return prepared;
  served_.reset();
  Reply reply;
  reply.value = executeImpl("decompile", p, &reply.encoded);
  if (served_)
    keepServed(std::move(*std::exchange(served_, std::nullopt)));
  return reply;
}

std::optional<Engine::Reply> Engine::followingListing(const Json &p) {
  if (!p.is_object() || p.contains("recover_address") ||
      p.contains("complete_anchor_item"))
    return std::nullopt;
  // Where the request left the listing something to read again (names it
  // could not take in place, a function made or deleted), and while the
  // index behind its lines is being built, which leaves what it decoded to
  // be decoded again, the read is the client's own: the request's reply
  // waits for the lines alone, read from what the listing holds.
  if (!listing_ || !listing_->standing() || listing_->indexing())
    return std::nullopt;
  const auto before =
      sizeField(p, "before", 0, ::neverd::limits::worker::kListingMaxPageLines);
  const auto after = sizeField(
      p, "after", ::neverd::limits::worker::kListingPageAfterSizeFieldDefault,
      ::neverd::limits::worker::kListingMaxPageLines);
  if (before + after > ::neverd::limits::worker::kMainThenListingLines)
    return std::nullopt;
  Reply reply;
  reply.value = executeImpl("listing", p, nullptr);
  return reply;
}

Json Engine::listingReply(ListingPage page, const std::string &known,
                          bool deltas, EncodedPayload *encoded) {
  const auto kept =
      known.empty()
          ? keptListingPages_.end()
          : std::find_if(keptListingPages_.begin(), keptListingPages_.end(),
                         [&](const KeptListingPage &listed) {
                           return listed.etag == known;
                         });
  const auto sameLine = [](const auto &a, const auto &b) {
    return a == b || a->text() == b->text();
  };
  const auto answer = [&](JsonWriter &&out) -> Json {
    auto text = std::make_shared<const EncodedJson>(std::move(out));
    if (encoded) {
      *encoded = std::move(text);
      return Json(nullptr);
    }
    return Json::parse(text->text());
  };
  if (kept != keptListingPages_.end()) {
    const auto &before = kept->page;
    if (before.anchor == page.anchor && before.atStart == page.atStart &&
        before.atEnd == page.atEnd && before.generation == page.generation &&
        before.index == page.index &&
        std::equal(before.lines.begin(), before.lines.end(), page.lines.begin(),
                   page.lines.end(), sameLine)) {
      ++listingPagesUnchanged_;
      return {{"etag", known}, {"unchanged", true}};
    }
  }
  const auto etag =
      instanceTag_ + "-listing-" + std::to_string(++listingPageIds_);
  std::optional<JsonWriter> delta;
  if (deltas && kept != keptListingPages_.end()) {
    const auto &before = kept->page;
    const auto &lines = page.lines;
    const auto &old = before.lines;
    std::size_t prefix = 0;
    while (prefix < old.size() && prefix < lines.size() &&
           sameLine(old[prefix], lines[prefix]))
      ++prefix;
    std::size_t suffix = 0;
    while (suffix < old.size() - prefix && suffix < lines.size() - prefix &&
           sameLine(old[old.size() - 1 - suffix],
                    lines[lines.size() - 1 - suffix]))
      ++suffix;
    const auto removed = old.size() - prefix - suffix;
    const auto added = lines.size() - prefix - suffix;
    // Where as many lines came as went between the two ends, each stands for
    // the one in its place: a name read anew changes a line here and a line
    // there, and the stretches between them that read the same are not sent.
    struct Stretch {
      bool same;
      std::size_t from, count;
    };
    std::vector<Stretch> stretches;
    std::size_t sent = added;
    if (removed == added) {
      sent = 0;
      for (std::size_t at = prefix, end = prefix + added; at < end;) {
        const bool same = sameLine(old[at], lines[at]);
        std::size_t next = at + 1;
        while (next < end && sameLine(old[next], lines[next]) == same)
          ++next;
        stretches.push_back({same, at, next - at});
        if (!same)
          sent += next - at;
        at = next;
      }
    }
    // Past half of the page sent again, the page goes whole.
    if (sent * 2 <= lines.size()) {
      delta.emplace();
      auto &out = *delta;
      out.beginObject();
      out.key("base");
      out.string(known);
      out.key("delta");
      out.beginArray();
      const auto set = [&](const char *field, const auto &write) {
        out.beginArray();
        out.string("set");
        out.string(field);
        write();
        out.endArray();
      };
      if (before.anchor != page.anchor)
        set("anchor", [&] { out.number(page.anchor); });
      if (before.atEnd != page.atEnd)
        set("at_end", [&] { out.boolean(page.atEnd); });
      if (before.atStart != page.atStart)
        set("at_start", [&] { out.boolean(page.atStart); });
      if (before.generation != page.generation)
        set("generation", [&] { out.string(page.generation); });
      if (before.index != page.index)
        set("index", [&] { out.value(page.index); });
      if (removed || added) {
        out.beginArray();
        out.string("items");
        out.string("lines");
        out.beginArray();
        const auto run = [&](const char *how, std::size_t count) {
          out.beginArray();
          out.string(how);
          out.number(std::uint64_t(count));
          out.endArray();
        };
        const auto values = [&](const char *how, std::size_t from,
                                std::size_t count) {
          out.beginArray();
          out.string(how);
          out.beginArray();
          for (std::size_t at = from; at < from + count; ++at)
            out.fragment(*lines[at]);
          out.endArray();
          out.endArray();
        };
        if (prefix)
          run("same", prefix);
        if (removed == added) {
          for (const auto &stretch : stretches)
            if (stretch.same)
              run("same", stretch.count);
            else
              values("put", stretch.from, stretch.count);
        } else {
          const auto put = std::min(removed, added);
          if (put)
            values("put", prefix, put);
          if (removed > put)
            run("skip", removed - put);
          if (added > put)
            values("new", prefix + put, added - put);
        }
        if (suffix)
          run("same", suffix);
        out.endArray();
        out.endArray();
      }
      out.endArray();
      out.key("etag");
      out.string(etag);
      out.endObject();
    }
  }
  JsonWriter whole;
  if (!delta) {
    whole.beginObject();
    whole.key("anchor");
    whole.number(page.anchor);
    whole.key("at_end");
    whole.boolean(page.atEnd);
    whole.key("at_start");
    whole.boolean(page.atStart);
    whole.key("etag");
    whole.string(etag);
    whole.key("generation");
    whole.string(page.generation);
    whole.key("index");
    whole.value(page.index);
    whole.key("lines");
    whole.beginArray();
    for (const auto &line : page.lines)
      whole.fragment(*line);
    whole.endArray();
    whole.endObject();
  }
  keptListingPages_.push_back({etag, std::move(page)});
  while (keptListingPages_.size() >
         ::neverd::limits::worker::kEngineMaxKeptListingPages)
    keptListingPages_.pop_front();
  if (delta) {
    ++listingPageDeltas_;
    return answer(std::move(*delta));
  }
  return answer(std::move(whole));
}

void Engine::afterReply(const std::function<bool()> &requestWaiting) {
  writeStoreKeeps();
  prepareFollowingViews(requestWaiting);
  // A client waiting for restore needs its revision to dispatch a refresh.
  // Recheck the queue between warming shared indexes and lifting the entry.
  const auto idle = [&] { return !requestWaiting || !requestWaiting(); };
  if (std::exchange(openingViewWarmup_, false) && idle())
    prepareViews(requestWaiting);
  // A restore changes the project revision. Consume this opening hint behind
  // its reply, after ordinary revision invalidation and before the idle grace
  // for whole-project jobs. A foreground request already queued gets the lane.
  const auto entry = std::exchange(openingSourcePreparation_, std::nullopt);
  if (entry && (summariesDeferred_ || (summaryJob_ && renderAheadRequested_)) &&
      idle()) {
    using PrepareView = int (*)(neverd_session_t, neverd_va_t, const char *);
    static const auto prepare =
        engineSymbol<PrepareView>("neverd_prepare_function_view");
    if (prepare) {
      preparedFunction_.reset();
      textKey_.clear();
      if (prepare(session_, *entry, "source") && idle()) {
        (void)listing().functionAliases();
        // A completed store already serves the opening page. Preparing the
        // graph and names also helps an explicit refresh, which emits it anew.
        if (!summariesDeferred_)
          primeSourcePage(*entry);
      }
    }
  }
}

std::vector<std::shared_ptr<const Engine::NamedView>>
Engine::viewsReadAhead() const {
  // Only an edit views keep through reaches a view a client reads again soon:
  // a comment or a name, whose views are written from what is kept.
  const auto made = viewEditCount_ - viewEditsAtRequest_;
  if (!made || !session_ || !listing_)
    return {};
  std::vector<std::uint64_t> addresses;
  for (auto edit = viewEdits_.end() -
                   static_cast<std::ptrdiff_t>(
                       std::min<std::uint64_t>(made, viewEdits_.size()));
       edit != viewEdits_.end(); ++edit)
    addresses.push_back(edit->address);
  // The documents a client was given a page of with kept_only that the edit
  // reaches by what they read, the last given first.
  std::vector<std::shared_ptr<const NamedView>> reached;
  for (const auto &document : namedViews_) {
    // A page given since the request changed the project (its "then") is
    // the client's already.
    if (!document->servedAt || !document->nextRead.is_object() ||
        document->servedRevision == revision_)
      continue;
    bool reaches = !document->readsKnown;
    for (const auto address : addresses)
      reaches = reaches || std::binary_search(document->reads.begin(),
                                              document->reads.end(), address);
    if (reaches)
      reached.push_back(document);
  }
  // A view the client shows it reads again after each change, so it read those
  // at the revision this edit left; else the one document the edit reaches
  // alone is the one it reads next.  Any other read is the client's to ask.
  std::vector<std::shared_ptr<const NamedView>> shown;
  for (const auto &document : reached)
    if (document->servedRevision == requestRevision_)
      shown.push_back(document);
  if (!shown.empty())
    reached = std::move(shown);
  else if (reached.size() > 1)
    reached.clear();
  std::sort(reached.begin(), reached.end(), [](const auto &a, const auto &b) {
    return a->servedAt > b->servedAt;
  });
  if (reached.size() > ::neverd::limits::worker::kEngineMaxPreparedViews)
    reached.resize(::neverd::limits::worker::kEngineMaxPreparedViews);
  return reached;
}

void Engine::prepareFollowingViews(
    const std::function<bool()> &requestWaiting) {
  if (viewEditCount_ == viewEditsAtRequest_ || !session_ || !listing_)
    return;
  forgetPreparedViews();
  const auto reached = viewsReadAhead();
  const auto revision = revision_;
  const auto generation = listing_->viewGeneration();
  for (const auto &document : reached) {
    if (requestWaiting && requestWaiting())
      break;
    const Json read = document->nextRead;
    try {
      served_.reset();
      EncodedPayload encoded;
      auto answer = executeImpl("decompile", read, &encoded);
      // What the client keeps a page of reads as a page; the page it is given
      // is kept on the document once it is.
      if (!encoded && answer.is_object() && served_) {
        preparedViews_.push_back({read.dump(), std::move(answer),
                                  std::exchange(served_, std::nullopt)});
        ++preparedMade_;
      }
    } catch (const std::exception &) {
      // The read asks for itself.
    }
    served_.reset();
  }
  // Answers read for one state only.
  if (revision_ != revision || !listing_ ||
      listing_->viewGeneration() != generation)
    forgetPreparedViews();
  preparedRevision_ = revision_;
  preparedGeneration_ = listing_ ? listing_->viewGeneration() : 0;
}

void Engine::analyzeBeforeFunctionQueries() {
  const auto arch = folded(ownedString(neverd_session_arch_name(session_)));
  // Those C ABI paths trigger the entire pipeline for VM architectures.
  // Publish its completion and revision explicitly rather than silently
  // mutating the Session under a revision advertised as not analyzed.
  if (arch == "evm" || arch == "sbf")
    analyze();
}

std::optional<std::pair<int, std::uint64_t>>
Engine::resolvedName(const std::string &name) {
  if (const int index = neverd_func_find_by_name(session_, name.c_str());
      index >= 0)
    return std::pair{index, neverd_func_entry(session_, index)};
  if (const auto named = listing().resolveName(name))
    return std::pair{neverd_func_find_by_addr(session_, *named), *named};
  return std::nullopt;
}

namespace {
/// What an edit has queued to write stays out of these, which read the session
/// and the listing alone, or queue their own: the history's steps and the byte
/// patches, which the workbench reads after each edit, are the session's too.
/// Anything else may read the project's files, and sees them written.
bool readsNoProjectFile(std::string_view operation) {
  static constexpr std::string_view Operations[] = {"analysis_virtual_calls",
                                                    "annotation_set",
                                                    "cfg_summary",
                                                    "cfg_viewport",
                                                    "code_edit",
                                                    "decompile",
                                                    "function_edit",
                                                    "function_type",
                                                    "functions",
                                                    "history",
                                                    "item_define",
                                                    "kept_renders",
                                                    "listing",
                                                    "local_types_declare",
                                                    "metadata",
                                                    "prepare_fast_view",
                                                    "prepare_function",
                                                    "names",
                                                    "operand_format",
                                                    "patches",
                                                    "redo",
                                                    "rename",
                                                    "resolve",
                                                    "strings",
                                                    "support_files",
                                                    "undo",
                                                    "xrefs"};
  return std::find(std::begin(Operations), std::end(Operations), operation) !=
         std::end(Operations);
}

/// An undo or redo that commits staged comments ahead of a step they block.
bool commitsStaged(const Json &p) {
  if (!p.is_object() || !p.contains("commit_staged"))
    return false;
  if (!p.at("commit_staged").is_boolean())
    throw Error("invalid_request", "commit_staged must be boolean");
  return p.at("commit_staged").get<bool>();
}

/// A save that commits staged comments ahead of an edit, as that edit commits:
/// on a project opened with write_behind, behind its reply.
bool savesBehind(std::string_view operation, const Json &p) {
  if (operation != "save" || !p.is_object() || !p.contains("write_behind"))
    return false;
  if (!p.at("write_behind").is_boolean())
    throw Error("invalid_request", "write_behind must be boolean");
  return p.at("write_behind").get<bool>();
}
} // namespace

Json Engine::executeImpl(const std::string &operation, const Json &p,
                         EncodedPayload *encoded) {
  if (encoded)
    encoded->reset();
  const bool behindSave = savesBehind(operation, p) && writeBehind_;
  if (history_ && !readsNoProjectFile(operation) && operation != "reload" &&
      operation != "open" && !behindSave &&
      !(operation == "analysis_snapshot" && p.is_object() &&
        p.value("in_memory", false)))
    history_->finishWrites();
  if (operation == "memory_safety_scan") {
    requireLoaded();
    const auto scan = safetyScanFunction();
    if (!scan)
      throw Error("unsupported",
                  "This engine does not support memory-safety scans");
    if (!p.is_object() ||
        (!p.empty() && (p.size() != 1 || !p.contains("analyzer") ||
                        !p.at("analyzer").is_string())))
      throw Error("invalid_request",
                  "memory_safety_scan accepts an optional analyzer");
    const auto analyzer = p.value("analyzer", std::string("both"));
    neverd_scan_options options{};
    options.struct_size = sizeof(options);
    if (analyzer == "audit")
      options.analyzers = NEVERD_SCAN_AUDIT;
    else if (analyzer == "hunt")
      options.analyzers = NEVERD_SCAN_HUNT;
    else if (analyzer != "both")
      throw Error("invalid_request", "analyzer must be both, audit or hunt");
    options.context = &cancelled_;
    options.cancel = cancellationRequested;
    // Preserve the versioned SDK report verbatim, including address spellings.
    return transport::parseBackendJson(
        backendText(scan(session_, &options), false));
  }
  if (operation == "x87_capabilities") {
    if (!p.is_object() || !p.empty())
      throw Error("invalid_request", "x87_capabilities accepts no parameters");
    const auto query = x87CapabilitiesFunction();
    if (!query)
      throw Error("unsupported",
                  "This engine does not report x87 capabilities");
    return backendJson(query(session_), true);
  }
  if (operation == "instruction_help") {
    // What an instruction does, from the engine's built-in reference. It needs
    // no loaded binary when the architecture is named, and no model at all.
    if (!p.is_object())
      throw Error("invalid_request", "instruction_help takes an object");
    const auto query = instructionHelpFunction();
    if (!query)
      throw Error("unsupported",
                  "This engine does not carry the instruction reference");
    const auto mnemonic = stringField(p, "mnemonic");
    if (mnemonic.empty())
      throw Error("invalid_request", "instruction_help needs a mnemonic");
    const auto architecture = stringField(p, "architecture");
    const auto language = stringField(p, "language");
    // The reference's reply is versioned; keep it verbatim.
    return transport::parseBackendJson(backendText(
        query(session_, architecture.empty() ? nullptr : architecture.c_str(),
              mnemonic.c_str(), language.empty() ? nullptr : language.c_str()),
        true));
  }
  // An analysis query whose request carries all it reads (a constraint, an
  // expression, an IR module) needs no image, as instruction_help does not.
  if (const auto *query = binary_tools::findAnalysisQuery(operation);
      query && !query->ReadsImage)
    return analysisQuery(*query, p);
  if (operation == "ir_help") {
    // What a LowIR or MedIR operation does, from the engine's built-in
    // reference. It needs no loaded binary and no model at all. A name asks
    // for one operation or topic; no name asks for the list of them all.
    if (!p.is_object())
      throw Error("invalid_request", "ir_help takes an object");
    const auto query = irHelpFunction();
    const auto listing = irHelpListFunction();
    if (!query || !listing)
      throw Error("unsupported", "This engine does not carry the IR reference");
    const auto name = stringField(p, "name");
    const auto language = stringField(p, "language");
    const char *code = language.empty() ? nullptr : language.c_str();
    // The reference's reply is versioned; keep it verbatim.
    return transport::parseBackendJson(
        backendText(name.empty() ? listing(session_, code)
                                 : query(session_, name.c_str(), code),
                    true));
  }
  if (operation == "support_files") {
    // The files of the C support library a source's `neverd.support` note
    // names, from the engine whose C names them, which a program built from
    // that C links. It needs no loaded binary.
    if (!p.is_object() || p.size() != 1 || !p.contains("names") ||
        !p.at("names").is_array() || p.at("names").empty())
      throw Error("invalid_request", "support_files takes the names of files");
    if (p.at("names").size() > ::neverd::limits::worker::kEngineMaxSupportFiles)
      throw Error(
          "invalid_request",
          "support_files takes at most " +
              std::to_string(::neverd::limits::worker::kEngineMaxSupportFiles) +
              " names");
    const auto query = supportFileFunction();
    if (!query)
      throw Error("unsupported",
                  "This engine does not carry the C support library");
    Json files = Json::array();
    for (const auto &name : p.at("names")) {
      if (!name.is_string())
        throw Error("invalid_request", "support_files takes file names");
      const auto file = name.get<std::string>();
      const char *text = query(file.c_str());
      if (!text)
        throw Error("invalid_request",
                    "The C support library has no file " + file);
      files.push_back({{"name", file}, {"text", ownedString(text)}});
    }
    return {{"files", std::move(files)}};
  }
  if (operation.starts_with("comparison_")) {
    if (!comparison_)
      comparison_ = std::make_unique<ComparisonService>(atomicWrite);
    return comparison_->execute(operation, p, loadProgress_, cancelled_);
  }
  if (operation.starts_with("lineage_")) {
    if (!lineage_)
      lineage_ = std::make_unique<LineageService>(atomicWriteControlled);
    return lineage_->execute(operation, p, loadProgress_, cancelled_);
  }
  if (operation == "analysis_snapshot") {
    auto snapshot = analysisSnapshot();
    // Asked for what it holds (in_memory), an owner whose writes are still on
    // their way says so; a replica takes the state from here.
    if (history_ && history_->writesPending())
      snapshot["written"] = false;
    return snapshot;
  }
  if (operation == "computed_strings_step") {
    requireLoaded();
    if (!p.is_object() || !p.empty())
      throw Error("invalid_request",
                  "computed_strings_step accepts no parameters");
    return computedStringsStep();
  }
  if (operation == "computed_strings") {
    requireLoaded();
    return computedStringsPage(p);
  }
  if (operation == "analysis_restore")
    return restoreAnalysis(p);
  if (operation == "analysis_update_names")
    return updateAnalysisNames(p);
  if (operation == "analysis_virtual_calls") {
    requireLoaded();
    // Derived evidence from a source view accepted at this project revision.
    // The transport checks project_id/expected_revision before reaching here.
    const auto address = parseAddress(p.at("address").get<std::string>());
    listing().setVirtualCalls(address, p.at("virtual_calls"));
    return {{"updated", true}};
  }
  if (operation == "identify") {
    // How each loader would read a file, before it is opened.
    const auto identify = identifyFunction();
    if (!identify)
      throw Error("unsupported", "This engine cannot identify files");
    const auto path =
        stringField(p, "path", {},
                    ::neverd::limits::worker::
                        kEngineExecuteImplIdentifyPathPathStringFieldMax);
    auto result = backendJson(identify(path.c_str()));
    if (result.contains("error"))
      throw Error("invalid_request", result.value("error", std::string()));
    for (auto &row : result["rows"]) {
      if (row.value("loader", "") != "pe" || !row.value("loadable", false))
        continue;
      auto displayName = efiImageDisplayName(
          row.value("processor", std::string()), utf8Path(path));
      if (!displayName.empty())
        row["format_display"] = std::move(displayName);
    }
    identifyProcessors(utf8Path(path), result["rows"]);
    return result;
  }
  if (operation == "pdb_reference") {
    // The PDB a PE names, where a copy of it is, and where to download it,
    // before the PE is opened as after.
    const auto reference =
        engineSymbol<PdbReferenceFunction>("neverd_pdb_reference_json");
    if (!reference)
      throw Error("unsupported", "This engine cannot find PDB files");
    const auto path =
        stringField(p, "path", {},
                    ::neverd::limits::worker::
                        kEngineExecuteImplPdbReferencePathPathStringFieldMax);
    auto result = backendJson(reference(path.c_str(), nullptr));
    if (result.contains("error"))
      throw Error("invalid_request", result.value("error", std::string()));
    return result;
  }
  if (operation == "dwarf_reference") {
    // The DWARF of an ELF or Mach-O image and where it is, before the image
    // is opened as after.
    const auto reference =
        engineSymbol<DwarfReferenceFunction>("neverd_dwarf_reference_json");
    if (!reference)
      throw Error("unsupported", "This engine cannot find DWARF");
    const auto path =
        stringField(p, "path", {},
                    ::neverd::limits::worker::
                        kEngineExecuteImplDwarfReferencePathPathStringFieldMax);
    auto result = backendJson(reference(path.c_str()));
    if (result.contains("error"))
      throw Error("invalid_request", result.value("error", std::string()));
    return result;
  }
  if (operation == "map_reference") {
    // The linker MAP beside an input and how it holds against the image,
    // before the image is opened.
    const auto reference =
        engineSymbol<MapReferenceFunction>("neverd_map_reference_json");
    if (!reference)
      throw Error("unsupported", "This engine cannot find MAP files");
    const auto path =
        stringField(p, "path", {},
                    ::neverd::limits::worker::
                        kEngineExecuteImplMapReferencePathPathStringFieldMax);
    auto result = backendJson(reference(path.c_str()));
    if (result.contains("error"))
      throw Error("invalid_request", result.value("error", std::string()));
    return result;
  }
  if (operation == "symbol_table_reference") {
    // The image's static symbol table and the first names it holds, before
    // the image is opened as after.
    const auto reference = engineSymbol<SymbolTableReferenceFunction>(
        "neverd_symbol_table_reference_json");
    if (!reference)
      throw Error("unsupported", "This engine cannot find symbol tables");
    const auto path = stringField(
        p, "path", {},
        ::neverd::limits::worker::
            kEngineExecuteImplSymbolTableReferencePathPathStringFieldMax);
    auto result = backendJson(reference(path.c_str()));
    if (result.contains("error"))
      throw Error("invalid_request", result.value("error", std::string()));
    return result;
  }
  if (operation == "string_encodings") {
    if (stringEncodings().empty())
      throw Error("unsupported", "The engine finds only ASCII strings");
    return {{"items", stringEncodings()}};
  }
  if (operation == "string_options") {
    if (p.contains("encodings") || p.contains("min_length") ||
        p.contains("preferred")) {
      Json options = Json::object();
      const auto knownEncoding = [](const Json &name) {
        const auto known =
            name.is_string()
                ? std::find_if(stringEncodings().begin(),
                               stringEncodings().end(),
                               [&](const Json &encoding) {
                                 return encoding.value("name", std::string()) ==
                                        name.get<std::string>();
                               })
                : stringEncodings().end();
        if (known == stringEncodings().end())
          throw Error(
              "unsupported_encoding",
              "Unknown string encoding: " +
                  (name.is_string() ? name.get<std::string>() : name.dump()));
        return *known;
      };
      if (p.contains("encodings")) {
        const auto &names = p["encodings"];
        if (!names.is_array() || names.empty() ||
            names.size() > ::neverd::limits::worker::
                               kEngineExecuteImplStringOptionsNamesSizeLimit)
          throw Error("invalid_request",
                      "encodings must be a non-empty array of names");
        for (const auto &name : names)
          knownEncoding(name);
        options["encodings"] = names;
      }
      // The code page that reads a C string first; the engine searches it
      // whether or not the encodings name it.
      if (p.contains("preferred") && !p["preferred"].is_null()) {
        if (!knownEncoding(p["preferred"]).value("legacy", false))
          throw Error("invalid_request",
                      "preferred must name a legacy code page");
        options["preferred"] = p["preferred"];
      }
      if (p.contains("min_length")) {
        const auto &length = p["min_length"];
        if (!length.is_number_integer() || length.get<std::int64_t>() < 1 ||
            length.get<std::int64_t>() >
                ::neverd::limits::worker::kEngineMaxStringMinLength)
          throw Error(
              "invalid_request",
              "min_length must be an integer from 1 to " +
                  std::to_string(
                      ::neverd::limits::worker::kEngineMaxStringMinLength));
        options["min_length"] = length;
      }
      stringOptions_ = options.dump();
      if (listing_)
        listing_->setStringOptions(stringOptions_);
      ++revision_;
    }
    Json current =
        stringOptions_.empty() ? Json::object() : Json::parse(stringOptions_);
    if (!current.contains("encodings")) {
      current["encodings"] = Json::array();
      for (const auto &encoding : stringEncodings())
        if (encoding.value("default", false))
          current["encodings"].push_back(encoding.value("name", std::string()));
    }
    if (!current.contains("min_length"))
      current["min_length"] =
          ::neverd::limits::worker::kEngineDefaultStringMinLength;
    if (!current.contains("preferred"))
      current["preferred"] = nullptr;
    return current;
  }
  if (operation == "contributions")
    return contributions_->listing();
  if (operation == "contribution_register")
    return contributions_->registerFile(stringField(
        p, "path", {},
        ::neverd::limits::worker::
            kEngineExecuteImplContributionRegisterPathStringFieldMax));
  if (operation == "contribution_unregister")
    return contributions_->remove(stringField(
        p, "namespace", {},
        ::neverd::limits::worker::
            kEngineExecuteImplContributionUnregisterNamespaceStringFieldMax));
  if (operation == "contribution_execute") {
    requireLoaded();
    for (auto it = p.begin(); it != p.end(); ++it)
      if (it.key() != "id" && it.key() != "address")
        throw Error("invalid_request",
                    "Contribution execution accepts only id and address");
    const auto id = stringField(
        p, "id", {},
        ::neverd::limits::worker::
            kEngineExecuteImplContributionExecuteIdIdStringFieldMax);
    const auto address = stringField(
        p, "address", hexAddress(neverd_session_entry_addr(session_)),
        ::neverd::limits::worker::
            kEngineExecuteImplContributionExecuteAddressStringFieldMax);
    (void)parseAddress(address);
    const auto query = contributions_->query(id, address);
    return {{"contribution_id", id},
            {"operation", query.at("operation")},
            {"result", execute(query.at("operation").get<std::string>(),
                               query.at("payload"))}};
  }
  if (operation == "open") {
    if (history_)
      history_->settleWrites();
    const auto pathText =
        stringField(p, "path", {},
                    ::neverd::limits::worker::
                        kEngineExecuteImplOpenPathTextPathStringFieldMax);
    if (pathText.empty())
      throw Error("invalid_request", "path is required");
    const auto signatureDirectory =
        stringField(p, "signature_directory", {},
                    ::neverd::limits::worker::
                        kEngineExecuteImplSignaturesLoadPathPathStringFieldMax);
    if (p.contains("plugin_path"))
      throw Error("invalid_request",
                  "choose a registered processor by name, not by path");
    std::error_code ec;
    const auto path = fs::canonical(utf8Path(pathText), ec);
    if (ec || !fs::is_regular_file(path, ec))
      throw Error("load_failed", "Input is not an accessible regular file");
    for (const char *flag :
         {"read_only", "debug_info", "analysis", "warm", "step_discovery",
          "browse_cache", "write_behind", "check_view_changes",
          "initial_render_snapshot", "initial_analysis_snapshot"})
      if (p.contains(flag) && !p[flag].is_boolean())
        throw Error("invalid_request", std::string(flag) + " must be boolean");
    if (p.contains("pdb") && !p.at("pdb").is_object())
      throw Error("invalid_request", "PDB selection must be an object");
    // The user's answer for the PDB the input names: none, which leaves the
    // image without one, or the file to load once the image is.
    const bool pdbDeclined =
        p.contains("pdb") && p.at("pdb").value("mode", Json("")) == "none";
    // The user's answer for the DWARF of an ELF or Mach-O image: none, which
    // leaves the image without it, or the file to read it from once the
    // image is open.
    const auto declines = [&](const char *input) {
      return p.contains(input) && p.at(input).value("mode", Json("")) == "none";
    };
    const auto chooses = [&](const char *input) {
      return p.contains(input) && !declines(input);
    };
    if (p.contains("dwarf") &&
        (!p.at("dwarf").is_object() ||
         (!declines("dwarf") && !p.at("dwarf").contains("path"))))
      throw Error("invalid_request",
                  "DWARF selection is {\"mode\":\"none\"} or a file");
    const bool dwarfDeclined = declines("dwarf");
    const bool dwarfChosen = chooses("dwarf");
    // And for the linker MAP beside the input: none, or the file to load once
    // the image is, checked against it or not.
    if (p.contains("map") &&
        (!p.at("map").is_object() ||
         (!declines("map") &&
          (!p.at("map").contains("path") ||
           (p.at("map").value("mode", Json("checked")) != "checked" &&
            p.at("map").value("mode", Json("checked")) != "unchecked")))))
      throw Error("invalid_request",
                  "MAP selection is {\"mode\":\"none\"} or a file");
    const bool mapDeclined = declines("map");
    const bool mapChosen = chooses("map");
    // And for the image's static symbol table: none, which loads the image
    // as if stripped.
    if (p.contains("symbols") &&
        (!p.at("symbols").is_object() ||
         p.at("symbols").value("mode", Json("")) != "none"))
      throw Error("invalid_request",
                  "Symbol table selection is {\"mode\":\"none\"}");
    const bool symbolsDeclined = p.contains("symbols");
    const bool readOnly = p.value("read_only", false);
    // The loader the load dialog chose when the file names none itself: EVM
    // bytecode, or a binary file with its processor and placement, as the
    // engine's load options spell them.
    std::string chosenLoader;
    if (p.contains("loader")) {
      const std::string loader = stringField(
          p, "loader", {},
          ::neverd::limits::worker::kEngineExecuteImplOpenLoaderStringFieldMax);
      if (loader != "binary" && loader != "evm" && loader != "plugin")
        throw Error("invalid_request",
                    "loader is \"binary\", \"evm\", \"plugin\" or absent");
      if (!loadOptions())
        throw Error("unsupported", "This engine cannot choose a file's loader");
      Json options{{"loader", loader}};
      if (loader == "plugin") {
        options["plugin"] = stringField(p, "plugin", {});
        options["processor"] = stringField(p, "processor", {});
        for (const char *field : {"offset", "entry"})
          if (p.contains(field))
            options[field] = hexAddress(parseAddress(stringField(
                p, field, {},
                ::neverd::limits::worker::
                    kEngineExecuteImplOpenOptionsFieldStringFieldMax)));
        for (const char *field : {"base", "size", "platform"})
          if (p.contains(field))
            throw Error("invalid_request",
                        "processor plugins own their image layout");
      }
      if (loader == "binary") {
        options["processor"] = stringField(
            p, "processor", {},
            ::neverd::limits::worker::
                kEngineExecuteImplOpenOptionsProcessorStringFieldMax);
        // The platform whose conventions the code follows; the engine reads
        // it from the code when absent or "auto".
        if (p.contains("platform"))
          options["platform"] = stringField(
              p, "platform", {},
              ::neverd::limits::worker::
                  kEngineExecuteImplOpenOptionsPlatformStringFieldMax);
        for (const char *field : {"base", "offset", "size", "entry"})
          if (p.contains(field))
            options[field] = hexAddress(parseAddress(stringField(
                p, field, {},
                ::neverd::limits::worker::
                    kEngineExecuteImplOpenOptionsFieldStringFieldMax)));
      }
      chosenLoader = options.dump();
    }
    // What the file's own loader reads: the ARM modes of an image's
    // functions, the member of a static library, by its name or id, or by
    // its position, and the view of a hybrid PE image.
    Json native{{"loader", "auto"}};
    if (p.contains("arm_function_modes")) {
      if (!chosenLoader.empty() || !loadOptions())
        throw Error("invalid_request",
                    "ARM function modes require a native image loader");
      native["arm_function_modes"] = p.at("arm_function_modes");
    }
    if (p.contains("archive_member")) {
      if (!chosenLoader.empty() || !loadOptions())
        throw Error("invalid_request",
                    "archive_member requires a native image loader");
      const auto &member = p.at("archive_member");
      if (member.is_string())
        native["archive_member"] =
            stringField(p, "archive_member", {},
                        ::neverd::limits::worker::
                            kEngineExecuteImplOpenArchiveMemberStringFieldMax);
      else if (member.is_number_unsigned())
        native["archive_member"] = member;
      else
        throw Error("invalid_request", "archive_member is a member's name, "
                                       "id or position");
    }
    if (p.contains(::neverd::coff_loader::kHybridViewKey)) {
      if (!chosenLoader.empty() || !loadOptions())
        throw Error("invalid_request",
                    "hybrid_view requires a native image loader");
      const auto &view = p.at(::neverd::coff_loader::kHybridViewKey);
      if (!view.is_string() || view != ::neverd::coff_loader::kHybridX64View)
        throw Error("invalid_request",
                    "hybrid_view names the view of a hybrid PE image to "
                    "read: x64");
      native[::neverd::coff_loader::kHybridViewKey] = view;
    }
    // The slice of a universal Mach-O file, as its row in identify names it.
    if (p.contains(::neverd::macho_loader::kSliceKey)) {
      if (!chosenLoader.empty() || !loadOptions())
        throw Error("invalid_request",
                    "macho_slice requires a native image loader");
      native[::neverd::macho_loader::kSliceKey] = stringField(
          p, ::neverd::macho_loader::kSliceKey, {},
          ::neverd::limits::worker::
              kEngineExecuteImplOpenArchiveMemberStringFieldMax);
      if (native[::neverd::macho_loader::kSliceKey].get<std::string>().empty())
        throw Error("invalid_request",
                    "macho_slice names a slice of a universal Mach-O file");
    }
    if (native.size() > 1)
      chosenLoader = native.dump();
    auto currentPath =
        utf8Path(ownedString(neverd_session_file_path(session_)));
    const bool reuseLock = !readOnly && lock_ && currentPath == path;
    std::unique_ptr<ProjectLock> nextLock;
    if (!readOnly && !reuseLock)
      nextLock = std::make_unique<ProjectLock>(path);
    std::unique_ptr<void, decltype(&neverd_session_destroy)> next(
        neverd_session_create(), neverd_session_destroy);
    if (!next)
      throw Error("engine_unavailable", "Cannot create NeverD session");
    if (cacheLimits_.analysisBytes) {
      const auto set =
          engineSymbol<decltype(&neverd_session_set_analysis_cache_limit)>(
              "neverd_session_set_analysis_cache_limit");
      if (!set)
        throw Error("unsupported", "This engine cannot limit analysis caches");
      if (!set(next.get(), cacheLimits_.analysisBytes))
        throw Error("invalid_request",
                    ownedString(neverd_last_error(next.get())));
    }
    const auto utf8 = path.u8string();
    const std::string loadPath(utf8.begin(), utf8.end());
    const auto fileSize = fs::file_size(path);
    const auto fileTime = fs::last_write_time(path);
    if (loadProgress_)
      neverd_session_set_load_progress(
          next.get(),
          [](void *User, const char *Phase, unsigned long long Done,
             unsigned long long Total, const char *Detail) {
            auto *Sink = static_cast<LoadProgressSink *>(User);
            if (Sink && *Sink)
              (*Sink)(Phase, Done, Total, Detail);
          },
          &loadProgress_);
    // The load dialog's choices: the debug information beside the input, and
    // idle-time analysis.
    if (!p.value("debug_info", true)) {
      using DebugInfoFunction = void (*)(neverd_session_t, int);
      const auto set = engineSymbol<DebugInfoFunction>(
          "neverd_session_set_debug_info_enabled");
      if (!set)
        throw Error("unsupported",
                    "This engine cannot disable debug information");
      set(next.get(), 0);
    }
    // Searching would load the PDB the user declined, or one the file they
    // chose replaces.
    if (p.contains("pdb")) {
      if (const auto search =
              engineSymbol<PdbSearchFunction>("neverd_session_set_pdb_search"))
        search(next.get(), 0);
      else if (pdbDeclined)
        throw Error("unsupported",
                    "This engine cannot open a PE without its PDB");
    }
    // Reading would load the DWARF the user declined, or one the file they
    // chose replaces.
    if (dwarfDeclined || dwarfChosen) {
      const auto search =
          engineSymbol<DwarfSearchFunction>("neverd_session_set_dwarf_search");
      if (!search)
        throw Error("unsupported",
                    "This engine cannot open an image without its DWARF");
      search(next.get(), 0);
    }
    // The MAP beside the input the user declined or replaced with a file
    // stays unread, and so does one a chosen PDB or DWARF file outranks: the
    // file loads once the image is, and the MAP's names would come first.
    if (const auto search =
            engineSymbol<MapSearchFunction>("neverd_session_set_map_search")) {
      if (mapDeclined || mapChosen || dwarfChosen ||
          (p.contains("pdb") && !pdbDeclined))
        search(next.get(), 0);
    } else if (mapDeclined) {
      throw Error("unsupported",
                  "This engine cannot open an image without its MAP file");
    }
    // Reading would load the symbol table the user declined.
    if (symbolsDeclined) {
      const auto read =
          engineSymbol<SymbolTableFunction>("neverd_session_set_symbol_table");
      if (!read)
        throw Error("unsupported",
                    "This engine cannot open an image without its symbol "
                    "table");
      read(next.get(), 0);
    }
    bool loadProcessors = p.value("loader", "") == "plugin";
    if (chosenLoader.empty()) {
      const auto settings =
          project_files::path(path, project_files::File::Load);
      if (path.extension() == ".nddb")
        loadProcessors = true; // The engine reads the packed selection.
      else if (fs::exists(settings, ec))
        loadProcessors = hasProcessorSelection(settings);
      else if (identifyFunction() && loadOptions()) {
        chosenLoader = automaticProcessor(path, [&] {
          return backendJson(identifyFunction()(loadPath.c_str())).at("rows");
        });
        loadProcessors = !chosenLoader.empty();
      }
    }
    if (!chosenLoader.empty() &&
        loadOptions().set(next.get(), chosenLoader.c_str()) != 0)
      throw Error("invalid_request",
                  ownedString(neverd_last_error(next.get())));
    // A persisted choice only names an ID. It cannot supply a path. Analysis
    // replicas open through this same path, using their own plugin instance.
    if (loadProcessors)
      registerProcessors(next.get());
    Json openingPdb;
    if (p.contains("pdb") && !pdbDeclined && p.value("debug_info", true) &&
        p.value("step_discovery", false)) {
      try {
        openingPdb = openWithPdb(next.get(), loadPath, p.at("pdb"), !readOnly,
                                 p.value("browse_cache", true));
      } catch (const std::exception &) {
        // The normal selection path below reports a stale or invalid PDB
        // while keeping the binary available for browsing.
      }
      if (openingPdb.is_null())
        if (const auto clear =
                engineSymbol<decltype(&neverd_session_set_pdb_path)>(
                    "neverd_session_set_pdb_path"))
          clear(next.get(), nullptr);
    }
    if (openingPdb.is_null() &&
        !neverd_session_load(next.get(), loadPath.c_str()))
      throw Error("load_failed", ownedString(neverd_last_error(next.get())));
    // Compact EFI images can put their headers and code in the same page.
    // Read the file headers before the input stamp check so the label belongs
    // to the same image as this session.
    std::string efiDisplay;
    const auto format = ownedString(neverd_session_format_name(next.get()));
    const bool processorImage = format == "Plugin";
    if (format == "PE")
      efiDisplay = efiImageDisplayName(
          ownedString(neverd_session_arch_name(next.get())), path);
    if (fs::file_size(path) != fileSize ||
        fs::last_write_time(path) != fileTime)
      throw Error(
          "input_changed",
          "Input changed while loading; retry after the writer finishes");
    if (!processorImage)
      loadAnalysisSections(next.get(), path);
    auto nextCodeEdits =
        readCodeEdits(ownedString(neverd_session_file_path(next.get())));
    neverd_session_destroy(session_);
    session_ = next.release();
    projectFolder_.reset();
    debugInfo_.reset();
    codeEdits_ = std::move(nextCodeEdits);
    // A file too large or unreadable is the next project_sync's to report.
    try {
      typeLibraryChoice_ = typeLibrariesOnDisk().value_or(nullptr);
    } catch (const Error &) {
      typeLibraryChoice_ = nullptr;
    }
    if (!reuseLock)
      lock_ = std::move(nextLock);
    readOnly_ = readOnly;
    browseCacheEnabled_ = !processorImage && p.value("browse_cache", true);
    openOptions_ = p;
    for (const char *input :
         {"pdb", "dwarf", "map", "symbols", "initial_render_snapshot",
          "initial_analysis_snapshot", "signature_directory"})
      openOptions_.erase(input);
    signatureInputs_ = Json::array();
    pdbInput_ = nullptr;
    dwarfInput_ = dwarfDeclined ? Json{{"mode", "none"}} : Json(nullptr);
    mapInput_ = mapDeclined ? Json{{"mode", "none"}} : Json(nullptr);
    symbolsInput_ = symbolsDeclined ? Json{{"mode", "none"}} : Json(nullptr);
    pdbDisplayNames_ = Json::array();
    backgroundAnalysis_ = !processorImage && p.value("analysis", true);
    writeBehind_ = p.value("write_behind", false);
    checkViewChanges_ = p.value("check_view_changes", false);
    steppedDiscovery_ = backgroundAnalysis_ && p.value("step_discovery", false);
    // Preparing functions is the last step of idle-time analysis.
    warmFunctions_ = backgroundAnalysis_ && p.value("warm", false);
    restartWarming();
    // A replica's restore asks for the image's call summaries afterwards.
    summaryJob_ = false;
    openingListingPreparation_ = false;
    restartSummaries();
    dirty_ = false;
    sectionsDirty_ = false;
    analyzed_ = false;
    loadedSize_ = fileSize;
    loadedTime_ = fileTime;
    loadedEfiDisplay_ = std::move(efiDisplay);
    history_.reset();
    preparedFunction_.reset();
    newListing();
    invalidate();
    ++revision_;
    projectId_ = "project-" + std::to_string(revision_);
    restoredSnapshot_ = nullptr;
    declaredRender_.reset();
    restoredDebugInputs_ = Json::array();
    Json warnings = Json::array();
    if (ProjectHistory::recoveryPending(path)) {
      try {
        (void)history();
      } catch (const Error &error) {
        warnings.push_back(std::string(error.what()));
      }
    }
    if (neverd_annotations_load(session_) != 0)
      warnings.push_back("Annotations sidecar could not be loaded");
    if (neverd_renames_load(session_) != 0)
      warnings.push_back("Renames sidecar could not be loaded");
    if (!reloadFunctionEdits())
      warnings.push_back("Function edits sidecar could not be loaded");
    if (!reloadDataItems())
      warnings.push_back("Data items sidecar could not be loaded");
    if (!reloadOperandFormats())
      warnings.push_back("Operand formats sidecar could not be loaded");
    // The chosen loader outlives the session, as the project's other
    // sidecars do, so reopening the file reads it the same way.  The writer
    // lock this session holds covers the write.
    if (!chosenLoader.empty() && !readOnly) {
      try {
        atomicWrite(project_files::path(path, project_files::File::Load),
                    sidecarText(backendJson(loadOptions().json(session_))));
        recordProject();
      } catch (const Error &failure) {
        warnings.push_back(std::string("Load options could not be saved: ") +
                           failure.what());
      }
    }
    if (pdbDeclined) {
      pdbInput_ = {{"mode", "none"}};
    } else if (!openingPdb.is_null()) {
      pdbInput_ = std::move(openingPdb);
      ++revision_;
    } else if (p.contains("pdb")) {
      // A saved selection names a file outside the project: one that no
      // longer loads leaves the project open without it, and says why.  A
      // matching PDB proves itself again by its GUID and age; only a PDB the
      // user confirmed without that identity stays bound to its file stamp.
      auto selection = p.at("pdb");
      if (selection.value("mode", Json("verified")) == "verified")
        selection.erase("stamp");
      try {
        execute("pdb_load", selection);
      } catch (const std::exception &failure) {
        warnings.push_back(std::string("The project's PDB was not loaded: ") +
                           failure.what());
      }
    }
    // So do the DWARF and MAP files chosen for it, after its PDB.  A file the
    // engine checks against the image proves itself again; only a MAP the
    // user took unchecked stays bound to its file stamp.
    const std::pair<const char *, const char *> chosen[] = {
        {"dwarf", "The project's DWARF file was not loaded: "},
        {"map", "The project's MAP file was not loaded: "}};
    for (const auto &[input, failed] : chosen) {
      if (!(std::string_view(input) == "dwarf" ? dwarfChosen : mapChosen))
        continue;
      auto selection = p.at(input);
      if (selection.value("mode", Json("checked")) != "unchecked")
        selection.erase("stamp");
      try {
        execute(std::string(input) + "_load", selection);
      } catch (const std::exception &failure) {
        warnings.push_back(std::string(failed) + failure.what());
      }
    }
    // Apply before any view or snapshot is published. Replicas replay the
    // stamped signature input, never the initial directory request.
    Json signatures;
    if (!signatureDirectory.empty()) {
      try {
        if (!fs::is_directory(utf8Path(signatureDirectory), ec))
          throw Error("signature_load_failed",
                      "Directory not found or unreadable");
        signatures = execute("signatures_load",
                             {{"path", signatureDirectory}, {"mode", "auto"}});
      } catch (const std::exception &failure) {
        warnings.push_back("Could not load signatures from " +
                           signatureDirectory + ": " + failure.what());
      }
    }
    if (!processorImage && p.value("prepare_views", false))
      prepareViews();
    auto result = metadata();
    if (!signatures.is_null())
      result["signature_matches"] = signatures.at("byte_matches");
    for (const auto &diagnostic : result.at("loader_diagnostics"))
      warnings.push_back(diagnostic.value("message", std::string()));
    result["warnings"] = warnings;
    // Opening a fully rendered project can start its next source replica while
    // the GUI restores its desktop. A miss takes the usual snapshot read.
    const bool early =
        p.value("initial_analysis_snapshot", false) && steppedDiscovery_;
    if ((early || p.value("initial_render_snapshot", false)) &&
        backgroundAnalysis_ && !readOnly_ &&
        (!history_ || !history_->writesPending())) {
      try {
        if (early || hasOpeningWarmPage()) {
          auto snapshot = analysisSnapshot();
          const auto limit = ::neverd::limits::worker::kOpeningSnapshotMaxBytes;
          if (snapshot.dump().size() <= limit &&
              result.dump().size() <= limit) {
            // Overlap replica startup with browsing without retaining a
            // third image in a stepped SDK discovery job.
            if (!early || (listing_ && listing_->enableInPlaceDiscovery()))
              result[early ? "initial_analysis_snapshot"
                           : "initial_render_snapshot"] = std::move(snapshot);
          }
        }
      } catch (const std::exception &) {
        // Optional preparation must leave a successful open usable. An
        // explicit analysis_snapshot reports changed inputs and size limits.
      }
    }
    return result;
  }
  requireLoaded();
  if (operation == "analysis_sections") {
    const auto query =
        engineSymbol<AnalysisSections>("neverd_analysis_sections_json");
    if (!query)
      throw Error("unsupported",
                  "The engine does not support analysis sections");
    return backendJson(query(session_, 0), true);
  }
  if (operation == "analysis_section_add") {
    requireWriter();
    const auto add =
        engineSymbol<AddAnalysisSection>("neverd_analysis_section_add");
    if (!add)
      throw Error("unsupported",
                  "The engine does not support analysis sections");
    const auto path =
        stringField(p, "path", {},
                    ::neverd::limits::worker::
                        kEngineExecuteImplAnalysisSectionAddPathStringFieldMax);
    std::vector<unsigned char> bytes;
    if (!path.empty()) {
      if (p.contains("data_hex"))
        throw Error("invalid_request",
                    "Choose a file or inline bytes, not both");
      const auto file = utf8Path(path);
      const auto size = fs::file_size(file);
      if (!size || size > MaxAnalysisSectionBytes)
        throw Error("budget_exceeded",
                    "Analysis section file must contain 1 byte to " +
                        std::to_string(MaxAnalysisSectionBytes >> 20) + " MiB");
      std::ifstream input(file, std::ios::binary);
      bytes.resize(static_cast<std::size_t>(size));
      if (!input.read(reinterpret_cast<char *>(bytes.data()),
                      static_cast<std::streamsize>(size)) ||
          input.peek() != std::char_traits<char>::eof())
        throw Error("load_failed",
                    "Analysis section file changed or could not be read");
    } else {
      bytes = sectionBytes(stringField(p, "data_hex", {}, MaxFrameBytes));
    }
    auto description = p;
    description.erase("path");
    description.erase("data_hex");
    if (!add(session_, description.dump().c_str(), bytes.data(), bytes.size()))
      throw Error("invalid_analysis_section", error());
    changedAnalysisSections();
    return metadata();
  }
  if (operation == "analysis_section_remove") {
    requireWriter();
    const auto remove =
        engineSymbol<RemoveAnalysisSection>("neverd_analysis_section_remove");
    if (!remove)
      throw Error("unsupported",
                  "The engine does not support analysis sections");
    const auto name =
        stringField(p, "name", {}, ::neverd::sdk::kMaxAnalysisSectionNameBytes);
    if (!remove(session_, name.c_str()))
      throw Error("invalid_analysis_section", error());
    changedAnalysisSections();
    return metadata();
  }
  if (operation == unwind_query::kOperation) {
    const auto Query = unwind_query::function();
    if (!Query)
      throw Error(unwind_query::kUnsupported, unwind_query::kUnavailable);
    if (!p.is_object() || p.size() != unwind_query::kRequestFieldCount ||
        !p.contains(unwind_query::kAddress))
      throw Error(unwind_query::kInvalidRequest, unwind_query::kInvalidPayload);
    const auto Address = parseAddress(stringField(p, unwind_query::kAddress));
    // Preserve the exact query PC and both source scopes. The shared JSON
    // adapter only canonicalizes hexadecimal spelling for the wire protocol.
    return backendJson(Query(session_, Address), false);
  }
  if (operation == "pdb_inspect" || operation == "pdb_load")
    return pdbFile(p, operation == "pdb_inspect" ? PdbAction::Inspect
                                                 : PdbAction::Load);
  if (operation == "map_inspect" || operation == "map_load") {
    const auto inspect =
        engineSymbol<MapInspectFunction>("neverd_session_inspect_map_json");
    const auto load = engineSymbol<MapLoadFunction>("neverd_session_load_map");
    if (!inspect || !load)
      throw Error("unsupported", "This engine cannot load a selected MAP file");
    const auto path = stringField(
        p, "path", {},
        ::neverd::limits::worker::
            kEngineExecuteImplMapLoadMapInspectPathPathStringFieldMax);
    if (path.empty())
      throw Error("invalid_request", "Select a MAP file first");
    if (!fs::is_regular_file(utf8Path(path)))
      throw Error("map_load_failed",
                  "The selected MAP file is not a regular file");
    const auto stamp = signatureStamp(utf8Path(path));
    if (p.contains("stamp") && p.at("stamp") != stamp)
      throw Error("input_changed",
                  "The selected MAP file changed; select it again");
    const auto text = ownedString(inspect(session_, path.c_str()));
    if (text.empty())
      throw Error("map_load_failed", error());
    auto result = Json::parse(text, nullptr, false);
    if (!result.is_object() || !result.contains("match"))
      throw Error("map_load_failed", "Invalid MAP inspection result");
    result["stamp"] = stamp;
    if (operation == "map_inspect")
      return result;
    const auto mode = stringField(
        p, "mode", "checked",
        ::neverd::limits::worker::
            kEngineExecuteImplMapLoadMapInspectModeModeStringFieldMax);
    if (mode != "checked" && mode != "unchecked")
      throw Error("invalid_request", "MAP mode is checked or unchecked");
    if (mode == "checked" && result.value("match", "") == "mismatch")
      throw Error("map_mismatch", "The MAP file describes another build; "
                                  "confirm loading it unchecked");
    if (!load(session_, path.c_str(), mode == "unchecked" ? 1 : 0))
      throw Error("map_load_failed", error());
    if (signatureStamp(utf8Path(path)) != stamp)
      throw Error("input_changed",
                  "The selected MAP file changed while reading it");
    mapInput_ = {{"path", path}, {"mode", mode}, {"stamp", stamp}};
    resetDebugAnalysis();
    invalidate();
    ++revision_;
    result["mode"] = mode;
    result["loaded"] = true;
    result["function_count"] = neverd_func_count(session_);
    result["debug_info"] = metadata().at("debug_info");
    return result;
  }
  if (operation == "dwarf_load") {
    const auto load =
        engineSymbol<DwarfLoadFunction>("neverd_session_load_dwarf");
    if (!load)
      throw Error("unsupported",
                  "This engine cannot load a selected DWARF file");
    const auto path =
        stringField(p, "path", {},
                    ::neverd::limits::worker::
                        kEngineExecuteImplDwarfLoadPathPathStringFieldMax);
    if (path.empty())
      throw Error("invalid_request", "Select a DWARF file first");
    // A .dSYM bundle is a directory; its DWARF file proves itself by UUID.
    std::error_code ec;
    const bool bundle = fs::is_directory(utf8Path(path), ec);
    if (!bundle && !fs::is_regular_file(utf8Path(path), ec))
      throw Error("dwarf_load_failed",
                  "The selected DWARF file is not a regular file");
    const auto stamp = bundle ? Json() : signatureStamp(utf8Path(path));
    if (p.contains("stamp") && p.at("stamp") != stamp)
      throw Error("input_changed",
                  "The selected DWARF file changed; select it again");
    if (!load(session_, path.c_str()))
      throw Error("dwarf_load_failed", error());
    dwarfInput_ = {{"path", path}, {"stamp", stamp}};
    resetDebugAnalysis();
    invalidate();
    ++revision_;
    return {{"path", path},
            {"stamp", stamp},
            {"loaded", true},
            {"function_count", neverd_func_count(session_)},
            {"debug_info", metadata().at("debug_info")}};
  }
  if (operation == "signatures_load") {
    const auto path =
        stringField(p, "path", {},
                    ::neverd::limits::worker::
                        kEngineExecuteImplSignaturesLoadPathPathStringFieldMax);
    const auto mode =
        stringField(p, "mode", "file",
                    ::neverd::limits::worker::
                        kEngineExecuteImplSignaturesLoadModeModeStringFieldMax);
    if (path.empty() || (mode != "file" && mode != "auto"))
      throw Error("invalid_request",
                  "A signature path and file/auto mode are required");
    const auto stamp = signatureStamp(utf8Path(path));
    const int matches =
        mode == "auto" ? neverd_auto_apply_signatures(session_, path.c_str())
                       : neverd_apply_signature_file(session_, path.c_str());
    if (matches < 0)
      throw Error("signature_load_failed", error());
    signatureInputs_.push_back(
        {{"path", path}, {"mode", mode}, {"stamp", stamp}});
    // This changes analysis evidence only. It is also available on a read-only
    // image and never stages a sidecar edit or modifies the binary.
    analyzed_ = false;
    invalidate();
    ++revision_;
    return {{"loaded", true}, {"byte_matches", matches}};
  }
  if (operation == "kept_renders")
    return keptRendersJson();
  if (operation == "metadata")
    return metadata();
  if (operation == "history") {
    const auto limit = sizeField(
        p, "limit",
        ::neverd::limits::worker::
            kEngineExecuteImplHistoryLimitSizeFieldDefault,
        ::neverd::limits::worker::kEngineExecuteImplHistoryLimitSizeFieldMax);
    if (!limit)
      throw Error("invalid_request", "limit must be at least 1");
    auto page = history().listing(
        sizeField(p, "offset", 0, std::numeric_limits<std::size_t>::max()),
        limit);
    if (p.value("review", false)) {
      page["state_revision"] = reviewRevision();
      for (bool redo : {false, true})
        if (page.at(redo ? "can_redo" : "can_undo") == true) {
          const auto row = history().next(redo);
          if (row.contains("review_id"))
            page[redo ? "next_review" : "last_review"] = {
                {"id", row.at("review_id")},
                {"digest", row.value("review_hash", "")}};
        }
    }
    return page;
  }
  if (operation == "history_reset") {
    requireWriter();
    if (dirty_)
      throw Error("unsaved_changes",
                  "Save or reload staged annotations before resetting history");
    history().reset();
    if (!reloadUserState())
      throw Error("reload_failed",
                  "History was reset but user state could not be reloaded",
                  {{"saved", true}});
    invalidate();
    ++revision_;
    return history().listing(0, 128);
  }
  if (operation == "project_sync") {
    requireWriter();
    // The project's files changed outside this worker, as git pull, another
    // tool or a person changes them: the Session takes them as they are now
    // and its undo history starts there.  Comments staged here stay staged
    // on top of them.  Files this worker wrote itself are no change.
    auto &store = history();
    const bool resetHistory = !store.current();
    bool tables = resetHistory;
    const bool types = localTypesChanged();
    const bool libraries = typeLibrariesChanged();
    std::size_t kept = 0;
    if (resetHistory) {
      const bool checkLoadedTables = !dirty_ && !store.blockedReason().empty();
      std::map<std::uint64_t, std::string> committed, staged;
      if (dirty_) {
        for (const auto &row : store.committedTable("annotations"))
          committed[parseAddress(row.at("addr").get<std::string>())] =
              row.at("text").get<std::string>();
        std::set<std::uint64_t> current;
        for (const auto &row : backendJson(neverd_annotations_json(session_))) {
          const auto address = parseAddress(row.at("addr").get<std::string>());
          const auto text = row.at("text").get<std::string>();
          current.insert(address);
          if (const auto it = committed.find(address);
              it == committed.end() || it->second != text)
            staged[address] = text;
        }
        for (const auto &[address, text] : committed)
          if (!current.contains(address))
            staged[address] = std::string();
      }
      store.reset();
      // A stale undo journal may accompany tables already loaded at open.
      // Compare with the new disk snapshot, including edits since open.
      if (checkLoadedTables)
        tables = !store.matchesLoadedState(loadedHistoryState(store));
      dirty_ = false;
      if (tables && !reloadUserState())
        throw Error("reload_failed",
                    "The project's files changed but could not be loaded",
                    {{"state_changed", true}});
      for (const auto &[address, text] : staged) {
        // A comment the files now hold as staged here needs no save.
        auto before = ownedString(neverd_annotation_get(session_, address));
        if (before == text)
          continue;
        store.stage({{"kind", "annotation"},
                     {"address", hexAddress(address)},
                     {"before", std::move(before)},
                     {"after", text}});
        neverd_annotation_set(session_, address, text.c_str());
        ++kept;
      }
      dirty_ = kept != 0 || sectionsDirty_;
    }
    // The history holds the declarations too: a change of them is a change
    // of its tables, which reloadUserState read.
    if (types && !tables) {
      static const auto load =
          engineSymbol<SessionLoadFunction>("neverd_type_declarations_load");
      if (load(session_) != 0)
        throw Error("load_failed", error(), {{"state_changed", tables}});
    }
    // The type libraries are no history's: the engine reads them again.
    if (libraries) {
      static const auto load =
          engineSymbol<SessionLoadFunction>("neverd_type_libraries_load");
      if (load(session_) != 0)
        throw Error("load_failed", error(), {{"state_changed", tables}});
      typeLibraryChoice_ = typeLibrariesOnDisk().value_or(nullptr);
    }
    if (types || libraries) {
      analyzed_ = false;
      preparedFunction_.reset();
    }
    if (tables || types || libraries) {
      invalidate();
      ++revision_;
    }
    Json result = {{"changed", resetHistory || types || libraries},
                   {"tables", tables},
                   {"local_types", types},
                   {"type_libraries", libraries},
                   {"comments_kept", kept},
                   {"dirty", dirty_}};
    if (resetHistory && !tables && !types && !libraries)
      result["history_only"] = true;
    return result;
  }
  if (operation == "undo" || operation == "redo") {
    requireWriter();
    auto &store = history();
    const bool redo = operation == "redo";
    const bool commitStaged = commitsStaged(p);
    // The reply's page of the history, as history pages it: the workbench
    // reads its counts alone.
    const auto limit = sizeField(
        p, "limit",
        ::neverd::limits::worker::
            kEngineExecuteImplHistoryLimitSizeFieldDefault,
        ::neverd::limits::worker::kEngineExecuteImplHistoryLimitSizeFieldMax);
    if (!limit)
      throw Error("invalid_request", "limit must be at least 1");
    const auto command = store.next(redo);
    if (p.contains("review_id")) {
      if (redo || commitStaged || command.at("kind") != "rename" ||
          !command.contains("review_id") ||
          command.at("review_id") != stringField(p, "review_id") ||
          reviewRevision() != stringField(p, "state_revision"))
        throw Error("stale_project",
                    "The reviewed rename is not the latest edit");
    }
    const auto value = command.at(redo ? "after" : "before");
    const auto address = parseAddress(command.at("address").get<std::string>());
    const std::string kind = command.at("kind").get<std::string>();
    std::string numberRepresentation;
    if (kind == "code" && !command.contains("rows"))
      numberRepresentation = CodeEdits::numberRepresentation(
          command.at("before"), command.at("after"));
    // A step the session takes in place takes its table's rows alone, as the
    // edit took them, and writes them as the project writes edits; any other
    // reads every table again from the files once they are written.
    bool inPlace = false;
    if (kind == "annotation") {
      store.advance(redo);
      neverd_annotation_set(session_, address,
                            value.get_ref<const std::string &>().c_str());
      dirty_ = true;
    } else {
      // Staged comments block any other step, unless the request commits
      // them first, as a save written behind its reply does.
      if (dirty_ && !commitStaged)
        throw Error("unsaved_changes",
                    "Save or reload staged annotations before undoing a "
                    "rename or a function edit");
      if (dirty_) {
        auto annotations = backendJson(neverd_annotations_json(session_));
        saveAnalysisSections();
        sectionsDirty_ = false;
        persistTableEdit(store, "annotations", std::move(annotations));
        dirty_ = false;
      }
      // Replay only the changed rows. Patch handles retain immutable values
      // across checkpoints; other edits keep their existing JSON path.
      Json changes = command.value("rows", Json::array());
      changes.push_back(command);
      const auto replay = [&](auto &rows, auto key, auto own) {
        for (const auto &change : changes) {
          const auto at = parseAddress(change.at("address").get<std::string>());
          const auto position = std::lower_bound(
              rows.begin(), rows.end(), at, [&](const auto &row, auto address) {
                return key(row) < address;
              });
          const bool present = position != rows.end() && key(*position) == at;
          const auto &side = change.at(redo ? "after" : "before");
          if (side.is_null()) {
            if (present)
              rows.erase(position);
          } else if (present)
            *position = own(side);
          else
            rows.insert(position, own(side));
        }
      };
      const bool patch = kind == "patch";
      const std::string table = ProjectHistory::tableOfKind(kind);
      const bool byRow = ProjectHistory::keepsRows(table);
      Json rows;
      ProjectHistory::PatchRows patches;
      if (byRow) {
        patches = store.committedRows(table);
        replay(
            patches, [](const auto &row) { return row->address(); },
            [&](const Json &side) {
              return ProjectHistory::tableRow(table, side);
            });
      } else {
        rows = store.committedTable(table);
        replay(
            rows,
            [](const Json &row) {
              return parseAddress(
                  row.at("addr").get_ref<const std::string &>());
            },
            [](const Json &row) { return row; });
      }
      // The step's rows on either side.
      const Json &before = command.at(redo ? "before" : "after");
      const Json &after = command.at(redo ? "after" : "before");
      using RenameTake = int (*)(neverd_session_t, neverd_va_t, const char *);
      static const auto take = engineSymbol<RenameTake>("neverd_rename_take");
      inPlace = (kind == "rename" && take && !command.contains("rows")) ||
                kind == "item" || kind == "operand" || kind == "code" ||
                kind == "function";
      // What analysis reads of a function decides which views its step
      // reaches, as the edit's did.
      const auto rowRead = [&](const Json &row, bool declarations) {
        return functionRowsRead(
            row.is_null() ? Json::array() : Json::array({row}), declarations);
      };
      const auto stateOf = [](const Json &row) {
        return row.is_object() ? row.value("state", Json()) : Json();
      };
      const auto analysisReads = [this]() -> std::optional<Json> {
        try {
          return userFactsAnalysisReads();
        } catch (const std::exception &) {
          // Every view reads anew.
        }
        return std::nullopt;
      };
      const bool function = kind == "function";
      if (inPlace && (kind == "rename" || kind == "item" || function))
        settleNamedViews();
      const bool stated = function && stateOf(before) == stateOf(after);
      const bool noted =
          stated && rowRead(before, true) == rowRead(after, true);
      const bool reaches = function && (!stated || rowRead(before, false) !=
                                                       rowRead(after, false));
      const auto readBefore =
          function && !reaches && !noted && rendersSayTheirReads()
              ? analysisReads()
              : std::nullopt;
      const auto checkpoint = store;
      store.advance(redo);
      try {
        if (patch)
          store.persistPatches(std::move(patches));
        else if (byRow && inPlace && writeBehind_ && !p.contains("review_id"))
          store.persistRowsLater(table, std::move(patches));
        else if (byRow)
          store.persistRows(table, std::move(patches));
        else if (inPlace)
          persistTableEdit(store, table, std::move(rows));
        else
          store.persistTable(table, std::move(rows));
      } catch (...) {
        store = checkpoint;
        throw;
      }
      if (!inPlace) {
        if (!reloadUserState(patch))
          throw Error("reload_failed",
                      "History operation was saved but cannot be reloaded",
                      {{"saved", true}});
      } else if (kind == "rename") {
        const auto taken = takeName(address, before, after);
        ++revision_;
        if (taken != NameTaken::Again)
          namedViewsTakeRevision(taken == NameTaken::Data);
      } else {
        // The engine takes the rows the history now holds, or where it cannot
        // reads them from the files once those are written.
        const Json &committed = store.committedTable(table);
        const bool taken = kind == "item" ? restoreDataItems(committed)
                           : kind == "operand"
                               ? restoreOperandFormats(committed)
                           : function ? restoreFunctionEdits(committed)
                                      : true;
        if (kind == "code")
          codeEdits_ = committed;
        if (!taken) {
          catchUpWrites();
          if (!(kind == "item"      ? reloadDataItems()
                : kind == "operand" ? reloadOperandFormats()
                                    : reloadFunctionEdits()))
            throw Error("reload_failed",
                        "History operation was saved but cannot be reloaded",
                        {{"saved", true}});
        }
        if (kind == "item") {
          // Items over bytes no string or code holds stay where they are.
          const bool itemsInPlace =
              listing_ && listing_->dataItemsChanged(&committed);
          if (itemsInPlace)
            dataItemsChanged();
          else
            namesChanged();
          ++revision_;
          if (itemsInPlace)
            namedViewsTakeRevision(true);
        } else if (kind == "operand") {
          // Reading the formats again shows them already.
          if (taken)
            operandFormatsChanged();
          ++revision_;
        } else if (function) {
          bool viewsReadIt = false;
          if (reaches) {
            functionsChanged();
          } else if (!noted) {
            const auto readAfter = readBefore ? analysisReads() : std::nullopt;
            viewsReadIt = readAfter && *readAfter == *readBefore;
            if (viewsReadIt)
              keepNamedViewsThrough(address, {}, true);
            declarationsChanged(viewsReadIt);
          }
          ++revision_;
          if (noted || viewsReadIt)
            namedViewsTakeRevision(true);
        } else if (!numberRepresentation.empty()) {
          sourceDisplayChanged(hexAddress(address) + ":" +
                               numberRepresentation + ":");
        } else {
          invalidate();
          ++revision_;
        }
      }
    }
    if (!inPlace) {
      // Reloading operand formats shows them already, and names and data
      // items leave the string scan as it is; a function edit changes what
      // the listing lays out.
      if (kind == "rename" || kind == "item")
        namesChanged();
      else if (kind == "annotation")
        commentsChanged();
      else if (kind != "operand")
        invalidate();
      ++revision_;
    }
    auto result = store.listing(0, limit);
    result["dirty"] = dirty_;
    result["saved"] = !dirty_;
    result["address"] = hexAddress(ProjectHistory::displayAddress(command));
    if (!numberRepresentation.empty())
      result["number_representation"] = numberRepresentation;
    return result;
  }
  if (operation == "analyze") {
    analyze();
    return metadata();
  }
  if (operation == "prepare_call_summaries") {
    if (!p.is_object() || !p.empty())
      throw Error("invalid_request",
                  "prepare_call_summaries accepts no parameters");
    requireLoaded();
    return prepareCallSummaries();
  }
  if (operation == "functions" || operation == "resolve" ||
      operation == "disasm")
    analyzeBeforeFunctionQueries();
  if (operation == "functions") {
    const auto limit = sizeField(
        p, "limit",
        ::neverd::limits::worker::
            kEngineExecuteImplFunctionsLimitSizeFieldDefault,
        ::neverd::limits::worker::kEngineExecuteImplFunctionsLimitSizeFieldMax);
    if (!limit)
      throw Error("invalid_request", "limit must be at least 1");
    const auto filter = folded(stringField(p, "filter"));
    const auto sort =
        stringField(p, "sort", p.contains("from") ? "address" : "",
                    ::neverd::limits::worker::
                        kEngineExecuteImplFunctionsSortSortStringFieldMax);
    const bool descending = p.value("descending", false);
    constexpr auto MaxSize = std::numeric_limits<std::size_t>::max();
    const auto minSize = sizeField(p, "min_size", 0, MaxSize);
    const auto maxSize = sizeField(p, "max_size", MaxSize, MaxSize);
    const auto category = stringField(p, "category");
    if (minSize > maxSize)
      throw Error("invalid_request", "Minimum function size exceeds maximum");
    if (!category.empty() && category != "regular" && category != "library" &&
        category != "thunk" && category != "exported")
      throw Error("invalid_request", "Unknown function category");
    if (p.contains("from") && sort != "address")
      throw Error("invalid_request",
                  "Function navigation requires address order");
    auto &listingView = listing();
    const auto publish = [&](const Json &row) {
      const auto address = parseAddress(row["address"].get<std::string>());
      // The engine's identity (linkage and demangled names) under the
      // workbench's display name.
      auto item = backendJson(neverd_resolve_addr(session_, address), false);
      if (!item.is_object())
        item = Json::object();
      const bool renamed = row.contains("engine_name");
      for (const auto &[field, value] : row.items())
        if (field != "demangled_name")
          item[field] = value;
      // A name the workbench gave reads demangled, as the engine's do.
      if (renamed || !item.contains("display_name"))
        item["display_name"] = row.value("demangled_name", row["name"]);
      return item;
    };
    Listing::FunctionWindowRequest request;
    request.filter = filter;
    request.sort = sort;
    request.descending = descending;
    request.hasFrom = p.contains("from");
    if (request.hasFrom)
      request.from = parseAddress(stringField(p, "from"));
    request.hasSeek = p.contains("seek_address");
    if (request.hasSeek)
      request.seek = parseAddress(stringField(p, "seek_address"));
    request.offset =
        sizeField(p, "offset", 0, std::numeric_limits<std::size_t>::max());
    request.limit = limit;
    Listing::FunctionWindow window;
    // Address windows cover an unfiltered catalog. Keep size and category
    // predicates on the row-filtering path, including the opening request.
    const auto windowStatus =
        minSize || maxSize != MaxSize || !category.empty()
            ? Listing::FunctionWindowStatus::FitsIndex
            : listingView.functionWindow(request, window,
                                         {loadProgress_, cancelled_});
    if (windowStatus == Listing::FunctionWindowStatus::Served) {
      Json items = Json::array();
      for (const auto &row : window.rows)
        items.push_back(publish(row));
      const auto offset = window.offset;
      const auto total = window.total;
      const bool complete = offset >= total || items.size() >= total - offset;
      const auto nextOffset = offset + items.size();
      Json result{{"items", std::move(items)},
                  {"offset", offset},
                  {"total", total},
                  {"complete", complete},
                  {"next_offset", complete ? Json(nullptr) : Json(nextOffset)}};
      if (window.selectedIndex) {
        result["selected_index"] = *window.selectedIndex;
        result["selected_address"] = hexAddress(*window.selectedAddress);
      }
      return result;
    }
    const auto &rows = listingView.functionRows();
    std::string key = filter;
    key += '\0';
    key += sort;
    key += '\0';
    key += descending ? 'd' : 'a';
    key += '\0';
    key += category + ':' + std::to_string(minSize) + ':' +
           std::to_string(maxSize);
    key += '\0';
    key += std::to_string(listingView.generation());
    if (key != functionOrderKey_) {
      functionOrder_.clear();
      for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto &row = rows[i];
        const auto size = row.value("size", std::uint64_t{0});
        if (size < minSize || size > maxSize)
          continue;
        if (!category.empty()) {
          const bool accepted =
              category == "regular"
                  ? !row.value("library", false) && !row.value("thunk", false)
                  : row.value(category, false);
          if (!accepted)
            continue;
        }
        // The filter matches the name, the engine's name, the name as it
        // reads demangled or the address.
        const auto matches = [&](const char *field) {
          return folded(row.value(field, std::string())).find(filter) !=
                 std::string::npos;
        };
        if (filter.empty() || matches("name") || matches("engine_name") ||
            matches("demangled_name") ||
            row.value("address", std::string()).find(filter) !=
                std::string::npos)
          functionOrder_.push_back(i);
      }
      if (!sort.empty() && p.contains("sort")) {
        std::vector<std::pair<TableSortKey, std::size_t>> keyed;
        keyed.reserve(functionOrder_.size());
        for (const auto i : functionOrder_) {
          // The old synthetic index field replaced any row field of this name.
          auto key = sort == "\x01index" ? TableSortKey{i, {}}
                                         : tableValueSortKey(rows[i], sort);
          keyed.emplace_back(std::move(key), i);
        }
        std::stable_sort(
            keyed.begin(), keyed.end(), [&](const auto &a, const auto &b) {
              return descending ? b.first < a.first : a.first < b.first;
            });
        for (std::size_t i = 0; i < keyed.size(); ++i)
          functionOrder_[i] = keyed[i].second;
      }
      functionOrderKey_ = std::move(key);
    }
    auto first = functionOrder_.begin();
    if (p.contains("from")) {
      const auto from = parseAddress(stringField(p, "from"));
      first = std::upper_bound(
          first, functionOrder_.end(), from,
          [&](std::uint64_t address, std::size_t index) {
            const auto candidate =
                parseAddress(rows[index]["address"].get<std::string>());
            return descending ? address > candidate : address < candidate;
          });
    }
    const auto start = std::size_t(first - functionOrder_.begin());
    const auto total = functionOrder_.size() - start;
    const auto position = tablePagePosition(
        p, total, limit,
        [&](std::size_t index) -> std::optional<TableRowRange> {
          return TableRowRange{
              parseAddress(rows[functionOrder_[start + index]]["address"]
                               .get<std::string>())};
        });
    const auto offset = position.offset;
    Json items = Json::array();
    for (auto i = std::min(offset, total); i < total && items.size() < limit;
         ++i) {
      items.push_back(publish(rows[functionOrder_[start + i]]));
    }
    const bool complete = offset >= total || items.size() >= total - offset;
    Json result{{"items", items},
                {"offset", offset},
                {"total", total},
                {"complete", complete},
                {"next_offset",
                 complete ? Json(nullptr) : Json(offset + items.size())}};
    position.annotate(result);
    return result;
  }
  if (operation == "resolve") {
    const auto query = stringField(p, "query");
    if (query.empty())
      throw Error("invalid_request", "query is required");
    if (p.contains("address_only") && !p.at("address_only").is_boolean())
      throw Error("invalid_request", "address_only must be a boolean");
    int index = -1;
    std::uint64_t address = 0;
    if (query.starts_with("0x") || query.starts_with("0X")) {
      address = parseAddress(query);
    } else if (const auto named = resolvedName(query)) {
      std::tie(index, address) = *named;
    } else {
      // Digits alone are a name here. Say so, because a caller who meant an
      // address would otherwise look for the fault in the address.
      const bool digits =
          std::all_of(query.begin(), query.end(),
                      [](unsigned char c) { return std::isxdigit(c) != 0; });
      throw Error("not_found",
                  digits ? "No function or name matches that symbol. An "
                           "address starts with 0x."
                         : "No function or name matches that symbol");
    }
    if (p.value("address_only", false))
      return {{"address", hexAddress(address)}};
    // A listing symbol can precede discovery of its function. Use the
    // same ownership lookup as the numeric query before reporting the
    // reviewed name; a later reread must not discover a different owner.
    if (index < 0)
      index = functionIndex(address);
    auto result =
        index < 0
            ? Json::object()
            : backendJson(neverd_resolve_addr(
                              session_, neverd_func_entry(session_, index)),
                          false);
    result["address"] = hexAddress(address);
    result["function_address"] =
        index < 0 ? Json(nullptr)
                  : Json(hexAddress(neverd_func_entry(session_, index)));
    std::string name = index < 0
                           ? std::string()
                           : ownedString(neverd_func_name(session_, index));
    // The workbench name of a function the engine leaves generic.
    if (const auto &aliases = listing().functionAliases();
        aliases.contains(name))
      name = aliases.at(name);
    result["name"] = std::move(name);
    // The name of the address itself, which a rename starts from.
    result["address_name"] = listing().nameAt(address);
    result["comment"] = ownedString(neverd_annotation_get(session_, address));
    result["import"] = listing().isImport(address);
    return result;
  }
  if (operation == "local_types_declare" || operation == "local_types_forget") {
    requireWriter();
    if (!declaresLocalTypes())
      throw Error("unsupported", "This engine cannot declare local types");
    // A declaration commits at once, as a rename does, over saved comments,
    // into a history that holds the declarations as they stand before it.
    if (dirty_)
      throw Error("unsaved_changes",
                  "Save or reload staged annotations before declaring types");
    history().requireUsable();
    static const auto declare =
        engineSymbol<LocalTypeFunction>("neverd_local_types_declare");
    static const auto forget =
        engineSymbol<LocalTypeNamesFunction>("neverd_local_types_forget");
    static const auto load =
        engineSymbol<SessionLoadFunction>("neverd_type_declarations_load");
    std::string reply;
    // The Session's declarations before this one are those the history
    // committed: what the stores are kept under moves by them alone, and the
    // names it gives them are read behind the reply (settleStoreKeep).
    std::shared_ptr<const Json> typesBefore;
    bool typesTaken = false;
    if (operation == "local_types_declare") {
      settleNamedViews();
      settleStoreKeep();
      typesBefore = history_->committedTableHeld("types");
      const auto source =
          stringField(p, "source", {},
                      ::neverd::limits::worker::kEngineMaxDeclarationBytes);
      const Json options{
          {"language",
           stringField(
               p, "language", "c",
               ::neverd::limits::worker::
                   kEngineExecuteImplLocalTypesForgetLocalTypesDeclareOptionsLanguageStringFieldMax)}};
      reply = ownedString(
          declare(session_, source.c_str(), options.dump().c_str()));
    } else {
      const auto names = p.value("names", Json());
      if (!names.is_array() || names.empty() ||
          names.size() >
              ::neverd::limits::worker::
                  kEngineExecuteImplLocalTypesForgetLocalTypesDeclareNamesSizeLimit)
        throw Error("invalid_request", "Name the types to remove in a list");
      reply = ownedString(forget(session_, names.dump().c_str()));
    }
    if (reply.empty())
      throw Error("local_types_failed", error());
    Json result;
    try {
      result = Json::parse(reply);
    } catch (const Json::exception &) {
      throw Error("engine_error", "Engine returned malformed JSON");
    }
    // The project keeps what the user declared at once, as a rename, and
    // undo takes it away again: the declaration after the last.  The
    // sidecar unchanged, so are the types.
    if (result.value("problems", Json::array()).empty()) {
      auto &store = *history_;
      const auto checkpoint = store;
      try {
        // The history's rows, which were the Session's, and the one this
        // declaration added; a forget lists them all again.
        Json declared =
            operation == "local_types_declare"
                ? typeDeclarationRowsAfter(store.committedTable("types"))
                : typeDeclarationRows();
        if (declared.empty())
          throw Error("engine_error", "Engine kept no declaration");
        store.stage({{"kind", "types"},
                     {"address", hexAddress(declared.size() - 1)},
                     {"before", nullptr},
                     {"after", declared.back()}});
        persistTableEdit(store, "types", std::move(declared));
        typesTaken = true;
      } catch (...) {
        store = checkpoint;
        // The declarations the files hold once the writes queued before this
        // edit are done.
        catchUpWrites();
        (void)load(session_);
        throw;
      }
    }
    // Types nothing has read: what is kept of the project holds for it now,
    // where no code edit spells their names.
    const auto codeEdits = codeEdits_.dump();
    const auto types = result.value("types", Json::array());
    if (result.value("unread", false) &&
        std::none_of(types.begin(), types.end(), [&](const Json &name) {
          return codeEdits.find(name.get<std::string>()) != std::string::npos;
        })) {
      // Of what the stores are kept under, only the declarations moved
      // (analysisSnapshot's declared_types): the names after read the rest as
      // the names before did, and both are read once the reply is sent.
      if (typesBefore)
        storeKeepWaiting_ = StoreKeepWaiting{
            typesBefore,
            typesTaken ? history_->committedTableHeld("types") : nullptr};
      else
        keepStoresFor(StoreNames{});
      ++revision_;
      namedViewsTakeRevision(false);
      return result;
    }
    // Structure offsets name the members of the types as they are now.
    if (result.value("problems", Json::array()).empty()) {
      operandFormatsChanged();
      namesChanged();
      if (!result.value("decompilation", false))
        ++revision_;
    }
    // A prototype the decompiler reads, or a type it names, changed: the
    // engine let its analysis go, as loading signatures does, and every view
    // reads anew.
    if (result.value("decompilation", false)) {
      analyzed_ = false;
      preparedFunction_.reset();
      invalidate();
      ++revision_;
    }
    return result;
  }
  if (operation == "local_types_fit") {
    if (!fitsLocalTypes())
      throw Error("unsupported", "This engine cannot fit local types to code");
    // The request the C API reads: the search, and what the code does
    // through the pointer, the instruction's at "address" in "function"
    // among them.
    Json request = Json::object();
    for (const char *key : {"text", "spelling"})
      if (p.contains(key))
        request[key] = stringField(
            p, key, {},
            ::neverd::limits::worker::
                kEngineExecuteImplLocalTypesFitRequestKeyKeyStringFieldMax);
    for (const char *key : {"records", "shifts"})
      if (p.contains(key)) {
        if (!p.at(key).is_boolean())
          throw Error("invalid_request",
                      std::string(key) + " must be true or false");
        request[key] = p.at(key);
      }
    if (p.contains("limit"))
      request["limit"] = sizeField(
          p, "limit",
          ::neverd::limits::worker::
              kEngineExecuteImplLocalTypesFitRequestLimitSizeFieldDefault,
          ::neverd::limits::worker::
              kEngineExecuteImplLocalTypesFitRequestLimitSizeFieldMax);
    if (p.contains("accesses")) {
      const auto &accesses = p.at("accesses");
      if (!accesses.is_array() ||
          accesses.size() >
              ::neverd::limits::worker::
                  kEngineExecuteImplLocalTypesFitAccessesSizeLimit)
        throw Error("invalid_request",
                    "accesses must be a list of at most 4096 accesses");
      request["accesses"] = accesses;
    }
    // The operand a structure offset would change: a displacement is a
    // pointer's, whose accesses the engine reads in the function; a number
    // is an offset by itself.
    std::optional<std::size_t> operand;
    std::optional<Json> own;
    std::string base;
    if (p.contains("address") && p.contains("parameter"))
      throw Error("invalid_request",
                  "A fit follows an instruction's pointer or a parameter, "
                  "not both");
    if (p.contains("parameter")) {
      request["function"] = hexAddress(parseAddress(stringField(
          p, "function", {},
          ::neverd::limits::worker::
              kEngineExecuteImplLocalTypesFitRequestFunctionStringFieldMax)));
      request["target"] = {{"parameter", sizeField(p, "parameter", 0, 255)}};
    }
    if (p.contains("address")) {
      const auto address = parseAddress(stringField(p, "address"));
      std::optional<std::int64_t> number;
      operand = listing().structOperand(
          address,
          p.contains("operand")
              ? std::optional<std::size_t>(sizeField(
                    p, "operand", 0,
                    ::neverd::limits::worker::
                        kEngineExecuteImplLocalTypesFitOperandSizeFieldMax))
              : std::nullopt,
          &number);
      if (!operand)
        throw Error("invalid_request",
                    "The instruction at " + hexAddress(address) +
                        " has no number or displacement from a register to "
                        "show as a structure offset");
      if (number) {
        if (!request.contains("accesses"))
          request["accesses"] = Json::array();
        request["accesses"].push_back(
            {{"offset", *number}, {"size", 0}, {"use", "address"}});
      } else if (const auto access = listing().ownAccess(address, *operand)) {
        // The engine follows no SBF pointer: the instruction's own access is
        // the one a member must hold.
        own = Json{{"offset", access->offset},
                   {"size", access->bytes},
                   {"use", access->write ? "write" : "read"}};
        if (!request.contains("accesses"))
          request["accesses"] = Json::array();
        request["accesses"].push_back(*own);
        (*own)["address"] = hexAddress(address);
        base = access->base;
      } else {
        request["function"] = hexAddress(parseAddress(stringField(
            p, "function", {},
            ::neverd::limits::worker::
                kEngineExecuteImplLocalTypesFitRequestFunctionStringFieldMax)));
        request["target"] = {{"address", hexAddress(address)}};
      }
    }
    const auto fit =
        engineSymbol<LocalTypesFunction>("neverd_local_types_fit_json");
    const auto reply = ownedString(fit(session_, request.dump().c_str()));
    if (reply.empty())
      throw Error("local_types_failed", error());
    Json result;
    try {
      result = Json::parse(reply);
    } catch (const Json::exception &) {
      throw Error("engine_error", "Engine returned malformed JSON");
    }
    if (operand)
      result["operand"] = *operand;
    if (own)
      result["target"] = {{"base", base}, {"accesses", Json::array({*own})}};
    // How the listing writes the operand the fit would change.
    if (const auto syntax = listing().operandSyntax(); !syntax.empty())
      result["syntax"] = std::string(syntax);
    return result;
  }
  if (operation == "prepare_fast_view") {
    // The whole program's fast pseudocode, read now so that no page of it
    // waits for that read; its pages are paged from what the engine kept.
    requireLoaded();
    static const auto prepare =
        engineSymbol<SessionLoadFunction>("neverd_prepare_fast_view");
    if (!prepare)
      throw Error("unsupported", "This engine has no fast pseudocode");
    if (!prepare(session_))
      throw Error("unavailable", error().empty()
                                     ? std::string("No fast pseudocode")
                                     : error());
    return {{"prepared", true}};
  }
  if (operation == "type_libraries" || operation == "type_libraries_set") {
    if (!choosesTypeLibraries())
      throw Error("unsupported", "This engine chooses no type libraries");
    const auto reply = [this](const std::string &text) {
      if (text.empty())
        throw Error("type_libraries_failed", error());
      try {
        return Json::parse(text);
      } catch (const Json::exception &) {
        throw Error("engine_error", "Engine returned malformed JSON");
      }
    };
    if (operation == "type_libraries") {
      static const auto list =
          engineSymbol<SessionJsonFunction>("neverd_type_libraries_json");
      return reply(ownedString(list(session_)));
    }
    requireWriter();
    // The libraries joined beyond the image's own and those left out, by
    // name: the engine keeps them in libraries.json, outside the history.
    Json choice = {{"added", Json::array()}, {"removed", Json::array()}};
    for (const char *key : {"added", "removed"})
      if (p.contains(key)) {
        if (!p.at(key).is_array() ||
            p.at(key).size() >
                ::neverd::limits::worker::
                    kEngineExecuteImplTypeLibrariesSetTypeLibrariesPAtKeySizeLimit)
          throw Error("invalid_request",
                      std::string(key) + " must be an array of names");
        for (const auto &name : p.at(key))
          choice[key].push_back(stringField(
              Json{{"name", name}}, "name", {},
              ::neverd::limits::worker::
                  kEngineExecuteImplTypeLibrariesSetTypeLibrariesNameStringFieldMax));
      }
    static const auto set =
        engineSymbol<LocalTypesFunction>("neverd_type_libraries_set");
    Json result = reply(ownedString(set(session_, choice.dump().c_str())));
    analyzed_ = false;
    preparedFunction_.reset();
    invalidate();
    ++revision_;
    // The writer lock this session holds covers the write, which the
    // engine's own save would take again.
    const Json kept = {{"added", result.value("added", Json::array())},
                       {"removed", result.value("removed", Json::array())}};
    try {
      atomicWrite(typeLibrariesPath(), sidecarText(kept));
    } catch (const Error &) {
      // The engine joins again what the file still says.
      static const auto load =
          engineSymbol<SessionLoadFunction>("neverd_type_libraries_load");
      (void)load(session_);
      throw;
    }
    recordProject();
    typeLibraryChoice_ = kept;
    return result;
  }
  if (operation == "local_types" || operation == "local_type" ||
      operation == "local_types_source") {
    if (!listsLocalTypes())
      throw Error("unsupported", "This engine has no local types");
    // Type names and sizes are no addresses: the reply stays as it is.
    const auto localTypesJson = [this](const std::string &reply) {
      if (reply.empty())
        throw Error("local_types_failed", error());
      try {
        return Json::parse(reply);
      } catch (const Json::exception &) {
        throw Error("engine_error", "Engine returned malformed JSON");
      }
    };
    // The options the C API reads, as the request states them.
    Json options = Json::object();
    for (const char *key :
         {"filter", "language", "spelling", "origin", "sort", "locate"})
      if (p.contains(key))
        options[key] = stringField(
            p, key, {},
            (std::string_view(key) == "locate" ||
             std::string_view(key) == "filter")
                ? ::neverd::limits::worker::kEngineMaxLocalTypeNameBytes
                : ::neverd::limits::worker::
                      kEngineExecuteImplLocalTypesSourceLocalTypesOptionsKeyKeyStringFieldMax);
    for (const char *key : {"offsets", "hexOffsets", "asserts", "dependencies",
                            "prototypes", "descending"})
      if (p.contains(key)) {
        if (!p.at(key).is_boolean())
          throw Error("invalid_request",
                      std::string(key) + " must be true or false");
        options[key] = p.at(key);
      }
    for (const char *key : {"offset", "limit", "diagnostics_offset"})
      if (p.contains(key)) {
        if (!p.at(key).is_number_integer())
          throw Error("invalid_request",
                      std::string(key) + " must be an integer");
        options[key] = p.at(key);
      }
    if (p.contains("types")) {
      if (!p.at("types").is_array())
        throw Error("invalid_request", "types must be an array of names");
      for (const auto &name : p.at("types"))
        if (!name.is_string())
          throw Error("invalid_request", "types must be an array of names");
      options["types"] = p.at("types");
    }
    const std::string text = options.dump();
    if (operation == "local_types") {
      const auto list =
          engineSymbol<LocalTypesFunction>("neverd_local_types_json");
      return localTypesJson(ownedString(list(session_, text.c_str())));
    }
    if (operation == "local_type") {
      const auto one =
          engineSymbol<LocalTypeFunction>("neverd_local_type_json");
      const auto name =
          stringField(p, "name", {},
                      ::neverd::limits::worker::kEngineMaxLocalTypeNameBytes);
      return localTypesJson(
          ownedString(one(session_, name.c_str(), text.c_str())));
    }
    const auto source =
        engineSymbol<LocalTypesFunction>("neverd_local_types_source");
    const auto reply = ownedString(source(session_, text.c_str()));
    if (reply.empty())
      throw Error("local_types_failed", error());
    return Json{{"language", options.value("language", "c")},
                {"source", reply}};
  }
  if (operation == "file_bytes")
    return readInputBytes(
        utf8Path(ownedString(neverd_session_file_path(session_))), loadedSize_,
        loadedTime_, p);
  if (operation == "binary_layout") {
    const auto view = stringField(p, "view");
    SessionJsonFunction query = nullptr;
    if (view == "headers")
      query = headersFunction();
    else if (view == "sections")
      query = neverd_sections_json;
    else if (view == "segments")
      query = neverd_segments_json;
    else if (view == "exports")
      query = neverd_exports_json;
    else if (view == "relocations")
      query = engineSymbol<SessionJsonFunction>("neverd_relocs_json");
    else
      throw Error("invalid_request", "Unknown binary layout view");
    if (!query)
      throw Error("unsupported",
                  "The loaded engine does not expose this layout view");
    // The engine answers these from the loaded image and neither sets nor
    // clears its error for them: an error still set is an earlier call's.
    auto data = backendJson(query(session_));
    if (view == "headers")
      return {{"view", view}, {"headers", std::move(data)}};
    auto result =
        page(data, p, {"name", "segment", "type", "symbol", "module"});
    result["view"] = view;
    return result;
  }
  if (operation == "strings")
    return listing().strings(p);
  if (operation == "segments") {
    auto items = backendJson(neverd_segments_json(session_));
    for (auto &item : items) {
      item["address"] = item.at("va");
      item.erase("va");
    }
    return page(items, p, {"name"}, PageAddressMatch::SegmentRange);
  }
  if (operation == "listing") {
    // A client that keeps pages names the one it has (if_none_match), and is
    // told it stands, or what changed of it where it asks (page_delta).
    if (!p.contains("if_none_match"))
      return listing().page(p, encoded);
    const auto known =
        stringField(p, "if_none_match", {},
                    ::neverd::limits::worker::kEngineMaxPageEtagBytes);
    const bool deltas = p.value("page_delta", false);
    auto lines = listing().pageLines(p);
    if (!lines)
      return listing().page(p, encoded);
    return listingReply(std::move(*lines), known, deltas, encoded);
  }
  if (operation == "string_references")
    return listing().stringReferences(p);
  if (operation == "overview")
    return listing().overview(p);
  if (operation == "names") {
    const auto limit = sizeField(
        p, "limit", ::neverd::limits::worker::kEnginePageLimitSizeFieldDefault,
        ::neverd::limits::worker::kEnginePageLimitSizeFieldMax);
    if (!limit)
      throw Error("invalid_request", "limit must be at least 1");
    const auto filter = folded(stringField(p, "filter"));
    const auto sort = stringField(
        p, "sort", {},
        ::neverd::limits::worker::kEngineSortItemsFieldSortStringFieldMax);
    const bool hasSeek = p.contains("seek_address");
    const auto seek = hasSeek ? parseAddress(stringField(p, "seek_address"))
                              : std::uint64_t{0};
    const auto offset =
        sizeField(p, "offset", 0, std::numeric_limits<std::size_t>::max());
    Listing::NameWindow window;
    switch (listing().nameWindow(filter, sort, p.value("descending", false),
                                 hasSeek, seek, offset, limit, window,
                                 {loadProgress_, cancelled_})) {
    case Listing::NameWindowStatus::Served: {
      const bool complete = window.offset >= window.total ||
                            window.items.size() >= window.total - window.offset;
      Json result{{"items", std::move(window.items)},
                  {"total", window.total},
                  {"offset", window.offset},
                  {"next_offset",
                   complete ? Json(nullptr) : Json(window.offset + limit)},
                  {"complete", complete}};
      if (window.selectedIndex) {
        result["selected_index"] = *window.selectedIndex;
        result["selected_address"] = hexAddress(*window.selectedAddress);
      }
      return result;
    }
    case Listing::NameWindowStatus::FitsIndex:
      break;
    }
    auto items = listing().names();
    sortItems(items, p);
    return page(items, p, {"name"});
  }
  if (operation == "regions") {
    auto items = listing().regions();
    sortItems(items, p);
    return page(items, p, {"name"}, PageAddressMatch::RegionRange);
  }
  if (operation == "imports") {
    Json items = Json::array();
    for (const auto &row : backendJson(neverd_imports_json(session_)))
      if (row.contains("iat_addr") &&
          parseAddress(row["iat_addr"].get<std::string>()))
        items.push_back({{"address", row["iat_addr"]},
                         {"name", row.value("name", std::string())},
                         {"module", row.value("module", std::string())},
                         {"ordinal", row.value("ordinal", 0)}});
    sortItems(items, p);
    return page(items, p, {"name"});
  }
  if (operation == "exports") {
    // What the image says of its exports and entry points no edit changes:
    // they are read and sorted once per project and order, and paged from
    // there.
    const auto order =
        projectId_ + '\n' +
        stringField(
            p, "sort", {},
            ::neverd::limits::worker::kEngineSortItemsFieldSortStringFieldMax) +
        (p.value("descending", false) ? "\n-" : "\n+");
    if (projectId_.empty() || exportOrderKey_ != order) {
      Json items = Json::array();
      for (const auto &row : backendJson(neverd_exports_json(session_)))
        items.push_back({{"address", row.value("addr", std::string("0x0"))},
                         {"name", row.value("name", std::string())},
                         {"ordinal", row.value("ordinal", 0)},
                         {"kind", "export"}});
      for (const auto &row : backendJson(neverd_entrypoints_json(session_)))
        items.push_back({{"address", row.value("addr", std::string("0x0"))},
                         {"name", row.value("name", std::string())},
                         {"ordinal", nullptr},
                         {"kind", row.value("type", std::string("entry"))}});
      sortItems(items, p);
      exportRows_ = std::move(items);
      exportOrderKey_ = projectId_.empty() ? std::string() : order;
    }
    return page(exportRows_, p, {"name"});
  }
  if (operation == "search") {
    const auto kind =
        stringField(p, "kind", "text",
                    ::neverd::limits::worker::
                        kEngineExecuteImplSearchKindKindStringFieldMax);
    const auto pattern =
        stringField(p, "pattern", {},
                    ::neverd::limits::worker::
                        kEngineExecuteImplSearchPatternStringFieldMax);
    const auto limit = sizeField(
        p, "limit",
        ::neverd::limits::worker::kEngineExecuteImplSearchLimitSizeFieldDefault,
        ::neverd::limits::worker::kEngineExecuteImplSearchLimitSizeFieldMax);
    if (pattern.empty() || !limit)
      throw Error("invalid_request", "A search pattern and limit are required");
    if (kind != "text" && kind != "bytes" && kind != "immediate" &&
        kind != "instructions")
      throw Error("invalid_request",
                  "Search kind must be bytes, text, immediate or "
                  "instructions");
    using SearchPage = const char *(*)(neverd_session_t, const char *);
    const auto search = engineSymbol<SearchPage>("neverd_search_page");
    if (!search)
      throw Error("unsupported",
                  "This engine does not support cursor-based search");
    Json options{{"kind", kind}, {"pattern", pattern}, {"limit", limit}};
    for (const char *field : {"from", "backward", "case_sensitive"})
      if (p.contains(field))
        options[field] = p[field];
    const auto *reply = search(session_, options.dump().c_str());
    if (!reply)
      throw Error("invalid_request", error());
    auto result = backendJson(reply);
    for (auto &hit : result["items"]) {
      hit["address"] = hit.at("addr");
      hit.erase("addr");
    }
    return result;
  }
  if (operation == "annotations") {
    auto items = backendJson(neverd_annotations_json(session_));
    for (auto &item : items) {
      item["address"] = item.at("addr");
      item.erase("addr");
    }
    return page(items, p, {"text"});
  }
  if (operation == "instruction_ir") {
    const auto query = instructionIRFunction();
    if (!query)
      throw Error("unsupported",
                  "This engine cannot inspect instruction LowIR");
    const auto entry = parseAddress(stringField(p, "address"));
    const auto pc = parseAddress(stringField(p, "instruction"));
    const auto *result = query(session_, entry, pc);
    if (!result)
      throw Error("instruction_ir_failed", error());
    return backendJson(result);
  }
  if (operation == "register_flow") {
    using Query = const char *(*)(neverd_session_t, neverd_va_t, neverd_va_t,
                                  const char *);
    const auto query = engineSymbol<Query>("neverd_register_flow_json");
    if (!query)
      throw Error("unsupported", "This engine cannot query register flow");
    const auto entry = parseAddress(stringField(p, "address"));
    const auto pc = parseAddress(stringField(p, "instruction"));
    Json options{
        {"kind",
         stringField(
             p, "kind", "registers",
             ::neverd::limits::worker::
                 kEngineExecuteImplRegisterFlowOptionsKindKindStringFieldMax)},
        {"register",
         stringField(
             p, "register", {},
             ::neverd::limits::worker::
                 kEngineExecuteImplRegisterFlowOptionsRegisterStringFieldMax)}};
    const auto *raw = query(session_, entry, pc, options.dump().c_str());
    if (!raw)
      throw Error("register_flow_failed", error());
    return backendJson(raw);
  }
  if (operation == "stack_frame") {
    const auto address = parseAddress(stringField(p, "address"));
    using Inspect =
        const char *(*)(neverd_session_t, neverd_va_t, const char *);
    const auto inspect = engineSymbol<Inspect>("neverd_stack_frame_json");
    if (!inspect)
      throw Error("unsupported", "This engine cannot inspect stack frames");
    const auto row = codeEditRow(address);
    const auto policy = row.is_object()
                            ? row.value("stack_frame", Json::object())
                            : Json::object();
    std::string stale;
    const char *raw = nullptr;
    if (policy.empty() ||
        policy.value("input_sha256", std::string()) == inputHash())
      raw = inspect(session_, address, policy.dump().c_str());
    if (!raw) {
      stale = policy.value("input_sha256", std::string()) != inputHash()
                  ? "The saved stack policy belongs to a different input image"
                  : error();
      raw = inspect(session_, address, "{}");
    }
    if (!raw)
      throw Error("stack_frame_failed", error());
    auto result = backendJson(raw);
    result["policy"] = policy;
    result["stale"] = stale;
    return result;
  }
  if (operation == "call_sites") {
    const auto address = parseAddress(stringField(p, "address"));
    const auto representation = stringField(p, "representation");
    if (representation != "c" && representation != "source" &&
        representation != "llvmc")
      throw Error("unsupported",
                  "Call-site declarations require Pseudocode or LLVM C");
    const auto sites = originalCallSites(address);
    const auto row = codeEditRow(address);
    return {{"calls", sites.at("source_calls")},
            {"snapshot", sites.at("call_snapshot")},
            {"types", row.is_object() ? row.value("call_types", Json::object())
                                      : Json::object()}};
  }
  if (operation == "source_variables") {
    const auto address = parseAddress(stringField(p, "address"));
    const auto representation = stringField(p, "representation");
    if (representation != "c" && representation != "source" &&
        representation != "llvmc")
      throw Error("unsupported",
                  "Variable associations require Pseudocode or LLVM C");
    const auto document = namedView(address, representation,
                                    p.value("source_options", Json::object()));
    if (!document)
      throw Error("unsupported", "The engine does not expose source variables");
    Json result{
        {"variables", document->value.value("source_variables", Json::array())},
        {"snapshot", document->value.value("variable_snapshot", std::string())},
        {"results",
         document->value.value("variable_edit_results", Json::array())}};
    const auto row = codeEditRow(address);
    const auto route = representation == "source" ? "c" : representation;
    result["associations"] = row.is_object()
                                 ? row.value("views", Json::object())
                                       .value(route, Json::object())
                                       .value("variable_edits", Json::array())
                                 : Json::array();
    return result;
  }
  if (operation == "source_type") {
    requireLoaded();
    const auto address = parseAddress(stringField(p, "address"));
    Json variable;
    std::string representation, id;
    if (p.contains("object_address")) {
      const auto object = parseAddress(stringField(p, "object_address"));
      if (address != object)
        throw Error("invalid_request",
                    "The type request must name the global object's address");
      using Inspect = const char *(*)(neverd_session_t, const char *);
      const auto inspect = engineSymbol<Inspect>("neverd_source_type_json");
      if (!inspect)
        throw Error("unsupported",
                    "The engine cannot inspect global object types");
      const Json query{{"object_address", hexAddress(object)}};
      const auto *reply = inspect(session_, query.dump().c_str());
      if (!reply)
        throw Error("invalid_type", error());
      variable = backendJson(reply);
    } else {
      representation = stringField(p, "representation");
      const auto document = namedView(
          address, representation, p.value("source_options", Json::object()));
      if (!document)
        throw Error("unsupported",
                    "The engine does not expose source variables");
      Json request = p;
      request["kind"] = "type";
      CodeEdits::validateChange(document->editView(request), request);
      id = stringField(
          p, "variable_id", {},
          ::neverd::limits::worker::
              kEngineExecuteImplSourceTypeIdVariableIdStringFieldMax);
      for (const auto &item : document->value.at("source_variables"))
        if (item.at("id") == id)
          variable = item;
    }
    const auto row = codeEditRow(
        variable.contains("address")
            ? parseAddress(variable.at("address").get<std::string>())
            : address);
    const auto route = representation == "source" ? "c" : representation;
    const auto edits = row.is_object()
                           ? row.value("views", Json::object())
                                 .value(route, Json::object())
                                 .value("variable_types", Json::object())
                           : Json::object();
    const auto stated = variable.contains("address") && row.is_object()
                            ? row.value("object_type", Json::object())
                            : edits.value(id, Json::object());
    Json result{
        {"input_sha256", inputHash()},
        {"stated", !stated.empty()},
        {"name", variable.at("name")},
        {"type", stated.value("type", variable.value("type", std::string()))},
        {"bytes", variable.at("bytes")},
        {"floating", variable.at("floating")}};
    if (variable.contains("address"))
      result["object_address"] = variable.at("address");
    if (p.contains("type")) {
      using Check = const char *(*)(neverd_session_t, const char *);
      const auto check = engineSymbol<Check>("neverd_source_type_json");
      if (!check)
        throw Error("unsupported",
                    "The engine cannot check source variable types");
      const Json proposal{
          {"type",
           stringField(
               p, "type", {},
               ::neverd::limits::worker::
                   kEngineExecuteImplSourceTypeTypeProposalTypeStringFieldMax)},
          {"bytes", variable.at("bytes")},
          {"floating", variable.at("floating")}};
      const auto *reply = check(session_, proposal.dump().c_str());
      if (!reply)
        throw Error("invalid_type", error());
      result["type"] = backendJson(reply).at("type");
    }
    return result;
  }
  if (operation == "code_edit_prepare") {
    requireLoaded();
    if (p.value("kind", std::string()) != "name")
      throw Error("invalid_request", "Only a local name can be prepared");
    const auto document = namedView(parseAddress(stringField(p, "address")),
                                    stringField(p, "representation"),
                                    p.value("source_options", Json::object()));
    if (!document)
      throw Error("unsupported",
                  "The engine does not expose editable source targets");
    CodeEdits::validateChange(document->editView(p), p);
    return {{"ready", true}};
  }
  if (operation == "code_edit") {
    requireWriter();
    if (dirty_)
      throw Error("unsaved_changes", "Save staged comments before a code edit");
    const auto address = parseAddress(stringField(p, "address"));
    auto &store = history();
    Json before = codeEditRow(address);
    const bool frameEdit = p.value("kind", std::string()) == "stack_frame";
    const bool callEdit = p.value("kind", std::string()) == "call_type";
    const bool objectTypeEdit = p.value("kind", std::string()) == "type" &&
                                p.contains("object_address");
    const auto document =
        frameEdit || callEdit || objectTypeEdit
            ? decltype(namedView(address, std::string(), Json::object()))()
            : namedView(address, stringField(p, "representation"),
                        p.value("source_options", Json::object()));
    if (!frameEdit && !callEdit && !objectTypeEdit && !document)
      throw Error("unsupported",
                  "The engine does not expose editable source targets");
    const bool associations = p.value("kind", std::string()) == "variables";
    if (callEdit) {
      const auto representation = stringField(p, "representation");
      if (representation != "c" && representation != "source" &&
          representation != "llvmc")
        throw Error("unsupported",
                    "Call-site declarations require Pseudocode or LLVM C");
      if (p.value("action", std::string()) != "clear")
        CodeEdits::validateChange(originalCallSites(address), p);
    } else if (!associations && !frameEdit && !objectTypeEdit)
      CodeEdits::validateChange(document->editView(p), p);
    // The names keep while the code keeps its locals (code_shape).
    Json request = p;
    std::uint64_t owner = address;
    if (frameEdit) {
      request["representation"] = "c";
      if (!p.value("reset", false)) {
        auto frame = p.value("stack_frame", Json::object());
        using Inspect =
            const char *(*)(neverd_session_t, neverd_va_t, const char *);
        const auto inspect = engineSymbol<Inspect>("neverd_stack_frame_json");
        if (!inspect)
          throw Error("unsupported", "This engine cannot correct stack frames");
        const auto *reply = inspect(session_, address, frame.dump().c_str());
        if (!reply)
          throw Error("stack_frame_refused", error());
        (void)backendJson(reply);
        frame["input_sha256"] = inputHash();
        if (!frame.value("variables", Json::array()).empty())
          for (const auto *route : {"c", "llvmc"}) {
            const auto preview = namedView(address, route, Json::object(),
                                           nullptr, nullptr, &frame);
            if (!preview)
              throw Error("stack_frame_refused",
                          "This frame cannot be named in both C views");
          }
        request["stack_frame"] = std::move(frame);
      }
    }
    if (p.value("kind", std::string()) == "call_type") {
      const bool clear = p.value("action", std::string()) == "clear";
      const auto id =
          clear
              ? std::string()
              : stringField(
                    p, "call_id", {},
                    ::neverd::limits::worker::
                        kEngineExecuteImplCodeEditCallTypeKindIdCallIdStringFieldMax);
      Json calls = before.is_object()
                       ? before.value("call_types", Json::object())
                       : Json::object();
      if (clear)
        calls = Json::object();
      else if (p.value("reset", false))
        calls.erase(id);
      else {
        Json actuals = p.value("variadic_types", Json::array());
        if (!actuals.is_array() ||
            actuals.size() >
                ::neverd::limits::worker::
                    kEngineExecuteImplCodeEditCallTypeKindActualsSizeLimit)
          throw Error("invalid_request", "Invalid actual variadic types");
        for (const auto &type : actuals)
          if (!type.is_string() ||
              type.get_ref<const std::string &>().empty() ||
              type.get_ref<const std::string &>().size() >
                  ::neverd::limits::worker::
                      kEngineExecuteImplCodeEditCallTypeKindTypeGetRefConstStdStringSizeLimit)
            throw Error("invalid_request",
                        "Each actual variadic argument needs a bounded type");
        calls[id] = {
            {"input_sha256", inputHash()},
            {"snapshot", p.at("snapshot")},
            {"declaration",
             stringField(
                 p, "declaration", {},
                 ::neverd::limits::worker::
                     kEngineExecuteImplCodeEditCallTypeKindCallsIdDeclarationStringFieldMax)},
            {"variadic_types", actuals}};
        if (calls.size() >
            ::neverd::limits::worker::
                kEngineExecuteImplCodeEditCallTypeKindCallsSizeLimit)
          throw Error(
              "edit_budget",
              "At most 32 call-site declarations are supported per function");
        const auto preview = namedView(
            address, stringField(p, "representation"),
            p.value("source_options", Json::object()), nullptr, &calls);
        bool applied = false;
        std::string reason =
            "The call-site declaration could not be bound to complete operands";
        if (preview)
          for (const auto &status :
               preview->value.value("call_type_results", Json::array()))
            if (status.value("id", std::string()) == id) {
              applied = status.value("applied", false);
              reason = status.value("refusal", reason);
            }
        if (!applied)
          throw Error("call_type_refused", reason);
      }
      request["call_types"] = std::move(calls);
      if (request.value("representation", std::string()) == "source")
        request["representation"] = "c";
    }
    if (associations) {
      const auto representation = stringField(p, "representation");
      if (representation != "c" && representation != "source" &&
          representation != "llvmc")
        throw Error("unsupported",
                    "Variable associations require Pseudocode or LLVM C");
      if (stringField(p, "snapshot", {},
                      ::neverd::limits::worker::
                          kEngineExecuteImplCodeEditSnapshotStringFieldMax) !=
          document->value.value("variable_snapshot", std::string()))
        throw Error("stale_target",
                    "The source analysis changed; select the variable again");
      const auto route = representation == "source" ? "c" : representation;
      Json edits = before.is_object()
                       ? before.value("views", Json::object())
                             .value(route, Json::object())
                             .value("variable_edits", Json::array())
                       : Json::array();
      const auto action =
          stringField(p, "action", {},
                      ::neverd::limits::worker::
                          kEngineExecuteImplCodeEditActionStringFieldMax);
      if (action == "clear")
        edits = Json::array();
      else if (action == "unmap" || action == "unsplit") {
        const auto index = sizeField(
            p, "association", edits.size(),
            ::neverd::limits::worker::
                kEngineExecuteImplCodeEditClearUnsplitUnmapIndexAssociationSizeFieldMax);
        if (index >= edits.size() ||
            edits[index].at("kind") != (action == "unmap" ? "map" : "split"))
          throw Error("stale_target",
                      "This variable association no longer exists");
        edits.erase(index);
      } else if (action == "map" || action == "split") {
        if (edits.size() >=
            ::neverd::limits::worker::
                kEngineExecuteImplCodeEditClearUnsplitUnmapSplitMapEditsSizeLimit)
          throw Error("edit_budget",
                      "Reset an association before adding more than 64 edits");
        const auto from = stringField(
            p, "variable_id", {},
            ::neverd::limits::worker::
                kEngineExecuteImplCodeEditClearUnsplitUnmapSplitMapFromVariableIdStringFieldMax);
        const auto to =
            action == "map"
                ? stringField(
                      p, "to", {},
                      ::neverd::limits::worker::
                          kEngineExecuteImplCodeEditClearUnsplitUnmapSplitMapToToStringFieldMax)
                : std::string();
        auto available = [&](const std::string &id) {
          for (const auto &v :
               document->value.value("source_variables", Json::array()))
            if (v.value("id", std::string()) == id &&
                !v.value("ambiguous", true) && !v.contains("address"))
              return true;
          return false;
        };
        if (!available(from) || (action == "map" && !available(to)))
          throw Error(
              "stale_target",
              "Select an unambiguous local variable in the current source");
        edits.push_back({{"kind", action},
                         {"from", from},
                         {"to", to},
                         {"snapshot", p.at("snapshot")},
                         {"input_sha256", inputHash()}});
        const auto preview =
            namedView(address, representation,
                      p.value("source_options", Json::object()), &edits);
        const auto results =
            preview
                ? preview->value.value("variable_edit_results", Json::array())
                : Json::array();
        if (results.size() != edits.size() ||
            !results.back().value("applied", false))
          throw Error("variable_edit_refused",
                      results.empty()
                          ? "The engine cannot prove this variable association"
                          : results.back().value(
                                "refusal", "Variable association was refused"));
      } else
        throw Error("invalid_request", "Unknown variable association action");
      request["representation"] = route;
      request["variable_edits"] = std::move(edits);
    }
    if (p.value("kind", std::string()) == "type") {
      const auto checked = execute("source_type", p);
      request["bytes"] = checked.at("bytes");
      request["input_sha256"] = checked.at("input_sha256");
      request["floating"] = checked.at("floating");
      if (checked.contains("object_address")) {
        owner = parseAddress(checked.at("object_address").get<std::string>());
        before = codeEditRow(owner);
        request["address"] = hexAddress(owner);
        request["kind"] = "global_type";
        request["representation"] = "c";
      }
      if (request.value("representation", std::string()) == "source")
        request["representation"] = "c";
    }
    if (document)
      if (const auto shape = document->value.find("code_shape");
          shape != document->value.end() && shape->is_string())
        request["shape"] = *shape;
    const auto after = CodeEdits::change(before, request);
    if (before == after)
      return {{"saved", false}, {"address", hexAddress(address)}};
    const auto checkpoint = store;
    Json rows = store.committedTable("code_edits");
    rows.erase(std::remove_if(rows.begin(), rows.end(),
                              [&](const Json &row) {
                                return parseAddress(
                                           row.at("addr").get<std::string>()) ==
                                       owner;
                              }),
               rows.end());
    rows.push_back(after);
    try {
      store.stage({{"kind", "code"},
                   {"address", hexAddress(owner)},
                   {"before", before},
                   {"after", after}});
      persistTableEdit(store, "code_edits", std::move(rows));
    } catch (...) {
      store = checkpoint;
      throw;
    }
    // The history owner canonicalizes address order. Keep that same table in
    // memory so replicas and reopened projects compare identical revisions.
    codeEdits_ = store.committedTable("code_edits");
    const bool localName = p.at("kind") == "name";
    Json result{{"saved", true},
                {"address", hexAddress(address)},
                {"local_names_only", localName}};
    if (localName) {
      sourceDisplayChanged();
    } else if (p.at("kind") == "number") {
      const auto &representation =
          p.at("representation").get_ref<const std::string &>();
      sourceDisplayChanged(hexAddress(address) + ":" + representation + ":");
      result["number_representation"] = representation;
    } else {
      invalidate();
      ++revision_;
    }
    return result;
  }
  if (operation == "save") {
    requireWriter();
    auto &store = history();
    // What saves reads the project's files after this, written or not; staged
    // comments committed ahead of an edit go behind the reply as it will.
    if (!behindSave)
      store.finishWrites();
    auto annotations = backendJson(neverd_annotations_json(session_));
    saveAnalysisSections();
    sectionsDirty_ = false;
    if (behindSave)
      store.persistTableLater("annotations", std::move(annotations));
    else
      store.persistTable("annotations", std::move(annotations));
    dirty_ = false;
    return {{"saved", true}, {"dirty", false}};
  }
  if (operation == "reload") {
    if (history_)
      history_->settleWrites();
    const auto sections =
        engineSymbol<AnalysisSections>("neverd_analysis_sections_json");
    if (sections &&
        (!backendJson(sections(session_, 0), true).at("sections").empty() ||
         fs::exists(analysisSectionReadPath(
             utf8Path(ownedString(neverd_session_file_path(session_))))))) {
      // Reload all saved image additions transactionally too. Reusing the
      // current image would retain unsaved section edits after "Discard".
      // Open the input as it is open now: with its options, and the debug
      // files and signatures chosen for it, which load over the saved
      // sections again.
      auto options = openOptions_;
      options["path"] = ownedString(neverd_session_file_path(session_));
      options["read_only"] = readOnly_;
      const std::pair<const char *, const Json *> inputs[] = {
          {"pdb", &pdbInput_},
          {"dwarf", &dwarfInput_},
          {"map", &mapInput_},
          {"symbols", &symbolsInput_}};
      for (const auto &[input, chosen] : inputs)
        if (!chosen->is_null())
          options[input] = *chosen;
      const auto signatures = signatureInputs_;
      const auto identity = projectId_;
      auto result = execute("open", options);
      projectId_ = identity;
      if (signatures.empty())
        return result;
      auto warnings = result.value("warnings", Json::array());
      for (const auto &input : signatures) {
        const auto path = input.at("path").get<std::string>();
        // A file that changed since it loaded is the user's to load again.
        if (signatureStamp(utf8Path(path)) != input.at("stamp")) {
          warnings.push_back("Signatures changed and were not loaded again: " +
                             path);
          continue;
        }
        try {
          execute("signatures_load", input);
        } catch (const std::exception &failure) {
          warnings.push_back("Signatures were not loaded again: " + path +
                             ": " + failure.what());
        }
      }
      result = metadata();
      result["warnings"] = std::move(warnings);
      return result;
    }
    reloadCodeEdits();
    const bool annotationsLoaded = neverd_annotations_load(session_) == 0;
    const bool renamesLoaded = neverd_renames_load(session_) == 0;
    const bool functionsLoaded = reloadFunctionEdits();
    const bool itemsLoaded = reloadDataItems();
    const bool operandsLoaded = reloadOperandFormats();
    // Each existing API can change its own table independently. Publish a new
    // revision even on partial failure so clients cannot retain stale pages.
    invalidate();
    ++revision_;
    history_.reset();
    if (!annotationsLoaded || !renamesLoaded || !functionsLoaded ||
        !itemsLoaded || !operandsLoaded)
      throw Error("load_failed",
                  "Could not reload the annotations, renames, function edits, "
                  "data items or operand formats sidecar",
                  {{"annotations_loaded", annotationsLoaded},
                   {"renames_loaded", renamesLoaded},
                   {"functions_loaded", functionsLoaded},
                   {"items_loaded", itemsLoaded},
                   {"operands_loaded", operandsLoaded},
                   {"state_changed", true}});
    dirty_ = false;
    sectionsDirty_ = false;
    return metadata();
  }
  if (const auto *query = binary_tools::findAnalysisQuery(operation))
    return analysisQuery(*query, p);
  if (operation == "call_paths" || operation == "call_tree") {
    const auto query =
        operation == "call_paths" ? callPathsFunction() : callTreeFunction();
    if (!query)
      throw Error("unsupported", "This engine does not publish call paths");
    // A name the listing shows, such as a synthesized main, is an address
    // to the engine; the engine resolves its own names and imports' names.
    auto options = p.is_object() ? p : Json::object();
    const auto resolveNode = [&](Json &node) {
      if (!node.is_string())
        return;
      const auto text = node.get<std::string>();
      if (text.starts_with("0x") || text.starts_with("0X"))
        return;
      if (const auto address = listing().resolveName(text))
        node = hexAddress(*address);
    };
    for (const char *key : {"waypoints", "exclude"})
      if (auto it = options.find(key); it != options.end() && it->is_array())
        for (auto &node : *it)
          resolveNode(node);
    if (auto it = options.find("root"); it != options.end())
      resolveNode(*it);
    const char *raw = query(session_, options.dump().c_str());
    if (!raw)
      throw Error("invalid_request", error());
    auto result = backendJson(raw, false);
    lowercaseAddresses(result);
    // Functions under the names the workbench shows them by.
    const auto &aliases = listing().functionAliases();
    if (auto it = result.find("nodes"); it != result.end() && it->is_array())
      for (auto &node : *it)
        if (node.value("kind", "") == "function")
          if (const auto alias = aliases.find(node.value("name", ""));
              alias != aliases.end())
            node["name"] = alias->second;
    return result;
  }
  if (operation == "classes") {
    const auto query = cxxClassesFunction();
    if (!query)
      throw Error("unsupported",
                  "This engine does not read C++ run-time type information");
    // The code's references end each virtual table where another object
    // starts.
    analyze();
    Json items =
        backendJson(query(session_), true).value("classes", Json::array());
    // Addresses in the protocol's lowercase hex; names stay as they are.
    for (auto &item : items) {
      lowercaseAddressField(item, "typeinfo");
      item["address"] = item.value("typeinfo", std::string());
      for (auto &base : item["bases"])
        lowercaseAddressField(base, "typeinfo");
      for (auto &table : item["vtables"]) {
        lowercaseAddressField(table, "address");
        for (auto &slot : table["slots"])
          lowercaseAddressField(slot, "function");
      }
    }
    return page(items, p, {"name"});
  }
  if (operation == "source_patch" || operation == "source_patch_context" ||
      operation == "patch_source_target" ||
      operation == "patch_source_preview" || operation == "patch_context" ||
      operation == "patch_preview" || operation == "patch_apply" ||
      operation == "patch_revert" || operation == "patches" ||
      operation == "patch_export")
    return patchOperation(operation, p, encoded);
  if (operation != "disasm" && operation != "bytes" &&
      operation != "annotation_set" && operation != "rename" &&
      operation != "function_create" && operation != "function_delete" &&
      operation != "function_edit" && operation != "function_attributes" &&
      operation != "function_type" && operation != "item_define" &&
      operation != "operand_format" && operation != "decompile" &&
      operation != "cfg" && operation != "cfg_summary" &&
      operation != "cfg_viewport" && operation != "xrefs" &&
      operation != "call_arguments" && operation != "prepare_function")
    throw Error("unsupported", "Unknown worker operation: " + operation);
  const auto address = parseAddress(stringField(p, "address"));
  if (operation == "disasm") {
    const auto limit = sizeField(
        p, "limit",
        ::neverd::limits::worker::kEngineExecuteImplDisasmLimitSizeFieldDefault,
        ::neverd::limits::worker::kEngineExecuteImplDisasmLimitSizeFieldMax);
    if (!limit)
      throw Error("invalid_request", "limit must be at least 1");
    const char *owned =
        neverd_disasm_json(session_, address, static_cast<int>(limit));
    // The engine decodes up to the first address whose ARM or Thumb mode it
    // does not know and keeps the rows before it. A window that runs past a
    // function into such bytes still reads that function.
    const bool modeStop =
        error().find(binary_tools::arm_modes::UndecodedModeText) !=
        std::string::npos;
    const auto text = backendText(owned, !modeStop);
    const auto comment = [&](std::uint64_t pc) {
      return ownedString(neverd_annotation_get(session_, pc));
    };
    if (encoded && !modeStop) {
      if (auto page = tryEncodeDisassembly(text, address, limit, comment)) {
        *encoded = std::make_shared<const EncodedJson>(std::move(*page));
        return Json(nullptr);
      }
    }
    auto items = parsedBackendText(text);
    if (modeStop && items.empty())
      throw Error("engine_error", error());
    for (auto &item : items) {
      item["address"] = item.at("addr");
      item["operands"] = item.value("op_str", "");
      item["comment"] =
          comment(parseAddress(item.at("addr").get<std::string>()));
      item.erase("addr");
      item.erase("op_str");
    }
    Json next = nullptr;
    if (!items.empty()) {
      const auto last =
          parseAddress(items.back().at("address").get<std::string>());
      const auto size = items.back().at("size").get<std::uint64_t>();
      if (size && size <= std::numeric_limits<std::uint64_t>::max() - last &&
          (items.size() == limit || modeStop))
        next = hexAddress(last + size);
    }
    Json page{{"items", items},
              {"address", hexAddress(address)},
              {"next_address", next},
              {"complete", next.is_null()}};
    if (modeStop && !next.is_null())
      page["stopped"] = "no instruction mode at " + next.get<std::string>();
    return page;
  }
  if (operation == "bytes") {
    auto size = sizeField(
        p, "size",
        ::neverd::limits::worker::
            kEngineExecuteImplBytesSizeSizeSizeFieldDefault,
        ::neverd::limits::worker::kEngineExecuteImplBytesSizeSizeSizeFieldMax);
    if (!size)
      throw Error("invalid_request", "size must be at least 1");
    if (size - 1 > std::numeric_limits<std::uint64_t>::max() - address)
      throw Error("invalid_address", "Byte range overflows the address space");
    std::vector<unsigned char> buffer(size);
    const int count = neverd_read_bytes(session_, address, buffer.data(),
                                        static_cast<int>(size));
    const auto data =
        hexBytes(buffer.data(), count > 0 ? std::size_t(count) : 0);
    // The bytes as text in an encoding, one cell per byte, for a hex view.
    Json cells;
    if (p.contains("text_encoding")) {
      const auto encoding = stringField(
          p, "text_encoding", {},
          ::neverd::limits::worker::
              kEngineExecuteImplBytesEncodingTextEncodingStringFieldMax);
      static const auto decode =
          engineSymbol<DecodeTextFunction>("neverd_decode_text_json");
      if (!decode)
        throw Error("unsupported", "The engine cannot decode text");
      const char *raw = decode(buffer.data(), count, encoding.c_str());
      if (!raw)
        throw Error("unsupported_encoding",
                    "Unknown text encoding: " + encoding);
      auto decoded = backendJson(raw);
      if (!decoded.is_object() || !decoded["cells"].is_array() ||
          decoded["cells"].size() != static_cast<std::size_t>(count))
        throw Error("engine_error", "Engine returned malformed text cells");
      cells = std::move(decoded["cells"]);
    }
    Json result = {
        {"address", hexAddress(address)},
        {"encoding", "hex"},
        {"data", data},
        {"bytes_read", count},
        {"requested_size", size},
        {"mapping_status", count == 0 ? "unmapped_or_unmaterialized"
                           : count < static_cast<int>(size) ? "partial"
                                                            : "mapped"},
        {"next_address",
         count > 0 && static_cast<std::uint64_t>(count) <=
                          std::numeric_limits<std::uint64_t>::max() - address
             ? Json(hexAddress(address + count))
             : Json(nullptr)}};
    if (!cells.is_null())
      result["cells"] = std::move(cells);
    return result;
  }
  if (operation == "annotation_set") {
    requireWriter();
    auto text =
        stringField(p, "text", {},
                    ::neverd::limits::worker::
                        kEngineExecuteImplAnnotationSetTextTextStringFieldMax);
    auto &store = history();
    store.stage(
        {{"kind", "annotation"},
         {"address", hexAddress(address)},
         {"before", ownedString(neverd_annotation_get(session_, address))},
         {"after", text}});
    settleNamedViews();
    neverd_annotation_set(session_, address, text.c_str());
    dirty_ = true;
    if (listing_)
      listing_->commentsChanged();
    forgetGraphsAndText();
    imageFacts_.commented(address, text);
    // Decoration writes it where the document's rows state its address.
    keepNamedViewsThrough(address, {}, false, ViewEditKind::Comment);
    ++revision_;
    namedViewsTakeRevision(true);
    return {{"address", hexAddress(address)},
            {"text", text},
            {"dirty", true},
            {"saved", false}};
  }
  if (operation == "rename") {
    requireWriter();
    if (dirty_)
      throw Error("unsaved_changes",
                  "Save or reload staged annotations before renaming");
    const auto name =
        stringField(p, "name", {},
                    ::neverd::limits::worker::
                        kEngineExecuteImplRenameNameNameStringFieldMax);
    if (name.empty() || std::any_of(name.begin(), name.end(), [](char c) {
          return static_cast<unsigned char>(c) <= ' ' || c == 0x7f;
        }))
      throw Error(
          "invalid_request",
          "A name is not empty and has no spaces or control characters");
    // The engine's naming rules, which the command line's rename keeps too;
    // an engine without them leaves the automatic forms to this check.
    using NameCheck = int (*)(neverd_session_t, neverd_va_t, const char *);
    static const auto nameCheck = engineSymbol<NameCheck>("neverd_name_check");
    if (nameCheck ? nameCheck(session_, address, name.c_str()) != 0
                  : parseDummyName(name).has_value())
      throw Error("invalid_request",
                  nameCheck ? error()
                            : name + " is an automatic name; choose another");
    // A name leads to one address, the names only the listing gives
    // included.
    if (const auto other = listing().resolveName(name);
        other && *other != address)
      throw Error("invalid_request",
                  "The name " + name + " is used at " + hexAddress(*other));
    const int index = neverd_func_find_by_addr(session_, address);
    auto &store = history();
    const bool reviewed = p.contains("review_id");
    if (reviewed) {
      const auto id = stringField(p, "review_id", {}, 64);
      if (id.empty() || store.containsReview(id) || index < 0 ||
          reviewRevision() != stringField(p, "state_revision"))
        throw Error("stale_project",
                    "The proposal was already used or its base changed");
    }
    // The committed rows lie in address order: the row of this address, or
    // the place a new one takes, each row shared with the committed state.
    auto renames = store.committedRows("renames");
    auto at = std::lower_bound(renames.begin(), renames.end(), address,
                               [](const auto &row, std::uint64_t key) {
                                 return row->address() < key;
                               });
    const bool found = at != renames.end() && (*at)->address() == address;
    const Json before = found ? (*at)->value() : Json(nullptr);
    Json row =
        found
            ? before
            : Json{{"addr", hexAddress(address)},
                   {"original",
                    index >= 0 ? ownedString(neverd_func_name(session_, index))
                               : listing().nameAt(address)}};
    row["renamed"] = name;
    auto admitted = ProjectHistory::tableRow("renames", std::move(row));
    const Json after = admitted->value();
    if (found)
      *at = std::move(admitted);
    else
      renames.insert(at, std::move(admitted));
    settleNamedViews();
    // The session takes the name from here, so the reply need not wait for the
    // disk (ProjectHistory::persistLater).
    using RenameTake = int (*)(neverd_session_t, neverd_va_t, const char *);
    static const auto take = engineSymbol<RenameTake>("neverd_rename_take");
    const auto checkpoint = store;
    Json edit{{"kind", "rename"},
              {"address", hexAddress(address)},
              {"before", before},
              {"after", after}};
    if (reviewed) {
      edit["review_id"] = p.at("review_id");
      edit["review_hash"] = stringField(p, "review_hash", {}, 64);
    }
    store.stage(std::move(edit));
    try {
      if (take && writeBehind_ && !reviewed)
        store.persistRowsLater("renames", std::move(renames));
      else
        store.persistRows("renames", std::move(renames));
    } catch (...) {
      store = checkpoint;
      throw;
    }
    const auto taken = takeName(address, before, after);
    ++revision_;
    // A function's name may bind a prototype its declaration then hides.
    if (taken != NameTaken::Again)
      namedViewsTakeRevision(taken == NameTaken::Data);
    return {{"address", hexAddress(address)}, {"name", name}, {"saved", true}};
  }
  if (operation == "function_attributes") {
    const auto &attributes = functionAttributes();
    if (!attributes)
      throw Error("unsupported", "This engine keeps no function attributes");
    const char *row = attributes.attributes(session_, address);
    if (!row)
      throw Error("invalid_request", error());
    return backendJson(row);
  }
  if (operation == "function_type") {
    if (!typesFunctions())
      throw Error("unsupported", "This engine keeps no function declarations");
    // The declaration the user edits, one checked before it is stated, or
    // the one a parameter's new type makes.
    Json options = Json::object();
    if (p.contains("declaration"))
      options["declaration"] = stringField(
          p, "declaration", {},
          ::neverd::limits::worker::
              kEngineExecuteImplFunctionTypeOptionsDeclarationStringFieldMax);
    if (p.contains("parameter")) {
      options["parameter"] = sizeField(p, "parameter", 0, 255);
      options["type"] = stringField(
          p, "type", {},
          ::neverd::limits::worker::
              kEngineExecuteImplFunctionTypeOptionsTypeTypeStringFieldMax);
    }
    using Declaration =
        const char *(*)(neverd_session_t, neverd_va_t, const char *);
    const auto declaration = engineSymbol<Declaration>("neverd_func_type_json");
    const auto reply = ownedString(declaration(
        session_, address, options.empty() ? nullptr : options.dump().c_str()));
    if (reply.empty())
      throw Error("invalid_request", error());
    try {
      return Json::parse(reply);
    } catch (const Json::exception &) {
      throw Error("engine_error", "Engine returned malformed JSON");
    }
  }
  if (operation == "function_create" || operation == "function_delete" ||
      operation == "function_edit") {
    requireWriter();
    const auto &edits = functionEdits();
    const auto &attributes = functionAttributes();
    const bool create = operation == "function_create";
    const bool edit = operation == "function_edit";
    if (!edits || (edit && !attributes))
      throw Error("unsupported", "This engine keeps no function edits");
    if (dirty_)
      throw Error("unsaved_changes", "Save or reload staged annotations "
                                     "before editing a function");
    // What the user states of the function: each key of "attributes" sets
    // one of them, and null hands it back to analysis.
    std::string stated;
    if (edit) {
      if (!p.contains("attributes") || !p.at("attributes").is_object() ||
          p.at("attributes").empty() ||
          p.at("attributes").size() >
              ::neverd::limits::worker::kMaxItemAttributes)
        throw Error("invalid_request",
                    "A function edit states one attribute or more");
      stated = p.at("attributes").dump();
    }
    auto &store = history();
    settleNamedViews();
    // A declaration reaches the views that read it where the stores stand.
    // Renders that say their reads keep no declaration in what the stores are
    // kept under, only what analysis reads of them (renderStoreIdentity's
    // user_facts_analysis_reads), which one that hides a prototype changes.
    const auto analysisReads = [this]() -> std::optional<Json> {
      try {
        return userFactsAnalysisReads();
      } catch (const std::exception &) {
        // Every view reads anew.
      }
      return std::nullopt;
    };
    const auto readBefore =
        edit && p.at("attributes").contains("type") && rendersSayTheirReads()
            ? analysisReads()
            : std::nullopt;
    // The engine checks the edit; the rows it then holds are the new table.
    if ((edit     ? attributes.edit(session_, address, stated.c_str())
         : create ? edits.create(session_, address)
                  : edits.remove(session_, address)) != 0)
      throw Error("invalid_request", error());
    // The rows in address order, as the engine lists them and the history
    // keeps them: the edit changed the engine's at its entry alone
    // (neverd_functions_range_json), and the others are the history's.
    using FunctionsRange =
        const char *(*)(neverd_session_t, neverd_va_t, neverd_va_t);
    static const auto functionsRange =
        engineSymbol<FunctionsRange>("neverd_functions_range_json");
    const auto &committed =
        store.committedTable("functions").get_ref<const Json::array_t &>();
    const auto at = std::lower_bound(
        committed.begin(), committed.end(), address,
        [](const Json &row, std::uint64_t value) {
          return parseAddress(row.at("addr").get_ref<const std::string &>()) <
                 value;
        });
    const bool had =
        at != committed.end() &&
        parseAddress(at->at("addr").get_ref<const std::string &>()) == address;
    const Json before = had ? *at : Json(nullptr);
    Json rows, after;
    if (functionsRange &&
        address != std::numeric_limits<std::uint64_t>::max()) {
      const auto span =
          backendJson(functionsRange(session_, address, address + 1));
      if (!span.is_array() || span.size() > 1)
        throw Error("engine_error", "Engine returned malformed function edits");
      after = span.empty() ? Json(nullptr) : span.front();
      Json::array_t next;
      next.reserve(committed.size() + 1);
      next.insert(next.end(), committed.begin(), at);
      if (!after.is_null())
        next.push_back(after);
      next.insert(next.end(), had ? std::next(at) : at, committed.end());
      rows = Json(std::move(next));
    } else {
      rows = functionEditRows();
      after = nullptr;
      for (const auto &row : rows)
        if (parseAddress(row.at("addr").get_ref<const std::string &>()) ==
            address)
          after = row;
    }
    const auto checkpoint = store;
    store.stage({{"kind", "function"},
                 {"address", hexAddress(address)},
                 {"before", before},
                 {"after", after}});
    try {
      persistTableEdit(store, "functions", std::move(rows));
    } catch (...) {
      store = checkpoint;
      // The edits go back to the rows the history holds, as the files do once
      // the writes queued before this edit are done.
      if (!restoreFunctionEdits(store.committedTable("functions"))) {
        catchUpWrites();
        (void)edits.load(session_);
      }
      functionsChanged();
      throw;
    }
    // What analysis reads of the functions decides how much starts over.
    const auto rowRead = [&](const Json &row, bool declarations) {
      return functionRowsRead(
          row.is_null() ? Json::array() : Json::array({row}), declarations);
    };
    // A note on it reaches no view.
    const bool noted = edit && rowRead(before, true) == rowRead(after, true);
    bool viewsReadIt = false;
    if (!edit || rowRead(before, false) != rowRead(after, false)) {
      functionsChanged();
    } else if (!noted) {
      const auto readAfter = readBefore ? analysisReads() : std::nullopt;
      viewsReadIt = readAfter && *readAfter == *readBefore;
      if (viewsReadIt)
        keepNamedViewsThrough(address, {}, true);
      declarationsChanged(viewsReadIt);
    }
    ++revision_;
    if (noted || viewsReadIt)
      namedViewsTakeRevision(true);
    Json result{{"address", hexAddress(address)}, {"saved", true}};
    if (edit)
      result["row"] = after;
    else
      result["created"] = create;
    return result;
  }
  if (operation == "item_define") {
    requireWriter();
    settleNamedViews();
    const auto &items = dataItems();
    if (!items)
      throw Error("unsupported", "This engine keeps no data items");
    if (dirty_)
      throw Error("unsaved_changes", "Save or reload staged annotations "
                                     "before defining data");
    const auto action =
        stringField(p, "action", {},
                    ::neverd::limits::worker::
                        kEngineExecuteImplItemDefineActionStringFieldMax);
    const Json at = listing().item(address);
    if (at.is_null())
      throw Error("invalid_request", "No image byte at " + hexAddress(address));
    const auto kind = at.at("kind").get<std::string>();
    if (kind == "instruction" && action == "code")
      return {{"address", at.at("start")},
              {"kind", CodeItemKind},
              {"size", at.at("size")},
              {"saved", false}};
    if (kind == "instruction" && action != "undefine" &&
        at.value("user", std::string()) != CodeItemKind)
      throw Error("invalid_request",
                  "Code belongs to its function; delete the function to "
                  "define data in its bytes");
    // The item the cursor is in is the one the action changes.
    const auto start =
        action == "code"
            ? address
            : parseAddress(at.value("definition_start", at.at("start"))
                               .get<std::string>());
    const auto user = at.value("user", std::string());
    Json row;
    std::vector<std::pair<std::uint64_t, Json>> code;
    std::uint64_t size = 0;
    if (action == "code") {
      using DisasmEx =
          const char *(*)(neverd_session_t, neverd_va_t, int, unsigned);
      const auto decode = engineSymbol<DisasmEx>("neverd_disasm_json_ex");
      if (!decode)
        throw Error("unsupported", "This engine cannot define native code");
      auto cursor = start;
      for (;;) {
        if (!code.empty()) {
          const auto next = listing().item(cursor);
          if (next.is_null() || next.at("kind") == "instruction")
            break;
        }
        if (code.size() == ::neverd::limits::worker::kEngineMaxInstructions)
          throw Error("resource_limit",
                      "Code definition exceeds 256 instructions");
        const auto decoded =
            backendJson(decode(session_, cursor, 1, NEVERD_DISASM_FLOW), true);
        if (!decoded.is_array() || decoded.size() != 1 ||
            parseAddress(decoded[0].at("addr").get<std::string>()) != cursor)
          throw Error("invalid_request",
                      "Invalid or truncated instruction at " +
                          hexAddress(cursor));
        const auto &instruction = decoded[0];
        const auto bytes = instruction.at("size").get<std::uint64_t>();
        if (!bytes || bytes > 16 ||
            cursor > std::numeric_limits<std::uint64_t>::max() - bytes)
          throw Error("invalid_request", "Invalid instruction size");
        code.push_back({cursor, {{"kind", CodeItemKind}, {"size", bytes}}});
        size += bytes;
        cursor += bytes;
        const auto flow = instruction.value("flow", std::string());
        if (!flow.empty() && flow != "call" && flow != "icall")
          break;
      }
    } else if (action == "array") {
      const auto width = sizeField(
          p, "element_size",
          ::neverd::limits::worker::
              kEngineExecuteImplItemDefineCodeArrayWidthElementSizeSizeFieldDefault,
          ::neverd::limits::worker::
              kEngineExecuteImplItemDefineCodeArrayWidthElementSizeSizeFieldMax);
      const auto count =
          sizeField(p, "count", 0,
                    ::neverd::limits::worker::
                        kEngineExecuteImplItemDefineCodeArrayCountSizeFieldMax);
      if (!width || !count ||
          width * count > ::neverd::sdk::kMaxDataItemArrayBytes)
        throw Error("invalid_request", "Array extent exceeds 64 MiB");
      size = width * count;
      row = {
          {"kind", "array"},
          {"element_size", width},
          {"count", count},
          {"size", size},
          {"type",
           stringField(
               p, "type", {},
               ::neverd::limits::worker::
                   kEngineExecuteImplItemDefineCodeArrayRowTypeStringFieldMax)}};
    } else if (action == "alignment") {
      const auto alignment = sizeField(
          p, "alignment",
          ::neverd::limits::worker::
              kEngineExecuteImplItemDefineCodeArrayAlignmentSizeFieldDefault,
          ::neverd::limits::worker::
              kEngineExecuteImplItemDefineCodeArrayAlignmentSizeFieldMax);
      if (alignment < 2 || (alignment & (alignment - 1)))
        throw Error("invalid_request", "Alignment must be a power of two");
      size = alignment - start % alignment;
      row = {{"kind", "alignment"}, {"alignment", alignment}, {"size", size}};
    } else if (action == "data") {
      // The data carousel: byte, word, dword, qword, then byte again.
      static constexpr std::array<std::uint64_t, 4> Carousel = {1, 2, 4, 8};
      size = sizeField(
          p, "size", 0,
          ::neverd::limits::worker::
              kEngineExecuteImplItemDefineCodeArrayAlignmentDataSizeSizeSizeFieldMax);
      if (size &&
          std::find(Carousel.begin(), Carousel.end(), size) == Carousel.end())
        throw Error("invalid_request", "A value is 1, 2, 4 or 8 bytes");
      if (!size) {
        const auto current =
            kind == "data" ? at.at("size").get<std::uint64_t>() : 0;
        const auto next = std::find(Carousel.begin(), Carousel.end(), current);
        size = next == Carousel.end() || next + 1 == Carousel.end()
                   ? Carousel.front()
                   : *(next + 1);
      }
      row = {{"kind", std::string(sizeKeywordOf(size))}};
    } else if (action == "string") {
      // The string the scan reads there, from its first character.
      Json options = listing().stringOptions().empty()
                         ? Json::object()
                         : parseJson(listing().stringOptions());
      options.erase("min_length");
      const char *raw = items.stringAt(
          session_, start, options.empty() ? nullptr : options.dump().c_str());
      if (!raw)
        throw Error("invalid_request", "No string starts at " +
                                           hexAddress(start) + ": " + error());
      const auto string = backendJson(raw);
      size = string.at("length").get<std::uint64_t>() +
             string.at("unit").get<std::uint64_t>();
      row = {{"kind", StringItemKind},
             {"encoding", string.at("encoding")},
             {"size", size}};
    } else if (action == "undefine") {
      // Bytes the listing already shows one by one stay as they are.
      if (user == UndefinedItemKind || kind == "byte" ||
          kind == "uninitialized" || (kind == "align" && user != "alignment"))
        return {{"address", hexAddress(start)},
                {"kind", UndefinedItemKind},
                {"size", at.at("size")},
                {"saved", false}};
      size = at.value("definition_size", at.at("size")).get<std::uint64_t>();
      row = {{"kind", UndefinedItemKind}, {"size", size}};
    } else {
      throw Error("invalid_request",
                  "action is \"code\", \"data\", \"string\" or \"undefine\"");
    }
    auto &store = history();
    // The committed rows stand until this edit persists its own.
    const Json &committedItems = store.committedTable("items");
    // What the edit can change: the rows that share a byte with what it
    // defines, and what is left of them around it, which lies from the first
    // of them to the end of the last.  The engine lists that span's rows
    // before and after the edit (neverd_items_range_json); without them the
    // whole table is read.
    using ItemsRange =
        const char *(*)(neverd_session_t, neverd_va_t, neverd_va_t);
    static const auto itemsRange =
        engineSymbol<ItemsRange>("neverd_items_range_json");
    const auto itemAddress = [](const Json &item) {
      return parseAddress(item.at("addr").get_ref<const std::string &>());
    };
    std::optional<std::pair<std::uint64_t, std::uint64_t>> span;
    Json spanBefore;
    if (itemsRange && size &&
        size <= std::numeric_limits<std::uint64_t>::max() - start) {
      spanBefore = backendJson(itemsRange(session_, start, start + size));
      auto low = start, high = start + size;
      for (const auto &item : spanBefore) {
        const auto at = itemAddress(item);
        low = std::min(low, at);
        high = std::max(high, at + item.at("size").get<std::uint64_t>());
      }
      span = {low, high};
    }
    // The engine checks the item against the image and the other items;
    // undefined bytes it covers stay undefined around it.
    if (code.empty())
      code.push_back({start, std::move(row)});
    try {
      for (const auto &[entry, definition] : code)
        if (items.set(session_, entry, definition.dump().c_str()) != 0)
          throw Error("invalid_request", error());
    } catch (...) {
      // What it set goes back to the rows the history holds, which the files
      // may not hold yet.
      if (!restoreDataItems(committedItems)) {
        catchUpWrites();
        (void)items.load(session_);
      }
      namesChanged();
      throw;
    }
    // One history step holds every row the edit changed, the item's first.
    std::map<std::uint64_t, std::pair<Json, Json>> changed;
    Json rows;
    if (span) {
      // The committed rows of the span are the engine's before the edit: the
      // table after it is theirs with the span's rows the engine now holds.
      const Json spanAfter =
          backendJson(itemsRange(session_, span->first, span->second));
      const auto &committed = committedItems.get_ref<const Json::array_t &>();
      const auto below = [&](const Json &item, std::uint64_t at) {
        return itemAddress(item) < at;
      };
      const auto first = std::lower_bound(committed.begin(), committed.end(),
                                          span->first, below);
      const auto last =
          std::lower_bound(first, committed.end(), span->second, below);
      if (spanBefore.is_array() && spanAfter.is_array() &&
          std::equal(first, last, spanBefore.begin(), spanBefore.end())) {
        for (auto item = first; item != last; ++item)
          changed[itemAddress(*item)].first = *item;
        for (const auto &item : spanAfter)
          changed[itemAddress(item)].second = item;
        Json::array_t table;
        table.reserve(committed.size() - (last - first) + spanAfter.size());
        table.insert(table.end(), committed.begin(), first);
        table.insert(table.end(), spanAfter.begin(), spanAfter.end());
        table.insert(table.end(), last, committed.end());
        rows = std::move(table);
      }
    }
    if (rows.is_null()) {
      for (const auto &item : committedItems)
        changed[itemAddress(item)].first = item;
      rows = dataItemRows();
      for (const auto &item : rows)
        changed[itemAddress(item)].second = item;
    }
    const Json after = changed[start].second;
    Json command{{"kind", "item"},
                 {"address", hexAddress(start)},
                 {"before", changed[start].first},
                 {"after", after}};
    for (const auto &[itemStart, sides] : changed)
      if (itemStart != start && sides.first != sides.second)
        command["rows"].push_back({{"address", hexAddress(itemStart)},
                                   {"before", sides.first},
                                   {"after", sides.second}});
    const auto checkpoint = store;
    try {
      store.stage(std::move(command));
      persistTableEdit(store, "items", std::move(rows));
    } catch (...) {
      store = checkpoint;
      // The items go back to the rows the history holds, as the files do once
      // the writes queued before this edit are done.
      if (!restoreDataItems(store.committedTable("items"))) {
        catchUpWrites();
        (void)items.load(session_);
      }
      namesChanged();
      throw;
    }
    // The listing reads the rows the history now holds, which the engine's are.
    const bool itemsInPlace =
        listing_ && listing_->dataItemsChanged(&store.committedTable("items"));
    if (itemsInPlace)
      dataItemsChanged();
    else
      namesChanged();
    ++revision_;
    if (itemsInPlace)
      namedViewsTakeRevision(true);
    return {{"address", hexAddress(start)},
            {"kind", after.at("kind")},
            {"size", action == "code" ? Json(size) : after.at("size")},
            {"saved", true}};
  }
  if (operation == "operand_format") {
    requireWriter();
    const auto &formats = operandFormats();
    if (!formats)
      throw Error("unsupported", "This engine keeps no operand formats");
    if (dirty_)
      throw Error("unsaved_changes", "Save or reload staged annotations "
                                     "before formatting an operand");
    if (!listing().showsNumberFormats())
      throw Error("unsupported", "Operand types are shown for x86, ARM, "
                                 "AArch64, SBF and EVM instructions only");
    // Formats belong to the instruction that starts at the address, and
    // change its operands that are numbers: the one asked for if it is one,
    // else the last.  A structure offset also changes a displacement from a
    // register, which it takes first.
    const auto action =
        stringField(p, "action", {},
                    ::neverd::limits::worker::
                        kEngineExecuteImplOperandFormatActionStringFieldMax);
    const bool structure = action == numberBaseName(NumberBase::Struct);
    if (structure && !fitsLocalTypes())
      throw Error("unsupported",
                  "This engine shows no structure offsets of local types");
    const auto numbers = listing().numberOperands(address);
    const auto structs = listing().structOperands(address);
    if (!numbers || !structs)
      throw Error("invalid_request",
                  "No instruction starts at " + hexAddress(address));
    // The listing's own number again also clears a structure offset.
    const bool reset = action == numberBaseName(NumberBase::Number);
    const auto &candidates = structure || reset ? *structs : *numbers;
    const std::optional<std::size_t> asked =
        p.contains("operand")
            ? std::optional<std::size_t>(sizeField(
                  p, "operand", 0,
                  ::neverd::limits::worker::
                      kEngineExecuteImplOperandFormatAskedOperandSizeFieldMax))
            : std::nullopt;
    std::optional<std::size_t> chosen;
    if (structure)
      chosen = listing().structOperand(address, asked);
    if (!structure && asked && *asked < candidates.size() && candidates[*asked])
      chosen = asked;
    for (std::size_t i = candidates.size(); !structure && !chosen && i-- > 0;)
      if (candidates[i])
        chosen = i;
    if (!chosen)
      throw Error("invalid_request",
                  "The instruction at " + hexAddress(address) +
                      (structure ? " has no number or displacement from a "
                                   "register to show as a structure offset"
                                 : " has no number to format"));
    const auto operand = *chosen;
    auto &store = history();
    // The committed rows stand until this edit persists its own.
    const Json &committedFormats = store.committedTable("operands");
    const auto rowAt = [&](const Json &rows) -> Json {
      for (const auto &row : rows)
        if (parseAddress(row.at("addr").get<std::string>()) == address)
          return row;
      return nullptr;
    };
    const Json before = rowAt(committedFormats);
    // The operand's format so far, then the action's change to it: a base,
    // the sign, the bits, or the listing's own number again.
    const std::string number(numberBaseName(NumberBase::Number));
    Json next = {{"base", number}, {"negate", false}, {"invert", false}};
    if (!before.is_null())
      for (const auto &entry : before.at("operands"))
        if (entry.at("operand").get<std::size_t>() == operand)
          next = {{"base", entry.at("base")},
                  {"negate", entry.value("negate", false)},
                  {"invert", entry.value("invert", false)}};
    if (action == "enum") {
      next = {
          {"base", "enum"},
          {"negate", false},
          {"invert", false},
          {"type",
           stringField(
               p, "type", {},
               ::neverd::limits::worker::
                   kEngineExecuteImplOperandFormatEnumNextTypeStringFieldMax)},
          {"flags", p.value("flags", false)}};
    } else if (structure) {
      // The member a structure offset names has no sign of its own.
      next = {
          {"base", action},
          {"negate", false},
          {"invert", false},
          {"type",
           stringField(
               p, "type", {},
               ::neverd::limits::worker::
                   kEngineExecuteImplOperandFormatEnumNextTypeStringFieldMax)},
          {"delta", p.value("delta", Json(0))}};
      if (!next.at("delta").is_number_integer())
        throw Error("invalid_request", "delta must be an integer");
    } else if ((action == "negate" || action == "invert") &&
               (next.at("base") ==
                    std::string(numberBaseName(NumberBase::Struct)) ||
                next.at("base") == "enum")) {
      throw Error(
          "invalid_request",
          "A structure offset has no sign or bits of its own to change");
    } else if (action == "negate")
      next["negate"] = !next.at("negate").get<bool>();
    else if (action == "invert")
      next["invert"] = !next.at("invert").get<bool>();
    else if (action == number)
      next = {{"base", number}, {"negate", false}, {"invert", false}};
    else if (parseNumberBase(action))
      next["base"] = action;
    else
      throw Error("invalid_request", "action is a base of OperandFormats.def, "
                                     "\"negate\" or \"invert\"");
    // A structure offset may go to other instructions too, as every access
    // through the same pointer does: the displacement each one adds to a
    // register, all of them one step of the history.
    std::vector<std::pair<std::uint64_t, std::size_t>> others;
    if (p.contains("also")) {
      const auto &also = p.at("also");
      if (!structure)
        throw Error("invalid_request",
                    "Only a structure offset goes to other instructions");
      if (!also.is_array() ||
          also.size() > ::neverd::limits::worker::kEngineMaxOperandFormatRows)
        throw Error(
            "invalid_request",
            "also lists at most " +
                std::to_string(
                    ::neverd::limits::worker::kEngineMaxOperandFormatRows) +
                " instructions");
      for (const auto &value : also) {
        if (!value.is_string())
          throw Error("invalid_request", "also lists instruction addresses");
        const auto at = parseAddress(value.get<std::string>());
        if (at == address ||
            std::any_of(others.begin(), others.end(),
                        [&](const auto &other) { return other.first == at; }))
          continue;
        if (const auto chosen = listing().structOperand(at, std::nullopt))
          others.emplace_back(at, *chosen);
      }
    }
    try {
      if (formats.set(session_, address, static_cast<int>(operand),
                      next.dump().c_str()) != 0)
        throw Error("invalid_request", error());
      for (const auto &[at, index] : others)
        if (formats.set(session_, at, static_cast<int>(index),
                        next.dump().c_str()) != 0)
          throw Error("invalid_request", error());
    } catch (...) {
      // What it set goes back to the rows the history holds, which the files
      // may not hold yet.
      if (!restoreOperandFormats(committedFormats)) {
        catchUpWrites();
        (void)formats.load(session_);
      }
      throw;
    }
    // One history step holds every row the change made, the instruction's
    // first.
    std::map<std::uint64_t, std::pair<Json, Json>> changed;
    for (const auto &row : committedFormats)
      changed[parseAddress(row.at("addr").get<std::string>())].first = row;
    Json rows = operandFormatRows();
    for (const auto &row : rows)
      changed[parseAddress(row.at("addr").get<std::string>())].second = row;
    const Json after = changed[address].second;
    Json command{{"kind", "operand"},
                 {"address", hexAddress(address)},
                 {"before", before},
                 {"after", after}};
    for (const auto &[at, sides] : changed)
      if (at != address && sides.first != sides.second)
        command["rows"].push_back({{"address", hexAddress(at)},
                                   {"before", sides.first},
                                   {"after", sides.second}});
    if (before == after && !command.contains("rows"))
      return {{"address", hexAddress(address)},
              {"operand", operand},
              {"format", next},
              {"also", 0},
              {"saved", false}};
    const auto checkpoint = store;
    try {
      store.stage(std::move(command));
      persistTableEdit(store, "operands", std::move(rows));
    } catch (...) {
      store = checkpoint;
      // The formats go back to the rows the history holds, as the files do
      // once the writes queued before this edit are done.
      if (!restoreOperandFormats(store.committedTable("operands"))) {
        catchUpWrites();
        (void)formats.load(session_);
      }
      operandFormatsChanged();
      throw;
    }
    operandFormatsChanged();
    ++revision_;
    return {{"address", hexAddress(address)},
            {"operand", operand},
            {"format", next},
            {"also", others.size()},
            {"saved", true}};
  }
  struct RestoreRead {
    ViewRead &read;
    ViewRead previous;
    ~RestoreRead() { read = previous; }
  } restoreRead{viewRead_, viewRead_};
  viewRead_ = p.is_object() && p.value("kept_only", false) ? ViewRead::KeptOnly
                                                           : ViewRead::Normal;
  if (operation == "prepare_function") {
    // What the source view after an edit the user is making reads: the
    // function is analyzed and its source emitted now, as a visit would, and
    // nothing kept of the text answers it.
    const auto entry = functionEntry(address);
    // A view's decoration reads the listing's names of functions, which a
    // replica builds at its first view.
    (void)listing().functionAliases();
    // The declaration the user is typing, as the dialog last read it: the
    // view after the user states it reads that render (DeclaredRender).
    if (p.is_object() && p.contains("declaration"))
      return prepareUnderDeclaration(
          entry,
          stringField(
              p, "declaration", {},
              ::neverd::limits::worker::
                  kEngineExecuteImplFunctionTypeOptionsDeclarationStringFieldMax));
    prepareFunction(entry, "source");
    primeSourcePage(entry);
    return {{"address", hexAddress(entry)}, {"prepared", true}};
  }
  if (operation == "decompile") {
    const auto representation = stringField(
        p, "representation", "c",
        ::neverd::limits::worker::
            kEngineExecuteImplDecompileRepresentationStringFieldMax);
    // `source` reads in the function's own language; the named dialects spell
    // the HighC source in one, through the engine's view alone.
    const bool spelled = representation == "source" ||
                         representation == "cpp" || representation == "rust" ||
                         representation == "go";
    const bool assembly = sdk::isAssemblyView(representation);
    // `fast` is the fast decompile route's text, which no analysis of the
    // function precedes.
    if (representation != "c" && representation != "llvmc" &&
        representation != "low" && representation != "med" &&
        representation != "high" && representation != "llvm" &&
        representation != "fast" && !spelled && !assembly)
      throw Error("unsupported", "Unknown code representation");
    const auto fastFlag = [&](const char *key) {
      const auto it = p.find(key);
      if (it == p.end())
        return false;
      if (!it->is_boolean())
        throw Error("invalid_request",
                    std::string(key) + " must be true or false");
      return it->get<bool>();
    };
    const bool preview = fastFlag("fast_preview");
    const bool fastLocal =
        representation == "fast" && fastFlag("function_only");
    const bool boundedFast =
        representation == "fast" && fastFlag("bounded_fast");
    if (preview && (representation != "fast" || boundedFast || fastLocal))
      throw Error("invalid_request",
                  "fast_preview requires a separate fast read");
    const auto options = p.value("source_options", Json::object());
    if (!options.is_object() ||
        options.dump().size() >
            ::neverd::limits::worker::
                kEngineExecuteImplDecompileOptionsDumpSizeLimit ||
        (!options.empty() && representation != "c" &&
         representation != "llvmc" && !spelled))
      throw Error("invalid_request",
                  "Invalid source_options for this representation");
    const auto offset =
        sizeField(p, "offset", 0, std::numeric_limits<std::size_t>::max());
    const auto limit = sizeField(
        p, "limit",
        ::neverd::limits::worker::
            kEngineExecuteImplDecompileLimitSizeFieldDefault,
        ::neverd::limits::worker::kEngineExecuteImplDecompileLimitSizeFieldMax);
    if (!limit)
      throw Error("invalid_request", "limit must be at least 1");
    const auto wholeDocumentLimit = sizeField(
        p, "whole_document_limit", 0,
        ::neverd::limits::worker::kEngineExecuteImplDecompileLimitSizeFieldMax);
    if (p.contains("listed_entry_only") &&
        !p.at("listed_entry_only").is_boolean())
      throw Error("invalid_request", "listed_entry_only must be true or false");
    const bool listedOnly = p.value("listed_entry_only", false);
    if (listedOnly && neverd_func_find_by_addr(session_, address) < 0)
      throw Error("not_found", "No listed function starts at this address");
    const auto entry = listedOnly ? address : functionEntry(address);
    if (p.contains("refresh") && !p.at("refresh").is_boolean())
      throw Error("invalid_request", "refresh must be true or false");
    if (p.value("refresh", false)) {
      if (offset)
        throw Error("invalid_request",
                    "refresh requires the first source page");
      if (viewRead_ == ViewRead::KeptOnly)
        throw Error("not_kept", "Refreshing a function requires analysis");
      viewRead_ = ViewRead::Refresh;
      using ForgetFunction = int (*)(neverd_session_t, neverd_va_t);
      static const auto forget =
          engineSymbol<ForgetFunction>("neverd_forget_function_analysis");
      if (!forget)
        throw Error("unsupported",
                    "This engine cannot refresh function analysis");
      if (!forget(session_, entry))
        throw Error("analysis_failed", error());
      preparedFunction_.reset();
      analyzed_ = false;
      textKey_.clear();
      const auto prefix = hexAddress(entry) + ":";
      std::erase_if(archivedViewsBySource_, [&](const auto &item) {
        return item.first.starts_with(prefix);
      });
      for (auto it = namedViews_.begin(); it != namedViews_.end();) {
        if (!(*it)->sourceKey.starts_with(prefix)) {
          ++it;
          continue;
        }
        unindexNamedView(it);
        namedViewBytes_ -= (*it)->bytes;
        encodedPageBytes_ -= (*it)->pageBytes;
        releases_.retire(std::move(*it));
        it = namedViews_.erase(it);
      }
    }
    std::string mappingStatus = "unsupported_representation";
    // Why the engine offers no page, such as Rust asked of a C program.
    std::string reason;
    // An engine that pages no LLVM IR answers without text; its whole text
    // follows below.
    if (representation == "low" || representation == "med" ||
        representation == "high" || representation == "llvm" ||
        representation == "c" || representation == "llvmc" ||
        representation == "fast" || spelled || assembly) {
      // A client that keeps pages names the one it has (if_none_match), and
      // is answered without the encoded page another client reads.
      const auto etags = p.contains("if_none_match");
      const auto known =
          etags ? stringField(p, "if_none_match", {},
                              ::neverd::limits::worker::kEngineMaxPageEtagBytes)
                : std::string();
      // A client that applies what changed to the page it keeps asks for
      // that (page_delta).
      const bool deltas = etags && p.value("page_delta", false);
      // The SDK pages FAST and assembly. Neither is an editable source
      // document: in particular never apply C aliases to register names.
      if (representation != "fast" && !assembly)
        if (auto named = namedViewPage(entry, representation, offset, limit,
                                       wholeDocumentLimit, options,
                                       etags ? nullptr : encoded,
                                       etags ? &known : nullptr, deltas, &p))
          return std::move(*named);
      if (viewRead_ == ViewRead::KeptOnly)
        throw Error("not_kept", "No session has kept this view");
      if (!options.empty())
        throw Error("unavailable",
                    error().empty() ? "Source transformation failed" : error());
      prepareFunction(entry, representation);
      if (const auto view = irViewFunction()) {
        const char *stage = preview       ? "fast-preview"
                            : boundedFast ? "fast-bounded"
                            : fastLocal   ? "fast-local"
                                          : representation.c_str();
        const char *raw = view(session_, entry, stage, offset, limit);
        if (!raw && boundedFast && error().empty())
          throw Error("needs_full_fast_analysis",
                      "This engine needs its ordinary FAST reader");
        auto result = backendJson(raw, true);
        mappingStatus =
            result.value("mapping_status", std::string("unavailable"));
        // An older engine may not recognize this optional request. No
        // ordinary FAST read, even a cached one, is a local preview.
        if (preview && !result.value("function_only", false))
          throw Error("unavailable", "No bounded function preview available");
        if (boundedFast && (mappingStatus == "needs_full_fast_analysis" ||
                            mappingStatus == "unsupported_representation"))
          throw Error("needs_full_fast_analysis",
                      "This FAST page needs the full analysis worker");
        if (result.contains("reason") && result["reason"].is_string())
          reason = result["reason"].get<std::string>();
        if (result.contains("text")) {
          if (!result["text"].is_string() ||
              result["text"].get_ref<const std::string &>().size() >
                  ::neverd::limits::worker::kEngineMaxCodePageBytes ||
              !result.contains("rows") || !result["rows"].is_array() ||
              result["rows"].size() > limit)
            throw Error("invalid_engine_result",
                        "Invalid bounded IR view page");
          // Keep the SDK spelling on a preview. Building the listing just
          // to look up a display alias can delay the analysis snapshot.
          if (representation == "fast" && !preview) {
            // Load the aliases only for a dummy identifier in the text.
            const CodeEdits::FunctionAliases *aliases = nullptr;
            std::vector<std::pair<std::size_t, std::ptrdiff_t>> shift;
            auto renamed = renameIdentifiers(
                result["text"].get_ref<const std::string &>(), shift,
                [&](std::string_view word) -> const std::string * {
                  if (!parseDummyName(word))
                    return nullptr;
                  if (!aliases)
                    aliases = &listing().functionAliases();
                  return findAlias(*aliases, word);
                });
            if (renamed)
              result["text"] = std::move(*renamed);
          }
          result["project_id"] = projectId_;
          result["revision"] = revision();
          return result;
        }
        // A program the fast route does not read says so without text; an
        // engine that predates the view knows no such representation.
        if (representation == "fast") {
          if (mappingStatus == "unsupported_representation")
            throw Error("unsupported", "This engine has no fast pseudocode");
          if (!result.contains("rows") || !result["rows"].is_array() ||
              !result["rows"].empty() || mappingStatus == "unavailable")
            throw Error("invalid_engine_result", "Invalid fast view answer");
          result["project_id"] = projectId_;
          result["revision"] = revision();
          return result;
        }
      } else
        mappingStatus = "unavailable_engine_api";
    }
    if (spelled || assembly)
      throw Error("unavailable", !reason.empty() ? reason
                                 : error().empty()
                                     ? "This representation is unavailable"
                                     : error());
    if (representation == "fast")
      throw Error("unsupported", "This engine has no fast pseudocode");
    prepareFunction(entry, representation);
    const auto key = hexAddress(entry) + ":" + representation;
    if (textKey_ != key) {
      textKey_.clear();
      const char *result =
          representation == "c"       ? neverd_decompile(session_, entry)
          : representation == "llvmc" ? neverd_decompile_llvm(session_, entry)
          : representation == "low"   ? neverd_ir_low(session_, entry)
          : representation == "med"   ? neverd_ir_med(session_, entry)
          : representation == "high"  ? neverd_ir_high(session_, entry)
                                      : neverd_ir_llvm(session_, entry);
      textCache_ = ownedString(result);
      if (textCache_.empty())
        throw Error("unavailable", error().empty()
                                       ? "This representation is unavailable"
                                       : error());
      if (const auto &aliases = listing().functionAliases(); !aliases.empty()) {
        std::vector<std::pair<std::size_t, std::ptrdiff_t>> shift;
        textCache_ = renameIdentifiers(textCache_, aliases, shift);
      }
      textLines_.clear();
      textLines_.push_back(0);
      for (std::size_t i = 0; i < textCache_.size(); ++i)
        if (textCache_[i] == '\n' && i + 1 < textCache_.size())
          textLines_.push_back(i + 1);
      textKey_ = key;
    }
    const auto byteAt = [this](std::size_t line) {
      return line < textLines_.size() ? textLines_[line] : textCache_.size();
    };
    const auto start = std::min(offset, textLines_.size());
    auto end = start + std::min(limit, textLines_.size() - start);
    const auto startByte = byteAt(start);
    // The page ends before the line that would pass its budget; the next
    // page starts there.
    std::size_t fits = start;
    while (fits < end && byteAt(fits + 1) - startByte <=
                             ::neverd::limits::worker::kEngineMaxCodePageBytes)
      ++fits;
    if (fits == start && end > start)
      throw Error("budget_exceeded",
                  "A code line exceeds the 2 MiB page budget");
    end = fits;
    const auto endByte = byteAt(end);
    return {
        {"address", hexAddress(entry)},
        {"representation", representation},
        {"text", textCache_.substr(startByte, endByte - startByte)},
        {"offset", offset},
        {"total_lines", textLines_.size()},
        {"complete", end == textLines_.size()},
        {"next_offset", end == textLines_.size() ? Json(nullptr) : Json(end)},
        {"mapping_status", mappingStatus},
        {"provenance_complete", false},
        {"rows", Json::array()},
        {"project_id", projectId_},
        {"revision", revision()}};
  }
  if (operation == "cfg_summary") {
    // Client text metrics size each node to its formatted listing rows.
    const auto metrics = GraphMetrics::fromRequest(p);
    const auto metricsKey = metrics.key();
    const auto entry = functionEntry(address);
    const auto key = hexAddress(entry);
    for (auto it = graphs_.begin(); it != graphs_.end(); ++it)
      if (it->address == key && it->metrics == metricsKey) {
        graphs_.splice(graphs_.begin(), graphs_, it);
        return graphs_.front().snapshot->summary();
      }
    const auto layout =
        projectId_ + ":" + revision() + ":" + key + ":" + metricsKey;
    auto snapshot = std::make_unique<GraphSnapshot>(
        keptFunctionGraph(entry), key, layout, metrics,
        metrics.valid()
            ? GraphRows([this](std::uint64_t start, std::uint64_t end) {
                return listing().blockLines(start, end);
              })
            : GraphRows());
    graphs_.push_front({key, metricsKey, layout, std::move(snapshot)});
    if (graphs_.size() > MaxGraphs)
      graphs_.pop_back();
    return graphs_.front().snapshot->summary();
  }
  if (operation == "cfg_viewport") {
    // The layout the client names, else the function's newest.
    const auto key = hexAddress(functionEntry(address));
    const auto layout = stringField(
        p, "layout_revision", {},
        ::neverd::limits::worker::
            kEngineExecuteImplCfgViewportLayoutRevisionStringFieldMax);
    for (const auto &graph : graphs_)
      if (graph.address == key && (layout.empty() || graph.revision == layout))
        return graph.snapshot->viewport(p);
    throw Error("stale_layout",
                "No matching graph snapshot; request cfg_summary first");
  }
  if (operation == "cfg") {
    auto result = functionGraph(functionEntry(address));
    if (result.value("nodes", Json::array()).size() >
            ::neverd::limits::worker::
                kEngineExecuteImplCfgResultValueNodesJsonArraySizeLimit ||
        result.value("edges", Json::array()).size() >
            ::neverd::limits::worker::
                kEngineExecuteImplCfgResultValueEdgesJsonArraySizeLimit)
      throw Error("budget_exceeded",
                  "Graph exceeds the preview budget of 500 nodes / 2000 edges; "
                  "no partial graph was published");
    for (auto &node : result["nodes"]) {
      if (!node["id"].is_string())
        node["id"] = node["id"].dump();
      node["address"] = node.at("start");
      node["label"] = node.at("start");
      node["lines"] = node.at("disasm");
    }
    for (auto &edge : result["edges"]) {
      if (!edge["from"].is_string())
        edge["from"] = edge["from"].dump();
      if (!edge["to"].is_null() && !edge["to"].is_string())
        edge["to"] = edge["to"].dump();
    }
    result["complete"] = true;
    return result;
  }
  if (operation == "call_arguments") {
    const auto query = callArgumentsFunction();
    if (!query)
      throw Error("unsupported",
                  "This engine does not show what callers pass a function");
    const auto callers =
        sizeField(p, "max_callers",
                  ::neverd::limits::worker::kEngineCallArgumentsDefaultCallers,
                  ::neverd::sdk::kMaxCallArgumentCallers);
    if (!callers)
      throw Error("invalid_request", "max_callers must be at least 1");
    analyze();
    auto result =
        backendJson(query(session_, address, static_cast<int>(callers)), true);
    // Addresses in the protocol's lowercase hex; the C stays as it is.
    lowercaseAddressField(result, "callee");
    for (auto &call : result["calls"]) {
      lowercaseAddressField(call, "caller");
      lowercaseAddressField(call, "site");
    }
    return result;
  }
  if (operation == "xrefs") {
    const auto direction =
        stringField(p, "direction", "to",
                    ::neverd::limits::worker::
                        kEngineExecuteImplXrefsDirectionStringFieldMax);
    if (direction != "to" && direction != "from")
      throw Error("invalid_request", "direction must be to or from");
    if (stringField(p, "source", "direct",
                    ::neverd::limits::worker::
                        kEngineExecuteImplXrefsSourceStringFieldMax) != "ir")
      return listing().references(address, p, cacheLimits_.reuseEntryScans);
    analyze();
    const auto arch = folded(ownedString(neverd_session_arch_name(session_)));
    if (arch == "evm" || arch == "sbf")
      throw Error("unsupported",
                  "The existing xref API does not expose architecture-specific "
                  "references for this image");
    auto items = backendJson(direction == "to"
                                 ? neverd_xrefs_to_json(session_, address)
                                 : neverd_xrefs_from_json(session_, address),
                             true);
    for (auto &item : items) {
      item["address"] = item.at(direction == "to" ? "from" : "to");
      item["function"] = item.value("func", "");
      item["kind"] = "IR constant reference";
    }
    return page(items, p);
  }
  throw Error("unsupported", "Unknown worker operation: " + operation);
}
} // namespace neverd::worker

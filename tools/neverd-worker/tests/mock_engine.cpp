// Deterministic C ABI fake for protocol/lifecycle tests; never linked into the
// shipped worker. It deliberately logs through ordinary stdout during work.
#define NEVERD_EXPORTS 1
#include "Protocol.h"

#include "neverd/sdk/NeverDCAPIBytePatch.h"
#include "neverd/sdk/NeverDCAPICSupport.h"
#include "neverd/sdk/NeverDCAPIDevirtualize.h"
#include "neverd/sdk/NeverDCAPIDisasm.h"
#include "neverd/sdk/NeverDCAPIEmulation.h"
#include "neverd/sdk/NeverDCAPIFast.h"
#include "neverd/sdk/NeverDCAPILocalTypes.h"
#include "neverd/sdk/NeverDCAPIObjectInspector.h"
#include "neverd/sdk/NeverDCAPIPersist.h"
#include "neverd/sdk/NeverDCAPIProcess.h"
#include "neverd/sdk/NeverDCAPIQuery.h"
#include "neverd/sdk/NeverDCAPISession.h"
#include "neverd/sdk/NeverDCAPISigs.h"
#include "neverd/support/ProjectFiles.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using neverd::worker::hexAddress;
using neverd::worker::Json;
using neverd::worker::parseAddress;

namespace project_files = neverd::project_files;
/// A project file of the input at \p input, as the engine keeps it.
static std::filesystem::path projectFile(const std::string &input,
                                         project_files::File file) {
  return project_files::path(std::filesystem::u8path(input), file);
}

namespace {
namespace discovery_fixture {
constexpr auto kGateTimeout = std::chrono::seconds(5);
constexpr auto kGatePollInterval = std::chrono::milliseconds(5);

bool waitFor(const std::string &path, neverd_cancel_probe_fn stop = nullptr,
             void *context = nullptr) {
  const auto deadline = std::chrono::steady_clock::now() + kGateTimeout;
  while (!std::filesystem::exists(std::filesystem::u8path(path))) {
    if ((stop && stop(context)) || std::chrono::steady_clock::now() >= deadline)
      return false;
    std::this_thread::sleep_for(kGatePollInterval);
  }
  return true;
}
} // namespace discovery_fixture

namespace unwind_query_fixture {
#define NEVERD_UNWIND_TEST_TEXT(Name, Text) constexpr char Name[] = Text;
#include "UnwindQueryFixtures.def"
struct Case {
  const char *Address;
  const char *Source;
};
constexpr Case Cases[] = {
#define NEVERD_UNWIND_TEST_CASE(Address, Source, Expected) {Address, Source},
#include "UnwindQueryFixtures.def"
};
} // namespace unwind_query_fixture

constexpr std::uint64_t Base = 0xffff800012340000ULL;
constexpr std::uint64_t CodeBase = Base + 0x2700;
constexpr unsigned char CodeBytes[] = {0x90, 0x48, 0x83, 0xc4,
                                       0x28, 0xc3, 0x0f};
// A read-only data section of relocated pointers: slot i points to function
// i + 1.
constexpr std::uint64_t DataBase = Base + 0x3000, DataSlots = 8;
// Read-only data holding a UTF-8 and a UTF-16LE string.
constexpr std::uint64_t RodataBase = Base + 0x3100, RodataSize = 0x20;
// Unwritten data: the C library's stderr, copied in as an ELF program's,
// then data only code reaches.
constexpr std::uint64_t BssBase = Base + 0x3200, BssSize = 0x40;
/// The pointer data slot \p index holds: function_(index + 1), except the
/// last slot, which holds the UTF-16LE string.
std::uint64_t slotTarget(std::uint64_t index) {
  return index == DataSlots - 1 ? RodataBase + 8 : Base + 16 * (index + 1);
}
constexpr int ImageFunctions = 600;
constexpr std::uint64_t CodeSize = 16 * ImageFunctions;
/// The image's functions, one every 16 bytes but those \p absent, with the
/// user's edits applied (true created, false deleted), in address order.
std::vector<std::uint64_t>
listedFunctions(const std::map<std::uint64_t, bool> &edits,
                int imageFunctions = ImageFunctions,
                const std::set<std::uint64_t> &absent = {}) {
  std::vector<std::uint64_t> result;
  for (int i = 0; i < imageFunctions; ++i)
    if (!edits.count(Base + 16 * i) && !absent.count(Base + 16 * i))
      result.push_back(Base + 16 * i);
  for (const auto &[address, created] : edits)
    if (created)
      result.push_back(address);
  std::sort(result.begin(), result.end());
  return result;
}
/// In function-chunks.bin, function_6's bytes are a part of function_0 that
/// lies apart from its body.
constexpr std::uint64_t ChunkBegin = Base + 0x60;
struct MockSession {
  std::string path, error;
  std::map<uint64_t, Json> patches;
  /// Whether loading reads the debug information beside the input.
  bool debugInfo = true;
  /// Whether a load searches for the fixture PDB, and whether it found one.
  bool pdbSearch = true;
  bool pdbFound = false;
  bool pdbLoaded = false;
  /// Whether a load reads the DWARF of the DWARF fixtures.
  bool dwarfSearch = true;
  /// Whether a load reads the static symbol table of symtab.bin.
  bool symbolTable = true;
  /// Whether a load reads the MAP beside the MAP fixtures, and the MAP and
  /// DWARF files loaded into the image by choice.
  bool mapSearch = true;
  std::string mapLoaded, dwarfLoaded;
  int imageFunctions = ImageFunctions;
  /// Image functions the fixture does not list.
  std::set<std::uint64_t> absentFunctions;
  std::map<std::uint64_t, std::string> annotations, names;
  std::map<std::uint64_t, bool> functionEdits;
  /// What the user states of a function (neverd_func_edit), by entry.
  std::map<std::uint64_t, Json> functionAttributes;
  /// The user's data items, as neverd_items_json lists them.
  std::map<std::uint64_t, Json> items;
  /// The user's operand formats by address and operand index.
  std::map<std::uint64_t, std::map<int, Json>> operandFormats;
  /// The local types the user declared, and the fixture's they removed.
  std::vector<std::string> declaredTypes;
  std::set<std::string> forgottenTypes;
  /// The declarations in the order made, as the engine keeps them:
  /// {"language","source"} or {"forget":[name,...]}.
  Json declarations = Json::array();
  /// The type libraries joined beyond the image's own and those left out.
  Json libraryChoice = {{"added", Json::array()}, {"removed", Json::array()}};
  std::vector<std::uint64_t> functions = listedFunctions({});
  unsigned discoveryPolls = 0;
  bool discoveryPublished = false, discoveryRebuild = false;
  bool openingInventorySettled = false;
  neverd_load_progress_fn progress = nullptr;
  void *progressUser = nullptr;
  /// The loader the next load reads with, and the one the image was read
  /// with, in neverd_session_set_load_options JSON; null reads the sidecar.
  Json requestedLoad, loadedWith = {{"loader", "auto"}};
  /// Source-document tests distinguish page reuse from a fresh preparation,
  /// and refuse graph/IR reads against a different restricted pipeline.
  std::uint64_t preparedEntry = 0;
  unsigned sourcePrepares = 0, sourcePages = 0, sourceRenders = 0;
  unsigned RecoveryCalls = 0;
  unsigned computedStringQueries = 0;
  /// The functions the current neverd_warm_functions_json pass prepared.
  int warmed = 0;
  std::chrono::steady_clock::time_point warmDeadline;
  /// neverd_prepare_call_summaries_json calls this session answered.
  int summarySolves = 0;
  std::string preparedView;
  bool rejectedPreparation = false;
  bool wholeProgramPrepared = false;
  bool sourceCacheVMFixture() const {
    return path.ends_with("source-cache-evm.bin") ||
           path.ends_with("source-cache-sbf.bin");
  }
  bool sourceCacheFixture() const {
    return path.ends_with("source-export.bin") ||
           path.ends_with("source-export-fail.bin") ||
           path.ends_with("source-cache.bin") ||
           path.ends_with("source-cache-navigation.bin") ||
           path.ends_with("source-cache-virtual.bin") ||
           path.ends_with("source-cache-budget.bin") ||
           path.ends_with("source-cache-spilled.bin") ||
           path.ends_with("source-cache-metadata.bin") ||
           path.ends_with("source-cache-refresh-budget.bin") ||
           path.ends_with("source-cache-prepare-fail.bin") ||
           path.ends_with("source-cache-ordered.bin") ||
           path.ends_with("source-cache-unordered.bin") ||
           path.ends_with("source-cache-nested.bin") || sourceCacheVMFixture();
  }
};
MockSession *session(neverd_session_t s) {
  return static_cast<MockSession *>(s);
}
bool chunkedFixture(neverd_session_t s) {
  return session(s)->path.ends_with("function-chunks.bin");
}
/// In literal-names.bin, MSVC's names spell L"Wide" and the literal "Inline",
/// which lies among the code where function_32 would be.
constexpr std::uint64_t CodeLiteral = Base + 0x200;
bool literalFixture(neverd_session_t s) {
  return session(s)->path.ends_with("literal-names.bin");
}
std::uint64_t codeSize(neverd_session_t s) {
  // The last function of these is far larger than the others.
  if (session(s)->path.find("render-sizes") != std::string::npos ||
      session(s)->path.find("render-late") != std::string::npos)
    return CodeSize + 1024 * 1024;
  if (session(s)->path.ends_with("large-unsized.bin"))
    return 65536 + 129;
  return session(s)->path.ends_with("make-code.bin")
             ? CodeBase + sizeof(CodeBytes) - Base
             : CodeSize;
}
const char *copy(std::string value) {
  char *result = static_cast<char *>(std::malloc(value.size() + 1));
  std::memcpy(result, value.c_str(), value.size() + 1);
  return result;
}
Json read(const std::filesystem::path &path) {
  std::ifstream input(path);
  if (!input)
    return Json::array();
  return Json::parse(input);
}
} // namespace
extern "C" {
// A default SDK still exports these entry points, but has no guest support.
uint32_t neverd_emulation_features_v1(void) { return 0; }
const char *neverd_emulate_process_json(neverd_session_t, const char *,
                                        const char *, const char *) {
  return nullptr;
}
const char *neverd_emulate_driver_json(neverd_session_t, const char *,
                                       const neverd_driver_options_v1 *) {
  return nullptr;
}

neverd_session_t neverd_session_create() {
  std::puts("native stdout: session created");
  std::fflush(stdout);
  return new MockSession;
}
void neverd_session_destroy(neverd_session_t s) { delete session(s); }
void neverd_session_set_load_progress(neverd_session_t s,
                                      neverd_load_progress_fn callback,
                                      void *userData) {
  if (s) {
    session(s)->progress = callback;
    session(s)->progressUser = userData;
  }
}
namespace {
constexpr char FixturePdb[] = "fixture.pdb";
constexpr char FixturePdbKey[] = "123456789ABCDEF0123456789ABCDEF01";
constexpr char FixturePdbBytes[] = "matching fixture PDB";

bool symbolsFixture(const std::filesystem::path &input) {
  const auto name = input.filename();
  return name == "symbols-missing.bin" || name == "symbols-local.bin";
}

/// Where the fixture's symbol store keeps its PDB: beside the input, as
/// <dir>/symbols/<pdb>/<key>/<pdb>.
std::filesystem::path fixtureStorePdb(const std::filesystem::path &input) {
  return input.parent_path() / "symbols" / FixturePdb / FixturePdbKey /
         FixturePdb;
}

/// dwarf-embedded.bin carries DWARF in its own sections; dwarf-split.bin
/// has it in the .debug file beside it, when the test writes one.
bool dwarfFixture(const std::filesystem::path &input) {
  const auto name = input.filename();
  return name == "dwarf-embedded.bin" || name == "dwarf-split.bin";
}

/// symtab.bin alone has a static symbol table; read without it, its
/// functions have no names, as in a stripped image.
bool symbolTableFixture(const std::filesystem::path &input) {
  return input.filename() == "symtab.bin";
}

/// The MAP beside an input, <stem>.map, which a test writes when it wants
/// one.
std::filesystem::path fixtureMap(const std::filesystem::path &input) {
  auto map = input;
  map.replace_extension(".map");
  return map;
}
bool mapFixture(const std::filesystem::path &input) {
  return std::filesystem::is_regular_file(fixtureMap(input));
}
/// What the mock says of a MAP: one whose text says "other build" describes
/// another build.
Json mapFacts(const std::filesystem::path &map) {
  std::ifstream input(map, std::ios::binary);
  const std::string text((std::istreambuf_iterator<char>(input)), {});
  const bool other = text.find("other build") != std::string::npos;
  const auto shown = std::filesystem::absolute(map).u8string();
  Json facts{
      {"path", std::string(shown.begin(), shown.end())},
      {"dialect", "msvc"},
      {"functions", 2},
      {"data", 1},
      {"outside", 0},
      {"match", other ? "mismatch" : "verified"},
      {"names", {"map_function_0", "map_function_1"}},
      {"stamp",
       {{"map", other ? "5f5a6b7c" : "5f5a6b80"}, {"image", "5f5a6b80"}}}};
  if (other)
    facts["reason"] = "stamp";
  return facts;
}

bool matchingFixturePdb(const std::filesystem::path &path) {
  std::ifstream input(path, std::ios::binary);
  const std::string bytes((std::istreambuf_iterator<char>(input)), {});
  return bytes == FixturePdbBytes;
}
} // namespace

const char *neverd_pdb_reference_json(const char *path, const char *) {
  const auto input = std::filesystem::u8path(path);
  if (!symbolsFixture(input))
    return copy(Json{{"pdb", nullptr}}.dump());
  const auto utf8 = [](const std::filesystem::path &p) {
    const auto text = p.u8string();
    return std::string(text.begin(), text.end());
  };
  Json found = nullptr;
  Json rejected = Json::array();
  const std::pair<std::filesystem::path, const char *> candidates[] = {
      {input.parent_path() / FixturePdb, "beside"},
      {fixtureStorePdb(input), "store"}};
  for (const auto &[candidate, location] : candidates) {
    if (!std::filesystem::is_regular_file(candidate))
      continue;
    Json entry{{"path", utf8(candidate)}, {"location", location}};
    if (matchingFixturePdb(candidate)) {
      found = std::move(entry);
      break;
    }
    entry["reason"] = "mismatch";
    rejected.push_back(std::move(entry));
  }
  const std::string url = std::string("https://msdl.microsoft.com/download/"
                                      "symbols/") +
                          FixturePdb + "/" + FixturePdbKey + "/" + FixturePdb;
  return copy(Json{
      {"pdb",
       {{"file", FixturePdb},
        {"key", FixturePdbKey},
        {"recorded", FixturePdb},
        {"found", found},
        {"rejected", rejected},
        {"servers", Json::array({{{"url", url},
                                  {"path", utf8(fixtureStorePdb(input))}}})}}}}
                  .dump());
}

void neverd_session_set_pdb_search(neverd_session_t s, int enabled) {
  session(s)->pdbSearch = enabled != 0;
}

const char *neverd_dwarf_reference_json(const char *path) {
  const auto input = std::filesystem::u8path(path);
  if (!std::filesystem::is_regular_file(input))
    return copy(
        Json{{"dwarf", nullptr}, {"error", std::string("cannot read ") + path}}
            .dump());
  const auto utf8 = [](const std::filesystem::path &p) {
    const auto text = std::filesystem::absolute(p).u8string();
    return std::string(text.begin(), text.end());
  };
  if (input.filename() == "dwarf-embedded.bin")
    return copy(
        Json{{"dwarf", {{"path", utf8(input)}, {"location", "input"}}}}.dump());
  auto companion = input;
  companion += ".debug";
  if (input.filename() == "dwarf-split.bin" &&
      std::filesystem::is_regular_file(companion))
    return copy(
        Json{{"dwarf", {{"path", utf8(companion)}, {"location", "beside"}}}}
            .dump());
  return copy(Json{{"dwarf", nullptr}}.dump());
}

void neverd_session_set_dwarf_search(neverd_session_t s, int enabled) {
  session(s)->dwarfSearch = enabled != 0;
}

const char *neverd_symbol_table_reference_json(const char *path) {
  const auto input = std::filesystem::u8path(path);
  if (!std::filesystem::is_regular_file(input))
    return copy(Json{{"symbols", nullptr},
                     {"error", std::string("cannot read ") + path}}
                    .dump());
  if (!symbolTableFixture(input))
    return copy(Json{{"symbols", nullptr}}.dump());
  return copy(Json{{"symbols",
                    {{"table", ".symtab"},
                     {"count", 3},
                     {"names", {"function_0", "function_1", "function_2"}}}}}
                  .dump());
}

void neverd_session_set_symbol_table(neverd_session_t s, int enabled) {
  session(s)->symbolTable = enabled != 0;
}

const char *neverd_map_reference_json(const char *path) {
  const auto input = std::filesystem::u8path(path);
  if (!std::filesystem::is_regular_file(input))
    return copy(
        Json{{"map", nullptr}, {"error", std::string("cannot read ") + path}}
            .dump());
  if (!mapFixture(input))
    return copy(Json{{"map", nullptr}}.dump());
  return copy(Json{{"map", mapFacts(fixtureMap(input))}}.dump());
}

void neverd_session_set_map_search(neverd_session_t s, int enabled) {
  session(s)->mapSearch = enabled != 0;
}

const char *neverd_session_inspect_map_json(neverd_session_t s,
                                            const char *path) {
  const auto map = std::filesystem::u8path(path);
  if (!std::filesystem::is_regular_file(map) ||
      std::filesystem::file_size(map) == 0) {
    session(s)->error = "No function names in the selected MAP file";
    return nullptr;
  }
  return copy(mapFacts(map).dump());
}

int neverd_session_load_map(neverd_session_t s, const char *path,
                            int unchecked) {
  const auto map = std::filesystem::u8path(path);
  if (!std::filesystem::is_regular_file(map)) {
    session(s)->error = std::string("MAP file not found: ") + path;
    return 0;
  }
  if (mapFacts(map).value("match", "") == "mismatch" && unchecked != 1) {
    session(s)->error = std::string(path) + " describes another build";
    return 0;
  }
  session(s)->mapLoaded = path;
  return 1;
}

int neverd_session_load_dwarf(neverd_session_t s, const char *path) {
  if (!std::filesystem::exists(std::filesystem::u8path(path))) {
    session(s)->error = std::string("DWARF file not found: ") + path;
    return 0;
  }
  session(s)->dwarfLoaded = path;
  return 1;
}

int neverd_session_load(neverd_session_t s, const char *path) {
  const auto notify = [&](const char *phase, unsigned long long done) {
    if (session(s)->progress)
      session(s)->progress(session(s)->progressUser, phase, done, 1, path);
  };
  notify("image", 0);
  if (std::string(path).find("bad-input") != std::string::npos) {
    session(s)->error = "mock load failure";
    return 0;
  }
  session(s)->path = path;
  (void)neverd_byte_patches_load(s);
  project_files::migrate(std::filesystem::u8path(path));
  session(s)->loadedWith =
      session(s)->requestedLoad.is_null()
          ? read(projectFile(path, project_files::File::Load))
          : session(s)->requestedLoad;
  if (!session(s)->loadedWith.is_object())
    session(s)->loadedWith = {{"loader", "auto"}};
  // A large table for GUI paging tests; its functions are never executed.
  session(s)->imageFunctions =
      session(s)->path.find("prepare-views") != std::string::npos ? 65537
      : session(s)->path.ends_with("many-functions.bin")          ? 20000
      : session(s)->path.ends_with("large-unsized.bin")           ? 1
                                                        : ImageFunctions;
  session(s)->absentFunctions =
      chunkedFixture(s)   ? std::set<std::uint64_t>{ChunkBegin}
      : literalFixture(s) ? std::set<std::uint64_t>{CodeLiteral}
                          : std::set<std::uint64_t>{};
  session(s)->functions = listedFunctions({}, session(s)->imageFunctions,
                                          session(s)->absentFunctions);
  // The local fixture's PDB is beside it; the missing one's is found once a
  // download put it in the store.
  const auto input = std::filesystem::u8path(path);
  session(s)->pdbFound =
      session(s)->debugInfo && session(s)->pdbSearch &&
      (input.filename() == "symbols-local.bin" ||
       (symbolsFixture(input) && matchingFixturePdb(fixtureStorePdb(input))));
  // The engine reads the project's choice of type libraries as it loads.
  neverd_type_libraries_load(s);
  notify("ready", 1);
  return 1;
}
int neverd_session_is_loaded(neverd_session_t s) {
  return !session(s)->path.empty();
}
int neverd_apply_signature_file(neverd_session_t s, const char *path) {
  session(s)->error.clear();
  if (!std::ifstream(std::filesystem::u8path(path))) {
    session(s)->error = "mock signature file is missing";
    return -1;
  }
  return 0;
}
int neverd_auto_apply_signatures(neverd_session_t s, const char *path) {
  if (!std::filesystem::is_directory(std::filesystem::u8path(path))) {
    session(s)->error = "mock signature directory is missing";
    return -1;
  }
  return 0;
}
int neverd_session_analyze(neverd_session_t s) {
  if (session(s)->sourceCacheVMFixture()) {
    session(s)->wholeProgramPrepared = true;
    ++session(s)->sourcePrepares;
  }
  std::puts("python-style print during analysis");
  std::fflush(stdout);
  std::this_thread::sleep_for(std::chrono::milliseconds(1800));
  return 1;
}
const char *neverd_session_file_path(neverd_session_t s) {
  return copy(session(s)->path);
}
// The fixtures with a project to keep renders in.
const char *neverd_project_json(neverd_session_t s) {
  const auto &path = session(s)->path;
  return copy(path.find("render-store") == std::string::npos
                  ? std::string()
                  : Json{{"folder", path + ".neverd"}}.dump());
}
// Names files here; nothing compares it with a real SHA-256.
const char *neverd_sha256_hex(const unsigned char *data, size_t size) {
  std::uint64_t hash = 0xcbf29ce484222325ULL;
  char text[17];
  for (size_t index = 0; index != size; ++index) {
    hash ^= data[index];
    hash *= 0x100000001b3ULL;
  }
  std::snprintf(text, sizeof(text), "%016llx",
                static_cast<unsigned long long>(hash));
  return copy(text);
}
const char *neverd_session_arch_name(neverd_session_t s) {
  if (session(s)->path.ends_with("source-cache-evm.bin"))
    return copy("evm");
  if (session(s)->path.ends_with("source-cache-sbf.bin"))
    return copy("sbf");
  return copy("x86_64");
}
const char *neverd_session_format_name(neverd_session_t) { return copy("ELF"); }
int neverd_session_bitness(neverd_session_t) { return 64; }
unsigned long long neverd_session_file_size(neverd_session_t) { return 8192; }
neverd_va_t neverd_session_base_addr(neverd_session_t) { return Base; }
neverd_va_t neverd_session_entry_addr(neverd_session_t s) {
  return session(s)->path.find("unknown-entry") == std::string::npos ? Base : 0;
}
const char *neverd_session_load_diagnostics_json(neverd_session_t s) {
  if (s && session(s)->path.find("unknown-entry") != std::string::npos)
    return copy(Json::array({{{"code", "pe.entry_unmapped"},
                              {"message", "Fixture PE entry is unknown."}}})
                    .dump());
  return copy("[]");
}
int neverd_session_segment_count(neverd_session_t) { return 2; }
int neverd_session_section_count(neverd_session_t) { return 2; }
int neverd_session_import_count(neverd_session_t) { return 0; }
int neverd_session_export_count(neverd_session_t) { return 1; }
int neverd_session_symbol_count(neverd_session_t) { return 600; }
const char *neverd_last_error(neverd_session_t s) {
  return copy(session(s)->error);
}
void neverd_free_string(const char *value) {
  std::free(const_cast<char *>(value));
}
const char *neverd_version_number() { return copy("test-1.0"); }
// The mock loads any file as its fixture image, which it lists as a real
// engine lists a header's loader, before the binary file.
const char *neverd_identify_json(const char *path) {
  std::error_code error;
  const auto input =
      path
          ? std::filesystem::path(std::u8string(path, path + std::strlen(path)))
          : std::filesystem::path();
  if (!path || !std::filesystem::is_regular_file(input, error))
    return copy(Json{
        {"rows", Json::array()},
        {"error", std::string("not a regular file: ") + (path ? path : "")}}
                    .dump());
  Json rows = Json::array();
  rows.push_back({{"loader", "fixture"},
                  {"text", "Fixture image"},
                  {"processor", "x86_64"},
                  {"bits", 64},
                  {"endian", "little"},
                  {"loadable", true}});
  rows.push_back({{"loader", "binary"},
                  {"text", "Binary file"},
                  {"processor", ""},
                  {"bits", 0},
                  {"endian", "little"},
                  {"loadable", true}});
  return copy(Json{{"rows", rows}}.dump());
}
// The loader choice as the engine takes it: auto, evm, or a binary file
// with a processor; kept in the input's load options sidecar.
int neverd_session_set_load_options(neverd_session_t s, const char *json) {
  if (!json) {
    session(s)->requestedLoad = nullptr;
    return 0;
  }
  const Json options = Json::parse(json, nullptr, false);
  const std::string loader =
      options.is_object() ? options.value("loader", "auto") : "";
  // A binary file's processor is named, or read from the bytes when absent
  // or auto.
  static const std::set<std::string> processors{
      "", "auto", "x86", "x86_64", "arm", "thumb", "aarch64"};
  if ((loader != "auto" && loader != "evm" && loader != "binary") ||
      (loader == "binary" &&
       !processors.count(options.value("processor", "")))) {
    session(s)->error = "mock: unusable load options";
    return -1;
  }
  session(s)->requestedLoad = options;
  return 0;
}
const char *neverd_session_load_options_json(neverd_session_t s) {
  return copy(session(s)->loadedWith.dump());
}
void neverd_session_set_debug_info_enabled(neverd_session_t s, int enabled) {
  session(s)->debugInfo = enabled != 0;
}
const char *neverd_headers_json(neverd_session_t s) {
  // The Rust and Go fixtures read in their own language too.
  const std::string runtime =
      session(s)->path.ends_with("pseudocode-rust.bin") ? "rust"
      : session(s)->path.ends_with("pseudocode-go.bin") ? "go"
      : (session(s)->path.ends_with("pseudocode-cpp.bin") ||
         session(s)->path.ends_with("virtual-target-names.bin") ||
         session(s)->path.ends_with("code-edits-cpp.bin") ||
         session(s)->path.ends_with("code-folding-cpp.bin") ||
         session(s)->path.ends_with("local-references-cpp.bin"))
          ? "cpp"
          : "c";
  Json pseudocode = Json::array({"c"});
  if (runtime != "c")
    pseudocode.push_back(runtime);
  Json result{{"language",
               {{"runtime", runtime},
                {"secondary", Json::array()},
                {"evidence", Json::array()},
                {"pseudocode", pseudocode}}}};
  if (session(s)->path.ends_with("symbols-missing.bin") ||
      session(s)->path.ends_with("symbols-local.bin")) {
    result["debug_info"] = {
        {"enabled", session(s)->debugInfo},
        {"kind",
         session(s)->pdbLoaded || session(s)->pdbFound ? "pdb" : "none"}};
    result["dynamic"]["pdb_symbol"] = {
        {"file", "fixture.pdb"}, {"key", "123456789ABCDEF0123456789ABCDEF01"}};
  }
  if (dwarfFixture(std::filesystem::u8path(session(s)->path))) {
    const bool read = session(s)->debugInfo && session(s)->dwarfSearch;
    result["debug_info"] = {{"enabled", session(s)->debugInfo},
                            {"kind", read ? "dwarf" : "none"},
                            {"path", read ? session(s)->path : ""}};
  }
  // The MAP beside an input loads when nothing declined it and it is of the
  // input's build, or by choice, as does a DWARF file.
  const auto input = std::filesystem::u8path(session(s)->path);
  std::string map = session(s)->mapLoaded;
  if (map.empty() && mapFixture(input) && session(s)->debugInfo &&
      session(s)->mapSearch &&
      mapFacts(fixtureMap(input)).value("match", "") != "mismatch") {
    const auto beside = fixtureMap(input).u8string();
    map.assign(beside.begin(), beside.end());
  }
  Json files = Json::array();
  if (!session(s)->dwarfLoaded.empty())
    files.push_back(
        {{"kind", "dwarf"}, {"path", session(s)->dwarfLoaded}, {"names", 2}});
  if (!map.empty())
    files.push_back({{"kind", "map"},
                     {"path", map},
                     {"names", 2},
                     {"dialect", "msvc"},
                     {"match", "verified"},
                     {"functions", 2}});
  // A PDB the fixture loaded comes first, as its names outrank a MAP's.
  if (files.empty() && !mapFixture(input))
    return copy(result.dump());
  auto &debug = result["debug_info"];
  if (!debug.is_object())
    debug = {
        {"enabled", session(s)->debugInfo}, {"kind", "none"}, {"path", ""}};
  if (debug.value("kind", "none") == "none" && !files.empty()) {
    debug["kind"] = files.front().at("kind");
    debug["path"] = files.front().at("path");
  }
  debug["files"] = files;
  return copy(result.dump());
}

const char *neverd_session_inspect_pdb_json(neverd_session_t s,
                                            const char *path) {
  std::ifstream input(std::filesystem::u8path(path), std::ios::binary);
  std::string bytes((std::istreambuf_iterator<char>(input)), {});
  if (bytes != "matching fixture PDB") {
    session(s)->error = "fixture PDB identity mismatch";
    return nullptr;
  }
  return copy(
      Json{{"verified", true}, {"names", Json::array()}, {"name_count", 1}}
          .dump());
}

int neverd_session_load_pdb(neverd_session_t s, const char *path) {
  const auto inspected = neverd_session_inspect_pdb_json(s, path);
  if (!inspected)
    return 0;
  neverd_free_string(inspected);
  session(s)->pdbLoaded = true;
  return 1;
}

// Deterministic fixture-only identity. The real engine uses SHA-256; the
// production real-engine test verifies that digest against Python hashlib.
std::string fixtureDigest(neverd_session_t s) {
  std::ifstream input(std::filesystem::u8path(session(s)->path),
                      std::ios::binary);
  std::uint64_t value = 1469598103934665603ULL;
  char byte;
  while (input.get(byte)) {
    value ^= static_cast<unsigned char>(byte);
    value *= 1099511628211ULL;
  }
  auto digest = hexAddress(value).substr(2);
  digest.insert(0, 16 - digest.size(), '0');
  return digest + digest + digest + digest;
}
const char *neverd_session_input_sha256(neverd_session_t s) {
  return copy(fixtureDigest(s));
}
const char *neverd_dashboard_json(neverd_session_t s) {
  return copy(Json{{"hashes", {{"sha256", fixtureDigest(s)}}}}.dump());
}
int neverd_func_count(neverd_session_t s) {
  auto &state = *session(s);
  if (state.path.ends_with("chooser-refresh.bin") &&
      std::filesystem::exists(
          std::filesystem::u8path(state.path + ".discover")) &&
      std::find(state.functions.begin(), state.functions.end(), Base + 8) ==
          state.functions.end())
    state.functions.insert(std::upper_bound(state.functions.begin(),
                                            state.functions.end(), Base + 8),
                           Base + 8);
  return static_cast<int>(session(s)->functions.size());
}
// The ordering fixture publishes one new identity. Its first listing rebuild
// waits for the test to release it, making request ordering observable without
// comparing elapsed times on a loaded test host.
int neverd_session_discover_functions(neverd_session_t s) {
  auto &state = *session(s);
  if (state.path.find("discovery-fail") != std::string::npos) {
    state.error = "Fixture discovery failed";
    return -1;
  }
#ifdef NEVERD_TEST_STEPPED_DISCOVERY
  if (state.path.find("discovery-order") != std::string::npos &&
      state.discoveryPolls == 0) {
    state.error = "Stepped fixture was called synchronously";
    return -1;
  }
#endif
  if (state.path.find("discovery-order") != std::string::npos &&
      !state.discoveryPublished) {
    if (std::filesystem::exists(
            std::filesystem::u8path(state.path + ".pause-discovery"))) {
      std::ofstream(std::filesystem::u8path(state.path + ".discovery-waiting"))
          << "waiting";
      if (!discovery_fixture::waitFor(state.path + ".finish-discovery")) {
        state.error = "Fixture discovery gate timed out";
        return -1;
      }
    }
    state.discoveryPublished = true;
    state.functions.push_back(Base + CodeSize);
  }
  // summaries-discover.bin discovers one function too, without a gate.
  if (state.path.find("summaries-discover") != std::string::npos &&
      !state.discoveryPublished) {
    state.discoveryPublished = true;
    state.functions.push_back(Base + CodeSize);
  }
  return neverd_func_count(s);
}
int neverd_session_discover_functions_cancellable(neverd_session_t s,
                                                  neverd_cancel_probe_fn stop,
                                                  void *context) {
  auto &state = *session(s);
  const auto marker = [&](const char *suffix) {
    return std::filesystem::u8path(state.path + suffix);
  };
  if (std::filesystem::exists(marker(".pause-opening-discovery"))) {
    std::ofstream(marker(".opening-discovery-waiting")) << "waiting";
    if (!discovery_fixture::waitFor(state.path + ".finish-opening-discovery",
                                    stop, context)) {
      if (stop && stop(context)) {
        std::ofstream(marker(".opening-discovery-cancelled")) << "cancelled";
        return -2;
      }
      return -1;
    }
  }
  const int count = neverd_session_discover_functions(s);
  state.openingInventorySettled = count >= 0;
  return count;
}
#ifdef NEVERD_TEST_STEPPED_DISCOVERY
NEVERD_API int neverd_session_discover_functions_step(neverd_session_t s) {
  auto &state = *session(s);
  if (state.path.find("discovery-sync-only") != std::string::npos) {
    state.error = "Client did not opt in to snapshot ownership";
    return -1;
  }
  if (state.path.find("discovery-fail") != std::string::npos) {
    state.error = "Fixture discovery failed";
    return -1;
  }
  if (state.path.find("discovery-order") != std::string::npos &&
      !state.discoveryPolls++)
    return 0;
  return neverd_session_discover_functions(s) < 0 ? -1 : 1;
}
#endif
neverd_va_t neverd_func_entry(neverd_session_t s, int index) {
  auto &state = *session(s);
  if (index == 0 && state.discoveryPublished && !state.discoveryRebuild) {
    state.discoveryRebuild = true;
    std::ofstream(std::filesystem::u8path(state.path + ".rebuild"))
        << "started";
    discovery_fixture::waitFor(state.path + ".continue");
  }
  const auto &functions = session(s)->functions;
  return index >= 0 && index < static_cast<int>(functions.size())
             ? functions[index]
             : 0;
}
// Up to the next function, at most the 16 bytes of an image function.
int neverd_func_size(neverd_session_t s, int index) {
  if (session(s)->path.ends_with("large-unsized.bin"))
    return 0;
  const auto &functions = session(s)->functions;
  if (index < 0 || index >= static_cast<int>(functions.size()))
    return 16;
  if (session(s)->path.find("render-late") != std::string::npos &&
      index + 1 == static_cast<int>(functions.size()))
    return 900;
  // Functions of several sizes, none in the order of their addresses: the last
  // is far larger than the others, and the engine knows no size for the one
  // before it.
  if (session(s)->path.find("render-sizes") != std::string::npos) {
    const int fromEnd = static_cast<int>(functions.size()) - index;
    return fromEnd == 1 ? 1024 * 1024 : fromEnd == 2 ? 0 : 16 - (index * 5) % 8;
  }
  const auto end = index + 1 < static_cast<int>(functions.size())
                       ? functions[index + 1]
                       : Base + codeSize(s);
  return static_cast<int>(std::min<std::uint64_t>(16, end - functions[index]));
}
const char *neverd_func_name(neverd_session_t s, int index) {
  const auto address = neverd_func_entry(s, index);
  if (address == Base + 8 && session(s)->path.ends_with("chooser-refresh.bin"))
    return copy("function_discovered");
  auto it = session(s)->names.find(address);
  if (it == session(s)->names.end() && address == Base + 0x150 &&
      session(s)->path.ends_with("pseudocode-navigation.bin"))
    return copy("_ZN3BarC1Ev");
  if (it != session(s)->names.end())
    return copy(it->second);
  if (address == Base &&
      (session(s)->path.ends_with("source-cache-ordered.bin") ||
       session(s)->path.ends_with("source-cache-unordered.bin") ||
       session(s)->path.ends_with("source-cache-nested.bin")))
    return copy("sub_" + hexAddress(address).substr(2));
  const bool named =
      session(s)->symbolTable ||
      !symbolTableFixture(std::filesystem::u8path(session(s)->path));
  if (named && (address - Base) % 16 == 0)
    return copy("function_" + std::to_string((address - Base) / 16));
  char name[32];
  std::snprintf(name, sizeof name, "sub_%llX",
                static_cast<unsigned long long>(address));
  return copy(name);
}
int neverd_func_find_by_addr(neverd_session_t s, neverd_va_t address) {
  const auto &functions = session(s)->functions;
  const auto it = std::lower_bound(functions.begin(), functions.end(), address);
  return it != functions.end() && *it == address
             ? static_cast<int>(it - functions.begin())
             : -1;
}
int neverd_func_find_by_name(neverd_session_t s, const char *name) {
  if (std::string(name).starts_with("delayed_")) {
    std::puts("fixture delayed lookup started");
    std::fflush(stdout);
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    return std::string(name) == "delayed_function" ? 22 : -1;
  }
  for (int i = 0, count = neverd_func_count(s); i < count; ++i) {
    const auto *value = neverd_func_name(s, i);
    const bool match = std::string(value) == name;
    neverd_free_string(value);
    if (match)
      return i;
  }
  return -1;
}
const char *neverd_resolve_addr(neverd_session_t s, neverd_va_t address) {
  const auto index = neverd_func_find_by_addr(s, address);
  if (index < 0)
    return nullptr;
  const auto *raw = neverd_func_name(s, index);
  const std::string name(raw);
  neverd_free_string(raw);
  return copy(Json{
      {"type", "function"},
      {"addr", hexAddress(address)},
      {"name", name},
      {"display_name", name},
      {"linkage_name",
       name}}.dump());
}
int mock_original_bytes(neverd_session_t, neverd_va_t address,
                        unsigned char *buffer, int size) {
  if (size >= 0 && address >= CodeBase &&
      address - CodeBase < sizeof(CodeBytes)) {
    const auto available = static_cast<int>(
        std::min<std::uint64_t>(size, CodeBase + sizeof(CodeBytes) - address));
    std::copy_n(CodeBytes + (address - CodeBase), available, buffer);
    return available;
  }
  if (size >= 0 && address >= RodataBase && address - RodataBase < RodataSize) {
    // "\u4e2d\u6587" in UTF-8 at +0 and "Wide" in UTF-16LE at +8, zero filled.
    static constexpr unsigned char Rodata[RodataSize] = {
        0xe4, 0xb8, 0xad, 0xe6, 0x96, 0x87, 0, 0, 'W', 0, 'i', 0, 'd', 0, 'e'};
    const auto available = static_cast<int>(
        std::min<std::uint64_t>(size, RodataBase + RodataSize - address));
    std::copy_n(Rodata + (address - RodataBase), available, buffer);
    return available;
  }
  if (size >= 0 && address >= DataBase && address - DataBase < DataSlots * 8) {
    const auto available = static_cast<int>(
        std::min<std::uint64_t>(size, DataBase + DataSlots * 8 - address));
    for (int i = 0; i < available; ++i) {
      const auto offset = address - DataBase + i;
      const std::uint64_t pointer = slotTarget(offset / 8);
      buffer[i] = static_cast<unsigned char>(pointer >> (8 * (offset % 8)));
    }
    return available;
  }
  if (address < Base || address - Base >= 9600 || size < 0)
    return 0;
  // Each 16-byte function body is the byte ramp 00 01 02 ... 0f.
  const auto available =
      static_cast<int>(std::min<std::uint64_t>(size, Base + 9600 - address));
  for (int i = 0; i < available; ++i)
    buffer[i] = static_cast<unsigned char>((address - Base + i) & 0xf);
  return available;
}
// Each 16-byte fixture function is one-byte instructions: nops, a jump back
// to its entry at offset 8 and a return at offset 15.
constexpr std::uint64_t JumpOffset = 8, ReturnOffset = 15;
/// Functions with stack frames: offset -> mnemonic, operands, stack pointer
/// move and, for a conditional jump, its target offset.
struct FrameRow {
  const char *mnemonic, *operands;
  int move;
  int branch = -1;
};
/// function_5 keeps a frame without a frame pointer.  Its loop back to the
/// entry restores the stack pointer, and the code after the loop is
/// unreachable.
const std::map<std::uint64_t, FrameRow> FrameFunction = {
    {0, {"push", "rbx", -8}},
    {1, {"sub", "rsp, 0x20", -0x20}},
    {2, {"mov", "qword ptr [rsp + 0x18], rax", 0}},
    {3, {"lea", "rdi, [rsp + 8]", 0}},
    {4, {"mov", "rax, qword ptr [rsp + 0x30]", 0}},
    {5, {"movups", "xmmword ptr [rsp + 8], xmm0", 0}},
    {6, {"add", "rsp, 0x20", 0x20}},
    {7, {"pop", "rbx", 8}},
    {9, {"mov", "rax, qword ptr [rsp + 8]", 0}},
};
constexpr std::uint64_t FrameFunctionEntry = Base + 0x50;
/// function_6 reaches offset 4 both past a push and around it, so the stack
/// pointer's distance there is unknown.
const std::map<std::uint64_t, FrameRow> JoinFunction = {
    {0, {"push", "rbx", -8}},
    {1, {"mov", "rax, qword ptr [rsp]", 0}},
    {2, {"je", "4", 0, 4}},
    {3, {"push", "rcx", -8}},
    {4, {"mov", "rax, qword ptr [rsp + 8]", 0}},
    {7, {"ret", "", 0}},
};
constexpr std::uint64_t JoinFunctionEntry = Base + 0x60;
/// In local-types.bin, function_7 reads a _DEVICE through rcx: its Links'
/// Flink and its Type, then takes the address of its Links' Blink.
const std::map<std::uint64_t, FrameRow> RecordFunction = {
    {0, {"mov", "rax, qword ptr [rcx + 8]", 0}},
    {1, {"movzx", "edx, word ptr [rcx]", 0}},
    {2, {"lea", "r8, [rcx + 0x10]", 0}},
    {3, {"add", "rcx, 0x18", 0}},
};
constexpr std::uint64_t RecordFunctionEntry = Base + 0x70;

Json fixtureInstructions(neverd_va_t address, int count, bool flow, bool stack,
                         bool records = false) {
  Json result = Json::array();
  if (address >= CodeBase && address < CodeBase + sizeof(CodeBytes)) {
    for (int i = 0; i < count; ++i) {
      const auto offset = address - CodeBase;
      if (offset != 0 && offset != 1 && offset != 5)
        break; // The last byte is a truncated x86 opcode.
      const bool add = offset == 1, ret = offset == 5;
      Json row{{"addr", hexAddress(address)},
               {"size", add ? 4 : 1},
               {"mnemonic", add   ? "add"
                            : ret ? "ret"
                                  : "nop"},
               {"op_str", add ? "rsp, 0x28" : ""},
               {"bytes", add   ? "4883c428"
                         : ret ? "c3"
                               : "90"}};
      if (flow && ret)
        row["flow"] = "ret";
      result.push_back(std::move(row));
      address += add ? 4 : 1;
    }
    return result;
  }
  for (int i = 0; i < count && address >= Base && address + i - Base < 9600;
       ++i) {
    const auto at = address + i;
    const auto offset = (at - Base) % 16;
    const auto entry = at - offset;
    Json row = {{"addr", hexAddress(at)},
                {"size", 1},
                {"mnemonic", "nop"},
                {"op_str", ""},
                {"bytes", "90"}};
    if (stack)
      row["sp"] = 0;
    const auto *rows = entry == FrameFunctionEntry  ? &FrameFunction
                       : entry == JoinFunctionEntry ? &JoinFunction
                       : records && entry == RecordFunctionEntry
                           ? &RecordFunction
                           : nullptr;
    if (const auto frame = rows ? rows->find(offset) : FrameFunction.end();
        rows && frame != rows->end()) {
      row["mnemonic"] = frame->second.mnemonic;
      row["op_str"] = frame->second.operands;
      if (stack)
        row["sp"] = frame->second.move;
      if (flow && frame->second.branch >= 0) {
        row["op_str"] = hexAddress(entry + frame->second.branch);
        row["flow"] = "cjump";
        row["target"] = hexAddress(entry + frame->second.branch);
      } else if (flow && std::string_view(frame->second.mnemonic) == "ret") {
        row["flow"] = "ret";
      }
    }
    if (offset == JumpOffset) {
      row["mnemonic"] = "jmp";
      row["op_str"] = hexAddress(entry);
      row["bytes"] = "eb";
      if (flow) {
        row["flow"] = "jump";
        row["target"] = hexAddress(entry);
      }
    } else if (offset == ReturnOffset) {
      row["mnemonic"] = "ret";
      row["bytes"] = "c3";
      if (flow)
        row["flow"] = "ret";
    }
    result.push_back(std::move(row));
  }
  return result;
}
// The object inspector names a ".pyc" input Python; it reads no other.
const char *neverd_object_inspector_json_v1(const char *path, const char *,
                                            neverd_cancel_probe_fn, void *) {
  if (!path || !std::string(path).ends_with(".pyc"))
    return copy(Json{{"schema_version", 1}, {"status", "error"}}.dump());
  return copy(
      Json{{"schema_version", 1},
           {"status", "ok"},
           {"summary", {{"file_kind", "bytecode"}, {"format", "python"}}}}
          .dump());
}

// A Python input: a module whose source the engine reconstructs, and a
// function it reads as instructions only.
const char *neverd_python_recover_json_v1(const char *path, const char *, int,
                                          neverd_cancel_probe_fn, void *) {
  if (!path || !std::string(path).ends_with(".pyc"))
    return copy(
        Json{{"status", "unsupported"}, {"functions", Json::array()}}.dump());
  const Json module{{"id", 0},
                    {"name", "<module>"},
                    {"qualified_name", "<module>"},
                    {"first_line", 1},
                    {"status", "reconstructed_source"},
                    {"source", "KEY = [19, 55]\ndef check(s):\n    pass\n"},
                    {"diagnostics", Json::array()}};
  const Json check{
      {"id", 1},
      {"name", "check"},
      {"qualified_name", "check"},
      {"first_line", 2},
      {"status", "disassembly_only"},
      {"instructions",
       Json::array({{{"pc", 0}, {"opcode", "RESUME"}, {"operand", 0}},
                    {{"pc", 2},
                     {"opcode", "LOAD_GLOBAL"},
                     {"operand", 1},
                     {"argument", "KEY"},
                     {"original_line", 3}},
                    {{"pc", 12},
                     {"opcode", "LOAD_CONST"},
                     {"operand", 1},
                     {"argument", "constants[1]"},
                     {"original_line", 3}},
                    {{"pc", 14},
                     {"opcode", "POP_JUMP_IF_FALSE"},
                     {"operand", 3},
                     {"target", 22},
                     {"original_line", 3}}})},
      {"constants", Json::array({nullptr, "b'uU|:' ... (cut)"})},
      {"names", Json::array({"KEY"})},
      {"locals", Json::array({"s"})},
      {"diagnostics",
       Json::array({{{"offset", 40}, {"message", "unproved"}}})}};
  return copy(Json{{"schema", "language-recovery-v1"},
                   {"status", "disassembly_only"},
                   {"diagnostics", Json::array()},
                   {"functions", Json::array({module, check})}}
                  .dump());
}

// A WebAssembly module: add, whose C is three lines, wide, which the C
// leaves out, and two bytes placed at 0x400.
const char *neverd_wasm_recover_json_v1(const char *path, const char *options,
                                        neverd_cancel_probe_fn, void *) {
  if (!path || !std::string(path).ends_with(".wasm"))
    return copy(Json{{"ok", false}, {"error", "not a module"}}.dump());
  const auto chosen =
      options && *options ? Json::parse(options) : Json::object();
  const bool code = chosen.value("source", true);
  const auto named = chosen.value("functions", Json::array());
  const auto selected = [&](const char *name) {
    return named.empty() ||
           std::find(named.begin(), named.end(), Json(name)) != named.end();
  };
  Json add{{"index", 0},
           {"name", "add"},
           {"code_offset", "0x24"},
           {"body_size", 7},
           {"entry", "0x0"}};
  Json wide{{"index", 1},
            {"name", "wide"},
            {"code_offset", "0x30"},
            {"body_size", 40},
            {"entry", "0x10"}};
  if (!code || !selected("add"))
    add["selected"] = false;
  if (!code || !selected("wide"))
    wide["selected"] = false;
  else
    wide["refusal"] = "reads v128 values";
  Json report{{"ok", true},
              {"functions", Json::array({add, wide})},
              {"data", Json::array({{{"file_offset", "0x8"},
                                     {"size", 2},
                                     {"active", true},
                                     {"memory", 0},
                                     {"address", "0x400"}}})}};
  if (code)
    report["source"] = selected("add") ? "int32_t add(int32_t a0, int32_t a1) "
                                         "{\n    return a0 + a1;\n}\n"
                                       : "";
  return copy(report.dump());
}
const char *neverd_disasm_json(neverd_session_t s, neverd_va_t address,
                               int count) {
  auto &state = *session(s);
  state.error.clear();
  auto rows = fixtureInstructions(address, count, false, false,
                                  state.path.ends_with("local-types.bin"));
  // The engine stops where no ARM or Thumb mode is known, keeps the rows
  // before it and says why: here at the code's third instruction.
  if (state.path.ends_with("mode-gap.bin")) {
    Json kept = Json::array();
    for (auto &row : rows)
      if (std::stoull(row.at("addr").get<std::string>(), nullptr, 16) <
          CodeBase + 5)
        kept.push_back(std::move(row));
    if (static_cast<int>(kept.size()) < count)
      state.error = "unknown or conflicting instruction mode at address";
    rows = std::move(kept);
  }
  return copy(rows.dump());
}
const char *neverd_disasm_json_ex(neverd_session_t s, neverd_va_t address,
                                  int count, unsigned options) {
  session(s)->error.clear();
  if (session(s)->path.ends_with("large-unsized.bin")) {
    Json rows = Json::array();
    for (int i = 0;
         i < count && address >= Base && address < Base + codeSize(s);
         ++i, ++address) {
      const bool end = address + 1 == Base + codeSize(s);
      rows.push_back({{"addr", hexAddress(address)},
                      {"size", 1},
                      {"mnemonic", end ? "ret" : "nop"},
                      {"op_str", ""},
                      {"bytes", end ? "c3" : "90"},
                      {"flow", end ? "ret" : "none"}});
    }
    return copy(rows.dump());
  }
  return copy(fixtureInstructions(address, count, options & NEVERD_DISASM_FLOW,
                                  options & NEVERD_DISASM_STACK,
                                  session(s)->path.ends_with("local-types.bin"))
                  .dump());
}
const char *neverd_warm_functions_json(neverd_session_t s,
                                       neverd_va_t firstEntry,
                                       int maxFunctions) {
  auto &state = *session(s);
  state.error.clear();
  maxFunctions = std::clamp(maxFunctions, 1, 4096);
  if (state.path.find("prepare-views") != std::string::npos ||
      state.path.find("costly-warm-page") != std::string::npos) {
    if (firstEntry && std::filesystem::exists(std::filesystem::u8path(
                          state.path + ".check-opening-inventory"))) {
      std::ofstream(std::filesystem::u8path(state.path + ".opening-warm-order"))
          << (state.openingInventorySettled ? "settled" : "unsettled");
    }
    std::puts("fixture view preparation started");
    std::fflush(stdout);
    if (state.path.ends_with("prepare-views-fail.bin")) {
      state.error = "fixture view preparation failed";
      return nullptr;
    }
    if (std::filesystem::exists(
            std::filesystem::u8path(state.path + ".pause-preparation")) &&
        !discovery_fixture::waitFor(state.path + ".finish-preparation")) {
      state.error = "fixture view preparation gate timed out";
      return nullptr;
    }
  }
  if (state.path.find("warm-unavailable") != std::string::npos)
    return copy(Json{
        {"available", false},
        {"prepared", 0},
        {"full", false},
        {"next_entry",
         nullptr}}.dump());
  // summaries-discover.bin's summaries describe the functions discovery
  // finds: warming it before discovery reads another inventory.
  if (state.path.find("summaries-discover") != std::string::npos &&
      !state.discoveryPublished)
    return copy(Json{
        {"available", false},
        {"prepared", 0},
        {"full", false},
        {"next_entry",
         nullptr}}.dump());
  if (state.path.find("costly-warm-page") != std::string::npos &&
      firstEntry == Base + 64)
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
  if (firstEntry == 0)
    state.warmed = 0;
  // warm-slow.bin takes long enough per step for heartbeats to show a pass;
  // so does summaries-ready.bin, for its call-summary job.
  if (state.path.find("warm-slow") != std::string::npos ||
      state.path.find("summaries-ready") != std::string::npos) {
    // Keep the pass observable without accumulating late timer wakeups at
    // every chunk. The real worker's scheduling and batch sizes stay intact.
    if (state.warmed == 0)
      state.warmDeadline = std::chrono::steady_clock::now();
    state.warmDeadline += std::chrono::milliseconds(20);
    std::this_thread::sleep_until(state.warmDeadline);
  }
  auto next = std::lower_bound(state.functions.begin(), state.functions.end(),
                               firstEntry);
  int prepared = 0;
  for (; next != state.functions.end() && prepared < maxFunctions; ++next)
    ++prepared;
  // warm-full.bin holds eight prepared functions.
  const bool full = state.path.find("warm-full") != std::string::npos &&
                    state.warmed + prepared > 8;
  if (full)
    prepared = 8 - state.warmed;
  state.warmed += prepared;
  // Only the summaries-ready.bin, summaries-discover.bin and
  // summaries-fail.bin images have call summaries to solve.
  const bool summaries =
      state.path.find("summaries-ready") != std::string::npos ||
      state.path.find("summaries-discover") != std::string::npos ||
      state.path.find("summaries-fail") != std::string::npos;
  return copy(Json{
      {"available", true},
      {"prepared", prepared},
      {"full", full},
      {"next_entry",
       next == state.functions.end() ? Json(nullptr) : Json(hexAddress(*next))},
      {"call_summaries",
       summaries}}.dump());
}
const char *neverd_warm_initial_view_json(neverd_session_t s) {
  if (session(s)->path.find("initial-root-") == std::string::npos)
    return neverd_warm_functions_json(s, 0, 1);
  return copy(Json{{"available", true},
                   {"prepared", 1},
                   {"initial_entry", hexAddress(Base + 64)}}
                  .dump());
}
const char *neverd_prepare_call_summaries_json(neverd_session_t s) {
  auto &state = *session(s);
  state.error.clear();
  // summaries-ready.bin solves them, summaries-fail.bin fails; any other
  // image has none, as one that is not x86-64.
  if (state.path.find("summaries-fail") != std::string::npos) {
    state.error = "call summary preparation failed: fixture";
    return nullptr;
  }
  const bool available =
      state.path.find("summaries-ready") != std::string::npos ||
      state.path.find("summaries-discover") != std::string::npos;
  ++state.summarySolves;
  return copy(Json{{"available", available}, {"ready", available}}.dump());
}
// The callees of an image whose summaries a solve made ready are its
// functions, read ahead in their order.
const char *neverd_prefill_callees_json(neverd_session_t s, int first,
                                        int maxCallees) {
  auto &state = *session(s);
  state.error.clear();
  const bool available =
      state.summarySolves > 0 &&
      (state.path.find("summaries-ready") != std::string::npos ||
       state.path.find("summaries-discover") != std::string::npos);
  // Long enough for a request to come while it reads ahead.
  if (state.path.find("slow-prefill") != std::string::npos)
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
  const size_t total = state.functions.size();
  const size_t from = std::min<size_t>(std::max(first, 0), total);
  const size_t count =
      available
          ? std::min<size_t>(std::clamp(maxCallees, 1, 4096), total - from)
          : 0;
  const bool more = available && from + count < total;
  return copy(Json{{"available", available},
                   {"prepared", count},
                   {"full", false},
                   {"next", more ? Json(from + count) : Json(nullptr)}}
                  .dump());
}
const char *neverd_code_refs_json(neverd_session_t s, neverd_va_t firstEntry,
                                  int maxFunctions) {
  session(s)->error.clear();
  if (session(s)->path.ends_with("source-cache-evm.bin")) {
    session(s)->error = "Reference indexing is unsupported for EVM";
    return nullptr;
  }
  maxFunctions = std::clamp(maxFunctions, 1, 4096);
  Json refs = Json::array();
  int first =
      firstEntry <= Base ? 0 : static_cast<int>((firstEntry - Base + 15) / 16);
  int index = first;
  for (; index < 600 && index < first + maxFunctions; ++index) {
    const auto entry = Base + 16 * static_cast<std::uint64_t>(index);
    refs.push_back({hexAddress(entry + JumpOffset), hexAddress(entry), "jump"});
    if (session(s)->path.find("xrefs-") != std::string::npos && index == 22)
      refs.push_back({hexAddress(entry + 3), hexAddress(Base + 0x140), "call"});
    // function_3 calls function_2 through data slot 1.
    if (index == 3)
      refs.push_back({hexAddress(entry + 4), hexAddress(Base + 0x20), "icall"});
    // function_7 takes the UTF-8 string's address, reads the slot that
    // holds the UTF-16LE string's, and points into both strings: at the
    // second character of the UTF-8 one and at an odd byte of the other.
    if (index == 7) {
      refs.push_back({hexAddress(entry + 2), hexAddress(RodataBase), "offset"});
      refs.push_back({hexAddress(entry + 3),
                      hexAddress(DataBase + (DataSlots - 1) * 8), "read", 8});
      refs.push_back(
          {hexAddress(entry + 4), hexAddress(RodataBase + 3), "offset"});
      refs.push_back(
          {hexAddress(entry + 5), hexAddress(RodataBase + 11), "offset"});
      // It also reads eight bytes of unwritten data no symbol names.
      refs.push_back(
          {hexAddress(entry + 6), hexAddress(BssBase + 0x30), "read", 8});
    }
  }
  return copy(
      Json{{"refs", refs},
           {"next_entry",
            index < 600 ? Json(hexAddress(Base + 16 * index)) : Json(nullptr)},
           {"function_count", 600}}
          .dump());
}
} // extern "C"

// Internal helpers return C++ objects; only the SDK entry points use C linkage.
namespace {
/// The call graph of call_paths and call_tree: function_0 calls function_1
/// and function_3, function_1 to function_3 each call the next, and
/// function_3 calls function_2 back through data slot 1, at the
/// instruction neverd_code_refs_json lists.
struct MockCall {
  int from, to;
  const char *kind;
  int site;
};
constexpr MockCall MockCalls[] = {{0, 1, "call", 1}, {0, 3, "call", 2},
                                  {1, 2, "call", 1}, {2, 3, "call", 1},
                                  {3, 4, "call", 1}, {3, 2, "indirect", 4}};

std::string mockNodeAddress(int index) {
  return hexAddress(Base + 16 * static_cast<std::uint64_t>(index));
}

/// The function a waypoint names by its entry, or -1 with the error set.
int mockNode(neverd_session_t s, const Json &waypoint) {
  const std::string text =
      waypoint.is_string() ? waypoint.get<std::string>() : std::string();
  std::uint64_t address = 0;
  try {
    address = parseAddress(text);
  } catch (const std::exception &) {
    session(s)->error = "no function or import named " + text;
    return -1;
  }
  const auto &functions = session(s)->functions;
  if (!std::binary_search(functions.begin(), functions.end(), address) ||
      address < Base || (address - Base) % 16 || address - Base >= CodeSize) {
    session(s)->error = "no function or import at " + text;
    return -1;
  }
  return static_cast<int>((address - Base) / 16);
}

/// The simple paths from \p from to \p to of at most \p depth calls that
/// pass no node of \p excluded, shortest first.
std::vector<std::vector<int>> mockPaths(int from, int to, int depth,
                                        const std::set<int> &excluded) {
  std::vector<std::vector<int>> paths;
  std::vector<int> path{from};
  std::function<void(int)> visit = [&](int node) {
    if (node == to && path.size() > 1) {
      paths.push_back(path);
      return;
    }
    if (static_cast<int>(path.size()) > depth)
      return;
    for (const MockCall &call : MockCalls)
      if (call.from == node && !excluded.count(call.to) &&
          std::find(path.begin(), path.end(), call.to) == path.end()) {
        path.push_back(call.to);
        visit(call.to);
        path.pop_back();
      }
  };
  visit(from);
  std::stable_sort(
      paths.begin(), paths.end(),
      [](const auto &a, const auto &b) { return a.size() < b.size(); });
  return paths;
}
} // namespace

extern "C" {
const char *neverd_call_paths_json(neverd_session_t s, const char *options) {
  session(s)->error.clear();
  const Json request = Json::parse(options ? options : "{}", nullptr, false);
  const Json waypoints =
      request.is_object() ? request.value("waypoints", Json()) : Json();
  if (!waypoints.is_array() || waypoints.size() < 2 || waypoints.size() > 64) {
    session(s)->error = "waypoints must list 2 to 64 functions or imports";
    return nullptr;
  }
  const int depth = request.value("max_depth", 16);
  if (depth < 1 || depth > 64) {
    session(s)->error = "max_depth must be 1 to 64";
    return nullptr;
  }
  const bool shortestOnly = request.value("shortest_only", false);
  const std::size_t maxPaths = request.value("max_paths", 32);
  std::vector<int> nodes;
  for (const Json &waypoint : waypoints) {
    const int node = mockNode(s, waypoint);
    if (node < 0)
      return nullptr;
    nodes.push_back(node);
  }
  std::set<int> excluded;
  for (const Json &node : request.value("exclude", Json::array())) {
    const int index = mockNode(s, node);
    if (index < 0)
      return nullptr;
    excluded.insert(index);
  }
  // Waypoints pass however they are excluded.
  for (const int node : nodes)
    excluded.erase(node);
  Json segments = Json::array();
  std::set<int> named(nodes.begin(), nodes.end());
  int unconnected = 0;
  for (std::size_t i = 0; i + 1 < nodes.size(); ++i) {
    const int from = nodes[i], to = nodes[i + 1];
    auto paths = mockPaths(from, to, depth, excluded);
    bool reversed = false;
    if (paths.empty()) {
      paths = mockPaths(to, from, depth, excluded);
      reversed = !paths.empty();
    }
    Json segment = {{"from", mockNodeAddress(from)},
                    {"to", mockNodeAddress(to)}};
    if (paths.empty()) {
      ++unconnected;
      segment.update({{"shortest", nullptr},
                      {"node_count", 0},
                      {"edge_count", 0},
                      {"nodes", Json::array()},
                      {"edges", Json::array()},
                      {"paths", Json::array()},
                      {"complete", true}});
      segments.push_back(segment);
      continue;
    }
    const std::size_t shortest = paths.front().size() - 1;
    if (shortestOnly)
      std::erase_if(
          paths, [&](const auto &path) { return path.size() - 1 > shortest; });
    const bool complete = paths.size() <= maxPaths;
    if (!complete)
      paths.resize(maxPaths);
    // Nodes by their distance from the segment's start, then address.
    std::map<int, std::size_t> distance;
    std::set<std::pair<int, int>> steps;
    for (const auto &path : paths)
      for (std::size_t at = 0; at < path.size(); ++at) {
        const auto [it, inserted] = distance.try_emplace(path[at], at);
        if (!inserted)
          it->second = std::min(it->second, at);
        if (at)
          steps.insert({path[at - 1], path[at]});
      }
    std::vector<int> order;
    for (const auto &[node, far] : distance)
      order.push_back(node);
    std::stable_sort(order.begin(), order.end(),
                     [&](int a, int b) { return distance[a] < distance[b]; });
    Json listed = Json::array(), edges = Json::array(),
         listedPaths = Json::array();
    for (const int node : order) {
      listed.push_back(mockNodeAddress(node));
      named.insert(node);
    }
    for (const MockCall &call : MockCalls)
      if (steps.count({call.from, call.to}))
        edges.push_back(
            {mockNodeAddress(call.from), mockNodeAddress(call.to), call.kind,
             hexAddress(Base + 16 * std::uint64_t(call.from) + call.site)});
    for (const auto &path : paths) {
      Json listedPath = Json::array();
      for (const int node : path)
        listedPath.push_back(mockNodeAddress(node));
      listedPaths.push_back(listedPath);
    }
    segment.update({{"shortest", shortest},
                    {"node_count", listed.size()},
                    {"edge_count", edges.size()},
                    {"nodes", listed},
                    {"edges", edges},
                    {"paths", listedPaths},
                    {"complete", complete}});
    if (reversed)
      segment["reversed"] = true;
    segments.push_back(segment);
  }
  Json described = Json::array();
  for (const int node : named) {
    const auto address = Base + 16 * static_cast<std::uint64_t>(node);
    const auto name = session(s)->names.find(address);
    described.push_back({{"address", hexAddress(address)},
                         {"name", name != session(s)->names.end()
                                      ? name->second
                                      : "function_" + std::to_string(node)},
                         {"kind", "function"}});
  }
  return copy(Json{{"segments", segments},
                   {"unconnected", unconnected},
                   {"nodes", described},
                   {"max_depth", depth},
                   {"data_refs", request.value("data_refs", false)}}
                  .dump());
}
const char *neverd_call_tree_json(neverd_session_t s, const char *options) {
  session(s)->error.clear();
  const Json request = Json::parse(options ? options : "{}", nullptr, false);
  if (!request.is_object() || !request.contains("root")) {
    session(s)->error = "root names no function or import";
    return nullptr;
  }
  const int root = mockNode(s, request.at("root"));
  if (root < 0)
    return nullptr;
  const bool callers = request.value("direction", "callees") == "callers";
  const int depth = request.value("max_depth", 1);
  if (depth < 1 || depth > 64) {
    session(s)->error = "max_depth must be 1 to 64";
    return nullptr;
  }
  // Breadth first from the root, as the engine lists the tree.
  std::map<int, int> reached{{root, 0}};
  std::vector<int> order{root};
  Json edges = Json::array();
  bool limited = false;
  for (std::size_t at = 0; at < order.size(); ++at) {
    const int node = order[at];
    for (const MockCall &call : MockCalls) {
      const int from = callers ? call.to : call.from;
      const int next = callers ? call.from : call.to;
      if (from != node)
        continue;
      if (reached.at(node) == depth) {
        limited = true;
        continue;
      }
      edges.push_back(
          {mockNodeAddress(call.from), mockNodeAddress(call.to), call.kind,
           hexAddress(Base + 16 * std::uint64_t(call.from) + call.site)});
      if (reached.try_emplace(next, reached.at(node) + 1).second)
        order.push_back(next);
    }
  }
  Json nodes = Json::array();
  for (const int node : order)
    nodes.push_back({{"address", mockNodeAddress(node)},
                     {"name", "function_" + std::to_string(node)},
                     {"kind", "function"},
                     {"depth", reached.at(node)}});
  return copy(Json{
      {"root", mockNodeAddress(root)},
      {"direction", callers ? "callers" : "callees"},
      {"max_depth", depth},
      {"nodes", nodes},
      {"edges", edges},
      {"depth_limited", limited},
      {"complete",
       true}}.dump());
}
namespace {
/// local-types.bin has three local types: _LIST_ENTRY, _DEVICE, which holds
/// one, and the enumeration _POOL_KIND.  Every other input has none.
bool localTypesFixture(neverd_session_t s) {
  return session(s)->path.ends_with("local-types.bin") ||
         session(s)->path.ends_with("local-types-pages.bin");
}

/// A type the user declared: eight bytes holding one pointer.
Json declaredLocalType(const std::string &name, int ordinal) {
  return {{"ordinal", ordinal},
          {"name", name},
          {"kind", "struct"},
          {"origin", "user"},
          {"defined", true},
          {"size", 8},
          {"alignment", 8},
          {"pack", 0},
          {"declaredAlignment", 0},
          {"members",
           {{{"kind", "field"},
             {"name", "Next"},
             {"offset", 0},
             {"bitOffset", 0},
             {"size", 8},
             {"type", "VOID *"}}}}};
}

Json fixtureLocalType(const std::string &name) {
  const auto field = [](const char *member, int offset, int size,
                        const char *type, const char *refers = nullptr) {
    Json entry{{"kind", "field"},         {"name", member}, {"offset", offset},
               {"bitOffset", offset * 8}, {"size", size},   {"type", type}};
    if (refers)
      entry["refers"] = refers;
    return entry;
  };
  if (name == "_LIST_ENTRY")
    return {{"ordinal", 1},
            {"name", name},
            {"kind", "struct"},
            {"origin", "pdb"},
            {"defined", true},
            {"size", 16},
            {"alignment", 8},
            {"pack", 0},
            {"declaredAlignment", 0},
            {"members",
             {field("Flink", 0, 8, "struct _LIST_ENTRY *", "_LIST_ENTRY"),
              field("Blink", 8, 8, "struct _LIST_ENTRY *", "_LIST_ENTRY")}}};
  if (name == "_DEVICE")
    return {{"ordinal", 2},
            {"name", name},
            {"kind", "struct"},
            {"origin", "pdb"},
            {"defined", true},
            {"size", 32},
            {"alignment", 8},
            {"pack", 0},
            {"declaredAlignment", 0},
            {"members",
             {field("Type", 0, 2, "USHORT"),
              {{"kind", "padding"},
               {"name", ""},
               {"offset", 2},
               {"bitOffset", 16},
               {"size", 6}},
              field("Links", 8, 16, "struct _LIST_ENTRY", "_LIST_ENTRY"),
              {{"kind", "union"},
               {"name", ""},
               {"offset", 24},
               {"bitOffset", 192},
               {"size", 8},
               {"members",
                {field("Value", 24, 8, "ULONGLONG"),
                 {{"kind", "bitfield"},
                  {"name", "Locked"},
                  {"offset", 24},
                  {"bitOffset", 192},
                  {"size", 8},
                  {"bitWidth", 1},
                  {"storageOffset", 24},
                  {"type", "ULONGLONG"}}}}}}}};
  if (name == "_POOL_KIND")
    return {{"ordinal", 3},
            {"name", name},
            {"kind", "enum"},
            {"origin", "pdb"},
            {"size", 4},
            {"underlying", "INT"},
            {"flags", false},
            {"values",
             {{{"name", "NonPaged"}, {"value", 0}},
              {{"name", "Paged"}, {"value", 1}}}}};
  return nullptr;
}
} // namespace

namespace {
/// Where \p size bytes at \p offset land in the fixture's record \p name,
/// as neverd_local_type_member_json says; null for another type.
Json fixtureLanding(const std::string &name, std::int64_t offset,
                    std::uint64_t size) {
  struct Member {
    std::int64_t start, size;
    const char *path, *type;
  };
  static const std::vector<Member> Device = {
      {0, 2, "Type", "USHORT"},
      {8, 8, "Links.Flink", "struct _LIST_ENTRY *"},
      {16, 8, "Links.Blink", "struct _LIST_ENTRY *"},
      {24, 8, "Value", "ULONGLONG"}};
  static const std::vector<Member> List = {
      {0, 8, "Flink", "struct _LIST_ENTRY *"},
      {8, 8, "Blink", "struct _LIST_ENTRY *"}};
  const auto *members = name == "_DEVICE"       ? &Device
                        : name == "_LIST_ENTRY" ? &List
                                                : nullptr;
  if (!members)
    return nullptr;
  const std::int64_t bytes = name == "_DEVICE" ? 32 : 16;
  if (offset < 0 ||
      offset + static_cast<std::int64_t>(std::max<std::uint64_t>(size, 1)) >
          bytes)
    return {{"fit", "outside"}, {"path", ""}, {"memberOffset", 0}};
  for (const Member &member : *members)
    if (offset >= member.start && offset < member.start + member.size)
      return {{"fit", offset != member.start                       ? "inside"
                      : !size || std::int64_t(size) == member.size ? "exact"
                                                                   : "start"},
              {"path", member.path},
              {"memberOffset", member.start},
              {"memberSize", member.size},
              {"type", member.type}};
  return {{"fit", "padding"}, {"path", ""}, {"memberOffset", 0}};
}
} // namespace

const char *neverd_local_types_fit_json(neverd_session_t s,
                                        const char *request) {
  auto &state = *session(s);
  state.error.clear();
  Json query;
  try {
    query = request && *request ? Json::parse(request) : Json::object();
  } catch (const Json::exception &) {
    state.error = "malformed request";
    return nullptr;
  }
  Json accesses = query.value("accesses", Json::array());
  Json target;
  if (query.contains("target")) {
    const Json reads = {{{"address", hexAddress(RecordFunctionEntry)},
                         {"offset", 8},
                         {"size", 8},
                         {"use", "read"}},
                        {{"address", hexAddress(RecordFunctionEntry + 1)},
                         {"offset", 0},
                         {"size", 2},
                         {"use", "read"}},
                        {{"address", hexAddress(RecordFunctionEntry + 2)},
                         {"offset", 16},
                         {"size", 0},
                         {"use", "address"}}};
    if (query["target"].contains("parameter")) {
      // function_7's first parameter arrives in rcx, which every read goes
      // through; its second is a number the code adds.
      if (!localTypesFixture(s) || query["target"]["parameter"] != 0) {
        state.error = "the parameter does not arrive in an integer register, "
                      "where NeverD follows a pointer's accesses";
        return nullptr;
      }
      target = {{"base", "rcx"}, {"parameter", 0}, {"accesses", reads}};
    } else {
      const auto at =
          parseAddress(query["target"].value("address", std::string("0")));
      if (!localTypesFixture(s) || at < RecordFunctionEntry ||
          at > RecordFunctionEntry + 2) {
        state.error = "the instruction at " + hexAddress(at) +
                      " reaches no memory through a pointer";
        return nullptr;
      }
      const Json &own = reads[at - RecordFunctionEntry];
      target = {{"base", "rcx"},
                {"offset", own["offset"]},
                {"size", own["size"]},
                {"use", own["use"]},
                {"accesses", reads}};
    }
    for (const auto &read : reads)
      accesses.push_back({{"offset", read["offset"]},
                          {"size", read["size"]},
                          {"use", read["use"]}});
  }
  std::string text = query.value("text", std::string());
  std::transform(text.begin(), text.end(), text.begin(),
                 [](unsigned char c) { return std::tolower(c); });
  Json candidates = Json::array();
  for (const std::string name : {"_DEVICE", "_LIST_ENTRY"}) {
    if (!localTypesFixture(s) || state.forgottenTypes.count(name))
      continue;
    std::string lowered = name;
    std::transform(lowered.begin(), lowered.end(), lowered.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    const auto found = lowered.find(text);
    if (!text.empty() && found == std::string::npos)
      continue;
    Json candidate{{"name", name},
                   {"kind", "struct"},
                   {"origin", "pdb"},
                   {"size", name == "_DEVICE" ? 32 : 16},
                   {"exactElements", 0}};
    int exact = 0, partial = 0, padding = 0, outside = 0;
    Json fits = Json::array();
    for (const auto &access : accesses) {
      Json landing = fixtureLanding(name, access.value("offset", 0),
                                    access.value("size", 0));
      const auto fit = landing.value("fit", std::string());
      exact += fit == "exact";
      partial += fit == "start" || fit == "inside";
      padding += fit == "padding";
      outside += fit == "outside";
      fits.push_back(std::move(landing));
    }
    candidate["exact"] = exact;
    candidate["partial"] = partial;
    candidate["padding"] = padding;
    candidate["outside"] = outside;
    if (!fits.empty())
      candidate["fits"] = fits;
    if (!text.empty()) {
      candidate["matchedName"] = name;
      candidate["matched"] = {{found, text.size()}};
    }
    candidates.push_back(std::move(candidate));
  }
  std::stable_sort(
      candidates.begin(), candidates.end(), [](const Json &l, const Json &r) {
        return std::make_pair(l["outside"].get<int>(), -l["exact"].get<int>()) <
               std::make_pair(r["outside"].get<int>(), -r["exact"].get<int>());
      });
  Json reply{{"accesses", accesses},
             {"candidates", candidates},
             {"total", candidates.size()}};
  if (!target.is_null())
    reply["target"] = target;
  return copy(reply.dump());
}

const char *neverd_local_type_member_json(neverd_session_t s, const char *name,
                                          long long offset,
                                          unsigned long long size,
                                          const char *) {
  session(s)->error.clear();
  Json landing =
      localTypesFixture(s) && name && !session(s)->forgottenTypes.count(name)
          ? fixtureLanding(name, offset, size)
          : Json();
  if (landing.is_null()) {
    session(s)->error =
        std::string("no structure or union named ") + (name ? name : "");
    return nullptr;
  }
  landing["record"] = name;
  landing["size"] = std::string(name) == "_DEVICE" ? 32 : 16;
  return copy(landing.dump());
}

const char *neverd_local_types_json(neverd_session_t s, const char *options) {
  session(s)->error.clear();
  const Json parsed =
      options ? Json::parse(options, nullptr, false) : Json::object();
  Json types = Json::array();
  if (localTypesFixture(s))
    for (const char *name : {"_LIST_ENTRY", "_DEVICE", "_POOL_KIND"}) {
      if (session(s)->forgottenTypes.count(name))
        continue;
      const Json type = fixtureLocalType(name);
      Json row{{"ordinal", type["ordinal"]},
               {"name", name},
               {"kind", type["kind"]},
               {"size", type["size"]},
               {"origin", "pdb"}};
      row["members"] = type.contains("members") ? type["members"].size()
                                                : type["values"].size();
      types.push_back(row);
    }
  int ordinal = 4;
  for (const auto &name : session(s)->declaredTypes)
    types.push_back({{"ordinal", ordinal++},
                     {"name", name},
                     {"kind", "struct"},
                     {"size", 8},
                     {"members", 1},
                     {"origin", "user"}});
  Json origins = Json::object();
  for (const auto &row : types) {
    const std::string from = row["origin"];
    origins[from] = origins.value(from, 0) + 1;
  }
  if (session(s)->path.find("local-types-pages") != std::string::npos)
    for (int i = 0; i < 600; ++i)
      types.push_back({{"name", "PageType" + std::to_string(i)},
                       {"ordinal", 100 + i},
                       {"kind", "struct"},
                       {"origin", "pdb"},
                       {"size", 8}});
  const std::string filter = parsed.value("filter", "");
  const std::string origin = parsed.value("origin", "");
  const auto lower = [](std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    return text;
  };
  types.erase(
      std::remove_if(
          types.begin(), types.end(),
          [&](const Json &row) {
            return (!origin.empty() && row["origin"] != origin) ||
                   lower(row["name"].get<std::string>()).find(lower(filter)) ==
                       std::string::npos;
          }),
      types.end());
  const std::string sort = parsed.value("sort", "ordinal");
  std::stable_sort(
      types.begin(), types.end(), [&](const Json &a, const Json &b) {
        const Json av = a.value(sort, Json()), bv = b.value(sort, Json());
        return av == bv ? a["ordinal"] < b["ordinal"] : av < bv;
      });
  if (parsed.value("descending", false))
    std::reverse(types.begin(), types.end());
  const int total = int(types.size());
  int offset = parsed.value("offset", 0), limit = parsed.value("limit", total);
  std::optional<int> located;
  if (parsed.contains("locate"))
    for (int i = 0; i < total; ++i)
      if (types[i]["name"] == parsed["locate"]) {
        located = i;
        offset = i / limit * limit;
        break;
      }
  offset = std::min(offset, total);
  const int next = offset + std::min(limit, total - offset);
  types = Json::array_t(types.begin() + offset, types.begin() + next);
  Json result{{"source", localTypesFixture(s) ? "pdb" : "none"},
              {"dataModel", "LLP64"},
              {"stats",
               {{"structs", 2},
                {"unions", 0},
                {"enums", 1},
                {"declaredOnly", 0},
                {"nestingMismatches", Json::array()},
                {"origins", origins}}},
              {"types", types}};
  if (parsed.contains("limit") || parsed.contains("offset")) {
    result["total"] = total;
    result["offset"] = offset;
    result["next_offset"] = next;
    if (located)
      result["index"] = *located;
  }
  return copy(result.dump());
}

const char *neverd_local_type_json(neverd_session_t s, const char *name,
                                   const char *) {
  session(s)->error.clear();
  const auto &declared = session(s)->declaredTypes;
  const auto found =
      name ? std::find(declared.begin(), declared.end(), name) : declared.end();
  Json type =
      localTypesFixture(s) && name && !session(s)->forgottenTypes.count(name)
          ? fixtureLocalType(name)
          : Json();
  if (name && std::string_view(name).starts_with("PageType")) {
    type = declaredLocalType(name, 100);
    type["members"][0]["refers"] = "_DEVICE";
  }
  if (found != declared.end())
    type = declaredLocalType(*found, 4 + int(found - declared.begin()));
  if (type.is_null()) {
    session(s)->error =
        std::string("no local type named ") + (name ? name : "");
    return nullptr;
  }
  return copy(type.dump());
}

/// The structure \p text names after `struct `, declared; none when it
/// names none.
std::string declareStructure(MockSession &state, const std::string &text) {
  const auto at = text.find("struct ");
  if (at == std::string::npos)
    return {};
  std::string name;
  for (auto i = at + 7;
       i < text.size() &&
       (std::isalnum(static_cast<unsigned char>(text[i])) || text[i] == '_');
       ++i)
    name += text[i];
  if (std::find(state.declaredTypes.begin(), state.declaredTypes.end(), name) ==
      state.declaredTypes.end())
    state.declaredTypes.push_back(name);
  state.forgottenTypes.erase(name);
  return name;
}

/// Removes the types \p names lists: those declared, or the fixture's.
void forgetTypes(MockSession &state, const Json &names) {
  for (const auto &name : names) {
    auto &declared = state.declaredTypes;
    const auto found =
        std::find(declared.begin(), declared.end(), name.get<std::string>());
    if (found != declared.end())
      declared.erase(found);
    else
      state.forgottenTypes.insert(name.get<std::string>());
  }
}

/// Declares the structure the source names after `struct `; a source that
/// says NOPE has a problem at its place instead.  A declaration without
/// problems goes after the others, as the engine keeps them.
const char *neverd_local_types_declare(neverd_session_t s, const char *source,
                                       const char *options) {
  session(s)->error.clear();
  const Json parsed =
      options ? Json::parse(options, nullptr, false) : Json::object();
  const std::string text = source ? source : "";
  Json problems = Json::array(), types = Json::array();
  if (const auto at = text.find("NOPE"); at != std::string::npos) {
    const auto line = std::count(text.begin(), text.begin() + at, '\n') + 1;
    const auto start = text.rfind('\n', at);
    const auto column = at - (start == std::string::npos ? 0 : start + 1) + 1;
    problems.push_back({{"line", line},
                        {"column", column},
                        {"message", "'NOPE' names no type"}});
  } else {
    if (const std::string name = declareStructure(*session(s), text);
        !name.empty())
      types.push_back(name);
    session(s)->declarations.push_back(
        {{"language", parsed.is_object() ? parsed.value("language", "c")
                                         : std::string("c")},
         {"source", text}});
  }
  return copy(Json{
      {"types", types}, {"prototypes", Json::array()}, {"problems", problems}}
                  .dump());
}

const char *neverd_local_types_forget(neverd_session_t s, const char *names) {
  session(s)->error.clear();
  const Json parsed = Json::parse(names ? names : "", nullptr, false);
  if (!parsed.is_array()) {
    session(s)->error = "name the types to remove in a list";
    return nullptr;
  }
  forgetTypes(*session(s), parsed);
  session(s)->declarations.push_back({{"forget", parsed}});
  return copy(Json{{"removed", parsed}, {"usedBy", Json::array()}}.dump());
}

const char *neverd_type_declarations_json(neverd_session_t s) {
  session(s)->error.clear();
  return copy(session(s)->declarations.dump());
}

/// Reads the project's types.json and makes its declarations again, in
/// order, over the fixture's types.
int neverd_type_declarations_load(neverd_session_t s) {
  auto &state = *session(s);
  state.error.clear();
  Json declarations = Json::array();
  const auto file = neverd::project_files::path(
      std::filesystem::u8path(state.path), neverd::project_files::File::Types);
  if (std::filesystem::exists(file)) {
    std::ifstream input(file, std::ios::binary);
    declarations = Json::parse(input, nullptr, false);
    if (!declarations.is_array()) {
      state.error = "type declarations sidecar is not valid JSON";
      return -1;
    }
  }
  state.declaredTypes.clear();
  state.forgottenTypes.clear();
  for (const auto &row : declarations)
    if (row.contains("forget"))
      forgetTypes(state, row.at("forget"));
    else
      declareStructure(state, row.value("source", std::string()));
  state.declarations = std::move(declarations);
  return 0;
}

/// The fixture's type libraries: the two the image joins, one more it may,
/// and one whose records lay out otherwise.
struct MockLibrary {
  const char *name;
  bool image, compatible;
  int types, prototypes;
};
constexpr MockLibrary MockLibraries[] = {
    {"windows-user-x64", true, true, 2, 3},
    {"windows-kernel-x64", true, true, 1, 1},
    {"uefi-x64", false, true, 4, 0},
    {"linux-x64", false, false, 0, 0},
};

const MockLibrary *mockLibrary(const std::string &name) {
  for (const MockLibrary &library : MockLibraries)
    if (name == library.name)
      return &library;
  return nullptr;
}

const char *neverd_type_libraries_json(neverd_session_t s) {
  auto &state = *session(s);
  state.error.clear();
  Json libraries = Json::array();
  const auto &choice = state.libraryChoice;
  const auto chose = [&](const char *key, const char *name) {
    for (const auto &entry : choice.at(key))
      if (entry == name)
        return true;
    return false;
  };
  for (const MockLibrary &library : MockLibraries) {
    Json row = {{"name", library.name},
                {"dataModel", library.compatible ? "LLP64" : "LP64"},
                {"recordABI", library.compatible ? "microsoft" : "itanium"},
                {"compatible", library.compatible},
                {"image", library.image}};
    const bool joined = (library.image && !chose("removed", library.name)) ||
                        chose("added", library.name);
    row["joined"] = joined;
    if (joined) {
      row["types"] = library.types;
      row["prototypes"] = library.prototypes;
      row["conflicts"] = Json::array();
    }
    libraries.push_back(std::move(row));
  }
  Json result = choice;
  result["libraries"] = std::move(libraries);
  return copy(result.dump());
}

const char *neverd_type_libraries_set(neverd_session_t s, const char *json) {
  auto &state = *session(s);
  state.error.clear();
  const Json parsed = json ? Json::parse(json, nullptr, false) : Json();
  if (!parsed.is_object()) {
    state.error = "the type libraries are not valid JSON";
    return nullptr;
  }
  Json choice = {{"added", Json::array()}, {"removed", Json::array()}};
  for (const char *key : {"added", "removed"})
    for (const auto &name : parsed.value(key, Json::array())) {
      const MockLibrary *library =
          name.is_string() ? mockLibrary(name.get<std::string>()) : nullptr;
      if (!library) {
        state.error = "no type library is named " + name.dump();
        return nullptr;
      }
      if (std::string(key) == "added" &&
          (library->image || !library->compatible)) {
        state.error = std::string(library->name) +
                      (library->image ? " is one the program joins already"
                                      : " lays its records out otherwise "
                                        "than the program");
        return nullptr;
      }
      if (std::string(key) == "removed" && !library->image) {
        state.error = std::string(library->name) +
                      " is none the program joins of its own";
        return nullptr;
      }
      choice[key].push_back(name);
    }
  // The worker writes libraries.json under the writer lock it holds.
  state.libraryChoice = std::move(choice);
  return neverd_type_libraries_json(s);
}

int neverd_type_libraries_load(neverd_session_t s) {
  auto &state = *session(s);
  state.error.clear();
  Json choice = {{"added", Json::array()}, {"removed", Json::array()}};
  const auto file =
      neverd::project_files::path(std::filesystem::u8path(state.path),
                                  neverd::project_files::File::TypeLibraries);
  if (std::filesystem::exists(file)) {
    std::ifstream input(file, std::ios::binary);
    const Json read = Json::parse(input, nullptr, false);
    if (!read.is_object()) {
      state.error = "the type libraries file is not valid JSON";
      return -1;
    }
    for (const char *key : {"added", "removed"})
      if (read.contains(key))
        choice[key] = read.at(key);
  }
  state.libraryChoice = std::move(choice);
  return 0;
}

/// The source names its language, spelling ("default" when none was asked)
/// and options, and declares each type it renders, so tests can see what was
/// asked.
const char *neverd_local_types_source(neverd_session_t s, const char *options) {
  session(s)->error.clear();
  const Json parsed =
      options ? Json::parse(options, nullptr, false) : Json::object();
  std::string text =
      "// language " + parsed.value("language", "c") + " spelling " +
      parsed.value("spelling", "default") +
      (parsed.value("asserts", false) ? " asserts" : "") +
      (parsed.value("dependencies", true) ? " dependencies" : "") + "\n";
  Json names = parsed.value("types", Json::array());
  if (names.empty())
    names = {"_LIST_ENTRY", "_DEVICE", "_POOL_KIND"};
  const auto &declared = session(s)->declaredTypes;
  for (const auto &name : names) {
    if (fixtureLocalType(name.get<std::string>()).is_null() &&
        std::find(declared.begin(), declared.end(), name.get<std::string>()) ==
            declared.end()) {
      session(s)->error = "no local type named " + name.get<std::string>();
      return nullptr;
    }
    text += "struct " + name.get<std::string>() +
            "\n{\n    struct _LIST_ENTRY Links; // 0x08\n};\n";
  }
  return copy(text);
}

const char *neverd_embedded_objects_json(neverd_session_t s) {
  const bool aliasCollision =
      session(s)->path.ends_with("embedded-alias-collision.bin");
  if ((!session(s)->path.ends_with("embedded-refs.bin") && !aliasCollision) ||
      !session(s)->patches.empty())
    return copy("[]");
  Json refs = Json::array();
  for (unsigned i = 0; i < 2; ++i)
    refs.push_back(
        {{"from", hexAddress(DataBase + 0x10 + (aliasCollision ? 0 : i * 4))},
         {"to", hexAddress(RodataBase - (i == 0 ? 1 : 0))},
         {"string_address", hexAddress(RodataBase)},
         {"source_section", ".text"},
         {"source_offset", hexAddress(0x80 + i * 4)},
         {"target_section", ".rodata"},
         {"target_offset", hexAddress(i == 0 ? 0 : 1)},
         {"description",
          "embedded ELF file+0x123 .text+" + hexAddress(0x80 + i * 4)}});
  return copy(
      Json::array(
          {{{"file_offset", "0x123"}, {"diagnostic", ""}, {"refs", refs}}})
          .dump());
}

const char *neverd_string_refs_json(neverd_session_t s, const char *options,
                                    neverd_va_t firstEntry, int maxFunctions) {
  session(s)->error.clear();
  const Json parsed =
      options ? Json::parse(options, nullptr, false) : Json::object();
  const auto wanted = [&](const char *encoding) {
    if (!parsed.contains("encodings"))
      return true;
    for (const auto &name : parsed["encodings"])
      if (name == encoding)
        return true;
    return false;
  };
  const auto minimum = parsed.value("min_length", 4);
  // function_7's references, as the engine joins them with the strings: the
  // UTF-8 string whole and from its second character ("\u6587"), and the
  // UTF-16LE one through data slot 7 and from its third character ("de").
  constexpr std::uint64_t Entry = Base + 16 * 7;
  const std::uint64_t slot = DataBase + (DataSlots - 1) * 8;
  Json refs = Json::array();
  if (firstEntry == 0 && session(s)->path.ends_with("embedded-refs.bin") &&
      session(s)->patches.empty())
    for (unsigned i = 0; i < 2; ++i)
      refs.push_back({hexAddress(DataBase + 0x10 + i * 4),
                      hexAddress(RodataBase - (i == 0 ? 1 : 0)),
                      hexAddress(RodataBase), 0, "embedded_offset", nullptr,
                      "embedded ELF fixture"});
  if (firstEntry <= Entry && maxFunctions >= 1) {
    if (wanted("utf-8"))
      refs.push_back({hexAddress(Entry + 2), hexAddress(RodataBase),
                      hexAddress(RodataBase), 0, "offset", nullptr, "nop"});
    if (wanted("utf-16le"))
      refs.push_back({hexAddress(Entry + 3), hexAddress(RodataBase + 8),
                      hexAddress(RodataBase + 8), 0, "read", hexAddress(slot),
                      "nop"});
    if (wanted("utf-8") && minimum <= 1)
      refs.push_back({hexAddress(Entry + 4), hexAddress(RodataBase + 3),
                      hexAddress(RodataBase), 3, "offset", nullptr, "nop"});
    if (wanted("utf-16le") && minimum <= 2)
      refs.push_back({hexAddress(Entry + 5), hexAddress(RodataBase + 11),
                      hexAddress(RodataBase + 8), 2, "offset", nullptr, "nop"});
  }
  return copy(
      Json{{"refs", refs}, {"next_entry", nullptr}, {"function_count", 600}}
          .dump());
}
const char *neverd_pointer_refs_json(neverd_session_t s, neverd_va_t firstSlot,
                                     int maxSlots) {
  session(s)->error.clear();
  Json refs = Json::array();
  std::uint64_t slot = std::max<std::uint64_t>(firstSlot, DataBase);
  slot = DataBase + (slot - DataBase + 7) / 8 * 8;
  for (int count = 0; slot < DataBase + DataSlots * 8 && count < maxSlots;
       ++count, slot += 8)
    refs.push_back({hexAddress(slot),
                    hexAddress(slotTarget((slot - DataBase) / 8)), "offset"});
  return copy(Json{{"refs", refs},
                   {"next_slot", slot < DataBase + DataSlots * 8
                                     ? Json(hexAddress(slot))
                                     : Json(nullptr)}}
                  .dump());
}
int neverd_pointer_at(neverd_session_t, neverd_va_t address, neverd_va_t *slot,
                      neverd_va_t *target) {
  if (address < DataBase || address >= DataBase + DataSlots * 8)
    return 0;
  const auto first = DataBase + (address - DataBase) / 8 * 8;
  if (slot)
    *slot = first;
  if (target)
    *target = slotTarget((first - DataBase) / 8);
  return 1;
}
const char *neverd_function_chunks_json(neverd_session_t s) {
  if (!chunkedFixture(s))
    return copy("[]");
  return copy(Json::array({Json{{"begin", hexAddress(ChunkBegin)},
                                {"end", hexAddress(ChunkBegin + 16)},
                                {"function", hexAddress(Base)}}})
                  .dump());
}
const char *neverd_unwind_frame_json(neverd_session_t s, neverd_va_t address) {
  if (session(s)->path.ends_with(unwind_query_fixture::kInputName)) {
    for (const auto &Case : unwind_query_fixture::Cases)
      if (address == parseAddress(Case.Address))
        return copy(Case.Source);
    return copy(unwind_query_fixture::kNull);
  }
  // function_0 has a plain frame; function_1 names a personality.
  if (address >= Base && address < Base + 16)
    return copy(Json{
        {"begin", hexAddress(Base)},
        {"end", hexAddress(Base + 16)},
        {"encoding", "dwarf-fde"},
        {"language_data",
         false}}.dump());
  if (address >= Base + 16 && address < Base + 32)
    return copy(Json{
        {"begin", hexAddress(Base + 16)},
        {"end", hexAddress(Base + 32)},
        {"encoding", "dwarf-fde"},
        {"personality", "__gxx_personality_v0"},
        {"language_data",
         true}}.dump());
  return copy("null");
}
static int prepareMockFunction(neverd_session_t s, neverd_va_t address) {
  session(s)->error.clear();
  if (session(s)->sourceCacheFixture()) {
    ++session(s)->sourcePrepares;
    session(s)->preparedEntry = 0;
    if (address == Base + 16 &&
        session(s)->path.ends_with("source-export-fail.bin")) {
      session(s)->error = "fixture export preparation failed";
      return 0;
    }
    if (address == Base + 16 &&
        session(s)->path.find("render-fails") != std::string::npos) {
      session(s)->error = "fixture render failure";
      return 0;
    }
    if (address == Base + 16 && session(s)->path.ends_with("source-export.bin"))
      std::this_thread::sleep_for(std::chrono::milliseconds(250));
    if (session(s)->path.find("slow-prepare") != std::string::npos)
      std::this_thread::sleep_for(std::chrono::milliseconds(120));
    if (address == Base + 16 &&
        session(s)->path.find("render-crash") != std::string::npos)
      std::_Exit(3);
    if (session(s)->path.ends_with("source-cache-prepare-fail.bin") &&
        address == Base + 16 && !session(s)->rejectedPreparation) {
      session(s)->rejectedPreparation = true;
      session(s)->error = "fixture preparation failed after retiring old IR";
      return 0;
    }
    session(s)->preparedEntry = address;
  }
  if ((session(s)->path.ends_with("pseudocode-parallel.bin") ||
       session(s)->path.ends_with("source-cache-navigation.bin")) &&
      (address == Base || address == Base + 16)) {
    std::printf("fixture parallel decompile %s started\n",
                hexAddress(address).c_str());
    std::fflush(stdout);
    std::this_thread::sleep_for(std::chrono::seconds(1));
  }
  if (session(s)->path.ends_with("pseudocode-slow.bin") && address == Base) {
    std::puts("fixture slow decompile started");
    std::fflush(stdout);
    std::this_thread::sleep_for(std::chrono::seconds(30));
  }
  return 1;
}
int neverd_prepare_function(neverd_session_t s, neverd_va_t address) {
  session(s)->preparedView = "legacy";
  return prepareMockFunction(s, address);
}
int neverd_forget_function_analysis(neverd_session_t s, neverd_va_t) {
  session(s)->preparedEntry = 0;
  return 1;
}
int neverd_prepare_function_view(neverd_session_t s, neverd_va_t address,
                                 const char *representation) {
  session(s)->preparedView = representation ? representation : "";
  return prepareMockFunction(s, address);
}

const char *neverd_computed_strings_json(neverd_session_t s,
                                         neverd_va_t address) {
  auto &state = *session(s);
  state.error.clear();
  Json rows = Json::array();
  bool complete = true;
  if (state.path.ends_with("computed-strings.bin")) {
    ++state.computedStringQueries;
    if (address == Base) {
      // Analysis discovers an entry beyond the initial inventory; the scan
      // must attempt it without rescanning already completed functions.
      const auto extra = Base + 16 * ImageFunctions;
      if (std::find(state.functions.begin(), state.functions.end(), extra) ==
          state.functions.end())
        state.functions.push_back(extra);
    }
    if (address == Base + 16) {
      state.error = "fixture unsupported instruction";
      return nullptr;
    }
    complete = address != Base + 32;
    if (address == Base || address == Base + 16 * ImageFunctions)
      rows.push_back({{"block", hexAddress(address)},
                      {"instruction", hexAddress(address + 8)},
                      {"address", hexAddress(DataBase)},
                      {"encoding", "utf-8"},
                      {"text", address == Base ? "MiX<牌>&" : "Tail decoded"},
                      {"bytes", "4d69583ce7898c3e2600"},
                      {"inputs",
                       {{{"address", hexAddress(DataBase + 16)},
                         {"initializer", hexAddress(Base + 4)},
                         {"value", 127}}}},
                      {"entry_registers",
                       {{{"offset", "0xa0"},
                         {"bytes", 8},
                         {"value", hexAddress(DataBase)}}}},
                      {"fixture_calls", state.computedStringQueries},
                      {"fixture_prepared_view", state.preparedView}});
  }
  return copy(Json{{"function", hexAddress(address)},
                   {"complete", complete},
                   {"strings", std::move(rows)}}
                  .dump());
}
extern "C++" {
namespace {
/// A function's declaration: the user's, else the one the mock prints.
std::string mockDeclaration(neverd_session_t s, neverd_va_t address) {
  const auto &stated = session(s)->functionAttributes;
  if (const auto it = stated.find(address);
      it != stated.end() && it->second.contains("type"))
    return it->second["type"].get<std::string>();
  if (address == RecordFunctionEntry)
    return "int64_t function_7(void* arg0, int64_t arg1)";
  const char *name = neverd_func_name(s, neverd_func_find_by_addr(s, address));
  const std::string spelled = name ? name : "function";
  neverd_free_string(name);
  return "int " + spelled + "(void)";
}

/// The parameters of \p declaration as the mock reads them: each one's
/// type and its name, the identifier it ends with.
std::vector<std::pair<std::string, std::string>>
mockParameters(const std::string &declaration) {
  std::vector<std::pair<std::string, std::string>> parameters;
  const auto open = declaration.find('(');
  const auto close = declaration.rfind(')');
  if (open == std::string::npos || close == std::string::npos || close < open)
    return parameters;
  std::string list = declaration.substr(open + 1, close - open - 1);
  if (list == "void")
    return parameters;
  std::stringstream stream(list);
  std::string piece;
  while (std::getline(stream, piece, ',')) {
    const auto first = piece.find_first_not_of(' ');
    const auto last = piece.find_last_not_of(' ');
    if (first == std::string::npos)
      continue;
    piece = piece.substr(first, last - first + 1);
    auto begin = piece.size();
    while (begin &&
           (std::isalnum(static_cast<unsigned char>(piece[begin - 1])) ||
            piece[begin - 1] == '_'))
      --begin;
    std::string type = piece.substr(0, begin);
    while (!type.empty() && type.back() == ' ')
      type.pop_back();
    parameters.emplace_back(type, piece.substr(begin));
  }
  return parameters;
}
} // namespace
} // extern "C++"

const char *neverd_decompile(neverd_session_t s, neverd_va_t address) {
  ++session(s)->sourceRenders;
  if (!prepareMockFunction(s, address))
    return copy("");
  if (session(s)->path.ends_with("pseudocode-import.bin"))
    return copy("int caller(void) {\n  return function_22();\n}\n");
  if (session(s)->path.ends_with("pseudocode-global.bin"))
    return copy("extern int global_value; /* 0xffff800012343000 */\n"
                "int caller(void) {\n  return global_value;\n}\n");
  if (session(s)->path.ends_with("pseudocode-delayed.bin"))
    return copy("int caller(void) {\n  return delayed_function();\n}\n");
  // C that calls into the support library names its files.
  if (session(s)->path.ends_with("pseudocode-support.bin"))
    return copy("/* neverd.support: neverd_go.c neverd_go.h (NeverD's C "
                "support library, resources/c-support: build neverd_go.c and "
                "this C with C11, and with POSIX threads where the system has "
                "them) */\n"
                "int caller(void) {\n  return neverd_go_end();\n}\n");
  if (session(s)->path.ends_with("pseudocode-delayed-error.bin"))
    return copy("int caller(void) {\n  return delayed_missing();\n}\n");
  if (session(s)->path.ends_with("pseudocode-navigation.bin"))
    return copy(address == Base + 0x140
                    ? "int function_20(void) {\n  return function_22();\n}\n"
                    : "int called(void) {\n  return 42;\n}\n");
  // function_7 reads its first parameter's members once a declaration
  // makes it a _DEVICE *.
  if (localTypesFixture(s) && address == RecordFunctionEntry) {
    const std::string declaration = mockDeclaration(s, address);
    const auto parameters = mockParameters(declaration);
    const std::string first =
        parameters.empty() ? std::string("arg0") : parameters[0].second;
    const bool device =
        !parameters.empty() &&
        parameters[0].first.find("_DEVICE") != std::string::npos;
    return copy(
        "/* neverd.entry: " + hexAddress(address) + " */\n" + declaration +
        " {\n    int64_t v1;\n\n    v1 = " +
        (device ? first + "->Links.Flink" : "*(int64_t *)(" + first + " + 8)") +
        ";\n    return v1 + " +
        (device ? first + "->Type" : "*(uint16_t *)" + first) + ";\n}\n");
  }
  std::string text;
  for (int i = 0; i < 700; ++i)
    text += "// code line " + std::to_string(i) + "\n";
  return copy(text);
}
const char *neverd_ir_low(neverd_session_t s, neverd_va_t a) {
  return neverd_decompile(s, a);
}
const char *neverd_c_support_file(const char *name) {
  if (!name)
    return nullptr;
  const std::string file = name;
  if (file == "neverd_go.h")
    return copy("/* fixture neverd_go.h */\n");
  if (file == "neverd_go.c")
    return copy("/* fixture neverd_go.c */\n");
  return nullptr;
}
const char *neverd_ir_med(neverd_session_t s, neverd_va_t a) {
  return neverd_decompile(s, a);
}
const char *neverd_ir_high(neverd_session_t s, neverd_va_t a) {
  return neverd_decompile(s, a);
}
const char *neverd_ir_llvm(neverd_session_t s, neverd_va_t a) {
  return neverd_decompile(s, a);
}
const char *neverd_decompile_llvm(neverd_session_t s, neverd_va_t a) {
  return neverd_decompile(s, a);
}
namespace {
/// A source page in a language: C as neverd_decompile gives it, or the Rust
/// and Go views, whose source name `core::fmt::write` the page locates.
std::string spelledPage(neverd_session_t s, neverd_va_t address,
                        const std::string &representation, std::size_t offset,
                        std::size_t limit) {
  std::string language = representation;
  if (representation == "source")
    language = session(s)->path.ends_with("pseudocode-rust.bin") ? "rust"
               : session(s)->path.ends_with("pseudocode-go.bin") ? "go"
               : (session(s)->path.ends_with("pseudocode-cpp.bin") ||
                  session(s)->path.ends_with("virtual-target-names.bin"))
                   ? "cpp"
                   : "c";
  const bool virtualTarget =
      session(s)->path.ends_with("virtual-target-names.bin");
  const std::string name =
      virtualTarget ? (language == "cpp" ? "Device::tick" : "Device_tick")
                    : "core::fmt::write";
  std::string full;
  if (virtualTarget) {
    full = "void caller(void) {\n    (/* virtual " + name +
           " [slot +0x20] */ dispatch)();\n    // " + name +
           "\n    const char *text = \"/* virtual " + name +
           " [slot +0x20] */\";\n}\n";
  } else if (language == "c") {
    const char *c = neverd_decompile(s, address);
    full = c;
    std::free(const_cast<char *>(c));
  } else if (language == "cpp") {
    full = "int Demo::length(const std::string *text) {\n"
           "    return text->size();\n"
           "}\n";
  } else if (language == "rust") {
    full = "// NeverD pseudocode in Rust syntax\n"
           "unsafe fn rust_probe::main() -> i64 {\n"
           "    let mut v0: i64;\n"
           "    'switch1: {\n"
           "        v0 = core::fmt::write(1);\n"
           "    }\n"
           "    return v0 as i64;\n"
           "}\n";
  } else {
    full = "// NeverD pseudocode in Go syntax\n"
           "func main.main() int64 {\n"
           "    var v0 int64\n"
           "    v0 = core::fmt::write(1)\n"
           "    return v0\n"
           "}\n";
  }
  std::vector<std::size_t> starts = {0};
  for (std::size_t i = 0; i + 1 < full.size(); ++i)
    if (full[i] == '\n')
      starts.push_back(i + 1);
  const auto total = starts.size();
  const auto first = std::min(offset, total);
  const auto end = first + std::min(limit, total - first);
  const auto begin = starts[std::min(first, total - 1)];
  const auto stop = end < total ? starts[end] : full.size();
  Json rows = Json::array();
  for (auto i = first; i < end; ++i)
    rows.push_back(
        {{"line", i},
         {"object_id", representation + ":line:" + std::to_string(i)},
         {"kind", "source"},
         {"mapping_status", "unmapped"},
         {"addresses", Json::array()}});
  Json names = Json::array();
  for (auto at = full.find(name); at != std::string::npos;
       at = full.find(name, at + 1))
    if (at >= begin && at < stop)
      names.push_back({{"begin_byte", at},
                       {"end_byte", at + name.size()},
                       {"identifier", "core_fmt_write"},
                       {"symbol", "_ZN4core3fmt5write17h0123456789abcdefE"},
                       {"address", hexAddress(Base + 0x160)}});
  return Json{{"schema_version", 1},
              {"address", hexAddress(address)},
              {"representation", representation},
              {"mapping_status", "library_regions"},
              {"text", full.substr(begin, stop - begin)},
              {"rows", rows},
              {"library_regions", Json::array()},
              {"offset", first},
              {"byte_offset", begin},
              {"total_lines", total},
              {"complete", end == total},
              {"next_offset", end == total ? Json(nullptr) : Json(end)},
              {"dialect", language},
              {"unread", language == "go" ? Json::array({"a volatile access"})
                                          : Json::array()},
              {"source_names", names}}
      .dump();
}
} // namespace

const char *neverd_devirtualize_machine_source_v10(
    neverd_session_t S, neverd_va_t Entry,
    const neverd_devirtualize_options_v10 *Options, const char **Report) {
  auto *Session = session(S);
  ++Session->RecoveryCalls;
  const auto &Proof = Options->base;
  const auto &Work = Proof.base.base;
  const auto &Alignment = Work.base.base;
  const auto &Frame = Alignment.base;
  const auto &Base = Frame.base.base.base;
  if (Session->path.ends_with("recovery-slow.bin")) {
    std::fprintf(stderr, "fixture interpreter recovery started\n");
    std::fflush(stderr);
    std::this_thread::sleep_for(std::chrono::seconds(30));
  }
  const bool Complete = !Session->path.ends_with("recovery-refused.bin");
  Json Evidence{{"complete", Complete},
                {"residualBlocks", 3},
                {"sourceABI", "x64-machine-query-state-v2"},
                {"fixture_calls", Session->RecoveryCalls},
                {"fixture_prepares", Session->sourcePrepares},
                {"fixture_entry", hexAddress(Entry)},
                {"fixture_options",
                 {{"size", Base.struct_size},
                  {"abi", Options->machine_source_abi},
                  {"llvm", Base.use_llvm},
                  {"max_nodes", Base.max_nodes},
                  {"max_operations", Base.max_operations},
                  {"frame_begin", Frame.entry_frame_begin},
                  {"frame_end", Frame.entry_frame_end},
                  {"frame_flags", Frame.flags},
                  {"alignment", Alignment.entry_frame_alignment},
                  {"residue", Alignment.entry_frame_residue},
                  {"separation_flags", Work.base.flags},
                  {"proof_flags", Proof.flags}}}};
  if (!Complete)
    Evidence["error"] = "fixture unresolved indirect branch";
  if (Report)
    *Report = copy(Evidence.dump());
  return Complete ? copy("/* recovered explicit state */\n"
                         "unsigned recovered_fixture(void *state) {\n"
                         "  (void)state;\n"
                         "  return 0;\n"
                         "}\n")
                  : nullptr;
}

const char *neverd_ir_view_ex_json(neverd_session_t s, neverd_va_t address,
                                   const char *representation,
                                   std::size_t offset, std::size_t limit,
                                   const char *options) {
  const auto policy = Json::parse(options ? options : "{}", nullptr, false);
  if (!policy.is_object() ||
      (policy.contains("symbolic") && !policy["symbolic"].is_boolean())) {
    session(s)->error = "invalid source options";
    return nullptr;
  }
  if (!policy.empty()) {
    std::fprintf(stderr, "fixture source options %s\n", policy.dump().c_str());
    std::fflush(stderr);
  }
  if (session(s)->path.ends_with("source-options-fail.bin") &&
      policy.value("symbolic", false)) {
    session(s)->error = "fixture transformation refused";
    return nullptr;
  }
  if (session(s)->path.ends_with("source-options-slow.bin") &&
      policy.value("symbolic", false)) {
    std::fprintf(stderr, "fixture symbolic transformation started\n");
    std::fflush(stderr);
    std::this_thread::sleep_for(std::chrono::seconds(30));
  }
  const char *raw =
      neverd_ir_view_json(s, address, representation, offset, limit);
  if (!raw)
    return nullptr;
  auto page = Json::parse(raw);
  neverd_free_string(raw);
  page["fixture_source_options"] = policy;
  return copy(page.dump());
}

namespace {
/// An LLVM IR page as the engine pages a function's view: the function
/// between the declarations of what it refers to and its attribute groups
/// and metadata, with the image address each global name stands for.
std::string llvmViewPage(std::uint64_t address, std::size_t offset,
                         std::size_t limit) {
  const std::string mirror = "@__nd_codeptr_FFFF800012343000";
  const std::string function =
      "@function_" + std::to_string((address - Base) / 16);
  const std::vector<std::string> lines{
      "; ModuleID = 'neverd_output'\n",
      "target triple = \"x86_64-unknown-linux-gnu\"\n",
      "\n",
      "; NeverD's mirror of the 64 image bytes at 0xFFFF800012343000 (.data), "
      "which\n",
      "; hold pointers the loader relocates. An offset into it is an image "
      "address,\n",
      "; 0xFFFF800012343000 + offset. This function uses:\n",
      ";   +8 = 0xFFFF800012343008 data_slot\n",
      ";   +16 = 0xFFFF800012343010\n",
      ";   +24 = 0xFFFF800012343018\n",
      mirror + " = external global [64 x i8]\n",
      "\n",
      "declare i64 @llvm.example(i64)\n",
      "\n",
      "; Address: " + hexAddress(address) + "\n",
      "define i64 " + function + "(i64 %arg0) #0 !neverd.windows.eh !0 {\n",
      "entry:\n",
      "  %slot = load i64, ptr getelementptr (i8, ptr " + mirror +
          ", i64 8), align 8 ; 0xFFFF800012343008 data_slot\n",
      "  %pick = select i1 true, ptr getelementptr (i8, ptr " + mirror +
          ", i64 16), ptr getelementptr (i8, ptr " + mirror +
          ", i64 24) ; 0xFFFF800012343010, 0xFFFF800012343018\n",
      "  %sum = add i64 %slot, %arg0\n",
      "  %folded = call i64 @llvm.example(i64 %sum)\n",
      "  br label %done\n",
      "\n",
      "done:                                             ; preds = %entry\n",
      "  ret i64 %folded\n",
      "}\n",
      "\n",
      "attributes #0 = { nounwind }\n",
      "\n",
      "!0 = !{}\n"};
  constexpr std::size_t Definition = 13, Epilogue = 25;
  const Json references = Json::array(
      {{{"line", 9}, {"name", mirror}, {"address", hexAddress(DataBase)}},
       {{"line", 14}, {"name", function}, {"address", hexAddress(address)}},
       {{"line", 16}, {"name", mirror}, {"address", hexAddress(DataBase + 8)}},
       {{"line", 17},
        {"name", mirror},
        {"address", hexAddress(DataBase + 0x10)}},
       {{"line", 17},
        {"name", mirror},
        {"address", hexAddress(DataBase + 0x18)}}});
  const auto bytesBefore = [&](std::size_t line) {
    std::size_t bytes = 0;
    for (std::size_t i = 0; i < line && i < lines.size(); ++i)
      bytes += lines[i].size();
    return bytes;
  };
  const auto first = std::min(offset, lines.size());
  const auto end = first + std::min(limit, lines.size() - first);
  std::string text;
  for (auto i = first; i < end; ++i)
    text += lines[i];
  Json onPage = Json::array();
  for (const auto &reference : references)
    if (reference["line"].get<std::size_t>() >= first &&
        reference["line"].get<std::size_t>() < end)
      onPage.push_back(reference);
  return Json{{"schema_version", 1},
              {"address", hexAddress(address)},
              {"representation", "llvm"},
              {"mapping_status", "unsupported_representation"},
              {"text", text},
              {"rows", Json::array()},
              {"library_regions", Json::array()},
              {"references", onPage},
              {"offset", first},
              {"byte_offset", bytesBefore(first)},
              {"total_lines", lines.size()},
              {"complete", end == lines.size()},
              {"next_offset", end == lines.size() ? Json(nullptr) : Json(end)},
              {"prelude",
               {{"lines", Definition}, {"end_byte", bytesBefore(Definition)}}},
              {"epilogue",
               {{"lines", lines.size() - Epilogue},
                {"begin_byte", bytesBefore(Epilogue)}}}}
      .dump();
}
} // namespace

// The fixture's fast text needs no reading ahead; the call says it came, on
// the worker's diagnostics, and "fast-unread.bin" is still not read.
// "fast-slow-ahead.bin" takes a while, as a large program's whole read does.
int neverd_prepare_fast_view(neverd_session_t s) {
  auto &state = *session(s);
  state.error.clear();
  if (state.path.ends_with("fast-preview.bin") ||
      state.path.ends_with("fast-preview-late.bin")) {
    std::puts("fixture fast view preparing");
    std::fflush(stdout);
    if (!discovery_fixture::waitFor(state.path + ".release-fast")) {
      state.error = "fast preview gate timed out";
      return 0;
    }
  }
  if (state.path.ends_with("fast-slow-ahead.bin")) {
    std::puts("fixture fast view preparing");
    std::fflush(stdout);
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
  }
  std::puts("fixture fast view prepared");
  std::fflush(stdout);
  if (state.path.ends_with("fast-unread.bin")) {
    state.error = "fast decompile reads x86-64 code only";
    return 0;
  }
  return 1;
}

const char *neverd_ir_view_json(neverd_session_t s, neverd_va_t address,
                                const char *representation, std::size_t offset,
                                std::size_t limit) {
  session(s)->error.clear();
  // The fast route's text: each function reads as one return, the line of
  // the return anchored to an instruction. "fast-unread.bin" is a program
  // the route does not read, and "fast-left-out.bin" leaves its second
  // function out.
  const auto &input = session(s)->path;
  if (std::string_view(representation) == "fast-bounded" &&
      input.ends_with("fast-page-limit.bin")) {
    session(s)->error = "FAST page exceeds its byte budget";
    return nullptr;
  }
  const bool late = input.ends_with("fast-preview-late.bin");
  const bool preview = std::string_view(representation) == "fast-preview" &&
                       (input.ends_with("fast-preview.bin") || late);
  if (preview && late && address == Base) {
    std::puts("fixture preview waiting");
    std::fflush(stdout);
    if (!discovery_fixture::waitFor(input + ".release-preview")) {
      session(s)->error = "preview gate timed out";
      return nullptr;
    }
    std::puts("fixture preview released");
    std::fflush(stdout);
  }
  if (preview && !late && address == Base + 16) {
    std::puts("fixture preview unavailable");
    std::fflush(stdout);
    return copy(Json{{"mapping_status", "needs_full_fast_analysis"},
                     {"rows", Json::array()}}
                    .dump());
  }
  if (std::string_view(representation) == "fast" || preview) {
    const auto &path = session(s)->path;
    if (path.ends_with("fast-unread.bin"))
      return copy(Json{{"schema_version", 1},
                       {"address", hexAddress(address)},
                       {"representation", "fast"},
                       {"rows", Json::array()},
                       {"mapping_status", "unsupported_architecture"},
                       {"reason", "fast decompile reads x86-64 code only"}}
                      .dump());
    // A preview may be readable before a cross-function fact rules out
    // the final page. Hold that page at the same gate as a successful read.
    const bool leftOut =
        (path.ends_with("fast-left-out.bin") && address == Base + 16) ||
        (!preview && path.ends_with("fast-preview.bin") &&
         address == Base + 48);
    const std::string name =
        "function_" + std::to_string((address - Base) / 16);
    const std::vector<std::string> lines =
        leftOut ? std::vector<std::string>{"// " + name + " at " +
                                           hexAddress(address) +
                                           " is left out: it uses the x87 "
                                           "register stack\n"}
                : std::vector<std::string>{
                      "// " + hexAddress(address) + "\n", name + "()\n", "{\n",
                      preview ? "    return 5;\n" : "    return 7;\n", "}\n"};
    const auto first = std::min(offset, lines.size());
    const auto end = first + std::min(limit, lines.size() - first);
    std::string text;
    Json rows = Json::array();
    for (auto i = first; i < end; ++i) {
      text += lines[i];
      const bool anchored = !leftOut && i == 3;
      rows.push_back(
          {{"line", i},
           {"object_id", i},
           {"kind", anchored ? "statement" : "text"},
           {"mapping_status", anchored ? "instruction_anchor" : "unmapped"},
           {"addresses", anchored ? Json::array({hexAddress(address + 3)})
                                  : Json::array()}});
    }
    Json page{{"schema_version", 1},
              {"address", hexAddress(address)},
              {"representation", "fast"},
              {"dialect", "c"},
              {"mapping_status", "instruction_anchors"},
              {"provenance_complete", false},
              {"text", text},
              {"rows", rows},
              {"offset", first},
              {"total_lines", lines.size()},
              {"complete", end == lines.size()},
              {"next_offset", end == lines.size() ? Json(nullptr) : Json(end)}};
    if (preview)
      page["function_only"] = true;
    if (leftOut)
      page["left_out"] = "it uses the x87 register stack";
    return copy(page.dump());
  }
  if (session(s)->path.ends_with("llvm-view.bin") &&
      std::string(representation) == "llvm")
    return copy(llvmViewPage(address, offset, limit));
  if (session(s)->path.find("xrefs-") != std::string::npos) {
    const bool delayed = session(s)->path.ends_with("xrefs-delayed.bin");
    const bool unmapped = session(s)->path.ends_with("xrefs-unmapped.bin");
    const bool published = session(s)->path.ends_with("xrefs-address.bin");
    const bool caller = address == Base + 0x160;
    std::vector<std::string> lines{
        "int function_" + std::to_string((address - Base) / 16) + "() {\n",
        delayed  ? "  return delayed_function();\n"
        : caller ? "  return function_20();\n"
                 : "  return 42;\n",
        "}\n"};
    if (published)
      for (auto &line : lines)
        if (const auto at = line.find("function_20"); at != std::string::npos)
          line.replace(at, std::string("function_20").size(),
                       "display_function");
    const auto first = std::min(offset, lines.size());
    const auto end = first + std::min(limit, lines.size() - first);
    std::string text;
    std::size_t begin = 0;
    Json rows = Json::array();
    for (std::size_t i = 0; i < first; ++i)
      begin += lines[i].size();
    for (auto i = first; i < end; ++i) {
      text += lines[i];
      rows.push_back({{"line", i},
                      {"kind", "source"},
                      {"mapping_status",
                       i == 1 && !unmapped ? "instruction_anchor" : "unmapped"},
                      {"addresses", i == 1 && !unmapped
                                        ? Json::array({hexAddress(address + 3)})
                                        : Json::array()}});
    }
    Json names = Json::array();
    if (published)
      if (const auto at = text.find("display_function");
          at != std::string::npos)
        names.push_back(
            {{"begin_byte", begin + at},
             {"end_byte", begin + at + std::string("display_function").size()},
             {"identifier", "display_function"},
             {"address", hexAddress(Base + 0x140)}});
    return copy(Json{
        {"schema_version", 1},
        {"address", hexAddress(address)},
        {"representation", representation},
        {"dialect", "c"},
        {"text", text},
        {"rows", rows},
        {"offset", first},
        {"byte_offset", begin},
        {"total_lines", lines.size()},
        {"complete", end == lines.size()},
        {"next_offset", end == lines.size() ? Json(nullptr) : Json(end)},
        {"library_regions", Json::array()},
        {"source_names",
         names}}.dump());
  }
  if (session(s)->sourceCacheFixture()) {
    auto &state = *session(s);
    static const auto Instance =
        std::chrono::steady_clock::now().time_since_epoch().count();
    if (!state.wholeProgramPrepared && state.preparedEntry != address) {
      state.error = "fixture source read used another function's pipeline";
      return nullptr;
    }
    ++state.sourcePages;
    const bool refreshBudget =
        state.path.ends_with("source-cache-refresh-budget.bin");
    const bool large = state.path.ends_with("source-cache-budget.bin");
    const bool spilled = state.path.ends_with("source-cache-spilled.bin");
    const bool repeatedMetadata =
        state.path.ends_with("source-cache-metadata.bin");
    const std::size_t total = spilled                             ? 120000
                              : refreshBudget || repeatedMetadata ? 600
                              : large                             ? 9000
                                                                  : 4;
    const auto first = std::min(offset, total);
    const auto pageLimit =
        repeatedMetadata ? std::min(limit, std::size_t{4}) : limit;
    const auto end = first + std::min(pageLimit, total - first);
    std::string text;
    Json rows = Json::array();
    const auto line = [&](std::size_t index) {
      if (index == 0)
        return "int function_" + std::to_string((address - Base) / 16) +
               "(void) {\n";
      if (index == 1)
        return std::string("  int value = 1;\n");
      if (index == 2)
        return std::string("  return value;\n");
      if (index == 3)
        return std::string("}\n");
      return "// " + std::string(refreshBudget ? 4096 : 512, 'x') + "\n";
    };
    std::size_t begin = 0;
    for (std::size_t i = 0; i < std::min(first, std::size_t{4}); ++i)
      begin += line(i).size();
    if (first > 4)
      begin += (first - 4) * line(4).size();
    for (auto i = first; i < end; ++i) {
      text += line(i);
      rows.push_back(
          {{"line", i},
           {"object_id", "source:" + std::to_string(i)},
           {"kind", "source"},
           {"mapping_status",
            i == 2 || spilled ? "instruction_anchor" : "unmapped"},
           {"addresses", spilled  ? Json::array({hexAddress(address + i * 4)})
                         : i == 2 ? Json::array({hexAddress(address + 2)})
                                  : Json::array()}});
    }
    Json names = Json::array(), references = Json::array();
    if (state.path.ends_with("source-cache-ordered.bin") ||
        state.path.ends_with("source-cache-unordered.bin") ||
        state.path.ends_with("source-cache-nested.bin")) {
      const auto bytesBefore = [&](std::size_t index) {
        std::size_t bytes = 0;
        for (std::size_t i = 0; i < index; ++i)
          bytes += line(i).size();
        return bytes;
      };
      for (std::size_t i = 0; i < total; ++i) {
        names.push_back({{"begin_byte", bytesBefore(i)},
                         {"end_byte", bytesBefore(std::min(i + 2, total))},
                         {"identifier", "span_" + std::to_string(i)}});
        references.push_back({{"line", i}, {"marker", i * 2}});
        references.push_back({{"line", i}, {"marker", i * 2 + 1}});
      }
      if (state.path.ends_with("source-cache-nested.bin"))
        names[0]["end_byte"] = bytesBefore(total);
      if (state.path.ends_with("source-cache-unordered.bin")) {
        std::reverse(rows.begin(), rows.end());
        std::reverse(names.begin(), names.end());
        std::reverse(references.begin(), references.end());
      }
    }
    Json view{{"schema_version", 1},
              {"address", hexAddress(address)},
              {"representation", representation},
              {"dialect", "c"},
              {"text", text},
              {"rows", rows},
              {"offset", first},
              {"byte_offset", begin},
              {"total_lines", total},
              {"complete", end == total},
              {"next_offset", end == total ? Json(nullptr) : Json(end)},
              {"library_regions", Json::array()},
              {"source_names", names},
              {"code_names", names},
              {"references", references},
              {"fixture_prepares", state.sourcePrepares},
              {"fixture_instance", std::to_string(Instance)},
              {"fixture_prepared_view", state.preparedView},
              {"fixture_pages", state.sourcePages},
              {"fixture_renders", state.sourceRenders}};
    if (state.path.ends_with("source-cache-virtual.bin"))
      view["virtual_calls"] = Json::array({{{"from", hexAddress(address + 2)},
                                            {"to", hexAddress(Base + 48)},
                                            {"table", hexAddress(Base + 512)},
                                            {"slot", hexAddress(Base + 528)},
                                            {"slot_offset", "0x0"},
                                            {"symbol", "_ZN6Device5valueEv"},
                                            {"receiver_type", "Device"},
                                            {"resolution", "static_type"}}});
    // The fixtures that state a function's names, as a real page does.
    if (state.path.find("render-store") != std::string::npos) {
      const auto named = state.names.find(address);
      const bool renamed = named != state.names.end();
      const auto origin = renamed ? "user" : "stated";
      const auto own = "function_" + std::to_string((address - Base) / 16);
      view["function_identity"] = {
          {"addr", hexAddress(address)},
          {"name", renamed ? named->second : own},
          {"display_name", renamed ? named->second : own},
          {"linkage_name", own},
          {"name_origin", origin},
          {"display_origin", origin}};
    }
    // Whole-function metadata is repeated by the real source API. Retaining
    // every copy exceeds the cache even though this document itself fits.
    if (repeatedMetadata)
      view["fixture_metadata"] = std::string(2 * 1024 * 1024, 'm');
    return copy(view.dump());
  }
  if (session(s)->path.ends_with("code-edits.bin") ||
      session(s)->path.ends_with("code-edits-cpp.bin") ||
      session(s)->path.ends_with("code-edits-mapped.bin") ||
      session(s)->path.ends_with("code-numbers.bin") ||
      session(s)->path.ends_with("code-numbers-paged.bin") ||
      session(s)->path.ends_with("code-labels.bin") ||
      session(s)->path.ends_with("code-frame.bin") ||
      session(s)->path.ends_with("code-fill.bin") ||
      session(s)->path.ends_with("code-suffix.bin") ||
      session(s)->path.ends_with("code-folding.bin") ||
      session(s)->path.ends_with("code-folding-cpp.bin") ||
      session(s)->path.ends_with("code-brackets.bin") ||
      session(s)->path.ends_with("code-repeats.bin") ||
      session(s)->path.ends_with("code-calls.bin") ||
      session(s)->path.ends_with("local-references.bin") ||
      session(s)->path.ends_with("local-references-cpp.bin") ||
      session(s)->path.ends_with("tab-sync-paged.bin")) {
    const bool localReferences =
        session(s)->path.ends_with("local-references.bin") ||
        session(s)->path.ends_with("local-references-cpp.bin");
    const bool codeFolding = session(s)->path.ends_with("code-folding.bin") ||
                             session(s)->path.ends_with("code-folding-cpp.bin");
    const bool paged =
        localReferences || session(s)->path.ends_with("tab-sync-paged.bin");
    // Numbers on two rows mapped to instructions, beside a comment's.
    const bool numbers = session(s)->path.ends_with("code-numbers.bin");
    std::string full = "#include <stdint.h>\n"
                       "int32_t function_20(int32_t v0) {\n"
                       "  int32_t v1 = v0 + function_22();\n"
                       "  const char *message = \"v0 v1 function_22\";\n"
                       "  return v1;\n"
                       "}\n";
    if (numbers)
      full = "#include <stdint.h>\n"
             "int32_t function_20(int32_t v0) {\n"
             "  int32_t v1 = v0 + 24; /* 8 */\n"
             "  return v1 & 0xFFFFFFFF;\n"
             "}\n";
    // A number on the third page, after statements without digits.
    if (session(s)->path.ends_with("code-numbers-paged.bin")) {
      full = "#include <stdint.h>\n"
             "int32_t function_20(int32_t v0) {\n";
      for (int i = 0; i < 600; ++i)
        full += "  v0 += v0;\n";
      full += "  return v0 + 24;\n}\n";
    }
    // A goto to a label HighC names after its block, entry + 10. The engine
    // may map the label's row to a statement around it: entry + 6 here.
    const bool labels = session(s)->path.ends_with("code-labels.bin");
    if (labels) {
      char label[32];
      std::snprintf(label, sizeof label, "L_%llX",
                    static_cast<unsigned long long>(address + 0xA));
      full = std::string("#include <stdint.h>\n"
                         "int32_t function_20(int32_t v0) {\n"
                         "  if (v0)\n"
                         "    goto ") +
             label + ";\n  v0 = 1;\n" + label +
             ":\n"
             "  return v0;\n"
             "}\n";
    }
    // HighC names the record after the function. LLVM C leaves it anonymous.
    const bool suffix = session(s)->path.ends_with("code-suffix.bin");
    const bool fill = session(s)->path.ends_with("code-fill.bin");
    const bool frame =
        suffix || fill || session(s)->path.ends_with("code-frame.bin");
    if (frame) {
      char record[32];
      std::snprintf(record, sizeof record, "frame_%llX",
                    static_cast<unsigned long long>(address));
      const bool llvm = std::string_view(representation) == "llvmc";
      const std::string storage = llvm ? "frame0" : "stack_storage";
      full = "#include <stdint.h>\n"
             "int32_t function_20(int32_t v0) {\n"
             "  _Alignas(16) struct ";
      if (!llvm)
        full += std::string(record) + " ";
      full += "{\n"
              "    uint8_t gap0[54];\n"
              "    uint16_t var_m32;\n"
              "    uint64_t var_m30;\n"
              "    uint8_t gap40[88];\n"
              "  } " +
              storage + ";\n  " + storage + ".var_m32 = (uint16_t)v0;\n  " +
              storage + ".var_m30 = 2;\n  return " + storage + ".var_m32;\n}\n";
      if (fill)
        full = std::string("#include <stdint.h>\n"
                           "#include <string.h>\n"
                           "uint64_t f(void) {\n"
                           "  _Alignas(16) struct ") +
               (llvm ? "" : std::string(record) + " ") +
               "{\n"
               "    uint64_t var_m38;\n"
               "    uint64_t var_m30;\n"
               "    uint64_t var_m28;\n"
               "  } " +
               storage + ";\n  memset(&" + storage +
               ".var_m30, 0, 0x10);\n  return " + storage + ".var_m28;\n}\n";
      if (suffix)
        full = std::string("#include <stdint.h>\n"
                           "uint32_t f(void (*fill)(uintptr_t), uint32_t n) {\n"
                           "  _Alignas(8) struct ") +
               (llvm ? "" : std::string(record) + " ") +
               "{\n"
               "    uint32_t var_m50;\n"
               "    uint8_t gap4[4];\n"
               "    int32_t var_m48;\n"
               "    int32_t var_m44;\n"
               "  } " +
               storage + ";\n  " + storage +
               ".var_m50 = n;\n  fill((uintptr_t)&" + storage +
               ".var_m48);\n  return (uint32_t)" + storage +
               ".var_m48 + (uint32_t)" + storage + ".var_m44 + " + storage +
               ".var_m50;\n}\n";
    }
    if (codeFolding)
      full = "#include <stdint.h>\n"
             "int32_t function_20(int32_t v0) {\n"
             "  int32_t v7 = v0;\n"
             "  if (v7) {\n"
             "    while (v7) {\n"
             "      --v7;\n"
             "    }\n"
             "  } else {\n"
             "    for (int32_t v1 = 0; v1 < 2; ++v1) {\n"
             "      v7 += v1;\n"
             "    }\n"
             "  }\n"
             "  switch (v7) {\n"
             "  case 2:\n"
             "    v7 = 3;\n"
             "    break;\n"
             "  }\n"
             "  return v7;\n"
             "}\n";
    // Lines that read the same and differ by their numbers alone, after one
    // that reaches beyond a view; two of them map to one instruction.  Past
    // the first screens of them, a block folds two lines away above a comment
    // over lines that holds one more of them. Keep the text above the
    // workbench's 512-line whole-document request so the refresh first shows
    // a partial page before rebuilding the complete folded view.
    const bool repeats = session(s)->path.ends_with("code-repeats.bin");
    if (repeats) {
      full = "#include <stdint.h>\n"
             "int32_t function_20(int32_t v0) {\n"
             "  //";
      for (int i = 0; i < 60; ++i)
        full += " beyond";
      full += "\n";
      for (int i = 0; i < 520; ++i) {
        if (i == 120)
          full += "  if (v0) {\n    v0 += 2;\n    v0 += 3;\n  }\n";
        if (i == 160)
          full += "  /*\n  v0 += 1;\n  */\n";
        full += "  v0 += 1;\n";
      }
      full += "  return v0;\n}\n";
    }
    // Calls of one function down two pages, beside a few of another: two on
    // a line with characters beyond ASCII between them, under a comment and
    // over a string that spell its name and link nothing, one on a line that
    // begins within a comment, one that heads a block, and a library
    // operation among those of the second page.
    const bool calls = session(s)->path.ends_with("code-calls.bin");
    if (calls) {
      full = "#include <stdint.h>\n"
             "int32_t function_20(int32_t v0) {\n"
             "  // function_22 \xE5\x90\x8D \xC3\xA9: a comment names nothing\n"
             "  v0 += function_22(v0); /* \xE5\x90\x8D\xE7\xA7\xB0 */ v0 -= "
             "function_22(v0);\n"
             "  const char *message = \"function_22\";\n"
             "  /* a comment that goes on\n"
             "     and ends */ v0 += function_22(v0);\n";
      for (int i = 0; i < 300; ++i) {
        if (i == 20)
          full += "  if (function_22(v0)) {\n    v0 += 1;\n    v0 += 2;\n  }\n";
        full += i % 50 == 7 ? "  v0 ^= function_21(v0);\n"
                            : "  v0 += function_22(v0);\n";
      }
      full += "  return v0;\n}\n";
    }
    // Brackets of the code, nested and across lines, beside brackets of a
    // string and a comment.
    if (session(s)->path.ends_with("code-brackets.bin"))
      full = "#include <stdint.h>\n"
             "int32_t function_20(int32_t v0) {\n"
             "  const char *message = \"(v0]\";\n"
             "  int32_t v1[2] = {v0, (v0 + 1)};\n"
             "  if (v0) {\n"
             "    v1[(v0 & 1)] = function_22(v1[0]); /* ) */\n"
             "  }\n"
             "  return v1[0];\n"
             "}\n";
    if (localReferences)
      full = "#include <stdint.h>\n"
             "struct Box { int64_t v7; };\n"
             "int64_t function_20(int64_t v0) {\n"
             "  int64_t v7 = 0;\n"
             "  int64_t v70 = 4;\n"
             "  struct Box box;\n"
             "  const char *message = \"v7\"; // v7\n"
             "  box.v7 = v70;\n"
             "  // \xe4\xb8\xad\xe6\x96\x87 v7\n"
             "  const char *label = \"\xe4\xb8\xad\xe6\x96\x87\"; v7 += v0;\n";
    if (paged)
      for (int i = localReferences ? 10 : 6; i < 700; ++i)
        full += localReferences && i == 550
                    ? "  v7 += v0;\n"
                    : "// code line " + std::to_string(i) + "\n";
    if (localReferences)
      full += "  return v7 + v7;\n}\n";
    std::vector<std::size_t> starts{0};
    for (std::size_t i = 0; i + 1 < full.size(); ++i)
      if (full[i] == '\n')
        starts.push_back(i + 1);
    const auto first = std::min(offset, starts.size());
    const auto end = first + std::min(limit, starts.size() - first);
    Json rows = Json::array();
    for (auto i = first; i < end; ++i) {
      const bool mapped =
          (labels && i >= 3 && i <= 6) || (frame && i >= 8 && i <= 10) ||
          (session(s)->path.ends_with("code-edits-mapped.bin") && i == 2) ||
          (numbers && (i == 2 || i == 3)) || (codeFolding && i == 5) ||
          (paged && i == 550) || (repeats && (i == 3 || i == 4 || i == 6));
      rows.push_back(
          {{"line", i},
           {"object_id", "source:" + std::to_string(i)},
           {"kind", "source"},
           {"mapping_status", mapped ? "mapped" : "unmapped"},
           {"addresses",
            !mapped  ? Json::array()
            : labels ? Json::array({hexAddress(address + (i == 3   ? 2
                                                          : i == 4 ? 4
                                                          : i == 5 ? 6
                                                                   : 0xC))})
            : frame  ? Json::array({hexAddress(address + (i == 8   ? 4
                                                          : i == 9 ? 6
                                                                   : 0xC))})
            : paged  ? Json::array(
                           {hexAddress(address + 8), hexAddress(address + 9)})
            : i == 3 ? Json::array({hexAddress(address + 6)})
                     : Json::array({hexAddress(address + 2)})}});
    }
    const auto beginByte = first < starts.size() ? starts[first] : full.size();
    const auto endByte = end < starts.size() ? starts[end] : full.size();
    // The lines a library operation takes, where a text has one.
    const bool taken = paged || calls;
    const std::size_t low = calls ? 280 : 549, top = low + 3;
    Json page{
        {"schema_version", 1},
        {"address", hexAddress(address)},
        {"representation", representation},
        {"dialect", "c"},
        {"text", full.substr(beginByte, endByte - beginByte)},
        {"rows", rows},
        {"offset", first},
        {"byte_offset", beginByte},
        {"total_lines", starts.size()},
        {"complete", end == starts.size()},
        {"next_offset", end == starts.size() ? Json(nullptr) : Json(end)},
        {"prelude",
         {{"lines", localReferences ? 2 : 1},
          {"end_byte", starts[localReferences ? 2 : 1]}}},
        {"library_regions",
         taken ? Json::array(
                     {{{"id", "late-operation"},
                       {"display_name", "fixture operation"},
                       {"foldable", true},
                       {"mapping_status", "mapped"},
                       {"spans", Json::array({{{"begin_byte", starts[low]},
                                               {"end_byte", starts[top]}}})}}})
               : Json::array()},
        {"source_names", Json::array()}};
    if (fill && std::string_view(representation) == "llvmc") {
      const auto at = full.find("memset(");
      const auto end = full.find(';', at) + 1;
      page["frame_views"] = {
          {"bytes", 24},
          {"objects", Json::array()},
          {"zeros",
           Json::array(
               {{{"begin", at}, {"end", end}, {"offset", 8}, {"bytes", 16}}})}};
    }
    if (suffix)
      page["frame_suffix"] = {
          {"bytes", 16}, {"scalar_bytes", 4}, {"offset", 8}, {"alignment", 4}};
    return copy(page.dump());
  }
  if (session(s)->path.ends_with("virtual-target-names.bin") ||
      std::string(representation) == "source" ||
      std::string(representation) == "rust" ||
      std::string(representation) == "go") {
    // One function of the Rust fixture is refused.
    if (session(s)->path.ends_with("pseudocode-rust.bin") &&
        address == Base + 0x180) {
      session(s)->error = "fixture refuses this function";
      return nullptr;
    }
    return copy(spelledPage(s, address, representation, offset, limit));
  }
  // LLVM-C pages place the definition after a three-line prelude.
  if (std::string(representation) == "llvmc") {
    // Globals declared as decompiled C and as C through LLVM declare them.
    const std::string prelude =
        "#include <stdint.h>\n"
        "typedef struct QDomNode QDomNode;\n"
        "extern int Bar_ctor() __asm__(\"_ZN3BarC1Ev\"); /* Bar::Bar() */\n"
        "/* neverd.image: 0x20 */\n"
        "int64_t dso_handle = 0x20;\n"
        "extern uint64_t qword_10; /* 0x10 */\n\n";
    std::vector<std::string> lines = {
        "#include <stdint.h>\n",
        "typedef struct QDomNode QDomNode;\n",
        "extern int Bar_ctor() __asm__(\"_ZN3BarC1Ev\"); /* "
        "Bar::Bar() */\n",
        "/* neverd.image: 0x20 */\n",
        "int64_t dso_handle = 0x20;\n",
        "extern uint64_t qword_10; /* 0x10 */\n",
        "\n",
        "/* neverd.entry */\n"};
    const bool large = session(s)->path.ends_with("pseudocode-large.bin");
    for (int i = 0; i < (large ? 20000 : 700); ++i) {
      if (session(s)->path.ends_with("pseudocode-navigation.bin") && i < 3) {
        if (i == 0)
          lines.push_back("int caller(void) {\n");
        else if (i == 1)
          lines.push_back(address == Base + 0x140 ? "  return Bar_ctor();\n"
                                                  : "  return 42;\n");
        else
          lines.push_back("}\n");
      } else if (large) {
        lines.push_back(
            "  value = (value ^ 12345) + helper(value); // code line " +
            std::to_string(i) + "\n");
      } else {
        lines.push_back("// code line " + std::to_string(i) + "\n");
      }
    }
    const auto total = lines.size();
    const auto first = std::min(offset, total);
    const auto end = first + std::min(limit, total - first);
    std::size_t byteOffset = 0;
    for (std::size_t i = 0; i < first; ++i)
      byteOffset += lines[i].size();
    std::string text;
    Json rows = Json::array();
    for (auto i = first; i < end; ++i) {
      text += lines[i];
      rows.push_back({{"line", i},
                      {"object_id", "llvmc:line:" + std::to_string(i)},
                      {"kind", "source"},
                      {"mapping_status", "unmapped"},
                      {"addresses", Json::array()}});
    }
    Json result{{"schema_version", 1},
                {"address", hexAddress(address)},
                {"representation", representation},
                {"mapping_status", "library_regions"},
                {"text", text},
                {"rows", rows},
                {"library_regions", Json::array()},
                {"offset", first},
                {"byte_offset", byteOffset},
                {"total_lines", total},
                {"complete", end == total},
                {"next_offset", end == total ? Json(nullptr) : Json(end)},
                {"prelude", {{"lines", 7}, {"end_byte", prelude.size()}}}};
    if (large)
      result["fixture_pages"] = ++session(s)->sourcePages;
    return copy(result.dump());
  }
  // Otherwise this mock represents an older page API that maps Low/Med only;
  // C requests exercise the worker's legacy fallback.
  if (std::string(representation) != "low" &&
      std::string(representation) != "med")
    return copy(Json{{"mapping_status", "unsupported_representation"},
                     {"rows", Json::array()}}
                    .dump());
  Json rows = Json::array();
  std::string text;
  const auto end =
      std::min<std::size_t>(700, std::min<std::size_t>(offset, 700) + limit);
  for (auto i = offset; i < end; ++i) {
    text += "// code line " + std::to_string(i) + "\n";
    rows.push_back(
        {{"line", i},
         {"object_id",
          std::string(representation) + ":op:" + std::to_string(i)},
         {"kind", i == 0 ? "header" : "operation"},
         {"mapping_status", i == 0 ? "unmapped" : "instruction_anchor"},
         {"addresses",
          i == 0 ? Json::array() : Json::array({hexAddress(address + i)})}});
  }
  return copy(Json{{"schema_version", 1},
                   {"address", hexAddress(address)},
                   {"representation", representation},
                   {"text", text},
                   {"rows", rows},
                   {"mapping_status", "instruction_anchors"},
                   {"provenance_complete", false},
                   {"offset", offset},
                   {"total_lines", 700},
                   {"next_offset", end == 700 ? Json(nullptr) : Json(end)},
                   {"complete", end == 700}}
                  .dump());
}
// The fixture's function_9 reads as a demangled C++ method.
const char *neverd_demangle(const char *name) {
  if (!name)
    return nullptr;
  return copy(std::string_view(name) == "function_9" ? "Widget::draw()" : name);
}
const char *neverd_switches_json(neverd_session_t, neverd_va_t first, int) {
  // function_8 loads a table of three offsets from the table, in the free
  // end of the read-only data, and dispatches through it.
  constexpr std::uint64_t Entry = Base + 0x80, Table = RodataBase + 0x14;
  Json switches = Json::array();
  if (first <= Entry)
    switches.push_back(
        {{"function", hexAddress(Entry)},
         {"jump", hexAddress(Entry + 6)},
         {"load", hexAddress(Entry + 5)},
         {"table", hexAddress(Table)},
         {"entry_size", 4},
         {"stride", 4},
         {"storage", Json::array({Json::array({hexAddress(Table), 4, 4, 3})})},
         {"form", "table_relative"},
         {"targets",
          Json::array({Json::array({hexAddress(Entry + 8), 0, 0}),
                       Json::array({hexAddress(Entry + 10), 1, 1}),
                       Json::array({hexAddress(Entry + 8), 2, 2})})}});
  return copy(Json{{"switches", switches}, {"next_entry", nullptr}}.dump());
}
const char *neverd_string_encodings_json(void) {
  return copy(Json::array({{{"name", "ascii"},
                            {"spelling", ""},
                            {"unit", 1},
                            {"default", true}},
                           {{"name", "utf-8"},
                            {"spelling", "UTF-8"},
                            {"unit", 1},
                            {"default", true}},
                           {{"name", "utf-16le"},
                            {"spelling", "UTF-16LE"},
                            {"unit", 2},
                            {"default", true}},
                           {{"name", "gbk"},
                            {"spelling", "GBK"},
                            {"unit", 1},
                            {"default", false},
                            {"legacy", true}},
                           {{"name", "big5"},
                            {"spelling", "Big5"},
                            {"unit", 1},
                            {"default", false},
                            {"legacy", true}}})
                  .dump());
}
const char *neverd_strings_ex_json(neverd_session_t s, const char *options) {
  if (session(s)->path.ends_with("strings-preview.bin")) {
    Json rows = Json::array();
    for (int i = 0; i < 4; ++i) {
      const auto value = std::string(398, 'a') + "\xe4\xb8\xad\xe6\x96\x87" +
                         std::string(3 * 1024 * 1024 + i, 'x') +
                         "needle-at-end";
      rows.push_back({{"addr", hexAddress(Base + i)},
                      {"value", value},
                      {"length", value.size()},
                      {"encoding", "utf-8"}});
    }
    return copy(rows.dump());
  }
  if (session(s)->path.ends_with("strings-sort.bin")) {
    Json rows = Json::array();
    for (int i = 0; i < 600; ++i)
      rows.push_back({{"addr", hexAddress(Base + i)},
                      {"value", "string " + std::to_string(i)},
                      {"length", (i * 37) % 101 + 4},
                      {"encoding", i % 2 ? "utf-8" : "ascii"}});
    return copy(rows.dump());
  }
  const Json parsed =
      options ? Json::parse(options, nullptr, false) : Json::object();
  const auto wanted = [&](const char *encoding) {
    if (!parsed.contains("encodings"))
      return true;
    for (const auto &name : parsed["encodings"])
      if (name == encoding)
        return true;
    return false;
  };
  Json items = Json::array();
  // Symbols spell the literals of literal-names.bin, which are listed
  // whichever encodings are searched.
  const bool literals = literalFixture(s);
  if (literals)
    items.push_back({{"addr", hexAddress(CodeLiteral)},
                     {"length", 6},
                     {"chars", 6},
                     {"encoding", "ascii"},
                     {"literal", true},
                     {"value", "Inline"}});
  if (wanted("utf-8"))
    items.push_back({{"addr", hexAddress(RodataBase)},
                     {"length", 6},
                     {"chars", 2},
                     {"encoding", "utf-8"},
                     {"value", "\xe4\xb8\xad\xe6\x96\x87"}});
  if (literals || wanted("utf-16le")) {
    Json wide = {{"addr", hexAddress(RodataBase + 8)},
                 {"length", 8},
                 {"chars", 4},
                 {"encoding", "utf-16le"},
                 {"value", "Wide"}};
    if (literals)
      wide["literal"] = true;
    items.push_back(std::move(wide));
  }
  return copy(items.dump());
}
// The rows neverd_strings_ex_json lists, a page at a time.
const char *neverd_strings_page_json(neverd_session_t s, const char *options,
                                     neverd_va_t firstAddress, int maxRows) {
  const char *raw = neverd_strings_ex_json(s, options);
  if (!raw)
    return nullptr;
  const auto rows = Json::parse(raw);
  std::free(const_cast<char *>(raw));
  Json strings = Json::array();
  Json next = nullptr;
  for (const auto &row : rows) {
    if (parseAddress(row.at("addr").get<std::string>()) < firstAddress)
      continue;
    if (static_cast<int>(strings.size()) >= std::max(1, maxRows)) {
      next = row.at("addr");
      break;
    }
    strings.push_back(row);
  }
  return copy(Json{{"next_addr", next}, {"strings", strings}}.dump());
}
const char *neverd_decode_text_json(const unsigned char *bytes, int size,
                                    const char *encoding) {
  // ASCII shows printable bytes; UTF-16LE shows printable ASCII units at
  // their first byte and nothing at the second.  Others are unknown.
  const std::string_view name(encoding);
  if ((name != "ascii" && name != "utf-16le") || size < 0)
    return nullptr;
  const auto shown = [](unsigned value) {
    return value >= 0x20 && value < 0x7f
               ? Json(std::string(1, static_cast<char>(value)))
               : Json(nullptr);
  };
  Json cells = Json::array();
  for (int i = 0; i < size; ++i) {
    if (name == "ascii") {
      cells.push_back(shown(bytes[i]));
    } else if (i % 2 == 0 && i + 1 < size) {
      cells.push_back(shown(bytes[i] | bytes[i + 1] << 8));
    } else {
      cells.push_back(i % 2 ? Json("") : Json(nullptr));
    }
  }
  return copy(Json{{"cells", cells}}.dump());
}
const char *neverd_strings_json(neverd_session_t s, int) {
  Json items = Json::array();
  for (int i = 0; i < 600; ++i)
    items.push_back({{"addr", hexAddress(Base + i)},
                     {"value", "string " + std::to_string(i)},
                     {"length", session(s)->path.ends_with("strings-sort.bin")
                                    ? (i * 37) % 101 + 1
                                    : 10}});
  return copy(items.dump());
}
const char *neverd_segments_json(neverd_session_t s) {
  if (session(s)->path.ends_with("large-unsized.bin"))
    return copy(Json::array({{{"name", ".text"},
                              {"va", hexAddress(Base)},
                              {"size", hexAddress(codeSize(s))},
                              {"flags", "R-X"}}})
                    .dump());
  return copy(Json::array({{{"name", ".text"},
                            {"va", hexAddress(Base)},
                            {"size", hexAddress(codeSize(s))},
                            {"flags", "R-X"}},
                           {{"name", ".data.rel.ro"},
                            {"va", hexAddress(DataBase)},
                            {"size", "0x40"},
                            {"flags", "R--"}},
                           {{"name", ".rodata"},
                            {"va", hexAddress(RodataBase)},
                            {"size", "0x20"},
                            {"flags", "R--"}},
                           {{"name", ".bss"},
                            {"va", hexAddress(BssBase)},
                            {"size", "0x40"},
                            {"flags", "RW-"}}})
                  .dump());
}
const char *neverd_sections_json(neverd_session_t s) {
  if (session(s)->path.ends_with("large-unsized.bin"))
    return copy(Json::array({{{"name", ".text"},
                              {"segment", ".text"},
                              {"va", hexAddress(Base)},
                              {"size", codeSize(s)},
                              {"file_off", 0},
                              {"file_sz", codeSize(s)},
                              {"alignment", 1},
                              {"flags", "R-X"}}})
                    .dump());
  // Spelled like the engine: numeric sizes and R/W/X flags.
  return copy(Json::array({{{"name", ".text"},
                            {"segment", ".text"},
                            {"va", hexAddress(Base)},
                            {"size", codeSize(s)},
                            {"file_off", 0x1000},
                            {"file_sz", codeSize(s)},
                            {"alignment", 16},
                            {"flags", "R-X"}},
                           {{"name", ".data.rel.ro"},
                            {"segment", ".data.rel.ro"},
                            {"va", hexAddress(DataBase)},
                            {"size", DataSlots * 8},
                            {"file_off", 0x4000},
                            {"file_sz", DataSlots * 8},
                            {"alignment", 8},
                            {"flags", "R--"}},
                           {{"name", ".rodata"},
                            {"segment", ".rodata"},
                            {"va", hexAddress(RodataBase)},
                            {"size", RodataSize},
                            {"file_off", 0x4100},
                            {"file_sz", RodataSize},
                            {"alignment", 16},
                            {"flags", "R--"}},
                           {{"name", ".bss"},
                            {"segment", ".bss"},
                            {"va", hexAddress(BssBase)},
                            {"size", BssSize},
                            {"file_off", 0x4120},
                            {"file_sz", 0},
                            {"alignment", 32},
                            {"flags", "RW-"}}})
                  .dump());
}
const char *neverd_symbols_json(neverd_session_t s) {
  Json rows = Json::array(
      {{{"addr", hexAddress(Base)},
        {"name", "function_0"},
        {"type", "function"}},
       {{"addr", hexAddress(BssBase)}, {"name", "stderr"}, {"size", 8}}});
  // MSVC's names of literals spell them rather than naming objects.
  if (literalFixture(s)) {
    rows.push_back({{"addr", hexAddress(CodeLiteral)},
                    {"literal", true},
                    {"name", "??_C@_06MOCKMOCK@Inline@"},
                    {"size", 0}});
    rows.push_back({{"addr", hexAddress(RodataBase + 8)},
                    {"literal", true},
                    {"name", "??_C@_19LKAMOCKA@?$AAW?$AAi?$AAd?$AAe@"},
                    {"size", 0}});
  }
  // The user's names of data replace the symbols' or add rows of their own.
  for (const auto &[address, name] : session(s)->names) {
    if (neverd_func_find_by_addr(s, address) >= 0)
      continue;
    bool replaced = false;
    for (auto &row : rows)
      if (parseAddress(row.at("addr").get<std::string>()) == address) {
        row["name"] = name;
        row.erase("literal");
        replaced = true;
      }
    if (!replaced)
      rows.push_back(
          {{"addr", hexAddress(address)}, {"name", name}, {"size", 0}});
  }
  return copy(rows.dump());
}
const char *neverd_imports_json(neverd_session_t s) {
  if (session(s)->path.ends_with("pseudocode-import.bin"))
    return copy(Json::array({{{"name", "function_22"},
                              {"module", "fixture"},
                              {"iat_addr", hexAddress(Base + 0x160)}}})
                    .dump());
  return copy(Json::array().dump());
}
const char *neverd_exports_json(neverd_session_t) {
  return copy(Json::array({{{"addr", hexAddress(Base)},
                            {"name", "function_0"},
                            {"ordinal", 1}}})
                  .dump());
}
const char *neverd_entrypoints_json(neverd_session_t) {
  return copy(
      Json::array(
          {{{"addr", hexAddress(Base)}, {"name", "start"}, {"type", "entry"}}})
          .dump());
}
// An admitted library identity and a reference-confirmed candidate. Older
// engines without an explicit admission decision also remain candidates.
const char *neverd_sig_matches_json(neverd_session_t) {
  return copy(Json::array({{{"addr", hexAddress(Base + 16)},
                            {"name", "function_1"},
                            {"auto_name", "function_1"},
                            {"name_evidence", "image_symbol"},
                            {"source", "mock"}},
                           {{"addr", hexAddress(Base + 32)},
                            {"name", "guessed_library_routine"},
                            {"auto_name", ""},
                            {"name_evidence", "none"},
                            {"confirmed", true},
                            {"source", "mock"}},
                           {{"addr", hexAddress(Base + 48)},
                            {"name", "legacy_guess"},
                            {"source", "mock"}}})
                  .dump());
}
void neverd_session_restrict_function(neverd_session_t, neverd_va_t) {}
const char *neverd_search_bytes(neverd_session_t, const unsigned char *pattern,
                                int length, int limit) {
  Json hits = Json::array();
  if (pattern && length > 0 && length <= 16 && pattern[0] + length <= 16) {
    bool ramp = true;
    for (int i = 1; i < length; ++i)
      ramp = ramp && pattern[i] == pattern[0] + i;
    for (int i = 0; ramp && i < 600 && static_cast<int>(hits.size()) < limit;
         ++i)
      hits.push_back({{"addr", hexAddress(Base + 16 * i + pattern[0])}});
  }
  return copy(hits.dump());
}
const char *neverd_search_string(neverd_session_t, const char *pattern,
                                 int caseSensitive, int limit) {
  Json hits = Json::array();
  const auto fold = [caseSensitive](std::string text) {
    if (!caseSensitive)
      for (auto &c : text)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
  };
  const auto needle = fold(pattern ? pattern : "");
  for (int i = 0;
       !needle.empty() && i < 600 && static_cast<int>(hits.size()) < limit;
       ++i) {
    const auto value = "string " + std::to_string(i);
    if (fold(value).find(needle) != std::string::npos)
      hits.push_back({{"addr", hexAddress(Base + i)}, {"value", value}});
  }
  return copy(hits.dump());
}
const char *neverd_search_page(neverd_session_t s, const char *options) {
  const auto p = Json::parse(options);
  const auto pattern = p.at("pattern").get<std::string>();
  const bool backward = p.value("backward", false);
  const auto from = p.contains("from")
                        ? std::optional<uint64_t>(std::stoull(
                              p.at("from").get<std::string>(), nullptr, 0))
                        : std::nullopt;
  const char *raw = nullptr;
  if (p.value("kind", "text") == "bytes") {
    std::vector<unsigned char> bytes;
    std::string hex;
    for (const auto c : pattern)
      if (c != ' ' && c != '\t')
        hex += c;
    if (hex.empty() || hex.size() % 2) {
      session(s)->error = "Byte patterns contain hexadecimal pairs";
      return nullptr;
    }
    for (size_t i = 0; i < hex.size(); i += 2) {
      if (!std::isxdigit(static_cast<unsigned char>(hex[i])) ||
          !std::isxdigit(static_cast<unsigned char>(hex[i + 1]))) {
        session(s)->error = "Byte patterns contain hexadecimal pairs";
        return nullptr;
      }
      bytes.push_back(static_cast<unsigned char>(
          std::stoul(hex.substr(i, 2), nullptr, 16)));
    }
    raw = neverd_search_bytes(s, bytes.data(), int(bytes.size()), 600);
  } else
    raw = neverd_search_string(s, pattern.c_str(),
                               p.value("case_sensitive", false), 600);
  auto hits = Json::parse(raw);
  std::free(const_cast<char *>(raw));
  if (backward)
    std::reverse(hits.begin(), hits.end());
  Json items = Json::array();
  bool complete = true;
  for (const auto &hit : hits) {
    const auto address =
        std::stoull(hit.at("addr").get<std::string>(), nullptr, 0);
    if (from && (backward ? address >= *from : address <= *from))
      continue;
    if (items.size() == p.value("limit", 256u)) {
      complete = false;
      break;
    }
    items.push_back(hit);
  }
  return copy(Json{{"items", items},
                   {"complete", complete},
                   {"next_address", complete || items.empty()
                                        ? Json(nullptr)
                                        : items.back().at("addr")}}
                  .dump());
}
const char *neverd_xrefs_to_json(neverd_session_t s, neverd_va_t address) {
  session(s)->error.clear();
  return copy(Json::array({{{"from", hexAddress(address + 8)},
                            {"func", "function_0"},
                            {"block", 0}}})
                  .dump());
}
const char *neverd_xrefs_from_json(neverd_session_t s, neverd_va_t address) {
  session(s)->error.clear();
  return copy(Json::array({{{"to", hexAddress(address + 8)},
                            {"func", "function_0"},
                            {"opcode", "COPY"}}})
                  .dump());
}
const char *neverd_cfg_json(neverd_session_t s, neverd_va_t address) {
  session(s)->error.clear();
  if (session(s)->sourceCacheFixture() && !session(s)->wholeProgramPrepared &&
      session(s)->preparedEntry != address) {
    session(s)->error = "fixture graph read used another function's pipeline";
    return nullptr;
  }
  Json nodes = Json::array(), edges = Json::array();
  const int count = address == Base + 2   ? 10000
                    : address == Base + 1 ? 501
                    : session(s)->path.ends_with("code-edits-mapped.bin") ? 16
                                                                          : 2;
  for (int i = 0; i < count; ++i) {
    nodes.push_back({{"id", i},
                     {"start", hexAddress(address + i)},
                     {"end", hexAddress(address + i + 1)},
                     {"insn_count", 1},
                     {"disasm", {"nop"}}});
    if (i)
      edges.push_back({{"from", i - 1}, {"to", i}, {"type", "unconditional"}});
  }
  return copy(Json{{"nodes", nodes}, {"edges", edges}}.dump());
}
void neverd_annotation_set(neverd_session_t s, neverd_va_t address,
                           const char *text) {
  if (!text || !*text)
    session(s)->annotations.erase(address);
  else
    session(s)->annotations[address] = text;
}
const char *neverd_annotation_get(neverd_session_t s, neverd_va_t address) {
  auto it = session(s)->annotations.find(address);
  return it == session(s)->annotations.end() ? nullptr : copy(it->second);
}
const char *neverd_annotations_json(neverd_session_t s) {
  Json result = Json::array();
  for (const auto &[address, text] : session(s)->annotations)
    result.push_back({{"addr", hexAddress(address)}, {"text", text}});
  return copy(result.dump());
}
int neverd_annotations_load(neverd_session_t s) {
  try {
    auto values =
        read(projectFile(session(s)->path, project_files::File::Annotations));
    session(s)->annotations.clear();
    for (const auto &item : values)
      session(s)
          ->annotations[parseAddress(item.at("addr").get<std::string>())] =
          item.at("text");
    return 0;
  } catch (...) {
    return 1;
  }
}
const char *neverd_renames_json(neverd_session_t s) {
  Json result = Json::array();
  for (const auto &[address, name] : session(s)->names)
    result.push_back(
        {{"addr", hexAddress(address)},
         {"renamed", name},
         {"original",
          address == Base + 0x150 &&
                  session(s)->path.ends_with("pseudocode-navigation.bin")
              ? "_ZN3BarC1Ev"
              : "function_" + std::to_string((address - Base) / 16)}});
  return copy(result.dump());
}
int neverd_renames_load(neverd_session_t s) {
  try {
    auto values =
        read(projectFile(session(s)->path, project_files::File::Renames));
    session(s)->names.clear();
    for (const auto &item : values)
      session(s)->names[parseAddress(item.at("addr").get<std::string>())] =
          item.at("renamed");
    return 0;
  } catch (...) {
    return 1;
  }
}
// Function edits as the engine keeps them: the last edit at an address
// decides.
int neverd_func_create(neverd_session_t s, neverd_va_t address) {
  auto &state = *session(s);
  if (address < Base || address - Base >= codeSize(s)) {
    state.error = hexAddress(address) + " is not in executable code";
    return -1;
  }
  if (neverd_func_find_by_addr(s, address) >= 0) {
    state.error = "a function already starts at " + hexAddress(address);
    return -1;
  }
  state.functionEdits[address] = true;
  state.functions = listedFunctions(state.functionEdits, state.imageFunctions,
                                    state.absentFunctions);
  return 0;
}
int neverd_func_delete(neverd_session_t s, neverd_va_t address) {
  auto &state = *session(s);
  if (neverd_func_find_by_addr(s, address) < 0) {
    state.error = "no function starts at " + hexAddress(address);
    return -1;
  }
  state.functionEdits[address] = false;
  state.functionAttributes.erase(address);
  state.functions = listedFunctions(state.functionEdits, state.imageFunctions,
                                    state.absentFunctions);
  return 0;
}
constexpr const char *FunctionAttributeKeys[] = {"noreturn", "library",
                                                 "static", "color", "type"};
int neverd_func_edit(neverd_session_t s, neverd_va_t address,
                     const char *text) {
  auto &state = *session(s);
  if (neverd_func_find_by_addr(s, address) < 0) {
    state.error = "no function starts at " + hexAddress(address);
    return -1;
  }
  Json row;
  try {
    row = Json::parse(text ? text : "");
  } catch (...) {
    row = nullptr;
  }
  if (!row.is_object()) {
    state.error = "a function edit is a JSON object";
    return -1;
  }
  Json stated = state.functionAttributes.contains(address)
                    ? state.functionAttributes[address]
                    : Json::object();
  for (const auto &[key, value] : row.items()) {
    if (std::find(std::begin(FunctionAttributeKeys),
                  std::end(FunctionAttributeKeys),
                  key) == std::end(FunctionAttributeKeys)) {
      state.error = "unknown function attribute \"" + key + "\"";
      return -1;
    }
    // A declaration of a type the mock's library lacks does not read.
    if (key == "type" && value.is_string() &&
        value.get<std::string>().find("NOPE") != std::string::npos) {
      state.error = "the declaration does not read: 1:1: 'NOPE' names no type";
      return -1;
    }
    if (value.is_null())
      stated.erase(key);
    else
      stated[key] = value;
  }
  if (stated.empty())
    state.functionAttributes.erase(address);
  else
    state.functionAttributes[address] = stated;
  return 0;
}
const char *neverd_func_attributes_json(neverd_session_t s,
                                        neverd_va_t address) {
  auto &state = *session(s);
  const int index = neverd_func_find_by_addr(s, address);
  if (index < 0) {
    state.error = "no function starts at " + hexAddress(address);
    return nullptr;
  }
  const Json stated = state.functionAttributes.contains(address)
                          ? state.functionAttributes[address]
                          : Json::object();
  const auto size = static_cast<std::uint64_t>(neverd_func_size(s, index));
  const char *name = neverd_func_name(s, index);
  const std::string spelled = name ? name : "";
  neverd_free_string(name);
  Json result{{"addr", hexAddress(address)},
              {"name", spelled},
              {"start", hexAddress(address)},
              {"end", hexAddress(address + size)},
              {"noreturn", stated.value("noreturn", false)},
              {"library", stated.value("library", false)},
              {"static", stated.contains("static") ? stated["static"] : Json()},
              {"color", stated.contains("color") ? stated["color"] : Json()},
              {"purged_bytes", 0},
              {"type", stated.contains("type") ? stated["type"] : Json()},
              {"stated", stated}};
  return copy(result.dump());
}
const char *neverd_func_type_json(neverd_session_t s, neverd_va_t address,
                                  const char *options) {
  auto &state = *session(s);
  state.error.clear();
  if (neverd_func_find_by_addr(s, address) < 0) {
    state.error = "no function starts at " + hexAddress(address);
    return nullptr;
  }
  Json query = Json::object();
  try {
    if (options && *options)
      query = Json::parse(options);
  } catch (const Json::exception &) {
    state.error = "malformed request";
    return nullptr;
  }
  const bool stated = state.functionAttributes.contains(address) &&
                      state.functionAttributes[address].contains("type");
  std::string declaration = mockDeclaration(s, address);
  if (query.contains("declaration"))
    declaration = query["declaration"].get<std::string>();
  if (query.contains("parameter")) {
    std::string type = query.value("type", std::string());
    if (type.find("NOPE") != std::string::npos) {
      state.error = "the type does not read: 1:1: 'NOPE' names no type";
      return nullptr;
    }
    auto parameters = mockParameters(declaration);
    const auto index = query["parameter"].get<std::size_t>();
    if (index >= parameters.size()) {
      state.error = "\"parameter\" is a position from 0 to " +
                    std::to_string(parameters.size() - 1);
      return nullptr;
    }
    // A type that ends in a name names the parameter too.
    const auto named = mockParameters("f(" + type + ")");
    if (!named.empty() && !named[0].first.empty() && !named[0].second.empty())
      parameters[index] = named[0];
    else
      parameters[index].first = type;
    std::string list;
    for (const auto &[parameterType, name] : parameters)
      list += (list.empty() ? "" : ", ") + parameterType +
              (parameterType.ends_with("*") ? "" : " ") + name;
    declaration =
        declaration.substr(0, declaration.find('(')) + "(" + list + ")";
  }
  Json reply{{"entry", hexAddress(address)},
             {"stated", stated && !query.contains("declaration") &&
                            !query.contains("parameter")},
             {"declaration", declaration}};
  if (const auto bad = declaration.find("NOPE"); bad != std::string::npos) {
    reply["problems"] = Json::array({{{"line", 1},
                                      {"column", bad + 1},
                                      {"message", "'NOPE' names no type"}}});
    return copy(reply.dump());
  }
  static const char *const Locations[] = {"rcx", "rdx", "r8", "r9"};
  Json parameters = Json::array();
  std::size_t index = 0;
  for (const auto &[type, name] : mockParameters(declaration)) {
    Json parameter{{"name", name}, {"type", type}};
    parameter["location"] =
        index < 4 ? std::string(Locations[index])
                  : "stack+0x" + hexAddress(0x28 + 8 * (index - 4)).substr(2);
    parameters.push_back(std::move(parameter));
    ++index;
  }
  const auto open = declaration.find('(');
  const auto head = declaration.substr(0, open);
  const auto space = head.find_last_of(" *");
  reply["name"] = space == std::string::npos ? head : head.substr(space + 1);
  reply["return"] = space == std::string::npos ? "int" : head.substr(0, space);
  reply["variadic"] = false;
  reply["parameters"] = std::move(parameters);
  return copy(reply.dump());
}
const char *neverd_functions_json(neverd_session_t s) {
  std::map<std::uint64_t, Json> rows;
  for (const auto &[address, created] : session(s)->functionEdits)
    rows[address]["state"] = created ? "created" : "deleted";
  for (const auto &[address, stated] : session(s)->functionAttributes)
    rows[address].update(stated);
  Json result = Json::array();
  for (auto &[address, row] : rows) {
    row["addr"] = hexAddress(address);
    result.push_back(std::move(row));
  }
  return copy(result.dump());
}
int neverd_functions_load(neverd_session_t s) {
  try {
    std::map<std::uint64_t, bool> edits;
    std::map<std::uint64_t, Json> attributes;
    for (const auto &item :
         read(projectFile(session(s)->path, project_files::File::Functions))) {
      const auto address = parseAddress(item.at("addr").get<std::string>());
      if (item.contains("state"))
        edits[address] = item.at("state").get<std::string>() == "created";
      for (const char *key : FunctionAttributeKeys)
        if (item.contains(key))
          attributes[address][key] = item.at(key);
    }
    session(s)->functionEdits = std::move(edits);
    session(s)->functionAttributes = std::move(attributes);
    session(s)->functions =
        listedFunctions(session(s)->functionEdits, session(s)->imageFunctions,
                        session(s)->absentFunctions);
    return 0;
  } catch (...) {
    return 1;
  }
}
// Data items as the engine keeps them: values, strings and undefined runs
// that share no byte.
int neverd_item_set(neverd_session_t s, neverd_va_t address, const char *text) {
  auto &state = *session(s);
  try {
    const auto row = Json::parse(text);
    const auto kind = row.at("kind").get<std::string>();
    std::uint64_t size = kind == "byte"    ? 1
                         : kind == "word"  ? 2
                         : kind == "dword" ? 4
                         : kind == "qword" ? 8
                                           : 0;
    if (kind == "code") {
      const auto instructions = fixtureInstructions(address, 1, false, false);
      if (instructions.empty() ||
          (row.contains("size") &&
           row.at("size") != instructions.front().at("size"))) {
        state.error = "invalid code definition";
        return -1;
      }
      size = instructions.front().at("size").get<std::uint64_t>();
    }
    if (!size && kind != "string" && kind != "undefined") {
      state.error = "unknown data item kind " + kind;
      return -1;
    }
    if (!size)
      size = row.at("size").get<std::uint64_t>();
    // Undefined bytes give way and stay undefined around the item.
    std::map<std::uint64_t, Json> items;
    for (const auto &[at, item] : state.items) {
      const auto end = at + item.at("size").get<std::uint64_t>();
      if (end <= address || at >= address + size) {
        items[at] = item;
        continue;
      }
      if (item.at("kind") != "undefined") {
        if (at == address)
          continue;
        state.error = "the item shares bytes with the one at " + hexAddress(at);
        return -1;
      }
      if (at < address)
        items[at] = {{"addr", hexAddress(at)},
                     {"kind", "undefined"},
                     {"size", address - at}};
      if (end > address + size)
        items[address + size] = {{"addr", hexAddress(address + size)},
                                 {"kind", "undefined"},
                                 {"size", end - address - size}};
    }
    state.items = std::move(items);
    Json stored{{"addr", hexAddress(address)}, {"kind", kind}, {"size", size}};
    if (row.contains("encoding"))
      stored["encoding"] = row["encoding"];
    state.items[address] = std::move(stored);
    return 0;
  } catch (const Json::exception &) {
    state.error = "invalid data item";
    return -1;
  }
}
int neverd_item_clear(neverd_session_t s, neverd_va_t address) {
  if (!session(s)->items.erase(address)) {
    session(s)->error = "no data item starts at " + hexAddress(address);
    return -1;
  }
  return 0;
}
const char *neverd_items_json(neverd_session_t s) {
  Json result = Json::array();
  for (const auto &[address, item] : session(s)->items)
    result.push_back(item);
  return copy(result.dump());
}
int neverd_items_load(neverd_session_t s) {
  try {
    std::map<std::uint64_t, Json> items;
    for (const auto &item :
         read(projectFile(session(s)->path, project_files::File::Items)))
      items[parseAddress(item.at("addr").get<std::string>())] = item;
    session(s)->items = std::move(items);
    return 0;
  } catch (...) {
    return 1;
  }
}
// Operand formats as the engine keeps them.
int neverd_operand_format_set(neverd_session_t s, neverd_va_t address,
                              int operand, const char *text) {
  auto &state = *session(s);
  if (operand < 0 || operand > 7) {
    state.error = "an operand index is 0 to 7";
    return -1;
  }
  auto &operands = state.operandFormats[address];
  try {
    const auto format = text ? Json::parse(text) : Json(nullptr);
    const auto base = format.is_null() ? std::string("number")
                                       : format.at("base").get<std::string>();
    const bool negate = format.is_object() && format.value("negate", false);
    const bool invert = format.is_object() && format.value("invert", false);
    // A structure offset names a record of the fixture's types.
    const auto type = format.is_object() ? format.value("type", std::string())
                                         : std::string();
    if (base == "struct" && (negate || invert || !localTypesFixture(s) ||
                             (type != "_DEVICE" && type != "_LIST_ENTRY") ||
                             state.forgottenTypes.count(type))) {
      state.error = "no structure or union named " + type;
      return -1;
    }
    if (base == "number" && !negate && !invert)
      operands.erase(operand);
    else
      operands[operand] = {{"operand", operand},
                           {"base", base},
                           {"negate", negate},
                           {"invert", invert}};
    if (base == "struct") {
      operands[operand]["type"] = type;
      operands[operand]["delta"] = format.value("delta", 0);
    }
  } catch (const Json::exception &) {
    state.error = "invalid operand format";
    return -1;
  }
  if (operands.empty())
    state.operandFormats.erase(address);
  return 0;
}
const char *neverd_operand_formats_json(neverd_session_t s) {
  Json rows = Json::array();
  for (const auto &[address, operands] : session(s)->operandFormats) {
    Json list = Json::array();
    for (const auto &[index, format] : operands)
      list.push_back(format);
    rows.push_back({{"addr", hexAddress(address)}, {"operands", list}});
  }
  return copy(rows.dump());
}
int neverd_operand_formats_load(neverd_session_t s) {
  try {
    std::map<std::uint64_t, std::map<int, Json>> formats;
    for (const auto &row :
         read(projectFile(session(s)->path, project_files::File::Operands)))
      for (const auto &format : row.at("operands"))
        formats[parseAddress(row.at("addr").get<std::string>())]
               [format.at("operand").get<int>()] = format;
    session(s)->operandFormats = std::move(formats);
    return 0;
  } catch (...) {
    return 1;
  }
}
// The strings neverd_strings_ex_json lists, read from their first byte.
const char *neverd_string_at(neverd_session_t s, neverd_va_t address,
                             const char *) {
  if (address == RodataBase)
    return copy(Json{{"addr", hexAddress(address)},
                     {"length", 6},
                     {"chars", 2},
                     {"encoding", "utf-8"},
                     {"value", "\xe4\xb8\xad\xe6\x96\x87"},
                     {"unit", 1}}
                    .dump());
  if (address == RodataBase + 8)
    return copy(Json{{"addr", hexAddress(address)},
                     {"length", 8},
                     {"chars", 4},
                     {"encoding", "utf-16le"},
                     {"value", "Wide"},
                     {"unit", 2}}
                    .dump());
  session(s)->error = "no string starts at " + hexAddress(address);
  return nullptr;
}
int neverd_read_bytes(neverd_session_t s, neverd_va_t address,
                      unsigned char *buffer, int size) {
  const int n = mock_original_bytes(s, address, buffer, size);
  for (int i = 0; i < n; ++i) {
    const auto found = session(s)->patches.find(address + i);
    if (found != session(s)->patches.end())
      buffer[i] = std::stoul(found->second.at("current").get<std::string>(),
                             nullptr, 16);
  }
  return n;
}
const char *neverd_byte_patch_preview(neverd_session_t s,
                                      const neverd_byte_patch_options_v1 *o) {
  if (!o || o->struct_size < sizeof(*o) || o->address < Base ||
      o->address - Base >= CodeSize) {
    session(s)->error = "unmapped patch";
    return nullptr;
  }
  std::string hex = o->bytes ? o->bytes : "";
  Json covers = Json::array();
  // Fixed preview fixtures exercise UI consent, not an alternative assembler.
  if (std::string(o->kind) == "assemble") {
    const std::string text = o->text ? o->text : "";
    if (text == "ret")
      hex = "c390";
    else if (text == "mov eax, 1") {
      if (!o->allow_overlap) {
        session(s)->error = "overlap requires consent";
        return nullptr;
      }
      hex = "b8010000009090";
      covers.push_back({{"address", hexAddress(o->address + 2)},
                        {"size", 5},
                        {"text", "mov eax, 48"}});
    }
    covers.push_back({{"address", hexAddress(o->address)},
                      {"size", 2},
                      {"text", "jne next"}});
  }
  if (std::string(o->kind) == "nop")
    hex = "90";
  if (hex.empty() || hex.size() % 2 ||
      !std::all_of(hex.begin(), hex.end(),
                   [](unsigned char c) { return std::isxdigit(c); }) ||
      hex.size() / 2 > Base + CodeSize - o->address) {
    session(s)->error = "invalid patch bytes";
    return nullptr;
  }
  std::string before;
  constexpr char digits[] = "0123456789abcdef";
  for (size_t i = 0; i < hex.size() / 2; ++i) {
    unsigned char b;
    neverd_read_bytes(s, o->address + i, &b, 1);
    before += digits[b >> 4];
    before += digits[b & 15];
  }
  return copy(Json{{"address", hexAddress(o->address)},
                   {"size", hex.size() / 2},
                   {"kind", o->kind},
                   {"original", before},
                   {"current", hex},
                   {"covers", covers},
                   {"decoded", Json::array()},
                   {"warnings", Json::array()}}
                  .dump());
}
const char *neverd_byte_patch_apply(neverd_session_t s,
                                    const neverd_byte_patch_options_v1 *o) {
  const char *raw = neverd_byte_patch_preview(s, o);
  if (!raw)
    return nullptr;
  const auto plan = Json::parse(raw);
  if (o->expected && plan.at("original") != o->expected) {
    std::free(const_cast<char *>(raw));
    session(s)->error = "stale preview";
    return nullptr;
  }
  const auto hex = plan.at("current").get<std::string>();
  constexpr char digits[] = "0123456789abcdef";
  for (size_t i = 0; i < hex.size() / 2; ++i) {
    unsigned char b;
    mock_original_bytes(s, o->address + i, &b, 1);
    const std::string original{digits[b >> 4], digits[b & 15]};
    const auto now = hex.substr(i * 2, 2);
    if (original == now)
      session(s)->patches.erase(o->address + i);
    else
      session(s)->patches[o->address + i] = {
          {"addr", hexAddress(o->address + i - Base)},
          {"file_off", hexAddress(o->address + i - Base)},
          {"va", hexAddress(o->address + i)},
          {"size", 1},
          {"original", original},
          {"current", now},
          {"kind", o->kind}};
  }
  return raw;
}
int neverd_byte_patch_revert(neverd_session_t s, neverd_va_t address,
                             uint64_t size) {
  if (!size)
    size = 1;
  auto &rows = session(s)->patches;
  for (auto it = rows.lower_bound(address);
       it != rows.end() && it->first - address < size;)
    it = rows.erase(it);
  return 0;
}
const char *neverd_byte_patches_json(neverd_session_t s) {
  Json rows = Json::array();
  for (const auto &[at, row] : session(s)->patches)
    rows.push_back(row);
  return copy(rows.dump());
}
int neverd_byte_patches_load(neverd_session_t s) {
  try {
    std::map<uint64_t, Json> rows;
    for (const auto &row :
         read(projectFile(session(s)->path, project_files::File::Patches)))
      rows.emplace(parseAddress(row.at("va").get<std::string>()), row);
    session(s)->patches = std::move(rows);
    return 0;
  } catch (const std::exception &e) {
    session(s)->error = e.what();
    return -1;
  }
}
int neverd_byte_patches_export(neverd_session_t s, const char *path, int) {
  if (std::filesystem::exists(path)) {
    session(s)->error = "output already exists";
    return -1;
  }
  std::ifstream input(session(s)->path, std::ios::binary);
  std::string data((std::istreambuf_iterator<char>(input)), {});
  for (const auto &[at, row] : session(s)->patches) {
    if (at - Base >= data.size()) {
      session(s)->error = "invalid fixture export";
      return -1;
    }
    data[at - Base] =
        std::stoul(row.at("current").get<std::string>(), nullptr, 16);
  }
  std::ofstream(path, std::ios::binary).write(data.data(), data.size());
  return 0;
}
const char *neverd_byte_patch_context_json(neverd_session_t s,
                                           neverd_va_t address) {
  unsigned char b;
  if (neverd_read_bytes(s, address, &b, 1) != 1)
    return nullptr;
  constexpr char digits[] = "0123456789abcdef";
  Json actions = {"bytes", "nop", "assemble"};
  if (session(s)->patches.contains(address))
    actions.push_back("revert");
  return copy(Json{
      {"address", hexAddress(address)},
      {"bytes", std::string{digits[b >> 4], digits[b & 15]}},
      {"text", "nop"},
      {"actions",
       actions}}.dump());
}
}

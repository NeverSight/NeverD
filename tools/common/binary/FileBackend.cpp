//===- FileBackend.cpp - An input the engine could not load ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Open an input for binary queries: the engine's read-only session when the
/// engine loads it, and the file itself when the engine refuses its contents.
/// A reader then still has the file's identity and bytes, and every other
/// query says why no image is there.
///
//===----------------------------------------------------------------------===//

#include "Backend.h"
#include "FileCache.h"
#include "Tools.h"
#include "neverd-worker/Engine.h"
#include "neverd-worker/EngineSymbols.h"
#include "neverd-worker/InputBytes.h"
#include "neverd-worker/PythonCode.h"
#include "neverd-worker/WasmSource.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <system_error>
#include <vector>

namespace neverd::binary_tools {
namespace {
namespace fs = std::filesystem;
// The only revision a file read as bytes has: nothing in it changes.
constexpr const char *FileRevision = "1";

std::string utf8(const fs::path &Path) {
  const auto Text = Path.u8string();
  return std::string(Text.begin(), Text.end());
}

fs::path pathOf(const std::string &Text) {
  return fs::path(std::u8string(Text.begin(), Text.end()));
}

std::string sha256(const fs::path &Path, std::uintmax_t Size) {
  using Hash = const char *(*)(const unsigned char *, size_t);
  const auto Digest = worker::engineSymbol<Hash>("neverd_sha256_hex");
  if (!Digest)
    throw std::runtime_error("This engine cannot hash an input it does not "
                             "load");
  std::vector<unsigned char> Bytes(Size);
  std::ifstream Input(Path, std::ios::binary);
  if (Size && !Input.read(reinterpret_cast<char *>(Bytes.data()),
                          static_cast<std::streamsize>(Size)))
    throw std::runtime_error("Cannot read the input to identify it");
  const char *Text = Digest(Bytes.data(), Bytes.size());
  if (!Text)
    throw std::runtime_error("Cannot identify the input");
  std::string Result(Text);
  neverd_free_string(Text);
  return Result;
}

/// \p Text with each occurrence of \p Location replaced by \p Name.
std::string named(std::string Text, const std::string &Location,
                  const std::string &Name) {
  if (Location.empty())
    return Text;
  for (auto At = Text.find(Location); At != std::string::npos;
       At = Text.find(Location, At + Name.size()))
    Text.replace(At, Location.size(), Name);
  return Text;
}

/// The engine's own session of the input, or the file when the engine
/// refuses what it holds.  \p Open runs the engine's open and throws its
/// error; \p Refused makes the file's backend from that reason.
template <typename OpenT, typename LoadedT, typename RefusedT>
std::unique_ptr<Backend> openWith(OpenT Open, LoadedT Loaded,
                                  RefusedT Refused) {
  try {
    Open();
  } catch (const transport::Error &Failure) {
    if (Failure.code != "load_failed")
      throw;
    return Refused(Failure.what());
  }
  return Loaded();
}
} // namespace

FileBackend::FileBackend(worker::Engine &Session, const fs::path &Input,
                         const std::string &Refusal)
    : FileBackend(nullptr, Input, Refusal) {
  Engine = &Session;
}

FileBackend::FileBackend(std::unique_ptr<worker::Engine> Owned,
                         const fs::path &Input, const std::string &Refusal)
    : OwnedEngine(std::move(Owned)), Engine(OwnedEngine.get()), Path(Input) {
  std::error_code Error;
  const bool Regular = fs::is_regular_file(Path, Error);
  if (!Error && Regular)
    Size = fs::file_size(Path, Error);
  if (!Error && Regular)
    Time = fs::last_write_time(Path, Error);
  // Without a file to read, the engine's refusal is the whole answer.
  if (Error || !Regular)
    throw transport::Error("load_failed", Refusal);
  Hash = sha256(Path, Size);
  // The refusal names the file by where the host keeps it; the reader of
  // these answers knows the file by its name. Replace the longer spelling
  // first: /var/... is a suffix of /private/var/... on macOS.
  const auto Name = utf8(Path.filename());
  auto Location = utf8(Path);
  std::string Other;
  if (const auto Canonical = fs::canonical(Path, Error);
      !Error && Canonical != Path) {
    Other = utf8(Canonical);
    if (Other.size() > Location.size())
      Location.swap(Other);
  }
  Failure = named(named(Refusal, Location, Name), Other, Name);
  Wasm = worker::isWasmModule(Path) && worker::offersWasmSource();
  Python = !Wasm && worker::offersPythonCode() &&
           worker::inspectedFormat(Path) == "python";
}

std::vector<std::string> FileBackend::readers() const {
  if (Wasm)
    return {"list_wasm_module", "read_wasm_source"};
  if (Python)
    return {"list_python_code", "read_python_code"};
  return {};
}

namespace {
// One code object of a Python report as lines: its source when the engine
// reconstructed one, else its instructions with what their operands stand
// for, then its constants.
void renderPythonFunction(const Json &Function, std::vector<std::string> &Out) {
  const auto text = [](const Json &Value) {
    return Value.is_string() ? Value.get<std::string>()
           : Value.is_null() ? std::string()
                             : Value.dump();
  };
  const auto Name = Function.contains("qualified_name")
                        ? text(Function.at("qualified_name"))
                        : text(Function.value("name", Json()));
  std::string Header = "# " + Name + ", code object " +
                       text(Function.value("id", Json())) + ", line " +
                       text(Function.value("first_line", Json())) + ", " +
                       text(Function.value("status", Json()));
  Out.push_back(std::move(Header));
  if (const auto &Source = Function.value("source", Json());
      Source.is_string()) {
    const auto &Body = Source.get_ref<const std::string &>();
    for (std::size_t At = 0; At < Body.size();) {
      const auto End = Body.find('\n', At);
      Out.push_back(Body.substr(At, End == std::string::npos ? std::string::npos
                                                             : End - At));
      At = End == std::string::npos ? Body.size() : End + 1;
    }
  } else if (const auto &Instructions = Function.value("instructions", Json());
             Instructions.is_array()) {
    for (const auto &I : Instructions) {
      char Columns[48];
      std::snprintf(Columns, sizeof(Columns), "%6s %5s  ",
                    text(I.value("pc", Json())).c_str(),
                    I.contains("original_line")
                        ? text(I.at("original_line")).c_str()
                        : "");
      std::string Row = Columns + text(I.value("opcode", Json()));
      const auto Operand = I.value("operand", Json());
      const bool Argument = I.contains("argument");
      if (Argument || (Operand.is_number() && Operand != 0))
        Row += " " + text(Operand);
      if (Argument)
        Row += " (" + text(I.at("argument")) + ")";
      if (I.contains("target"))
        Row += " -> " + text(I.at("target"));
      Out.push_back(std::move(Row));
    }
    if (const auto &Constants = Function.value("constants", Json());
        Constants.is_array() && !Constants.empty()) {
      Out.push_back("constants:");
      for (std::size_t Index = 0; Index < Constants.size(); ++Index)
        Out.push_back("  [" + std::to_string(Index) + "] " +
                      (Constants[Index].is_null()
                           ? std::string("(not shown: constant text budget)")
                           : text(Constants[Index])));
    }
  }
  if (const auto &Diagnostics = Function.value("diagnostics", Json());
      Diagnostics.is_array())
    for (const auto &Diagnostic : Diagnostics)
      Out.push_back("! " + text(Diagnostic.value("message", Json())) +
                    (Diagnostic.contains("offset")
                         ? " at offset " + text(Diagnostic.at("offset"))
                         : std::string()));
}
} // namespace

const FileBackend::PythonCode &FileBackend::pythonCode() {
  if (PythonRead)
    return *PythonRead;
  const auto Report = worker::pythonRecovery(Path, Size, Time);
  PythonCode Read;
  Read.Status = Report.value("status", std::string());
  Read.Diagnostics = Report.value("diagnostics", Json::array());
  if (const auto &Functions = Report.value("functions", Json());
      Functions.is_array())
    for (const auto &Function : Functions) {
      PythonCode::Function Entry;
      Entry.Id = Function.value("id", Json()).dump();
      Entry.Name = Function.contains("qualified_name")
                       ? Function.value("qualified_name", std::string())
                       : Function.value("name", std::string());
      Entry.Status = Function.value("status", std::string());
      Entry.FirstLine = Function.value("first_line", Json());
      if (const auto &Rows = Function.value("instructions", Json());
          Rows.is_array())
        Entry.Instructions = Rows.size();
      if (!Read.Lines.empty())
        Read.Lines.emplace_back();
      Entry.Begin = Read.Lines.size();
      renderPythonFunction(Function, Read.Lines);
      Entry.End = Read.Lines.size();
      Read.Functions.push_back(std::move(Entry));
    }
  PythonRead = std::move(Read);
  return *PythonRead;
}

Json FileBackend::pythonCodePage(const Json &Payload) {
  namespace limits = ::neverd::limits::binary_tools;
  const auto &Code = pythonCode();
  const auto Function = Payload.value("function", std::string());
  std::size_t Begin = 0, End = Code.Lines.size();
  if (!Function.empty()) {
    const auto Found =
        std::find_if(Code.Functions.begin(), Code.Functions.end(),
                     [&](const PythonCode::Function &Entry) {
                       return Entry.Name == Function || Entry.Id == Function;
                     });
    if (Found == Code.Functions.end())
      throw transport::Error(
          "not_found", "This input has no code object named '" + Function +
                           "'; list_python_code lists them by name and "
                           "id.");
    Begin = Found->Begin;
    End = Found->End;
  }
  const std::size_t Total = End - Begin;
  const std::size_t Offset = Payload.value("offset", std::size_t(0));
  const std::size_t Limit = Payload.value(
      "limit", std::size_t(limits::kToolsCatalogReadPythonCodeLimitDefault));
  if (Offset > Total)
    throw transport::Error("invalid_request", "offset is past the code");
  const auto Last = std::min(Total, Offset + Limit);
  std::string Text;
  for (auto At = Offset; At < Last; ++At)
    Text += Code.Lines[Begin + At] + "\n";
  Json Page{{"offset", Offset},
            {"total_lines", Total},
            {"next_offset", Last < Total ? Json(Last) : Json(nullptr)},
            {"complete", Last == Total}};
  if (!Function.empty())
    Page["function"] = Function;
  // How the engine read the whole input, where its code starts.
  if (Offset == 0 && Function.empty()) {
    Page["status"] = Code.Status;
    Json Diagnostics = Json::array();
    for (const auto &Diagnostic : Code.Diagnostics) {
      if (Diagnostics.size() == limits::kToolsPythonDiagnosticsMaxItems)
        break;
      Diagnostics.push_back(Diagnostic);
    }
    if (!Diagnostics.empty())
      Page["diagnostics"] = std::move(Diagnostics);
  }
  Page["text"] = std::move(Text);
  return Page;
}

Json FileBackend::pythonListPage(const Json &Payload) {
  namespace limits = ::neverd::limits::binary_tools;
  const auto &Code = pythonCode();
  const auto Filter = Payload.value("filter", std::string());
  std::vector<const PythonCode::Function *> Rows;
  for (const auto &Entry : Code.Functions)
    if (Filter.empty() || Entry.Name.find(Filter) != std::string::npos)
      Rows.push_back(&Entry);
  const std::size_t Offset = Payload.value("offset", std::size_t(0));
  const std::size_t Limit = Payload.value(
      "limit", std::size_t(limits::kToolsCatalogListPythonCodeLimitDefault));
  const auto Last = std::min(Rows.size(), Offset + Limit);
  Json Page{{"status", Code.Status},
            {"total", Rows.size()},
            {"offset", Offset},
            {"next_offset", Last < Rows.size() ? Json(Last) : Json(nullptr)},
            {"complete", Last >= Rows.size()},
            {"items", Json::array()}};
  for (auto At = Offset; At < Last; ++At)
    Page["items"].push_back({{"id", Rows[At]->Id},
                             {"name", Rows[At]->Name},
                             {"first_line", Rows[At]->FirstLine},
                             {"status", Rows[At]->Status},
                             {"instructions", Rows[At]->Instructions}});
  return Page;
}

const Json &FileBackend::wasmContents() {
  if (!WasmContents)
    WasmContents = worker::wasmRecovery(Path, Size, Time, {{"source", false}});
  return *WasmContents;
}

const FileBackend::WasmSource &
FileBackend::wasmSource(const std::string &Function,
                        std::optional<uint32_t> Index, bool InferFields) {
  namespace limits = ::neverd::limits::binary_tools;
  auto Key = Index              ? "i" + std::to_string(*Index)
             : Function.empty() ? std::string()
                                : "n" + Function;
  if (InferFields)
    Key.insert(0, "fields:");
  if (const auto Found = WasmSources.find(Key); Found != WasmSources.end())
    return Found->second;
  Json Options = Json::object();
  if (InferFields)
    Options["infer_fields"] = true;
  if (Index) {
    Options["functions"] = Json::array({*Index});
  } else if (Function.empty()) {
    const auto &Functions = wasmContents().at("functions");
    if (Functions.size() > limits::kToolsWasmWholeSourceMaxFunctions)
      throw transport::Error(
          "budget_exceeded",
          "This module defines " + std::to_string(Functions.size()) +
              " functions, more than are read at once (" +
              std::to_string(limits::kToolsWasmWholeSourceMaxFunctions) +
              "). Name one with function; list_wasm_module lists them.");
  } else {
    const auto &Functions = wasmContents().at("functions");
    if (std::none_of(Functions.begin(), Functions.end(), [&](const Json &Item) {
          return Item.value("name", std::string()) == Function;
        }))
      throw transport::Error(
          "not_found", "This module defines no function named '" + Function +
                           "'; list_wasm_module lists its functions.");
    Options["functions"] = Json::array({Function});
  }
  auto Report = worker::wasmRecovery(Path, Size, Time, Options);
  WasmSource Read;
  const auto &Source = Report.at("source").get_ref<const std::string &>();
  for (std::size_t At = 0; At < Source.size();) {
    const auto End = Source.find('\n', At);
    Read.Lines.push_back(Source.substr(
        At, End == std::string::npos ? std::string::npos : End - At));
    At = End == std::string::npos ? Source.size() : End + 1;
  }
  Read.LeftOut = Json::array();
  for (const auto &Item : Report.at("functions"))
    if (Item.contains("refusal"))
      Read.LeftOut.push_back({{"name", Item.at("name")},
                              {"index", Item.at("index")},
                              {"refusal", Item.at("refusal")}});
  // The whole module's C stays; of single functions, the latest few.
  if (!Key.empty()) {
    WasmSourceOrder.push_back(Key);
    if (WasmSourceOrder.size() > limits::kToolsWasmCachedFunctionSources) {
      WasmSources.erase(WasmSourceOrder.front());
      WasmSourceOrder.erase(WasmSourceOrder.begin());
    }
  }
  return WasmSources.emplace(Key, std::move(Read)).first->second;
}

Json FileBackend::wasmSourcePage(const Json &Payload) {
  namespace limits = ::neverd::limits::binary_tools;
  const auto Function = Payload.value("function", std::string());
  std::optional<uint32_t> Index;
  if (Payload.contains("function_index")) {
    if (!Function.empty())
      throw transport::Error("invalid_request",
                             "choose function or function_index, not both");
    Index = Payload.at("function_index").get<uint32_t>();
  }
  const auto &Read =
      wasmSource(Function, Index, Payload.value("infer_fields", false));
  const auto &Lines = Read.Lines;
  const std::size_t Offset = Payload.value("offset", std::size_t(0));
  const std::size_t Limit = Payload.value(
      "limit", std::size_t(limits::kToolsCatalogReadWasmSourceLimitDefault));
  if (Offset > Lines.size())
    throw transport::Error("invalid_request", "offset is past the source");
  const auto End = std::min(Lines.size(), Offset + Limit);
  std::string Text;
  for (auto At = Offset; At < End; ++At)
    Text += Lines[At] + "\n";
  Json Page{{"offset", Offset},
            {"total_lines", Lines.size()},
            {"next_offset", End < Lines.size() ? Json(End) : Json(nullptr)},
            {"complete", End == Lines.size()}};
  if (Index)
    Page["function_index"] = *Index;
  else if (!Function.empty())
    Page["function"] = Function;
  // What the C leaves out, and why, where it starts.
  if (Offset == 0 && !Read.LeftOut.empty()) {
    Json LeftOut = Json::array();
    for (const auto &Item : Read.LeftOut) {
      if (LeftOut.size() == limits::kToolsWasmLeftOutMaxItems)
        break;
      LeftOut.push_back(Item);
    }
    Page["left_out"] = std::move(LeftOut);
    if (Read.LeftOut.size() > limits::kToolsWasmLeftOutMaxItems)
      Page["left_out_total"] = Read.LeftOut.size();
  }
  Page["text"] = std::move(Text);
  return Page;
}

Json FileBackend::wasmModulePage(const Json &Payload) {
  namespace limits = ::neverd::limits::binary_tools;
  const auto Part = Payload.value("part", std::string("functions"));
  const auto Filter = Payload.value("filter", std::string());
  const bool Data = Part == "data";
  if (!Data && Part != "functions") {
    if (!Filter.empty())
      throw transport::Error("invalid_request",
                             "filter applies only to functions");
    auto Query = Payload;
    Query.erase("expected_revision");
    if (!Query.contains("limit"))
      Query["limit"] = limits::kToolsCatalogListWasmModuleLimitDefault;
    return worker::wasmRecovery(Path, Size, Time,
                                {{"inspect", std::move(Query)}});
  }
  for (const auto *Field : {"function_index", "target_index", "max_depth",
                            "reuse_summaries", "slot", "table", "table_base"})
    if (Payload.contains(Field))
      throw transport::Error("invalid_request",
                             std::string(Field) + " does not apply to " + Part);
  const auto &Contents = wasmContents();
  const auto &Items = Contents.at(Data ? "data" : "functions");
  std::vector<Json> Rows;
  for (std::size_t Index = 0; Index < Items.size(); ++Index) {
    const auto &Item = Items[Index];
    if (Data) {
      Json Row{{"index", Index},
               {"size", Item.at("size")},
               {"file_offset", Item.at("file_offset")}};
      Row["address"] =
          Item.contains("address") ? Item.at("address")
          : Item.contains("global")
              ? Json("global " + Item.at("global").dump() +
                     (Item.contains("addend")
                          ? " + " + Item.at("addend").get<std::string>()
                          : ""))
              : Json(Item.value("active", true) ? "" : "passive");
      Rows.push_back(std::move(Row));
      continue;
    }
    const auto Name = Item.value("name", std::string());
    if (!Filter.empty() && Name.find(Filter) == std::string::npos)
      continue;
    Rows.push_back({{"index", Item.at("index")},
                    {"name", Name},
                    {"body_size", Item.at("body_size")},
                    {"code_offset", Item.at("code_offset")}});
  }
  const std::size_t Offset = Payload.value("offset", std::size_t(0));
  const std::size_t Limit = Payload.value(
      "limit", std::size_t(limits::kToolsCatalogListWasmModuleLimitDefault));
  const auto End = std::min(Rows.size(), Offset + Limit);
  Json Page{{"part", Part},
            {"total", Rows.size()},
            {"offset", Offset},
            {"next_offset", End < Rows.size() ? Json(End) : Json(nullptr)},
            {"complete", End >= Rows.size()},
            {"items", Json::array()}};
  for (auto At = Offset; At < End; ++At) {
    auto Row = std::move(Rows[At]);
    // A small segment's bytes come with it; a larger one's, read_file_bytes
    // reads at its file offset.
    if (Data && Row.at("size").get<std::size_t>() > 0 &&
        Row.at("size").get<std::size_t>() <= limits::kToolsWasmInlineDataBytes)
      Row["bytes"] =
          worker::readInputBytes(Path, Size, Time,
                                 {{"file_offset", Row.at("file_offset")},
                                  {"size", Row.at("size")}})
              .at("data");
    Page["items"].push_back(std::move(Row));
  }
  return Page;
}

FileBackend::~FileBackend() = default;

bool FileBackend::offers(const std::string &Operation) const {
  if (Operation == "metadata" || Operation == "file_bytes" ||
      Operation == "binary_overview")
    return true;
  if (Operation == WasmSourceOperation || Operation == WasmModuleOperation)
    return Wasm;
  if (Operation == PythonCodeOperation || Operation == PythonListOperation)
    return Python;
  const auto *Query = findAnalysisQuery(Operation);
  return Query && !Query->ReadsImage && Engine &&
         worker::Engine::offersAnalysis(*Query);
}

Json FileBackend::query(const std::string &Operation, const Json &Payload,
                        const std::optional<std::string> &ExpectedRevision) {
  Json Response{{"protocol_major", 1},
                {"type", "response"},
                {"operation", Operation},
                {"revision", FileRevision},
                {"project_id", "file-" + Hash}};
  try {
    if (ExpectedRevision && *ExpectedRevision != FileRevision)
      throw transport::Error(
          "stale_revision",
          "Project revision changed; refresh before retrying");
    if (Operation == "metadata") {
      Response["payload"] = {{"path", utf8(Path)},
                             {"file_size", std::to_string(Size)},
                             {"sha256", Hash},
                             {"load_error", Failure}};
      // The tools that read such a file, where an agent looks first.
      if (Wasm)
        Response["payload"]["format"] = "WebAssembly";
      else if (Python)
        Response["payload"]["format"] = "Python bytecode";
      if (const auto Readers = readers(); !Readers.empty())
        Response["payload"]["readers"] = Readers;
    } else if (Operation == WasmSourceOperation && Wasm)
      Response["payload"] = wasmSourcePage(Payload);
    else if (Operation == WasmModuleOperation && Wasm)
      Response["payload"] = wasmModulePage(Payload);
    else if (Operation == PythonCodeOperation && Python)
      Response["payload"] = pythonCodePage(Payload);
    else if (Operation == PythonListOperation && Python)
      Response["payload"] = pythonListPage(Payload);
    else if (Operation == "file_bytes")
      Response["payload"] = worker::readInputBytes(Path, Size, Time, Payload);
    else if (const auto *Query = findAnalysisQuery(Operation);
             Query && !Query->ReadsImage && Engine)
      // A constraint, an expression or an IR module the request carries:
      // the engine answers it without an image.
      Response["payload"] = Engine->execute(Operation, Payload);
    else
      throw transport::Error(
          "not_loaded",
          "The engine could not load this file (" + Failure +
              "), so it has no image to read. " +
              (Wasm     ? "It is a WebAssembly module: list_wasm_module "
                          "lists its functions and data, read_wasm_source "
                          "reads the C NeverD recovers from them, and "
               : Python ? "It is Python bytecode: list_python_code lists its "
                          "code objects, read_python_code reads their source "
                          "or instructions, and "
                        : "") +
              "read_file_bytes reads its bytes by file offset.");
    Response["status"] = "ok";
  } catch (const transport::Error &Refused) {
    Response["status"] = "error";
    Response["payload"] = Refused.detail;
    Response["error"] = {{"code", Refused.code}, {"message", Refused.what()}};
  } catch (const std::exception &Refused) {
    Response["status"] = "error";
    Response["payload"] = Json::object();
    Response["error"] = {{"code", "read_failed"}, {"message", Refused.what()}};
  }
  return Response;
}

std::unique_ptr<Backend> openInput(worker::Engine &Session,
                                   const std::string &Input) {
  return openWith(
      [&] {
        (void)Session.execute(
            "open", {{"path", Input}, {"read_only", true}, {"warm", true}});
      },
      [&] { return std::make_unique<EngineBackend>(Session); },
      [&](const std::string &Refusal) {
        return std::make_unique<FileBackend>(Session, pathOf(Input), Refusal);
      });
}

std::unique_ptr<Backend> openInput(const fs::path &Input) {
  std::error_code Error;
  if (!fs::is_regular_file(Input, Error))
    throw std::runtime_error("--file must name an existing local input file");
  // The worker records canonical paths, as the workbench opens them.
  auto Path = fs::canonical(Input, Error);
  if (Error)
    Path = fs::absolute(Input);
  const auto Budget = fileCache();
  auto Owned = std::make_unique<worker::Engine>(
      worker::Engine::CacheLimits{.analysisBytes = Budget.AnalysisBytes,
                                  .namedViewBytes = Budget.ViewBytes,
                                  .archiveEvictedViews = false,
                                  .reuseEntryScans = true});
  try {
    // File clients can finish after listing tools. Discover and prepare
    // functions on the first read that needs them, not across the image.
    return openWith(
        [&] {
          (void)Owned->executeResponse(
              "open",
              {{"path", utf8(Path)}, {"read_only", true}, {"analysis", false}});
        },
        [&] { return std::make_unique<EngineBackend>(std::move(Owned)); },
        [&](const std::string &Refusal) {
          return std::make_unique<FileBackend>(std::move(Owned), Path, Refusal);
        });
  } catch (const std::exception &Failure) {
    throw std::runtime_error(std::string("Could not open input: ") +
                             Failure.what());
  }
}

} // namespace neverd::binary_tools

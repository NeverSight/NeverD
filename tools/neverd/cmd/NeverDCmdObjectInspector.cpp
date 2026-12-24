//===- NeverDCmdObjectInspector.cpp - Artifact inspection and editing ----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// \file
// Text and JSON presentation of the shared Object Inspector SDK.
//
//===----------------------------------------------------------------------===//

#include "../NeverDCLI.h"

#include "neverd/object/Limits.h"
#include "neverd/sdk/NeverDCAPIObjectInspector.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

#include <csignal>
#include <memory>

using namespace llvm;

namespace neverd::cli {
namespace {

cl::opt<bool> HeaderRows("headers", cl::desc("Show the file headers"),
                         cl::sub(ObjdumpCmd));
cl::opt<bool> SectionRows("sections", cl::desc("Show the section table"),
                          cl::sub(ObjdumpCmd));
cl::opt<bool> SymbolRows("symbols", cl::desc("Show the symbol tables"),
                         cl::sub(ObjdumpCmd));
cl::opt<bool> RelocationRows("relocations", cl::desc("Show relocation records"),
                             cl::sub(ObjdumpCmd));
cl::opt<bool> SegmentRows("segments",
                          cl::desc("Show segments or program headers"),
                          cl::sub(ObjdumpCmd));
cl::list<std::string> Tables("table",
                             cl::desc("Select a named structure table"),
                             cl::sub(ObjdumpCmd));
cl::opt<std::string> Section("section",
                             cl::desc("Select a section by id or name"),
                             cl::sub(ObjdumpCmd));
cl::opt<std::string> Segment("segment",
                             cl::desc("Select a segment by id or name"),
                             cl::sub(ObjdumpCmd));
cl::opt<std::string> Slice("slice",
                           cl::desc("Select a universal Mach-O slice by index"),
                           cl::sub(ObjdumpCmd), cl::sub(ObjeditCmd));
cl::opt<std::string> Family("input-kind", cl::desc("Select an input kind"),
                            cl::sub(ObjdumpCmd), cl::sub(ObjeditCmd));
cl::opt<std::string> Profile("profile", cl::desc("Select a reader profile"),
                             cl::sub(ObjdumpCmd), cl::sub(ObjeditCmd));
cl::opt<std::string> RawArch("raw-arch",
                             cl::desc("Explicit raw image architecture"),
                             cl::sub(ObjdumpCmd));
cl::opt<std::string> RawMapping("raw-map",
                                cl::desc("Raw image BASE:OFFSET:SIZE"),
                                cl::sub(ObjdumpCmd));
cl::opt<std::string> Member("member", cl::desc("Select a member or package"),
                            cl::sub(ObjdumpCmd));
cl::opt<std::string>
    Initializer("initializer",
                cl::desc("Select a native Tauri initializer virtual address"),
                cl::sub(ObjdumpCmd));
cl::opt<std::string> Contract("contract",
                              cl::desc("Select an EVM compiler contract"),
                              cl::sub(ObjdumpCmd), cl::sub(ObjeditCmd));
cl::opt<std::string> Hardfork("hardfork", cl::desc("Select the EVM hardfork"),
                              cl::sub(ObjdumpCmd), cl::sub(ObjeditCmd));
cl::opt<std::string> Search("filter",
                            cl::desc("Filter by field id, name or value"),
                            cl::sub(ObjdumpCmd));
cl::opt<std::string> Range("range", cl::desc("Filter by KIND:START:SIZE"),
                           cl::sub(ObjdumpCmd));
cl::opt<std::string> Bytes("bytes",
                           cl::desc("Read START:SIZE physical file bytes"),
                           cl::sub(ObjdumpCmd));
cl::opt<std::string> Sort("sort", cl::desc("Sort a table by name, value or id"),
                          cl::sub(ObjdumpCmd));
cl::opt<bool> Descending("descending", cl::desc("Reverse the selected sort"),
                         cl::sub(ObjdumpCmd));
UnsignedNumericOption Offset("offset", cl::desc("First matching row"),
                             cl::sub(ObjdumpCmd));
UnsignedNumericOption Limit("limit",
                            cl::desc("Number of rows per table (1-256)"),
                            cl::init(100), cl::sub(ObjdumpCmd));
cl::opt<bool> Extract("extract",
                      cl::desc("Extract the selected member to a new file"),
                      cl::sub(ObjdumpCmd));
cl::opt<bool> Capabilities("capabilities",
                           cl::desc("List all artifact profiles"),
                           cl::sub(ObjdumpCmd));
cl::opt<std::string> PlanFile("plan", cl::desc("Edit plan JSON file"),
                              cl::sub(ObjeditCmd));
cl::opt<bool> NewPlan("new-plan", cl::desc("Create an empty input-bound plan"),
                      cl::sub(ObjeditCmd));
cl::opt<bool> ApplyPlan("apply",
                        cl::desc("Validate the plan and save a new file"),
                        cl::sub(ObjeditCmd));

volatile std::sig_atomic_t Interrupted = 0;
void interrupt(int) { Interrupted = 1; }

Expected<json::Object> inspect(const json::Object &Request) {
  const auto Settings =
      formatv("{0}", json::Value(json::Object(Request))).str();
  std::unique_ptr<const char, decltype(&neverd_free_string)> Raw(
      neverd_object_inspector_json_v1(
          InputFile.c_str(), Settings.c_str(),
          [](void *) -> int { return Interrupted != 0; }, nullptr),
      neverd_free_string);
  if (!Raw)
    return createStringError(inconvertibleErrorCode(),
                             "Object inspector returned no report");
  auto Result = json::parse(Raw.get());
  if (!Result)
    return Result.takeError();
  if (auto *Object = Result->getAsObject())
    return std::move(*Object);
  return createStringError(inconvertibleErrorCode(),
                           "Invalid object inspector report");
}

bool succeeded(const json::Object &Report) {
  return Report.getString("status") == "ok";
}

void printJSON(json::Object Report) {
  outs() << formatv("{0:2}\n", json::Value(std::move(Report)));
}

void printTable(const json::Object &Page) {
  const auto *Rows = Page.getArray("rows");
  if (!Rows)
    return;
  if (const auto Table = Page.getString("table"); Table && !Table->empty())
    outs() << *Table << " (" << Page.getInteger("total").value_or(0) << ")\n";
  for (const auto &Value : *Rows) {
    const auto *Row = Value.getAsObject();
    outs() << "  " << Row->getString("name").value_or("") << "\t"
           << Row->getString("value").value_or("") << "\t"
           << Row->getString("id").value_or("");
    for (const auto Key : {"encoding", "target"}) {
      if (auto *Spans = Row->getArray(Key)) {
        for (const auto &Loc : *Spans) {
          const auto *Span = Loc.getAsObject();
          outs() << "  " << Key << " " << Span->getString("kind").value_or("")
                 << " " << Span->getString("start").value_or("") << "+"
                 << Span->getString("size").value_or("");
          if (const auto Source = Span->getString("source");
              Source && !Source->empty())
            outs() << " [" << *Source << "]";
        }
      }
    }
    if (const auto State = Row->getString("status"); State && *State != "ok")
      outs() << "  (" << *State << ")";
    outs() << '\n';
  }
  if (const auto *Diagnostics = Page.getArray("diagnostics"))
    for (const auto &Item : *Diagnostics)
      if (const auto *Diagnostic = Item.getAsObject())
        outs() << "  " << Diagnostic->getString("code").value_or("") << ": "
               << Diagnostic->getString("message").value_or("") << '\n';
}

int emitReport(Expected<json::Object> Result, bool AsJSON) {
  if (!Result) {
    logAllUnhandledErrors(Result.takeError(), errs());
    return 1;
  }
  const bool OK = succeeded(*Result);
  if (AsJSON) {
    printJSON(std::move(*Result));
  } else if (const auto *Diagnostic = Result->getObject("diagnostic")) {
    errs() << Diagnostic->getString("code").value_or("error") << ": "
           << Diagnostic->getString("message").value_or("") << '\n';
  } else if (const auto Hex = Result->getString("bytes")) {
    outs() << *Hex << '\n';
  } else if (const auto *Summary = Result->getObject("summary")) {
    outs() << Summary->getString("format").value_or("") << " "
           << Summary->getString("profile").value_or("") << " "
           << Summary->getString("architecture").value_or("") << " ("
           << Summary->getString("file_size").value_or("") << " bytes)\n";
    if (auto *Pages = Result->getArray("pages")) {
      for (const auto &Page : *Pages)
        printTable(*Page.getAsObject());
    } else {
      printTable(*Result);
      if (Result->getString("table").value_or("").empty())
        if (auto *Choices = Result->getArray("tables"))
          for (const auto &Value : *Choices) {
            const auto *Table = Value.getAsObject();
            outs() << "  " << Table->getString("id").value_or("") << "\t"
                   << Table->getString("name").value_or("") << '\n';
          }
    }
  } else {
    printJSON(std::move(*Result));
  }
  return OK ? 0 : 2;
}

bool configureInput(json::Object &Request) {
  if (!Slice.empty()) {
    auto Selection = parseUnsignedDecimalOrHex(Slice);
    if (!Selection || *Selection > INT64_MAX) {
      errs() << "Invalid Mach-O slice index\n";
      return false;
    }
    Request["slice"] = *Selection;
  }
  if (!Family.empty())
    Request["input_kind"] = Family.getValue();
  if (!Profile.empty())
    Request["profile"] = Profile.getValue();
  if (!Initializer.empty())
    Request["initializer"] = Initializer.getValue();
  if (!Contract.empty())
    Request["contract"] = Contract.getValue();
  if (!Hardfork.empty())
    Request["hardfork"] = Hardfork.getValue();
  if (!Member.empty()) {
    if (auto Index = parseUnsignedDecimalOrHex(Member);
        Index && *Index <= INT64_MAX)
      Request["member"] = *Index;
    else
      Request["member"] = Member.getValue();
  }
  if (!RawArch.empty() || !RawMapping.empty()) {
    if (RawArch.empty() || RawMapping.empty() ||
        (!Family.empty() && Family != "raw")) {
      errs() << "Use --raw-arch and --raw-map together for raw input\n";
      return false;
    }
    const auto [Base, Rest] = StringRef(RawMapping.getValue()).split(':');
    const auto [File, Size] = Rest.split(':');
    Request["input_kind"] = "raw";
    Request["mapping"] = json::Object{{"architecture", RawArch.getValue()},
                                      {"base", Base},
                                      {"file_offset", File},
                                      {"size", Size}};
  }
  return true;
}

} // namespace

int runObjdump() {
  auto Previous = std::signal(SIGINT, interrupt);
  auto Restore = scope_exit([&] { std::signal(SIGINT, Previous); });
  json::Object Request;
  if (!configureInput(Request))
    return 1;
  if (Capabilities) {
    Request["action"] = "capabilities";
    return emitReport(inspect(Request), /*AsJSON=*/true);
  }
  if (InputFile.empty()) {
    errs() << "An input file is required for inspection\n";
    return 1;
  }
  if (Extract) {
    if (Member.empty() || OutputFile.empty()) {
      errs() << "Extraction requires --member and a new destination with -o\n";
      return 1;
    }
    Request["action"] = "extract";
    Request["output"] = OutputFile.getValue();
    // The table that lists what to extract, where it is not the input's
    // own members (the media table).
    if (!Tables.empty())
      Request["table"] = Tables.front();
    return emitReport(inspect(Request), /*AsJSON=*/true);
  }
  if (!OutputFile.empty()) {
    errs() << "Specify --extract to use -o\n";
    return 1;
  }
  if (!Bytes.empty()) {
    const auto [Start, Size] = StringRef(Bytes).split(':');
    Request["action"] = "bytes";
    Request["range"] =
        json::Object{{"kind", "file"}, {"start", Start}, {"size", Size}};
    return emitReport(inspect(Request), JsonOutput);
  }
  if (!Range.empty()) {
    const auto [Kind, Bounds] = StringRef(Range).split(':');
    const auto [Start, Size] = Bounds.split(':');
    Request["range"] =
        json::Object{{"kind", Kind}, {"start", Start}, {"size", Size}};
  }
  if (!Section.empty())
    Request["section"] = Section.getValue();
  if (!Segment.empty())
    Request["segment"] = Segment.getValue();
  Request["search"] = Search.getValue();
  Request["offset"] = Offset.getValue();
  Request["limit"] = Limit.getValue();
  if (!Sort.empty())
    Request["sort"] = Sort.getValue();
  Request["descending"] = Descending.getValue();
  std::vector<std::string> Selected;
  for (const auto [Enabled, Name] :
       {std::pair{HeaderRows.getValue(), "headers"},
        std::pair{SectionRows.getValue(), "sections"},
        std::pair{SegmentRows.getValue(), "segments"},
        std::pair{SymbolRows.getValue(), "symbols"},
        std::pair{RelocationRows.getValue(), "relocations"}})
    if (Enabled)
      Selected.emplace_back(Name);
  for (const auto &Table : Tables)
    if (!llvm::is_contained(Selected, Table))
      Selected.push_back(Table);
  if (Selected.empty() && (!Section.empty() || !Segment.empty()))
    Selected.push_back(!Section.empty() ? "sections" : "segments");
  if (Selected.size() <= 1) {
    if (!Selected.empty())
      Request["table"] = Selected.front();
    return emitReport(inspect(Request), JsonOutput);
  }
  json::Array Pages;
  json::Object Combined;
  for (const auto &Table : Selected) {
    Request["table"] = Table;
    auto Page = inspect(Request);
    if (!Page || !succeeded(*Page))
      return emitReport(std::move(Page), JsonOutput);
    if (Combined.empty()) {
      Combined = json::Object{{"schema_version", 1},
                              {"status", "ok"},
                              {"summary", *Page->get("summary")},
                              {"tables", *Page->get("tables")}};
    }
    Page->erase("summary");
    Page->erase("tables");
    Pages.push_back(std::move(*Page));
  }
  Combined["pages"] = std::move(Pages);
  return emitReport(std::move(Combined), JsonOutput);
}

int runObjedit() {
  auto Previous = std::signal(SIGINT, interrupt);
  auto Restore = scope_exit([&] { std::signal(SIGINT, Previous); });
  json::Object Request;
  if (!configureInput(Request))
    return 1;
  if (NewPlan) {
    if (!PlanFile.empty() || ApplyPlan || !OutputFile.empty()) {
      errs() << "--new-plan writes JSON to stdout and takes no plan or "
                "destination\n";
      return 1;
    }
    Request["action"] = "prepare";
  } else {
    if (PlanFile.empty() || ApplyPlan != !OutputFile.empty()) {
      errs() << "Supply --plan and use -o only with --apply\n";
      return 1;
    }
    auto Plan = MemoryBuffer::getFile(PlanFile, /*IsText=*/false,
                                      /*RequiresNullTerminator=*/false);
    if (!Plan) {
      errs() << "Cannot read plan: " << Plan.getError().message() << '\n';
      return 1;
    }
    if ((*Plan)->getBufferSize() > neverd::object::limits::kMaxRequestBytes) {
      errs() << "Object plan exceeds byte budget\n";
      return 1;
    }
    auto Parsed = json::parse((*Plan)->getBuffer());
    if (!Parsed) {
      logAllUnhandledErrors(Parsed.takeError(), errs());
      return 1;
    }
    Request["action"] = ApplyPlan ? "apply" : "preview";
    const auto *Envelope = Parsed->getAsObject();
    if (Envelope && Envelope->getString("status") == "ok" &&
        Envelope->getInteger("schema_version") == 1 && !Envelope->get("mode")) {
      if (const auto *Prepared = Envelope->getObject("plan"))
        Parsed = json::Value(json::Object(*Prepared));
    }
    Request["plan"] = std::move(*Parsed);
    if (ApplyPlan)
      Request["output"] = OutputFile.getValue();
  }
  return emitReport(inspect(Request), /*AsJSON=*/true);
}

} // namespace neverd::cli

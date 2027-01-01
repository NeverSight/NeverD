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
#include "../NeverDObjectOutput.h"

#include "neverd/object/Limits.h"
#include "neverd/sdk/NeverDCAPIObjectInspector.h"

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

#define NEVERD_OBJECT_TABLE(Option, ID, Help)                                  \
  cl::opt<bool> Option(ID, cl::desc(Help), cl::sub(ObjdumpCmd));
#include "../NeverDObjectTables.def"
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
                            cl::init(object::limits::kPageSize),
                            cl::sub(ObjdumpCmd));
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

Expected<json::Object> inspect(const json::Object &Request) {
  const auto Settings =
      formatv("{0}", json::Value(json::Object(Request))).str();
  std::unique_ptr<const char, decltype(&neverd_free_string)> Raw(
      neverd_object_inspector_json_v1(
          InputFile.c_str(), Settings.c_str(),
          [](void *) -> int { return objectInspectionInterrupted(); }, nullptr),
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
  auto Previous = std::signal(SIGINT, interruptObjectInspection);
  auto Restore = scope_exit([&] { std::signal(SIGINT, Previous); });
  json::Object Request;
  if (!configureInput(Request))
    return 1;
  if (Capabilities) {
    Request["action"] = "capabilities";
    return emitObjectReport(inspect(Request), /*AsJSON=*/true);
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
    return emitObjectReport(inspect(Request), /*AsJSON=*/true);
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
    return emitObjectReport(inspect(Request), JsonOutput);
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
  ObjectTableSelection Selected;
#define NEVERD_OBJECT_TABLE(Option, ID, Help)                                  \
  Selected.Option = Option.getValue();
#include "../NeverDObjectTables.def"
  Selected.Named.assign(Tables.begin(), Tables.end());
  Selected.apply(Request);
  return emitObjectReport(inspect(Request), JsonOutput,
                          Request.get("tables") != nullptr);
}

int runObjedit() {
  auto Previous = std::signal(SIGINT, interruptObjectInspection);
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
  return emitObjectReport(inspect(Request), /*AsJSON=*/true);
}

} // namespace neverd::cli

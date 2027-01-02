//===- NeverDObjectOutput.cpp - Object table selection and output ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "NeverDObjectOutput.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/raw_ostream.h"

#include <csignal>
#include <utility>

using namespace llvm;

namespace neverd::cli {

void ObjectTableSelection::apply(json::Object &Request) const {
  std::vector<std::string> Selected;
#define NEVERD_OBJECT_TABLE(Option, ID, Help)                                  \
  if (Option)                                                                  \
    Selected.emplace_back(ID);
#include "NeverDObjectTables.def"
  for (const auto &Table : Named)
    if (!llvm::is_contained(Selected, Table))
      Selected.push_back(Table);
  if (Selected.empty() && (Request.get("section") || Request.get("segment")))
    Selected.push_back(Request.get("section") ? "sections" : "segments");
  if (Selected.size() == 1)
    Request["table"] = std::move(Selected.front());
  else if (!Selected.empty()) {
    json::Array Names;
    for (auto &Table : Selected)
      Names.push_back(std::move(Table));
    Request["tables"] = std::move(Names);
  }
}

namespace {
volatile std::sig_atomic_t Interrupted = 0;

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

} // namespace

void interruptObjectInspection(int) { Interrupted = 1; }
bool objectInspectionInterrupted() { return Interrupted != 0; }

int emitObjectReport(Expected<json::Object> Result, bool AsJSON,
                     bool Multiple) {
  if (!Result) {
    logAllUnhandledErrors(Result.takeError(), errs());
    return 1;
  }
  const bool OK = Result->getString("status") == "ok";
  if (OK && Multiple && !Result->getArray("pages")) {
    errs() << "Object inspector returned no table pages\n";
    return 1;
  }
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
    if (const auto *EngineId = Summary->getObject("engine_build_identity")) {
      const auto State = EngineId->getString("state").value_or("unknown");
      if (State != "unknown") {
        outs() << "Engine build identity: Unreal Engine";
        if (const auto Ver = EngineId->getString("version"); Ver && !Ver->empty())
          outs() << " " << *Ver;
        if (const auto CL = EngineId->getInteger("changelist"))
          outs() << " CL " << *CL;
        if (const auto Branch = EngineId->getString("branch");
            Branch && !Branch->empty())
          outs() << " [" << *Branch << "]";
        outs() << " (" << State << ")\n";
      }
    }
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

} // namespace neverd::cli

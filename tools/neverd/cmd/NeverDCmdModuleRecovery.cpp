//===- NeverDCmdModuleRecovery.cpp - Wasm and CIL recovery ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Present module recovery reports as JSON or as C with omission notes.
//===----------------------------------------------------------------------===//

#include "../NeverDCLI.h"

#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"

#include <memory>

using namespace llvm;

namespace neverd::cli {
namespace {
Expected<std::string> options(bool Wasm) {
  json::Object Request;
  if (WasmInferFields && (WasmInspect.getNumOccurrences() || WasmInventory))
    return createStringError(inconvertibleErrorCode(),
                             "--infer-fields requires source recovery");
  if (WasmInspect.getNumOccurrences()) {
    if (WasmInventory || !WasmFunctions.empty())
      return createStringError(
          inconvertibleErrorCode(),
          "--inspect cannot be combined with --inventory or --function");
    auto Query = json::parse(WasmInspect.getValue());
    if (!Query)
      return Query.takeError();
    if (!Query->getAsObject())
      return createStringError(inconvertibleErrorCode(),
                               "--inspect expects a JSON object");
    Request["inspect"] = std::move(*Query);
  } else if (Wasm) {
    Request["source"] = !WasmInventory;
    if (WasmInferFields)
      Request["infer_fields"] = true;
    json::Array Selected;
    for (StringRef Name : WasmFunctions) {
      uint32_t Index;
      if (Name.getAsInteger(10, Index))
        Selected.push_back(Name);
      else
        Selected.push_back(Index);
    }
    Request["functions"] = std::move(Selected);
  } else {
    json::Array Dirs;
    for (const auto &Path : CILReferences)
      Dirs.push_back(Path);
    Request["references"] = std::move(Dirs);
  }
  std::string Text;
  raw_string_ostream(Text) << json::Value(std::move(Request));
  return Text;
}

// Names and diagnostics can contain a comment terminator.
std::string commented(StringRef Text) {
  std::string Result = Text.str();
  for (size_t At = Result.find("*/"); At != std::string::npos;
       At = Result.find("*/", At))
    Result.replace(At, 2, "* /");
  return Result;
}

void writeSource(raw_ostream &Out, const json::Object &Report, bool Wasm) {
  bool Omitted = false;
  for (const auto &Item : *Report.getArray(Wasm ? "functions" : "methods")) {
    const auto &F = *Item.getAsObject();
    const auto Reason = F.getString("refusal");
    if (!Reason)
      continue;
    Omitted = true;
    Out << "/* neverd.not-decompiled: " << commented(*F.getString("name"))
        << " (";
    if (Wasm)
      Out << "function " << *F.getInteger("index") << ", code at file offset 0x"
          << F.getString("code_offset")->drop_front(2).upper();
    else
      Out << commented(*F.getString("full_name")) << ", token "
          << *F.getString("token");
    Out << "): " << commented(*Reason) << " */\n";
  }
  if (Omitted)
    Out << '\n';
  Out << *Report.getString("source");
}
} // namespace

int runModuleRecovery() {
  if (WasmInventory && !WasmFunctions.empty()) {
    WithColor::error() << "--inventory cannot be combined with --function\n";
    return 1;
  }
  const bool Wasm = static_cast<bool>(WasmCmd);
  auto Options = options(Wasm);
  if (!Options) {
    WithColor::error() << toString(Options.takeError()) << '\n';
    return 1;
  }
  using Owned = std::unique_ptr<const char, decltype(&neverd_free_string)>;
  Owned Raw(
      Wasm ? neverd_wasm_recover_json_v1(InputFile.c_str(), Options->c_str(),
                                         nullptr, nullptr)
           : neverd_cil_recover_json_v1(InputFile.c_str(), Options->c_str()),
      neverd_free_string);
  if (!Raw) {
    WithColor::error() << "could not build module recovery report\n";
    return 1;
  }
  auto Parsed = json::parse(Raw.get());
  if (!Parsed) {
    WithColor::error() << toString(Parsed.takeError()) << '\n';
    return 1;
  }
  const auto &Report = *Parsed->getAsObject();
  if (Report.getBoolean("ok") != true) {
    WithColor::error() << InputFile << ": " << *Report.getString("error")
                       << '\n';
    return 1;
  }
  const bool Written = writeCommandOutput(OutputFile, [&](raw_ostream &Out) {
    if (JsonOutput || WasmInventory || WasmInspect.getNumOccurrences())
      Out << Raw.get() << '\n';
    else
      writeSource(Out, Report, Wasm);
    return true;
  });
  return Written ? 0 : 1;
}

} // namespace neverd::cli

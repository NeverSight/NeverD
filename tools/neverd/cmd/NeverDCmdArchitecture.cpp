//===- NeverDCmdArchitecture.cpp - External architectures ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Query the bundled or explicitly selected processor plugin before native
/// image loading.
///
//===----------------------------------------------------------------------===//

#include "../../common/BundledProcessor.h"
#include "../NeverDCLI.h"

#include "neverd/pipeline/Limits.h"

#include "llvm/Support/FileSystem.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"

#include <memory>

namespace neverd::cli {
using namespace llvm;

int runArchitecture() {
  auto fail = [](StringRef Message) {
    WithColor::error() << Message << '\n';
    return 1;
  };
  const auto Plugin = ArchitecturePlugin.getNumOccurrences()
                          ? ArchitecturePlugin.getValue()
                          : tools::bundledZenella();
  if (Plugin.empty() && !ArchitecturePlugin.getNumOccurrences())
    return fail("Bundled Zenella is unavailable; use --plugin with a trusted "
                "processor (.py)");
  if (!sys::path::extension(Plugin).equals_insensitive(".py"))
    return fail("--plugin must name one trusted Python processor (.py)");
  if (ArchitectureList &&
      (!ArchitectureFile.empty() || ArchitectureView.getNumOccurrences() ||
       ArchitectureOffset.getNumOccurrences() ||
       ArchitectureEntry.getNumOccurrences() ||
       ArchitectureName.getNumOccurrences() || ArchitectureOptimize))
    return fail("--list does not accept input, selection or view options");
  if (ArchitectureView == "list")
    return fail("use --list without an input file to list architectures");
  if (!ArchitectureList && ArchitectureFile.empty())
    return fail("arch requires an input file or --list");

  json::Object Request{
      {"schemaVersion", 1},
      {"view", ArchitectureList ? "list" : ArchitectureView.getValue()}};
  if (ArchitectureName.getNumOccurrences())
    Request["architecture"] = ArchitectureName.getValue();
  if (ArchitectureOffset.getNumOccurrences())
    Request["offset"] = ArchitectureOffset.getValue();
  if (ArchitectureEntry.getNumOccurrences())
    Request["entry"] = ArchitectureEntry.getValue();
  if (ArchitectureOptimize)
    Request["optimize"] = true;
  std::string Settings;
  raw_string_ostream(Settings) << json::Value(std::move(Request));
  std::unique_ptr<MemoryBuffer> Input;
  if (!ArchitectureList) {
    sys::fs::file_status Status;
    if (auto EC = sys::fs::status(ArchitectureFile.getValue(), Status))
      return fail(EC.message());
    if (!sys::fs::is_regular_file(Status))
      return fail("arch requires a regular file");
    if (Status.getSize() > BytecodeRecoveryInputLimit)
      return fail("input exceeds the architecture recovery limit");
    auto Buffer =
        MemoryBuffer::getFile(ArchitectureFile.getValue(), /*IsText=*/false,
                              /*RequiresNullTerminator=*/false);
    if (!Buffer)
      return fail(Buffer.getError().message());
    Input = std::move(*Buffer);
  }
  // Do not discover or execute any sibling or user-directory plugins.
  auto Session = neverd_session_create();
  SessionGuard Guard(Session);
  if (!neverd_plugins_load_file(Session, Plugin.c_str()))
    return fail(takeLastError(Session));
  neverd_plugins_init(Session);
  if (auto Error = takeLastError(Session); !Error.empty())
    return fail(Error);
  const auto *Data =
      Input ? reinterpret_cast<const unsigned char *>(Input->getBufferStart())
            : nullptr;
  std::unique_ptr<const char, decltype(&neverd_free_string)> Reply(
      neverd_plugins_architecture_json_v1(Session, nullptr, Data,
                                          Input ? Input->getBufferSize() : 0,
                                          Settings.data(), Settings.size()),
      neverd_free_string);
  if (!Reply)
    return fail(takeLastError(Session));
  neverd_plugins_term(Session);
  if (auto Error = takeLastError(Session); !Error.empty())
    return fail(Error);

  auto Parsed = json::parse(Reply.get());
  if (!Parsed)
    return fail(toString(Parsed.takeError()));
  const auto *Report = Parsed->getAsObject();
  if (!Report || Report->getInteger("schemaVersion") != 1)
    return fail("invalid architecture plugin response");
  if (!Report->getBoolean("ok").value_or(false)) {
    if (JsonOutput)
      outs() << Reply.get() << '\n';
    return fail(
        Report->getString("error").value_or("architecture query failed"));
  }
  auto Body = Report->getString("text");
  if (!Body)
    return fail("missing architecture report text");
  const StringRef Text = JsonOutput ? StringRef(Reply.get()) : *Body;
  auto write = [&](raw_ostream &OS) {
    OS << Text;
    if (!Text.ends_with("\n"))
      OS << '\n';
  };
  if (OutputFile.empty() || OutputFile == "-") {
    write(outs());
    return 0;
  }
  std::error_code EC;
  raw_fd_ostream File(OutputFile.getValue(), EC, sys::fs::CD_CreateNew);
  if (EC)
    return fail(EC.message());
  write(File);
  File.close();
  if (File.has_error()) {
    EC = File.error();
    File.clear_error();
    sys::fs::remove(OutputFile.getValue());
    return fail(EC.message());
  }
  return 0;
}
} // namespace neverd::cli

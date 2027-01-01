//===- PlainObject.cpp - Plain native table queries --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "PlainObject.h"

#include "../../../lib/sdk/capi/ArtifactFamily.h"
#include "../NeverDObjectOutput.h"
#include "../NeverDRunText.h"

#include "neverd/object/Limits.h"
#include "neverd/object/ObjectInspector.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/InitLLVM.h"

#include <csignal>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <utility>

using namespace llvm;

namespace neverd::cli {
namespace {

struct PlainQuery {
  const char *Input = nullptr;
  ObjectTableSelection Tables;
  bool JSON = false;
};

/// Recognize just the unambiguous switches. The whole CLI handles
/// response files, option values, mappings, filters and diagnostics.
std::optional<PlainQuery> plainQuery(int Argc, char *const Argv[]) {
  PlainQuery Q;
  for (int I = 2; I < Argc; ++I) {
    StringRef Arg(Argv[I]);
    if (Arg == "--json") {
      if (std::exchange(Q.JSON, true))
        return std::nullopt;
      continue;
    }
#define NEVERD_OBJECT_TABLE(Option, ID, Help)                                  \
  if (Arg == "--" ID) {                                                        \
    if (std::exchange(Q.Tables.Option, true))                                  \
      return std::nullopt;                                                     \
    continue;                                                                  \
  }
#include "../NeverDObjectTables.def"
    if (Arg.consume_front("--table=")) {
      if (Arg.empty() || Arg.size() > object::limits::kMaxFieldBytes ||
          Q.Tables.Named.size() >= object::limits::kMaxTablePages ||
          !llvm::all_of(Arg, [](char C) { return isAlnum(C) || C == '_'; }))
        return std::nullopt;
      Q.Tables.Named.push_back(Arg.str());
      continue;
    }
    if (Q.Input || Arg.empty() || Arg.front() == '-' || Arg.front() == '@')
      return std::nullopt;
    Q.Input = Argv[I];
  }
  if (!Q.Input)
    return std::nullopt;
  return Q;
}

} // namespace

bool isObjectDump(int Argc, char *const Argv[]) {
  return Argc > 1 && StringRef(Argv[1]) == "objdump";
}

std::optional<int> runPlainObject(int Argc, char *Argv[]) {
  if (std::getenv("NEVERD_NATIVE_PHASES") || !std::getenv("HOME"))
    return std::nullopt;
  auto Q = plainQuery(Argc, Argv);
  if (!Q)
    return std::nullopt;
  try {
    const std::filesystem::path Path(Q->Input);
    json::Object Request;
    if (sdk::artifact::family(Path, Request))
      return std::nullopt;
    InitLLVM X(Argc, Argv, /*InstallPipeSignalExitHandler=*/true,
               /*NeedsPOSIXUtilitySignalHandling=*/true);
    installOutOfMemoryReport();
    auto Previous = std::signal(SIGINT, interruptObjectInspection);
    auto Restore = scope_exit([&] { std::signal(SIGINT, Previous); });
    Q->Tables.apply(Request);
    return emitObjectReport(
        object::inspect(Path, Request, objectInspectionInterrupted), Q->JSON,
        Request.get("tables") != nullptr);
  } catch (const std::exception &) {
    return emitObjectReport(
        createStringError(inconvertibleErrorCode(),
                          "Object inspector returned no report"),
        Q->JSON);
  }
}

} // namespace neverd::cli

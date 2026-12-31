//===- Tools.h - Shared binary tools and what they return ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The read-only tools a model calls, the checks of their arguments, and the
/// text a model reads for each worker response.
///
/// A tool returns what an agent reads: the worker's envelope, the
/// presentation data the workbench maps code with (rows, variables, call
/// sites, name spans) and repeated fields are left out, tables become columns
/// and rows, and code reads as text under a one-line JSON header.  Resources
/// keep the worker's complete JSON.
///
//===----------------------------------------------------------------------===//

#pragma once

#include "../reading/Reading.h"
#include "ResourceLimits.h"
#include "common/transport/Json.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace neverd::binary_tools {
using transport::Json;

/// An invalid or unavailable query.
struct QueryError {
  int Code;
  std::string Message;
};

/// The operation a WebAssembly input's C is read with, which only the file
/// backend of such an input answers.
inline constexpr char WasmSourceOperation[] = "wasm_source";
/// The operation that lists such an input's functions and data segments.
inline constexpr char WasmModuleOperation[] = "wasm_module";
/// The operations that read a Python bytecode input's code objects, and
/// list them, which only the file backend of such an input answers.
inline constexpr char PythonCodeOperation[] = "python_code";
inline constexpr char PythonListOperation[] = "python_code_list";

/// Object-scoped document readers are offered only after the worker has
/// verified the file or the workbench has explicitly bound a document.
inline constexpr char ScriptCodeOperation[] = "script_code";
inline constexpr char ScriptListOperation[] = "script_list";
inline constexpr bool isDocumentOperation(std::string_view operation) {
  return operation == ScriptCodeOperation || operation == ScriptListOperation;
}

/// These are never implicit capabilities of a native image or an attachment.
inline constexpr bool isFileOnlyOperation(std::string_view Operation) {
  return isDocumentOperation(Operation) || Operation == WasmSourceOperation ||
         Operation == WasmModuleOperation || Operation == PythonCodeOperation ||
         Operation == PythonListOperation;
}

struct Tool {
  /// The worker operation the tool runs.
  std::string Operation;
  /// What tools/list shows: name, description, inputSchema and annotations.
  Json Listed;

  const std::string &name() const {
    return Listed.at("name").get_ref<const std::string &>();
  }
  const Json &schema() const { return Listed.at("inputSchema"); }
};

/// Bounded SDK calls, available only through an explicit tool request.
/// The raw worker request and the public tool share the same parameters.
struct AnalysisQuery {
  const char *Name;
  const char *Symbol;
  const char *Description;
  Json Schema;
  /// Whether the query reads the opened image; one that does not answers for
  /// a file the engine could not load as well.
  bool ReadsImage = true;
};
const std::vector<AnalysisQuery> &analysisQueries();
const AnalysisQuery *findAnalysisQuery(std::string_view Operation);

/// Schemas shared by the catalog and the Harness's direct actions.
Json address();
Json sourceOptionsSchema();
Json decompilationRepresentationSchema();

/// A reading view keeps its own route and spelling, even with a C dialect.
bool isReadingView(const Json &Payload);

/// Input tool catalog. Discovery is filtered by the active backend.
const std::vector<Tool> &projectTools();
/// The tools of a workbench's shared session: its selection, and navigation.
const std::vector<Tool> &workbenchTools();

/// Strings a listing shows before it cuts them, unless the caller asks
/// otherwise.
/// Matches a search returns unless the caller asks otherwise.
/// The lines a decompilation page holds at most, as the worker bounds it,
/// and the pages read for one function's whole text.
inline constexpr unsigned MaxDecompilationLines =
    ::neverd::limits::binary_tools::kMaxDecompilationLines;
inline constexpr unsigned MaxDecompilationPages =
    ::neverd::limits::binary_tools::kMaxDecompilationPages;

/// Throws QueryError -32602 unless \p Arguments is an object that fits the
/// tool's input schema.
void validate(const Json &Arguments, const Json &Schema);

/// A member of an object; null when the value is no object or lacks it.
const Json &member(const Json &Object, const char *Key);
/// Whether a value counts as set: null, false, zero, and empty strings,
/// arrays and objects do not.
bool truthy(const Json &Value);

/// Whether \p Text is an exact hexadecimal address: 0x and 1-16 digits.
bool hexAddress(std::string_view Text);
/// Whether \p Text is bytes as pairs of hexadecimal digits.
bool hexBytes(std::string_view Text);

/// The text an agent reads for one worker response, and whether it reports
/// an error. An analysis report with ok=false is a tool error even when its
/// transport succeeded. \p Arguments are the tool's, for the shape they ask
/// for.
std::pair<std::string, bool>
compactResult(const std::string &Operation, const Json &Arguments,
              const Json &Response,
              const reading::TemporaryNames *Numbers = nullptr);

} // namespace neverd::binary_tools

// Preserve interface spellings; resource values are defined by Limits.h.
namespace neverd::binary_tools {
inline constexpr unsigned DefaultStringTextLimit =
    ::neverd::limits::binary_tools::kToolsDefaultStringTextLimit;
inline constexpr unsigned DefaultSearchLimit =
    ::neverd::limits::binary_tools::kToolsDefaultSearchLimit;
} // namespace neverd::binary_tools

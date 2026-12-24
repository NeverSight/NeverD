//===- NeverDCmdExport.cpp - Export and diff commands --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Handlers for `export` (write decompiled C, IR, or a JSON table to a file)
/// and `diff` (compare two binaries function-by-function).  `diff` owns its own
/// pair of sessions because it takes -a/-b instead of the shared positional
/// input.
///
//===----------------------------------------------------------------------===//

#include "../NeverDCLI.h"
#include "../ResourceLimits.h"

#include "neverd/Common.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"

#include <cstring>
#include <string>

using namespace llvm;

namespace neverd::cli {

int runExport(neverd_session_t Sess) {
  if ((ExportFmt == FmtObjCMethods || ExportFmt == FmtObjCMethodsSummary ||
       ExportFmt == FmtSwiftMethods) &&
      !ExportFunc.empty()) {
    WithColor::error() << "--func does not apply to method-source export\n";
    return 1;
  }
  if ((ExportFmt == FmtSwiftMethods) != !ExportSourceSignatures.empty()) {
    WithColor::error()
        << "--source-signatures is required for swift-methods export only\n";
    return 1;
  }
  std::optional<uint64_t> Entry;
  if (ExportFmt == FmtDecompile || ExportFmt == FmtIR) {
    Entry = ExportFunc.empty()
                ? std::optional<uint64_t>(neverd_func_entry(Sess, 0))
                : resolveDecompileEntry(Sess, ExportFunc.getValue());
    if (!Entry) {
      WithColor::error() << "function not found: " << ExportFunc.getValue()
                         << "\n";
      return 1;
    }
  }

  if (OriginalCallState.getNumOccurrences() &&
      (ExportFunc.empty() || ExportFmt != FmtDecompile)) {
    WithColor::error()
        << "--original-call-state requires --func and --format decompile\n";
    return 1;
  }
  if (LlvmRoute && ExportFmt != FmtDecompile) {
    WithColor::error() << "--llvm only applies to --format decompile\n";
    return 1;
  }

  std::error_code EC;
  raw_fd_ostream OS(ExportOutput.getValue(), EC);
  if (EC) {
    WithColor::error() << "cannot open output: " << EC.message() << "\n";
    return 1;
  }

  // Another tool's format of what NeverD names.
  if (ExportFmt >= FmtIDC) {
    static const char *const Names[] = {
        "idc", "idapython", "ghidra-xml", "ghidra-java", "map", "nm", "csv"};
    const std::string Options =
        std::string("{\"format\":\"") + Names[ExportFmt - FmtIDC] + "\"}";
    const char *Result = neverd_interop_export_json(Sess, Options.c_str());
    if (!Result) {
      WithColor::error() << "export failed: " << takeLastError(Sess) << "\n";
      return 1;
    }
    auto Parsed = json::parse(Result);
    neverd_free_string(Result);
    const json::Object *Report = Parsed ? Parsed->getAsObject() : nullptr;
    if (!Report || !Report->getString("text")) {
      if (!Parsed)
        consumeError(Parsed.takeError());
      WithColor::error() << "export failed: the report does not read\n";
      return 1;
    }
    OS << *Report->getString("text");
    if (const auto Dropped = Report->getInteger("dropped"); Dropped && *Dropped)
      WithColor::warning() << *Dropped
                           << " records have no place in the format\n";
    return 0;
  }

  if (ExportFmt == FmtDecompile || ExportFmt == FmtIR) {
    const char *Text = nullptr;
    if (OriginalCallState.getNumOccurrences())
      Text = neverd_decompile_precall_v6(Sess, *Entry, LlvmRoute,
                                         OriginalCallState.getValue().c_str());
    else if (ExportFmt == FmtDecompile)
      Text = LlvmRoute ? neverd_decompile_llvm(Sess, *Entry)
                       : neverd_decompile(Sess, *Entry);
    else
      Text = neverd_ir_llvm(Sess, *Entry);

    if (!Text || Text[0] == '\0') {
      WithColor::error() << "export failed: " << takeLastError(Sess) << "\n";
      neverd_free_string(Text);
      return 1;
    }
    OS << Text;
    neverd_free_string(Text);
  } else {
    const char *Json = nullptr;
    if (ExportFmt == FmtFuncs) {
      // The functions `funcs` lists: those discovery finds.
      if (neverd_session_discover_functions(Sess) < 0) {
        WithColor::error() << "function discovery failed: "
                           << takeLastError(Sess) << "\n";
        return 1;
      }
      json::Array Funcs;
      for (int I = 0; I < neverd_func_count(Sess); ++I) {
        const char *N = neverd_func_name(Sess, I);
        json::Object Func;
        // A json::Value made from a `const char *` only refers to it, and N
        // is freed before the array is written.
        Func["name"] = std::string(N ? N : "");
        Func["addr"] = "0x" + utohexstr(neverd_func_entry(Sess, I));
        Func["size"] = static_cast<int64_t>(neverd_func_size(Sess, I));
        Funcs.push_back(std::move(Func));
        neverd_free_string(N);
      }
      OS << json::Value(std::move(Funcs)) << "\n";
    } else if (ExportFmt == FmtImports) {
      Json = neverd_imports_json(Sess);
    } else if (ExportFmt == FmtExports) {
      Json = neverd_exports_json(Sess);
    } else if (ExportFmt == FmtStrings) {
      // The strings `neverd strings` lists by default: ASCII, UTF-8 and
      // UTF-16LE, with each one's encoding.
      Json = neverd_strings_ex_json(Sess, nullptr);
      if (!Json) {
        WithColor::error() << "string export failed: " << takeLastError(Sess)
                           << "\n";
        return 1;
      }
    } else if (ExportFmt == FmtObjCMethods ||
               ExportFmt == FmtObjCMethodsSummary) {
      Json = ExportFmt == FmtObjCMethods
                 ? neverd_objc_methods_json(Sess, MaxFunc)
                 : neverd_objc_methods_summary_json(Sess, MaxFunc);
      if (!Json) {
        WithColor::error() << "Objective-C export failed: "
                           << takeLastError(Sess) << "\n";
        return 1;
      }
    } else if (ExportFmt == FmtSwiftMethods) {
      uint64_t Bytes = 0;
      if (sys::fs::file_size(ExportSourceSignatures, Bytes) ||
          Bytes > ::neverd::limits::cli::kNeverDCmdExportRunExportBytesLimit) {
        WithColor::error() << "Swift signature file is unreadable or exceeds "
                              "its byte budget\n";
        return 1;
      }
      auto Input = MemoryBuffer::getFile(ExportSourceSignatures);
      if (!Input) {
        WithColor::error() << "Unable to read Swift signature file\n";
        return 1;
      }
      Json =
          neverd_swift_methods_json(Sess, (*Input)->getBufferStart(), MaxFunc);
      if (!Json) {
        WithColor::error() << "Swift export failed: " << takeLastError(Sess)
                           << "\n";
        return 1;
      }
    }

    if (Json) {
      OS << Json;
      neverd_free_string(Json);
    }
  }

  OS.flush();
  if (!JsonOutput)
    outs() << "Exported to " << ExportOutput.getValue() << "\n";
  return 0;
}

int runDiff() {
  if (DiffStructural)
    return runStructuralDiff();
  if (!DiffOptions.empty() || !DiffSave.empty() || !DiffReopen.empty() ||
      !DiffOverrides.empty() || !DiffList.empty() || DiffIgnoreNames ||
      DiffProfile.getNumOccurrences() ||
      DiffMinSimilarity.getNumOccurrences() ||
      DiffTimeout.getNumOccurrences() || DiffOffset.getNumOccurrences() ||
      DiffLimit.getNumOccurrences() || DiffListSide.getNumOccurrences() ||
      DiffListSearch.getNumOccurrences() || DiffListSort.getNumOccurrences() ||
      DiffListDescending.getNumOccurrences() ||
      DiffAmbiguousWith.getNumOccurrences() ||
      DiffSourceFunction.getNumOccurrences() ||
      DiffSourceSide.getNumOccurrences() ||
      DiffSourceRepresentation.getNumOccurrences() ||
      DiffSourceInstructions.getNumOccurrences() ||
      DiffSourceDifference.getNumOccurrences() ||
      DiffSourcePrelude.getNumOccurrences() ||
      DiffSourceWork.getNumOccurrences() ||
      DiffSourceBytes.getNumOccurrences()) {
    WithColor::error()
        << "structural comparison options require --structural\n";
    return 1;
  }
  if (!JsonOutput && !DiffJson)
    outs() << "=== " << ProjectName << " v" << VersionString << " (diff) ===\n";

  neverd_session_t SA = neverd_session_create();
  neverd_session_t SB = neverd_session_create();
  if (!neverd_session_load(SA, DiffFileA.getValue().c_str())) {
    WithColor::error() << "failed to load A: " << takeLastError(SA) << "\n";
    neverd_session_destroy(SA);
    neverd_session_destroy(SB);
    return 1;
  }
  if (!neverd_session_load(SB, DiffFileB.getValue().c_str())) {
    WithColor::error() << "failed to load B: " << takeLastError(SB) << "\n";
    neverd_session_destroy(SA);
    neverd_session_destroy(SB);
    return 1;
  }

  if (!DiffFunc.empty()) {
    int IdxA = neverd_func_find_by_name(SA, DiffFunc.getValue().c_str());
    int IdxB = neverd_func_find_by_name(SB, DiffFunc.getValue().c_str());
    if (IdxA < 0 || IdxB < 0) {
      WithColor::error() << "function '" << DiffFunc.getValue()
                         << "' not found in both binaries\n";
      neverd_session_destroy(SA);
      neverd_session_destroy(SB);
      return 1;
    }
    neverd_va_t EntryA = neverd_func_entry(SA, IdxA);
    neverd_va_t EntryB = neverd_func_entry(SB, IdxB);
    const char *Json = neverd_diff_decompile(SA, EntryA, SB, EntryB);
    if (!Json) {
      WithColor::error() << "diff failed\n";
      neverd_session_destroy(SA);
      neverd_session_destroy(SB);
      return 1;
    }
    if (DiffJson) {
      outs() << Json << "\n";
    } else {
      outs() << "Comparing function: " << DiffFunc.getValue() << "\n\n";
      outs() << "--- A: " << DiffFileA.getValue() << "\n";
      outs() << "+++ B: " << DiffFileB.getValue() << "\n\n";
      const char *CodeA = neverd_decompile(SA, EntryA);
      const char *CodeB = neverd_decompile(SB, EntryB);
      if (CodeA && CodeB && std::strcmp(CodeA, CodeB) == 0) {
        outs() << "(identical)\n";
      } else {
        outs() << "=== A ===\n" << (CodeA ? CodeA : "(empty)") << "\n\n";
        outs() << "=== B ===\n" << (CodeB ? CodeB : "(empty)") << "\n";
      }
      if (CodeA)
        neverd_free_string(CodeA);
      if (CodeB)
        neverd_free_string(CodeB);
    }
    neverd_free_string(Json);
  } else {
    const char *Json = neverd_diff_functions(SA, SB);
    if (!Json) {
      WithColor::error() << "diff failed\n";
      neverd_session_destroy(SA);
      neverd_session_destroy(SB);
      return 1;
    }
    if (DiffJson) {
      outs() << Json << "\n";
    } else {
      outs() << "A: " << DiffFileA.getValue() << " (" << neverd_func_count(SA)
             << " functions)\n";
      outs() << "B: " << DiffFileB.getValue() << " (" << neverd_func_count(SB)
             << " functions)\n\n";

      size_t MatchedCount = 0, AddedCount = 0, RemovedCount = 0;
      auto Parsed = json::parse(Json ? Json : "{}");
      if (!Parsed) {
        consumeError(Parsed.takeError());
      } else if (const json::Object *Obj = Parsed->getAsObject()) {
        auto arraySize = [&](StringRef Key) -> size_t {
          const json::Array *Arr = Obj->getArray(Key);
          return Arr ? Arr->size() : 0;
        };
        MatchedCount = arraySize("matched");
        AddedCount = arraySize("added");
        RemovedCount = arraySize("removed");
      }

      outs() << "Summary:\n";
      outs() << "  Matched functions: " << MatchedCount << "\n";
      outs() << "  Added in B:        " << AddedCount << "\n";
      outs() << "  Removed from A:    " << RemovedCount << "\n";
    }
    neverd_free_string(Json);
  }

  neverd_session_destroy(SA);
  neverd_session_destroy(SB);
  return 0;
}

} // namespace neverd::cli

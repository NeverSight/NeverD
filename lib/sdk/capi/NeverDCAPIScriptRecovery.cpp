//===- NeverDCAPIScriptRecovery.cpp - Script artifact recovery C ABI ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Return the same owned recovery report to both frontends.
//===----------------------------------------------------------------------===//

#include "neverd/analysis/JVMRecovery.h"
#include "neverd/analysis/LuaRecovery.h"
#include "neverd/analysis/PythonRecovery.h"
#include "neverd/loader/Limits.h"
#include "neverd/loader/Wasm/WasmModule.h"
#include "neverd/model/Artifact.h"
#include "neverd/pipeline/CILRecovery.h"
#include "neverd/pipeline/WasmRecovery.h"
#include "neverd/sdk/NeverDCAPISession.h"
#include "neverd/support/FilePath.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <string>
#include <vector>

namespace {
std::string reportText(llvm::json::Object Report) {
  std::string Out;
  llvm::raw_string_ostream(Out) << llvm::json::Value(std::move(Report));
  return Out;
}

template <class Build> const char *ownedReport(Build Make) {
  try {
    auto Text = Make();
    auto *Owned = static_cast<char *>(std::malloc(Text.size() + 1));
    if (Owned)
      std::memcpy(Owned, Text.c_str(), Text.size() + 1);
    return Owned;
  } catch (const std::exception &) {
    return nullptr;
  }
}
} // namespace
const char *neverd_model_scan_json_v1(const char *Path, const char *Settings,
                                      neverd_cancel_probe_fn Stop,
                                      void *Context) {
  return ownedReport([&] {
    return neverd::model::scanJSON(Path, Settings,
                                   [&] { return Stop && Stop(Context); });
  });
}
const char *neverd_model_rebuild_gguf_json_v1(const char *Input,
                                              const char *Output,
                                              const char *Settings,
                                              neverd_cancel_probe_fn Stop,
                                              void *Context) {
  return ownedReport([&] {
    return neverd::model::rebuildGGUF(Input, Output, Settings,
                                      [&] { return Stop && Stop(Context); });
  });
}
const char *neverd_lua_recover_json_v1(const char *Path, const char *Profile,
                                       neverd_cancel_probe_fn Stop,
                                       void *Context) {
  return ownedReport([&] {
    return neverd::lua::serializeReport(
        neverd::lua::recoverFile(Path ? Path : "", Profile ? Profile : "auto",
                                 [&] { return Stop && Stop(Context); }));
  });
}
const char *neverd_python_recover_json_v1(const char *Path, const char *Profile,
                                          int Component,
                                          neverd_cancel_probe_fn Stop,
                                          void *Context) {
  return ownedReport([&] {
    return neverd::python::recoverFileJSON(
        Path ? Path : "", Profile ? Profile : "auto",
        [&] { return Stop && Stop(Context); }, Component);
  });
}
const char *neverd_python_export_native_json_v1(
    const char *Path, const char *Profile, unsigned Component,
    const char *ExpectedSHA256, const char *Destination,
    neverd_cancel_probe_fn Stop, void *Context) {
  return ownedReport([&] {
    return neverd::python::serializeReport(neverd::python::exportNative(
        Path ? Path : "", Profile ? Profile : "auto", Component,
        ExpectedSHA256 ? ExpectedSHA256 : "", Destination ? Destination : "",
        [&] { return Stop && Stop(Context); }));
  });
}

const char *neverd_wasm_recover_json_v1(const char *Path, const char *Options,
                                        neverd_cancel_probe_fn Stop,
                                        void *Context) {
  return ownedReport([&] {
    llvm::json::Object Report;
    const auto Failed = [&](std::string Message) {
      Report["ok"] = false;
      Report["error"] = std::move(Message);
      return reportText(std::move(Report));
    };
    // {"functions": [name or index, ...], "source": bool}, all optional.
    neverd::WasmRecoveryOptions Recovery;
    Recovery.Cancelled = [&] { return Stop && Stop(Context); };
    if (Options && *Options) {
      auto Parsed = llvm::json::parse(Options);
      if (!Parsed)
        return Failed("options: " + llvm::toString(Parsed.takeError()));
      const auto *Object = Parsed->getAsObject();
      if (!Object)
        return Failed("options must be a JSON object");
      for (const auto &[Key, Value] : *Object) {
        if (Key == "source") {
          const auto Read = Value.getAsBoolean();
          if (!Read)
            return Failed("options: source must be a boolean");
          Recovery.ReadCode = *Read;
        } else if (Key == "functions") {
          const auto *Selected = Value.getAsArray();
          if (!Selected)
            return Failed("options: functions must be an array");
          for (const auto &Item : *Selected) {
            if (const auto Name = Item.getAsString())
              Recovery.Named.push_back(Name->str());
            else if (const auto Index = Item.getAsUINT64();
                     Index && *Index <= UINT32_MAX)
              Recovery.Functions.push_back(static_cast<uint32_t>(*Index));
            else
              return Failed("options: each function is a name or an index");
          }
        } else
          return Failed("options: unknown key '" + Key.str() + "'");
      }
    }
    auto Buffer = llvm::MemoryBuffer::getFile(Path ? Path : "",
                                              /*IsText=*/false,
                                              /*RequiresNullTerminator=*/false);
    if (!Buffer)
      return Failed(Buffer.getError().message());
    if ((*Buffer)->getBufferSize() >
        neverd::limits::loader::kMaxWasmModuleBytes)
      return Failed("larger than the module size NeverD reads");
    const auto Bytes = llvm::arrayRefFromStringRef((*Buffer)->getBuffer());
    auto Result = neverd::recoverWasmSource(Bytes, Recovery);
    if (!Result) {
      if (Recovery.Cancelled())
        Report["cancelled"] = true;
      return Failed(llvm::toString(Result.takeError()));
    }
    llvm::json::Array Functions;
    for (const auto &Function : Result->Functions) {
      llvm::json::Object Item{
          {"index", static_cast<int64_t>(Function.Index)},
          {"name", Function.Name},
          {"code_offset", "0x" + llvm::utohexstr(Function.CodeOffset, true)},
          {"body_size", static_cast<int64_t>(Function.BodySize)},
          {"entry", "0x" + llvm::utohexstr(Function.Entry, true)}};
      if (!Function.Selected)
        Item["selected"] = false;
      if (!Function.Refusal.empty())
        Item["refusal"] = Function.Refusal;
      Functions.push_back(std::move(Item));
    }
    // Where each data segment's bytes lie in the file, and where an active
    // one places them in memory: the addresses the C reads.
    auto Module = neverd::wasm::parseModule(Bytes);
    if (!Module)
      return Failed(llvm::toString(Module.takeError()));
    llvm::json::Array Data;
    for (const auto &Segment : Module->Data) {
      llvm::json::Object Item{
          {"file_offset", "0x" + llvm::utohexstr(Segment.FileOffset, true)},
          {"size", static_cast<int64_t>(Segment.Size)},
          {"active", Segment.Active}};
      using Kind = neverd::wasm::ConstantExpr::Kind;
      if (Segment.Active) {
        Item["memory"] = static_cast<int64_t>(Segment.Memory);
        if (Segment.Offset.What == Kind::Number)
          Item["address"] = "0x" + llvm::utohexstr(Segment.Offset.Value, true);
        else if (Segment.Offset.What == Kind::Global) {
          Item["global"] = static_cast<int64_t>(Segment.Offset.Value);
          if (Segment.Offset.Addend)
            Item["addend"] =
                "0x" + llvm::utohexstr(Segment.Offset.Addend, true);
        }
      }
      Data.push_back(std::move(Item));
    }
    Report["ok"] = true;
    if (Recovery.ReadCode)
      Report["source"] = std::move(Result->Source);
    Report["functions"] = std::move(Functions);
    Report["data"] = std::move(Data);
    return reportText(std::move(Report));
  });
}

const char *neverd_cil_recover_json_v1(const char *Path, const char *Options) {
  return ownedReport([&] {
    const auto Failed = [](std::string Message) {
      return reportText(
          llvm::json::Object{{"ok", false}, {"error", std::move(Message)}});
    };
    std::vector<std::filesystem::path> References;
    if (Options && *Options) {
      auto Parsed = llvm::json::parse(Options);
      if (!Parsed)
        return Failed("options: " + llvm::toString(Parsed.takeError()));
      const auto *Object = Parsed->getAsObject();
      if (!Object)
        return Failed("options must be a JSON object");
      for (const auto &[Key, Value] : *Object) {
        if (Key != "references")
          return Failed("options: unknown key '" + Key.str() + "'");
        const auto *Dirs = Value.getAsArray();
        if (!Dirs)
          return Failed("options: references must be an array");
        for (const auto &Dir : *Dirs) {
          auto Name = Dir.getAsString();
          if (!Name || Name->empty() || Name->contains('\0'))
            return Failed("options: each reference must be a directory path");
          References.push_back(neverd::pathFromUTF8(*Name));
        }
      }
    }
    auto Buffer = llvm::MemoryBuffer::getFile(Path ? Path : "",
                                              /*IsText=*/false,
                                              /*RequiresNullTerminator=*/false);
    if (!Buffer)
      return Failed(Buffer.getError().message());
    if ((*Buffer)->getBufferSize() >
        neverd::limits::loader::kMaxCILAssemblyBytes)
      return Failed("larger than the assembly size NeverD reads");
    auto Result = neverd::recoverCILSource(
        llvm::arrayRefFromStringRef((*Buffer)->getBuffer()), References);
    if (!Result)
      return Failed(llvm::toString(Result.takeError()));
    llvm::json::Array Methods;
    for (const auto &M : Result->Methods) {
      llvm::json::Object Item{
          {"name", M.Name},
          {"full_name", M.FullName},
          {"token", "0x" + llvm::utohexstr(0x06000000u | M.Row, false, 8)},
          {"entry", "0x" + llvm::utohexstr(M.Entry, true)},
          {"has_body", M.HasBody}};
      if (!M.Refusal.empty())
        Item["refusal"] = M.Refusal;
      Methods.push_back(std::move(Item));
    }
    return reportText(llvm::json::Object{{"ok", true},
                                         {"source", std::move(Result->Source)},
                                         {"methods", std::move(Methods)}});
  });
}

const char *neverd_jvm_recover_json_v1(const char *Path, const char *Options,
                                       neverd_cancel_probe_fn Stop,
                                       void *Context) {
  return ownedReport([&] {
    return neverd::jvm::recoverFileJSON(Path ? Path : "",
                                        Options ? Options : "{}",
                                        [&] { return Stop && Stop(Context); });
  });
}

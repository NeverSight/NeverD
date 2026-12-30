//===- NeverDCAPIScriptRecovery.cpp - Script artifact recovery C ABI ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Return the same owned recovery report to both frontends.
//===----------------------------------------------------------------------===//

#include "JSONText.h"

#include "neverd/analysis/JVMRecovery.h"
#include "neverd/analysis/LuaRecovery.h"
#include "neverd/analysis/PythonRecovery.h"
#include "neverd/analysis/bytecode/ReportStream.h"
#include "neverd/backend/c/CSourceMap.h"
#include "neverd/ir/high/HighSourceMap.h"
#include "neverd/lift/CIL/CILLowering.h"
#include "neverd/lift/Wasm/WasmLowering.h"
#include "neverd/loader/CIL/CILCode.h"
#include "neverd/loader/Limits.h"
#include "neverd/loader/VMInstructionBudget.h"
#include "neverd/loader/Wasm/WasmCode.h"
#include "neverd/loader/Wasm/WasmModule.h"
#include "neverd/model/Artifact.h"
#include "neverd/pipeline/CILRecovery.h"
#include "neverd/pipeline/VMDocument.h"
#include "neverd/pipeline/WasmRecovery.h"
#include "neverd/sdk/Limits.h"
#include "neverd/sdk/NeverDCAPISession.h"
#include "neverd/support/FilePath.h"
#include "neverd/support/SHA256.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <system_error>
#include <utility>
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

namespace neverd::sdk {
namespace {
namespace json = llvm::json;

std::string memoryArgument(const wasm::Instruction &I) {
  return (I.Index ? "memory=" + std::to_string(I.Index) + " " : "") +
         "offset=" + std::to_string(I.Constant) +
         " align=" + std::to_string(uint64_t(1) << I.Align);
}

json::Object instruction(const wasm::Instruction &I, uint64_t Start) {
  json::Object Row{{"pc", I.Offset - Start},
                   {"offset", I.Offset},
                   {"opcode", wasm::opcodeName(I.Code)},
                   {"size", I.Size}};
  if (I.Atomic != wasm::AtomicOp::None) {
    Row["access_bytes"] = uint64_t(1) << I.Align;
    Row["memory_order"] = "seq_cst";
  }
  switch (I.Code) {
  case 0x06:   // legacy try
  case 0x02:   // block
  case 0x03:   // loop
  case 0x04: { // if
    std::string Signature;
    const auto Append = [&](llvm::StringRef Name, const auto &Types) {
      if (Types.empty())
        return;
      if (!Signature.empty())
        Signature += ' ';
      Signature += '(';
      Signature += Name.str();
      for (auto T : Types)
        Signature += " " + wasm::valueTypeName(T).str();
      Signature += ')';
    };
    Append("param", I.Type.Params);
    Append("result", I.Type.Results);
    if (!Signature.empty())
      Row["argument"] = std::move(Signature);
    break;
  }
  case 0x1c: // typed select
    Row["argument"] = "(result " + wasm::valueTypeName(I.Operand).str() + ")";
    break;
  case 0x20: // local.get, local.set, local.tee
  case 0x21:
  case 0x22:
    Row["local"] = I.Index;
    break;
  case 0x07: // catch tag
  case 0x08: // throw tag
  case 0x09: // rethrow depth
  case 0x18: // delegate depth
  case 0x0c: // label depth, not a byte offset
  case 0x0d:
  case 0x10: // call
  case 0x23: // global.get, global.set
  case 0x24:
  case 0x3f: // memory.size, memory.grow, memory.fill
  case 0x40:
  case 0xfc0b:
    Row["operand"] = I.Index;
    break;
  case 0xfc08: // memory.init
    Row["argument"] = "data=" + std::to_string(I.Constant) +
                      " memory=" + std::to_string(I.Index);
    break;
  case 0xfc09: // data.drop
    Row["operand"] = I.Constant;
    break;
  case 0xfc0a: // memory.copy
    Row["argument"] = std::to_string(I.Index) + " " + std::to_string(I.Table);
    break;
  case 0x11: // call_indirect
    Row["argument"] = "(type " + std::to_string(I.Index) + ") (table " +
                      std::to_string(I.Table) + ")";
    break;
  case 0xfd54: // v128.load8_lane
  case 0xfd55: // v128.load16_lane
  case 0xfd56: // v128.load32_lane
  case 0xfd57: // v128.load64_lane
  case 0xfd58: // v128.store8_lane
  case 0xfd59: // v128.store16_lane
  case 0xfd5a: // v128.store32_lane
  case 0xfd5b: // v128.store64_lane
    Row["argument"] = memoryArgument(I) + " lane=" + std::to_string(I.Lane);
    break;
  case 0xfd0c: // v128.const
    Row["argument"] = "0x" + llvm::utohexstr(I.ConstantHigh, true, 16) +
                      llvm::utohexstr(I.Constant, true, 16);
    break;
  case 0xfd0d: { // i8x16.shuffle
    std::string Lanes;
    for (unsigned K = 0; K < 16; ++K) {
      if (K)
        Lanes += ' ';
      Lanes += std::to_string((I.vectorWord(K / 4) >> (8 * (K % 4))) & 255);
    }
    Row["argument"] = std::move(Lanes);
    break;
  }
  case 0xfd1b:
  case 0xfd1c:
  case 0xfd1d:
  case 0xfd1f:
  case 0xfd20:
    Row["operand"] = I.Lane;
    break;
  case 0x41:
    Row["operand"] = int32_t(I.Constant);
    break;
  case 0x42:
    Row["operand"] = int64_t(I.Constant);
    break;
  case 0x43:
  case 0x44:
    Row["argument"] = "0x" + llvm::utohexstr(I.Constant, true);
    break;
#define NEVERD_WASM_ATOMIC(C, Name, T, N, Op) case C:
#define NEVERD_WASM_LOAD(C, Name, Result, N) case C:
#define NEVERD_WASM_STORE(C, Name, Operand, N) case C:
#include "neverd/loader/Wasm/WasmOpcodes.def"
    Row["argument"] = memoryArgument(I);
    break;
  }
  return Row;
}

json::Object instruction(const cil::Instruction &I, uint64_t Start) {
  const auto Token = [](uint32_t Value) {
    return "0x" + llvm::utohexstr(Value, true, 8);
  };
  // Like cil::listMethod, keep the decoder's prefixes on the instruction
  // they qualify. Its one PC includes them, and its own operand stays separate.
  std::string Opcode;
  if (I.Volatile)
    Opcode += "volatile. ";
  if (I.Tail)
    Opcode += "tail. ";
  if (I.ReadOnly)
    Opcode += "readonly. ";
  if (I.Unaligned)
    Opcode += "unaligned. " + std::to_string(I.Unaligned) + " ";
  if (I.Constrained)
    Opcode += "constrained. " + Token(I.Constrained) + " ";
  Opcode += cil::opcodeName(I.Code).str();
  json::Object Row{{"pc", I.Offset},
                   {"offset", Start + I.Offset},
                   {"opcode", std::move(Opcode)}};
  using Kind = cil::OperandKind;
  switch (cil::operandOf(I.Code)) {
  case Kind::None:
    break;
  case Kind::Token:
    Row["argument"] = Token(I.Token);
    break;
  case Kind::R4:
  case Kind::R8:
    // Keep the exact bits, including NaNs which are not JSON numbers.
    Row["argument"] = "0x" + llvm::utohexstr(uint64_t(I.Integer), true);
    break;
  case Kind::Br1:
  case Kind::Br4:
    Row["target"] = I.Integer;
    break;
  case Kind::Switch: {
    // Targets are already validated byte offsets. The default is ordinary
    // fallthrough, not a fabricated extra table entry.
    std::string Table = "(";
    for (auto Target : I.Targets) {
      if (Table.size() != 1)
        Table += ", ";
      Table += std::to_string(Target);
    }
    Table += ')';
    Row["argument"] = std::move(Table);
    break;
  }
  default:
    Row["operand"] = I.Integer;
    break;
  }
  return Row;
}

struct VMFunction {
  uint32_t Id;
  va_t Entry;
  std::string Name;
  std::string Refusal;
  bool HasBody;
};

struct VMDefinition {
  llvm::StringRef Text;
  std::map<va_t, std::set<size_t>> Lines;
};

// Positions in CSourceMap refer to the complete translation unit, whereas
// a document shows one definition at a time. A multi-line statement may
// contain unrelated nested statements; only use a single surviving line.
llvm::DenseMap<va_t, VMDefinition> definitions(llvm::StringRef Source,
                                               const CSourceMap &Map) {
  llvm::DenseMap<va_t, VMDefinition> Result;
  Result.reserve(Map.Definitions.size());
  size_t End = Source.size();
  for (auto It = Map.Definitions.rbegin(); It != Map.Definitions.rend(); ++It) {
    if (It->Entry) {
      // The portable carrier's entry is a private lowering coordinate. It
      // is neither a MethodDef token nor an address in the WebAssembly file.
      // Remove just that emitter annotation before projecting line numbers.
      auto Text = Source.slice(It->Begin, End);
      Text.consume_front("/* neverd.entry: 0x" + llvm::utohexstr(*It->Entry) +
                         " */\n");
      Result[*It->Entry].Text = Text.rtrim("\n");
    }
    End = It->Begin;
  }
  std::vector<size_t> Breaks;
  for (size_t At = Source.find('\n', End); At != llvm::StringRef::npos;
       At = Source.find('\n', At + 1))
    Breaks.push_back(At);
  const auto Line = [&](size_t Offset) {
    return std::lower_bound(Breaks.begin(), Breaks.end(), Offset);
  };
  for (const auto &Anchor : Map.Anchors) {
    const auto It = Result.find(Anchor.Function);
    if (It == Result.end())
      continue;
    auto &Definition = It->second;
    const size_t Begin = Definition.Text.data() - Source.data();
    if (Anchor.Span.Begin < Begin ||
        Anchor.Span.End > Begin + Definition.Text.size())
      continue;
    const auto Statement =
        Source.slice(Anchor.Span.Begin, Anchor.Span.End).rtrim();
    if (Statement.empty() || Statement.contains('\n'))
      continue;
    const size_t Number = 1 + (Line(Anchor.Span.Begin) - Line(Begin));
    for (const auto &Origin : Anchor.Occurrences) {
      // The carrier also initializes the frame and parameters at entry.
      if (Origin.Address != Anchor.Function)
        Definition.Lines[Origin.Address].insert(Number);
    }
  }
  return Result;
}

struct VMBody {
  json::Array Rows;
  std::vector<va_t> Locations;

  void mapLines(const VMDefinition &Definition) {
    for (size_t I = 0; I < Rows.size(); ++I) {
      // Only an exact instruction start, never a nearby synthetic block.
      const auto At = Definition.Lines.find(Locations[I]);
      if (At == Definition.Lines.end())
        continue;
      auto &Row = *Rows[I].getAsObject();
      Row["source_line"] = *At->second.begin();
      json::Array Spans;
      for (const size_t Line : At->second)
        Spans.emplace_back(json::Object{{"line", Line}, {"end_line", Line}});
      Row["source_spans"] = std::move(Spans);
    }
  }
};

std::string vmDocument(llvm::StringRef Path, llvm::StringRef Format,
                       llvm::function_ref<bool()> Stop) {
  json::Object Header{{"schema", "language-recovery-v1"}};
  const auto Failed = [&](llvm::StringRef Status, llvm::StringRef Message) {
    Header["status"] = Status;
    Header["root"] = nullptr;
    Header["functions"] = json::Array{};
    Header["diagnostics"] =
        json::Array{json::Object{{"message", jsonSafeText(Message)}}};
    return reportText(std::move(Header));
  };
  const bool Wasm = Format == "wasm";
  if (!Wasm && Format != "cil")
    return Failed("invalid_request", "Expected format wasm or cil");
  Header["language"] = Wasm ? "WebAssembly" : "CIL";
  Header["profile"] = Format;
  Header["evidence"] =
      json::Object{{"dialect", Wasm ? "WebAssembly → C" : ".NET CIL → C"},
                   {"source_language", "C"}};
  bool Stopped = false;
  const auto Cancelled = [&] {
    Stopped = Stopped || Stop();
    return Stopped;
  };
  if (Cancelled())
    return Failed("cancelled", "VM document cancelled");
  if (Path.empty() || !json::isUTF8(Path) || Path.contains("://") ||
      (Path.size() >= 2 &&
       Path.take_front(2).find_first_not_of("/\\") == llvm::StringRef::npos))
    return Failed("io_error", "Expected a local input file");
  const auto File = pathFromUTF8(Path.str());
  std::error_code EC;
  const auto Size = std::filesystem::file_size(File, EC);
  if (EC || !std::filesystem::is_regular_file(File, EC))
    return Failed("io_error", "Cannot read a regular local input file");
  if (Size > kMaxVMDocumentInputBytes)
    return Failed("budget_exceeded", "VM document input byte budget exceeded");
  std::string Data(Size, '\0');
  std::ifstream In(File, std::ios::binary);
  if (!In.read(Data.data(), Size) ||
      In.peek() != std::char_traits<char>::eof() || In.bad())
    return Failed("io_error", "Cannot read a stable input extent");
  const auto Bytes = llvm::arrayRefFromStringRef(Data);
  Header["input_bytes"] = Size;
  Header["input_sha256"] = llvm::toHex(sha256(Bytes), true);
  if (Cancelled())
    return Failed("cancelled", "VM document cancelled");

  HighSourceMap Observations;
  CSourceMap Map;
  Map.HighSources = &Observations;
  std::vector<VMFunction> Functions;
  llvm::DenseMap<uint32_t, VMBody> Bodies;
  VMInstructionBudget Budget{kMaxVMDocumentInstructions};
  bool TooManyFunctions = false;
  const auto Begin = [&](size_t Count) -> llvm::Error {
    if (Count > kMaxVMDocumentFunctions) {
      TooManyFunctions = true;
      return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                     "VM document function budget exceeded");
    }
    Bodies.reserve(Count);
    Functions.reserve(Count);
    return llvm::Error::success();
  };
  const auto Record = [&](uint32_t Id, uint64_t Start, auto Code,
                          auto Address) {
    auto &Body = Bodies[Id];
    Body.Rows.reserve(Code.size());
    Body.Locations.reserve(Code.size());
    for (const auto &I : Code) {
      Body.Rows.emplace_back(instruction(I, Start));
      Body.Locations.push_back(Address(I.Offset));
    }
  };
  const auto Failure = [&](llvm::Error E) {
    return Failed(Stopped                               ? "cancelled"
                  : TooManyFunctions || Budget.Exceeded ? "budget_exceeded"
                                                        : "malformed",
                  llvm::toString(std::move(E)));
  };
  std::string Source;
  if (Wasm) {
    const auto Decoded = [&](const wasm::FunctionCode &Code) {
      // Instruction zero is the validator's implicit outer block.
      const auto Body = llvm::ArrayRef(Code.Instructions).drop_front();
      Record(Code.Function, Body.front().Offset, Body,
             wasm::WasmLayout::codeAddress);
      // Validation has resolved br_table label depths to block indices.
      // Restore the actual label operands, including the final default.
      auto &Rows = Bodies.find(Code.Function)->second.Rows;
      llvm::SmallVector<uint32_t> Blocks{0};
      for (size_t K = 0; K < Body.size(); ++K) {
        const auto &I = Body[K];
        if (I.Code == 0x02 || I.Code == 0x03 || I.Code == 0x04 ||
            I.Code == 0x06) {
          Blocks.push_back(uint32_t(K + 1));
        } else if (I.Code == 0x0b || I.Code == 0x18) {
          Blocks.pop_back();
        } else if (I.Code == 0x0e) {
          std::string Labels;
          for (auto T : I.Targets) {
            if (!Labels.empty())
              Labels += ' ';
            Labels += std::to_string(
                Blocks.end() -
                std::lower_bound(Blocks.begin(), Blocks.end(), T) - 1);
          }
          (*Rows[K].getAsObject())["argument"] = std::move(Labels);
        }
      }
    };
    auto Result = recoverWasmDocument(
        Bytes, {Map, Observations, Budget, Cancelled, Begin, Decoded});
    if (!Result)
      return Failure(Result.takeError());
    for (auto &F : Result->Functions)
      Functions.push_back(
          {F.Index, F.Entry, std::move(F.Name), std::move(F.Refusal), true});
    Source = std::move(Result->Source);
  } else {
    const auto Decoded = [&](const cil::MethodCode &Code) {
      Record(0x06000000u | Code.Method, Code.CodeOffset,
             llvm::ArrayRef(Code.Instructions), [&](uint32_t PC) {
               return cil::CILLayout::codeAddress(Code.Method, PC);
             });
    };
    auto Result = recoverCILDocument(
        Bytes, {Map, Observations, Budget, Cancelled, Begin, Decoded});
    if (!Result)
      return Failure(Result.takeError());
    for (auto &M : Result->Methods)
      Functions.push_back({0x06000000u | M.Row, M.Entry, std::move(M.FullName),
                           std::move(M.Refusal), M.HasBody});
    Source = std::move(Result->Source);
  }

  const auto Definitions = definitions(Source, Map);
  json::Array Rows;
  bool Partial = false, Recovered = false;
  uint32_t Root = Functions.empty() ? 0 : Functions.front().Id;
  for (const auto &F : Functions) {
    if (Cancelled())
      return Failed("cancelled", "VM document cancelled");
    auto Code = Bodies.find(F.Id);
    json::Object Row{{"id", F.Id},
                     {"name", jsonSafeText(F.Name)},
                     {"has_body", F.HasBody},
                     {"decode_complete", Code != Bodies.end()},
                     {"diagnostics", json::Array{}}};
    const auto Definition = Definitions.find(F.Entry);
    if (!F.HasBody) {
      Row["status"] = "metadata_only";
    } else if (!F.Refusal.empty() || Definition == Definitions.end() ||
               Definition->second.Text.empty()) {
      Partial = true;
      Row["status"] = "partial_reconstruction";
      Row["diagnostics"] = json::Array{json::Object{
          {"message", F.Refusal.empty()
                          ? "No C definition was mapped for this function"
                          : jsonSafeText(F.Refusal)}}};
    } else {
      if (!Recovered)
        Root = F.Id;
      Recovered = true;
      Row["status"] = "reconstructed_source";
      Row["source"] = Definition->second.Text;
      Code->second.mapLines(Definition->second);
    }
    Row["instructions"] =
        Code != Bodies.end() ? std::move(Code->second.Rows) : json::Array{};
    Rows.emplace_back(std::move(Row));
  }
  auto Result = Header;
  Result["root"] = Functions.empty() ? json::Value(nullptr) : json::Value(Root);
  Result["status"] = Partial     ? "partial_reconstruction"
                     : Recovered ? "reconstructed_source"
                                 : "metadata_only";
  Result["functions"] = std::move(Rows);
  Result["diagnostics"] = json::Array{};
  std::string Text;
  bytecode::ReportStream Output(Text, kMaxVMDocumentReportBytes);
  Output << json::Value(std::move(Result));
  Output.flush();
  if (Cancelled())
    return Failed("cancelled", "VM document cancelled");
  if (Output.exceeded())
    return Failed("budget_exceeded", "VM document report byte budget exceeded");
  return Text;
}
} // namespace
} // namespace neverd::sdk

const char *neverd_vm_document_json_v1(const char *Path, const char *Format,
                                       neverd_cancel_probe_fn Stop,
                                       void *Context) {
  return ownedReport([&] {
    return neverd::sdk::vmDocument(Path ? Path : "", Format ? Format : "",
                                   [&] { return Stop && Stop(Context); });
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

//===- NeverDCmdDisasm.cpp - Code inspection commands --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Handlers for the disassembly / control-flow views: `funcs`, `disasm`,
/// `hex`, `cfg`, `xrefs`, and `callgraph`.  The graph commands can additionally
/// emit Graphviz DOT or shell out to `dot` for an SVG.
///
//===----------------------------------------------------------------------===//

#include "../../../lib/sdk/capi/FunctionListStream.h"
#include "../../../lib/sdk/capi/FunctionSelector.h"
#include "../../../lib/sdk/capi/KernelTextExport.h"
#include "../NeverDCLI.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <vector>

using namespace llvm;

namespace neverd::cli {

namespace {
cl::opt<std::string> RegisterQuery(
    "register-flow",
    cl::desc("Physical register query: registers, definitions, uses or value"),
    cl::init(""), cl::sub(DisasmCmd));
cl::opt<std::string> RegisterName("register", cl::desc("Decoded register name"),
                                  cl::init(""), cl::sub(DisasmCmd));
cl::opt<std::string>
    InstructionPC("instruction",
                  cl::desc("Inspect one recovered instruction's LowIR (hex "
                           "address), or select it for --register-flow"),
                  cl::init(""), cl::sub(DisasmCmd));

int findFunction(neverd_session_t Sess, const std::string &FuncId) {
  int FuncIdx = neverd_func_find_by_name(Sess, FuncId.c_str());
  if (FuncIdx >= 0)
    return FuncIdx;

  neverd_va_t Addr = 0;
  if (!parseHexAddress(FuncId, Addr))
    return -1;
  return neverd_func_find_by_addr(Sess, nd_cli_function_address(Sess, Addr));
}

bool renderDotToSvg(StringRef DotPath, StringRef SvgPath) {
  auto Dot = sys::findProgramByName("dot");
  if (!Dot)
    return false;

  std::vector<StringRef> Args = {*Dot, "-Tsvg", "-o", SvgPath, DotPath};
  return sys::ExecuteAndWait(*Dot, Args) == 0;
}

void writeDotQuoted(raw_ostream &OS, StringRef Text) {
  OS << '"';
  for (char Ch : Text) {
    switch (Ch) {
    case '\\':
      OS << "\\\\";
      break;
    case '"':
      OS << "\\\"";
      break;
    case '\n':
      OS << "\\n";
      break;
    case '\r':
      OS << "\\r";
      break;
    case '\t':
      OS << "\\t";
      break;
    default:
      if (static_cast<unsigned char>(Ch) >= 0x20)
        OS << Ch;
      else
        OS << '?';
      break;
    }
  }
  OS << '"';
}

} // anonymous namespace

int runFuncs(neverd_session_t Sess) {
  if ((SigAuto || !SigBase.empty() || !SigFile.empty() || !SigDir.empty()) &&
      !neverd_session_analyze(Sess)) {
    WithColor::error() << "library analysis failed: " << takeLastError(Sess)
                       << "\n";
    return 1;
  }
  // The loader lists what the image names: its symbols and unwind records.
  // A stripped image names little, and the functions the decompile commands
  // read are the ones discovery finds, so the listing is theirs.
  if (neverd_session_discover_functions(Sess) < 0) {
    WithColor::error() << "function discovery failed: " << takeLastError(Sess)
                       << "\n";
    return 1;
  }
  if (JsonOutput) {
    nd_cli_stream_function_list_json(
        Sess,
        [](void *, const char *Data, size_t Size) { outs().write(Data, Size); },
        nullptr);
    return 0;
  }
  int Count = neverd_func_count(Sess);
  outs() << "\nFunctions (" << Count << "):\n";
  outs() << format("  %-18s %-8s %s\n", "Address", "Size", "Name");
  outs() << "  " << std::string(60, '-') << "\n";
  nd_cli_visit_function_list_text(
      Sess,
      [](void *, neverd_va_t Entry, int Size, const char *Name) {
        outs() << format("  0x%-16s %-8u %s\n", utohexstr(Entry).c_str(),
                         static_cast<unsigned>(Size), Name);
      },
      nullptr);
  return 0;
}

std::optional<neverd_va_t> namedFunctionEntry(neverd_session_t Sess,
                                              const std::string &Text) {
  if (const int Index = neverd_func_find_by_name(Sess, Text.c_str());
      Index >= 0)
    return neverd_func_entry(Sess, Index);
  neverd_va_t Entry = 0;
  if (!Text.empty() && !StringRef(Text).starts_with_insensitive("0x") &&
      nd_find_kernel_text_entry(Sess, Text.c_str(), &Entry))
    return Entry;
  return std::nullopt;
}

/// The text and graph readers take a name or address as text. Preserve
/// the spelling and name lookup unless a pointer denotes a known entry.
std::string functionSelector(neverd_session_t Sess, const std::string &Text) {
  if (const auto Address = parseAddrArg(Text)) {
    const auto Entry = nd_cli_function_address(Sess, *Address);
    if (Entry != *Address && !namedFunctionEntry(Sess, Text))
      return "0x" + utohexstr(Entry);
  }
  return Text;
}

int runDisasm(neverd_session_t Sess) {
  const std::string FuncId = functionSelector(Sess, DisasmFunc.getValue());
  // The text view also admits loader symbols. The other views start at
  // the requested address, even when no listed function begins there.
  auto disasmEntry = [&]() -> std::optional<uint64_t> {
    if (auto Entry = namedFunctionEntry(Sess, FuncId))
      return Entry;
    return parseAddrArg(FuncId);
  };
  if (!RegisterQuery.empty() || InstructionPC.getNumOccurrences()) {
    const auto Entry = disasmEntry();
    const auto PC = parseAddrArg(InstructionPC);
    if (DisasmFunc.empty() || !Entry || !PC) {
      WithColor::error()
          << (RegisterQuery.empty()
                  ? "instruction IR requires --func and a hexadecimal "
                    "--instruction address\n"
                  : "register flow requires --func and --instruction\n");
      return 1;
    }
    const char *Reply;
    if (RegisterQuery.empty()) {
      Reply = neverd_instruction_ir_json(Sess, *Entry, *PC);
    } else {
      std::string Options;
      raw_string_ostream(Options)
          << json::Value(json::Object{{"kind", RegisterQuery.getValue()},
                                      {"register", RegisterName.getValue()}});
      Reply = neverd_register_flow_json(Sess, *Entry, *PC, Options.c_str());
    }
    if (!Reply) {
      WithColor::error() << takeLastError(Sess) << "\n";
      return 1;
    }
    outs() << Reply << "\n";
    neverd_free_string(Reply);
    return 0;
  }
  if (DisasmFunc.empty()) {
    WithColor::error() << "disasm requires --func <name or hex addr>\n";
    return 1;
  }

  if (JsonOutput) {
    const auto Entry = disasmEntry();
    if (!Entry) {
      WithColor::error() << "disasm failed: function not found\n";
      return 1;
    }

    const char *Json = neverd_disasm_json(Sess, *Entry, 0);
    if (Json) {
      outs() << Json << "\n";
      neverd_free_string(Json);
    }
  } else {
    const char *Text =
        neverd_disasm_text(Sess, FuncId.c_str(), DisasmAnnotate ? 1 : 0);
    if (Text) {
      outs() << "\n" << Text;
      neverd_free_string(Text);
    } else {
      WithColor::error()
          << "disasm failed: function not found or decode error\n";
      return 1;
    }
  }
  return 0;
}

int runHex(neverd_session_t Sess) {
  neverd_va_t Addr;
  if (!HexAddr.empty()) {
    if (!resolveAddressOrName(Sess, HexAddr.getValue(), Addr)) {
      WithColor::error() << "no function, import or hexadecimal address "
                            "named '"
                         << HexAddr.getValue() << "'\n";
      return 1;
    }
  } else {
    Addr = neverd_session_base_addr(Sess);
  }
  const char *Encoding =
      HexTextEncoding.empty() ? nullptr : HexTextEncoding.getValue().c_str();
  const unsigned Size = HexSize;
  if (!JsonOutput) {
    // The dump goes on past unmapped bytes, which print as "??".
    const char *Dump =
        neverd_hex_dump_ex(Sess, Addr, static_cast<int>(Size), Encoding);
    if (!Dump) {
      const std::string Error = takeLastError(Sess);
      WithColor::error() << (Error.empty()
                                 ? "no data at address 0x" + utohexstr(Addr)
                                 : Error)
                         << "\n";
      return 1;
    }
    outs() << "\n" << Dump;
    neverd_free_string(Dump);
    return 0;
  }
  std::vector<uint8_t> Buf(Size);
  int Got = neverd_read_bytes(Sess, Addr, Buf.data(), static_cast<int>(Size));
  if (Got <= 0) {
    WithColor::error() << "no data at address 0x" << utohexstr(Addr) << "\n";
    return 1;
  }
  outs() << "{\"addr\":\"0x" << utohexstr(Addr) << "\",\"size\":" << Got
         << ",\"bytes\":\"";
  for (int I = 0; I < Got; ++I)
    outs() << format("%02x", Buf[I]);
  outs() << "\"";
  // With an encoding, the text of each byte as a hex view shows it.
  if (Encoding) {
    const char *Cells = neverd_decode_text_json(Buf.data(), Got, Encoding);
    if (!Cells) {
      outs() << "}\n";
      WithColor::error() << "unknown text encoding: " << Encoding << "\n";
      return 1;
    }
    auto Parsed = json::parse(Cells);
    neverd_free_string(Cells);
    if (!Parsed) {
      consumeError(Parsed.takeError());
      outs() << "}\n";
      return 1;
    }
    if (const auto *Object = Parsed->getAsObject())
      if (const auto *List = Object->get("cells"))
        outs() << ",\"cells\":" << *List;
  }
  outs() << "}\n";
  return 0;
}

int runCfg(neverd_session_t Sess) {
  if (DisasmFunc.empty()) {
    WithColor::error() << "cfg requires --func <name or hex addr>\n";
    return 1;
  }

  const char *InPath = InputFile.getValue().c_str();
  std::string FuncId = functionSelector(Sess, DisasmFunc.getValue());

  // Analyze the function alone, as the workbench does, so that another
  // function of the program cannot fail its graph.
  neverd_va_t Entry = 0;
  if (const int FuncIdx = neverd_func_find_by_name(Sess, FuncId.c_str());
      FuncIdx >= 0) {
    Entry = neverd_func_entry(Sess, FuncIdx);
  } else if (!StringRef(FuncId).starts_with_insensitive("0x") &&
             nd_find_kernel_text_entry(Sess, FuncId.c_str(), &Entry)) {
    // The label need not be the LowIR function's display name.
    FuncId = "0x" + utohexstr(Entry);
  } else if (!parseHexAddress(FuncId, Entry) ||
             (neverd_func_find_by_addr(Sess, Entry) < 0 &&
              !nd_find_kernel_text_entry(Sess, nullptr, &Entry))) {
    WithColor::error() << "cfg failed: function not found\n";
    return 1;
  }
  if (!neverd_prepare_function(Sess, Entry)) {
    WithColor::error() << "cfg failed: " << takeLastError(Sess) << "\n";
    return 1;
  }

  if (!CfgSvg.empty() || CfgDot) {
    int Styled = !CfgSvg.empty() ? 1 : 0;
    const char *Dot = neverd_cfg_dot(Sess, InPath, FuncId.c_str(), Styled);
    if (!Dot) {
      WithColor::error() << "cfg failed: " << takeLastError(Sess) << "\n";
      return 1;
    }
    if (!CfgSvg.empty()) {
      std::string SvgPath = CfgSvg.getValue();
      SmallString<128> DotTmpPath;
      if (std::error_code EC =
              sys::fs::createTemporaryFile("neverd-cfg", "dot", DotTmpPath)) {
        WithColor::error() << "cannot create temp dot: " << EC.message()
                           << "\n";
        neverd_free_string(Dot);
        return 1;
      }
      {
        std::error_code EC;
        raw_fd_ostream DotFile(DotTmpPath, EC);
        if (EC) {
          WithColor::error()
              << "cannot write temp dot: " << EC.message() << "\n";
          std::error_code RemoveEC = sys::fs::remove(DotTmpPath);
          (void)RemoveEC;
          neverd_free_string(Dot);
          return 1;
        }
        DotFile << Dot;
      }
      bool Rendered = renderDotToSvg(DotTmpPath, SvgPath);
      std::error_code RemoveEC = sys::fs::remove(DotTmpPath);
      (void)RemoveEC;
      if (!Rendered) {
        WithColor::error()
            << "graphviz 'dot' failed. Install: brew install graphviz\n";
        neverd_free_string(Dot);
        return 1;
      }
      if (!JsonOutput)
        outs() << "SVG written to " << SvgPath << "\n";
    } else {
      outs() << Dot;
    }
    neverd_free_string(Dot);
    return 0;
  }

  if (JsonOutput) {
    // The graph reads "{}" when analysis fails; the error says why.
    const char *Json = neverd_cfg_json(Sess, Entry);
    const std::string Error = takeLastError(Sess);
    if (!Json || !Error.empty()) {
      if (Json)
        neverd_free_string(Json);
      WithColor::error() << "cfg failed" << (Error.empty() ? "" : ": " + Error)
                         << "\n";
      return 1;
    }
    outs() << Json << "\n";
    neverd_free_string(Json);
  } else {
    const char *Dot = neverd_cfg_dot(Sess, InPath, FuncId.c_str(), 0);
    if (!Dot) {
      WithColor::error() << "cfg failed: " << takeLastError(Sess) << "\n";
      return 1;
    }
    outs() << Dot;
    neverd_free_string(Dot);
  }
  return 0;
}

int runCallGraph(neverd_session_t Sess) {
  const char *Json = neverd_callgraph_json(Sess);
  if (!Json) {
    WithColor::error() << "callgraph failed\n";
    return 1;
  }

  auto emitDot = [&](raw_ostream &DotOS, bool Styled) {
    DotOS << "digraph callgraph {\n";
    DotOS << "  rankdir=LR;\n";
    if (Styled) {
      DotOS << "  node [shape=box, fontname=\"Courier\", fontsize=10, "
               "style=filled, fillcolor=\"#252526\", fontcolor=\"#ebebeb\", "
               "color=\"#3c3c3c\"];\n";
      DotOS << "  edge [color=\"#569cd6\"];\n";
      DotOS << "  bgcolor=\"#1e1e1e\";\n";
    } else {
      DotOS << "  node [shape=box, fontname=\"Courier\", fontsize=10];\n";
    }
    auto Parsed = json::parse(Json);
    if (Parsed) {
      auto *Root = Parsed->getAsObject();
      if (Root) {
        auto *EdgesArr = Root->getArray("edges");
        if (EdgesArr) {
          std::set<std::string> NodesSeen;
          for (const auto &E : *EdgesArr) {
            auto *Obj = E.getAsObject();
            if (!Obj)
              continue;
            auto Caller = Obj->getString("caller");
            auto Callee = Obj->getString("callee");
            auto CN = Obj->getString("caller_name");
            auto CE = Obj->getString("callee_name");
            if (!Caller || !Callee || !CN || !CE)
              continue;
            if (NodesSeen.insert(Caller->str()).second) {
              DotOS << "  ";
              writeDotQuoted(DotOS, *Caller);
              DotOS << " [label=";
              writeDotQuoted(DotOS, *CN);
              DotOS << "];\n";
            }
            if (NodesSeen.insert(Callee->str()).second) {
              DotOS << "  ";
              writeDotQuoted(DotOS, *Callee);
              DotOS << " [label=";
              writeDotQuoted(DotOS, *CE);
              DotOS << "];\n";
            }
            DotOS << "  ";
            writeDotQuoted(DotOS, *Caller);
            DotOS << " -> ";
            writeDotQuoted(DotOS, *Callee);
            DotOS << ";\n";
          }
        }
      }
    }
    DotOS << "}\n";
  };

  if (!CgSvg.empty()) {
    std::string DotStr;
    raw_string_ostream DotOS(DotStr);
    emitDot(DotOS, true);

    std::string SvgPath = CgSvg.getValue();
    SmallString<128> DotTmpPath;
    if (std::error_code EC = sys::fs::createTemporaryFile("neverd-callgraph",
                                                          "dot", DotTmpPath)) {
      WithColor::error() << "cannot create temp dot: " << EC.message() << "\n";
      neverd_free_string(Json);
      return 1;
    }
    {
      std::error_code EC;
      raw_fd_ostream DotFile(DotTmpPath, EC);
      if (EC) {
        WithColor::error() << "cannot write: " << EC.message() << "\n";
        std::error_code RemoveEC = sys::fs::remove(DotTmpPath);
        (void)RemoveEC;
        neverd_free_string(Json);
        return 1;
      }
      DotFile << DotStr;
    }
    bool Rendered = renderDotToSvg(DotTmpPath, SvgPath);
    std::error_code RemoveEC = sys::fs::remove(DotTmpPath);
    (void)RemoveEC;
    if (!Rendered) {
      WithColor::error()
          << "graphviz 'dot' failed. Install: brew install graphviz\n";
      neverd_free_string(Json);
      return 1;
    }
    if (!JsonOutput)
      outs() << "SVG written to " << SvgPath << "\n";
  } else if (CgDot) {
    emitDot(outs(), false);
  } else if (JsonOutput) {
    outs() << Json << "\n";
  } else {
    outs() << "\nCall Graph:\n";
    auto Parsed = json::parse(Json);
    size_t EdgeCount = 0;
    if (Parsed) {
      auto *Root = Parsed->getAsObject();
      if (Root) {
        auto *EdgesArr = Root->getArray("edges");
        if (EdgesArr) {
          for (const auto &E : *EdgesArr) {
            auto *Obj = E.getAsObject();
            if (!Obj)
              continue;
            auto CN = Obj->getString("caller_name");
            auto CE = Obj->getString("callee_name");
            if (CN && CE) {
              outs() << "  " << *CN << " -> " << *CE << "\n";
              ++EdgeCount;
            }
          }
        }
      }
    }
    outs() << "\n" << EdgeCount << " call edges\n";
  }

  neverd_free_string(Json);
  return 0;
}

int runSymbolicExplore(neverd_session_t Sess) {
  if (DisasmFunc.empty()) {
    WithColor::error() << "sym-explore requires --func <name or hex addr>\n";
    return 1;
  }

  int FuncIdx = findFunction(Sess, DisasmFunc.getValue());
  // Keep the loader's cheap symbol lookup for ordinary images. A stripped
  // image may have no function symbols even when lifting recovers its entry;
  // run discovery and retry only if that initial lookup misses.
  if (FuncIdx < 0) {
    if (!neverd_session_analyze(Sess)) {
      WithColor::error() << "sym-explore failed: " << takeLastError(Sess)
                         << "\n";
      return 1;
    }
    FuncIdx = findFunction(Sess, DisasmFunc.getValue());
  }
  if (FuncIdx < 0) {
    WithColor::error() << "sym-explore failed: function not found\n";
    return 1;
  }

  neverd_symbolic_explore_options Options{};
  Options.struct_size = sizeof(Options);
  Options.max_paths = SymbolicMaxPaths;
  Options.max_steps = SymbolicMaxSteps;
  Options.max_block_visits = SymbolicMaxBlockVisits;
  Options.include_expressions = SymbolicExpressions ? 1 : 0;

  const char *Report = neverd_symbolic_explore_json(
      Sess, neverd_func_entry(Sess, FuncIdx), &Options);
  if (!Report) {
    WithColor::error() << "sym-explore failed: " << takeLastError(Sess) << "\n";
    return 1;
  }

  bool Ok = false;
  if (Expected<json::Value> Parsed = json::parse(Report))
    if (const json::Object *Root = Parsed->getAsObject())
      Ok = Root->getBoolean("ok").value_or(false);
  outs() << Report << "\n";
  neverd_free_string(Report);
  return Ok ? 0 : 1;
}

} // namespace neverd::cli

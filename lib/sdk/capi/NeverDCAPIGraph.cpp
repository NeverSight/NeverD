//===- NeverDCAPIGraph.cpp - C API: xrefs, CFG, and call graph ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Cross-references, control-flow graphs, and call graphs.
///
//===----------------------------------------------------------------------===//

#include "JSONText.h"
#include "ProcessorImage.h"
#include "SessionImpl.h"

#include "neverd/evm/bytecode/EVMBytecode.h"
#include "neverd/ir/NdOps.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/sbf/analysis/SBFAnalysisLimits.h"
#include "neverd/sbf/analysis/SBFAnalyzer.h"
#include "neverd/sbf/analysis/SBFFunctionBody.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cassert>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;
using namespace neverd::sdk;

namespace {

llvm::StringRef
sbfCFGEdgeType(const sbf::CFGEdge &Edge,
               const llvm::DenseSet<size_t> &ConditionalSources) {
  const sbf::EdgeKindInfo Info = sbf::getEdgeKindInfo(Edge.Kind);
  return ConditionalSources.contains(Edge.From) ? Info.ConditionalAPIName
                                                : Info.APIName;
}

inline constexpr llvm::StringLiteral
    kEmptyCallGraphJSON("{\"nodes\":[],\"edges\":[]}");

class LimitedJSONByteStream final : public llvm::raw_ostream {
public:
  explicit LimitedJSONByteStream(size_t Limit)
      : llvm::raw_ostream(/*unbuffered=*/true), Budget(Limit) {}

  [[nodiscard]] bool exceeded() const { return Budget.exceeded(); }
  [[nodiscard]] size_t consumed() const { return Budget.consumed(); }

private:
  void write_impl(const char *, size_t Size) override {
    (void)Budget.consume(Size);
  }

  uint64_t current_pos() const override { return Budget.consumed(); }

  sbf::AnalysisOutputByteBudget Budget;
};

} // namespace

namespace {
/// Whether successor \p Index of a two-way native block is its taken branch.
/// The CFG builder lists a conditional block's fall-through first, so the
/// block's COND_BR target decides; without one, the first edge stays taken.
bool isTakenSuccessor(const LowFunc &F, const LowBlock &B, size_t Index) {
  for (auto It = B.Ops.rbegin(); It != B.Ops.rend(); ++It) {
    if (It->Opcode != NdOp::COND_BR)
      continue;
    const int Succ = B.Succs[Index];
    if (!It->NumInputs || !It->Inputs[0].isConst() || Succ < 0 ||
        static_cast<size_t>(Succ) >= F.Blocks.size())
      break;
    return F.Blocks[Succ].StartAddr == static_cast<va_t>(It->Inputs[0].Offset);
  }
  return Index == 0;
}

int64_t emitBlockDisassembly(llvm::json::OStream &J, Session &S,
                             const LowBlock &B) {
  if (S.Processor) {
    const auto &Rows = S.Processor->Instructions;
    int64_t Count = 0;
    for (auto It = Rows.lower_bound(B.StartAddr);
         It != Rows.end() && It->first < B.EndAddr; ++It) {
      J.value(vaHex(It->first) + ": " + It->second.Text);
      ++Count;
    }
    return Count;
  }
  va_t Cur = B.StartAddr;
  while (Cur < B.EndAddr) {
    const Segment *Seg = S.Img.getSegmentFor(Cur);
    if (!Seg)
      break;
    uint64_t Off64 = Cur - Seg->VA;
    if (Off64 >= Seg->Data.size())
      break;
    size_t Off = static_cast<size_t>(Off64);
    size_t Avail = static_cast<size_t>(std::min<uint64_t>(
        16, std::min<uint64_t>(B.EndAddr - Cur,
                               std::min<uint64_t>(Seg->Size - Off64,
                                                  Seg->Data.size() - Off))));
    if (Avail == 0)
      break;
    const uint8_t *Bytes = Seg->Data.data() + Off;
    DecodedInsn DI;
    int Sz = S.Dec.decodeOne(Bytes, Avail, Cur, DI);
    if (Sz <= 0)
      break;
    J.value(vaHex(Cur) + ": " + (DI.Raw ? DI.Raw->mnemonic : "") + " " +
            (DI.Raw ? DI.Raw->op_str : ""));
    Cur += Sz;
  }
  return static_cast<int64_t>(B.Ops.size());
}

std::optional<va_t> guardedCTRSkip(const LowBlock &Block) {
  if (Block.InstructionBoundaries.empty())
    return std::nullopt;
  const auto &Last = Block.InstructionBoundaries.back();
  if (Last.Control != LowInstructionControl::Branch ||
      !hasLowInstructionControlFlag(Last.ControlFlags,
                                    LowInstructionControlFlag::Indirect) ||
      !hasLowInstructionControlFlag(
          Last.ControlFlags, LowInstructionControlFlag::InstructionGuard))
    return std::nullopt;
  // InstructionGuard authenticates one COND_BR that skips the transfer.
  const auto Ops = llvm::ArrayRef(Block.Ops).slice(Last.FirstOp, Last.OpCount);
  const auto Guard = llvm::find_if(
      Ops, [](const LowOp &Op) { return Op.Opcode == NdOp::COND_BR; });
  assert(Guard != Ops.end());
  return Guard->Inputs[0].Offset;
}

/// How the graph draws \p F's blocks: as IDA's does, breaking a block only
/// where control does. The CFG also ends a block at each call that unwinds
/// into a landing pad (CFGBuilder::unwindsIntoCurrentLandingPadBefore), so the
/// pad starts from the state at that call; the graph draws such a block with
/// the one block it falls into, which only it enters, unless a call-site row
/// begins or ends there, which breaks the block in the CFG anyway.
struct DrawnBlocks {
  /// The first block of the drawing each block is in.
  std::vector<int> First;
  /// The block drawn after each block in its drawing, or -1.
  std::vector<int> Next;

  explicit DrawnBlocks(const LowFunc &F)
      : First(F.Blocks.size()), Next(F.Blocks.size(), -1) {
    std::vector<int> Previous(F.Blocks.size(), -1);
    std::set<va_t> RowBounds;
    if (F.ExceptionMetadata && F.ExceptionMetadata->Itanium &&
        F.ExceptionMetadata->Itanium->IsCallSiteAddressForm)
      for (const ItaniumCallSite &Site :
           F.ExceptionMetadata->Itanium->CallSites) {
        RowBounds.insert(Site.GuardedRange.Begin);
        RowBounds.insert(Site.GuardedRange.End);
      }
    for (const LowBlock &Block : F.Blocks) {
      if (Block.Id < 0 || static_cast<size_t>(Block.Id) >= F.Blocks.size() ||
          Block.Succs.size() != 1 || Block.ExceptionalSuccs.empty() ||
          Block.InstructionBoundaries.empty() ||
          (Block.InstructionBoundaries.back().Control !=
               LowInstructionControl::Call &&
           Block.InstructionBoundaries.back().Control !=
               LowInstructionControl::ConditionalCall))
        continue;
      const int Successor = Block.Succs.front();
      if (Successor < 0 || static_cast<size_t>(Successor) >= F.Blocks.size())
        continue;
      const LowBlock &After = F.Blocks[Successor];
      if (After.Preds.size() != 1 || After.StartAddr != Block.EndAddr ||
          RowBounds.count(After.StartAddr) || Successor == Block.Id)
        continue;
      Next[Block.Id] = Successor;
      Previous[Successor] = Block.Id;
    }
    for (size_t I = 0; I < F.Blocks.size(); ++I) {
      int Head = static_cast<int>(I);
      for (size_t Steps = 0; Previous[Head] >= 0 && Steps < F.Blocks.size();
           ++Steps)
        Head = Previous[Head];
      First[I] = Head;
    }
  }

  bool drawsInside(int From, int To) const {
    return From >= 0 && static_cast<size_t>(From) < Next.size() &&
           Next[From] == To;
  }
};

enum class NativeEdge { Unconditional, Taken, NotTaken, Exception };

llvm::StringRef nativeCFGEdgeType(NativeEdge Kind) {
  switch (Kind) {
  case NativeEdge::Unconditional:
    return "unconditional";
  case NativeEdge::Taken:
    return "true";
  case NativeEdge::NotTaken:
    return "false";
  case NativeEdge::Exception:
    return "exception";
  }
  llvm_unreachable("unknown native CFG edge");
}

void forEachNativeCFGEdge(const LowFunc &F, Arch A,
                          llvm::function_ref<void(int, int, NativeEdge)> Emit) {
  const bool PPC = isPowerPC(A);
  llvm::SmallDenseMap<va_t, llvm::ArrayRef<va_t>> TakenTargets;
  if (PPC)
    for (const JumpTable &JT : F.JumpTables)
      if (JT.OriginalAddressSelector && !JT.AnalysisOnly)
        TakenTargets.try_emplace(JT.InsnAddr, JT.Targets);
  for (const LowBlock &Block : F.Blocks) {
    // Kernel fixups have exact instruction sources. Never render a fixup
    // as the untaken arm of the interrupted instruction.
    int FaultArm = -1;
    for (const auto &Edge : Block.ExceptionalSuccs)
      if (Edge.Kind == ExceptionalEdgeKind::LinuxFixup && Edge.BlockId >= 0) {
        Emit(Block.Id, Edge.BlockId, NativeEdge::Exception);
        // A typed access may already model failure as a synthetic COND_BR
        // for data flow. Render that arm once, without consuming an actual
        // fallthrough to the same PC or a branch from the original code.
        if (Block.Succs.size() == 2 && Edge.TargetVA != Block.EndAddr &&
            llvm::is_contained(Block.Succs, Edge.BlockId) &&
            llvm::any_of(Block.Ops, [](const LowOp &Op) {
              if (Op.Opcode != NdOp::INTRINSIC || !Op.NumInputs ||
                  !Op.Inputs[0].isConst())
                return false;
              const auto Id = static_cast<Intrinsic>(Op.Inputs[0].Offset);
              return Id == Intrinsic::A64_LinuxFaultLoad ||
                     Id == Intrinsic::A64_LinuxFaultStore;
            }))
          FaultArm = Edge.BlockId;
      }
    if (const auto Skip = PPC ? guardedCTRSkip(Block) : std::nullopt) {
      const va_t Site = Block.InstructionBoundaries.back().Address;
      const bool SkipAlsoTaken =
          llvm::is_contained(TakenTargets.lookup(Site), *Skip);
      for (int Succ : Block.Succs) {
        const bool Fallthrough = F.Blocks[Succ].StartAddr == *Skip;
        if (Fallthrough)
          Emit(Block.Id, Succ, NativeEdge::NotTaken);
        if (!Fallthrough || SkipAlsoTaken)
          Emit(Block.Id, Succ, NativeEdge::Taken);
      }
      continue;
    }
    for (size_t I = 0; I < Block.Succs.size(); ++I) {
      if (FaultArm >= 0 && Block.Succs[I] == FaultArm)
        continue;
      auto Kind = NativeEdge::Unconditional;
      if (FaultArm < 0 && Block.Succs.size() == 2)
        Kind = isTakenSuccessor(F, Block, I) ? NativeEdge::Taken
                                             : NativeEdge::NotTaken;
      Emit(Block.Id, Block.Succs[I], Kind);
    }
  }
}
} // namespace

// ===--------------------------------------------------------------------===//
// XRefs
// ===--------------------------------------------------------------------===//

const char *neverd_xrefs_to_json(neverd_session_t Sess, neverd_va_t Addr) {
  auto *S = toSession(Sess);
  S->clearError();
  if (!S->ensurePipeline())
    return dupStr(std::string("[]"));
  (void)S->synchronizeFunctions();

  llvm::json::Array Arr;
  for (const auto &F : S->PipeResult.LowFuncs)
    for (const auto &B : F.Blocks)
      for (const auto &Op : B.Ops)
        for (int I = 0; I < Op.NumInputs; ++I)
          if (Op.Inputs[I].isConst() && Op.Inputs[I].Offset == Addr) {
            llvm::json::Object Obj;
            Obj["from"] = vaHex(Op.Addr);
            Obj["func"] = jsonSafeText(F.Name);
            Obj["function_identity"] = S->functionIdentity(F.Entry);
            Obj["block"] = B.Id;
            Arr.push_back(std::move(Obj));
          }
  return dupStr(jsonToString(llvm::json::Value(std::move(Arr))));
}

const char *neverd_xrefs_from_json(neverd_session_t Sess, neverd_va_t Addr) {
  auto *S = toSession(Sess);
  S->clearError();
  if (!S->ensurePipeline())
    return dupStr(std::string("[]"));
  (void)S->synchronizeFunctions();

  llvm::json::Array Arr;
  for (const auto &F : S->PipeResult.LowFuncs)
    for (const auto &B : F.Blocks)
      for (const auto &Op : B.Ops)
        if (Op.Addr == Addr)
          for (int I = 0; I < Op.NumInputs; ++I)
            if (Op.Inputs[I].isConst() && Op.Inputs[I].Offset != 0) {
              llvm::json::Object Obj;
              Obj["to"] = vaHex(Op.Inputs[I].Offset);
              Obj["func"] = jsonSafeText(F.Name);
              Obj["function_identity"] = S->functionIdentity(F.Entry);
              Obj["opcode"] = std::string(ndOpName(Op.Opcode));
              if (I == 0 && Op.Opcode == NdOp::CALL)
                Obj["callee_identity"] =
                    S->functionIdentity(Op.Inputs[0].Offset);
              Arr.push_back(std::move(Obj));
            }
  return dupStr(jsonToString(llvm::json::Value(std::move(Arr))));
}

const char *neverd_xrefs_scan(neverd_session_t Sess, const char *InputPath,
                              neverd_va_t Target) {
  PipelineRunner R;
  std::string Err;
  auto *S = static_cast<Session *>(Sess);
  if (!R.loadAnalysis(InputPath, Err, S)) {
    if (S)
      S->setError(Err);
    return nullptr;
  }
  PipelineOptions Opts;
  if (!R.run(Opts, Err)) {
    if (S)
      S->setError(Err);
    return nullptr;
  }

  llvm::json::Array Arr;
  for (const auto &F : R.Result.LowFuncs)
    for (const auto &B : F.Blocks)
      for (const auto &Op : B.Ops)
        for (int i = 0; i < Op.NumInputs; ++i)
          if (Op.Inputs[i].isConst() &&
              Op.Inputs[i].Offset == static_cast<va_t>(Target)) {
            llvm::json::Object Obj;
            Obj["from"] = vaHex(Op.Addr);
            Obj["func"] = jsonSafeText(F.Name);
            Obj["block"] = static_cast<int64_t>(B.Id);
            Arr.push_back(std::move(Obj));
          }
  return dupStr(jsonToString(llvm::json::Value(std::move(Arr))));
}

// ===--------------------------------------------------------------------===//
// CFG graph
// ===--------------------------------------------------------------------===//

const char *neverd_cfg_json(neverd_session_t Sess, neverd_va_t FuncEntry) {
  auto *S = toSession(Sess);
  S->clearError();
  if (!neverd_prepare_function_view(Sess, FuncEntry, "cfg"))
    return dupStr(std::string("{}"));

  if (S->PipeResult.EVM) {
    if (FuncEntry != evm::kEntryPC) {
      S->setError("EVM program entry is pc " + std::to_string(evm::kEntryPC));
      return dupStr(std::string("{}"));
    }
    llvm::json::Array Nodes;
    llvm::json::Array Edges;
    for (const auto &Block : S->PipeResult.EVM->Low.Blocks) {
      llvm::json::Object Node;
      Node["id"] = static_cast<int64_t>(Block.StartPC);
      Node["start"] = vaHex(Block.StartPC);
      Node["end"] = vaHex(Block.EndPC);
      Node["insn_count"] = static_cast<int64_t>(Block.InstructionCount);
      Node["reachable"] = Block.Reachable;
      llvm::json::Array Lines;
      for (size_t I = Block.FirstInstruction;
           I < Block.FirstInstruction + Block.InstructionCount; ++I) {
        const auto &Instruction = S->PipeResult.EVM->Low.Instructions[I];
        Lines.push_back(vaHex(Instruction.PC) + ": " +
                        std::string(Instruction.Info.Name));
      }
      Node["disasm"] = std::move(Lines);
      Nodes.push_back(std::move(Node));
      for (const auto &Successor : Block.Successors) {
        llvm::json::Object Edge;
        Edge["from"] = static_cast<int64_t>(Block.StartPC);
        if (Successor.Target)
          Edge["to"] = static_cast<int64_t>(*Successor.Target);
        else
          Edge["to"] = nullptr;
        switch (Successor.Kind) {
        case evm::EdgeKind::ConditionalTrue:
          Edge["type"] = "true";
          break;
        case evm::EdgeKind::ConditionalFalse:
          Edge["type"] = "false";
          break;
        case evm::EdgeKind::Indirect:
          Edge["type"] = "indirect";
          break;
        default:
          Edge["type"] = "unconditional";
          break;
        }
        Edges.push_back(std::move(Edge));
      }
    }
    llvm::json::Object Root;
    Root["name"] = kEVMEntrySymbolName;
    Root["entry"] = vaHex(evm::kEntryPC);
    Root["nodes"] = std::move(Nodes);
    Root["edges"] = std::move(Edges);
    return dupStr(jsonToString(llvm::json::Value(std::move(Root))));
  }

  if (S->PipeResult.SBF) {
    const auto &Program = *S->PipeResult.SBF;
    const sbf::Function *Function = nullptr;
    for (const auto &Candidate : Program.High.Functions)
      if (Candidate.Address == FuncEntry) {
        Function = &Candidate;
        break;
      }
    if (!Function) {
      S->setError("SBF function entry not found");
      return dupStr(std::string("{}"));
    }
    const sbf::FunctionBodyIndex FunctionBodiesIndex(Program);
    const std::vector<size_t> Blocks = FunctionBodiesIndex.blocks(*Function);
    llvm::DenseSet<size_t> FunctionBlocks;
    FunctionBlocks.reserve(Blocks.size());
    for (size_t Block : Blocks)
      FunctionBlocks.insert(Block);
    llvm::DenseSet<size_t> ConditionalSources;
    for (const sbf::CFGEdge &Edge : Program.Low.Edges)
      if (Edge.Kind == sbf::EdgeKind::BranchTaken &&
          FunctionBlocks.contains(Edge.From))
        ConditionalSources.insert(Edge.From);
    llvm::json::Array Nodes;
    llvm::json::Array Edges;
    for (const auto &Block : Program.Low.Blocks) {
      if (!FunctionBlocks.contains(Block.ID))
        continue;
      llvm::json::Object Node;
      Node["id"] = static_cast<int64_t>(Block.ID);
      Node["start"] = vaHex(Program.Low.TextAddress +
                            Block.StartSlot * sbf::kInstructionSize);
      Node["end"] = vaHex(Program.Low.TextAddress +
                          Block.EndSlot * sbf::kInstructionSize);
      Node["insn_count"] =
          static_cast<int64_t>(Block.EndSlot - Block.StartSlot);
      Node["reachable"] = Block.Reachable;
      llvm::json::Array Lines;
      for (size_t Slot = Block.StartSlot; Slot < Block.EndSlot; ++Slot) {
        const auto &Instruction = Program.Low.Instructions[Slot];
        if (!Instruction.IsContinuation)
          Lines.push_back(jsonSafeText(vaHex(Instruction.Address) + ": " +
                                       sbf::formatInstruction(Instruction)));
      }
      Node["disasm"] = std::move(Lines);
      Nodes.push_back(std::move(Node));
    }
    for (const sbf::CFGEdge &ProgramEdge : Program.Low.Edges) {
      if (!FunctionBlocks.contains(ProgramEdge.From) ||
          (ProgramEdge.To && !FunctionBlocks.contains(*ProgramEdge.To)))
        continue;
      llvm::json::Object Edge;
      Edge["from"] = static_cast<int64_t>(ProgramEdge.From);
      if (ProgramEdge.To)
        Edge["to"] = static_cast<int64_t>(*ProgramEdge.To);
      else
        Edge["to"] = nullptr;
      Edge["type"] = sbfCFGEdgeType(ProgramEdge, ConditionalSources);
      Edges.push_back(std::move(Edge));
    }
    llvm::json::Object Root;
    Root["name"] = jsonSafeText(Function->Name);
    Root["entry"] = vaHex(Function->Address);
    Root["nodes"] = std::move(Nodes);
    Root["edges"] = std::move(Edges);
    return dupStr(jsonToString(llvm::json::Value(std::move(Root))));
  }

  const LowFunc *F = S->findLowFunc(FuncEntry);
  if (!F) {
    S->setError("function not found");
    return dupStr(std::string("{}"));
  }

  // Stream in the same sorted key order as a json::Object.
  std::string Buf;
  llvm::raw_string_ostream OS(Buf);
  llvm::json::OStream J(OS);
  const DrawnBlocks Drawn(*F);
  J.object([&] {
    if (F->AnalysisOnly)
      J.attribute("analysis_only", true);
    J.attributeArray("edges", [&] {
      forEachNativeCFGEdge(*F, S->Img.Arch,
                           [&](int From, int To, NativeEdge Kind) {
                             if (Drawn.drawsInside(From, To))
                               return;
                             J.object([&] {
                               J.attribute("from", Drawn.First[From]);
                               J.attribute("to", Drawn.First[To]);
                               J.attribute("type", nativeCFGEdgeType(Kind));
                             });
                           });
    });
    J.attribute("entry", vaHex(F->Entry));
    J.attribute("name", jsonSafeText(F->Name));
    J.attributeArray("nodes", [&] {
      for (const LowBlock &B : F->Blocks) {
        if (Drawn.First[B.Id] != B.Id)
          continue;
        va_t End = B.EndAddr;
        int64_t Count = 0;
        J.object([&] {
          J.attributeArray("disasm", [&] {
            for (int Id = B.Id; Id >= 0; Id = Drawn.Next[Id]) {
              End = F->Blocks[Id].EndAddr;
              Count += emitBlockDisassembly(J, *S, F->Blocks[Id]);
            }
          });
          J.attribute("end", vaHex(End));
          J.attribute("id", B.Id);
          J.attribute("insn_count", Count);
          J.attribute("start", vaHex(B.StartAddr));
        });
      }
    });
  });
  OS.flush();
  return dupStr(Buf);
}

const char *neverd_cfg_dot(neverd_session_t Sess, const char *InputPath,
                           const char *FuncNameOrAddr, int Styled) {
  PipelineRunner R;
  std::string Err;
  auto *S = static_cast<Session *>(Sess);
  if (!R.loadAnalysis(InputPath, Err, S)) {
    if (S)
      S->setError(Err);
    return nullptr;
  }
  PipelineOptions Opts;
  if (S) {
    S->applyAnalysisOptions(Opts);
  }
  if (!R.run(Opts, Err)) {
    if (S)
      S->setError(Err);
    return nullptr;
  }

  if (R.Result.EVM) {
    std::string Buf;
    llvm::raw_string_ostream OS(Buf);
    OS << "digraph cfg {\n"
          "  node [shape=box, fontname=\"Courier\", fontsize=10];\n";
    for (const auto &Block : R.Result.EVM->Low.Blocks)
      OS << "  bb" << Block.StartPC << " [label=\"PC 0x"
         << llvm::utohexstr(Block.StartPC) << "\"];\n";
    for (const auto &Block : R.Result.EVM->Low.Blocks)
      for (const auto &Edge : Block.Successors)
        if (Edge.Target)
          OS << "  bb" << Block.StartPC << " -> bb" << *Edge.Target << ";\n";
    OS << "}\n";
    return dupStr(Buf);
  }

  if (R.Result.SBF) {
    std::string Buf;
    llvm::raw_string_ostream OS(Buf);
    const sbf::Function *Function =
        sbf::findFunction(*R.Result.SBF, FuncNameOrAddr ? FuncNameOrAddr : "");
    if (!Function) {
      if (S)
        S->setError("SBF function not found");
      return nullptr;
    }
    const sbf::FunctionBodyIndex FunctionBodiesIndex(*R.Result.SBF);
    const std::vector<size_t> Blocks = FunctionBodiesIndex.blocks(*Function);
    const std::set<size_t> FunctionBlocks(Blocks.begin(), Blocks.end());
    OS << "digraph cfg {\n";
    if (Styled) {
      OS << "  node [shape=box, fontname=\"Courier\", fontsize=10, "
            "style=filled, fillcolor=\"#252526\", fontcolor=\"#ebebeb\", "
            "color=\"#3c3c3c\"];\n"
            "  edge [color=\"#569cd6\"];\n"
            "  bgcolor=\"#1e1e1e\";\n";
    } else {
      OS << "  node [shape=box, fontname=\"Courier\", fontsize=10];\n";
    }
    for (const auto &Block : R.Result.SBF->Low.Blocks) {
      if (!FunctionBlocks.contains(Block.ID))
        continue;
      OS << "  bb" << Block.ID << " [label=\"BB" << Block.ID << " (slot "
         << Block.StartSlot << ")\"];\n";
    }
    for (const auto &Block : R.Result.SBF->Low.Blocks) {
      if (!FunctionBlocks.contains(Block.ID))
        continue;
      for (size_t Successor : Block.Successors)
        if (FunctionBlocks.contains(Successor))
          OS << "  bb" << Block.ID << " -> bb" << Successor << ";\n";
    }
    OS << "}\n";
    return dupStr(Buf);
  }

  std::string FN(FuncNameOrAddr ? FuncNameOrAddr : "");
  const LowFunc *Target = nullptr;
  va_t TargetAddr = 0;
  bool HasTargetAddr = false;
  llvm::StringRef AddrRef(FN);
  if (!AddrRef.empty() && AddrRef.front() != '-') {
    if (AddrRef.consume_front("0x") || AddrRef.consume_front("0X"))
      HasTargetAddr = !AddrRef.empty();
    else
      HasTargetAddr = true;
    if (HasTargetAddr)
      HasTargetAddr = !AddrRef.getAsInteger(16, TargetAddr);
  }
  for (const auto &F : R.Result.LowFuncs)
    if (F.Name == FN || (HasTargetAddr && F.Entry == TargetAddr)) {
      Target = &F;
      break;
    }
  if (!Target) {
    if (S)
      S->setError("function not found: " + FN);
    return nullptr;
  }

  std::string Buf;
  llvm::raw_string_ostream OS(Buf);
  OS << "digraph cfg {\n";
  if (Styled) {
    OS << "  node [shape=box, fontname=\"Courier\", fontsize=10, "
          "style=filled, fillcolor=\"#252526\", fontcolor=\"#ebebeb\", "
          "color=\"#3c3c3c\"];\n";
    OS << "  edge [color=\"#569cd6\"];\n";
    OS << "  bgcolor=\"#1e1e1e\";\n";
  } else {
    OS << "  node [shape=box, fontname=\"Courier\", fontsize=10];\n";
  }
  const DrawnBlocks Drawn(*Target);
  for (const auto &B : Target->Blocks)
    if (Drawn.First[B.Id] == B.Id)
      OS << "  bb" << B.Id << " [label=\"BB" << B.Id << " (0x"
         << llvm::utohexstr(B.StartAddr) << ")\"];\n";
  forEachNativeCFGEdge(
      *Target, R.Img.Arch, [&](int From, int To, NativeEdge Kind) {
        if (Drawn.drawsInside(From, To))
          return;
        From = Drawn.First[From];
        To = Drawn.First[To];
        const char *Color = Styled ? "\"#569cd6\"" : "blue";
        if (Kind == NativeEdge::Taken)
          Color = Styled ? "\"#4ec9b0\"" : "green";
        if (Kind == NativeEdge::NotTaken)
          Color = Styled ? "\"#f44747\"" : "red";
        OS << "  bb" << From << " -> bb" << To << " [color=" << Color;
        if (Kind == NativeEdge::Exception)
          OS << ",style=dashed,label=\"exception\"";
        OS << "];\n";
      });
  OS << "}\n";
  return dupStr(Buf);
}

// ===--------------------------------------------------------------------===//
// Call graph
// ===--------------------------------------------------------------------===//

const char *neverd_callgraph_json(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  S->clearError();
  if (!S->ensurePipeline())
    return dupStr(kEmptyCallGraphJSON.str());

  std::optional<size_t> SBFEdgeCapacity;
  if (S->PipeResult.SBF) {
    SBFEdgeCapacity =
        sbf::callGraphEdgeCapacity(S->PipeResult.SBF->High.Functions.size());
    if (!SBFEdgeCapacity) {
      S->setError(sbf::kCallGraphNodeBudgetDiagnostic.str());
      return dupStr(kEmptyCallGraphJSON.str());
    }
    if (S->PipeResult.SBF->High.Calls.size() >
        sbf::kCallGraphInputCallSiteBudget) {
      S->setError(sbf::kCallGraphInputBudgetDiagnostic.str());
      return dupStr(kEmptyCallGraphJSON.str());
    }
  }
  if (!S->synchronizeFunctions())
    return dupStr(kEmptyCallGraphJSON.str());

  if (S->PipeResult.SBF) {
    SBFEdgeCapacity = sbf::callGraphEdgeCapacity(S->Functions.size());
    if (!SBFEdgeCapacity) {
      S->setError(sbf::kCallGraphNodeBudgetDiagnostic.str());
      return dupStr(kEmptyCallGraphJSON.str());
    }
  }

  struct CallGraphEdgeRecord {
    va_t Caller = 0;
    va_t Callee = 0;
    llvm::StringRef CallerName;
    llvm::StringRef CalleeName;
  };
  llvm::DenseSet<std::pair<va_t, va_t>> Seen;
  std::vector<CallGraphEdgeRecord> RecoveredEdges;
  JSONTextPool TextPool;
  bool EdgeBudgetExhausted = false;
  const auto AddEdge = [&](va_t Caller, va_t Callee, llvm::StringRef CallerName,
                           llvm::StringRef CalleeName) {
    const std::pair<va_t, va_t> Key = {Caller, Callee};
    if (Seen.contains(Key))
      return true;
    if (SBFEdgeCapacity && Seen.size() == *SBFEdgeCapacity) {
      EdgeBudgetExhausted = true;
      return false;
    }
    Seen.insert(Key);
    RecoveredEdges.push_back({Caller, Callee, TextPool.intern(CallerName),
                              TextPool.intern(CalleeName)});
    return true;
  };

  struct TargetCallSites {
    std::string Name;
    std::vector<size_t> SourceBlocks;
  };
  // Keep this map alive through JSON serialization: recovered edge records
  // refer to its canonical callee names without copying one name per edge.
  std::map<va_t, TargetCallSites> CallsByTarget;
  if (S->PipeResult.SBF && !S->PipeResult.SBF->High.Calls.empty()) {
    const auto &Program = *S->PipeResult.SBF;
    const sbf::FunctionBodyIndex FunctionBodies(Program);
    const auto BlockForSlot = [&](size_t Slot) -> std::optional<size_t> {
      const auto It = std::upper_bound(
          Program.Low.Blocks.begin(), Program.Low.Blocks.end(), Slot,
          [](size_t Candidate, const sbf::BasicBlock &Block) {
            return Candidate < Block.StartSlot;
          });
      if (It == Program.Low.Blocks.begin())
        return std::nullopt;
      const sbf::BasicBlock &Block = *std::prev(It);
      return Slot < Block.EndSlot ? std::optional<size_t>(Block.ID)
                                  : std::nullopt;
    };

    for (const auto &Call : Program.High.Calls) {
      if (Call.Kind != sbf::CallKind::Internal || !Call.TargetSlot)
        continue;
      const std::optional<size_t> BlockID = BlockForSlot(Call.SourceSlot);
      if (!BlockID)
        continue;
      const va_t Target =
          Program.Low.TextAddress + *Call.TargetSlot * sbf::kInstructionSize;
      auto TargetIt = CallsByTarget.find(Target);
      if (TargetIt == CallsByTarget.end()) {
        if (CallsByTarget.size() == sbf::kCallGraphTargetGroupBudget) {
          S->setError(sbf::kCallGraphInputBudgetDiagnostic.str());
          return dupStr(kEmptyCallGraphJSON.str());
        }
        TargetIt = CallsByTarget.try_emplace(Target).first;
      }
      TargetCallSites &Sites = TargetIt->second;
      if (Sites.Name.empty())
        Sites.Name = Call.Name;
      Sites.SourceBlocks.push_back(*BlockID);
    }

    std::vector<sbf::FunctionBodyIndex::BlockGroupQuery> Queries;
    std::vector<const TargetCallSites *> SitesByGroup;
    std::vector<va_t> TargetsByGroup;
    Queries.reserve(CallsByTarget.size());
    SitesByGroup.reserve(CallsByTarget.size());
    TargetsByGroup.reserve(CallsByTarget.size());
    for (const auto &[Target, Sites] : CallsByTarget) {
      Queries.push_back({Sites.SourceBlocks});
      SitesByGroup.push_back(&Sites);
      TargetsByGroup.push_back(Target);
    }

    const sbf::FunctionBodyIndex::BlockGroupFunctionBatch Callers =
        FunctionBodies.functionsForBlockGroups(
            Queries, sbf::kCallGraphProvenanceBlockVisitBudget,
            *SBFEdgeCapacity);
    if (!Callers.complete()) {
      S->setError((Callers.VisitBudgetExhausted
                       ? sbf::kCallGraphProvenanceBudgetDiagnostic
                       : sbf::kCallGraphEdgeBudgetDiagnostic)
                      .str());
      return dupStr(kEmptyCallGraphJSON.str());
    }

    for (size_t GroupID = 0; GroupID < Queries.size(); ++GroupID) {
      const va_t Target = TargetsByGroup[GroupID];
      const TargetCallSites &Sites = *SitesByGroup[GroupID];
      for (size_t FunctionID : Callers.functionsForGroup(GroupID)) {
        if (FunctionID >= Program.High.Functions.size())
          continue;
        const sbf::Function &Caller = Program.High.Functions[FunctionID];
        if (!AddEdge(Caller.Address, Target, Caller.Name, Sites.Name)) {
          S->setError(sbf::kCallGraphEdgeBudgetDiagnostic.str());
          return dupStr(kEmptyCallGraphJSON.str());
        }
      }
    }
  }

  std::map<va_t, std::string> FuncNames;
  for (const auto &F : S->Functions)
    FuncNames[F.Entry] = F.Name;
  for (const auto &LF : S->PipeResult.LowFuncs) {
    for (const auto &B : LF.Blocks) {
      for (const auto &Op : B.Ops) {
        if (Op.Opcode != NdOp::CALL)
          continue;
        if (Op.NumInputs < 1 || !Op.Inputs[0].isConst())
          continue;
        va_t Tgt = Op.Inputs[0].Offset;
        const auto Callee = FuncNames.find(Tgt);
        if (Callee == FuncNames.end())
          continue;
        if (!AddEdge(LF.Entry, Tgt, LF.Name, Callee->second))
          break;
      }
      if (EdgeBudgetExhausted)
        break;
    }
    if (EdgeBudgetExhausted)
      break;
  }
  if (EdgeBudgetExhausted) {
    S->setError(sbf::kCallGraphEdgeBudgetDiagnostic.str());
    return dupStr(kEmptyCallGraphJSON.str());
  }

  std::vector<llvm::StringRef> FunctionJSONNames;
  FunctionJSONNames.reserve(S->Functions.size());
  for (const auto &Function : S->Functions)
    FunctionJSONNames.push_back(TextPool.intern(Function.Name));
  std::vector<llvm::json::Value> Identities;
  std::map<va_t, std::string> DisplayNames;
  if (S->Img.Arch != Arch::SBF && S->Img.Arch != Arch::EVM)
    for (const auto &Function : S->Functions) {
      auto Identity = S->functionIdentity(Function.Entry);
      if (auto Name = Identity.getString("display_name"))
        DisplayNames.emplace(Function.Entry, Name->str());
      Identities.push_back(std::move(Identity));
    }

  // One canonical streaming serializer is used first as an exact escaped-byte
  // counter and then for the committed document. This counts fixed syntax,
  // addresses, integers, and repaired names exactly as they appear on the
  // wire, without materializing JSON nodes before the byte gate.
  const auto WriteCallGraphJSON = [&](llvm::raw_ostream &OS,
                                      auto &&CanContinue) {
    llvm::json::OStream JSON(OS);
    JSON.object([&] {
      JSON.attributeArray("nodes", [&] {
        for (size_t FunctionID = 0; FunctionID < S->Functions.size();
             ++FunctionID) {
          if (!CanContinue())
            break;
          const auto &Function = S->Functions[FunctionID];
          JSON.object([&] {
            JSON.attribute("name", FunctionJSONNames[FunctionID]);
            JSON.attribute("addr", vaHex(Function.Entry));
            JSON.attribute("size", static_cast<int64_t>(Function.Size));
            if (!Identities.empty()) {
              JSON.attribute("display_name", DisplayNames[Function.Entry]);
              JSON.attribute("identity", Identities[FunctionID]);
            }
          });
        }
      });
      JSON.attributeArray("edges", [&] {
        for (const CallGraphEdgeRecord &Recovered : RecoveredEdges) {
          if (!CanContinue())
            break;
          JSON.object([&] {
            JSON.attribute("caller", vaHex(Recovered.Caller));
            JSON.attribute("callee", vaHex(Recovered.Callee));
            JSON.attribute("caller_name", Recovered.CallerName);
            JSON.attribute("callee_name", Recovered.CalleeName);
            if (const auto At = DisplayNames.find(Recovered.Caller);
                At != DisplayNames.end())
              JSON.attribute("caller_display_name", At->second);
            if (const auto At = DisplayNames.find(Recovered.Callee);
                At != DisplayNames.end())
              JSON.attribute("callee_display_name", At->second);
          });
        }
      });
    });
  };

  if (S->PipeResult.SBF) {
    LimitedJSONByteStream Counter(sbf::kCallGraphOutputByteBudget);
    WriteCallGraphJSON(Counter, [&] { return !Counter.exceeded(); });
    if (Counter.exceeded()) {
      S->setError(sbf::kCallGraphByteBudgetDiagnostic.str());
      return dupStr(kEmptyCallGraphJSON.str());
    }

    std::string Serialized;
    Serialized.reserve(Counter.consumed());
    llvm::raw_string_ostream OS(Serialized);
    WriteCallGraphJSON(OS, [] { return true; });
    OS.flush();
    return dupStr(Serialized);
  }

  std::string Serialized;
  llvm::raw_string_ostream OS(Serialized);
  WriteCallGraphJSON(OS, [] { return true; });
  OS.flush();
  return dupStr(Serialized);
}

//===- WasmAnalysis.cpp - WebAssembly call and value evidence -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/pipeline/WasmAnalysis.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"

#include <utility>
#include <vector>

namespace neverd::wasm {
namespace {

llvm::Error failure(const llvm::Twine &Why) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(), Why);
}

void skipped(AnalysisCoverage &Stats, uint32_t F, llvm::Error Error) {
  if (!Stats.Skipped++) {
    Stats.FirstSkipped = F;
    Stats.Diagnostic = llvm::toString(std::move(Error));
  } else
    llvm::consumeError(std::move(Error));
}

// Validation's polymorphic stack flag is local to a frame. Opening a block
// after a return can reset it. Follow the structured successors instead.
// A loop backedge does not expose new sites. The summary checks its input
// bindings separately. Catch handlers are alternatives, never fallthrough.
template <class Visitor>
llvm::Error walk(const FunctionCode &Body, Visitor Visit,
                 llvm::function_ref<bool()> Cancelled) {
  const auto &Ops = Body.Instructions;
  std::vector<bool> Incoming(Ops.size());
  bool Live = true;
  for (size_t K = 1; K < Ops.size(); ++K) {
    if (Cancelled())
      return failure("WASM inspection cancelled");
    const bool Fallthrough = Live;
    Live |= Incoming[K];
    if (!Live)
      continue;
    const auto &I = Ops[K];
    bool Exits = false;
    auto branch = [&](uint32_t B) {
      if (!B)
        Exits = true;
      else if (Ops[B].Code != 0x03)
        Incoming[Ops[B].End + 1] = true;
    };
    switch (I.Code) {
    case 0x04: // if
      Incoming[(I.Else ? I.Else : I.End) + 1] = true;
      break;
    case 0x06: // try
      for (auto T : I.Targets)
        Incoming[T + 1] = true;
      break;
    case 0x05: // else
    case 0x07: // catch
    case 0x19: // catch_all
      branch(I.Block);
      Live = false;
      break;
    case 0x0c: // br
    case 0x0d: // br_if
      branch(I.Block);
      Live = I.Code == 0x0d;
      break;
    case 0x0e: // br_table
      for (auto T : I.Targets)
        branch(T);
      Live = false;
      break;
    case 0x0b: // end
      Exits = !I.Block;
      break;
    case 0x0f: // return
      Exits = true;
      [[fallthrough]];
    case 0x00: // unreachable
    case 0x08: // throw
    case 0x09: // rethrow
      Live = false;
      break;
    }
    if (auto E = Visit(K, Fallthrough, Exits))
      return E;
  }
  return llvm::Error::success();
}

} // namespace

llvm::Expected<CallSearch>
searchCalls(const Module &M, llvm::ArrayRef<uint8_t> File, uint32_t Source,
            std::optional<uint32_t> Target, unsigned MaxDepth,
            llvm::function_ref<void(DirectCall)> Emit,
            llvm::function_ref<bool()> Cancelled) {
  if (Source >= M.functionCount() || (Target && *Target >= M.functionCount()))
    return failure("invalid WebAssembly function index");
  CallSearch Search;
  auto &Stats = Search.Coverage;
  llvm::DenseMap<uint32_t, DirectCall> Prev;
  std::vector<uint32_t> Pending;
  if (Target) {
    Prev.try_emplace(Source, DirectCall{Source, Source, 0});
    Pending.push_back(Source);
  }
  auto scan = [&](uint32_t F, unsigned Depth) -> llvm::Error {
    if (Cancelled())
      return failure("WASM inspection cancelled");
    if (F < M.ImportedFunctions)
      return llvm::Error::success();
    auto Body = readFunctionCode(M, File, F);
    if (!Body) {
      if (Target && F == Source)
        return Body.takeError();
      skipped(Stats, F, Body.takeError());
      return llvm::Error::success();
    }
    ++Stats.Bodies;
    return walk(
        *Body,
        [&](size_t K, bool, bool) {
          const auto &I = Body->Instructions[K];
          if (I.Code == 0x11)
            ++Stats.Indirect;
          if (I.Code == 0x10) {
            DirectCall Edge{F, I.Index, I.Offset};
            if (!Target) {
              if (I.Index == Source)
                Emit(Edge);
            } else if (Prev.try_emplace(I.Index, Edge).second) {
              if (I.Index != *Target && I.Index >= M.ImportedFunctions) {
                if (Depth + 1 < MaxDepth)
                  Pending.push_back(I.Index);
                else
                  ++Stats.DepthLimited;
              }
            }
          }
          return llvm::Error::success();
        },
        Cancelled);
  };
  if (!Target) {
    for (uint32_t F = M.ImportedFunctions; F < M.functionCount(); ++F)
      if (auto E = scan(F, 0))
        return std::move(E);
    return Search;
  }
  size_t Next = 0;
  for (unsigned Depth = 0; Next < Pending.size() && !Prev.count(*Target);
       ++Depth) {
    const size_t End = Pending.size();
    while (Next < End && !Prev.count(*Target))
      if (auto E = scan(Pending[Next++], Depth))
        return std::move(E);
  }
  if (Prev.count(*Target)) {
    Search.Found = true;
    std::vector<DirectCall> Path;
    for (auto F = *Target; F != Source; F = Path.back().Caller)
      Path.push_back(Prev.find(F)->second);
    for (const auto &Edge : llvm::reverse(Path))
      Emit(Edge);
  }
  return Search;
}

} // namespace neverd::wasm

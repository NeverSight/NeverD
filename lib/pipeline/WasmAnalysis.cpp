//===- WasmAnalysis.cpp - WebAssembly call and value evidence -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/pipeline/WasmAnalysis.h"

#include "neverd/pipeline/Limits.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <deque>
#include <memory>
#include <utility>
#include <vector>

namespace neverd::wasm {
namespace {

using namespace limits::pipeline;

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

namespace {

using Value = const Origin *;
using Values = std::vector<Value>;

// Summaries name values by local slot number. Slot zero is unknown and
// the next slots are parameters. Copies need no steps. Loads, calls and
// joins are instantiated afresh so two activations never share mutable
// reads or conclusions that depend on actual arguments.
using Slot = uint32_t;
using Slots = std::vector<Slot>;
struct Step {
  enum Kind { Evaluate, Merge, LoopInput, Exit };
  Kind Action;
  uint32_t PC;
  Slot Output;
  llvm::SmallVector<Slot, 3> Inputs;
};

struct Summary {
  FunctionCode Body;
  std::vector<Step> Steps;
  Slot Next = 1;
  size_t Cost = 1;
};

struct State {
  Slots Locals;
  Slots Tail;
};

struct Builder {
  const Module &M;
  Summary &S;
  Slots Stack, Locals;
  const std::vector<Instruction> &Ops;
  // Keep only the incoming values above the enclosing frame's prefix.
  llvm::DenseMap<uint32_t, State> Pending;
  struct Loop {
    std::vector<std::pair<uint32_t, size_t>> Written;
    std::vector<size_t> Params;
  };
  llvm::DenseMap<uint32_t, Loop> Loops;
  size_t Work = 0;

  Builder(const Module &M, Summary &S)
      : M(M), S(S), Locals(S.Body.Locals.size()), Ops(S.Body.Instructions) {
    const auto Arity = M.functionType(S.Body.Function)->Params.size();
    for (size_t N = 0; N < Arity; ++N)
      Locals[N] = S.Next++;
    Work = Locals.size();
  }

  Slot add(Step::Kind Action, uint32_t PC, llvm::ArrayRef<Slot> Inputs,
           unsigned Count = 1) {
    const auto First = S.Next;
    S.Next += Count;
    S.Cost += std::max(1u, Count);
    if (Action == Step::Exit ||
        (Action == Step::Evaluate &&
         (Ops[PC].Code == 0x10 || Ops[PC].Code == 0x11)))
      S.Cost += Inputs.size();
    S.Steps.push_back({Action, PC, First, {Inputs.begin(), Inputs.end()}});
    return First;
  }

  void merge(Slots &Into, llvm::ArrayRef<Slot> Other) {
    for (size_t N = 0; N < Into.size(); ++N) {
      auto &V = Into[N];
      if (V != Other[N])
        V = V && Other[N] ? add(Step::Merge, 0, {V, Other[N]}) : 0;
    }
  }

  // Only reachable predecessors participate. A branch discards any extra
  // values between the carried results and the target's stack prefix.
  void arrive(uint32_t Dest, llvm::ArrayRef<Slot> Tail) {
    Work += Locals.size() + Tail.size();
    if (Work > kWasmFlowWork)
      return;
    auto [It, First] = Pending.try_emplace(Dest);
    if (First) {
      It->second.Locals = Locals;
      It->second.Tail.assign(Tail.begin(), Tail.end());
    } else {
      merge(It->second.Locals, Locals);
      merge(It->second.Tail, Tail);
    }
  }

  void enterLoop(uint32_t K) {
    const auto &I = Ops[K];
    Work += I.End - K + I.Type.Params.size();
    if (Work > kWasmFlowWork)
      return;
    auto &L = Loops[K];
    // A backedge can only change a written local or a loop parameter.
    // Start with its entry value and revoke it on any disagreeing edge.
    const auto First = S.Next;
    for (uint32_t N = K + 1; N < I.End; ++N) {
      if (Ops[N].Code != 0x21 && Ops[N].Code != 0x22)
        continue;
      const auto J = Ops[N].Index;
      if (!Locals[J])
        continue;
      const auto Prev = Locals[J];
      if (Prev >= First)
        continue;
      L.Written.emplace_back(J, S.Steps.size());
      Locals[J] = add(Step::LoopInput, K, {Prev});
    }
    for (size_t N = Stack.size() - I.Type.Params.size(); N < Stack.size();
         ++N) {
      L.Params.push_back(S.Steps.size());
      Stack[N] = add(Step::LoopInput, K, {Stack[N]});
    }
  }

  void branch(uint32_t B) {
    if (!B)
      return;
    const auto &Open = Ops[B];
    if (Open.Code != 0x03) {
      arrive(Open.End + 1,
             llvm::ArrayRef<Slot>(Stack).take_back(Open.Type.Results.size()));
      return;
    }
    const auto &L = Loops.find(B)->second;
    Work += L.Written.size() + L.Params.size();
    if (Work > kWasmFlowWork)
      return;
    const auto check = [&](size_t StepIndex, Slot Id) {
      auto &Input = S.Steps[StepIndex];
      if (Id != Input.Output && Id != Input.Inputs.front())
        Input.Inputs.front() = 0;
    };
    for (auto [J, Index] : L.Written)
      check(Index, Locals[J]);
    for (size_t N = 0; N < L.Params.size(); ++N)
      check(L.Params[N], Stack[Stack.size() - L.Params.size() + N]);
  }

  llvm::Error visit(uint32_t K, bool Fallthrough, bool Exits) {
    const auto &I = Ops[K];
    if (auto It = Pending.find(K); It != Pending.end()) {
      auto &State = It->second;
      const auto Prefix = I.Height - State.Tail.size();
      if (Fallthrough) {
        merge(State.Locals, Locals);
        merge(State.Tail, llvm::ArrayRef<Slot>(Stack).drop_front(Prefix));
      }
      Locals = std::move(State.Locals);
      Stack.resize(Prefix);
      Stack.insert(Stack.end(), State.Tail.begin(), State.Tail.end());
      Pending.erase(It);
    }
    if (I.Code == 0x04 || I.Code == 0x0d || I.Code == 0x0e)
      Stack.pop_back();
    if (Exits) {
      const auto Arity = Ops[0].Type.Results.size();
      if (Arity) {
        Work += Arity;
        add(Step::Exit, K, llvm::ArrayRef<Slot>(Stack).take_back(Arity), 0);
      }
    }
    switch (I.Code) {
    case 0x03:
      enterLoop(K);
      break;
    case 0x04:
      arrive((I.Else ? I.Else : I.End) + 1,
             llvm::ArrayRef<Slot>(Stack).take_back(I.Type.Params.size()));
      break;
    case 0x06: { // Handlers can see a partial try, with a new payload.
      if (I.Targets.empty())
        break;
      const size_t Base = I.Height - I.Type.Params.size();
      Work += I.Targets.front() - K + Locals.size();
      if (Work > kWasmFlowWork)
        break;
      auto Saved = Locals;
      for (auto N = K + 1; N < I.Targets.front(); ++N)
        if (Ops[N].Code == 0x21 || Ops[N].Code == 0x22)
          Locals[Ops[N].Index] = 0;
      for (auto T : I.Targets) {
        arrive(T + 1, Slots(Ops[T + 1].Height - Base));
        if (Work > kWasmFlowWork)
          break;
      }
      Locals = std::move(Saved);
      break;
    }
    case 0x05:
    case 0x07:
    case 0x19:
    case 0x0c:
    case 0x0d:
      branch(I.Block);
      break;
    case 0x0e:
      for (auto B : I.Targets) {
        branch(B);
        if (Work > kWasmFlowWork)
          break;
      }
      break;
    case 0x20:
      Stack.push_back(Locals[I.Index]);
      break;
    case 0x21:
    case 0x22:
      Locals[I.Index] = Stack.back();
      if (I.Code == 0x21)
        Stack.pop_back();
      break;
    default: {
      if (I.Code < 0x10 || I.Code == 0x18)
        break;
      const bool Call = I.Code == 0x10 || I.Code == 0x11;
      const auto Count =
          Call ? (I.Code == 0x10 ? *M.functionType(I.Index) : M.Types[I.Index])
                     .Results.size()
               : size_t(I.PushesValue);
      const auto Prefix = Ops[K + 1].Height - Count;
      const auto Inputs = llvm::ArrayRef<Slot>(Stack).drop_front(Prefix);
      if (Call)
        Work += Count + Inputs.size();
      if (Count || Call || I.AccessBytes) {
        const auto Id = add(Step::Evaluate, K, Inputs, unsigned(Count));
        Stack.resize(Prefix);
        for (unsigned J = 0; J < Count; ++J)
          Stack.push_back(Id + J);
      } else
        Stack.resize(Prefix);
      break;
    }
    }
    if (Work > kWasmFlowWork)
      return failure("WASM flow frame exceeds work budget");
    return llvm::Error::success();
  }
};

struct Tracer {
  const Module &M;
  llvm::ArrayRef<uint8_t> File;
  unsigned MaxDepth;
  llvm::function_ref<void(const FlowEvent &)> Emit;
  llvm::function_ref<bool()> Cancelled;
  bool Reuse;
  AnalysisCoverage Stats;
  VMInstructionBudget Budget{kWasmFlowWork};
  size_t Replay = kWasmFlowWork;
  std::deque<Origin> Nodes;
  std::vector<uint32_t> Active;
  std::vector<uint64_t> Via;
  llvm::DenseMap<uint32_t, std::unique_ptr<Summary>> Plans{};

  llvm::Expected<std::unique_ptr<Summary>> summarize(uint32_t F) {
    auto Body = readFunctionCode(M, File, F, &Budget);
    if (!Body)
      return Body.takeError();
    auto Plan = std::make_unique<Summary>();
    Plan->Body = std::move(*Body);
    Builder Build(M, *Plan);
    if (auto E = walk(
            Plan->Body,
            [&](size_t K, bool Fallthrough, bool Exits) {
              return Build.visit(uint32_t(K), Fallthrough, Exits);
            },
            Cancelled)) {
      Budget.Exceeded = Build.Work > kWasmFlowWork;
      return std::move(E);
    }
    if (Plan->Body.Locals.size() > Budget.Remaining) {
      Budget.Exceeded = true;
      return failure("WASM flow locals exceed work budget");
    }
    Budget.Remaining -= Plan->Body.Locals.size();
    ++Stats.SummariesBuilt;
    return std::move(Plan);
  }

  Value define(Origin::Kind Source, const Instruction &I, uint32_t Index = 0,
               Value Base = nullptr, uint64_t Immediate = 0) {
    if (Base && Base->Steps >= kWasmOriginSteps) {
      Source = Origin::Truncated;
      Base = nullptr;
    }
    return &Nodes.emplace_back(Origin{Source, Active.back(), Index, I.Offset,
                                      Immediate, I.Code, Base,
                                      Base ? Base->Steps + 1 : 0});
  }

  // Equal bits can be known across a join without attributing them
  // to one predecessor. Mutable reads must share a single definition.
  Value common(Value A, Value B) {
    if (A == B)
      return A;
    if (A && B && A->Source == Origin::Integer &&
        B->Source == Origin::Integer && A->Immediate == B->Immediate)
      return &Nodes.emplace_back(
          Origin{Origin::Integer, Active.back(), 0, 0, A->Immediate, 0});
    return nullptr;
  }

  llvm::Expected<Values> run(const Summary &Plan, llvm::ArrayRef<Value> Args);
  llvm::Error call(const Instruction &I, llvm::ArrayRef<Value> Inputs,
                   Values &Bound, Slot Output);
};

llvm::Error Tracer::call(const Instruction &I, llvm::ArrayRef<Value> Inputs,
                         Values &Bound, Slot Output) {
  const bool Indirect = I.Code == 0x11;
  const auto &Type = Indirect ? M.Types[I.Index] : *M.functionType(I.Index);
  const auto Count = Type.Params.size();
  const auto Results = Type.Results.size();
  auto Args = Inputs.take_front(Count);
  const auto F = Active.back();
  llvm::StringRef Reason;
  const Summary *Child = nullptr;
  std::unique_ptr<Summary> Uncached;
  if (Indirect) {
    ++Stats.Indirect;
    Reason = "runtime";
  } else if (I.Index < M.ImportedFunctions) {
    ++Stats.Imports;
    Reason = "import";
  } else if (llvm::is_contained(Active, I.Index)) {
    ++Stats.Recursive;
    Reason = "recursive";
  } else if (Via.size() >= MaxDepth) {
    ++Stats.DepthLimited;
    Reason = "depth_limit";
  } else {
    const auto It = Plans.find(I.Index);
    const bool Hit = It != Plans.end();
    if (Hit) {
      Child = It->second.get();
    } else if (!Budget.Exceeded) {
      auto Built = summarize(I.Index);
      if (!Built) {
        if (Cancelled())
          return Built.takeError();
        if (Budget.Exceeded)
          llvm::consumeError(Built.takeError());
        else {
          skipped(Stats, I.Index, Built.takeError());
          Reason = "unsupported";
        }
      } else {
        Child = Built->get();
        if (Reuse && Child->Cost <= Replay)
          Plans.try_emplace(I.Index, std::move(*Built));
        else
          Uncached = std::move(*Built);
      }
    }
    // Even a hit pays for the complete replay. Reserve it before entering
    // the child, so the caller always finishes its own evidence.
    if (Child && Child->Cost <= Replay) {
      Replay -= Child->Cost;
      Stats.SummaryHits += Hit;
      Reason = "expanded";
    } else if (Reason.empty()) {
      Child = nullptr;
      Stats.WorkLimited = true;
      Reason = "work_limit";
    }
  }
  Emit({FlowEvent::Call, F, I, Via, Indirect ? Inputs.back() : nullptr, 0,
        nullptr, nullptr, Reason});
  for (uint32_t N = 0; N < Count; ++N)
    Emit({FlowEvent::Argument, F, I, Via, Args[N], N});
  Values Returned(Results);
  if (Child) {
    Via.push_back(I.Offset);
    auto Return = run(*Child, Args);
    Via.pop_back();
    if (!Return)
      return Return.takeError();
    Returned = std::move(*Return);
  }
  for (uint32_t N = 0; N < Results; ++N) {
    auto V = Returned[N] ? Returned[N] : define(Origin::CallResult, I, N);
    Emit({FlowEvent::Result, F, I, Via, V, N});
    Bound[Output + N] = V;
  }
  return llvm::Error::success();
}

llvm::Expected<Values> Tracer::run(const Summary &Plan,
                                   llvm::ArrayRef<Value> Args) {
  const auto F = Plan.Body.Function;
  ++Stats.Bodies;
  Active.push_back(F);
  Values Bound(Plan.Next);
  std::copy(Args.begin(), Args.end(), Bound.begin() + 1);
  Values Returns(M.functionType(F)->Results.size());
  bool SawReturn = false;
  llvm::SmallVector<Value, 4> Inputs;
  for (const auto &S : Plan.Steps) {
    if (Cancelled())
      return failure("WASM inspection cancelled");
    const auto &I = Plan.Body.Instructions[S.PC];
    Inputs.clear();
    for (auto Id : S.Inputs)
      Inputs.push_back(Bound[Id]);
    if (S.Action == Step::Exit) {
      for (uint32_t N = 0; N < Inputs.size(); ++N) {
        Emit({FlowEvent::Return, F, I, Via, Inputs[N], N});
        Returns[N] = SawReturn ? common(Returns[N], Inputs[N]) : Inputs[N];
      }
      SawReturn = true;
      continue;
    }
    if (S.Action == Step::Merge || S.Action == Step::LoopInput) {
      Bound[S.Output] =
          S.Action == Step::Merge ? common(Inputs[0], Inputs[1]) : Inputs[0];
      continue;
    }
    if (I.Code == 0x10 || I.Code == 0x11) {
      if (auto E = call(I, Inputs, Bound, S.Output))
        return std::move(E);
      continue;
    }
    Value Out = nullptr;
    if (I.AccessBytes) {
      Emit({FlowEvent::Access, F, I, Via, Inputs.front(), 0,
            !I.PushesValue || I.isAtomicRMW() ? Inputs.back() : nullptr,
            I.Atomic == AtomicOp::CompareExchange ? Inputs[1] : nullptr});
      if (I.PushesValue)
        Out = define(Origin::Load, I, I.Index, Inputs.front(), I.Constant);
    } else {
      switch (I.Code) {
      case 0x23:
        Out = define(Origin::Global, I, I.Index);
        break;
      case 0x41:
      case 0x42:
        Out = define(Origin::Integer, I, 0, nullptr, I.Constant);
        break;
      case 0x1b:
      case 0x1c:
        if (Inputs[2] && Inputs[2]->Source == Origin::Integer)
          Out = Inputs[Inputs[2]->Immediate ? 0 : 1];
        else
          Out = common(Inputs[0], Inputs[1]);
        break;
      default:
        if (!I.PushesValue)
          break;
        // Preserve integer transformations as operations. Only the add and
        // subtract of two known bit patterns are folded, modulo their width.
        if ((I.Code >= 0x6a && I.Code <= 0x78) ||
            (I.Code >= 0x7c && I.Code <= 0x8a)) {
          const auto A = Inputs[0], B = Inputs[1];
          const bool Left = A && A->Source == Origin::Integer;
          const bool Right = B && B->Source == Origin::Integer;
          const bool Add = I.Code == 0x6a || I.Code == 0x7c;
          if (Left && Right && (Add || I.Code == 0x6b || I.Code == 0x7d)) {
            const auto V =
                Add ? A->Immediate + B->Immediate : A->Immediate - B->Immediate;
            Out = define(Origin::Integer, I, 0, nullptr,
                         I.Operand == ValueType::I32 ? uint32_t(V) : V);
          } else if (Right || Left) {
            Out = define(Origin::Transform, I, Right ? 1 : 0, Right ? A : B,
                         (Right ? B : A)->Immediate);
          }
        }
        if (!Out) {
          Out = define(Origin::Computed, I);
          for (uint32_t N = 0; N < Inputs.size(); ++N)
            Emit({FlowEvent::Operand, F, I, Via, Inputs[N], N});
        }
        break;
      }
    }
    if (I.PushesValue)
      Bound[S.Output] = Out;
  }
  Active.pop_back();
  return Returns;
}

} // namespace

llvm::Expected<AnalysisCoverage>
traceValues(const Module &M, llvm::ArrayRef<uint8_t> File, uint32_t Root,
            unsigned MaxDepth, llvm::function_ref<void(const FlowEvent &)> Emit,
            llvm::function_ref<bool()> Cancelled, bool Reuse) {
  Tracer T{M, File, MaxDepth, Emit, Cancelled, Reuse};
  auto Plan = T.summarize(Root);
  if (!Plan)
    return Plan.takeError();
  if ((*Plan)->Cost > T.Replay)
    return failure("WASM flow root exceeds replay budget");
  T.Replay -= (*Plan)->Cost;
  Values Args;
  for (uint32_t N = 0; N < M.functionType(Root)->Params.size(); ++N)
    Args.push_back(
        &T.Nodes.emplace_back(Origin{Origin::Parameter, Root, N, 0, 0, 0}));
  auto Result = T.run(**Plan, Args);
  if (!Result)
    return Result.takeError();
  return T.Stats;
}

} // namespace neverd::wasm

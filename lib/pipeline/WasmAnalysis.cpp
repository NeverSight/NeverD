//===- WasmAnalysis.cpp - WebAssembly call and value evidence -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/pipeline/WasmAnalysis.h"

#include "neverd/ir/UnsignedBounds.h"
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

uint32_t scaleOf(const Origin *V) {
  if (!V || V->Source != Origin::Transform)
    return 0;
  if (V->Code == 0x74 && V->Index == 1) // i32.shl
    return uint32_t(1) << (V->Immediate & 31);
  if (V->Code == 0x6c) // i32.mul
    return uint32_t(V->Immediate);
  return 0;
}

using Value = const Origin *;
struct Fact {
  Value Node = nullptr;
  uint32_t Max = UINT32_MAX;
};
using Values = std::vector<Fact>;

// A restrictive edge can only be used for the very same SSA operand.
// Swapping sides and negating an i32 comparison are exact at its width.
Opcode invert(Opcode C) {
  switch (C) {
  case 0x46:
    return 0x47;
  case 0x47:
    return 0x46;
  case 0x48:
    return 0x4e;
  case 0x49:
    return 0x4f;
  case 0x4a:
    return 0x4c;
  case 0x4b:
    return 0x4d;
  case 0x4c:
    return 0x4a;
  case 0x4d:
    return 0x4b;
  case 0x4e:
    return 0x48;
  case 0x4f:
    return 0x49;
  default:
    return 0;
  }
}

Opcode swapSides(Opcode C) {
  if (C >= 0x48 && C <= 0x4f)
    return C ^ 2;
  return C;
}

uint32_t constrainedUpper(Opcode C, uint32_t Left, uint32_t Right) {
  switch (C) {
  case 0x46: // eq
    return std::min(Left, Right);
  case 0x48: // lt_s
  case 0x4c: // le_s
    if (Left > INT32_MAX || Right > INT32_MAX)
      return Left;
    [[fallthrough]];
  case 0x49: // lt_u
  case 0x4d: // le_u
    return std::min(Left, Right - unsigned(C == 0x48 || C == 0x49));
  default:
    return Left;
  }
}

uint32_t resultUpper(Opcode C, llvm::ArrayRef<Fact> Args) {
  if (C >= 0x45 && C <= 0x66)
    return 1; // comparisons
  if (C == 0x67 || C == 0x68 || C == 0x69)
    return 32;
  if (Args.size() != 2)
    return UINT32_MAX;
  const auto A = Args[0].Max, B = Args[1].Max;
  const auto *R = Args[1].Node;
  const bool Literal = R && R->Source == Origin::Integer;
  NdOp Op;
  switch (C) {
  case 0x6a:
    Op = NdOp::INT_ADD;
    break;
  case 0x6c:
    Op = NdOp::INT_MULT;
    break;
  case 0x71:
    Op = NdOp::INT_AND;
    break;
  case 0x72:
    Op = NdOp::INT_OR;
    break;
  case 0x73:
    Op = NdOp::INT_XOR;
    break;
  case 0x6e: // div_u: zero traps
    return Literal && R->Immediate ? A / uint32_t(R->Immediate) : A;
  case 0x70: // rem_u: every non-trapping result is below its divisor
    return B ? std::min(A, B - 1) : UINT32_MAX;
  case 0x74:
  case 0x76:
    if (!Literal)
      return C == 0x76 ? A : UINT32_MAX;
    Op = C == 0x74 ? NdOp::INT_LEFT : NdOp::INT_RIGHT;
    return uint32_t(
        *unsignedBinaryUpperBound(Op, A, R->Immediate & 31, UINT32_MAX));
  default:
    return UINT32_MAX;
  }
  return uint32_t(*unsignedBinaryUpperBound(Op, A, B, UINT32_MAX));
}

// Summaries name values by local slot number. Slot zero is unknown and
// the next slots are parameters. Copies need no steps. Loads, calls and
// joins are instantiated afresh so two activations never share mutable
// reads or conclusions that depend on actual arguments.
using Slot = uint32_t;
using Slots = std::vector<Slot>;
struct Step {
  enum Kind {
    Evaluate,
    Merge,
    LoopInput,
    LoopVarying,
    AssumeTrue,
    AssumeFalse,
    Reset,
    Exit
  };
  Kind Action;
  uint32_t PC;
  Slot Output;
  llvm::SmallVector<Slot, 3> Inputs;
  uint32_t BackedgeMax = 0;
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
  Slot Test = 0;
  bool Truth = false;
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
  std::vector<uint32_t> Producers;
  bool Guarded = false;

  Builder(const Module &M, Summary &S)
      : M(M), S(S), Locals(S.Body.Locals.size()), Ops(S.Body.Instructions) {
    const auto Arity = M.functionType(S.Body.Function)->Params.size();
    for (size_t N = 0; N < Arity; ++N)
      Locals[N] = S.Next++;
    Work = Locals.size();
    Producers.resize(S.Next, UINT32_MAX);
  }

  Slot add(Step::Kind Action, uint32_t PC, llvm::ArrayRef<Slot> Inputs,
           unsigned Count = 1) {
    const auto First = S.Next;
    S.Next += Count;
    Producers.insert(Producers.end(), Count, uint32_t(S.Steps.size()));
    S.Cost += std::max(1u, Count);
    if (Action == Step::Exit ||
        (Action == Step::Evaluate &&
         (Ops[PC].Code == 0x10 || Ops[PC].Code == 0x11)))
      S.Cost += Inputs.size();
    S.Steps.push_back({Action, PC, First, {Inputs.begin(), Inputs.end()}});
    return First;
  }

  const Step *producer(Slot Id) const {
    return Id && Producers[Id] != UINT32_MAX ? &S.Steps[Producers[Id]]
                                             : nullptr;
  }

  std::optional<uint32_t> literal(Slot Id) const {
    const auto *P = producer(Id);
    if (P && P->Action == Step::Evaluate && Ops[P->PC].Code == 0x41)
      return uint32_t(Ops[P->PC].Constant);
    return std::nullopt;
  }

  // Record the condition, not its answer. One cached function can receive
  // different limits from different callers.
  void guard(Slot Test, bool Truth) {
    auto *P = producer(Test);
    if (!P || P->Action != Step::Evaluate)
      return;
    if (Ops[P->PC].Code == 0x45) {
      P = producer(P->Inputs[0]);
      Truth = !Truth;
    }
    if (!P || P->Action != Step::Evaluate || Ops[P->PC].Code < 0x46 ||
        Ops[P->PC].Code > 0x4f)
      return;
    S.Steps.push_back(
        {Truth ? Step::AssumeTrue : Step::AssumeFalse, P->PC, 0, P->Inputs});
    Guarded = true;
  }

  // Prove a bound at the next iteration. A comparison on the backedge
  // directly bounds the carried value. For a sentinel loop additionally
  // prove a unit step, the tested version and a non-wrapping initial side.
  std::optional<uint32_t> backedgeBound(Slot Header, Slot Next,
                                        Slot Test) const {
    auto *P = producer(Test);
    bool Truth = true;
    if (P && P->Action == Step::Evaluate && Ops[P->PC].Code == 0x45) {
      Test = P->Inputs.front();
      P = producer(Test);
      Truth = false;
    }
    Opcode C = Truth ? 0x47 : 0x46;
    uint32_t Limit = 0;
    if (P && P->Action == Step::Evaluate && Ops[P->PC].Code >= 0x46 &&
        Ops[P->PC].Code <= 0x4f) {
      C = Ops[P->PC].Code;
      if (!Truth)
        C = invert(C);
      auto R = literal(P->Inputs[1]);
      Test = P->Inputs[0];
      if (!R) {
        R = literal(P->Inputs[0]);
        Test = P->Inputs[1];
        C = swapSides(C);
      }
      if (!R)
        return std::nullopt;
      Limit = *R;
    }
    if (Test == Next && (C == 0x49 || C == 0x4d || C == 0x46))
      return constrainedUpper(C, UINT32_MAX, Limit);
    auto *Update = producer(Next);
    if (!Update || Update->Action != Step::Evaluate ||
        (Ops[Update->PC].Code != 0x6a && Ops[Update->PC].Code != 0x6b) ||
        Update->Inputs.front() != Header)
      return std::nullopt;
    auto K = literal(Update->Inputs.back());
    if (!K)
      return std::nullopt;
    const auto Delta = Ops[Update->PC].Code == 0x6a ? *K : 0u - *K;
    if (Test == Header && C == 0x47 && !Limit && Delta == UINT32_MAX)
      return 0; // while (old != 0) carry old - 1
    if (Test == Next && C == 0x47 && Limit && Delta == 1) {
      const auto Initial = literal(producer(Header)->Inputs.front());
      if (Initial && *Initial < Limit)
        return Limit - 1;
    }
    return std::nullopt;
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
  void arrive(uint32_t Dest, llvm::ArrayRef<Slot> Tail, Slot Test = 0,
              bool Truth = false) {
    Work += Locals.size() + Tail.size();
    if (Work > kWasmFlowWork)
      return;
    auto [It, First] = Pending.try_emplace(Dest);
    if (First) {
      It->second.Test = Test;
      It->second.Truth = Truth;
      It->second.Locals = Locals;
      It->second.Tail.assign(Tail.begin(), Tail.end());
    } else {
      It->second.Test = 0;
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

  void branch(uint32_t B, Slot Test = 0) {
    if (!B)
      return;
    const auto &Open = Ops[B];
    if (Open.Code != 0x03) {
      arrive(Open.End + 1,
             llvm::ArrayRef<Slot>(Stack).take_back(Open.Type.Results.size()),
             Test, true);
      return;
    }
    const auto &L = Loops.find(B)->second;
    Work += L.Written.size() + L.Params.size();
    if (Work > kWasmFlowWork)
      return;
    const auto check = [&](size_t StepIndex, Slot Id) {
      auto &Input = S.Steps[StepIndex];
      if (Id == Input.Output || Id == Input.Inputs.front())
        return;
      const auto Bound =
          Test && Id ? backedgeBound(Input.Output, Id, Test) : std::nullopt;
      Input.Action = Step::LoopVarying;
      Input.BackedgeMax =
          std::max(Input.BackedgeMax, Bound.value_or(UINT32_MAX));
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
      // Any other predecessor can bypass a dominating test. Forget the
      // segment facts, then install a test only for a single incoming edge.
      if (Guarded) {
        S.Steps.push_back({Step::Reset, 0, 0, {}});
        Guarded = false;
      }
      if (!Fallthrough && State.Test)
        guard(State.Test, State.Truth);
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
    Slot Test = 0;
    if (I.Code == 0x04 || I.Code == 0x0d || I.Code == 0x0e) {
      Test = Stack.back();
      Stack.pop_back();
    }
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
             llvm::ArrayRef<Slot>(Stack).take_back(I.Type.Params.size()), Test);
      guard(Test, true);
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
      branch(I.Block);
      break;
    case 0x0d:
      branch(I.Block, Test);
      guard(Test, false);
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
    // Guard refinements cost a separate pass. Do not displace an access
    // from the caller because its callee carries extra control evidence.
    // If proofs alone would outgrow a replay, keep the ordinary trace.
    if (Plan->Steps.size() > 2 * Plan->Cost)
      llvm::erase_if(Plan->Steps, [](const Step &S) {
        return S.Action == Step::AssumeTrue || S.Action == Step::AssumeFalse ||
               S.Action == Step::Reset;
      });
    ++Stats.SummariesBuilt;
    return std::move(Plan);
  }

  Origin *define(Origin::Kind Source, const Instruction &I, uint32_t Index = 0,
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

  Fact join(Fact A, Fact B) {
    return {common(A.Node, B.Node), std::max(A.Max, B.Max)};
  }

  llvm::Expected<Values> run(const Summary &Plan, llvm::ArrayRef<Fact> Args);
  llvm::Error call(const Instruction &I, llvm::ArrayRef<Fact> Inputs,
                   Values &Bound, Slot Output);
};

llvm::Error Tracer::call(const Instruction &I, llvm::ArrayRef<Fact> Inputs,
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
  Emit({FlowEvent::Call, F, I, Via, Indirect ? Inputs.back().Node : nullptr, 0,
        nullptr, nullptr, Reason, Indirect ? Inputs.back().Max : UINT32_MAX});
  for (uint32_t N = 0; N < Count; ++N) {
    FlowEvent E{FlowEvent::Argument, F, I, Via, Args[N].Node, N};
    E.ValueMax = Args[N].Max;
    Emit(E);
  }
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
    auto V = Returned[N];
    if (!V.Node)
      V.Node = define(Origin::CallResult, I, N);
    FlowEvent E{FlowEvent::Result, F, I, Via, V.Node, N};
    E.ValueMax = V.Max;
    Emit(E);
    Bound[Output + N] = V;
  }
  return llvm::Error::success();
}

llvm::Expected<Values> Tracer::run(const Summary &Plan,
                                   llvm::ArrayRef<Fact> Args) {
  const auto F = Plan.Body.Function;
  ++Stats.Bodies;
  Active.push_back(F);
  Values Bound(Plan.Next);
  std::copy(Args.begin(), Args.end(), Bound.begin() + 1);
  Values Returns(M.functionType(F)->Results.size());
  bool SawReturn = false;
  llvm::SmallVector<Fact, 4> Inputs;
  llvm::DenseMap<Slot, uint32_t> Guards;
  auto limit = [&](Slot Id, uint32_t Upper) {
    if (Id && Upper < Bound[Id].Max) {
      auto [It, Inserted] = Guards.try_emplace(Id, Upper);
      if (!Inserted)
        It->second = std::min(It->second, Upper);
    }
  };
  for (const auto &S : Plan.Steps) {
    if (Cancelled())
      return failure("WASM inspection cancelled");
    const auto &I = Plan.Body.Instructions[S.PC];
    if (S.Action == Step::Reset) {
      Guards.clear();
      continue;
    }
    Inputs.clear();
    for (auto Id : S.Inputs) {
      Fact V = Bound[Id];
      if (!Guards.empty() && S.Action != Step::Merge) {
        if (auto It = Guards.find(Id); It != Guards.end())
          V.Max = It->second;
      }
      Inputs.push_back(V);
    }
    if (S.Action == Step::AssumeTrue || S.Action == Step::AssumeFalse) {
      auto C = S.Action == Step::AssumeTrue ? I.Code : invert(I.Code);
      limit(S.Inputs[0], constrainedUpper(C, Inputs[0].Max, Inputs[1].Max));
      limit(S.Inputs[1],
            constrainedUpper(swapSides(C), Inputs[1].Max, Inputs[0].Max));
      continue;
    }
    if (S.Action == Step::Exit) {
      for (uint32_t N = 0; N < Inputs.size(); ++N) {
        FlowEvent E{FlowEvent::Return, F, I, Via, Inputs[N].Node, N};
        E.ValueMax = Inputs[N].Max;
        Emit(E);
        Returns[N] = SawReturn ? join(Returns[N], Inputs[N]) : Inputs[N];
      }
      SawReturn = true;
      continue;
    }
    if (S.Action == Step::Merge) {
      Bound[S.Output] = join(Inputs[0], Inputs[1]);
      continue;
    }
    if (S.Action == Step::LoopInput || S.Action == Step::LoopVarying) {
      Bound[S.Output] =
          S.Action == Step::LoopInput
              ? Inputs.front()
              : Fact{nullptr, std::max(Inputs[0].Max, S.BackedgeMax)};
      continue;
    }
    if (I.Code == 0x10 || I.Code == 0x11) {
      if (auto E = call(I, Inputs, Bound, S.Output))
        return std::move(E);
      continue;
    }
    Fact Out;
    if (I.AccessBytes) {
      Emit({FlowEvent::Access, F, I, Via, Inputs.front().Node, 0,
            !I.PushesValue || I.isAtomicRMW() ? Inputs.back().Node : nullptr,
            I.Atomic == AtomicOp::CompareExchange ? Inputs[1].Node : nullptr});
      if (I.PushesValue)
        Out = {
            define(Origin::Load, I, I.Index, Inputs.front().Node, I.Constant),
            I.Code == 0x2d   ? UINT8_MAX
            : I.Code == 0x2f ? UINT16_MAX
                             : UINT32_MAX};
    } else {
      switch (I.Code) {
      case 0x23:
        Out.Node = define(Origin::Global, I, I.Index);
        break;
      case 0x41:
      case 0x42:
        Out = {define(Origin::Integer, I, 0, nullptr, I.Constant),
               I.Code == 0x41 ? uint32_t(I.Constant) : UINT32_MAX};
        break;
      case 0x1b:
      case 0x1c:
        if (Inputs[2].Node && Inputs[2].Node->Source == Origin::Integer)
          Out = Inputs[Inputs[2].Node->Immediate ? 0 : 1];
        else
          Out = join(Inputs[0], Inputs[1]);
        break;
      default:
        if (!I.PushesValue)
          break;
        Origin *Result = nullptr;
        // Preserve integer transformations as operations. Only the add and
        // subtract of two known bit patterns are folded, modulo their width.
        if ((I.Code >= 0x6a && I.Code <= 0x78) ||
            (I.Code >= 0x7c && I.Code <= 0x8a)) {
          const auto A = Inputs[0].Node, B = Inputs[1].Node;
          const bool Left = A && A->Source == Origin::Integer;
          const bool Right = B && B->Source == Origin::Integer;
          const bool Add = I.Code == 0x6a || I.Code == 0x7c;
          if (Left && Right && (Add || I.Code == 0x6b || I.Code == 0x7d)) {
            const auto V =
                Add ? A->Immediate + B->Immediate : A->Immediate - B->Immediate;
            Result = define(Origin::Integer, I, 0, nullptr,
                            I.Operand == ValueType::I32 ? uint32_t(V) : V);
          } else if (Right || Left) {
            Result = define(Origin::Transform, I, Right ? 1 : 0, Right ? A : B,
                            (Right ? B : A)->Immediate);
          }
        }
        if (!Result) {
          Result = define(Origin::Computed, I);
          for (uint32_t N = 0; N < Inputs.size(); ++N)
            Emit({FlowEvent::Operand, F, I, Via, Inputs[N].Node, N});
        }
        if (I.Code == 0x6a && Result->Source != Origin::Integer) {
          // Two scales cannot identify which operand is the base.
          const bool A = scaleOf(Inputs[0].Node) > 1;
          const bool B = scaleOf(Inputs[1].Node) > 1;
          if (A != B) {
            Result->Scale = Inputs[A ? 0 : 1].Node;
            Result->Addend = Inputs[A ? 1 : 0].Node;
            Result->BaseMax = Inputs[A ? 1 : 0].Max;
          }
        }
        if (scaleOf(Result))
          Result->IndexMax = Inputs[1 - Result->Index].Max;
        Out = {Result,
               Result->Source == Origin::Integer && I.Operand == ValueType::I32
                   ? uint32_t(Result->Immediate)
                   : resultUpper(I.Code, Inputs)};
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

std::optional<IndexedAddress> indexedAddress(const Origin *Address) {
  if (!Address)
    return std::nullopt;
  const auto *Scale = Address->Scale ? Address->Scale : Address;
  const auto Stride = scaleOf(Scale);
  if (Stride < 2)
    return std::nullopt;
  const auto *Index = Scale->Base;
  const auto *Base = Address->Addend;
  const auto MaxBase = Address->Scale ? Address->BaseMax : 0;
  return IndexedAddress{
      Base,
      Index,
      Stride,
      Address->Scale != nullptr,
      !unsignedScaleFits(MaxBase, Scale->IndexMax, Stride, UINT32_MAX),
      Scale->IndexMax,
      MaxBase,
      !unsignedScaleFits(0, Scale->IndexMax, Stride, UINT32_MAX)};
}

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
        {&T.Nodes.emplace_back(Origin{Origin::Parameter, Root, N, 0, 0, 0})});
  auto Result = T.run(**Plan, Args);
  if (!Result)
    return Result.takeError();
  return T.Stats;
}

} // namespace neverd::wasm

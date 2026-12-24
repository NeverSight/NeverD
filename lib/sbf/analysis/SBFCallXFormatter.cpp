//===- SBFCallXFormatter.cpp - Borrowed writer provenance ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Track the argument record, writer and method used by a formatting
/// dispatch. A selected binding does not establish entry reachability.
///
//===----------------------------------------------------------------------===//

#include "SBFCallXQualificationDetail.h"

#include "llvm/ADT/STLExtras.h"

#include <algorithm>
#include <array>
#include <deque>
#include <initializer_list>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd::sbf::callx {
namespace {

/// A writer is a concrete pair installed in the frame of a formatting
/// dispatcher. The byte offset of its table inside the object is derived
/// from the address actually passed to the callback.
struct Writer {
  size_t Materialization;
  size_t Entry;
  size_t Callback;
  size_t Store;
  Slots OtherCallbacks;
  Value Base;
  Value Cell;
  Value Table;
};

static bool isWord(const MedInstruction &I) {
  return I.Semantics.MemoryWidth == kDoubleWordBitWidth;
}

/// Identify a callback loading its first argument and code pointer from
/// adjacent words in the same argument record.
static std::optional<Value> formatterArgument(Graph &G,
                                              const MedInstruction &Call) {
  auto M = G.initial();
  const auto Path = G.prefix(Call.Slot, kCallXQualificationPrefix);
  const MedInstruction *Object = nullptr, *Code = nullptr;
  size_t ObjectBase = 0, CodeBase = 0;
  std::array<size_t, kRegisterCount> Last{};
  for (auto PC : Path) {
    const auto &I = *G.Index.find(PC);
    auto Defines = [&](unsigned R) {
      return (I.Semantics.WritesDestination && I.Dst == R) ||
             R < callClobberedRegisterCount(I.Call);
    };
    const auto *Load = I.Op == Operation::Load && isWord(I) ? &I : nullptr;
    if (Defines(1)) {
      Object = Load;
      if (Object)
        ObjectBase = Last[Object->Src];
    }
    if (Defines(Call.CallRegister)) {
      Code = Load;
      if (Code)
        CodeBase = Last[Code->Src];
    }
    if (I.Semantics.WritesDestination)
      Last[I.Dst] = PC + 1;
    std::fill_n(Last.begin(), callClobberedRegisterCount(I.Call), PC + 1);
    applyRegisterTransfer(I, M.Registers, G.P.ExecutableImage);
  }
  if (!Object || !Code || ObjectBase != CodeBase || Object->Src != Code->Src ||
      Object->Offset + 8 != Code->Offset ||
      M[2].ValueKind != Kind::StackAddress)
    return std::nullopt;
  return memoryAddress(M[2]);
}

static std::optional<Writer> writer(Graph &G, size_t PC) {
  const auto *Source = G.Index.find(PC);
  if (!Source || Source->Op != Operation::LoadImm || Source->Dst != 2)
    return std::nullopt;
  auto M = G.initial();
  const auto *C = Source;
  for (size_t N = 0; C && C->Call == CallKind::None; ++N) {
    if (N >= kCallXQualificationPrefix || C->BranchTarget ||
        C->Op == Operation::Exit || !G.charge())
      return std::nullopt;
    applyRegisterTransfer(*C, M.Registers, G.P.ExecutableImage);
    C = G.Index.find(after(*C));
  }
  if (!C || !G.guest(*C) || M[2] != Value{Kind::Constant, Source->Immediate})
    return std::nullopt;
  const auto Table = M[2];
  // Track the two incoming words independently. They need not be saved
  // next to one another in the prologue: a compact dispatcher can spill
  // its table and assemble the final pair only at the callback. Replaying
  // one path suffices for a positive, explicitly conditional binding.
  struct Saved {
    unsigned Parameter;
    size_t Store;
  };
  struct Path {
    size_t PC;
    RegisterState R;
    std::array<unsigned, kRegisterCount> Parameters{};
    std::map<uint64_t, Saved> Spill;
  };
  Path First{*C->CallTarget, G.initial().Registers, {}, {}};
  First.Parameters[1] = 1;
  First.Parameters[2] = 2;
  std::vector<Path> Work{First};
  llvm::DenseSet<size_t> Seen;
  std::optional<Writer> Result;
  while (!Work.empty() && Seen.size() < kCallXQualificationCone) {
    auto P = std::move(Work.back());
    Work.pop_back();
    for (;;) {
      auto S = P.PC;
      const auto *I = G.Index.find(S);
      if (!I || !Seen.insert(S).second ||
          Seen.size() > kCallXQualificationCone || !G.charge())
        break;
      if (I->Op == Operation::CallX) {
        if (auto Base = formatterArgument(G, *I)) {
          for (auto [A, W] : P.Spill) {
            if (W.Parameter != 2 || A < Base->Value + 8)
              continue;
            auto Obj = P.Spill.find(A - 8);
            if (Obj == P.Spill.end() || Obj->second.Parameter != 1)
              continue;
            Value Cell{Kind::StackAddress, A};
            if (!Result)
              Result = Writer{PC, *C->CallTarget, S,    W.Store,
                              {}, *Base,          Cell, Table};
            else if (Result->Base == *Base && Result->Cell == Cell)
              Result->OtherCallbacks.push_back(S);
            break;
          }
        }
      }
      const auto addr = [&](unsigned R) -> std::optional<uint64_t> {
        if (P.R[R].ValueKind == Kind::StackAddress)
          if (auto A = memoryAddress(P.R[R], I->Offset))
            return A->Value;
        return {};
      };
      auto &R = P.Parameters;
      if (I->Op == Operation::Store) {
        if (auto A = addr(I->Dst)) {
          auto Size = I->Semantics.MemoryWidth / kBitsPerByte;
          std::erase_if(P.Spill, [&](const auto &V) {
            return V.first < *A + Size && *A < V.first + 8;
          });
          if (isWord(*I) && I->Form == OperandForm::StoreReg && R[I->Src])
            P.Spill[*A] = {R[I->Src], S};
        }
      } else if (I->Semantics.WritesDestination) {
        unsigned Arg = 0;
        if (I->Op == Operation::Mov && I->Form == OperandForm::DstSrc &&
            I->Width == kDoubleWordBitWidth)
          Arg = R[I->Src];
        if (I->Op == Operation::Load && isWord(*I))
          if (auto A = addr(I->Src))
            if (auto It = P.Spill.find(*A); It != P.Spill.end())
              Arg = It->second.Parameter;
        R[I->Dst] = Arg;
      }
      std::fill_n(R.begin(), callClobberedRegisterCount(I->Call), 0u);
      if (P.Spill.empty() && !llvm::is_contained(R, 2u))
        break;
      applyRegisterTransfer(*I, P.R, G.P.ExecutableImage);
      if (I->BranchTarget) {
        if (I->Op == Operation::Jump) {
          P.PC = *I->BranchTarget;
          continue;
        }
        Work.push_back(P);
        Work.back().PC = *I->BranchTarget;
      }
      if (G.stops(*I))
        break;
      P.PC = after(*I);
    }
  }
  return Result;
}

/// A callback is materialized as the second word of an argument pair,
/// not merely any text address released by the image.
static bool argumentPair(const Graph &G, size_t PC) {
  const auto *Load = G.Index.find(PC);
  if (!Load || Load->Op != Operation::LoadImm)
    return false;
  const auto *Code = G.Index.find(after(*Load));
  // Older codegen constructs the same record in a leaf taking
  // (out, object, fn), not in two inline stores.
  if (Code && G.guest(*Code) && Load->Dst == 3) {
    const auto *Fn = G.Index.find(*Code->CallTarget);
    const auto *Obj = Fn ? G.Index.find(after(*Fn)) : nullptr;
    const auto *End = Obj ? G.Index.find(after(*Obj)) : nullptr;
    const auto Writes = [](const MedInstruction *I, unsigned R, int Offset) {
      return I && I->Op == Operation::Store &&
             I->Form == OperandForm::StoreReg && isWord(*I) && I->Dst == 1 &&
             I->Src == R && I->Offset == Offset;
    };
    if (End && End->Op == Operation::Exit &&
        ((Writes(Fn, 3, 8) && Writes(Obj, 2, 0)) ||
         (Writes(Fn, 2, 0) && Writes(Obj, 3, 8)))) {
      auto M = G.initial();
      for (size_t S : G.prefix(PC, kCallXQualificationPrefix))
        applyRegisterTransfer(*G.Index.find(S), M.Registers,
                              G.P.ExecutableImage);
      return M[1].ValueKind == Kind::StackAddress;
    }
  }
  if (!Code || Code->Op != Operation::Store ||
      Code->Form != OperandForm::StoreReg || Code->Src != Load->Dst ||
      Code->Dst != kFramePointerRegister || !isWord(*Code))
    return false;
  const auto Match = [&](const MedInstruction &I) {
    return I.Op == Operation::Store && I.Form == OperandForm::StoreReg &&
           I.Dst == kFramePointerRegister && I.Offset + 8 == Code->Offset &&
           isWord(I);
  };
  const auto Overlaps = [](const MedInstruction &I, int Offset) {
    return I.Op == Operation::Store && I.Dst == kFramePointerRegister &&
           I.Offset < Offset + 8 &&
           I.Offset + int(I.Semantics.MemoryWidth / kBitsPerByte) > Offset;
  };
  const auto Prefix = G.prefix(PC, kCallXQualificationPrefix);
  for (size_t S : llvm::reverse(Prefix)) {
    const auto &I = *G.Index.find(S);
    if (Overlaps(I, Code->Offset - 8)) {
      if (Match(I))
        return true;
      break;
    }
  }
  for (auto *I = G.Index.find(after(*Code)); I; I = G.Index.find(after(*I))) {
    if (!G.charge() || I->BranchTarget || I->Op == Operation::Exit ||
        I->Call != CallKind::None)
      break;
    if (Overlaps(*I, Code->Offset))
      break;
    if (Match(*I))
      return true;
  }
  return false;
}

/// A callback record can hold a reference to another pair in its
/// caller's frame. Check both words and their final offsets at handoff.
/// No arbitrary scratch state is carried across the formatter.
static std::optional<size_t> inlinePair(const Graph &G, size_t PC) {
  const auto *I = G.Index.find(PC);
  auto *Code = G.Index.find(after(*I));
  if (!Code || Code->Op != Operation::Store || !isWord(*Code) ||
      Code->Form != OperandForm::StoreReg || Code->Src != I->Dst ||
      Code->Dst != kFramePointerRegister)
    return {};
  auto M = G.initial();
  const auto Address = memoryAddress(M[kFramePointerRegister], Code->Offset);
  if (!Address)
    return {};
  // This is one selected construction, not an all-entry fact. A loose
  // code pointer to the middle of the block does not preclude reaching
  // the record via the straight-line predecessor.
  Slots Prefix;
  for (auto S = PC;
       G.Pred[S].size() == 1 && Prefix.size() < kCallXQualificationPrefix;) {
    if (!G.charge())
      return {};
    auto *Prev = G.Index.find(G.Pred[S].front());
    if (Prev->Call != CallKind::None || Prev->BranchTarget || after(*Prev) != S)
      break;
    Prefix.push_back(Prev->Slot);
    S = Prev->Slot;
  }
  Slots Loads;
  const auto transfer = [&](const MedInstruction &S) {
    if (S.Op == Operation::LoadImm)
      Loads.push_back(S.Slot);
    applyTransfer(S, M, G.P.ExecutableImage, ScratchLoadPolicy::ProvenValues);
  };
  for (auto S : llvm::reverse(Prefix))
    transfer(*G.Index.find(S));
  for (size_t N = 0; I && N < kCallXQualificationPrefix; ++N) {
    if (!G.charge() || I->BranchTarget || I->Op == Operation::Exit)
      return {};
    if (I->Call != CallKind::None)
      break;
    transfer(*I);
    I = G.Index.find(after(*I));
  }
  if (!I || !G.guest(*I))
    return {};
  const auto read = [&](Value Base, int Offset = 0) {
    if (auto A = memoryAddress(Base, Offset))
      return M.Scratch.Values.readValues(*A).singleton();
    return Value{};
  };
  if (read(*Address) != Value{Kind::Constant, G.Index.find(PC)->Immediate})
    return {};
  const auto Pair = read(*Address, -8);
  if (Pair.ValueKind != Kind::StackAddress)
    return {};
  const auto Table = read(Pair, 8);
  const auto Data = read(Pair);
  if (Table.ValueKind != Kind::Constant || Table.Value % 8 ||
      Data.ValueKind == Kind::Unknown)
    return {};
  for (auto S : Loads)
    if (G.Index.find(S)->Immediate == Table.Value &&
        G.Sources.Releases.contains(S))
      return S;
  return {};
}

/// Borrowing builders store the formatter reference in a fixed field.
/// A builder method can then return the same reference in r0. Record only
/// effects on the actual argument, not the other members of the builder.
struct Builder {
  std::optional<size_t> Installs;
  std::optional<size_t> ReturnsInput;
};

static Builder builder(const Graph &G, size_t Entry) {
  Builder Result;
  // A forwarding thunk leaves the arguments intact.
  if (auto *First = G.Index.find(Entry); First && G.guest(*First)) {
    auto *End = G.Index.find(after(*First));
    if (End && End->Op == Operation::Exit)
      Entry = *First->CallTarget;
  }
  struct Track {
    size_t PC;
    std::array<unsigned, kRegisterCount> Origin{};
    std::optional<size_t> Stored;
  };
  Track Initial{Entry, {}, std::nullopt};
  Initial.Origin[1] = 1;
  Initial.Origin[2] = 2;
  llvm::SmallVector<Track, 4> Work{Initial};
  llvm::DenseSet<size_t> Seen;
  while (!Work.empty() && Seen.size() < kCallXQualificationCone) {
    auto S = Work.pop_back_val();
    const auto *I = G.Index.find(S.PC);
    if (!I || !Seen.insert(S.PC).second || !G.charge())
      continue;
    auto &R = S.Origin;
    if (I->Op == Operation::Exit) {
      // A conditional summary of this particular normal exit.
      if (S.Stored && R[0] == 1)
        return {S.Stored, I->Slot};
      if (S.Stored)
        Result = {S.Stored, std::nullopt};
      else if (R[0] == 1 && !Result.Installs)
        Result.ReturnsInput = I->Slot;
      continue;
    }
    if (I->Op == Operation::Store && R[I->Dst] == 1) {
      if (S.Stored) {
        auto Offset = G.Index.find(*S.Stored)->Offset;
        if (I->Offset < Offset + 8 &&
            I->Offset + int(I->Semantics.MemoryWidth / kBitsPerByte) > Offset)
          S.Stored.reset();
      }
      if (I->Form == OperandForm::StoreReg && isWord(*I) && R[I->Src] == 2 &&
          (I->Offset == 0 || I->Offset == 8))
        S.Stored = I->Slot;
    }
    if (I->Semantics.WritesDestination)
      R[I->Dst] = I->Op == Operation::Mov && I->Width == kDoubleWordBitWidth &&
                          I->Form == OperandForm::DstSrc
                      ? R[I->Src]
                      : 0;
    std::fill_n(R.begin(), callClobberedRegisterCount(I->Call), 0u);
    if (I->BranchTarget) {
      S.PC = *I->BranchTarget;
      Work.push_back(S);
    }
    if (!G.stops(*I)) {
      S.PC = after(*I);
      Work.push_back(S);
    }
  }
  return Result;
}

/// A second kind of binding is for a trait implementation, not a
/// compiler-built argument callback. Require a real two-word receiver
/// installation: the table literal must reach the upper word, and the
/// data and table stores must have a common destination register with no
/// intervening redefinition. Never classify a literal by proximity to text.
static std::optional<size_t> receiver(const Graph &G, const MedInstruction &L) {
  if (L.Op != Operation::LoadImm || !G.Reachable[L.Slot] ||
      llvm::binary_search(G.Closure.PanicOnlyMaterializations, L.Slot))
    return {};
  auto paired = [&](const MedInstruction &Store, unsigned Object) {
    auto match = [&](const MedInstruction &I) {
      return I.Op == Operation::Store && I.Dst == Store.Dst &&
             I.Offset + 8 == Store.Offset && isWord(I) &&
             (Object == kRegisterCount ||
              (I.Form == OperandForm::StoreReg && I.Src == Object));
    };
    auto stop = [&](const MedInstruction &I) {
      if (I.Call != CallKind::None || I.BranchTarget || I.Op == Operation::Exit)
        return true;
      if (I.Semantics.WritesDestination &&
          (I.Dst == Object || I.Dst == Store.Dst))
        return true;
      return I.Op == Operation::Store && I.Dst == Store.Dst &&
             I.Offset < Store.Offset + 8 &&
             I.Offset + int(I.Semantics.MemoryWidth / kBitsPerByte) >
                 Store.Offset - 8;
    };
    auto Prefix = G.prefix(Store.Slot, kCallXQualificationPrefix);
    for (size_t S : llvm::reverse(Prefix)) {
      const auto &I = *G.Index.find(S);
      if (match(I))
        return true;
      if (stop(I))
        break;
    }
    for (auto *I = G.Index.find(after(Store)); I; I = G.Index.find(after(*I))) {
      if (!G.charge())
        return false;
      if (match(*I))
        return true;
      if (stop(*I))
        break;
    }
    return false;
  };
  struct Point {
    size_t PC;
    unsigned Table;
    unsigned Object;
  };
  llvm::SmallVector<Point, 4> Work{{after(L), L.Dst, kRegisterCount}};
  std::set<std::tuple<size_t, unsigned, unsigned>> Seen;
  while (!Work.empty() && Seen.size() < kCallXQualificationPrefix) {
    auto [PC, R, Obj] = Work.pop_back_val();
    const auto *I = G.Index.find(PC);
    if (!I || !Seen.emplace(PC, R, Obj).second || !G.charge())
      continue;
    if (I->Op == Operation::Store && isWord(*I) &&
        I->Form == OperandForm::StoreReg && I->Src == R && I->Dst != R &&
        paired(*I, Obj))
      return I->Slot;
    if (I->Call != CallKind::None) {
      if (G.guest(*I) && Obj == kRegisterCount && R > 1 &&
          R < kFirstCalleeSavedRegister)
        Work.push_back({*I->CallTarget, R, R - 1});
      // Constructors commonly save both halves across an allocator.
      const auto Clobbers = callClobberedRegisterCount(I->Call);
      if (R < Clobbers || Obj < Clobbers)
        continue;
    }
    if (I->Semantics.WritesDestination) {
      if (I->Op == Operation::Mov && I->Width == kDoubleWordBitWidth &&
          I->Form == OperandForm::DstSrc) {
        if (I->Src == R && I->Dst != Obj)
          Work.push_back({after(*I), I->Dst, Obj});
        if (I->Src == Obj && I->Dst != R)
          Work.push_back({after(*I), R, I->Dst});
      }
      if (I->Dst == R || I->Dst == Obj)
        continue;
    }
    if (!G.stops(*I))
      Work.push_back({after(*I), R, Obj});
    if (I->BranchTarget)
      Work.push_back({*I->BranchTarget, R, Obj});
  }
  return {};
}

struct Link {
  size_t Origin;
  size_t Callback;
  Writer W;
  Slots Trait{};
};

/// Forward exactly the writer installed by W. The callback binding is a
/// premise: the selected argument record is the one dispatched with W's
/// reference. The binding supplies neither a method nor a target register.
/// Discarding a route at a join only loses a possible witness.
class Forward {
public:
  explicit Forward(Graph &G) : G(G) {
    for (auto &Proof : G.Report.Sites)
      if (Proof.Kind == CallXProofKind::Unresolved)
        Goals.try_emplace(Proof.Slot, &Proof);
  }
  void follow(const Link &L);
  void capture(const Link &L);
  void directPair(const MedInstruction &I, const Writer &W, Slots Evidence);
  void binding(size_t S, size_t Target, std::initializer_list<size_t> Via) {
    G.Callbacks[Target].push_back(S);
    auto It = Goals.find(S);
    if (It == Goals.end() || !G.Reachable[Target])
      return;
    auto &P = *It->second;
    P.Kind = CallXProofKind::FormatterBinding;
    P.TargetSlot = Target;
    P.Witness = Via;
    Goals.erase(It);
  }

private:
  Graph &G;
  llvm::DenseMap<size_t, CallXProof *> Goals;
  llvm::DenseMap<size_t, Builder> Builders;
  using Arguments = std::array<uint64_t, kFirstCalleeSavedRegister>;
  std::set<std::tuple<size_t, unsigned, uint64_t, Arguments, size_t>> Bound;
  struct Provenance {
    std::optional<size_t> TableLoad, MethodLoad, Literal, Data;
    explicit operator bool() const {
      return TableLoad || MethodLoad || Literal || Data;
    }
  };
  struct State {
    size_t PC;
    MachineState M;
    std::array<Provenance, kRegisterCount> From{};
    Slots Via;
    unsigned Depth = 0;
    size_t Context = 0;
    size_t Variant = 0;
    size_t Split = 0;
    std::map<uint64_t, Provenance> Spills;
    Slots Effects;
    bool DataIntact = true;
    std::optional<Value> Pending;
    unsigned Laps = 0;
    bool Nested = false;

    // Spilled provenance is valid only as long as all eight bytes survive.
    void overwrite(const Link &L, uint64_t Address, uint64_t Size) {
      if (Address < L.W.Cell.Value && Address + Size > L.W.Cell.Value - 8)
        DataIntact = false;
      std::erase_if(Spills, [&](const auto &P) {
        return P.first < Address + Size && Address < P.first + 8;
      });
    }
  };
  std::deque<State> Work;
  void walk(const Link &L, State Initial);
  bool reference(const Link &L, Value V) const {
    return memoryAddress(V) == L.W.Base;
  }
  // A nested formatter can install a padding adapter. Its data word
  // points to another pair containing the outer table. Follow that pair
  // only at the actual displacement derived from the writer's installation.
  bool throughObject(const Link &L, const State &S, Value Arg) const {
    if (Arg.ValueKind != Kind::StackAddress)
      return false;
    if (auto A = memoryAddress(Arg)) {
      const auto Ref = S.M.Scratch.Values.readValues(*A).singleton();
      return reference(L, Ref) || reborrow(L, S, Ref);
    }
    return false;
  }

  bool wraps(const Link &L, const State &S, Value Ref) const {
    const auto &M = S.M;
    if (Ref.ValueKind != Kind::StackAddress)
      return false;
    auto read = [&](Value Base, int64_t D) -> Value {
      if (auto A = memoryAddress(Base, D))
        return M.Scratch.Values.readValues(*A).singleton();
      return {};
    };
    const auto Offset = int64_t(L.W.Cell.Value - L.W.Base.Value);
    const auto Inner = read(Ref, Offset - 8);
    const auto Table = read(Ref, Offset);
    return Table.ValueKind == Kind::Constant &&
           G.Materialized.contains(Table.Value) &&
           Inner.ValueKind == Kind::StackAddress &&
           (read(Inner, 8) == L.W.Table || reference(L, read(Inner, 0)) ||
            (S.Nested && throughObject(L, S, read(Inner, 0))) ||
            reborrow(L, S, read(Inner, 0)));
  }
  // A nested write installs an independent reference to the same pair.
  // Require both original incoming words, not merely an equal literal.
  bool reborrow(const Link &L, const State &S, Value Ref) const {
    if (Ref.ValueKind != Kind::StackAddress)
      return false;
    const auto Cell = memoryAddress(Ref, L.W.Cell.Value - L.W.Base.Value);
    if (!Cell || S.M.Scratch.Values.readValues(*Cell).singleton() != L.W.Table)
      return false;
    auto D = S.Spills.find(Cell->Value - 8);
    auto T = S.Spills.find(Cell->Value);
    return D != S.Spills.end() && T != S.Spills.end() && D->second.Data &&
           T->second.TableLoad && !T->second.MethodLoad;
  }
  unsigned inputs(const Link &L, const State &S) const {
    const auto &M = S.M;
    unsigned Mask = 0;
    for (unsigned R = kFirstArgumentRegister; R < kFirstCalleeSavedRegister;
         ++R) {
      if (reference(L, M[R]) || M[R] == L.W.Table || wraps(L, S, M[R]) ||
          reborrow(L, S, M[R]))
        Mask |= 1u << R;
      if (M[R].ValueKind == Kind::StackAddress)
        for (unsigned J : {0u, 1u})
          if (auto A = memoryAddress(M[R], J * 8)) {
            const auto Word = M.Scratch.Values.readValues(*A).singleton();
            if (reference(L, Word) || Word == L.W.Table ||
                (S.Nested && throughObject(L, S, Word)) || reborrow(L, S, Word))
              Mask |= 1u << ((J + 1) * kRegisterCount + R);
          }
    }
    return Mask;
  }
  void accept(const Link &L, const State &S, const MedInstruction &I);
  bool copy(const Link &L, State &S, const MedInstruction &I);
  void call(const Link &L, State &S, const MedInstruction &I);
  void retain(const Link &L, State &S, const MedInstruction &I);
  void transfer(const Link &L, State &S, const MedInstruction &I);
  bool enter(size_t PC, unsigned Mask, const Link &L, const State &S) {
    Arguments Args{};
    for (unsigned R = 1; R < kFirstCalleeSavedRegister; ++R)
      if (S.M[R].ValueKind == Kind::Constant) {
        Args[0] |= 1u << R;
        Args[R] = S.M[R].Value;
      }
    return Bound.emplace(PC, Mask, L.W.Table.Value, Args, S.Variant).second;
  }
};

void Forward::accept(const Link &L, const State &S, const MedInstruction &I) {
  auto It = Goals.find(I.Slot);
  if (It == Goals.end() || S.Pending)
    return;
  const auto &F = S.From[I.CallRegister];
  if ((!F.TableLoad && !F.Literal) || !F.MethodLoad)
    return;
  const auto Target = G.target(S.M[I.CallRegister]);
  const auto Origin = F.Literal.value_or(L.W.Materialization);
  const auto ItOrigin = G.Sources.Releases.find(Origin);
  if (!Target || ItOrigin == G.Sources.Releases.end() ||
      !llvm::is_contained(ItOrigin->second, *Target))
    return;
  const int Offset = G.Index.find(*F.MethodLoad)->Offset;
  const auto Data = S.From[1].Data;
  const bool Paired =
      Data && F.TableLoad && !F.Literal && (Offset == 24 || Offset == 32);
  if (!L.Trait.empty() && !Paired)
    return;
  if (L.Trait.empty() && Paired)
    G.WriterUses[L.W.Materialization].try_emplace(Offset, I.Slot);
  auto &P = *It->second;
  P.Kind = L.Trait.empty() ? CallXProofKind::FormatterBinding
                           : CallXProofKind::FormattingReceiver;
  P.TargetSlot = *Target;
  P.Witness = {L.Origin,  L.W.Materialization, L.W.Entry,
               L.W.Store, L.W.Callback,        L.Callback};
  llvm::append_range(P.Witness, L.Trait);
  llvm::append_range(P.Witness, S.Via);
  if (Paired)
    P.Witness.push_back(*Data);
  if (F.Literal)
    P.Witness.push_back(*F.Literal);
  if (F.TableLoad)
    P.Witness.push_back(*F.TableLoad);
  P.Witness.push_back(*F.MethodLoad);
  llvm::append_range(P.PrivateEffects, S.Effects);
  Goals.erase(It);
}

/// Follow an out-of-line descriptor copy only when its actual branches
/// can be evaluated and every write is confined to the caller's output
/// window. Replay the guest loads/stores, including any partial overwrite.
bool Forward::copy(const Link &L, State &S, const MedInstruction &Call) {
  const auto &M = S.M;
  const auto Out = memoryAddress(M[1]);
  if (!G.guest(Call) || !Out || Out->ValueKind != Kind::StackAddress ||
      M[2].ValueKind != Kind::StackAddress)
    return false;
  const auto FP = memoryAddress(M[kFramePointerRegister]);
  if (!FP || S.Depth + 1 >= G.P.Config.MaxCallDepth)
    return false;
  const auto Payload = memoryAddress(M[4]);
  const bool Adapter =
      reference(L, M[2]) && M[3].ValueKind == Kind::StackAddress && Payload &&
      Payload->ValueKind == Kind::StackAddress && Payload != Out;
  if (!Adapter && (M[3].ValueKind != Kind::Constant || !M[3].Value ||
                   M[3].Value > kCallXQualificationPrefix))
    return false;
  State T = S;
  auto PC = *Call.CallTarget;
  T.M.Registers[kReturnRegister] = {};
  T.From[kReturnRegister] = {};
  pushAbstractFrame(T.M.Registers, G.P);
  std::optional<size_t> Resume;
  RegisterState Saved{};
  decltype(T.From) SavedOrigins{};
  bool Written = false;
  for (size_t N = 0; N < kCallXQualificationCone; ++N) {
    const auto *I = G.Index.find(PC);
    if (!I || !G.charge())
      return false;
    if (I->Call != CallKind::None) {
      if (!Adapter || Resume || !G.guest(*I) ||
          S.Depth + 2 >= G.P.Config.MaxCallDepth)
        return false;
      Resume = after(*I);
      Saved = T.M.Registers;
      SavedOrigins = T.From;
      T.M.Registers[0] = {};
      T.From[0] = {};
      pushAbstractFrame(T.M.Registers, G.P);
      PC = *I->CallTarget;
      continue;
    }
    if (I->Op == Operation::Exit) {
      // A later call can reuse this frame. Do not export a callee-local
      // spill (or its provenance) as part of the copied object.
      const auto Size = G.P.Config.StackFrameSize;
      auto Base = memoryAddress(T.M[kFramePointerRegister], -int64_t(Size));
      if (!Base)
        return false;
      T.M.Scratch.Values.invalidate(*Base, Size);
      T.overwrite(L, Base->Value, Size);
      if (Resume) {
        for (unsigned R = kFirstCalleeSavedRegister; R < kRegisterCount; ++R) {
          T.M.Registers[R] = Saved[R];
          T.From[R] = SavedOrigins[R];
        }
        PC = *Resume;
        Resume.reset();
        continue;
      }
      if (!Written || (Adapter && !wraps(L, T, *Out)))
        return false;
      S.M.Scratch = std::move(T.M.Scratch);
      S.Spills = std::move(T.Spills);
      S.DataIntact = T.DataIntact;
      S.Via.push_back(Call.Slot);
      S.Via.push_back(PC);
      std::fill_n(S.M.Registers.begin(), callClobberedRegisterCount(Call.Call),
                  Value{});
      std::fill_n(S.From.begin(), callClobberedRegisterCount(Call.Call),
                  Provenance{});
      return true;
    }
    PC = after(*I);
    if (I->BranchTarget) {
      auto Taken = I->Op == Operation::Jump ? std::optional<bool>(true)
                                            : decide(*I, T.M);
      if (!Taken)
        return false;
      if (*Taken)
        PC = *I->BranchTarget;
      continue;
    }
    if (I->Op == Operation::Store) {
      auto A = memoryAddress(T.M[I->Dst], I->Offset);
      const auto Width = I->Semantics.MemoryWidth / kBitsPerByte;
      if (!A || A->ValueKind != Kind::StackAddress)
        return false;
      if (Adapter) {
        // The wrapper may use its own scratch before filling the
        // caller's descriptor; reject a write across the frame boundary.
        if (A->Value < std::min(Payload->Value, Out->Value) ||
            (A->Value < FP->Value && A->Value + Width > FP->Value))
          return false;
      } else if (Width > M[3].Value ||
                 A->Value - Out->Value > M[3].Value - Width)
        return false;
      Written = true;
    }
    transfer(L, T, *I);
  }
  return false;
}

void Forward::call(const Link &L, State &S, const MedInstruction &I) {
  if (copy(L, S, I))
    return;
  auto &M = S.M;
  if (I.Op == Operation::CallX) {
    if (L.Trait.empty())
      if (auto T = G.target(M[I.CallRegister]))
        G.Callbacks[*T].push_back(I.Slot);
    accept(L, S, I);
  }
  Value Returned{};
  auto Args = inputs(L, S);
  // A nested dispatch may wrap the current formatter in an additional
  // reference. Look through the extra word only at this paired binding.
  bool Nested = S.Nested;
  if (!Args && G.guest(I) && M[1].ValueKind == Kind::StackAddress &&
      S.From[2].Literal && !S.From[2].MethodLoad) {
    if (auto A = memoryAddress(M[1]);
        A && throughObject(L, S, M.Scratch.Values.readValues(*A).singleton())) {
      Args = 1u << 1;
      Nested = true;
    }
  }
  // A final forwarding stub can make the actual method load in a
  // leaf. Do not extend the whole search horizon for unrelated calls.
  const auto *Next = G.Index.find(after(I));
  const bool Tail = Nested && G.guest(I) && Next && Next->Op == Operation::Exit;
  if (Args && S.Depth < kCallXQualificationSliceDepth + unsigned(Tail) &&
      S.Depth + 1 < G.P.Config.MaxCallDepth) {
    auto Target = G.guest(I)                 ? I.CallTarget
                  : I.Op == Operation::CallX ? G.target(M[I.CallRegister])
                                             : std::nullopt;
    if (Target && Work.size() < kCallXQualificationCone &&
        enter(*Target, Args, L, S)) {
      State Child = S;
      if (S.Pending && I.Op == Operation::CallX &&
          S.From[I.CallRegister].Literal == L.Origin &&
          S.From[I.CallRegister].MethodLoad &&
          G.Index.find(*S.From[I.CallRegister].MethodLoad)->Offset == 24 &&
          memoryAddress(M[1]) == S.Pending &&
          (reference(L, M[2]) || wraps(L, S, M[2])))
        Child.Pending.reset();
      Child.Via.push_back(I.Slot);
      Child.PC = *Target;
      Child.Context = Bound.size();
      ++Child.Depth;
      Child.Nested = Nested;
      Child.M.Registers[0] = {};
      Child.From[0] = {};
      pushAbstractFrame(Child.M.Registers, G.P);
      Work.push_back(std::move(Child));
    }
  }
  if (G.guest(I)) {
    if (Args && M[1].ValueKind == Kind::StackAddress) {
      auto [It, New] = Builders.try_emplace(*I.CallTarget);
      if (New)
        It->second = builder(G, *I.CallTarget);
      const auto &B = It->second;
      if (B.Installs && reference(L, M[2])) {
        if (const auto A =
                memoryAddress(M[1], G.Index.find(*B.Installs)->Offset)) {
          S.overwrite(L, A->Value, sizeof(uint64_t));
          M.Scratch.Values.writeValues(*A, ProvenValueSet(M[2]));
          S.Via.push_back(I.Slot);
          S.Via.push_back(*B.Installs);
        }
      }
      if (B.ReturnsInput) {
        Returned = M[1];
        S.Via.push_back(I.Slot);
        S.Via.push_back(*B.ReturnsInput);
      }
    }
  }
  retain(L, S, I);
  const unsigned Clobbered = callClobberedRegisterCount(I.Call);
  std::fill_n(M.Registers.begin(), Clobbered, Value{});
  std::fill_n(S.From.begin(), Clobbered, Provenance{});
  M.Registers[kReturnRegister] = Returned;
}

// A call or unknown store can invalidate arbitrary data. Transport
// only writer provenance and private references; not scalars or flags.
void Forward::retain(const Link &L, State &S, const MedInstruction &I) {
  auto &M = S.M;
  auto Before = M.Scratch.Values;
  M.Scratch.clear();
  M.Scratch.Values.includeCells(Before, [&](const Value &A) {
    if (A.ValueKind != Kind::StackAddress)
      return false;
    auto Word = Before.readValues(A).singleton();
    return memoryAddress(A) == L.W.Cell ||
           Word.ValueKind == Kind::StackAddress || S.Spills.contains(A.Value);
  });
  if (!M.Scratch.Values.empty())
    S.Effects.push_back(I.Slot);
}

void Forward::transfer(const Link &L, State &S, const MedInstruction &I) {
  auto &M = S.M;
  if (I.Semantics.WritesDestination) {
    Provenance V;
    if (I.Op == Operation::Mov && I.Form == OperandForm::DstSrc &&
        I.Width == kDoubleWordBitWidth)
      V = S.From[I.Src];
    if (G.Sources.Releases.contains(I.Slot)) {
      V.Literal = I.Slot;
      S.Variant = I.Slot + 1;
    }
    if (I.Op == Operation::Load && isWord(I)) {
      auto A = memoryAddress(M[I.Src], I.Offset);
      if (A == L.W.Cell &&
          M.Scratch.Values.readValues(*A).singleton() == L.W.Table)
        V.TableLoad = I.Slot;
      else if (S.DataIntact && A == memoryAddress(L.W.Cell, -8))
        V.Data = I.Slot;
      else if (A && A->ValueKind == Kind::StackAddress) {
        if (auto It = S.Spills.find(A->Value); It != S.Spills.end())
          V = It->second;
      }
      const auto &Base = S.From[I.Src];
      if (M[I.Src].ValueKind == Kind::Constant &&
          (Base.Literal || (M[I.Src] == L.W.Table && Base.TableLoad)) &&
          I.Offset >= 24 && I.Offset % 8 == 0) {
        V = Base;
        V.MethodLoad = I.Slot;
      }
    }
    S.From[I.Dst] = V;
  }
  if (I.Op == Operation::Store) {
    if (M[I.Dst].ValueKind != Kind::StackAddress) {
      retain(L, S, I);
      return;
    }
    if (auto A = memoryAddress(M[I.Dst], I.Offset)) {
      const auto Size = I.Semantics.MemoryWidth / kBitsPerByte;
      S.overwrite(L, A->Value, Size);
      if (I.Form == OperandForm::StoreReg && isWord(I) && S.From[I.Src])
        S.Spills[A->Value] = S.From[I.Src];
    }
  }
  applyTransfer(I, M, G.P.ExecutableImage, ScratchLoadPolicy::ProvenValues);
  M.Scratch.Memory.clear();
}

// A formatting argument can itself borrow a trait object. Reconstruct
// the object word of the actual record, including a reference relayed
// through a forwarding routine. Keep the argument and dispatcher in
// different frames. This is a binding, not a continuous route.
void Forward::capture(const Link &L) {
  const auto *Load = G.Index.find(L.Origin);
  const auto *Code = G.Index.find(after(*Load));
  if (!Code || !argumentPair(G, L.Origin))
    return;
  const auto Build = [&](State &S) -> std::optional<Value> {
    auto &M = S.M;
    transfer(L, S, *Load);
    if (G.guest(*Code)) {
      // argumentPair verified both stores of the tiny constructor.
      if (M[1].ValueKind != Kind::StackAddress || G.target(M[3]) != L.Callback)
        return {};
      const auto Arg = M[2];
      const auto *First = G.Index.find(*Code->CallTarget);
      transfer(L, S, *First);
      transfer(L, S, *G.Index.find(after(*First)));
      S.Via.push_back(Code->Slot);
      return Arg;
    }
    auto A = memoryAddress(M[kFramePointerRegister], Code->Offset);
    if (!A)
      return {};
    auto *I = Code;
    for (size_t N = 0; I && N < kCallXQualificationPrefix; ++N) {
      if (!G.charge() || I->BranchTarget || I->Op == Operation::Exit)
        return {};
      if (I->Call != CallKind::None) {
        if (G.guest(*I) &&
            G.target(M.Scratch.Values.readValues(*A).singleton()) == L.Callback)
          if (auto D = memoryAddress(*A, -8)) {
            S.Via.push_back(I->Slot);
            return M.Scratch.Values.readValues(*D).singleton();
          }
        return {};
      }
      transfer(L, S, *I);
      I = G.Index.find(after(*I));
    }
    return {};
  };
  auto connect = [&](llvm::ArrayRef<size_t> Setup) {
    State S{};
    S.M = G.initial();
    pushAbstractFrame(S.M.Registers, G.P);
    for (size_t N = 0; N < Setup.size(); ++N) {
      const auto &I = *G.Index.find(Setup[N]);
      if (!G.charge())
        return;
      auto Next = N + 1 < Setup.size() ? Setup[N + 1] : L.Origin;
      if (I.BranchTarget) {
        if (I.Op != Operation::Jump)
          if (auto Taken = decide(I, S.M))
            if (Next != (*Taken ? *I.BranchTarget : after(I)))
              return;
      } else if (I.Call != CallKind::None) {
        if (!G.permitsCall(I, S.M, Next == after(I)))
          return;
        if (Next != after(I)) {
          if (!G.guest(I) || Next != *I.CallTarget)
            return;
          S.Via.push_back(I.Slot);
          S.M.Registers[0] = {};
          S.From[0] = {};
          pushAbstractFrame(S.M.Registers, G.P);
        } else {
          retain(L, S, I);
          std::fill_n(S.M.Registers.begin(), callClobberedRegisterCount(I.Call),
                      Value{});
          std::fill_n(S.From.begin(), callClobberedRegisterCount(I.Call),
                      Provenance{});
        }
      } else {
        transfer(L, S, I);
      }
    }
    auto Arg = Build(S);
    if (!Arg || Arg->ValueKind != Kind::StackAddress)
      return;
    // Only pass the proved object reference chain and its actual
    // table literal. Do not seed arbitrary registers at callback entry.
    llvm::SmallDenseSet<uint64_t, 8> Chain;
    Value V = *Arg;
    for (size_t N = 0; N < kCallXQualificationProducerDepth &&
                       V.ValueKind == Kind::StackAddress;
         ++N) {
      auto A = memoryAddress(V);
      auto B = memoryAddress(V, 8);
      if (!A || !B)
        return;
      Chain.insert(A->Value);
      auto Data = S.M.Scratch.Values.readValues(*A).singleton();
      auto Table = S.M.Scratch.Values.readValues(*B).singleton();
      auto It = S.Spills.find(B->Value);
      if (Data.ValueKind != Kind::Unknown &&
          Table.ValueKind == Kind::Constant && It != S.Spills.end() &&
          It->second.Literal && !It->second.MethodLoad &&
          G.Materialized.contains(Table.Value) &&
          G.Index.find(*It->second.Literal)->Immediate == Table.Value) {
        S.Variant = *It->second.Literal + 1;
        S.Via.push_back(*It->second.Literal);
        Chain.insert(B->Value);
        auto Before = S.M.Scratch.Values;
        S.M.Scratch.clear();
        S.M.Scratch.Values.includeCells(Before, [&](const Value &Cell) {
          return Cell.ValueKind == Kind::StackAddress &&
                 Chain.contains(Cell.Value);
        });
        std::erase_if(S.Spills,
                      [&](const auto &P) { return !Chain.contains(P.first); });
        auto FP = S.M[kFramePointerRegister];
        S.M.Registers = {};
        S.M.Registers[kFramePointerRegister] = FP;
        S.From = {};
        S.M.Registers[1] = *Arg;
        S.M.Registers[2] = L.W.Base;
        S.M.Scratch.Values.writeValues(L.W.Cell, ProvenValueSet(L.W.Table));
        walk(L, std::move(S));
        return;
      }
      V = Data;
    }
  };
  // All alternatives are hints. Losing one at a join, or hitting the
  // search bound, never proves that it cannot occur.
  auto collect = [&](auto &Self, size_t End, Slots Tail,
                     unsigned Depth) -> void {
    auto Setup = G.prefix(End, kCallXQualificationPrefix);
    const auto Entry = Setup.empty() ? End : Setup.front();
    llvm::append_range(Setup, Tail);
    if (llvm::any_of(Setup,
                     [&](size_t S) { return G.Sources.Releases.contains(S); }))
      connect(Setup);
    if (Depth >= kCallXQualificationProducerDepth ||
        Setup.size() >= kCallXQualificationCone || Goals.empty())
      return;
    size_t Count = 0;
    for (size_t C : G.callers(Entry)) {
      if (++Count > kCallXQualificationCaptureCallers || !G.charge())
        break;
      Slots Next{C};
      llvm::append_range(Next, Setup);
      Self(Self, C, std::move(Next), Depth + 1);
    }
  };
  collect(collect, L.Origin, {}, 0);
}

// Some implementations pass the pair in adjacent argument registers,
// then save the words as separate spills. Do not equate the two spills
// by layout: require the actual method load, the same data argument,
// and the forwarded writer at the indirect handoff.
void Forward::directPair(const MedInstruction &I, const Writer &W,
                         Slots Evidence) {
  if (I.Dst < 3 || I.Dst >= kFirstCalleeSavedRegister || !G.Reachable[I.Slot] ||
      llvm::binary_search(G.Closure.PanicOnlyMaterializations, I.Slot))
    return;
  const auto *Call = G.Index.find(after(I));
  if (Call && Call->Op == Operation::Jump && Call->BranchTarget)
    Call = G.Index.find(*Call->BranchTarget);
  if (!Call || !G.guest(*Call))
    return;
  Evidence.push_back(Call->Slot);
  Link L{I.Slot, *Call->CallTarget, W, std::move(Evidence)};
  State S{};
  S.M = G.initial();
  S.M.Registers[2] = W.Base;
  S.M.Scratch.Values.writeValues(W.Cell, ProvenValueSet(W.Table));
  pushAbstractFrame(S.M.Registers, G.P);
  auto Setup = G.prefix(I.Slot, kCallXQualificationPrefix);
  for (auto [N, PC] : llvm::enumerate(Setup)) {
    const auto &P = *G.Index.find(PC);
    if (P.Call != CallKind::None)
      return;
    if (P.BranchTarget) {
      const auto Next = N + 1 < Setup.size() ? Setup[N + 1] : I.Slot;
      if (P.Op != Operation::Jump)
        if (auto Taken = decide(P, S.M))
          if ((*Taken ? *P.BranchTarget : after(P)) != Next)
            return;
    } else {
      transfer(L, S, P);
    }
  }
  transfer(L, S, I);
  if (!reference(L, S.M[1]) || S.M[I.Dst - 1].ValueKind != Kind::StackAddress)
    return;
  S.Pending = memoryAddress(S.M[I.Dst - 1]);
  if (!S.Pending)
    return;
  walk(L, std::move(S));
}

void Forward::follow(const Link &L) {
  State S{};
  S.M = G.initial();
  S.M.Registers[2] = L.W.Base;
  S.M.Scratch.Values.writeValues(L.W.Cell, ProvenValueSet(L.W.Table));
  walk(L, std::move(S));
}

void Forward::walk(const Link &L, State Initial) {
  Initial.PC = L.Callback;
  if (!enter(L.Callback, inputs(L, Initial), L, Initial))
    return;
  Initial.Context = Bound.size();
  pushAbstractFrame(Initial.M.Registers, G.P);
  Work.push_back(std::move(Initial));
  using Position = std::pair<size_t, size_t>;
  using Context = std::pair<Position, Position>;
  llvm::DenseSet<std::pair<Context, unsigned>> Seen;
  // Long counted loops can have many feasible side exits. Finish the
  // first pass through the other callers before unrolling those loops.
  std::deque<State> Deferred;
  while ((!Work.empty() || !Deferred.empty()) &&
         Seen.size() < kCallXQualificationSliceVisits && !Goals.empty()) {
    if (Work.empty())
      Work.swap(Deferred);
    auto S = std::move(Work.front());
    Work.pop_front();
    for (;;) {
      const auto *I = G.Index.find(S.PC);
      if (!I || !G.Reachable[S.PC] ||
          Seen.size() >= kCallXQualificationSliceVisits || !G.charge() ||
          (G.stops(*I) && !I->BranchTarget))
        break;
      // Two arms of a lowered select can share a later loop exit.
      // Keep the zero-trip arm separate from the unknown trip count.
      unsigned Zero = S.Laps << kRegisterCount;
      for (unsigned R = 0; R < kFramePointerRegister; ++R)
        if (S.M[R] == Value{Kind::Constant, 0})
          Zero |= 1u << R;
      if (!Seen.insert({{{S.PC, S.Context}, {S.Variant, S.Split}}, Zero})
               .second)
        break;
      if (I->Call != CallKind::None) {
        if (!G.permitsCall(*I, S.M, false))
          break;
        const bool Returns = G.permitsCall(*I, S.M, true);
        call(L, S, *I);
        if (!Returns)
          break;
      } else if (I->BranchTarget) {
        if (I->Op == Operation::Jump) {
          S.PC = *I->BranchTarget;
          continue;
        }
        if (auto Choice = decide(*I, S.M)) {
          const bool Taken = *Choice;
          if (Taken && *I->BranchTarget < S.PC) {
            if (++S.Laps > kCallXQualificationLoopLaps)
              break;
            if (S.Laps == kCallXQualificationEagerLaps) {
              S.PC = *I->BranchTarget;
              if (Deferred.size() < kCallXQualificationDeferredLoops)
                Deferred.push_back(std::move(S));
              break;
            }
          }
          S.PC = Taken ? *I->BranchTarget : after(*I);
          continue;
        }
        // This is a positive search. Queue pressure may discard an
        // alternative, but need not also discard the current arm.
        if (Work.size() >= kCallXQualificationCone) {
          S.PC = after(*I);
          continue;
        }
        Work.push_back(S);
        Work.back().PC = *I->BranchTarget;
        // Do not let a constant on the fallthrough of a lowered select
        // pre-empt the other arm at a common dispatch.
        if (*I->BranchTarget > S.PC)
          Work.back().Split = S.PC + 1;
      } else {
        transfer(L, S, *I);
      }
      S.PC = after(*I);
    }
  }
  Work.clear();
}

} // namespace

void proveFormatterBindings(Graph &G) {
  if (!G.Options.BorrowedFormatting || !G.Options.PrivateFrames ||
      !frameTranslationLimit(G.P.Low.TheVersion, G.P.Config))
    return;
  llvm::DenseMap<uint64_t, const Origins::Table *> Tables;
  for (const auto &T : G.Sources.Tables)
    Tables.try_emplace(T.Base, &T);
  // Walk direct incoming edges from actual writer installations. Do not
  // cross a return into a different invocation or guess an indirect edge.
  std::map<size_t, Writer> Writers;
  for (const auto &[PC, Released] : G.Sources.Releases)
    if (G.Reachable[PC] && Tables.contains(G.P.Low.Instructions[PC].Immediate))
      if (auto W = writer(G, PC))
        Writers.emplace(PC, *W);
  Forward F(G);
  llvm::DenseSet<size_t> Seen;
  llvm::SmallVector<std::pair<size_t, size_t>, 32> Work;
  for (const auto &[PC, W] : Writers) {
    G.WriterCallbacks.insert(W.Callback);
    for (auto Other : W.OtherCallbacks)
      G.WriterCallbacks.insert(Other);
    Work.emplace_back(PC, PC);
  }
  for (size_t N = 0; N < Work.size(); ++N) {
    auto [PC, Source] = Work[N];
    if (!Seen.insert(PC).second)
      continue;
    if (!G.charge())
      break;
    if (PC != Source && G.Sources.Releases.contains(PC)) {
      const auto V = G.P.Low.Instructions[PC].Immediate;
      const auto &W = Writers.at(Source);
      if (const auto Direct = G.target({Kind::Constant, V});
          Direct && argumentPair(G, PC)) {
        G.Dispatches[*Direct].push_back(
            {PC, W.Materialization, W.Entry, W.Callback});
        for (auto Other : W.OtherCallbacks)
          G.Dispatches[*Direct].push_back(
              {PC, W.Materialization, W.Entry, Other});
        F.binding(W.Callback, *Direct,
                  {PC, W.Materialization, W.Entry, W.Store});
        for (auto Other : W.OtherCallbacks)
          F.binding(Other, *Direct, {PC, W.Materialization, W.Entry, W.Store});
        Adapter A{};
        if (methodAdapter(G, *Direct, A, true)) {
          if (auto Origin = inlinePair(G, PC)) {
            const auto VTable = G.Index.find(*Origin)->Immediate;
            auto It = Tables.find(VTable);
            if (It != Tables.end() && !It->second->Methods.empty()) {
              auto Method = It->second->Methods.front();
              F.binding(A.Call, Method,
                        {*Origin, PC, W.Materialization, W.Entry, W.Callback,
                         *Direct});
              F.follow({*Origin, Method, W});
            }
          }
        }
        F.follow({PC, *Direct, W});
      }
      if (auto T = Tables.find(V);
          T != Tables.end() && !T->second->Methods.empty()) {
        Adapter A{};
        if (borrowedArgument(G, PC, A, false) && G.Reachable[A.Entry]) {
          auto Method = T->second->Methods.front();
          F.binding(A.Call, Method,
                    {PC, W.Materialization, W.Entry, W.Callback, A.Entry});
          F.follow({PC, Method, W});
        }
      }
    }
    for (auto T : G.Pred[PC])
      Work.emplace_back(T, Source);
    for (auto T : G.callers(PC))
      Work.emplace_back(T, Source);
  }
  for (auto &[Entry, Calls] : G.Callbacks) {
    llvm::sort(Calls);
    Calls.erase(std::unique(Calls.begin(), Calls.end()), Calls.end());
  }
}

// Find direct paths from relevant callback entries only.
static llvm::BitVector neededEntries(Graph &G) {
  Slots Work;
  for (auto &P : G.Report.Sites)
    if (P.Kind == CallXProofKind::Unresolved)
      Work.push_back(P.Slot);
  llvm::BitVector Seen(G.Reachable.size());
  while (!Work.empty()) {
    auto S = Work.pop_back_val();
    if (Seen[S])
      continue;
    if (!G.charge())
      break;
    Seen.set(S);
    llvm::append_range(Work, G.Pred[S]);
    llvm::append_range(Work, G.callers(S));
  }
  return Seen;
}

/// A selected formatting receiver is a separate scope, not proof of
/// an incoming call. It ties an actual trait method to the same installed
/// writer, with two independent, previously proved paired method reads.
/// No unobserved table layout or candidate target is used as an input.
void proveFormattingReceivers(Graph &G) {
  if (G.Dispatches.empty())
    return;
  auto Seen = neededEntries(G);
  Forward Captures(G);
  std::map<size_t, std::optional<Writer>> Writers;
  for (const auto &[PC, Dispatches] : G.Dispatches) {
    if (!Seen[PC])
      continue;
    for (auto &D : Dispatches) {
      auto [It, New] = Writers.try_emplace(D.Writer);
      if (New)
        It->second = writer(G, D.Writer);
      if (It->second && D.Call == It->second->Callback)
        Captures.capture({D.Argument, PC, *It->second});
    }
  }
  if (!G.Options.FormattingReceivers || G.WriterUses.empty())
    return;
  std::optional<Writer> W;
  size_t StringCall = 0, CharCall = 0;
  for (const auto &[PC, Methods] : G.WriterUses) {
    auto Str = Methods.find(24), Ch = Methods.find(32);
    if (Str == Methods.end() || Ch == Methods.end())
      continue;
    auto Candidate = writer(G, PC);
    if (!Candidate)
      return;
    if (W) {
      if (W->Table != Candidate->Table ||
          W->Cell.Value - W->Base.Value !=
              Candidate->Cell.Value - Candidate->Base.Value)
        return;
      continue;
    }
    W = *Candidate;
    StringCall = Str->second;
    CharCall = Ch->second;
  }
  if (!W)
    return;
  llvm::DenseMap<uint64_t, Slots> Methods;
  llvm::DenseSet<uint64_t> Tables;
  for (const auto &T : G.Sources.Tables)
    Tables.insert(T.Base);
  for (const auto &T : G.Sources.Tables) {
    if (!T.Methods.empty() && Seen[T.Methods.front()])
      Methods[T.Base].push_back(T.Methods.front());
    // A separately named supertrait can share the second method of
    // the receiver. It is still the first method of its own header.
    if (T.Methods.size() == 2 && Seen[T.Methods[1]]) {
      auto Link = G.supertrait(T.Base, T.Base + 5 * sizeof(uint64_t));
      if (Link && Tables.contains(*Link))
        Methods[T.Base].push_back(T.Methods[1]);
    }
  }
  if (Methods.empty())
    return;
  Forward F(G);
  for (const auto &I : G.P.Med.Instructions) {
    if (I.Op != Operation::LoadImm || I.Immediate % 8)
      continue;
    auto Found = Methods.find(I.Immediate);
    if (Found == Methods.end())
      continue;
    auto Installed = receiver(G, I);
    if (!Installed) {
      F.directPair(I, *W, {StringCall, CharCall});
      continue;
    }
    for (auto Method : Found->second)
      F.follow({I.Slot, Method, *W, {*Installed, StringCall, CharCall}});
  }
}

} // namespace neverd::sbf::callx

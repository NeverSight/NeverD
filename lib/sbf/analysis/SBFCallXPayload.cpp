//===- SBFCallXPayload.cpp - Tagged value handoff ------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Check a producer and a compatible tagged-payload consumer separately.
/// Only the borrowed payload crosses that boundary.
///
//===----------------------------------------------------------------------===//

#include "SBFCallXQualificationDetail.h"
#include "SBFCallXRouteFacts.h"

#include "llvm/ADT/STLExtras.h"

#include <algorithm>
#include <array>
#include <memory>
#include <optional>

namespace neverd::sbf::callx {
namespace {

/// The producer is itself a complete selected route ending in a verified
/// drop through [tagged + 7]. Borrow the value at the read, not the object
/// after the drop. Only the table word is transferred. No other memory
/// cell or register can pass between the two activations.
struct Payload {
  size_t Producer;
  RouteFacts::Tagged Read;
  std::shared_ptr<const SymbolicAddressSpace> Space;
};

static bool word(const MedInstruction &I) {
  return I.Op == Operation::Load &&
         I.Semantics.MemoryWidth == kDoubleWordBitWidth;
}

// A second lowering keeps the small discriminant in the preceding
// word, not the low bits of the pointer. Recover it only at a checked
// drop of the original box. The two loads have to address the same
// committed allocation, and the tag is read from that exact stack pair.
static std::optional<RouteFacts::Tagged>
explicitPayload(const Graph &G, const CallXProof &P, const MachineState &M) {
  auto Path = G.prefix(P.Slot, kCallXQualificationPrefix);
  if (Path.size() < 7)
    return {};
  auto Prev = [&](size_t N) -> const MedInstruction & {
    return *G.Index.find(Path[Path.size() - N]);
  };
  const auto &Obj = Prev(4), &Table = Prev(3), &Drop = Prev(2), &Data = Prev(1);
  if (!word(Obj) || !word(Table) || !word(Drop) || !word(Data) ||
      Obj.Src != kFramePointerRegister || Obj.Dst < kFirstCalleeSavedRegister ||
      Table.Src != Obj.Dst || Table.Offset != 8 || Data.Src != Obj.Dst ||
      Data.Offset || Data.Dst != 1 || Drop.Src != Table.Dst || Drop.Offset ||
      Drop.Dst != G.Index.find(P.Slot)->CallRegister || Table.Dst == Obj.Dst ||
      Drop.Dst == Obj.Dst)
    return {};
  const auto &Test = Prev(5), &Mask = Prev(6), &Read = Prev(7);
  if (Test.Op != Operation::Ne || Test.Form != OperandForm::BranchImm ||
      Test.Immediate != 3 || !Test.BranchTarget ||
      *Test.BranchTarget == Obj.Slot || !word(Read) ||
      Read.Src != kFramePointerRegister || Read.Offset + 8 != Obj.Offset ||
      Read.Dst != Test.Dst || Mask.Dst != Read.Dst ||
      Mask.Op != Operation::And || Mask.Form != OperandForm::DstImm ||
      Mask.Immediate != 255)
    return {};
  const auto A = memoryAddress(M[kFramePointerRegister], Obj.Offset);
  const auto Ptr = M[Obj.Dst];
  auto &V = M.Scratch.Values;
  if (!A || Ptr.ValueKind != Kind::SymbolicAddress || Ptr.Offset ||
      V.readValues(*A).singleton() != Ptr || !V.symbolicAddresses())
    return {};
  auto Tag = memoryAddress(*A, -8);
  auto Cell = memoryAddress(Ptr, 8);
  if (!Tag || !Cell ||
      V.loadValues(*Tag, 1).singleton() != Value{Kind::Constant, 3})
    return {};
  auto T = V.readValues(*Cell).singleton();
  if (T.ValueKind != Kind::Constant || !G.Materialized.contains(T.Value))
    return {};
  return RouteFacts::Tagged{Table.Slot, Ptr, T};
}

// Reading a tagged word somewhere on a path is not enough: the
// immediately loaded drop must be the one used by the final CALLX.
// In particular do not accept a coincidentally equal method on another
// object after an intervening call.
static bool feedsDrop(const Graph &G, const CallXProof &P, size_t Load) {
  const auto Register = G.Index.find(P.Slot)->CallRegister;
  for (size_t End = P.Witness.size() - 1; End; --End) {
    auto PC = P.Witness[End - 1];
    const auto &I = *G.Index.find(PC);
    if (I.Call != CallKind::None || I.Op == Operation::Exit)
      return false;
    if (I.Semantics.WritesDestination && I.Dst == Register)
      return word(I) && !I.Offset && I.Src == G.Index.find(Load)->Dst &&
             PC == after(*G.Index.find(Load)) && End >= 2 &&
             P.Witness[End - 2] == Load;
  }
  return false;
}

static std::optional<Payload> producer(const Graph &G) {
  llvm::SmallVector<const CallXProof *, 8> Candidates;
  for (const auto &P : G.Report.Sites)
    if (P.Kind == CallXProofKind::SelectedRoute && !P.Allocations.empty())
      Candidates.push_back(&P);
  llvm::stable_sort(Candidates, [](auto *L, auto *R) {
    return L->Witness.size() < R->Witness.size();
  });
  for (const auto *P : Candidates) {
    if (!G.charge(P->Witness.size()))
      break;
    CallXProof Replay;
    auto M = G.initial();
    RouteFacts Facts(G, Replay);
    llvm::SmallVector<unsigned, 64> R(P->Witness.begin(), P->Witness.end());
    auto Target = verifyRoute(G.P, R, M, Facts);
    if (!Target) {
      llvm::consumeError(Target.takeError());
      continue;
    }
    if (*Target != P->TargetSlot)
      continue;
    if (!Facts.Payload)
      Facts.Payload = explicitPayload(G, *P, M);
    if (!Facts.Payload || !feedsDrop(G, *P, Facts.Payload->Load))
      continue;
    const auto &Read = *Facts.Payload;
    for (const auto &T : G.Sources.Tables)
      if (T.Base == Read.Table.Value && T.Drop == *Target &&
          T.Methods.size() >= 2)
        return Payload{P->Slot, Read, M.Scratch.Values.symbolicAddresses()};
  }
  return {};
}

/// Follow both members of the original pair, including the data pointer
/// actually supplied in r1, not just the occurrence of a matching address.
class Decoder {
  Graph &G;
  const Payload &Box;
  Value Object;
  unsigned tag() const { return Box.Read.Pointer.Offset ? 1u : 3u; }
  llvm::DenseMap<size_t, CallXProof *> Goals;
  llvm::DenseMap<uint64_t, size_t> Adapters;
  struct State {
    MachineState M;
    Slots Evidence;
    enum Part { Unknown, Mask, Data, Table, Method };
    std::array<Part, kRegisterCount> Parts{};
    unsigned Tags = 15;
    Slots Effects;
  };
  void step(State &S, const MedInstruction &I);
  void accept(const State &S, const MedInstruction &Call);
  void callback(const State &S, const MedInstruction &Call);
  void decode(const MedInstruction &Start);

public:
  Decoder(Graph &G, const Payload &B)
      : G(G), Box(B),
        Object(*memoryAddress(B.Read.Pointer, -B.Read.Pointer.Offset)) {}
  void run();
};

void Decoder::step(State &S, const MedInstruction &I) {
  auto &M = S.M;
  if (tag() == 1 && I.Op == Operation::And && I.Form == OperandForm::DstImm &&
      I.Immediate == 3 && M[I.Dst] == Box.Read.Pointer) {
    // The borrowed allocation is aligned and the representation is base+1.
    M.Registers[I.Dst] = {Kind::Constant, 1};
    S.Parts[I.Dst] = State::Mask;
    S.Evidence.push_back(I.Slot);
    return;
  }
  auto V = State::Unknown;
  if (I.Op == Operation::Mov && I.Width == kDoubleWordBitWidth &&
      I.Form == OperandForm::DstSrc)
    V = S.Parts[I.Src];
  if (word(I)) {
    auto A = memoryAddress(M[I.Src], I.Offset);
    if (A == Object)
      V = State::Data;
    else if (A == memoryAddress(Object, 8))
      V = State::Table;
    else if (S.Parts[I.Src] == State::Table && M[I.Src] == Box.Read.Table &&
             (I.Offset == 24 || I.Offset == 32))
      V = State::Method;
    if (V != State::Unknown)
      S.Evidence.push_back(I.Slot);
  }
  if (I.Semantics.WritesDestination)
    S.Parts[I.Dst] = V;
  std::fill_n(S.Parts.begin(), callClobberedRegisterCount(I.Call),
              State::Unknown);
  if (I.Call != CallKind::None) {
    S.Effects.push_back(I.Slot);
    applyRegisterTransfer(I, M.Registers, G.P.ExecutableImage);
    return;
  }
  applyTransfer(I, M, G.P.ExecutableImage, ScratchLoadPolicy::ProvenValues);
  M.Scratch.Memory.clear();
}

void Decoder::accept(const State &S, const MedInstruction &Call) {
  auto It = Goals.find(Call.Slot);
  if (It == Goals.end() || S.Parts[1] != State::Data ||
      S.Parts[Call.CallRegister] != State::Method || S.Tags != (1u << tag()))
    return;
  auto Target = G.target(S.M[Call.CallRegister]);
  if (!Target || !llvm::binary_search(G.Closure.ReleasedSlots, *Target))
    return;
  auto &P = *It->second;
  P.Kind = CallXProofKind::PayloadBinding;
  P.TargetSlot = Target;
  P.Witness = {Box.Producer, Box.Read.Load};
  llvm::append_range(P.Witness, S.Evidence);
  llvm::append_range(P.PrivateEffects, S.Effects);
  Goals.erase(It);
}

/// Borrowed formatting can also package a reference to the *untagged*
/// object in a second trait object. Enter its actual adapter only when
/// both the reference and the corresponding method table reach the call.
void Decoder::callback(const State &S, const MedInstruction &Call) {
  if (!G.Options.BorrowedFormatting || S.Tags != (1u << tag()))
    return;
  const auto &M = S.M;
  auto invoke = [&](Value ObjectCell, Value Table) {
    if (Table.ValueKind != Kind::Constant || Table.Value % 8 ||
        ObjectCell.ValueKind != Kind::StackAddress ||
        M.Scratch.Values.readValues(ObjectCell).singleton() != Object)
      return;
    auto Found = Adapters.find(Table.Value);
    if (Found == Adapters.end())
      return;
    State Child = S;
    Child.Evidence.push_back(Call.Slot);
    Child.Evidence.push_back(Found->second);
    Child.Parts = {};
    std::fill_n(Child.M.Registers.begin(), kFramePointerRegister, Value{});
    Child.M.Registers[1] = ObjectCell;
    pushAbstractFrame(Child.M.Registers, G.P);
    auto *I = G.Index.find(Found->second);
    while (I && G.charge()) {
      if (I->Op == Operation::CallX) {
        accept(Child, *I);
        break;
      }
      if (!word(*I) && I->Op != Operation::Mov)
        break;
      step(Child, *I);
      I = G.Index.find(after(*I));
    }
  };
  for (unsigned R = 2; R < kFirstCalleeSavedRegister; ++R)
    invoke(M[R - 1], M[R]);
  if (M[5] != M[kFramePointerRegister])
    return;
  M.Scratch.Values.visitCells([&](const Value &A, const ProvenValueSet &V) {
    if (A.ValueKind != Kind::StackAddress)
      return;
    if (auto Next = memoryAddress(A, 8))
      invoke(V.singleton(), M.Scratch.Values.readValues(*Next).singleton());
  });
}

void Decoder::decode(const MedInstruction &Start) {
  auto *Read = &Start;
  while (Read && Read->Op == Operation::Mov &&
         Read->Dst >= kFirstCalleeSavedRegister &&
         Read->Dst < kFramePointerRegister && G.charge())
    Read = G.Index.find(after(*Read));
  if (!Read || Read->Src != 1 || Read->Offset)
    return;
  const bool Explicit = tag() == 3;
  if (Explicit
          ? Read->Op != Operation::Load ||
                Read->Semantics.MemoryWidth != kBitsPerByte || Read->Dst == 1
          : !word(*Read))
    return;
  State S{};
  S.M = G.initial();
  auto &V = S.M.Scratch.Values;
  V.setSymbolicAddresses(Box.Space);
  V.writeValues(*memoryAddress(Object, 8), ProvenValueSet(Box.Read.Table));
  bool NeedPointer = Explicit;
  if (Explicit) {
    S.M.Registers[Read->Dst] = {Kind::Constant, tag()};
    S.Parts[Read->Dst] = State::Mask;
  } else {
    S.M.Registers[Read->Dst] = Box.Read.Pointer;
  }
  S.Evidence = {Start.Slot, Read->Slot};
  auto *I = G.Index.find(after(*Read));
  for (size_t N = 0; I && N < kCallXQualificationPrefix; ++N) {
    if (!G.charge() || !G.Reachable[I->Slot])
      return;
    if (I->BranchTarget) {
      auto Take = I->Op == Operation::Jump ? std::optional<bool>(true)
                                           : decide(*I, S.M);
      if (!Take)
        return;
      if (I->Form == OperandForm::BranchImm && S.Parts[I->Dst] == State::Mask &&
          *I->BranchTarget != after(*I)) {
        S.Evidence.push_back(I->Slot);
        for (unsigned T = 0; T < 4; ++T)
          if (evaluateBranchCondition(I->Op, I->Width, T,
                                      operand(*I, S.M.Registers).Value) !=
              *Take)
            S.Tags &= ~(1u << T);
      }
      I = G.Index.find(*Take ? *I->BranchTarget : after(*I));
      continue;
    }
    if (NeedPointer) {
      // The low-byte switch must have isolated the observed variant
      // before any definition of the base or intervening memory effect.
      if (S.Tags != (1u << tag()) || !word(*I) || I->Src != 1 || I->Offset != 8)
        return;
      S.Evidence.push_back(I->Slot);
      S.M.Registers[I->Dst] = Box.Read.Pointer;
      S.Parts[I->Dst] = State::Unknown;
      NeedPointer = false;
      I = G.Index.find(after(*I));
      continue;
    }
    if (I->Op == Operation::CallX) {
      accept(S, *I);
      return;
    }
    if (G.guest(*I))
      callback(S, *I);
    if (G.stops(*I) || (I->Call != CallKind::None && !G.guest(*I)))
      return;
    if (I->Op == Operation::Store &&
        S.M[I->Dst].ValueKind != Kind::StackAddress)
      return;
    if (I->Op == Operation::LoadImm && I->Immediate % 8 == 0 &&
        Adapters.contains(I->Immediate))
      S.Evidence.push_back(I->Slot);
    step(S, *I);
    I = G.Index.find(after(*I));
  }
}

void Decoder::run() {
  for (auto &P : G.Report.Sites)
    if (P.Kind == CallXProofKind::Unresolved)
      Goals.try_emplace(P.Slot, &P);
  for (const auto &T : G.Sources.Tables)
    if (!T.Methods.empty() && G.Reachable[T.Methods.front()])
      Adapters.try_emplace(T.Base, T.Methods.front());
  for (const auto &I : G.P.Med.Instructions)
    if (G.Reachable[I.Slot] && G.entry(I.Slot)) {
      if (Goals.empty() || !G.charge())
        return;
      decode(I);
    }
}

} // namespace

void provePayloadBindings(Graph &G) {
  if (!G.Options.BorrowedPayloads || !G.Options.FreshAllocations ||
      !G.Options.PrivateFrames ||
      !frameTranslationLimit(G.P.Low.TheVersion, G.P.Config) ||
      !llvm::any_of(G.Report.Sites, [](const auto &P) {
        return P.Kind == CallXProofKind::Unresolved;
      }))
    return;
  if (auto B = producer(G); B && B->Space)
    Decoder(G, *B).run();
}

} // namespace neverd::sbf::callx

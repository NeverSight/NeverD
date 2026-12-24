//===- SBFCallXProjection.cpp - Method-load closure ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Close the set of active tables and demanded method offsets together.
/// A missing reaching definition must not narrow the set of callees.
///
//===----------------------------------------------------------------------===//

#include "SBFCallXQualificationDetail.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/Endian.h"

#include <optional>
#include <utility>
#include <vector>

namespace neverd::sbf::callx {

std::optional<uint64_t> Graph::supertrait(uint64_t Base, uint64_t Link) const {
  constexpr size_t Word = sizeof(uint64_t);
  const auto read = [&](uint64_t A) -> std::optional<uint64_t> {
    if (auto *Region = P.ExecutableImage.findRegion(A, Word, true))
      return llvm::support::endian::read64le(Region->Bytes.data() +
                                             (A - Region->Address));
    return {};
  };
  auto V = read(Link);
  if (!V || *V % Word || *V == Base || *V > UINT64_MAX - 4 * Word ||
      read(Base) != read(*V) || read(Base + Word) != read(*V + Word) ||
      read(Base + 2 * Word) != read(*V + 2 * Word) ||
      read(Link - Word) != read(*V + 3 * Word))
    return {};
  return V;
}

namespace {

constexpr auto Word = sizeof(uint64_t);

/// Under the projection premise, code addresses confined to table fields
/// are called by a load at that displacement from the table base in the
/// calling activation. A move does not change the demand. Unknown reaching
/// definitions (including a possible reload) demand *all* fields.
static bool demands(Graph &G, const MedInstruction &Call, Slots &Offsets) {
  // Negative places are private word spills below the frame pointer.
  using Point = std::pair<size_t, int>;
  llvm::SmallVector<Point, 8> Work{{Call.Slot, Call.CallRegister}};
  llvm::DenseSet<Point> Seen;
  while (!Work.empty()) {
    auto [At, R] = Work.pop_back_val();
    if (!Seen.insert({At, R}).second)
      continue;
    if (G.entry(At) || G.Pred[At].empty() ||
        Seen.size() > kCallXQualificationCone)
      return false;
    for (size_t PC : G.Pred[At]) {
      if (!G.charge())
        return false;
      const auto &I = *G.Index.find(PC);
      if (R < 0) {
        // A store through another register can still use a copy of
        // the frame pointer. Without an exact destination, demand all
        // fields instead of reading past a possible overwrite.
        if (I.Op == Operation::Store && I.Dst != kFramePointerRegister)
          return false;
        if (I.Op != Operation::Store || I.Offset >= R + int(Word) ||
            I.Offset + int(I.Semantics.MemoryWidth / kBitsPerByte) <= R) {
          Work.emplace_back(PC, R);
          continue;
        }
        if (I.Form != OperandForm::StoreReg || I.Offset != R ||
            I.Semantics.MemoryWidth != kDoubleWordBitWidth)
          return false;
        Work.emplace_back(PC, I.Src);
        continue;
      }
      if (unsigned(R) < callClobberedRegisterCount(I.Call))
        return false;
      if (!I.Semantics.WritesDestination || I.Dst != R) {
        Work.emplace_back(PC, R);
      } else if (I.Op == Operation::Mov && I.Form == OperandForm::DstSrc &&
                 I.Width == kDoubleWordBitWidth) {
        Work.emplace_back(PC, I.Src);
      } else if (I.Op == Operation::Load && I.Offset <= -int(Word) &&
                 I.Src == kFramePointerRegister && G.Options.PrivateFrames &&
                 I.Semantics.MemoryWidth == kDoubleWordBitWidth) {
        Work.emplace_back(PC, I.Offset);
      } else if (I.Op == Operation::Load && I.Offset >= 0 && I.Dst == R &&
                 I.Src != kFramePointerRegister &&
                 I.Semantics.MemoryWidth == kDoubleWordBitWidth &&
                 I.Offset % Word == 0) {
        Offsets.push_back(I.Offset);
      } else if (I.Op != Operation::LoadImm) {
        return false;
      }
    }
  }
  return true;
}

/// A table and a load are separate prerequisites. Releasing every method
/// on observing just the table address would turn a cycle of unused
/// callbacks into evidence for its own reachability.
class Projection {
  Graph &G;
  struct Row {
    uint64_t Base;
    llvm::SmallVector<std::pair<size_t, size_t>, 4> Fields;
    Slots Links;
  };
  std::vector<Row> Rows;
  llvm::DenseMap<uint64_t, size_t> Bases;
  llvm::DenseMap<uint64_t, Slots> Owners;
  llvm::DenseMap<uint64_t, size_t> Code;
  llvm::DenseSet<uint64_t> Embedded;
  llvm::BitVector Active;
  llvm::BitVector Seen;
  Slots Work;
  llvm::DenseMap<size_t, Slots> Pending;
  llvm::DenseSet<size_t> Needed;
  bool All = false;
  bool addTables();
  bool origins();
  void release(size_t PC) {
    if (G.Reachable[PC] && !Seen[PC]) {
      Seen.set(PC);
      Work.push_back(PC);
    }
  }
  bool activate(size_t Index);
  bool reference(uint64_t Address);
  void demand(const MedInstruction &I);

public:
  explicit Projection(Graph &G) : G(G), Seen(G.Reachable.size()) {}
  void run();
};

/// Besides trait vtables, some boxed objects install a plain array of
/// function pointers in their first word. Require an actual installation
/// in the returned object and a contiguous prefix of code words. A packed
/// occurrence or a code word not covered by a row stays unconditionally
/// available. Do not join two separately installed tables.
bool Projection::addTables() {
  for (auto [A, Slot] : G.Sources.CodeWords)
    Code.try_emplace(A, Slot);
  const auto name = [&](uint64_t Base) {
    if (Bases.try_emplace(Base, Rows.size()).second)
      Rows.push_back(Row{Base, {}, {}});
  };
  for (const auto &T : G.Sources.Tables)
    name(T.Base);
  const auto Headers = Rows.size();
  for (const auto &I : G.P.Med.Instructions) {
    if (I.Op != Operation::LoadImm || I.Immediate % Word ||
        !Code.contains(I.Immediate) || !Code.contains(I.Immediate + Word))
      continue;
    auto *S = G.Index.find(after(I));
    if (!S || S->Op != Operation::Store || S->Form != OperandForm::StoreReg ||
        S->Src != I.Dst || S->Dst != kReturnRegister || S->Offset ||
        S->Semantics.MemoryWidth != kDoubleWordBitWidth)
      continue;
    for (auto *E = G.Index.find(after(*S)); E; E = G.Index.find(after(*E))) {
      if (!G.charge())
        return false;
      if (E->Op == Operation::Exit) {
        name(I.Immediate);
        break;
      }
      if (E->Op == Operation::Store && E->Dst == kReturnRegister &&
          E->Offset >= int(Word))
        continue;
      if (E->Op != Operation::Load || E->Src != kFramePointerRegister ||
          E->Dst == kReturnRegister)
        break;
    }
  }
  for (size_t N = 0; N < Rows.size(); ++N) {
    auto &R = Rows[N];
    const auto B = R.Base;
    const auto own = [&](uint64_t A) {
      Owners[A].push_back(N);
      if (auto It = Code.find(A); It != Code.end())
        R.Fields.emplace_back(A - B, It->second);
    };
    const unsigned Header = N < Headers ? 3 : 0;
    for (unsigned K = 0; K < Header; ++K)
      own(B + K * Word);
    for (auto A = B + Header * Word;; A += Word) {
      if (!G.charge())
        return false;
      // A second independently named header, or a descriptor installed
      // in an object returned by a constructor, starts a new row. Under
      // the projection premise a method belongs to its own row only.
      if (A != B && Bases.contains(A))
        break;
      if (Code.contains(A)) {
        own(A);
        continue;
      }
      // A supertrait link can separate groups of code words. Recognize
      // it only between methods, with the same drop, size, alignment and
      // an already shared method. Otherwise the run ends here.
      if (!Header || !Code.contains(A + Word) || !Code.contains(A - Word))
        break;
      auto V = G.supertrait(B, A);
      if (!V || !Bases.contains(*V) || Bases.lookup(*V) >= Headers)
        break;
      R.Links.push_back(Bases.lookup(*V));
      Embedded.insert(A);
      own(A);
    }
  }
  Active.resize(Rows.size());
  return true;
}

bool Projection::activate(size_t Index) {
  Slots Q{Index};
  while (!Q.empty()) {
    size_t N = Q.pop_back_val();
    if (Active[N])
      continue;
    auto &R = Rows[N];
    if (!G.charge(R.Fields.size() + R.Links.size() + 1))
      return false;
    Active.set(N);
    llvm::append_range(Q, R.Links);
    for (auto [Offset, Target] : R.Fields) {
      if (All || Needed.contains(Offset))
        release(Target);
      else
        Pending[Offset].push_back(Target);
    }
  }
  return true;
}

bool Projection::reference(uint64_t Address) {
  // An exact base can be projected. An ambiguous interior reference
  // keeps the whole containing row live, not merely the next method.
  if (auto It = Bases.find(Address & ~(Word - 1));
      It != Bases.end() && !(Address % Word))
    return activate(It->second);
  auto It = Owners.find(Address & ~(Word - 1));
  if (It == Owners.end())
    return true;
  for (size_t N : It->second) {
    if (!activate(N) || !G.charge(Rows[N].Fields.size()))
      return false;
    for (auto [Offset, Target] : Rows[N].Fields)
      release(Target);
  }
  return true;
}

bool Projection::origins() {
  for (auto [A, S] : G.Sources.CodeWords)
    if (!Owners.contains(A))
      release(S);
  const auto Text = G.P.Low.TextAddress;
  const auto Bytes = G.P.Low.Instructions.size() * kInstructionSize;
  for (const auto &Reg : G.P.ExecutableImage.regions()) {
    for (size_t J = 0; J + Word <= Reg.Bytes.size(); ++J) {
      const auto A = Reg.Address + J;
      if ((A >= Text && A - Text < Bytes) || Embedded.contains(A))
        continue;
      const auto V = llvm::support::endian::read64le(Reg.Bytes.data() + J);
      if (!reference(V))
        return false;
    }
  }
  return true;
}

void Projection::demand(const MedInstruction &I) {
  if (All || G.WriterCallbacks.contains(I.Slot))
    return;
  Slots Offsets;
  if (!demands(G, I, Offsets)) {
    All = true;
    for (const auto &[Offset, Targets] : Pending)
      for (auto S : Targets)
        release(S);
    Pending.clear();
    return;
  }
  for (auto Offset : Offsets) {
    if (!Needed.insert(Offset).second)
      continue;
    if (auto It = Pending.find(Offset); It != Pending.end()) {
      for (auto S : It->second)
        release(S);
      Pending.erase(It);
    }
  }
}

void Projection::run() {
  if (!addTables() || Rows.empty() || !origins())
    return;
  release(G.P.Low.EntrySlot);
  while (!Work.empty()) {
    if (!G.charge())
      return;
    const auto PC = Work.pop_back_val();
    const auto &I = *G.Index.find(PC);
    if (I.Op == Operation::CallX)
      demand(I);
    if (I.BranchTarget)
      release(*I.BranchTarget);
    if (!G.stops(I) && G.Index.find(after(I)))
      release(after(I));
    if (I.CallTarget && G.Index.find(*I.CallTarget))
      release(*I.CallTarget);
    if (I.Op != Operation::LoadImm &&
        !(I.Op == Operation::Mov && I.Form == OperandForm::DstImm))
      continue;
    if (llvm::binary_search(G.Closure.PanicOnlyMaterializations, PC))
      continue;
    if (auto Method = G.BorrowedMethods.find(PC);
        Method != G.BorrowedMethods.end()) {
      release(Method->second);
      continue;
    }
    const uint64_t V = I.Width == 32 ? uint32_t(I.Immediate) : I.Immediate;
    if (auto S = G.target({Kind::Constant, V}))
      release(*S);
    if (!reference(V))
      return;
  }
  for (auto &P : G.Report.Sites)
    if (P.Kind == CallXProofKind::Unresolved && !Seen[P.Slot])
      P.Kind = CallXProofKind::ProjectedDispatch;
}

} // namespace

void proveProjectedDispatch(Graph &G) {
  if (llvm::any_of(G.Report.Sites, [](const auto &P) {
        return P.Kind == CallXProofKind::Unresolved;
      }))
    Projection(G).run();
}

} // namespace neverd::sbf::callx

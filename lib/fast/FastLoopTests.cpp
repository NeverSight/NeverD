//===- FastLoopTests.cpp - The test a loop goes round on ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "FastLoopTests.h"

#include "neverd/fast/Limits.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <optional>

using namespace neverd;
using namespace neverd::fast;

namespace {

/// Says a value of one block again over what another block starts with.
class Retold {
public:
  Retold(const FunctionBody &Body, const FunctionFlow &Flow, ValueGraph &Values)
      : Body(Body), Flow(Flow), Values(Values) {}

  /// The test \p V of the block \p Latch over what the registers hold
  /// where \p Head next starts, which is what Latch leaves in them: nothing
  /// where the test reads memory, a call's result, or a register that
  /// Latch changed other than by a constant and left nowhere. It names only
  /// registers that are read from where Head starts on: those are the ones
  /// every block that leads to Head gives a value.
  std::optional<Value> atHead(Value V, uint32_t Latch, uint32_t Head) {
    Budget = fast::limits::kMaxLoopTestNodes;
    // What the head starts with is named in this search's values only:
    // nothing of the head's own is looked through for it.
    Gathered.push_back(Head);
    const llvm::ArrayRef<CellValue> Outs = Body.outs(Body.Blocks[Latch]);
    return retell(
        V, Latch,
        [&](Value Old, unsigned Size) {
          return before(Old, Size, Latch, Head);
        },
        [&](Value Whole) -> Value {
          // What Latch leaves in a register is what the register holds
          // where Head starts; so are the low bytes it widened to fill
          // the register.
          const unsigned Size = Values.node(Whole).Size;
          for (const CellValue &Out : Outs) {
            if (!Flow.liveIn(Head, Out.Cell))
              continue;
            if (Out.V == Whole)
              return entryOf(Out.Cell, Head, Size);
            if (const ValueNode &W = Values.node(Out.V);
                W.Kind == ValueKind::Operation && W.Opcode == NdOp::INT_ZEXT &&
                W.A == Whole)
              return Values.bytes(entryOf(Out.Cell, Head, W.Size), 0, Size);
          }
          return NoValue;
        });
  }

  /// The value \p V over what \p To starts with, over what the block
  /// \p From starts with, as From leaves the registers for To: nothing
  /// where it reads a register a call of From took.
  std::optional<Value> through(Value V, uint32_t To, uint32_t From) {
    Budget = fast::limits::kMaxLoopTestNodes;
    return retell(
        V, To,
        [&](Value Entry, unsigned Size) -> std::optional<Value> {
          const ValueNode &N = Values.node(Entry);
          const std::optional<Value> Whole = left(From, N.A, N.Size, NoValue);
          if (!Whole)
            return std::nullopt;
          return Values.bytes(*Whole, 0, Size);
        },
        [](Value) { return NoValue; });
  }

  /// Starts on another loop: what was met of the last one says nothing of
  /// it, and a search through all of a large function's would be long.
  void forget() {
    Entries.clear();
    Gathered.clear();
  }

  /// What the register \p Cell of \p Size bytes holds where \p Block
  /// starts: the value the block's own values name it by, where its test,
  /// what it returns or what it leaves in a register reads it, so that it
  /// is one value however it is come by; else one of this search's own.
  /// Asking the graph would index every first read of the function.
  Value entryOf(uint32_t Cell, uint32_t Block, unsigned Size) {
    const auto Met = [&] {
      const auto *At = llvm::find_if(Entries, [&](Value V) {
        const ValueNode &N = Values.node(V);
        return N.A == Cell && N.B == Block && N.Size == Size;
      });
      return At == Entries.end() ? NoValue : *At;
    };
    Value V = Met();
    if (V == NoValue && !llvm::is_contained(Gathered, Block)) {
      Gathered.push_back(Block);
      const BlockBody &B = Body.Blocks[Block];
      for (const CellValue &Out : Body.outs(B))
        gather(Out.V);
      if (const llvm::ArrayRef<Statement> Of = Body.statements(B); !Of.empty())
        Flow.forEachUse(
            Body, Of.back(), [&](Value Read) { gather(Read); },
            /*Written=*/true);
      V = Met();
    }
    if (V == NoValue)
      Entries.push_back(V = Values.entryApart(Cell, Block, Size));
    return V;
  }

  /// Whether the truth values \p A and \p B are one: the same value, or
  /// the same two values compared for equality either way round.
  bool same(Value A, Value B) const {
    if (A == B)
      return true;
    const ValueNode &L = Values.node(A), &R = Values.node(B);
    return L.Kind == ValueKind::Operation && R.Kind == ValueKind::Operation &&
           L.Opcode == R.Opcode &&
           (L.Opcode == NdOp::INT_EQUAL || L.Opcode == NdOp::INT_NOTEQUAL) &&
           L.A == R.B && L.B == R.A;
  }

  /// Whether \p V is zero or is not, where that is known of it: a number,
  /// or one value compared for equality with itself moved by a constant.
  std::optional<bool> truth(Value V) {
    if (const std::optional<uint64_t> Bits = Values.asConstant(V))
      return *Bits != 0;
    const ValueNode &N = Values.node(V);
    if (N.Kind != ValueKind::Operation ||
        (N.Opcode != NdOp::INT_EQUAL && N.Opcode != NdOp::INT_NOTEQUAL))
      return std::nullopt;
    uint64_t Left = 0, Right = 0;
    const Value First = base(N.A, Left), Second = base(N.B, Right);
    if (First != Second)
      return std::nullopt;
    const unsigned Bits = Values.node(N.A).Size * 8;
    const uint64_t Mask = Bits >= 64 ? ~uint64_t(0) : (uint64_t(1) << Bits) - 1;
    return (((Left ^ Right) & Mask) == 0) == (N.Opcode == NdOp::INT_EQUAL);
  }

private:
  const FunctionBody &Body;
  const FunctionFlow &Flow;
  ValueGraph &Values;
  unsigned Budget = 0;
  /// The registers met as blocks start with them, and the blocks whose
  /// values were looked through for theirs.
  llvm::SmallVector<Value, 16> Entries;
  llvm::SmallVector<uint32_t, 8> Gathered;

  /// Keeps the registers \p Root reads as a block starts with them.
  void gather(Value Root) {
    llvm::SmallVector<Value, 8> Work{Root};
    for (unsigned Seen = 0;
         !Work.empty() && Seen < fast::limits::kMaxLoopTestNodes; ++Seen) {
      const Value V = Work.pop_back_val();
      const ValueNode &N = Values.node(V);
      switch (N.Kind) {
      case ValueKind::Entry:
        if (!llvm::is_contained(Entries, V))
          Entries.push_back(V);
        break;
      case ValueKind::Load:
        Work.push_back(N.A);
        break;
      case ValueKind::Operation:
        Work.push_back(N.A);
        if (N.B != NoValue)
          Work.push_back(N.B);
        if (N.C != NoValue)
          Work.push_back(N.C);
        break;
      default:
        break;
      }
    }
  }

  /// Whether \p Opcode computes a whole number or a truth value from whole
  /// numbers and truth values, and cannot fail.
  static bool wholeNumbers(NdOp Opcode) {
    switch (Opcode) {
    case NdOp::INT_ADD:
    case NdOp::INT_SUB:
    case NdOp::INT_AND:
    case NdOp::INT_OR:
    case NdOp::INT_XOR:
    case NdOp::INT_LEFT:
    case NdOp::INT_RIGHT:
    case NdOp::INT_ASHR:
    case NdOp::INT_MULT:
    case NdOp::INT_EQUAL:
    case NdOp::INT_NOTEQUAL:
    case NdOp::INT_LESS:
    case NdOp::INT_SLESS:
    case NdOp::INT_LESSEQUAL:
    case NdOp::INT_SLESSEQUAL:
    case NdOp::INT_ZEXT:
    case NdOp::INT_SEXT:
    case NdOp::INT_NEGATE:
    case NdOp::INT_NOT:
    case NdOp::INT_NEG2:
    case NdOp::INT_CARRY:
    case NdOp::INT_SOVF:
    case NdOp::INT_SBOR:
    case NdOp::BOOL_AND:
    case NdOp::BOOL_OR:
    case NdOp::BOOL_XOR:
    case NdOp::BOOL_NOT:
    case NdOp::SUBBYTES:
      return true;
    default:
      return false;
    }
  }

  /// \p V less the number it adds, which goes to \p Added: \p V itself,
  /// adding nothing, where it is no such sum. The low bytes of a sum are
  /// the sum of the low bytes.
  Value base(Value V, uint64_t &Added) {
    Added = 0;
    const ValueNode N = Values.node(V);
    if (N.Kind != ValueKind::Operation || N.B == NoValue)
      return V;
    const std::optional<uint64_t> K = Values.asConstant(N.B);
    if (!K || Values.node(N.B).Aux != ValueGraph::NotAddress)
      return V;
    if (N.Opcode == NdOp::SUBBYTES && *K == 0) {
      const Value Of = base(N.A, Added);
      return Of == N.A ? V : Values.bytes(Of, 0, N.Size);
    }
    if (N.Opcode != NdOp::INT_ADD)
      return V;
    Added = *K;
    return N.A;
  }

  /// What the block \p Id leaves in the register \p Cell of \p Size bytes,
  /// over what the block starts with; nothing where a call of the block
  /// took the register. \p Same is the register as the block starts with
  /// it, where the caller has that value.
  std::optional<Value> left(uint32_t Id, uint32_t Cell, unsigned Size,
                            Value Same) {
    const BlockBody &B = Body.Blocks[Id];
    const auto Of = [&](llvm::ArrayRef<CellValue> In) -> const CellValue * {
      const auto At =
          llvm::find_if(In, [&](const CellValue &C) { return C.Cell == Cell; });
      return At == In.end() ? nullptr : &*At;
    };
    const CellValue *Held = Of(Body.outs(B));
    if (!Held)
      Held = Of(Body.facts(B));
    if (Held) {
      if (Values.node(Held->V).Size != Size)
        return std::nullopt;
      return Held->V;
    }
    if (Cell < 64 ? ((B.Lost >> Cell) & 1) != 0 : B.WideLost)
      return std::nullopt;
    return Same != NoValue ? Same : entryOf(Cell, Id, Size);
  }

  /// The \p Size low bytes of \p Old, a register as \p Latch starts with
  /// it, over what a register read from where \p Head next starts holds
  /// there.
  std::optional<Value> before(Value Old, unsigned Size, uint32_t Latch,
                              uint32_t Head) {
    const ValueNode Entry = Values.node(Old);
    const auto Now = [&](uint32_t Cell) {
      return Values.bytes(entryOf(Cell, Head, Entry.Size), 0, Size);
    };
    // The register itself: as it was, or moved by a number, all of it or
    // its low half with the rest cleared, as a write of a register's low
    // half clears it.
    if (const std::optional<Value> Out = left(Latch, Entry.A, Entry.Size, Old);
        Out && Flow.liveIn(Head, Entry.A)) {
      if (*Out == Old)
        return Now(Entry.A);
      Value Sum = *Out;
      if (const ValueNode &N = Values.node(Sum);
          N.Kind == ValueKind::Operation && N.Opcode == NdOp::INT_ZEXT)
        Sum = N.A;
      const unsigned Moved = Values.node(Sum).Size;
      uint64_t By = 0;
      if (Moved >= Size && base(Sum, By) == Values.bytes(Old, 0, Moved))
        return Values.operation(NdOp::INT_ADD, Size, Now(Entry.A),
                                Values.constant(uint64_t(0) - By, Size));
    }
    // Or another register it was copied to.
    for (const CellValue &Copy : Body.outs(Body.Blocks[Latch]))
      if (Copy.V == Old && Flow.liveIn(Head, Copy.Cell))
        return Now(Copy.Cell);
    return std::nullopt;
  }

  /// \p V, a value over what the block \p Of starts with, with each
  /// register it reads there replaced by what \p Register gives for it,
  /// and any value \p Known gives another for replaced by that.
  template <typename RegisterT, typename KnownT>
  std::optional<Value> retell(Value V, uint32_t Of, RegisterT &&Register,
                              KnownT &&Known) {
    if (!Budget)
      return std::nullopt;
    --Budget;
    const ValueNode N = Values.node(V);
    // Whole numbers no wider than a register.
    if (N.Size > sizeof(uint64_t))
      return std::nullopt;
    if (N.Kind == ValueKind::Constant)
      return V;
    if (N.Kind != ValueKind::Entry)
      if (const Value Is = Known(V); Is != NoValue)
        return Is;
    switch (N.Kind) {
    case ValueKind::Entry:
      if (N.B != Of)
        return std::nullopt;
      return Register(V, N.Size);
    case ValueKind::Operation: {
      if (!wholeNumbers(N.Opcode))
        return std::nullopt;
      // The low bytes of a register are asked for as such: a register
      // whose low half alone is known still has them.
      if (N.Opcode == NdOp::SUBBYTES &&
          Values.asConstant(N.B) == std::optional<uint64_t>(0))
        if (const ValueNode &Whole = Values.node(N.A);
            Whole.Kind == ValueKind::Entry && Whole.B == Of)
          return Register(N.A, N.Size);
      const std::optional<Value> A = retell(N.A, Of, Register, Known);
      if (!A)
        return std::nullopt;
      std::optional<Value> B = NoValue, C = NoValue;
      if (N.B != NoValue && !(B = retell(N.B, Of, Register, Known)))
        return std::nullopt;
      if (N.C != NoValue && !(C = retell(N.C, Of, Register, Known)))
        return std::nullopt;
      if (N.Opcode == NdOp::SUBBYTES) {
        const std::optional<uint64_t> Offset = Values.asConstant(*B);
        if (!Offset || *Offset + N.Size > Values.node(*A).Size)
          return std::nullopt;
        return Values.bytes(*A, static_cast<unsigned>(*Offset), N.Size);
      }
      // A value moved by a number is equal to a number where the value is
      // equal to that number moved back.
      if (N.Opcode == NdOp::INT_EQUAL || N.Opcode == NdOp::INT_NOTEQUAL) {
        uint64_t Added = 0;
        const Value Base = base(*A, Added);
        const std::optional<uint64_t> K = Values.asConstant(*B);
        if (K && Base != *A && Values.node(*B).Aux == ValueGraph::NotAddress)
          return Values.operation(
              N.Opcode, N.Size, Base,
              Values.constant(*K - Added, Values.node(*A).Size));
      }
      return Values.operation(N.Opcode, N.Size, *A, *B, *C);
    }
    default:
      // Memory, a call's result, an address of the frame.
      return std::nullopt;
    }
  }
};

} // namespace

void fast::findLoopTests(const FunctionGraph &Graph, const FunctionBody &Body,
                         const FunctionStructure &Structure,
                         const FunctionFlow &Flow, ValueGraph &Values,
                         std::vector<LoopTest> &Tests) {
  Tests.clear();
  Retold Again(Body, Flow, Values);
  for (uint32_t Head : Graph.Order) {
    // A loop entered only where blocks of the function lead to its head:
    // not where unwinding does, and not where the function starts, which
    // its caller enters with registers nothing here tells of.
    if (!Structure.HeadsLoop[Head] || Graph.Blocks[Head].ExceptionEntry ||
        Head == Graph.Entry)
      continue;
    // One edge back to the head, and the blocks that enter the loop.
    uint32_t Latch = NoBlock;
    bool One = true;
    llvm::SmallVector<uint32_t, 4> Enter;
    for (uint32_t Pred : Graph.preds(Graph.Blocks[Head])) {
      if (!Structure.inLoop(Pred, Head)) {
        Enter.push_back(Pred);
        continue;
      }
      One &= Latch == NoBlock;
      Latch = Pred;
    }
    if (Latch == NoBlock || !One || Enter.empty())
      continue;
    const Block &G = Graph.Blocks[Latch];
    const llvm::ArrayRef<Statement> Statements =
        Body.statements(Body.Blocks[Latch]);
    if (Statements.empty() || Statements.back().Kind != StatementKind::Branch ||
        G.Taken == NoBlock || G.Next == NoBlock || G.Taken == G.Next ||
        G.CaseCount != 0)
      continue;
    Again.forget();
    const bool Fails = G.Next == Head;
    if ((Fails ? G.Next : G.Taken) != Head ||
        Structure.inLoop(Fails ? G.Taken : G.Next, Head))
      continue;
    const std::optional<Value> Test =
        Again.atHead(Statements.back().A, Latch, Head);
    if (!Test)
      continue;
    // Each block that enters the loop leaves the registers so that the
    // test sends the loop round.
    const bool Holds = llvm::all_of(Enter, [&](uint32_t From) {
      const std::optional<Value> First = Again.through(*Test, Head, From);
      const std::optional<bool> Is = First ? Again.truth(*First) : std::nullopt;
      return Is && *Is != Fails;
    });
    if (Holds) {
      Tests.push_back(
          {Head, Latch, *Test, Fails, NoBlock, NoBlock, false, NoBlock});
      continue;
    }
    // Or one test decides whether the loop is entered, and it is the
    // loop's own as the registers stand there: the block that enters the
    // loop ends with it, or is the one block one way of it leads to.
    if (Enter.size() != 1)
      continue;
    const auto Asks = [&](uint32_t Id) -> const Statement * {
      const Block &B = Graph.Blocks[Id];
      const llvm::ArrayRef<Statement> Of = Body.statements(Body.Blocks[Id]);
      return !Of.empty() && Of.back().Kind == StatementKind::Branch &&
                     B.CaseCount == 0 && B.Taken != B.Next &&
                     B.Taken != NoBlock && B.Next != NoBlock
                 ? &Of.back()
                 : nullptr;
    };
    uint32_t Guard = Enter.front(), Enters = NoBlock, To = Head;
    std::optional<Value> There = Again.through(*Test, Head, Guard);
    if (!Asks(Guard)) {
      // The block runs straight on into the loop.
      const Block &Runs = Graph.Blocks[Guard];
      if (Runs.CaseCount != 0 ||
          (Runs.Taken != NoBlock && Runs.Next != NoBlock))
        continue;
      Enters = To = Guard;
      Guard = Structure.OnlyFrom[Enters];
      if (Guard == NoBlock || Guard == Enters || !Asks(Guard) || !There ||
          Graph.preds(Graph.Blocks[Enters]).size() != 1 ||
          Graph.Blocks[Enters].ExceptionEntry)
        continue;
      There = Again.through(*There, Enters, Guard);
    }
    const Block &Asked = Graph.Blocks[Guard];
    if (!There)
      continue;
    // The test as it sends the loop round, against the guard's as it leads
    // to the loop.
    const Value Round =
        Fails ? Values.operation(NdOp::BOOL_NOT, 1, *There) : *There;
    const Value Asking = Asks(Guard)->A;
    const Value Leads = Asked.Taken == To
                            ? Asking
                            : Values.operation(NdOp::BOOL_NOT, 1, Asking);
    if (!Again.same(Round, Leads))
      continue;
    // Where the way past the loop and the way out of the loop each only
    // return: whether they return one value where the loop is not gone
    // round, the registers then standing where the loop ends as the way
    // into it left them.
    const uint32_t Past = Asked.Taken == To ? Asked.Next : Asked.Taken;
    const uint32_t After = Fails ? G.Taken : G.Next;
    const auto Returns = [&](uint32_t Id) -> const Statement * {
      const Block &B = Graph.Blocks[Id];
      const llvm::ArrayRef<Statement> Of = Body.statements(Body.Blocks[Id]);
      return B.Taken == NoBlock && B.Next == NoBlock && B.CaseCount == 0 &&
                     !B.ExceptionEntry && !Structure.HeadsLoop[Id] &&
                     Of.size() == 1 && Of.front().Kind == StatementKind::Return
                 ? &Of.front()
                 : nullptr;
    };
    bool OneReturn = false;
    if (const Statement *First = Returns(Past), *Second = Returns(After);
        First && Second && Past != After &&
        Flow.returnsInteger(*First) == Flow.returnsInteger(*Second) &&
        Flow.returnsFloat(*First) == Flow.returnsFloat(*Second)) {
      const int Operand = Flow.returnsInteger(*First) ? 0
                          : Flow.returnsFloat(*First) ? 2
                                                      : -1;
      OneReturn = Operand < 0;
      if (!OneReturn) {
        const std::optional<Value> Skipped =
            Again.through(Body.operands(*First)[Operand], Past, Guard);
        std::optional<Value> Entered =
            Again.through(Body.operands(*Second)[Operand], After,
                          Enters != NoBlock ? Enters : Guard);
        if (Entered && Enters != NoBlock)
          Entered = Again.through(*Entered, Enters, Guard);
        OneReturn = Skipped && Entered && *Skipped == *Entered;
      }
    }
    // Or each comes, through blocks that only give registers values, to
    // one block, and every register read from there on holds the same
    // either way where the loop is not gone round.
    const auto Runs = [&](uint32_t Id) {
      const Block &B = Graph.Blocks[Id];
      return Body.Blocks[Id].StatementCount == 0 && B.CaseCount == 0 &&
                     !B.ExceptionEntry &&
                     (B.Taken == NoBlock) != (B.Next == NoBlock)
                 ? (B.Taken != NoBlock ? B.Taken : B.Next)
                 : NoBlock;
    };
    llvm::SmallVector<uint32_t, 4> Skips{Past}, Leaves{After};
    for (llvm::SmallVectorImpl<uint32_t> *Way : {&Skips, &Leaves})
      while (Way->size() < fast::limits::kMaxPassedBlocks &&
             Runs(Way->back()) != NoBlock &&
             !llvm::is_contained(*Way, Runs(Way->back())))
        Way->push_back(Runs(Way->back()));
    uint32_t Joins = NoBlock;
    if (const auto *At = llvm::find_if(
            Skips, [&](uint32_t Id) { return llvm::is_contained(Leaves, Id); });
        !OneReturn && At != Skips.end()) {
      Skips.erase(At + 1, Skips.end());
      Leaves.erase(llvm::find(Leaves, *At) + 1, Leaves.end());
      // What a register holds where the ways join, over what the guard
      // starts with: along the way past the loop, and along the way out
      // of a loop that was not gone round.
      const auto Along = [&](Value V, llvm::ArrayRef<uint32_t> Way,
                             uint32_t Before) -> std::optional<Value> {
        std::optional<Value> Is = V;
        for (size_t I = Way.size(); Is && I-- > 1;)
          Is = Again.through(*Is, Way[I], Way[I - 1]);
        if (Is)
          Is = Again.through(*Is, Way.front(), Before);
        if (Is && Before != Guard)
          Is = Again.through(*Is, Before, Guard);
        return Is;
      };
      bool Same = true;
      const auto Check = [&](uint32_t Id) {
        for (const CellValue &Out : Body.outs(Body.Blocks[Id])) {
          if (!Same || !Flow.liveIn(*At, Out.Cell))
            continue;
          const Value Read =
              Again.entryOf(Out.Cell, *At, Values.node(Out.V).Size);
          const std::optional<Value> Skipped = Along(Read, Skips, Guard);
          const std::optional<Value> Left =
              Along(Read, Leaves, Enters != NoBlock ? Enters : Guard);
          Same = Skipped && Left && *Skipped == *Left;
        }
      };
      for (uint32_t Id : llvm::drop_end(Skips))
        Check(Id);
      for (uint32_t Id : llvm::drop_end(Leaves))
        Check(Id);
      if (Enters != NoBlock)
        Check(Enters);
      if (Same)
        Joins = *At;
    }
    Tests.push_back(
        {Head, Latch, *Test, Fails, Guard, Enters, OneReturn, Joins});
  }
}

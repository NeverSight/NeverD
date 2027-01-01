//===- FastFlow.h - Register flow between blocks --------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Which registers carry a value from one block to another. A block's
/// statements and the registers it leaves for later blocks read the values
/// registers hold where the block starts; a register some later block reads
/// before writing is live where the block ends, and only those need an
/// assignment in the text. A call reads the argument registers it passes,
/// which this decides from what is known of the callee and, failing that,
/// from what the block set for it.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTFLOW_H
#define NEVERD_LIB_FAST_FASTFLOW_H

#include "FastEvaluate.h"
#include "FastGraph.h"
#include "FastRegisters.h"
#include "FastSummary.h"
#include "FastValue.h"

#include "llvm/ADT/bit.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace neverd::fast {

/// \p Shape where each argument position has one register
/// (RegisterModel::SharesArgumentPositions): the floating cell of a position
/// an integer argument takes is not passed.
inline uint8_t floatingSkips(const RegisterModel &Registers,
                             const ArgumentShape &Shape) {
  if (!Registers.SharesArgumentPositions)
    return Shape.FloatSkipped;
  const unsigned Both = std::min<unsigned>({Shape.Floats, Shape.Integers, 8});
  return Shape.FloatSkipped | (((1u << Both) - 1) & ~Shape.Skipped);
}

/// The argument cells a function's callers leave out: the ones \p Told says of
/// the \p Counted first, but for those the function turns out to read, which
/// are the ones among its first \p Count that \p Read does not leave out. Of a
/// cell only the second count reaches, \p Read alone says it.
inline uint8_t leftOutStill(uint8_t Told, unsigned Counted, uint8_t Read,
                            unsigned Count) {
  const auto Past = [](unsigned Cells) {
    return static_cast<uint8_t>(~((1u << std::min(Cells, 8u)) - 1));
  };
  return (Told | Past(Counted)) & (Read | Past(Count)) &
         static_cast<uint8_t>(~Past(std::max(Counted, Count)));
}

inline void sharedArgumentPositions(const RegisterModel &Registers,
                                    ArgumentShape &Shape) {
  Shape.FloatSkipped = floatingSkips(Registers, Shape);
}

/// Where each position has one register, the ones at which \p Shape takes the
/// floating one. An integer register the function leaves there for one it
/// calls is what its caller happened to leave.
inline uint8_t floatingPositions(const RegisterModel &Registers,
                                 const ArgumentShape &Shape) {
  if (!Registers.SharesArgumentPositions)
    return 0;
  return static_cast<uint8_t>(lowWords(std::min(Shape.Floats, 8u)) &
                              ~uint32_t(floatingSkips(Registers, Shape)));
}

/// Adds to \p Told, what a function's callers are told it takes, the argument
/// registers \p Reads says its text reads as passed. Both the heading of the
/// function and the calls of it go by that. True where it changes \p Told.
bool refineArguments(const RegisterModel &Registers, ArgumentShape &Told,
                     ArgumentShape Reads);

/// Calls \p Visit with each argument \p Shape takes in a register, as whether
/// it is a floating one and its position among its kind, in the order a
/// heading and the calls of its function list them: by position where each
/// position has one register, as is stated where the order the two kinds come
/// in is, and otherwise the integer ones first.
template <typename Fn>
void forEachRegisterArgument(const RegisterModel &Registers,
                             const ArgumentShape &Shape, Fn Visit) {
  const auto Integer = [&](unsigned P) {
    return P < Shape.Integers && !((Shape.Skipped >> P) & 1);
  };
  const auto Floating = [&](unsigned P) {
    return P < Shape.Floats && !((Shape.FloatSkipped >> P) & 1);
  };
  unsigned NextInteger = 0, NextFloating = 0;
  if (Registers.SharesArgumentPositions) {
    for (unsigned P = 0; P < std::max(Shape.Integers, Shape.Floats); ++P) {
      if (Integer(P))
        Visit(false, P);
      if (Floating(P))
        Visit(true, P);
    }
    return;
  }
  for (unsigned Order = Shape.FloatingAt; Order; Order >>= 1) {
    unsigned &Next = Order & 1 ? NextFloating : NextInteger;
    const unsigned End = Order & 1 ? Shape.Floats : Shape.Integers;
    while (Next < End && !(Order & 1 ? Floating(Next) : Integer(Next)))
      ++Next;
    if (Next < End)
      Visit((Order & 1) != 0, Next++);
  }
  for (; NextInteger < Shape.Integers; ++NextInteger)
    if (Integer(NextInteger))
      Visit(false, NextInteger);
  for (; NextFloating < Shape.Floats; ++NextFloating)
    if (Floating(NextFloating))
      Visit(true, NextFloating);
}

class FunctionFlow {
public:
  /// \p Image, where there is one, says which numbers are addresses of
  /// it.
  FunctionFlow(const RegisterModel &Registers, const ValueGraph &Values,
               const BinaryImage *Image = nullptr)
      : Registers(Registers), Values(Values), Image(Image) {}

  /// \p Facts says what known callees take, or is null before that is
  /// known: a call then passes the leading argument cells its block set.
  void analyze(const FunctionGraph &Graph, const FunctionBody &Body,
               const CallFacts *Facts, va_t Entry = InvalidVA);

  /// The arguments the function itself reads as passed: the argument cells
  /// live where it starts. While the facts of the functions of the image
  /// are still to come, what it passes one of those is left out: it reads
  /// that only where the function called takes it (laterFrom()).
  ArgumentShape parameters(const FunctionGraph &Graph) const;
  /// The integer argument positions whose cells the function itself reads
  /// as passed, as parameters() finds them: it counts up to the last one.
  uint8_t integerReads(const FunctionGraph &Graph) const;
  /// The same of the floating argument positions.
  uint8_t floatReads(const FunctionGraph &Graph) const;
  /// Whether the transfer \p S goes to a function of the image whose facts
  /// are still to come, as they are in the first pass.
  bool later(const Statement &S) const;
  /// For such a transfer: what the value it passes at argument position
  /// \p Position is made from of what the function itself was passed.
  /// Integer argument positions from bit 0, floating ones from bit 8, and
  /// bit 16 for the address of a result.
  uint32_t laterFrom(const FunctionBody &Body, const Statement &S,
                     unsigned Position) const;
  /// Calls \p Visit with each argument position of such a transfer that
  /// holds something not every path to it put there, or only by chance still
  /// holds what the function was passed, and with what laterFromSome() finds
  /// there, where that is anything: neither passed() nor forwarded(), which
  /// is \p Forwarded, counts the position, but a function that takes it reads
  /// it. Numbered as passed() numbers them.
  template <typename Fn>
  void forEachPassedBySome(const FunctionBody &Body, const Statement &S,
                           uint16_t Forwarded, Fn Visit) const {
    const uint64_t Kept = keptBySome(S.Block);
    if (!Kept)
      return;
    const llvm::ArrayRef<Value> Operands = Body.operands(S);
    const unsigned Integers = Registers.IntegerArguments.size();
    const size_t Positions = std::min<size_t>(
        Integers + Registers.positionalFloats(), Operands.size());
    const uint32_t Counted =
        passed(S) | (Forwarded & 0xff) | (uint32_t(Forwarded >> 8) << Integers);
    for (auto Left = static_cast<uint16_t>(lowWords(Positions) & ~Counted);
         Left; Left &= Left - 1) {
      const unsigned Position = llvm::countr_zero(Left);
      const Value V = Operands[Position];
      if (Leaves[V] & Kept)
        if (const uint32_t From = argumentsMoved(V, Kept))
          Visit(Position, From);
    }
  }
  /// The arguments, numbered as laterFrom() numbers them, that the function
  /// does not read itself and that may still stand in \p V, a value \p Block
  /// computes, with other values added at most.  Whichever bytes of it are
  /// read, some are theirs.  Of one that another block moved to another
  /// register only the text will tell.
  uint32_t laterFromSome(Value V, uint32_t Block) const {
    const uint64_t Kept = keptBySome(Block);
    return Leaves[V] & Kept ? argumentsMoved(V, Kept) : 0;
  }
  /// Whether laterFromSome() can find anything in what \p Block computes.
  bool leavesAny(uint32_t Block) const { return keptBySome(Block) != 0; }
  /// Whether laterFrom() can find anything: some argument the function
  /// does not read itself may be passed on to such a function.
  bool defersAny() const { return !Held.empty(); }
  /// The argument positions of \p S, a statement with a register snapshot,
  /// that hold what the function itself was passed there: integer positions
  /// from bit 0, floating ones from bit 8.
  uint16_t forwarded(const Statement &S) const;
  /// Those of them, \p Forwarded, that a call listing what it shows lists,
  /// as it does for a function nothing is known of or one that takes a
  /// variable list: the ones below the last position set for the call.
  uint16_t forwardedAsShown(const Statement &S, uint16_t Forwarded) const;
  /// Whether the transfer \p S passes on the address of a result the
  /// function itself was passed, in the register kept for it.
  bool forwardsResultAddress(const Statement &S) const;

  /// Whether a later block may read \p Cell as \p Block left it.
  bool liveOut(uint32_t Block, uint32_t Cell) const {
    const uint8_t Index = CellIndex[Cell];
    if (Index == Untracked)
      return hasWide(WideOut, Block, Cell);
    return Index != Unread && (LiveOut[Block] >> Index) & 1;
  }
  /// Whether \p Block, or a block after it, reads \p Cell as it stands
  /// where \p Block starts.
  bool liveIn(uint32_t Block, uint32_t Cell) const {
    const uint8_t Index = CellIndex[Cell];
    if (Index == Untracked)
      return hasWide(WideIn, Block, Cell);
    return Index != Unread && (LiveIn[Block] >> Index) & 1;
  }
  /// Whether the function may have written \p Cell on a path to where
  /// \p Block ends.
  bool writtenBefore(uint32_t Block, uint32_t Cell) const {
    const uint8_t Index = CellIndex[Cell];
    if (Index == Untracked)
      return true;
    return Index != Unread && (WrittenOut[Block] >> Index) & 1;
  }
  /// Whether the function may have written \p Cell on a path to where
  /// \p Block starts.
  bool writtenOnEntry(uint32_t Block, uint32_t Cell) const {
    const uint8_t Index = CellIndex[Cell];
    if (Index == Untracked)
      return true;
    return Index != Unread && (WrittenIn[Block] >> Index) & 1;
  }
  /// Whether a call left \p Cell undefined, with nothing written to it
  /// since, on every path to where \p Block starts.
  bool lostOnEntry(uint32_t Block, uint32_t Cell) const {
    const uint8_t Index = CellIndex[Cell];
    return Index < 64 && (LostIn[Block] >> Index) & 1;
  }
  /// The cells, as a mask of tracked ones, \p V reads as they stand where
  /// its block starts.
  uint64_t leaves(Value V) const { return Leaves[V]; }
  /// Low reads in the analyzed body. The printer may append values to
  /// retell a loop test at its head. They have no entries in Leaves.
  llvm::ArrayRef<Value> lowEntryReads() const {
    return Values.lowEntryReads().slice(0, LowEntryReadCount);
  }
  llvm::ArrayRef<Value> lowArithmetic() const {
    return Values.lowArithmetic().slice(0, LowArithmeticCount);
  }
  /// The cells, as a mask of tracked ones, that the address of some read
  /// of memory is made from, as they stand where its block starts.
  uint64_t loadLeaves() const { return LoadLeaves; }
  /// The tracked index of \p Cell, or a value of 64 or more.
  unsigned indexOf(uint32_t Cell) const { return CellIndex[Cell]; }
  /// The cells, as a mask of tracked ones, the statements of \p Block read
  /// as they stand where it starts: every one its text names is among them.
  uint64_t reads(uint32_t Block) const { return Reads[Block]; }
  /// Tracked cells holding what a call left at the end of this block.
  uint64_t callWrites(uint32_t Block) const { return CallWrites[Block]; }
  /// The cells, as a mask of tracked ones, \p Block leaves another value
  /// in than it was entered with: what one of its calls left there, or
  /// anything it wrote but the cell's own value moved, with other values
  /// added to it or taken from it. A value read from memory through the
  /// cell is another value, and so is its sum with an address of the
  /// image, which the cell was an index from.
  uint64_t rebinds(uint32_t Block) const { return Rebinds[Block]; }
  /// Of those, the cells \p Block itself writes another value to, which
  /// the text assigns; the others hold what one of its calls left.
  uint64_t reassigns(uint32_t Block) const { return Reassigns[Block]; }
  /// The cells, as a mask of tracked ones, that can hold where \p Block
  /// starts what the block the function starts with left in them, moved or
  /// not: some path from where that block ends to this one passes no block
  /// that rebinds the cell.
  uint64_t keptIn(uint32_t Block) const { return KeptIn[Block]; }

  /// Whether statement \p Index of the body stores into a slot of the
  /// frame that nothing reads and whose address goes nowhere, and is not
  /// written: an argument as the function was passed it, where the
  /// register model says compilers store one for the room, which then
  /// reads nothing; where arguments are passed on the stack, a word a
  /// call lists, which the text passes there; or the address of the next
  /// instruction that a call of that instruction pushes. A word a call
  /// lists is a value of the program, so more is asked of it: no frame
  /// address at or below it is a value of its own where the function
  /// called is known to take the word, and none at all where the call
  /// only shows it. Or it is the check of a division the text has.
  bool storesUnread(size_t Index) const {
    return Index < UnreadStore.size() && (UnreadStore[Index] & StoreUnread);
  }
  /// Whether nothing the text shows reads what statement \p Index stores:
  /// a store storesUnread() answers for, or a save of a register
  /// reviseLiveness() was given.
  bool storesForNothing(size_t Index) const {
    return Index < UnreadStore.size() && UnreadStore[Index];
  }
  /// The liveness again, as if the stores \p Saves names read nothing: the
  /// saves of registers the text leaves out where a path from a restore of
  /// the register reaches. A register is then live only where something
  /// the text shows reads it. Each call starts again from what analyze()
  /// found.
  void reviseLiveness(const FunctionGraph &Graph, const FunctionBody &Body,
                      llvm::ArrayRef<uint32_t> Saves);

  const CallFacts *facts() const { return Facts; }
  /// The arguments statement \p S passes. Where the convention pads before
  /// an argument of two registers, the padding of a call whose callee does
  /// not say what it takes is left out of them.
  ArgumentShape arguments(const Statement &S) const;
  /// Whether the return \p S gives back the integer result cell's value,
  /// and whether the floating one's. Where the function wrote both, the
  /// floating one is the result when every path left in it what an
  /// instruction wrote and nothing read since, and no path left the like
  /// in the integer one: a register written to be read again was a place
  /// to work in.
  /// Where the history of the cells on the ways to one return says neither,
  /// the other returns of the function do (findResultCell()).
  /// A leaf can also return its first argument unchanged on a separate
  /// exit, or inspect the floating argument through an integer copy.
  /// Where a register stack carries the floating result, its reading says
  /// which: the result is there where the function leaves with the stack
  /// holding a value, and nowhere else.
  bool returnsInteger(const Statement &S) const;
  bool returnsFloat(const Statement &S) const;
  /// What a compiler told to clear the registers a call may change before
  /// each return cleared in \p Block, which returns, rather than wrote to
  /// return: a result cell the block leaves zero in beside zeros in
  /// limits::kMinScrubbedArguments or more of the argument registers. And
  /// whether the integer one only has room of the frame the block took back
  /// (ResultLeftOver).
  enum : uint8_t {
    IntegerResultCleared = 1,
    FloatResultCleared = 2,
    IntegerResultLeftOver = 4
  };
  uint8_t clearedResults(uint32_t Block) const {
    return Block < ClearedResults.size() ? ClearedResults[Block] : 0;
  }
  /// Where the floating result cell is a register stack's: whether the
  /// function leaves with that stack holding a value (1) or empty (0), as
  /// the stack's reading found; -1 where nothing says.
  void setStackResult(int8_t Holds) { StackResult = Holds; }
  bool returnsOnStack() const { return StackResult == 1; }
  /// Whether the function returns nothing: no caller reads what it leaves
  /// in the result cells. \p Known, where given, says what is stated of it:
  /// which of the two result cells it returns its value in, whether that
  /// cell carries its first argument too, which it may return as it is, and
  /// which cells it is passed its arguments in: it passes nothing on in
  /// another one it leaves alone. \p Read says that a caller reads what a
  /// function that does not return nothing leaves there, whatever that is,
  /// and \p Bytes how many bytes the result was found to have, or zero.
  void setReturns(bool Nothing, const CalleeFacts *Known = nullptr,
                  bool Read = false, unsigned Bytes = 0) {
    BytesFound = Bytes;
    ReturnsNothing = Nothing;
    ResultIsRead = Read && !Nothing;
    StatedResult =
        Known && Known->Stated ? Known->Stated->Returns : Result::Unknown;
    StatedBytes =
        StatedResult == Result::Integer ? Known->Stated->ResultBytes : 0;
    ReturnsArgument = false;
    MayBePassed = ~uint16_t(0);
    if (Known && Known->Stated && !Known->Variadic) {
      const ArgumentShape &Told = Known->Arguments;
      MayBePassed = static_cast<uint16_t>(
          (lowWords(std::min(Told.Integers, 8u)) & ~uint32_t(Told.Skipped)) |
          ((lowWords(std::min(Told.Floats, 8u)) & ~uint32_t(Told.FloatSkipped))
           << 8));
    }
    if (StatedResult == Result::Integer)
      ReturnsArgument =
          Known->Arguments.Integers != 0 && !(Known->Arguments.Skipped & 1) &&
          Registers.IntegerArguments.front() == Registers.IntegerResult;
    else if (StatedResult == Result::Floating)
      ReturnsArgument =
          Known->Arguments.Floats != 0 &&
          !(Known->Arguments.FloatSkipped & 1) &&
          Registers.FloatArguments.front() == Registers.FloatResult;
  }
  bool returnsNothing() const { return ReturnsNothing; }
  /// The low bytes of the integer result cell that are the function's
  /// result, as is stated of it; or where some way to a return writes only
  /// the low bytes of the cell, over what it merely still held, as
  /// `mov al, 1` does to return a truth value: as many as the widest such
  /// write leaves. Zero for the whole cell.
  unsigned resultBytes() const { return ResultBytes; }
  /// Rewrites, among the cells the blocks of \p Body leave for later ones,
  /// each write of a cell's low bytes that keeps the others where nothing
  /// reads those: what the cell then holds is the bytes written, widened
  /// with zeros. True where it rewrote one, after which \p Body is to be
  /// analyzed again. For the body analyze() was given, whose values are
  /// \p Values.
  bool narrowWrites(const FunctionGraph &Graph, FunctionBody &Body,
                    ValueGraph &Values) const;

  /// The argument positions, numbered as a statement's ArgumentsWritten
  /// numbers them, whose cells the transfer \p S reads. Where the callee's
  /// parameters are not known that includes every cell set since the last
  /// call: a value written to an argument cell is either passed or read
  /// later, so what it was computed from is read either way, and the
  /// write is kept in the text.
  uint16_t passed(const Statement &S) const;
  /// The argument positions the text of \p S lists.
  uint16_t listed(const Statement &S) const;

  /// Ignored arguments left unspecified on entry or clobbered by a call.
  uint8_t unusedKernelArguments(const Statement &S) const;

  /// Calls \p Visit with each value \p S reads; with \p Written set, with
  /// each value its text names, which for a call are the arguments it
  /// lists.
  /// With \p Deferring set, what a transfer passes a function whose facts
  /// are still to come in the registers it set is not visited.
  template <typename Fn>
  void forEachUse(const FunctionBody &Body, const Statement &S, Fn Visit,
                  bool Written = false, bool Deferring = false) const {
    const llvm::ArrayRef<Value> Operands = Body.operands(S);
    const auto Passed = [&] {
      // The address of the result, where the transfer passes one.
      if (Registers.ResultAddress != UINT32_MAX && arguments(S).ResultAddress)
        Visit(Operands[Registers.IntegerArguments.size() +
                       Registers.FloatArguments.size()]);
      return Written                 ? listed(S)
             : Deferring && later(S) ? uint16_t(0)
                                     : passed(S);
    };
    switch (S.Kind) {
    case StatementKind::Store:
      Visit(S.A);
      if (!storesForNothing(static_cast<size_t>(&S - Body.Statements.data())))
        Visit(S.B);
      break;
    case StatementKind::Intrinsic:
      if (storesForNothing(static_cast<size_t>(&S - Body.Statements.data())))
        break;
      [[fallthrough]];
    case StatementKind::Atomic:
    case StatementKind::DeviceAccess:
      for (Value V : Operands)
        Visit(V);
      break;
    case StatementKind::Branch:
      Visit(S.A);
      break;
    case StatementKind::ComputedJump:
      if (S.Jump == JumpKind::Table || S.Jump == JumpKind::Runtime) {
        if (S.B != NoValue)
          Visit(S.B);
        if (S.Jump == JumpKind::Table)
          break;
      }
      if (S.A != NoValue)
        Visit(S.A);
      if (S.Jump == JumpKind::Tail) {
        for (uint16_t Mask = Passed(); Mask; Mask &= Mask - 1)
          Visit(Operands[llvm::countr_zero(Mask)]);
        for (unsigned K = 0; K < S.StackArguments; ++K)
          if (const Value V = Operands[Operands.size() - S.StackArguments + K];
              V != NoValue)
            Visit(V);
      }
      break;
    case StatementKind::Call:
    case StatementKind::TailCall:
    case StatementKind::RunsInto: {
      if (S.A != NoValue)
        Visit(S.A);
      for (uint16_t Mask = Passed(); Mask; Mask &= Mask - 1)
        Visit(Operands[llvm::countr_zero(Mask)]);
      // The words passed on the stack follow the registers' values and
      // the stack pointer; one the callee does not take is none.
      for (unsigned K = 0; K < S.StackArguments; ++K)
        if (const Value V = Operands[Operands.size() - S.StackArguments + K];
            V != NoValue)
          Visit(V);
      break;
    }
    case StatementKind::Return:
      if (returnsInteger(S))
        Visit(Operands[0]);
      else if (returnsFloat(S))
        Visit(Operands[2]);
      break;
    case StatementKind::Gap:
    case StatementKind::Stop:
      break;
    }
  }

  /// What forEachUse() visits for a call or a jump that leaves the
  /// function, in two parts. Calls \p Visit with each value the transfer
  /// \p S passes in an argument register and the register's position,
  /// integer positions first and the floating ones after them: the ones
  /// its text lists with \p Written set, and the ones it may pass without.
  template <typename Fn>
  void forEachPassed(const FunctionBody &Body, const Statement &S, Fn Visit,
                     bool Written) const {
    const llvm::ArrayRef<Value> Operands = Body.operands(S);
    for (uint16_t Mask = Written ? listed(S) : passed(S); Mask;
         Mask &= Mask - 1) {
      const unsigned Position = llvm::countr_zero(Mask);
      Visit(Operands[Position], Position);
    }
  }
  /// And with each value the transfer \p S reads besides those: the
  /// destination it computes, the address of a result it passes, and the
  /// words it passes on the stack.
  template <typename Fn>
  void forEachUnplaced(const FunctionBody &Body, const Statement &S,
                       Fn Visit) const {
    const llvm::ArrayRef<Value> Operands = Body.operands(S);
    if (S.A != NoValue)
      Visit(S.A);
    if (Registers.ResultAddress != UINT32_MAX && arguments(S).ResultAddress)
      Visit(Operands[Registers.IntegerArguments.size() +
                     Registers.FloatArguments.size()]);
    for (unsigned K = 0; K < S.StackArguments; ++K)
      if (const Value V = Operands[Operands.size() - S.StackArguments + K];
          V != NoValue)
        Visit(V);
  }

  /// A call's second integer result passed on: that of call statement
  /// From, as argument Position of transfer statement To, in a register
  /// or in a word on the stack.
  struct PassedResult {
    uint32_t From;
    uint32_t To;
    uint8_t Position;
    bool Stack;
  };
  /// The calls whose second integer result the function reads a byte of,
  /// by the index of each call's statement, into \p Calls: through what a
  /// statement reads, what later blocks read of each register, and the
  /// bytes of its operands each value takes. A write of part of the cell
  /// keeps the rest of what the call left, which is read only where the
  /// value it makes is read there; a choice reads only its condition, and
  /// a store to a frame slot nothing reads nothing of what it stores. What
  /// a transfer passes is read only where the callee takes it, which may be
  /// known only later: the second results each argument of a transfer to a
  /// known destination carries, from its own block or as a block before it
  /// left them, go to \p Passed instead.
  void secondResultsRead(const FunctionGraph &Graph, const FunctionBody &Body,
                         llvm::SmallVectorImpl<uint32_t> &Calls,
                         llvm::SmallVectorImpl<PassedResult> &Passed) const;

  /// Bytes a use takes of each stack load, low byte first. Empty if a
  /// frame address itself reaches a use other than a direct load or store.
  /// The next demand analysis reuses this storage.
  llvm::ArrayRef<uint64_t> stackLoadBytes(const FunctionGraph &Graph,
                                          const FunctionBody &Body) const;

  /// Index of a slot whose assumed constant cannot be proved, or
  /// std::nullopt when all hold. After removing a slot, evaluate the body
  /// again before checking the rest. If the frame itself is unknown,
  /// any one slot can be rejected. For each slot, a conflicting write
  /// must not reach a read of the assumed constant without an intervening
  /// verified save of that whole word. A block that
  /// stores through a computed address, calls or runs an operation on
  /// memory starts and ends with the stack pointer a known address of the
  /// frame; at no call is the slot below the stack pointer, in the argument
  /// home area or among the words the callee can take; and no frame address at
  /// or below the slot is a value of its own. A callee and a store through any
  /// other pointer are trusted to leave such a slot alone, as they are with the
  /// slot of a saved register. For a body analyze() was given. Set
  /// \p RecheckSlots on a refusal that may change when the callee is read.
  std::optional<size_t> unprovedSlot(const FunctionGraph &Graph,
                                     const FunctionBody &Body,
                                     llvm::ArrayRef<Assumptions::Slot> Slots,
                                     bool &RecheckSlots);

private:
  static constexpr uint8_t Unread = 0xFF;
  static constexpr uint8_t Untracked = 0xFE;
  /// What UnreadStore holds of a statement: a store findUnreadStores()
  /// found nothing reads, and a save reviseLiveness() was given.
  static constexpr uint8_t StoreUnread = 1;
  static constexpr uint8_t StoreSave = 2;

  /// The place of \p Cell in the masks, which it gets where it has none.
  unsigned track(uint32_t Cell) {
    const uint8_t Index = CellIndex[Cell];
    return Index == Unread ? trackNew(Cell) : Index;
  }
  unsigned trackNew(uint32_t Cell);
  /// Takes back every place track() gave.
  void forgetCells();
  /// Whether the convention passes an argument, a result or a result's
  /// address in \p Cell.
  bool carriesValue(uint32_t Cell) const;
  /// Gives the cells the values and the blocks name their places, and with
  /// them Leaves, Writes, Rebinds and Reassigns, less what calls leave. The
  /// places of the result cells.
  uint64_t collectCells(const FunctionGraph &Graph, const FunctionBody &Body);
  /// Reads, LiveIn and LiveOut, from what the statements read: what a store
  /// UnreadStore names stores is read by nothing.
  void computeLiveness(const FunctionGraph &Graph, const FunctionBody &Body);
  /// Finds whether the function's returns, taken together, show that it hands
  /// back the floating cell (ReturnsFloatCell).
  void findResultCell(const FunctionGraph &Graph, const FunctionBody &Body);
  /// Whether an instruction of the block \p Id left a number in the integer
  /// result cell that nothing the block does takes: it was at most copied to
  /// other registers, and what took a copy neither shows in a statement nor
  /// in another register the block leaves.
  bool leavesUntakenInteger(const FunctionBody &Body, uint32_t Id) const;
  /// Compare results across a leaf's exits once the forward facts agree.
  void analyzeResultSources(const FunctionGraph &Graph,
                            const FunctionBody &Body);
  /// Reads, and ReadsNow where it is kept, of block \p Id.
  void blockReads(const FunctionBody &Body, uint32_t Id);
  /// LiveIn and LiveOut from Reads; and where the function names more cells
  /// than the masks have bits for, those with WideIn and WideOut.
  void solveLiveness(const FunctionGraph &Graph, const FunctionBody &Body);
  /// The same for a function that names more, from the values themselves: a
  /// cell without a bit is in no mask of what a value reads.
  void solveWideLiveness(const FunctionGraph &Graph, const FunctionBody &Body);
  /// Whether \p V, what a landing pad's block \p N.B starts with in a
  /// register, is a value of its own rather than a read of the register.
  bool ownsAtLandingPad(const FunctionGraph &Graph, const ValueNode &N) const;
  /// Whether \p Cell, whether or not the masks have a bit for it, holds
  /// where \p B ends what a call left.
  bool leftByCall(const BlockBody &B, uint32_t Cell) const {
    return B.LastCall != NoStatement &&
           (Cell < 64 ? (B.Lost >> Cell) & 1
                      : B.WideLost && !Registers.CallPreserved[Cell]);
  }
  /// Whether \p Sets, WideIn or WideOut, has \p Cell, which the masks have
  /// no bit for, at \p Block.
  bool hasWide(const std::vector<uint64_t> &Sets, uint32_t Block,
               uint32_t Cell) const {
    const unsigned Index = WideIndex[Cell];
    return (Sets[Block * wideWords() + Index / 64] >> (Index % 64)) & 1;
  }
  /// The words of a set of the cells the masks have no bit for.
  size_t wideWords() const { return (Overflowed.size() + 63) / 64; }
  /// Finds the stores storesUnread() answers for, from the reads counted
  /// with every store taken to read what it stores. True where that
  /// changes what a block reads: where one stores an argument as the
  /// function was passed it. A word a transfer lists the transfer reads
  /// too, and the address a call of the next instruction pushes is no
  /// value the function was passed.
  bool findUnreadStores(const FunctionGraph &Graph, const FunctionBody &Body);
  /// Adds the checks of divisions something reads the result of to what
  /// storesUnread() answers for.
  void leaveOutDivisionChecks(const FunctionGraph &Graph,
                              const FunctionBody &Body);
  /// Which bytes of each value something reads: a statement all of what it
  /// names but a store nothing reads, what a callee takes and what the
  /// function returns; a later block what it reads of a register; and a
  /// value as much of each operand as its own bytes read take. Demanded gets
  /// them. With \p AnyResult the function is taken to return what every
  /// return finds in the result cells, whether or not it does. Returns the
  /// cells read at function entry, stopping when all of \p Sought are
  /// found, if any. Where \p Itself is given, it gets the cells read before
  /// counting the integer arguments passed to later functions.
  /// With StackLoads, also track loads independent of the incoming cells.
  template <bool StackLoads = false>
  uint64_t demandedBytes(const FunctionGraph &Graph, const FunctionBody &Body,
                         bool AnyResult, uint64_t Sought = 0,
                         uint64_t *Itself = nullptr) const;
  /// Above the bytes something reads of a cell of at most eight: those that
  /// only a call reads, of what it is passed in the register.
  static constexpr unsigned PassedShift = 8;
  /// The argument cells, by index, whose incoming value the function reads
  /// no byte of, though the liveness has it read where a write of some of
  /// a cell's bytes keeps the others (RegisterModel::WritesArgumentBytes).
  /// \p ForLater gets those it reads only in what it passes a later
  /// function, while the facts of those are to come.
  uint64_t undemandedArguments(const FunctionGraph &Graph,
                               const FunctionBody &Body,
                               uint64_t &ForLater) const;
  /// What resultBytes() answers where nothing is stated of the result; with
  /// \p AnyResult, taking the function to return what every return finds in
  /// the result cell.
  unsigned lowResult(const FunctionGraph &Graph, const FunctionBody &Body,
                     bool AnyResult) const;
  /// Fills Used from the reads counted, with every store taken to read
  /// what it stores.
  void markUses(const FunctionGraph &Graph, const FunctionBody &Body);
  /// What is known of the function \p S calls or leaves for, or null.
  const CalleeFacts *calleeOf(const Statement &S) const;
  /// arguments() and listed() of a transfer to what \p Callee describes.
  ArgumentShape arguments(const Statement &S, const CalleeFacts *Callee) const;
  uint16_t listed(const Statement &S, const CalleeFacts *Callee) const;
  /// The argument cells \p S finds as the function was passed them or as
  /// its caller happened to leave them, numbered as forwarded() does.
  uint16_t leftAlone(const Statement &S) const;
  /// While the facts of later functions are to come, whether \p S follows a
  /// call BlockBody::LeftSome counts on some path: what a register holds that
  /// nothing wrote since is not passed on for that.
  bool leftByChance(const Statement &S) const {
    return !LeftSomeIn.empty() && (S.LeftSome || LeftSomeIn[S.Block]);
  }
  /// Whether the transfer \p S goes to a function read from a table that the
  /// object at its first integer argument points to, as a virtual call does.
  bool passesItsObject(const Statement &S) const;
  /// arguments() where nothing says what \p S passes and each argument
  /// position has one register of either kind. \p Passed are the cells,
  /// numbered as a statement's ArgumentsWritten numbers them, that hold what
  /// the function itself was passed. \p Shape has what the callee is known
  /// to take.
  void countPositions(const Statement &S, uint16_t Passed,
                      ArgumentShape &Shape) const;
  /// The positions of the argument registers \p Cells the function itself
  /// reads as passed; \p First is the bit of the first one in OwnReads.
  uint8_t readsItself(const FunctionGraph &Graph,
                      llvm::ArrayRef<uint32_t> Cells, unsigned First) const;
  /// Fills what laterFrom(), laterFromSome() and the first pass's parameters()
  /// read, where the facts of functions of the image are still to come.
  void deferLaterReads(const FunctionGraph &Graph, const FunctionBody &Body);
  /// Its first part: which arguments the function reads itself, and where the
  /// others may be held.
  void findOwnReads(const FunctionGraph &Graph, const FunctionBody &Body);
  /// Calls \p Visit with the number laterFrom() has for each argument in a
  /// register, and its cell.
  template <typename VisitT> void forEachArgumentCell(VisitT Visit) const;
  /// The same with the bit of the cell among the tracked ones, for those that
  /// are.
  template <typename VisitT> void forEachArgument(VisitT Visit) const;
  /// The cells of the arguments the function does not read itself that can
  /// hold where \p Block starts what it was passed in them.
  uint64_t keptBySome(uint32_t Block) const {
    return Block == EntryBlock
               ? LeftCells
               : LeftCells & KeptIn[Block] & ~Rebinds[EntryBlock];
  }
  /// The cell, as a mask of tracked ones, whose value where its block starts
  /// \p V has in its low bytes, whatever else was done with the others; none
  /// where they are anything else.
  uint64_t movedCell(Value V) const;
  /// The arguments whose cells movedCell() finds among \p Kept, those of
  /// some arguments the function does not read itself.
  uint32_t argumentsMoved(Value V, uint64_t Kept) const;

  const RegisterModel &Registers;
  using Result = StatedFunction::Result;
  int8_t StackResult = -1;
  bool ReturnsNothing = false;
  bool ResultIsRead = false;
  /// What setReturns() was told.
  Result StatedResult = Result::Unknown;
  unsigned StatedBytes = 0;
  unsigned BytesFound = 0;
  unsigned ResultBytes = 0;
  bool ReturnsArgument = false;
  /// The argument positions, as forwarded() numbers them, the function may
  /// have been passed something at.
  uint16_t MayBePassed = ~uint16_t(0);
  /// A return is left with a result in the floating cell alone, and none with
  /// one in the integer cell. And whether the function takes a floating
  /// argument in the cell, which a return can hand back as it came.
  bool ReturnsFloatCell = false;
  bool TakesFloatCell = false;
  bool ForwardInteger = false;
  bool ForwardFloat = false;
  bool PreferFloat = false;
  const ValueGraph &Values;
  const BinaryImage *Image;
  const CallFacts *Facts = nullptr;
  va_t CallerEntry = InvalidVA;
  /// The block the function starts at, and whether what each block reads
  /// is known: the arguments of a call are asked for while that is still
  /// being counted, and again once it is.
  uint32_t EntryBlock = NoBlock;
  bool Analyzed = false;
  /// The body analyze() was last given.
  const FunctionBody *Analyzing = nullptr;
  /// By cell: its bit in the masks, or Unread when no block reads its
  /// incoming value, or Untracked when the masks have no bit left for it.
  std::vector<uint8_t> CellIndex;
  std::vector<uint32_t> Tracked;
  /// The cells the masks had no bit left for, and by cell the place of each
  /// among them.
  std::vector<uint32_t> Overflowed;
  std::vector<uint16_t> WideIndex;
  std::vector<uint64_t> Leaves;
  size_t LowEntryReadCount = 0;
  size_t LowArithmeticCount = 0;
  uint64_t LoadLeaves = 0;
  std::vector<uint64_t> LiveOut;
  std::vector<uint64_t> LiveIn;
  /// The same of the cells in Overflowed, wideWords() words for each block;
  /// and a bit for each value solveWideLiveness() found read.
  std::vector<uint64_t> WideOut;
  std::vector<uint64_t> WideIn;
  std::vector<uint64_t> Followed;
  /// Where the facts of the functions of the image are still to come:
  /// the argument cells live where the function starts that it does not
  /// read where no path has changed them, each as its bit in laterFrom()'s
  /// mask and its tracked index; by block, Held[Block *
  /// HeldArguments.size() + K] the tracked cells that may hold, where the
  /// block starts, something made from argument K as the function was
  /// passed it; and what the function reads of its arguments other than in
  /// what it passes such a function.
  bool Deferred = false;
  std::vector<std::pair<uint32_t, uint32_t>> HeldArguments;
  std::vector<uint64_t> Held;
  std::vector<uint64_t> HeldOut;
  uint32_t OwnReads = 0;
  /// The tracked cells of the arguments it does not read itself.
  uint64_t LeftCells = 0;
  /// By cell that holds an argument: the number laterFrom() has for it.
  std::vector<uint8_t> ArgumentOf;
  /// What demandedBytes() found last, kept for its room.
  struct ByteDemand {
    /// A block whose outgoing demands grew or, after the block numbers,
    /// a word of Asked with values whose operands need visiting.
    std::vector<size_t> Work;
    /// By block and tracked cell, Block * Tracked.size() + index: the
    /// bytes later blocks read of what the cell holds where the block ends.
    std::vector<uint64_t> Out;
    /// By block: the cells of which Out has more than the values the
    /// block leaves were asked for.
    std::vector<uint64_t> Grown;
    /// By value, the bytes something reads of it, and a bit for each value
    /// whose operands were not asked for all of what those take.
    std::vector<uint64_t> OfValue;
    std::vector<uint64_t> Asked;
  };
  mutable ByteDemand Demanded;
  /// What undemandedArguments() found of the function analyze() was
  /// given: no argument the liveness has where the function starts, and
  /// none it reads itself.
  uint64_t UndemandedArguments = 0;
  uint64_t ArgumentsForLater = 0;
  /// By block, while the facts of later functions are to come: what its
  /// statements read but in what a transfer passes one of those, and the
  /// cells a path to where it starts, and to where it ends, may have
  /// written or lost to a call.
  std::vector<uint64_t> ReadsNow;
  std::vector<uint64_t> ChangedIn;
  std::vector<uint64_t> ChangedOut;
  /// Where they are filled, whether some path to the block, or through it,
  /// made a call BlockBody::LeftSome counts.
  std::vector<uint8_t> LeftSomeIn;
  std::vector<uint8_t> LeftSomeOut;
  /// By statement of LaterBody, the body analyzed while those facts are to
  /// come: whether it goes to such a function.
  const FunctionBody *LaterBody = nullptr;
  std::vector<uint8_t> LaterStatement;
  /// By block: nothing of the function runs after it.
  std::vector<uint8_t> Last;
  std::vector<uint64_t> WrittenOut;
  std::vector<uint64_t> WrittenIn;
  /// What lostOnEntry() answers, and the same where a block ends.
  std::vector<uint64_t> LostIn;
  std::vector<uint64_t> LostOut;
  /// By block, where it ends: whether on some path the integer result cell
  /// holds what an instruction wrote and nothing read since, and whether
  /// on some or all paths the floating one does. The latter distinguishes
  /// a fresh floating result on a subset of the paths from none at all.
  /// While the facts of later functions are to come, also whether some path
  /// made a call after which the integer one holds what the call left, or
  /// what it held before where the call leaves it alone.
  enum : uint8_t { SomePath = 1, AllPaths = 2, PastCall = 4 };
  std::vector<uint8_t> IntegerUnread;
  std::vector<uint8_t> FloatUnread;
  /// By block: what clearedResults() answers.
  std::vector<uint8_t> ClearedResults;
  /// By block: the argument positions whose cell every path to the block
  /// wrote after its last call.
  std::vector<uint16_t> SetIn;
  /// Scratch for SetIn. Reused for possible x1 assignments on entry
  /// when checking a kernel callee with an unused second parameter.
  std::vector<uint16_t> SetOut;
  /// Of those, the positions nothing read since the write on any path.
  std::vector<uint16_t> UnreadIn;
  std::vector<uint16_t> UnreadOut;
  /// The argument positions whose cell no path to where the block starts,
  /// and to where it ends, wrote or lost to a call.
  std::vector<uint16_t> InheritedIn;
  std::vector<uint16_t> InheritedOut;
  /// By block, where it starts and where it ends, for a convention whose
  /// positions are one register of either kind: what the paths there did
  /// with the argument positions since the last call. All of them set what
  /// is Set, and one of them read what is Used or Tested.
  std::vector<ArgumentHistory> HistoryIn;
  std::vector<ArgumentHistory> HistoryOut;
  std::vector<uint64_t> Reads;
  std::vector<uint64_t> Writes;
  std::vector<uint64_t> CallWrites;
  /// By block: what rebinds() and keptIn() answer, and the cells that can
  /// hold where it ends what the function's first block left in them.
  std::vector<uint64_t> Rebinds;
  std::vector<uint64_t> Reassigns;
  std::vector<uint64_t> KeptIn;
  std::vector<uint64_t> KeptOut;
  /// Whether \p V is what the block \p Id was entered with in \p Cell,
  /// whose bit is \p Bit, or that with other values added to it or taken
  /// from it.
  bool moved(Value V, uint32_t Cell, uint32_t Id, uint64_t Bit) const;
  /// By statement: what storesUnread() and storesForNothing() answer; and,
  /// by value, how findUnreadStores() found it read.
  std::vector<uint8_t> UnreadStore;
  /// Whether reviseLiveness() added saves to UnreadStore since analyze(),
  /// and the statements whose marks it changes.
  bool Revised = false;
  std::vector<uint32_t> Remarked;
  std::vector<uint8_t> Used;
};

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_FASTFLOW_H

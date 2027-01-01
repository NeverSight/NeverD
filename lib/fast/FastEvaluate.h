//===- FastEvaluate.h - Block evaluation for the fast route ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Turns each block's lifted operations into values and statements. A block
/// reads registers as the values they hold where it starts, computes with
/// the value graph, and leaves two things: the statements whose effects are
/// seen outside it (stores, calls, the transfer that ends it) and the value
/// of each register it wrote where it ends. Memory reads are values ordered
/// against the block's stores and calls; nothing is assumed about what a
/// store through a pointer may change.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTEVALUATE_H
#define NEVERD_LIB_FAST_FASTEVALUATE_H

#include "FastExplore.h"
#include "FastGraph.h"
#include "FastImageBytes.h"
#include "FastOperation.h"
#include "FastRegisters.h"
#include "FastSummary.h"
#include "FastValue.h"

#include "neverd/fast/Limits.h"
#include "neverd/ir/low/LowIR.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <array>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace neverd::fast {

struct ImageNames;

/// Whether two accesses to the frame share a byte. Compare the distance
/// between the starts so the end need not fit in a signed offset.
inline bool frameSlotsOverlap(int64_t A, unsigned ASize, int64_t B,
                              unsigned BSize) {
  return A < B ? uint64_t(B) - uint64_t(A) < ASize
               : uint64_t(A) - uint64_t(B) < BSize;
}

inline constexpr uint32_t NoStatement = UINT32_MAX;

enum class StatementKind : uint8_t {
  /// Writes B, Size bytes, at address A.
  Store,
  /// Calls Target, the destination a slot at Target holds (ThroughSlot), or
  /// the computed destination A. Its operands are the argument cells'
  /// values where it is made.
  Call,
  /// Intrinsic Target applied to the operands.
  Intrinsic,
  /// The atomic memory operation Opcode applied to the operands.
  Atomic,
  /// Ends the block: goes to the block's Taken edge when A holds, else on.
  Branch,
  /// Ends the block: jumps to the destination A computes, or to the one
  /// the slot at Target holds (ThroughSlot).
  ComputedJump,
  /// Ends the block: returns. Its operands are the result cells' values.
  Return,
  /// Ends the block: jumps to the function at Target. Operands as a call's.
  TailCall,
  /// Ends the block: runs on into the function at Target, which follows
  /// it. Operands as a call's.
  RunsInto,
  /// A listing-only diagnostic. Runtime marks the end of a path whose
  /// continuation is unknown, distinct from an architectural trap.
  Gap,
  /// Ends the block where the instruction stops execution, as a trap does.
  Stop,
  /// Reads Size bytes at device address Target, or writes the sole operand.
  /// The read has its own result even if another read has the same address.
  DeviceAccess,
};

/// What a computed jump turned out to be.
enum class JumpKind : uint8_t {
  /// Not known: the code it reaches is not part of what was read.
  Unresolved,
  /// An explicit transfer through A. Any cases indexed by B are only
  /// part of its domain. Keep the incoming machine state live at the exit.
  Runtime,
  /// B indexes the cases of the statement's block, or is NoValue for a
  /// single fixed successor.
  Table,
  /// A jump to another function with the frame given back: the import a
  /// slot holds, or the destination A computes.
  Tail,
};

/// What was done with the argument registers since a call, or since the
/// block or the function starts where no call was made since, for a
/// convention whose positions are one register of either kind each
/// (RegisterModel::SharesArgumentPositions), which has four: a bit for each
/// register, numbered as a statement's ArgumentsWritten numbers them.
struct ArgumentHistory {
  /// Set, whatever the call may change.
  uint8_t Set = 0;
  /// Read, and not set after, by an instruction other than the one that set
  /// it: by one that writes more than flags, and by one that writes nothing
  /// else.
  uint8_t Used = 0;
  uint8_t Tested = 0;
  bool operator==(const ArgumentHistory &) const = default;
  /// This, of what follows \p Before.
  ArgumentHistory after(const ArgumentHistory &Before) const {
    const auto Joined = [&](uint8_t Now, uint8_t Then) {
      return static_cast<uint8_t>(Now | (Then & ~Set));
    };
    return {static_cast<uint8_t>(Set | Before.Set), Joined(Used, Before.Used),
            Joined(Tested, Before.Tested)};
  }
};

struct Statement {
  bool hasUnknownSuccessor() const {
    return (Kind == StatementKind::ComputedJump &&
            (Jump == JumpKind::Unresolved || Jump == JumpKind::Runtime)) ||
           (Kind == StatementKind::Gap && Jump == JumpKind::Runtime);
  }
  /// Whether it is a call or a jump that leaves the function for a
  /// destination its instruction names.
  bool isNamedTransfer() const {
    return A == NoValue &&
           (Kind == StatementKind::Call || Kind == StatementKind::TailCall ||
            Kind == StatementKind::RunsInto ||
            (Kind == StatementKind::ComputedJump && Jump == JumpKind::Tail));
  }
  StatementKind Kind = StatementKind::Stop;
  JumpKind Jump = JumpKind::Unresolved;
  NdOp Opcode = NdOp::NOP;
  /// Store: the bytes written. Otherwise the bytes of the first result.
  uint8_t Size = 0;
  /// The memory address space of a store.
  uint8_t Space = 0;
  bool ThroughSlot : 1 = false;
  /// The live module register proved the named veneer binding.
  bool BoundModuleImport : 1 = false;
  /// This listing has no value to pass for the floating stack argument.
  bool MissingStackInput : 1 = false;
  /// A call: an instruction of the function reads what it leaves in the
  /// second integer result cell.
  bool SecondRead : 1 = false;
  /// A call of a function stated to return no more than the integer result
  /// cell holds, or a floating result, or nothing: the second one then has
  /// what the function left there, as any register a call may change.
  bool OneResult : 1 = false;
  /// Its block made a call before it.
  bool AfterCall : 1 = false;
  /// Its block made one before it that BlockBody::LeftSome counts.
  bool LeftSome : 1 = false;
  /// A store of the address of the instruction after its own, by an
  /// instruction that only takes that address: a call of the next
  /// instruction pushes it for the code there to pick up.
  bool PushesNextAddress : 1 = false;
  /// A store into the frame by an instruction that moves the stack pointer
  /// too: a push, which may be there only for the room.
  bool Pushes : 1 = false;
  /// A call that does not come back.
  bool NeverReturns : 1 = false;
  /// A call: an instruction of the function reads an integer result it
  /// returns.
  bool ResultRead : 1 = false;
  /// The most bytes of it one of the call's own block reads, from the lowest
  /// on; zero where none says how many the result has.
  uint8_t ResultBytes : 4 = 0;
  /// Whether running it changes memory, which ends its memory order.
  bool ChangesMemory : 1 = false;
  /// It takes arguments after a call its block made, and one of them may be
  /// the second result of that call: the call left the register alone the
  /// code before it had set, or another before it, only by chance.
  bool PassesSecond : 1 = false;
  /// A call where the convention passes arguments on the stack: how many
  /// words of them the call lists. Their values follow the stack pointer
  /// among the statement's operands, the one at the stack pointer first.
  uint8_t StackArguments = 0;
  /// How many of those words, from the first, the function called is
  /// known to take: the rest are what the call shows.
  uint8_t StackArgumentsTaken = 0;
  /// A cleanup amount can be known, immaterial because the caller
  /// replaces the pointer first, or symbolic in a partial listing.
  /// Conditional describes a caller constraint without a proved return.
  enum class Cleanup : uint8_t { Known, Unused, Symbolic, Conditional };
  Cleanup PrintedCleanup = Cleanup::Known;
  /// A call of a printf-family routine whose format is a constant string of
  /// the image, where the convention passes the arguments it names as named
  /// ones (RegisterModel::FormatArguments): the integer arguments the call
  /// passes, the routine's fixed ones and those the conversions name, and
  /// beside them FormatFloats, the floating ones. Zero where the format
  /// says nothing.
  uint8_t FormatIntegers = 0;
  uint8_t FormatFloats = 0;
  /// For a statement with a register snapshot: the argument positions
  /// whose cell the block wrote before it and after any earlier call, and
  /// those it neither wrote nor lost to an earlier call, which hold what
  /// they held where the block starts.
  uint16_t ArgumentsWritten = 0;
  uint16_t ArgumentsInherited = 0;
  /// Of the written ones: those whose cell no instruction has read since,
  /// other than the one that wrote it. A value put in an argument cell and
  /// read by nothing before a call is there for the call.
  uint16_t ArgumentsUnread = 0;
  /// Of the inherited ones: those the block has neither read nor written
  /// before it.
  uint16_t ArgumentsUntouched = 0;
  /// The same of the cell that carries a result's address, where the
  /// convention has one: ResultAddressUse bits.
  uint8_t ResultAddress = 0;
  /// Where a position is one register of either kind: what the block did
  /// with them since its last call, or since it starts.
  ArgumentHistory SinceCall;
  uint32_t Block = NoBlock;
  /// The memory order its operands are read under.
  uint32_t Order = 0;
  Value A = NoValue;
  /// A store: the stored value. A call: stackProbeBytes(), if known.
  Value B = NoValue;
  uint32_t FirstOperand = 0;
  uint32_t OperandCount = 0;
  /// An indexed byte store at a fixed frame base. Its observed span
  /// is a minimum extent, not a bound on the index.
  uint32_t IndexedFrameBytes = 0;
  uint64_t Target = 0;
  va_t Address = 0;
};

/// The constant number of bytes an authenticated page probe reads in
/// the integer result register. It has no ordinary register arguments.
inline Value stackProbeBytes(const Statement &S) {
  return S.Kind == StatementKind::Call ? S.B : NoValue;
}

struct CellValue {
  uint32_t Cell = 0;
  Value V = NoValue;
};

/// Values of cells, each cell at most once: in the order the cells were
/// given, with each cell's place among them, so that a cell is found in one
/// step and the values are visited, and cleared, in as many as they are.
class CellValueMap {
public:
  /// Takes cells below \p Cells.
  void resize(size_t Cells) { Place.assign(Cells, Absent); }
  void clear() {
    for (const CellValue &Held : Values)
      Place[Held.Cell] = Absent;
    Values.clear();
  }
  /// The value of \p Cell, made NoValue where it has none yet.
  Value &operator[](uint32_t Cell) {
    uint32_t &At = Place[Cell];
    if (At == Absent) {
      At = static_cast<uint32_t>(Values.size());
      Values.push_back({Cell, NoValue});
    }
    return Values[At].V;
  }
  /// The value of \p Cell, or null where it has none.
  const Value *find(uint32_t Cell) const {
    const uint32_t At = Place[Cell];
    return At == Absent ? nullptr : &Values[At].V;
  }
  std::vector<CellValue>::const_iterator begin() const {
    return Values.begin();
  }
  std::vector<CellValue>::const_iterator end() const { return Values.end(); }

private:
  static constexpr uint32_t Absent = UINT32_MAX;
  std::vector<uint32_t> Place;
  std::vector<CellValue> Values;
};

/// How the cell that carries a result's address stands at a transfer.
enum ResultAddressUse : uint8_t {
  /// The block wrote it before the transfer and after any earlier call.
  AddressWritten = 1,
  /// It was written so, and no other instruction has read it since.
  AddressUnread = 2,
  /// The block neither wrote it nor lost it to an earlier call.
  AddressInherited = 4,
};

/// What a block did to a cell that carries a result.
enum ResultUse : uint8_t {
  /// An instruction wrote it, after the block's last call.
  ResultWritten = 1,
  /// A call left it, and no instruction wrote it since.
  ResultLeftByCall = 2,
  /// An instruction other than the one that wrote it read what the block
  /// last gave it.
  ResultReadSince = 4,
  /// The block read it before giving it anything.
  ResultReadFirst = 8,
  /// The instruction that wrote it last took back room of the frame with it
  /// (RegisterModel::PopsRoom), or left something else there it was not run
  /// for.
  ResultLeftOver = 16,
  /// The block's last call came after what the others say, and leaves the
  /// cell alone, though the convention lets it change it. The check of a
  /// stack cookie is no such call.
  ResultPastCall = 32,
  /// An instruction read it since that call.
  ResultReadPastCall = 64,
  /// Of the integer cell: one that read it since (ResultReadSince) did more
  /// than copy it to another general register.
  ResultTakenSince = 128,
};

struct BlockBody {
  /// Its statements, in order: Count of them from First.
  uint32_t FirstStatement = 0;
  uint32_t StatementCount = 0;
  /// The cells it wrote, with the value each holds where it ends.
  uint32_t FirstOut = 0;
  uint32_t OutCount = 0;
  /// Cells that hold a constant or a stack address where it ends.
  uint32_t FirstFact = 0;
  uint32_t FactCount = 0;
  /// Cells known to hold a constant or a stack address where it starts,
  /// which its evaluation used in place of the cell's incoming value.
  uint32_t FirstKnown = 0;
  uint32_t KnownCount = 0;
  /// The cells assumed, where it starts, to hold what an edge that was not
  /// yet evaluated must also give them.
  uint32_t FirstAssumed = 0;
  uint32_t AssumedCount = 0;
  /// Its last call, or NoStatement.
  uint32_t LastCall = NoStatement;
  /// The memory orders from this one up to OrderOut are its own: those it
  /// made, and none where OrderOut is lower.
  uint32_t FirstOrder = 0;
  /// The cells below 64 that hold, where it ends, what one of its calls
  /// left in them, and whether the wider cells a call does not preserve do.
  uint64_t Lost = 0;
  bool WideLost = false;
  /// Whether it calls a function of which only the walk says that it leaves
  /// some of the registers alone integer arguments are passed in. Those still
  /// hold what they did by chance: no code keeps an argument there, as it may
  /// across a routine known for it, such as one that checks a stack cookie.
  bool LeftSome = false;
  /// Argument positions, as in a statement's ArgumentsWritten: those whose
  /// cell it wrote after its last call, and those a call of it left
  /// undefined and nothing wrote since.
  uint16_t ArgumentsSet = 0;
  uint16_t ArgumentsLost = 0;
  /// Of the set ones: those whose cell nothing read since the write; and
  /// the positions it neither read, wrote nor lost to a call.
  uint16_t ArgumentsUnreadOut = 0;
  uint16_t ArgumentsUntouched = 0;
  /// As a statement's, where it ends.
  ArgumentHistory SinceCall;
  /// The calls whose results the integer result cell, its second half and
  /// the floating result cell hold where it ends, or NoStatement.
  uint32_t ResultOf[3] = {NoStatement, NoStatement, NoStatement};
  /// What the block did last to the integer result cell, to the floating
  /// one and to the integer one's second half: ResultUse bits.
  uint8_t ResultUses[3] = {0, 0, 0};
  /// Where the block last wrote only the low bytes of the integer result
  /// cell, over what it merely still held (ValueGraph::LowOnly): how many.
  uint8_t ResultLowBytes = 0;
  /// The memory order where it ends.
  uint32_t OrderOut = 0;
  /// Of the words above the address the function's caller is returned to
  /// that a call lists (RegisterModel::ListsStackArguments), bit K the
  /// word K: those the block reads before it stores to them, which hold
  /// what they held where it started, and those it stores to. A word
  /// stored to in part counts as stored.
  uint32_t IncomingRead = 0;
  uint32_t IncomingStored = 0;
  /// Bits of Given->Slots whose assumed values this block actually used.
  uint8_t AssumedSlotReads = 0;
  bool Evaluated = false;
};

/// A call whose effect on the stack pointer is not known. A stack address
/// made after it carries its number, one more than its place among the
/// function's (ValueGraph::stackAfter), and lies above its offset by what
/// the call took off, and by what the calls its record goes back to did.
struct UnknownStackEffect {
  /// The call's instruction.
  va_t At = 0;
  /// The number of the call of unknown effect the stack pointer was made
  /// after where this one was made, or zero.
  uint32_t Before = 0;
  /// The call statement and the offset used as zero for addresses
  /// relative to its outgoing stack pointer.
  uint32_t Statement = NoStatement;
  int64_t Offset = 0;
  /// False if the incoming pointer had no offset from the entry stack.
  /// This chain cannot provide an equation for a return or a join.
  bool Based = true;
};

/// Two ways to one place of the stack pointer: the sum, over the calls of
/// unknown effect by number, of what each took off times its count is Sum.
struct StackEquation {
  /// The same sum as a difference of two cumulative cleanup amounts.
  uint32_t Left = 0;
  uint32_t Right = 0;
  int64_t Sum = 0;
  llvm::SmallVector<std::pair<uint32_t, int32_t>, 4> Terms;
};

/// What an evaluation says of the function as a whole. All of it is plain
/// data: a member added here is cleared with the rest and copied with it.
struct BodyMarks {
  /// The address of the function's module that the convention gives it in
  /// a register where it starts, as a value; NoValue where it has none.
  Value Module = NoValue;
  /// A pointer's signing, authenticating or stripping was read as the
  /// pointer.
  bool LeavesOutSigning = false;
  /// A path ends at a machine return whose destination is not proved
  /// to be the caller. Such an exit supplies no return value or ABI.
  bool UnverifiedReturn = false;
  /// A proved transfer or a sequence of frame writes can expose words
  /// below the entry ESP. Other incomplete paths expose only the caller's
  /// return slot and argument area.
  int64_t FirstExposedSlot = 0;
  /// A listing can continue conditionally after a displaced callee, or
  /// stop before it. Both can expose words in the caller's argument area.
  bool ConditionalStack = false;
  bool StoppedAtGap = false;
  bool keepsIncomingStore(int64_t Offset) const {
    return Offset >= FirstExposedSlot &&
           (UnverifiedReturn || ConditionalStack || StoppedAtGap);
  }
  /// An unplaced floating instruction may read any frame slot.
  bool OpaqueFloating = false;
  /// One listing-only stop can end the walk before a call. Keep the
  /// source of a live register assignment even when no store precedes it.
  struct {
    uint32_t Block = NoBlock;
    uint32_t Cell = UINT32_MAX;
    va_t Address = InvalidVA;
  } BeforeCall;
  /// A check the register model says the text leaves out was left out.
  bool LeavesOutChecks = false;
  /// Some statement only checks what a division needs
  /// (RegisterModel::ChecksDivision). After its operands come two values the
  /// division left in the result cells, NoValue where it left fewer.
  bool ChecksDivisions = false;
  /// An intrinsic was read as plain operations, which may be floating.
  bool ReadIntrinsics = false;
  /// A call passes a floating argument its format names
  /// (Statement::FormatFloats).
  bool FormatsFloats = false;
  /// Some value stands for a call's second integer result: an instruction,
  /// a transfer or a return of the block that made the call found it there.
  bool HasSecondResults = false;
  /// An instruction read one, or a write of part of the register kept the
  /// rest of it: another value may be made of one.
  bool ReadsSecondResults = false;
  /// One of FunctionBody::FrameStores may keep an integer argument: as wide
  /// as an address, it stores what an argument register holds where a block
  /// starts, or another register where a block that control reaches again or
  /// later does.
  bool KeepsArguments = false;
  /// How the function has its vector registers, which its cells are to be
  /// read with (RegisterModel::holdVectors()).
  VectorView Vectors = 0;
};

/// The evaluated form of one function.
struct FunctionBody : BodyMarks {
  std::vector<Statement> Statements;
  /// The stores to the frame at an offset known from where the function
  /// starts, by statement, in order.
  std::vector<uint32_t> FrameStores;
  std::vector<Value> Operands;
  std::vector<CellValue> Outs;
  /// Sorted incoming and outgoing facts share storage. A successor with
  /// one evaluated predecessor can refer to the same range by index.
  std::vector<CellValue> Facts;
  std::vector<CellValue> Assumed;
  std::vector<BlockBody> Blocks;
  /// The calls whose effect on the stack pointer is not known, and what
  /// the function's returns, joins and loops say of them.
  std::vector<UnknownStackEffect> Unknowns;
  std::vector<StackEquation> Equations;

  void clear() {
    static_cast<BodyMarks &>(*this) = {};
    eachArray([](auto &Array) { Array.clear(); });
    Equations.clear();
  }
  /// Gives \p Visit each array whose items are plain data: all but Equations.
  template <typename Fn> void eachArray(Fn Visit) {
    Visit(Statements);
    Visit(FrameStores);
    Visit(Operands);
    Visit(Outs);
    Visit(Facts);
    Visit(Assumed);
    Visit(Blocks);
    Visit(Unknowns);
  }
  /// An effect that survives even if the next transfer cannot be
  /// followed. Frame setup alone gives no useful prefix.
  /// A cleanup conflict can implicate earlier calls and pushed words.
  bool hasIndependentEffect(const ValueGraph &Values, bool IncludeStack) const;
  /// Find a surviving copy in a straight prefix ending before a call.
  /// Use its actual register write for navigation, even across changes to ESP.
  void recordIncomingCopy(const ExploredFunction &Function,
                          const ValueGraph &Values,
                          const RegisterModel &Registers, bool KeepStackWork);
  llvm::ArrayRef<CellValue> known(const BlockBody &B) const {
    return llvm::ArrayRef<CellValue>(Facts).slice(B.FirstKnown, B.KnownCount);
  }
  llvm::ArrayRef<Statement> statements(const BlockBody &B) const {
    return llvm::ArrayRef<Statement>(Statements)
        .slice(B.FirstStatement, B.StatementCount);
  }
  llvm::ArrayRef<CellValue> outs(const BlockBody &B) const {
    return llvm::ArrayRef<CellValue>(Outs).slice(B.FirstOut, B.OutCount);
  }
  llvm::ArrayRef<CellValue> facts(const BlockBody &B) const {
    return llvm::ArrayRef<CellValue>(Facts).slice(B.FirstFact, B.FactCount);
  }
  llvm::ArrayRef<Value> operands(const Statement &S) const {
    return llvm::ArrayRef<Value>(Operands).slice(S.FirstOperand,
                                                 S.OperandCount);
  }
};

/// What register cell \p Cell holds where \p Block ends, in the values of
/// that block.
Value cellAtEnd(const RegisterModel &Registers, const FunctionBody &Body,
                ValueGraph &Values, uint32_t Block, uint32_t Cell);

/// Use the buffer's actual frame offset in a byte store whose displacement
/// was split into several additions. Keep the index and any independent
/// uses of the partial address. May add nodes to \p Values.
void normalizeFrameByteStores(const BinaryImage &Image,
                              const RegisterModel &Registers,
                              const ImageNames &Names,
                              const FunctionGraph &Graph, FunctionBody &Body,
                              ValueGraph &Values);

/// What an evaluation takes for granted on behalf of a computed transfer that
/// could not be read without it. Each is checked against the values the
/// function then has: a cell by the evaluation itself, as the stack
/// pointer around a loop is, and a slot by FunctionFlow::unprovedSlot().
struct Assumptions {
  /// The register cells below 64 that hold, around a loop, the constant
  /// they hold where the loop starts.
  uint64_t Cells = 0;
  /// A slot of the frame that holds a constant once every path to a
  /// read has stored that value. A saved pointer can be narrower than
  /// the register that will carry it.
  struct Slot {
    /// From the stack pointer the function starts with.
    int64_t Offset = 0;
    /// The constant, and whether it is an address of the image, as
    /// ValueGraph marks one.
    uint64_t Bits = 0;
    uint8_t Address = 0;
    uint8_t Bytes = 0;
    va_t StoreAt = 0;
    llvm::SmallVector<va_t, 2> Others;
    bool namesStore(va_t At) const {
      return At == StoreAt || llvm::is_contained(Others, At);
    }
    /// Update the coverage of this word at one store. Only an actual save
    /// named by the assumption can establish coverage. A redundant write
    /// of the same constant can leave it intact. Report a verified save.
    bool observeStore(const ValueGraph &Values, int64_t At, const Statement &S,
                      uint8_t &Covered) const {
      if (!frameSlotsOverlap(At, S.Size, Offset, Bytes))
        return false;
      const ValueNode &N = Values.node(S.B);
      if (At != Offset || S.Size != Bytes || N.Kind != ValueKind::Constant ||
          N.Size != Bytes || Values.constantBits(S.B) != Bits ||
          N.Aux != Address) {
        Covered = 0;
        return false;
      }
      if (!namesStore(S.Address))
        return false;
      Covered = 1;
      return true;
    }
  };
  llvm::SmallVector<Slot, 2> Slots;
  /// Loops an evaluation of the function under these found to lose a cell,
  /// by the address each starts at: the next one knows it from the start.
  llvm::SmallVector<std::pair<va_t, uint32_t>, 4> LostAt;
  bool empty() const { return Cells == 0 && Slots.empty(); }
};

/// A return may lack an entry-relative address or provably use a
/// different one. Both prevent an ordinary cleanup summary.
enum class ReturnStackFailure : uint8_t { None, Unplaced, Displaced };

/// By the address of a format: what its conversions name, or nothing where
/// the strict reading does not read it.
using FormatCache = llvm::DenseMap<va_t, std::optional<FormatArguments>>;

/// What the format \p V a call of a printf-family routine is passed names: a
/// constant address of a format the image never changes (formatArguments()),
/// or the result of a message catalog's lookup in \p Body
/// (CalleeFacts::Messages) of such formats that all name the same, as the
/// translation of a message has its conversions. \p Known keeps what each
/// address names, where given.
std::optional<FormatArguments>
passedFormat(const BinaryImage &Image, const ValueGraph &Values,
             const FunctionBody &Body, const CallFacts &Facts,
             const RegisterModel &Registers, Value V,
             FormatCache *Known = nullptr);

/// A temporary lives for a single instruction. Index the first 64
/// aligned offsets already tracked by liveness and keep the rest by
/// exact byte offset. A later write at the same offset always wins.
class InstructionTemps {
  static constexpr unsigned Count = std::numeric_limits<uint64_t>::digits;
  std::array<Value, Count> Slots{};
  uint64_t Present = 0;
  llvm::SmallVector<std::pair<uint64_t, Value>, 4> Other;

public:
  static constexpr uint64_t bit(uint64_t Offset) {
    const uint64_t Delta = Offset - TmpBase;
    if (Delta % TmpStride || Delta / TmpStride >= Count)
      return 0;
    return uint64_t(1) << (Delta / TmpStride);
  }

  void clear() {
    Present = 0;
    Other.clear();
  }

  void set(uint64_t Offset, Value V) {
    if (const uint64_t Mask = bit(Offset)) {
      Present |= Mask;
      Slots[(Offset - TmpBase) / TmpStride] = V;
    } else
      Other.emplace_back(Offset, V);
  }

  std::optional<Value> get(uint64_t Offset) const {
    if (const uint64_t Mask = bit(Offset)) {
      if (Present & Mask)
        return Slots[(Offset - TmpBase) / TmpStride];
    } else {
      for (const auto &[At, V] : llvm::reverse(Other))
        if (At == Offset)
          return V;
    }
    return std::nullopt;
  }
};

/// Evaluates the blocks of functions of one image. One for each worker.
class BlockEvaluator {
public:
  BlockEvaluator(const RegisterModel &Registers, ValueGraph &Graph);

  /// Has the evaluations take what reading a shared lift of \p Table backwards
  /// found from whichever of them read it first, on any worker. The reading
  /// owns the table for the lifetime of its workers. \p Of is the model the
  /// evaluator's own was copied from.
  void shareLiveness(LiftTemplates::Storage &Table, const RegisterModel &Of) {
    Shared = Table.marksFor(Of) ? &Table : nullptr;
  }
  /// Has \p Own, which is the model this was made with, hold the vector
  /// registers of each function as that function does from its evaluation on
  /// (vectorsHeldBy()). Without it they stay in the cells of the ranges.
  void holdVectorsIn(RegisterModel &Own) {
    assert(&Own == &Registers);
    OwnRegisters = &Own;
  }

  /// What the evaluations that follow take for granted; null for
  /// nothing. An evaluation that finds a cell of it not to hold around a
  /// loop evaluates again without that cell.
  void setAssumptions(const Assumptions *Given) { this->Given = Given; }
  /// The operations the last evaluation read: those of the blocks it
  /// reached whose result something may see.
  uint64_t seenOperations() const { return SeenOperations; }
  /// The register cells below 64 that the function's operations write,
  /// before accounting for callees and the module save slot.
  uint64_t ownWrites() const;
  /// The same of the operations of \p Walk, evaluated or not.
  uint64_t operationWrites(const ExploredFunction &Walk) const;
  /// Appends to \p Taken what an evaluation takes from \p Facts of the
  /// function at \p Target, or of the import bound to the slot there, which a
  /// call or a jump that leaves the function names; with \p Bounds, what the
  /// function's computed jumps are resolved with as well. Facts that give the
  /// same for each such destination, and for the function itself
  /// (ownFactsTaken()), evaluate it to the same body.
  ///
  /// The words a function takes on the stack that came to be known only
  /// after its callers were evaluated (CalleeFacts::CameLater) are left out
  /// unless \p Words asks for them: the body then only lacks them where it
  /// calls the function, and is told them. Returns whether it has to be.
  bool factsTaken(const CallFacts &Facts, va_t Target, bool ThroughSlot,
                  bool Bounds, bool Words,
                  llvm::SmallVectorImpl<uint64_t> &Taken) const;
  /// Adds to each call in \p Body, and each jump that leaves the function,
  /// the words that factsTaken() left out of \p Known: as the evaluation of
  /// \p Graph that made the body lists them where it knows them.
  void tellStackArguments(const FunctionGraph &Graph, const CallFacts &Known,
                          FunctionBody &Body);
  /// The same of the function at \p Entry itself. \p Leaves says that it
  /// leaves for another by a jump, which passes on what it was passed.
  void ownFactsTaken(const CallFacts &Facts, va_t Entry, bool Leaves,
                     llvm::SmallVectorImpl<uint64_t> &Taken) const;
  /// The cells the last evaluation was given to assume and found not to
  /// hold.
  uint64_t droppedCells() const { return DroppedCells; }
  /// Whether the last evaluation stopped, with no reason given, because
  /// nothing it was given to assume was left: the function is then as it
  /// was evaluated without, which the caller already knows the end of.
  bool nothingLeftToAssume() const { return NothingLeft; }
  /// The cells the last evaluation was given to assume, or took as copies
  /// of such a cell, and gave up where a loop starts but kept elsewhere.
  uint64_t refusedGivenCells() const { return RefusedGivenCells; }
  /// Those loops and cells, as Assumptions::LostAt keeps them.
  llvm::SmallVector<std::pair<va_t, uint32_t>, 4> lostAt() const;
  /// The cells below 64 that held an address of the image where a loop of
  /// the last evaluation starts, which it did not take past there because
  /// the loop writes the cell.
  uint64_t lostAddresses() const { return LostAddresses; }
  /// The constants the last evaluation took cells to hold around loops on
  /// that account.
  llvm::ArrayRef<uint64_t> assumedConstants() const { return GivenConstants; }
  ReturnStackFailure returnStackFailure() const { return FailedReturn; }
  va_t unprovedStackAt() const {
    return UnbalancedCallAt != InvalidVA ? UnbalancedCallAt : ConflictAt;
  }
  bool hasUnbalancedCallee() const { return UnbalancedCallAt != InvalidVA; }

  /// Evaluates every reachable block of \p Function into \p Body, in the
  /// graph's order. Where a callee nothing is known of may take its
  /// arguments off the stack (RegisterModel::CalleesMayTakeArguments), what
  /// each such call took off is found anew from the places the function's
  /// returns, joins and loops need the stack pointer in, and the
  /// evaluation requires a unique solution except in a partial listing.
  /// Each evaluation may walk different paths, as past a call later
  /// found never to return. \p Facts, when
  /// given, says which registers known callees write; any other call writes
  /// every cell the convention does not preserve. False with \p Why set when
  /// the function has an operation the route does not take.
  bool evaluate(const ExploredFunction &Function, const FunctionGraph &Graph,
                const CallFacts *Facts, FunctionBody &Body, std::string &Why,
                bool Listing = false);

  /// Evaluate again after changing the assumed cells or slots. The
  /// instructions, graph, facts, body and listing mode must be the same
  /// as at the last call to evaluate().
  bool reevaluate(std::string &Why);

  /// Takes every call to write all the cells the convention lets it,
  /// whatever \p Facts says of the callee.
  void setCallsWriteAll(bool All) { CallsWriteAll = All; }

  /// The bytes the last evaluation found the callee of the call at \p Call
  /// to take off the stack from what the function's returns, joins and loops
  /// need; zero for a call whose callee's effect is known otherwise.
  int32_t takenOffBy(va_t Call) const { return TookOff.lookup(Call); }

  /// The addresses of the slots the loader binds to imports. A transfer
  /// whose destination was read from one goes through that slot, whether
  /// the instruction names the slot or an earlier one loaded it.
  void setImportSlots(const ImageNames *Slots) { ImportSlots = Slots; }

  /// The image, and every address the loader writes at when it relocates
  /// it, ascending, for a model that reads constants kept among the code:
  /// a read at a constant address of bytes the image never changes is
  /// then their value.
  void setLiterals(const BinaryImage *Image, llvm::ArrayRef<va_t> RelocatedAt) {
    LiteralImage = Image;
    LiteralRelocations = RelocatedAt;
  }

  /// The image, and every address the loader writes at when it relocates
  /// it, ascending: a read at a constant address of bytes the image never
  /// changes, as a bound a branch tests against, is their value.
  void setFixedBytes(const BinaryImage *Image,
                     llvm::ArrayRef<va_t> RelocatedAt) {
    FixedImage = Image;
    FixedRelocations = RelocatedAt;
  }

  /// The image, for a model whose convention keeps an address of the
  /// function's module in a register where the function starts, or whose
  /// calls go through linkage code the image describes.
  /// \p Shared is the address every function has there that the image
  /// says nothing else of.
  void setModuleImage(const BinaryImage *Image, std::optional<va_t> Shared) {
    ModuleImage = Image;
    SharedModule = Shared;
  }

  /// The image and the bounds of its table of own addresses, for a model
  /// that has one: a read of a slot of it that no import is bound to is
  /// the address the file gives the slot.
  void setOwnAddressTable(const BinaryImage *Image, va_t Begin, va_t End) {
    TableImage = Image;
    TableBegin = Begin;
    TableEnd = End;
  }

  /// Whether a target has the form of a pointer read at a fixed offset
  /// from a base still to be proved. This does not bind a slot.
  bool mayReadAddressTable(const Statement &Call) const;

private:
  struct CellState {
    /// The value whose part Part the cell holds, or NoValue before the
    /// block first reads or writes it.
    Value V = NoValue;
    /// The low LowSize bytes written over V, or NoValue.
    Value Low = NoValue;
    /// When the cell was last written, in the block's count of writes and
    /// calls; zero before the block writes it.
    uint32_t Stamp = 0;
    uint8_t Part = 0;
    uint8_t LowSize = 0;
    bool Touched = false;
    /// Low is all of the value: ValueGraph::LowOnly, or Whole.
    uint8_t Rest = ValueGraph::Whole;
  };

  /// One pass over the blocks. False with Refusal set on an operation the
  /// route does not take; false with Refusal empty when an assumption about
  /// a loop did not hold, after which that cell is no longer assumed.
  bool evaluateOnce();
  bool evaluateBlock(uint32_t Id);
  bool evaluateInstruction(const ExploredInstruction &Insn,
                           llvm::SmallVectorImpl<uint8_t> &Releases);
  /// Marks the operations of every block whose result nothing can see: a
  /// flag written again before it is read, on every path from where it is
  /// written, and a temporary only such flags read. Most of an
  /// instruction's operations compute flags.
  void markAllUnseen();
  /// Marks those of block \p Id, where the flags of \p FlagsOut may be read
  /// after it, and returns the flags that may be read where it starts.
  uint64_t markUnseen(uint32_t Id, uint64_t FlagsOut);
  /// The flags that may be read after block \p Id: those its successors
  /// may read where they start, every flag past an edge that closes a loop
  /// or a computed jump, and those calls keep past a way out of the
  /// function.
  uint64_t flagsOut(uint32_t Id) const;

  Value read(const WalkVar &Var);
  Value readRegister(const WalkVar &Var);
  /// The address \p V is of the machine's width, where a lifter widened it.
  Value address(Value V) const;
  bool write(const WalkVar &Var, Value V);
  bool writeRegister(const WalkVar &Var, Value V);
  /// Clears what \p Op, which leaves the first \p Kept bytes of a register as
  /// they are, clears of it. Whether that is all it does: a register the
  /// function has in one cell may hold more of it.
  bool clearAbove(const WalkOp &Op, unsigned Kept);
  /// The whole of \p Cell, as a value of the cell's width.
  Value cell(uint32_t Cell);
  /// Brings \p Cell's value up to date: its entry value before the block
  /// writes it, what a call left in it after one.
  void settle(uint32_t Cell);
  void setCell(uint32_t Cell, Value V, unsigned Part);
  Value entryValue(uint32_t Cell);
  /// The constant or address of the frame \p Cell holds where the block
  /// is, leaving its state as it was; NoValue where it holds another value.
  Value heldFact(uint32_t Cell);
  /// Whether \p V is a value every landing pad of the function starts with
  /// (RegisterModel::sharedAtLandingPads).
  bool padValue(Value V) const;
  /// Whether a landing pad of the function covers the call at \p At.
  bool coveredByLandingPad(va_t At) const;
  /// Keeps, at the call at \p At, which a landing pad covers, the facts
  /// heldFact() gives of each cell a call keeps and of the stack pointer, as
  /// the unwinder enters the pad with them.
  void keepAtThrowingCall(va_t At);
  /// The bytes of arguments pushed for the call at \p At that the unwinder
  /// takes off the stack as it enters a landing pad, or nothing where the
  /// frame's description does not say.
  std::optional<uint64_t> pushedArgumentBytes(va_t At) const;
  /// Where the landing pad at \p Pad starts, no path of the function
  /// reaching it: each cell a call keeps holds there what it held at the
  /// call that threw, and the stack pointer where that call returns to;
  /// where every call the pad covers kept one fact of a cell, the block
  /// starts knowing it.
  void enterLandingPad(va_t Pad);
  /// Whether \p Address is a multiple of \p Alignment wherever the image is
  /// loaded, as the calling convention aligns the stack, or since a check of
  /// another address of the frame passed. Where it is not known, the caller
  /// writes a check of it, and what passing that says of the stack pointer
  /// holds from here on.
  bool knownAligned(Value Address, uint64_t Alignment);
  Value loadAt(Value Address, unsigned Size, uint8_t Space);
  /// The words above the address the function's caller is returned to
  /// that the bytes [Offset, Offset + Size) from the stack pointer it
  /// starts with take part of, as BlockBody::IncomingRead counts them; none
  /// where calls list no such words.
  uint32_t incomingWords(int64_t Offset, unsigned Size) const;
  /// Whether the branch that is the only way into the block being evaluated
  /// says \p V, a value the block reads, is a number, no NaN: \p Below is
  /// then a bound made positive that it says the number's magnitude is less
  /// than, or zero.
  bool numberFacts(Value V, double &Below) const;
  /// What \p V, a cell's value where the block being evaluated starts, is:
  /// what the only block before it computed and left in the cell, or \p V.
  Value carriedValue(Value V) const;
  /// The block that is the only way into the block being evaluated and was
  /// evaluated before it, or NoBlock.
  uint32_t onlyWayIn() const;
  /// \p K as a positive finite number, where it is a constant or bytes the
  /// image never changes.
  std::optional<double> positiveBound(Value K) const;
  /// Whether \p Here, a value of the block being evaluated, is \p There, a
  /// value the block before it, \p From, made: the same operations of what
  /// each cell holds where this block starts, which is what \p From left
  /// in it.
  bool carriedFrom(uint32_t From, Value Here, Value There) const;
  void storeAt(Value Address, Value V, uint8_t Space, va_t At);
  void memoryChanged(bool StackOnly);
  uint32_t addStatement(StatementKind Kind, va_t At);
  void snapshotArguments(Statement &S);
  /// Statement::PassesSecond, of the transfer about to be made.
  bool passesSecond() const;
  /// Whether argument register \p Cell holds only low bytes of the block's
  /// own, fewer than the convention widens an argument to: no argument then.
  bool worksInArgument(uint32_t Cell) const;
  /// Sets the format's fields of \p S, a call whose arguments
  /// were snapshot, where its callee is of the printf family and the format
  /// it is passed says what further arguments it is passed.
  void formatArguments(Statement &S);
  void snapshotResults(Statement &S);
  /// Where the convention passes arguments on the stack: appends to the
  /// transfer statement \p Id the words of them it lists, which start at
  /// \p StackPointer, what that register holds there. \p Leaves says that it
  /// is a jump that leaves the function, not a call.
  /// For a call, Released is the number of outgoing words its block
  /// gives back on a stack-only, caller-cleanup convention.
  void listStackArguments(uint32_t Id, bool Leaves, Value StackPointer,
                          unsigned Released = 0);
  bool callerReleasesArguments() const {
    return Registers.ListsStackArguments && !Registers.ArgumentsOnStack &&
           Registers.IntegerArguments.empty() &&
           Registers.FloatArguments.empty() &&
           Registers.StackArgumentsFrom == 0;
  }
  /// Whether what a call passes on the stack can be told a body evaluated
  /// without it (tellStackArguments()). Where arguments are pushed, a call
  /// lists the words it shows as well as the ones its callee takes; and a
  /// slot the convention keeps in the frame reads as what it holds.
  bool tellsStackArguments() const {
    return Registers.ListsStackArguments && !Registers.ArgumentsOnStack &&
           Registers.ModuleSave == UINT32_MAX;
  }
  /// Whether \p Target only checks a stack cookie.
  static bool checksCookie(const CallFacts &Facts, va_t Target) {
    return std::binary_search(Facts.CookieChecks.begin(),
                              Facts.CookieChecks.end(), Target);
  }
  /// The register cells below 64 a call of the function at \p Target, of
  /// which \p Callee is known, or null, may write.
  uint64_t writtenBy(const CallFacts &Facts, const CalleeFacts *Callee,
                     va_t Target) const;
  bool fail(std::string Reason);
  /// The cells below 64, as a mask, that the blocks of the loop \p Head
  /// heads write: the blocks that reach an edge back to it.
  uint64_t loopWrites(uint32_t Head);
  /// Where arguments are passed on the stack: the cells below 64 a path
  /// from the function's start to block \p Wanted may have written, found
  /// the first time a block asks, for it and the blocks before it.
  uint64_t writtenBefore(uint32_t Wanted);

  const RegisterModel &Registers;
  RegisterModel *OwnRegisters = nullptr;
  ValueGraph &Values;
  const ExploredFunction *Function = nullptr;
  const FunctionGraph *Graph = nullptr;
  FunctionBody *Body = nullptr;
  std::string Refusal;

  uint32_t Current = NoBlock;
  std::vector<CellState> Cells;
  /// The cells a call keeps, and at each call a landing pad covers, read so
  /// far, what they held there: KeptCells.size() values from FirstKept.
  std::vector<uint32_t> KeptCells;
  struct ThrowingCall {
    va_t At = 0;
    uint32_t FirstKept = 0;
  };
  llvm::SmallVector<ThrowingCall, 8> ThrowingCalls;
  /// Whether ThrowingCalls is by address, as a landing pad looks its calls
  /// up in it.
  bool ThrowingCallsSorted = true;
  std::vector<Value> KeptValues;
  /// The function's first landing pad no path reaches, whose entry values
  /// of the exception object and selector every such pad starts with.
  uint32_t FirstLandingPad = NoBlock;
  /// The block's touched cells. Visit in register order on success and
  /// discard all of them on failure, including partial writes.
  std::vector<uint64_t> TouchedBits;
  /// When a call last wrote \p Cell, in the block's count of writes and
  /// calls, or zero; and that call.
  uint32_t lostTick(uint32_t Cell) const {
    return Cell < 64                       ? LostTick[Cell]
           : Registers.CallPreserved[Cell] ? 0
                                           : WideLostTick;
  }
  uint32_t lostBy(uint32_t Cell) const {
    return Cell < 64 ? LostBy[Cell] : WideLostBy;
  }

  const CallFacts *Facts = nullptr;
  /// What is stated of the function being evaluated, or null.
  const StatedFunction *OwnStated = nullptr;
  const ImageNames *ImportSlots = nullptr;
  const BinaryImage *ModuleImage = nullptr;
  std::optional<va_t> SharedModule;
  const BinaryImage *TableImage = nullptr;
  va_t TableBegin = 0;
  va_t TableEnd = 0;
  const BinaryImage *LiteralImage = nullptr;
  llvm::ArrayRef<va_t> LiteralRelocations;
  const BinaryImage *FixedImage = nullptr;
  llvm::ArrayRef<va_t> FixedRelocations;
  /// What the formats of the image read so far name.
  FormatCache Formats;
  /// Whether \p Address starts a function other than the one evaluated.
  bool startsAnother(va_t Address) const;
  /// The listed function whose address the slot at \p Slot, which no import
  /// has, holds once the image is loaded and ever after.
  std::optional<va_t> functionHeldAt(va_t Slot, unsigned Bytes) const;
  /// By cell: its argument position plus one, or zero.
  std::vector<uint8_t> ArgumentPosition;
  /// By cell: its place among the result cells as ResultUses numbers them,
  /// or NoResult.
  static constexpr uint8_t NoResult = 0xFF;
  std::vector<uint8_t> ResultPlace;
  /// By argument position: the instruction that last wrote the cell.
  uint32_t WrittenBy[16] = {};
  /// By argument position, and of the integer result cell: the instruction
  /// that read it first since it was written.
  uint32_t FirstReader[16] = {};
  uint32_t ResultReader = 0;
  /// What the first read of an integer result cell by the current
  /// instruction found recorded of that cell, for one that turns out to
  /// read only the bytes it writes back as they were.
  struct ResultReadBefore {
    uint32_t Instruction = 0;
    uint32_t Reads = 0;
    uint32_t Reader = 0;
    /// The call whose result it is, or NoStatement; whether that was read
    /// before, and its ResultBytes.
    uint32_t Call = NoStatement;
    bool CallRead = false;
    uint8_t CallBytes = 0;
    uint8_t Uses = 0;
    /// The cell's place in ResultUses.
    uint8_t Place = 0;
  } BeforeRead;
  /// Forgets the current instruction's read of the integer result cell at
  /// \p Place of ResultUses where that is the one read it made of the two.
  void forgetResultRead(uint8_t Place);
  /// Forgets it where \p Op of the instruction read the cell only for \p
  /// Made, which is the same whatever the cell holds.
  void forgetIdleRead(const WalkOp &Op, Value A, Value B, Value Made);
  /// Argument positions the block wrote and then read from another
  /// instruction, and those it read or wrote at all.
  uint16_t ReadSinceWritten = 0;
  uint16_t ArgumentsTouched = 0;
  /// Those that hold what an instruction left over there: what it was not run
  /// for, as the room of the frame a pop took back.
  uint16_t LeftOver = 0;
  /// The last instruction that leaves something over, and the register whose
  /// own value it puts back instead, or UINT32_MAX.
  uint32_t LeavesOver = 0;
  uint32_t PutsBack = UINT32_MAX;
  /// The function's pushes so far, where RegisterModel::PopsRoom asks: where
  /// each goes, its statement, and the register it stores as the function
  /// was entered with it or a call left it, or UINT32_MAX for a value.
  struct Push {
    int64_t Offset;
    uint32_t Statement;
    uint32_t Leftover;
  };
  llvm::SmallVector<Push, 8> Pushed;
  void notePush(int64_t Offset, Value V);
  /// Notes that the current instruction pops the word of the frame at \p
  /// Offset: whether what it leaves in a register is only the room.
  void notePop(int64_t Offset);
  /// Whether what the current instruction, which leaves something over,
  /// writes to \p Cell is that.
  bool leavesOver(uint32_t Cell) const;
  /// Whether the current instruction moves the stack pointer.
  bool movesStack() const;
  /// Whether \p Operands, those of a check of a division, always pass it.
  bool divisionFits(llvm::ArrayRef<Value> Operands) const;
  ArgumentHistory SinceCall;
  uint32_t Instruction = 0;
  /// The operations of the current instruction, and the last instruction
  /// onlyTests() was asked of with what it answered.
  llvm::ArrayRef<WalkOp> CurrentOps;
  uint32_t TestsAsked = UINT32_MAX;
  bool OnlyTests = false;
  /// Whether the current instruction writes nothing but flags, as a
  /// comparison does.
  bool onlyTests();
  /// Brings the two operands of an integer operation to the width it
  /// works at.
  void level(const WalkOp &Op, Value &A, Value &B);
  void noteRead(uint32_t Cell, unsigned Bytes);
  /// The part of it of a result cell, at \p K of ResultUses.
  void noteResultRead(uint8_t K, uint32_t Cell, unsigned Bytes);
  /// Whether the instruction only copies what it reads, whole or in part, to
  /// general registers.
  bool onlyCopies() const;
  /// How many bytes a result has as the current instruction reads \p Bytes
  /// of its register, from the lowest on: zero where that says nothing.
  uint8_t resultBytesRead(unsigned Bytes) const;
  void noteWrite(uint32_t Cell);
  /// What the other bytes of \p Cell are to an instruction about to write
  /// its low bytes alone: part of the value (ValueGraph::Whole) where the
  /// block wrote the register for this write to complete, which is where
  /// nothing else read it since; and otherwise what the register happened
  /// to hold (LowOnly).
  uint8_t restOf(uint32_t Cell) const;
  /// Whether \p New, about to replace the low bytes of \p Cell, is those
  /// with some bits changed, as `or $1, %cl` tags a pointer: the register's
  /// value is then all of it, but where those were a value of their own.
  bool changesInPlace(uint32_t Cell, Value New);
  /// The integer result cell, the floating one and the integer one's
  /// second half: ResultUse bits of the block so far, and the instruction
  /// that last wrote each.
  uint8_t ResultUses[3] = {0, 0, 0};
  uint32_t ResultWriter[3] = {0, 0, 0};
  /// The cell of each, as ResultUses numbers them.
  uint32_t resultCell(unsigned K) const {
    return K == 0   ? Registers.IntegerResult
           : K == 1 ? Registers.FloatResult
                    : Registers.IntegerResultHigh;
  }
  /// The cell that carries a result's address: the instruction that last
  /// wrote it, and whether another has read it since.
  uint32_t AddressWriter = 0;
  bool AddressRead = false;
  /// The cells below 64 the convention lets a callee change.
  uint64_t Unpreserved = 0;
  /// The cells below 64 that only pass arguments: of those the integer ones
  /// are passed in, all but the one that also has the result.
  uint64_t OnlyArguments = 0;
  /// BlockBody::LeftSome, so far.
  bool LeftSome = false;
  /// The count of writes and calls in the block so far.
  uint32_t Tick = 0;
  uint32_t LastCall = NoStatement;
  /// Whether the block's last transfer was a call of an ARM64EC call
  /// checker, which the transfer after it goes on through.
  bool AfterChecker = false;
  uint32_t LostTick[64] = {};
  uint32_t LostBy[64] = {};
  uint32_t WideLostTick = 0;
  /// The cells below 64 a call of the block wrote: those whose LostTick is
  /// not zero.
  uint64_t LostCells = 0;
  uint32_t WideLostBy = NoStatement;
  /// Memory order: reads under one order see one memory.
  uint32_t Order = 0;
  uint32_t NextOrder = 0;
  /// The block's own stores still known in the frame, all disjoint.
  /// Addresses made after different calls of unknown effect may be any
  /// distance apart. A write after a different call forgets all slots.
  struct FrameSlot {
    int64_t Offset;
    Value V;
  };
  std::vector<FrameSlot> Frame;
  std::map<int64_t, Value> LargeFrame;
  uint32_t FrameAfter = 0;
  void clearFrame();
  void storeInFrame(int64_t Offset, uint32_t After, Value V);
  Value storedInFrame(int64_t Offset, uint32_t After) const;
  /// Starts an __except body of 32-bit SEH with the frame the function set
  /// up (ExploredFunction::FrameEntries).
  void enterFrame();
  /// Bytes added to the stack pointer by the next instruction, or zero
  /// if it shows no such adjustment.
  uint64_t releasedNext(const ExploredInstruction &Insn) const;
  /// Words released by the caller for each instruction in this block.
  void stackReleases(llvm::SmallVectorImpl<uint8_t> &Releases) const;
  /// Every path from the instruction after this call replaces the stack
  /// pointer before reading it. Cache the answer at block entries only
  /// when the question crosses a block boundary.
  bool replacesStackBeforeUse();
  std::vector<uint8_t> ResetsStack;
  /// Consecutive dead operations from this one within its instruction,
  /// capped at one byte. A live operation has count zero.
  std::vector<uint8_t> Unseen;
  LiftTemplates::Storage *Shared = nullptr;
  LiftTemplates::Lift *Marks = nullptr;
  /// By block: the flags that may be read where it starts, once
  /// markAllUnseen() has reached it.
  std::vector<uint64_t> FlagsIn;
  /// The bytes of the register file the flags below cell 64 lie in: an
  /// operand that covers more than one byte of them reads each flag it
  /// covers.
  uint64_t FlagBytesBegin = UINT64_MAX, FlagBytesEnd = 0;
  /// The flags below cell 64, and those among them that calls keep.
  uint64_t AllFlags = 0;
  uint64_t KeptFlags = 0;
  /// The operations of the blocks markAllUnseen() last marked that it did
  /// not mark.
  uint64_t SeenOperations = 0;
  llvm::SmallVector<uint64_t, 16> LiveTemps;
  InstructionTemps Temps;
  /// Whether the stack pointer and the frame pointer are assumed to hold,
  /// where a loop starts, the stack address they hold where it is entered.
  bool AssumeStackPointer = true;
  bool AssumeFramePointer = true;
  /// By the address of a call of the function being evaluated whose
  /// callee nothing is known of: what it took off the stack, as found from
  /// the function's own returns, joins and loops.
  llvm::DenseMap<va_t, int32_t> TookOff;
  ReturnStackFailure FailedReturn = ReturnStackFailure::None;
  va_t UnbalancedCallAt = InvalidVA;
  va_t ConflictAt = InvalidVA;
  bool AllowSymbolicStack = false;
  /// See setCallsWriteAll().
  bool CallsWriteAll = false;
  uint32_t preparedRegister(bool IncludeSaved = false) const;
  bool copiedReturnAt(Value Top) const;
  void recordRegisterWriter();
  bool canStopBeforeReturn(Value Top) const;
  bool keepMachineReturn(const ExploredInstruction &Insn, Value Top);
  bool basedStack(Value V) const;
  /// The floating environments the function reads or sets itself
  /// (RegisterModel::TouchesFloatingEnvironment).
  uint8_t FloatingTouched = 0;
  /// The cell the model takes as a constant where the function starts, in
  /// a function that leaves its environment alone, and its bits; UINT32_MAX
  /// where there is none.
  uint32_t ConstantCell = UINT32_MAX;
  uint64_t ConstantBits = 0;
  /// The function names a register of the unfollowed range, which a read
  /// of a register stack's cell is checked against.
  bool StackNamed = false;
  /// The function returns a value of two registers, which its returns give
  /// back whole.
  bool ReturnsPair = false;
  /// The instruction being read.
  va_t InstructionAt = 0;
  /// Records that the stack addresses \p A and \p B are one address: what
  /// the calls of unknown effect they were made after took off makes up
  /// for the distance between their offsets.
  void equate(Value A, Value B);
  /// Whether \p A and \p B are stack addresses made after different calls
  /// of unknown effect, which are then taken to be one address and
  /// recorded so (equate()).
  bool sameButForUnknowns(Value A, Value B);
  /// Says what the calls of unknown effect took off, from the equations of
  /// the body, into TookOff. False with Refusal set where no amounts
  /// satisfy them; \p Found is set where one is found.
  bool solveStackEffects(bool &Found);
  /// Close the bounds on differences of cumulative cleanup amounts.
  bool solveCoupledEffects(bool &Found);
  bool listUnknownEffects();
  /// What a computed jump asked to be assumed; the cells of it still
  /// assumed in the evaluation under way, and those it found not to hold.
  const Assumptions *Given = nullptr;
  uint64_t GivenCells = 0;
  uint64_t DroppedCells = 0;
  /// The loop starts and cells given up at them alone, by dropGiven, and
  /// the cells given up everywhere, even as copies of a jump's base.
  llvm::SmallVector<std::pair<uint32_t, uint32_t>, 4> GivenRefusals;
  uint64_t RefusedGivenCells = 0;
  uint64_t RefusedCopies = 0;
  /// How many of those, the first ones, Assumptions::LostAt said.
  size_t TakenRefusals = 0;
  /// Gives up nothing yet, but for what Assumptions::LostAt says where
  /// \p Take is set.
  void assumeAll(bool Take);
  /// Whether the evaluation shows of each refusal taken from
  /// Assumptions::LostAt that no assumption keeps the cell there.
  bool showsTakenRefusals();
  /// Whether some way back to \p Head, where a loop starts, passes a call
  /// that changes \p Cell whatever is assumed, and no write of it after.
  bool callLosesInLoop(uint32_t Head, uint32_t Cell);
  uint64_t LostAddresses = 0;
  bool NothingLeft = false;
  /// Gives up the cell of entry \p Index of FunctionBody::Assumed, which
  /// a computed jump asked for and an edge into its block \p Head does
  /// not bear out: at that block, or everywhere once
  /// fast::limits::kMaxGivenLoopRefusals blocks have given cells up.
  void dropGiven(uint32_t Head, uint32_t Index);
  /// Whether \p Cell was given up where block \p Head starts.
  bool givenRefusedAt(uint32_t Head, uint32_t Cell) const;
  /// Whether every cell a computed jump asked to have assumed where a
  /// block that block \p Pred leads to starts is what \p Pred ends with;
  /// drops the first that is not.
  bool bearsOutGiven(uint32_t Pred);
  /// For each slot and block, whether every incoming path has stored the
  /// constant. Within the current block this becomes true at the store.
  llvm::SmallVector<std::vector<uint8_t>, 2> SlotCovered;
  /// What is known of the stack pointer the function started with: its
  /// residue modulo two to the power Bits, Bits zero where nothing is. The
  /// calling convention says it, or a check of alignment that passed. Where
  /// the block being evaluated stands, and by block, where each ended.
  struct StackResidue {
    uint8_t Bits = 0;
    /// Only the convention says it: a check of the function's own that it
    /// has fail shows that the function is entered in another way.
    bool ByConvention = false;
    uint64_t Residue = 0;
  };
  /// What the convention says of it, by how the function is entered.
  StackResidue enteredResidue() const;
  StackResidue Residue;
  std::vector<StackResidue> ResidueOut;
  /// What assumed each entry of FunctionBody::Assumed.
  enum class AssumedBy : uint8_t {
    StackPointer,
    FramePointer,
    Module,
    Given,
    Exception
  };
  std::vector<AssumedBy> AssumedWhy;
  llvm::SmallVector<uint64_t, 2> GivenConstants;
  /// Likewise for the module register and the slot it is kept in: that
  /// an edge closing a loop brings the function's module address back.
  bool AssumeModule = true;
  /// Likewise for the values every landing pad starts with
  /// (FirstLandingPad): that a pad not evaluated yet brings them to a block
  /// it leads to unchanged, as the others do. Given up register by register,
  /// as the way from one pad may change a register the others leave.
  llvm::SmallVector<uint32_t, 4> ExceptionGivenUp;
  /// The register writes of the blocks visited by markAllUnseen, and
  /// each block's writes including calls and the module save slot.
  uint64_t RegisterWrites = 0;
  std::vector<uint64_t> BlockWrites;
  /// By block, as writtenBefore() finds them in the graph's order: the
  /// cells below 64 a path from the function's start to it may have
  /// written, whether that is known yet, and how far the order is done.
  std::vector<uint64_t> WrittenBefore;
  std::vector<uint8_t> WrittenKnown;
  size_t WrittenUpTo = 0;
  std::vector<uint32_t> InLoop;
  std::vector<uint32_t> LoopWork;
  uint32_t LoopStamp = 0;
  /// Entry facts of the block being evaluated, by cell.
  CellValueMap EntryFacts;
  std::vector<CellValue> Scratch;
};

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_FASTEVALUATE_H

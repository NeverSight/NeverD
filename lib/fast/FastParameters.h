//===- FastParameters.h - What a function reads of its arguments -*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What a function's body says of the integer argument registers it is
/// entered with: how many low bytes of each it reads, and how it reaches
/// memory through one as wide as an address. The first pass reads this of
/// every function, with each whole register the function passes on to a
/// known destination set apart, so that what the destination does with it
/// can be added once every function is read (ParameterFact). The text is
/// then written from the same reading of the body, with what was settled
/// for the destinations standing for each register passed on.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTPARAMETERS_H
#define NEVERD_LIB_FAST_FASTPARAMETERS_H

#include "FastEvaluate.h"
#include "FastFlow.h"
#include "FastGraph.h"
#include "FastRegisters.h"
#include "FastSummary.h"
#include "FastValue.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace neverd {

struct BinaryImage;

namespace fast {

/// One read or write of memory outside the frame.
struct MemoryAccess {
  Value Address;
  /// What is read there, or what is written.
  Value Data;
  uint8_t Size;
  bool Written;
};

/// An address as C counts to it from a pointer: `*Base`, `Base[Distance]` or
/// `Base[Index + Distance]`.
struct ElementAddress {
  Value Base = NoValue;
  /// The elements the function counts on from there, or no value.
  Value Index = NoValue;
  /// And a number of them the code names beside those.
  int64_t Distance = 0;
};

/// Reads \p Address as that of an element of what a value points to: the value
/// itself, or a count of whole elements added to it. \p Width says of a value
/// how many bytes each element it points to takes, zero where it is no such
/// pointer. One that \p Opaque answers for is not looked into.
std::optional<ElementAddress>
elementAddress(const ValueGraph &Values, Value Address,
               llvm::function_ref<unsigned(Value)> Width,
               llvm::function_ref<bool(Value)> Opaque);

class ParameterReads {
public:
  ParameterReads(const BinaryImage &Image, const RegisterModel &Registers,
                 const ValueGraph &Values);

  /// The function the calls below read, as \p Flow analyzed it. A
  /// destination the flow's facts know is read as they say. With \p Settled
  /// set they know every one there is to know, and a register passed on to
  /// any other is read whole there; without, the first pass is under way
  /// and the functions of the image are still to come: a whole register
  /// passed on to a destination with no facts is read as nothing, and
  /// widths() lists it.
  /// \p Transfers has the body's calls and jumps to named destinations, by
  /// statement: see Statement::isNamedTransfer().
  void start(const FunctionGraph &Graph, const FunctionBody &Body,
             const FunctionFlow &Flow, bool Settled,
             llvm::ArrayRef<uint32_t> Transfers) {
    this->Graph = &Graph;
    this->Body = &Body;
    this->Flow = &Flow;
    this->Settled = Settled;
    this->Transfers = Transfers;
    findCopies();
    HomesKnown = false;
    Numbers.clear();
    FrameStoresKnown = false;
    Elements.clear();
  }

  /// Whether the text assigns \p Cell: a block leaves in it, for a later
  /// one to read, something other than what the block was entered with
  /// there.
  bool assigns(uint32_t Cell) const { return assignedBeside(Cell, NoBlock); }
  /// Whether the text assigns \p Cell anything but what it holds, moved:
  /// a block leaves in it, for a later one to read, a call's result or
  /// another value than the register itself with other values added to it
  /// or taken from it (FunctionFlow::reassigns). A pointer moved so is a
  /// pointer still; what a call leaves the text assigns nothing of.
  bool reassigns(uint32_t Cell) const;

  /// Whether \p V is an integer argument register as a block was entered
  /// with it, on some path with what the function was passed there or that
  /// moved by the function itself (arrives), and then its position. A
  /// block every path reaches only after the function gave the register
  /// another value, as a call's result or what another register held, is
  /// never entered with the argument: with \p Variable set such a block's
  /// register counts too, as the one variable the text has for the
  /// register.
  bool isArgument(Value V, unsigned &Position, bool Variable = false) const;
  /// Whether \p V is what a block was entered with in a register the
  /// function keeps an integer argument register in (findCopies), and then
  /// the position of that argument.
  bool isCopy(Value V, unsigned &Position) const;
  /// Whether \p V is an integer argument just as the function was passed it,
  /// in its register or in one it is kept in, and then its position: nothing
  /// else is ever there. \p Assigned remembers the registers looked at.
  bool isPassedOn(Value V, unsigned &Position,
                  llvm::SmallDenseMap<uint32_t, bool, 8> &Assigned) const;
  /// Whether \p V is a read of a slot of the frame that can hold there an
  /// integer argument as wide as an address, as the function was passed it or
  /// moved in that slot (findHomes), and then the position of that argument.
  /// A slot that can hold either of two there is read as neither.
  bool isHeld(Value V, unsigned &Position) const;

  /// Sets \p Bytes, by cell, to the low bytes the function reads of each
  /// integer argument register it is entered with, 1, 2 or 4, where every
  /// read of the register is of no more than its low bytes, and to zero
  /// for any other cell. \p LeftOut, where given, has a nonzero entry for
  /// each statement the text leaves out, which reads nothing; \p Floats,
  /// where given, one for each cell that carries a floating value, which is
  /// no narrower integer. \p Narrowed, where given, gets each destination,
  /// with whether it is a slot, that one of the registers is passed on to
  /// whole and whose facts say it reads the low bytes there: what was
  /// found depends on those facts. \p Passes and \p OnlyPassed, asked for
  /// while the first pass is under way, get every whole integer argument
  /// register that a call or a jump to a destination with no facts finds in
  /// an integer argument register, whatever the destination turns out to
  /// take, and a bit for each position whose register the function passes
  /// on so and reads nowhere itself. With \p IncomingOnly set, measure
  /// only the incoming argument. The text can then give later values
  /// assigned to the same register a separate, wider variable.
  void widths(llvm::ArrayRef<uint8_t> LeftOut, llvm::ArrayRef<uint8_t> Floats,
              std::vector<uint8_t> &Bytes,
              llvm::SmallVectorImpl<std::pair<va_t, bool>> *Narrowed = nullptr,
              llvm::SmallVectorImpl<ParameterPass> *Passes = nullptr,
              uint8_t *OnlyPassed = nullptr, bool IncomingOnly = false);

  /// Whether dropping the high bytes of this incoming register leaves
  /// all observed uses intact, including through copies to other cells.
  /// On failure, \p WiderCall distinguishes a direct argument widened by
  /// the callee's actual reads from an inconclusive slice.
  bool usesOnlyLowBytes(uint32_t Cell, unsigned Bytes,
                        bool *WiderCall = nullptr) const;

  /// A variable that may be a pointer: an integer argument register as
  /// wide as an address, or the frame slot the function keeps one in.
  /// The cell of a candidate that is a frame slot of the function's own
  /// and no parameter's.
  static constexpr uint32_t NoCell = UINT32_MAX;
  struct Candidate {
    uint32_t Cell;
    int64_t Home;
    bool Kept;
    /// ParameterFact's bits for the ways memory is reached through it.
    uint8_t Seen;
    /// This body itself accesses more than one byte through the base.
    bool DirectAccess = false;
    /// The function reaches bytes a variable number of them on from it.
    bool Indexed = false;
    /// How wide what the function reads and writes through it is, where all
    /// of it is of one width and lies at what it points to or a number of
    /// whole elements on (elementAddress); Unlike where it does not, zero
    /// where there is none.
    uint8_t Element = 0;
    static constexpr uint8_t Unlike = UINT8_MAX;
    /// Whether some of it is counted to from there, as in an array, and
    /// whether some lies a number of elements on that the code names, as in an
    /// array too but as a field of a record does as well.
    bool Array = false;
    bool Beside = false;
    /// Whether the function passes on the address of what lies a number of
    /// bytes on from it, as code does with a field of a record.
    bool Further = false;
    /// Whether some of it is a floating number.
    bool Floating = false;
    /// ParameterFact's bits for what the destinations it is passed on to do
    /// with the words as wide as an address it points to.
    uint8_t Words = 0;
    /// The record of a library's headers it points to, by the destinations it
    /// is passed on to and by the routines whose result it is given.
    RecordName Record = RecordName::None;
    /// How many bytes from it on the function reads or writes, as far as the
    /// code names them; Outside for more than a record takes, and for any in
    /// front of it.
    uint16_t Extent = 0;
    static constexpr uint16_t Outside = UINT16_MAX;
    void touches(int64_t Distance, unsigned Size) {
      if (Distance < 0 || Distance + Size >= Outside)
        Extent = Outside;
      else
        Extent = std::max(Extent, static_cast<uint16_t>(Distance + Size));
    }
    /// Whether pointers() stopped looking at what is read through it.
    bool Dropped = false;
    /// The record it points to, unless the function does with it what no
    /// pointer to that record is for (contradicts()).
    RecordName record(const LibraryRecords &Records) const {
      return contradicts(Records, Record, Seen, Extent) ? RecordName::Several
                                                        : Record;
    }
    /// Whether a variable that is used as ParameterFact's bits \p Uses say, and
    /// that memory is reached through up to \p Extent, points to no \p Record:
    /// it is a string or an index, or some of that lies outside of what
    /// \p Records say the record takes.
    static bool contradicts(const LibraryRecords &Records, RecordName Record,
                            unsigned Uses, uint16_t Extent) {
      return namesRecord(Record) &&
             ((Uses & (ParameterFact::IsString | ParameterFact::IsIndex)) ||
              Extent == Outside || !Records.holds(Record, Extent));
    }
    void reaches(unsigned Size, bool IsElement) {
      const uint8_t Width = IsElement ? static_cast<uint8_t>(Size) : Unlike;
      Element = Element == 0 || Element == Width ? Width : Unlike;
    }
    /// Whether what was seen so far of the function's own code says it points
    /// to bytes, whatever a destination it is passed on to does with it.
    bool isBytes() const {
      return !(Seen & ParameterFact::ReadsOther) &&
             (Indexed || (Seen & ParameterFact::IsString));
    }
    /// Whether what it points to may be an array of words as wide as an
    /// address, of \p AddressBytes, or one: what is done with such words is
    /// asked for only then.
    bool mayPointToWords(unsigned AddressBytes) const {
      return Element == AddressBytes && (Array || !Beside);
    }
    /// What the function's callers are told lies where it points, of which it
    /// does with the words there what ParameterFact's bits \p Words say, in
    /// code whose addresses are \p AddressBytes wide.
    ElementFact told(unsigned Words, unsigned AddressBytes) const;
    /// Adds what the destinations it is passed on to find there.
    void addTold(const ElementFact &Told);
  };
  /// Adds to each of \p Candidates what the function's memory accesses say
  /// of it, \p Accesses being each address read or written outside the
  /// frame with the bytes accessed there, and, with settled facts, what
  /// each destination it is passed on to does with it. \p ValueBits,
  /// needed where a candidate is kept in a slot, has \p MemoryBit set for
  /// each value that contains a read of memory. \p Records says whether a
  /// register that memory is reached at may be told to point to a record.
  void pointers(llvm::MutableArrayRef<Candidate> Candidates,
                llvm::ArrayRef<MemoryAccess> Accesses,
                llvm::ArrayRef<uint8_t> ValueBits, uint8_t MemoryBit,
                llvm::ArrayRef<uint8_t> LeftOut, bool Records);

  /// Adds to each of \p Slots, slots of the function's own frame as wide
  /// as an address, what is read through the values the text names as the
  /// slot: each read of it, and each value one of \p Stores, statements
  /// that store a value as wide as an address in a slot of the frame,
  /// stores in it, but those \p LeftOut has. Memory reached at one of those, a
  /// number of bytes or a variable number of elements from it, is what the slot
  /// points to, one added to an address of the image is an index, and so
  /// is what a destination it is passed to does with it, as the facts know.
  /// \p Accesses is each address read or written outside the frame with
  /// the bytes accessed there.
  /// \p Home maps a stack offset to its candidate in \p Slots, if any.
  void slots(llvm::MutableArrayRef<Candidate> Slots,
             llvm::function_ref<Candidate *(int64_t)> Home,
             llvm::ArrayRef<MemoryAccess> Accesses,
             llvm::ArrayRef<uint32_t> Stores, llvm::ArrayRef<uint8_t> LeftOut);

  /// Adds to each of \p Variables what is read through the values \p Named
  /// gives it for, as slots() does for the values the text names as a slot.
  template <typename NamedFn>
  void reached(llvm::MutableArrayRef<Candidate> Variables, NamedFn Named,
               llvm::ArrayRef<MemoryAccess> Accesses,
               llvm::ArrayRef<uint8_t> LeftOut);

  /// What the function reads or writes at an element of what a candidate
  /// points to (Candidate::Element), as slots() and pointers() found it.
  struct Element {
    Value Data;
    Candidate *Of;
    bool Written;
  };
  llvm::ArrayRef<Element> elements() const { return Elements; }

  /// Adds to each of \p Words, one for each of \p Of, what the function does
  /// with the words as wide as an address it reads and writes where that one
  /// points, for those \p Of that \p May answers for: what is done with a word
  /// read there, as reached() finds it, and what \p Uses says, by
  /// ParameterFact's bits, of a value written there. \p Of has the candidates
  /// elements() names. Whether there is any such word.
  bool words(llvm::ArrayRef<Candidate> Of,
             llvm::MutableArrayRef<Candidate> Words,
             llvm::function_ref<bool(const Candidate &)> May,
             llvm::function_ref<uint8_t(Value)> Uses,
             llvm::ArrayRef<MemoryAccess> Accesses,
             llvm::ArrayRef<uint8_t> LeftOut);
  /// The one of Words that words() added what is done with \p V to, a word
  /// read; or null.
  Candidate *word(Value V) const;

  /// Says of each of \p Of whose elements are as wide as a floating number
  /// whether they are such numbers: a floating operation reads one or makes
  /// it. In a function that has such operations nothing is known of those that
  /// no operation reads as integers either.
  void floatingElements(llvm::MutableArrayRef<Candidate> Of);

  /// Each address the function reads or writes memory at outside its
  /// frame, with the bytes accessed there: those made from a register one
  /// of \p Candidates may be read in, which are all that say anything of
  /// them. Nothing is walked where no address is made from one.
  void accesses(llvm::ArrayRef<Candidate> Candidates,
                std::vector<MemoryAccess> &Out);

  /// What a variable is that is given \p V, the result of a routine of the C
  /// library, by ParameterFact's bits.
  uint8_t givenResult(Value V) const {
    const DeclaredResult Returns = declaredResult(V);
    return Returns == DeclaredResult::String    ? ParameterFact::IsString
           : Returns == DeclaredResult::Pointer ? ParameterFact::IsPointer
                                                : 0;
  }

  /// The record of a library's headers \p V points to, the result of one of
  /// its routines.
  RecordName givenRecord(Value V) const {
    const CalleeFacts *Callee = calledFor(V);
    return Callee ? Callee->ReturnsRecord : RecordName::None;
  }

private:
  /// Whether a block other than \p Block leaves in \p Cell, for a later one
  /// to read, something else than what it was entered with there.
  bool assignedBeside(uint32_t Cell, uint32_t Block) const;
  /// Adds to what the function itself does with \p W what the destinations
  /// it is passed on to do with it, \p Told. What the function does itself, and
  /// a routine that takes a string, outrank what else a destination does: an
  /// array of bytes handed to code that takes a pointer to anything, and
  /// reaches a record through it, is an array of bytes still.
  struct ToldUses {
    uint8_t Uses = 0;
    ElementFact At;
    RecordName Record = RecordName::None;
  };
  static void addTold(Candidate &W, ToldUses By) {
    W.Record = joined(W.Record, By.Record);
    if (W.isBytes() || (!(W.Seen & ParameterFact::ReadsOther) &&
                        (By.Uses & ParameterFact::IsString)))
      By.Uses &= static_cast<uint8_t>(~ParameterFact::ReadsOther);
    else
      W.addTold(By.At);
    W.Seen |= By.Uses;
  }
  /// Whether \p V, a value as wide as an address, is a number, so that what it
  /// is added to in an address is the address; of any other two values, either
  /// may be what the other indexes. It is one by how it was made (isCount); as
  /// a variable all that reaches it of whose definitions give it numbers; or as
  /// the counter of a loop, which one of them starts at a number and another
  /// moves by one, or which one moves down until it is zero (countsDown).
  bool isNumber(Value V);
  /// Whether \p Moved, what the block \p Id leaves in a variable, is the
  /// variable moved down by a number, comes back to where it is moved, and is
  /// asked for zero on some way there. \p Reads says whether a value is a read
  /// of the variable in a block, and \p Keeps whether a block leaves the
  /// variable as it was entered with it, or moved.
  bool countsDown(uint32_t Id, Value Moved,
                  llvm::function_ref<bool(Value, uint32_t)> Reads,
                  llvm::function_ref<bool(uint32_t)> Keeps) const;
  /// Whether \p V is made as no address is: a narrower number widened, one
  /// scaled or divided and not brought back, the low bits of a value, or what
  /// a routine of the C library returns that is declared no pointer.
  bool isCount(Value V);
  /// The answer from a single operation, absent for a rounding pair
  /// whose input determines the answer.
  std::optional<bool> countKind(Value V) const;
  /// What the routine of the C library \p V is the integer result of a call
  /// of is declared to return.
  DeclaredResult declaredResult(Value V) const {
    const CalleeFacts *Callee = calledFor(V);
    return Callee ? Callee->Returns : DeclaredResult::Unknown;
  }
  /// What the facts know of the destination of the call \p V is the integer
  /// result of; null for any other value.
  const CalleeFacts *calledFor(Value V) const;
  /// What the format the transfer \p S passes \p Callee, if it names what
  /// follows it, says of each integer argument register, by the same bits.
  std::array<uint8_t, kParameterFacts>
  formatUses(const Statement &S, const CalleeFacts &Callee) const;
  /// Whether \p V is a value \p Is answers for with others added or taken.
  bool isMoved(Value V, llvm::function_ref<bool(Value)> Is) const;
  /// The slot of the frame \p V reads, whole and as wide as an address.
  std::optional<int64_t> slotRead(Value V) const;
  /// What isNumber() answered.
  llvm::SmallDenseMap<Value, bool, 8> Numbers;
  /// The stores to the frame, by the offset each starts at, the width of the
  /// widest, and the slots whose own address the function passes on or
  /// stores: found the first time isNumber() asks of a slot.
  std::vector<std::pair<int64_t, uint32_t>> FrameStores;
  std::vector<int64_t> AddressedSlots;
  unsigned WidestStore = 0;
  bool FrameStoresKnown = false;
  void findFrameStores();
  /// Adds to each of \p Variables what each destination it is passed on to
  /// does with it, as far as the facts know the destination: the routine's
  /// own declaration, for a routine of the C library, and what was settled of
  /// its body for a function of the image. \p Named has the variable the text
  /// names a value as, or null, and \p Skipped the transfers, by the
  /// statement's index, that pass none of them.
  template <typename NamedFn, typename SkippedFn>
  void askDestinations(llvm::MutableArrayRef<Candidate> Variables,
                       NamedFn Named, SkippedFn Skipped);
  /// The registers \p W may be read in, as a mask of the cells the flow
  /// tracks: its own, and those the function keeps it in. \p Unplaced is
  /// set where the flow has no bit for one.
  uint64_t places(const Candidate &W, bool &Unplaced) const;
  /// What the facts know of the destination of the transfer \p S, if they
  /// know it.
  const CalleeFacts *destination(const Statement &S) const {
    return S.A == NoValue && Flow->facts()
               ? Flow->facts()->find(S.Target, S.ThroughSlot)
               : nullptr;
  }
  bool isTransfer(const Statement &S) const {
    return S.Kind == StatementKind::Call || S.Kind == StatementKind::TailCall ||
           S.Kind == StatementKind::RunsInto ||
           (S.Kind == StatementKind::ComputedJump && S.Jump == JumpKind::Tail);
  }
  const BinaryImage &Image;
  const RegisterModel &Registers;
  const ValueGraph &Values;
  const FunctionGraph *Graph = nullptr;
  const FunctionBody *Body = nullptr;
  const FunctionFlow *Flow = nullptr;
  bool Settled = false;
  llvm::ArrayRef<uint32_t> Transfers;
  /// The registers the function keeps an integer argument register in,
  /// each with that argument's cell: the block the function starts with
  /// leaves the whole argument in one, as it was passed. What a block is
  /// entered with in such a register is the argument, or the argument
  /// moved, on each path from there that gave the register no other value
  /// (arrives).
  llvm::SmallVector<std::pair<uint32_t, uint32_t>, 4> Copies;
  void findCopies();
  /// A slot of the frame that some store gives an integer argument register
  /// as wide as an address: code compiled without optimization keeps each
  /// parameter in one from its start and copies it from there to its other
  /// variables, and optimized code keeps one there across a call.
  struct Home {
    int64_t Offset;
    uint8_t Position;
  };
  llvm::SmallVector<Home, 8> Homes;
  /// By memory order, which every read of memory names: a bit for each of
  /// Homes that some path leads to that order with the argument still in the
  /// slot. Any other store that reaches into the slot ends it.
  std::vector<uint64_t> Holding;
  /// Those of Homes that hold the argument wherever they are read, which
  /// Holding need not say.
  uint64_t Always = 0;
  bool HomesKnown = false;
  /// Finds the above for the body start() was given, the first time one of
  /// the calls below needs it.
  void findHomes();
  /// Whether a read isHeld() answers for is \p Address or one of the terms it
  /// is the sum of, or may be: not every term of a long sum is looked at.
  bool addsHeld(Value Address) const;
  /// By cell: one more than its position among the integer argument
  /// registers, or zero.
  std::vector<uint8_t> PositionOf;
  /// Whether some path from the block the function starts with to the
  /// block \p At passes no block that leaves in \p Cell anything but what
  /// the cell held, moved (FunctionFlow::rebinds): the block can be entered
  /// with the argument there, and what it does with the register it does
  /// with the argument on that path. \p Cell is an argument register, which
  /// that first block must leave as it found it, or with \p Copy set a
  /// register the function keeps one in, which that block gives the
  /// argument.
  bool arrives(uint32_t Cell, uint32_t At, bool Copy) const {
    const unsigned Index = Flow->indexOf(Cell);
    return Index < 64 && ((Flow->keptIn(At) >> Index) & 1) &&
           (Copy || !((Flow->rebinds(Graph->Entry) >> Index) & 1));
  }
  /// Whether \p V is an address of the image, or a number that can only be
  /// one.
  bool isImageAddress(Value V) const;
  /// What elements() gives.
  std::vector<Element> Elements;
  /// The words words() found read, by value.
  std::vector<std::pair<Value, Candidate *>> ReadWords;
  /// Adds to \p W the width of what \p Access reaches through it, where the
  /// address reads the variable as \p Read.
  void addElement(Candidate &W, const MemoryAccess &Access, Value Read);
  /// Scratch of pointers(): by value, whether memory is reached at it
  /// itself or a number of bytes from it.
  std::vector<uint8_t> IsBase;
  /// Scratch of widths(): how each value is read, and the cells read
  /// whole.
  std::vector<uint8_t> Shown;
  std::vector<uint8_t> ReadWhole;
};

} // namespace fast
} // namespace neverd

#endif // NEVERD_LIB_FAST_FASTPARAMETERS_H

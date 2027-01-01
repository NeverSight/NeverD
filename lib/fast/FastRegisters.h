//===- FastRegisters.h - Register cells of the fast route -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// How the fast route divides a target's register file into cells, the
/// units whose values it follows, and which cells the calling convention
/// gives a role. The layout and the convention come from the target's
/// register information; each architecture states its cell ranges in its
/// own file.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTREGISTERS_H
#define NEVERD_LIB_FAST_FASTREGISTERS_H

#include "FastOperation.h"
#include "FastValue.h"

#include "neverd/Common.h"
#include "neverd/ir/NdOps.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace neverd {
namespace libc {
struct LibCArity;
} // namespace libc

struct BinaryImage;
struct TargetRegInfo;

namespace fast {

struct CallFacts;
struct ExploredFunction;
struct FunctionGraph;
struct JumpTableShape;

/// One use of an intrinsic of the lifter: which one, its operands after
/// the one that names it, and the bytes of its result.
struct IntrinsicUse {
  uint64_t Which = 0;
  llvm::ArrayRef<Value> Operands;
  unsigned OutputBytes = 0;
  /// The floating environments the function reads or sets itself, as
  /// TouchesFloatingEnvironment's bits: a floating operation of one it
  /// leaves alone may be read as C's, which rounds and raises flags in that
  /// environment as the program's order leaves no trace of.
  uint8_t FloatingTouched = 0;
  /// Every operation of the instruction the intrinsic belongs to, itself
  /// among them.
  llvm::ArrayRef<WalkOp> InstructionOps;
  /// The address space of the memory the intrinsic reads, and how to read
  /// it: \p Bytes at \p Address, in the order the instruction reads.
  uint8_t Space = 0;
  Value (*Load)(void *Context, Value Address, unsigned Bytes,
                uint8_t Space) = nullptr;
  /// What the \p Bytes of the register file at \p Offset hold before the
  /// instruction, which LoadContext is given too.
  Value (*ReadRegister)(void *Context, uint64_t Offset,
                        unsigned Bytes) = nullptr;
  void *LoadContext = nullptr;
  /// Whether a test on the way to the instruction says \p V is a number,
  /// no NaN: \p Below is then a bound made positive that a test says its
  /// magnitude is less than, or zero.
  bool (*Number)(void *Context, Value V, double &Below) = nullptr;
  /// What \p V, a cell's value where the instruction's block starts, is:
  /// what the only block before it computed and left in the cell, or \p V.
  Value (*Carried)(void *Context, Value V) = nullptr;
  /// The preceding or following instruction in this block. An empty span
  /// marks a boundary, a gap or a transfer with a delay slot.
  llvm::ArrayRef<WalkOp> (*Adjacent)(void *Context, bool Next) = nullptr;
  /// What the queries above are given.
  void *FactsContext = nullptr;
};

/// What an intrinsic is in plain operations, where it is one of them.
struct IntrinsicMeaning {
  enum : uint8_t {
    /// Nothing plainer: it stays a statement of its own.
    Unknown,
    /// Its result is the value V.
    IsValue,
    /// Its result is AccessBytes read at Address, widened with zeros, or
    /// with the sign when Signed, where the result is wider.
    IsLoad,
    /// It stores V at Address.
    IsStore,
    /// It does nothing the text follows.
    IsNothing,
    /// It writes V to the RegisterBytes of the register file at Register,
    /// as a register of the model's own that the lifter keeps out of view.
    IsRegisterWrite,
  } Kind = Unknown;
  Value V = NoValue;
  Value Address = NoValue;
  uint64_t Register = 0;
  uint8_t RegisterBytes = 0;
  uint8_t AccessBytes = 0;
  bool Signed = false;
  /// The intrinsic signs, authenticates or strips a pointer, and V is the
  /// pointer: the text then says once that this is left out.
  bool LeavesOutSigning = false;
  /// Where not NoValue, the instruction faults unless this address is a
  /// multiple of Alignment, a power of two.
  uint8_t Alignment = 1;
  Value Aligned = NoValue;
};

/// A run of the register file cut into cells of one width.
struct CellRange {
  uint64_t Begin = 0;
  uint64_t End = 0;
  uint32_t FirstCell = 0;
  uint8_t CellBytes = 0;
};

/// The registers that hold vectors, each Stride bytes after the one before.
/// The ranges cut them into cells of PartBytes, since a function may write
/// less of one than it reads. Where one writes all of a register each time,
/// it has it as one cell (RegisterModel::holdVectors()).
struct VectorFile {
  static constexpr unsigned PartBytes = 8;
  uint64_t Begin = 0;
  unsigned Stride = 0;
  unsigned Count = 0;
  uint32_t FirstCell = 0;
  /// By register: the convention passes an argument or a result in its first
  /// cell; a return hands a result back there; a call leaves that cell as it
  /// was.
  uint32_t Passed = 0;
  uint32_t Returned = 0;
  uint32_t Preserved = 0;

  /// The register of \p Offset, or Count and more for a byte of none.
  uint64_t indexOf(uint64_t Offset) const {
    return Stride ? (Offset - Begin) / Stride : UINT64_MAX;
  }
  /// Where the register \p Index starts.
  uint64_t offsetOf(uint64_t Index) const { return Begin + Index * Stride; }
};

/// Of each vector register, by two bits of its own, how a function has it: 0
/// for cells of VectorFile::PartBytes, and otherwise one cell of twice as
/// many bytes for each step.
using VectorView = uint64_t;

/// An access to some elements of a vector in memory: how many bytes each has,
/// zero for no such access, and whether it writes them.
struct MaskedMemory {
  uint8_t ElementBytes = 0;
  bool Writes = false;
};

struct RegisterModel {
  const TargetRegInfo *Target = nullptr;
  BinaryFormat Convention = BinaryFormat::Unknown;
  /// The register file's cells, in ascending ranges.
  llvm::SmallVector<CellRange, 4> Ranges;
  uint32_t CellCount = 0;

  /// Bytes of an address: of the stack pointer and of what a jump goes to.
  unsigned AddressBytes = 8;
  /// A narrower pointer represented in an address register by sign extension.
  /// Zero when the ABI does not have such a representation.
  unsigned SignedPointerBytes = 0;
  uint32_t StackPointer = 0;
  /// The cell the convention keeps a frame address in, or UINT32_MAX.
  uint32_t FramePointer = UINT32_MAX;
  /// The cell that keeps the stack pointer the caller had while the
  /// function runs, to give it back at the return, as Xtensa's register
  /// window does: what it holds is no address the function lets out.
  /// UINT32_MAX where none does.
  uint32_t CallerStackPointer = UINT32_MAX;
  /// The cell a call leaves its return address in, or UINT32_MAX where a
  /// call puts it on the stack, at the stack pointer the callee starts
  /// with.
  uint32_t LinkRegister = UINT32_MAX;
  /// The registers that only say where execution is: the program counter,
  /// where the instructions name it as a register and each is lifted with
  /// the value it then holds, and the register a call leaves its return
  /// address in. No register where a machine has none of the kind.
  uint64_t ProgramCounterRegister = UINT64_MAX;
  uint64_t ReturnAddressRegister = UINT64_MAX;
  bool countsExecution(uint64_t Register) const {
    return Register == ProgramCounterRegister ||
           Register == ReturnAddressRegister;
  }
  /// Register initialized from the entry address or descriptor by the caller.
  /// UINT32_MAX where the convention has no such register.
  uint32_t EntryAddress = UINT32_MAX;
  /// Override the code address for an ABI that supplies a descriptor's
  /// static chain in its entry register. An ambiguous chain stays unknown.
  std::optional<va_t> (*EntryRegisterAddress)(const BinaryImage &,
                                              va_t) = nullptr;
  /// Where a direct call or jump to \p Target goes, for a machine whose
  /// functions have more than one way in or are reached through linkage
  /// code the loader knows the end of; null where a destination is itself.
  /// \p SavesModule is set where linkage code on the way stores the module
  /// register in the slot the convention keeps for it, \p KeepsModule
  /// where what is called returns with that register as it found it.
  va_t (*ResolveTarget)(const BinaryImage &Image, va_t Target,
                        bool &SavesModule, bool &KeepsModule) = nullptr;
  /// The cell of a register that holds an address of the function's
  /// module where the function starts, and that address for the function
  /// at \p Entry, where the loader knows it; UINT32_MAX and null where
  /// the convention has no such register.
  uint32_t ModuleRegister = UINT32_MAX;
  std::optional<va_t> (*ModuleAddress)(const BinaryImage &Image,
                                       va_t Entry) = nullptr;
  /// Where the convention has a caller keep the module register across a
  /// call that loses it: a slot of the caller's frame, ModuleSaveOffset
  /// past the stack pointer, that no callee writes. ModuleSave is a cell
  /// of the model's own, no register of the machine, for what that slot
  /// holds; ModuleRegisterAt and StackRegisterAt are the two registers'
  /// places in the register file. UINT32_MAX where there is no such slot.
  uint32_t ModuleSave = UINT32_MAX;
  int64_t ModuleSaveOffset = 0;
  uint64_t ModuleRegisterAt = 0;
  uint64_t StackRegisterAt = 0;
  /// Whether the code at \p Target is linkage code that goes on to the
  /// address a slot holds, the slot lying \p Displacement past what the
  /// register at \p Register of the caller's holds: a call there is a
  /// call through that slot. Null where the machine has no such code.
  bool (*LinkageSlot)(const BinaryImage &Image, va_t Target, uint64_t &Register,
                      uint64_t &Displacement) = nullptr;
  /// The address every function of the image the loader knows one for
  /// has there, when they all have the same: code the loader has nothing
  /// for, as the linkage code a linker adds, is entered with it too.
  std::optional<va_t> (*SharedModuleAddress)(const BinaryImage &Image) =
      nullptr;
  /// The code reaches the image's own code and data through a table of
  /// addresses, the section named OwnAddressTable, whose slots the loader
  /// only moves with the image unless it binds one to a symbol: a read of
  /// such a slot that no import is bound to is the address the file gives
  /// it. Null where the machine has no such table.
  const char *OwnAddressTable = nullptr;
  /// Says of a lifter intrinsic, by its number, that it is a check the
  /// machine makes at nearly every instruction, as of the alignment of an
  /// address before each memory access: the text leaves those out and
  /// says so once, in the words of LeftOutNote, a whole sentence. Null
  /// where the text writes every check.
  bool (*LeavesOutCheck)(uint64_t Intrinsic) = nullptr;
  const char *LeftOutNote = nullptr;
  /// Says of a lifter intrinsic, by its number, that it only checks what the
  /// division of the same instruction needs of its operands: a divisor that
  /// is not zero, and a quotient that fits. Its operands are the dividend,
  /// twice as wide as the divisor, the divisor, and whether they are numbers
  /// with a sign. It changes nothing, and the text leaves it out where it has
  /// the division. Null where the machine divides whatever the operands are.
  bool (*ChecksDivision)(uint64_t Intrinsic) = nullptr;
  /// Says of a lifter intrinsic, by its number, that it only gives a
  /// value and has no effect of its own, as a value the architecture
  /// leaves unpredictable: the text leaves out a statement of one whose
  /// results nothing reads. Null where the architecture has none.
  bool (*OnlyGivesValue)(uint64_t Intrinsic) = nullptr;
  /// Says of a lifter intrinsic, by its number, that its first two results
  /// are the low and the high half of one number, as x86 gives its counters
  /// in EAX and EDX: the text takes the number whole, as C's function for
  /// the instruction returns it. Null where the architecture has none.
  bool (*GivesOneNumber)(uint64_t Intrinsic) = nullptr;
  /// Says of a lifter intrinsic, by its number, that what it leaves in the
  /// registers that carry arguments is only how far it came, as x86's
  /// repeated string instructions leave their count and their addresses:
  /// nothing set for a call. Null where the architecture has none.
  bool (*LeavesProgress)(uint64_t Intrinsic) = nullptr;
  /// Says of a lifter intrinsic, by its number, that it changes memory at
  /// its first operand, as many bytes as its second has, which its name
  /// leaves open: the text gives the address as a pointer to a number of
  /// that width. Null where the architecture has none.
  bool (*ChangesAsWide)(uint64_t Intrinsic) = nullptr;
  /// What the text calls the operation ReadIntrinsic named \p Name
  /// (ValueGraph::named) on registers of \p Bytes, the wider of its operand
  /// and its result: C's function for the instruction. Null where the
  /// architecture names none.
  std::string (*NameOf)(uint8_t Name, unsigned Bytes) = nullptr;
  /// Whether NameOf also names one operation done to each element of a
  /// vector (ElementOperation): the walk then keeps each as that.
  bool NamesElements = false;
  /// C's function for a register of \p Bytes with one number, or one vector,
  /// of \p ElementBytes in the place of every element, as such an operation
  /// has it (ElementOperation::Repeated): the one that takes a floating number
  /// where \p Floating. Set where NamesElements is.
  std::string (*NameRepeated)(unsigned ElementBytes, bool Floating,
                              unsigned Bytes) = nullptr;
  /// Says of a lifter intrinsic, by its number, that it reads or writes those
  /// elements of a vector in memory whose highest bit another vector has set.
  /// Its operands are the address, that vector and what it writes, if it
  /// writes. NameMasked is C's function for one on \p Bytes, which takes a
  /// mask with a bit for each element where \p ByBits, and else that vector;
  /// empty where there is none. Null where the architecture has neither.
  MaskedMemory (*ReadsMasked)(uint64_t Intrinsic) = nullptr;
  std::string (*NameMasked)(MaskedMemory Access, unsigned Bytes,
                            bool ByBits) = nullptr;
  /// What the names of the text's own variables start with, before their
  /// number: a letter no register of the machine is named with a number
  /// after.
  const char *TemporaryPrefix = "v";
  /// The cell a caller puts the address of a result in that the result
  /// registers do not hold, where the convention keeps a register of its
  /// own for that; UINT32_MAX where the address is an argument like any
  /// other.
  uint32_t ResultAddress = UINT32_MAX;
  /// Cells that carry integer and floating arguments, in order.
  llvm::SmallVector<uint32_t, 8> IntegerArguments;
  llvm::SmallVector<uint32_t, 8> FloatArguments;

  /// The optional register stack input occupies the final snapshot slot.
  /// It is independent of the convention's positional floating arguments.
  bool hasStackInputSlot() const {
    return !FloatArguments.empty() && FloatArguments.back() == StackCellBegin;
  }
  unsigned positionalFloats() const {
    return FloatArguments.size() - hasStackInputSlot();
  }

  /// The convention has the caller widen a narrower integer argument to this
  /// many bytes by its signedness, or compilers do so and rely on it: a
  /// function may then read more of the register than the argument has. Zero
  /// where the register's other bytes are unspecified.
  unsigned ExtendedArgumentBytes = 8;
  /// Whether an int in the integer result register is widened to all of it by
  /// its sign, as such a convention widens an argument: the bytes above the
  /// int then say nothing of how wide the result is, whoever writes or reads
  /// them.
  bool widensResults() const {
    constexpr unsigned Int = sizeof(int32_t);
    return ExtendedArgumentBytes > Int && IntegerResult != UINT32_MAX &&
           cellBytes(IntegerResult) > Int;
  }
  /// Compilers push an argument register they have no use for, to keep the
  /// stack aligned or to make room there, or to save it where the convention
  /// also keeps it across calls, as the AVR's r8-r17. A push of an argument
  /// as it was passed, or of bytes of it, into a slot of the frame nothing
  /// reads, is then no read of the argument, and is not written; nor is one
  /// of a register that holds nothing.
  bool PushesUnreadArguments = false;
  /// Compilers take room they pushed, or made with a smaller stack pointer,
  /// back by popping it into any register a call may change: what such a pop
  /// leaves there is neither set for a call nor returned.
  bool PopsRoom = false;
  /// Code writes bytes of the registers that carry arguments one at a time,
  /// as the AVR's do a register pair's: a write of some of a cell's bytes
  /// keeps the others, and a cell whose incoming bytes nothing reads is no
  /// argument (FunctionFlow::undemandedArguments).
  bool WritesArgumentBytes = false;
  /// Leaf functions may preserve an otherwise unused integer argument
  /// register by saving an entire word in their own frame and restoring
  /// it before returning. Any exposed frame address keeps such a save.
  bool PreservesArgumentWords = false;
  /// Where the stack lies in a window of the address space that pointers
  /// narrower than an address reach: the AVR's 16-bit data pointers reach
  /// its data space, at 0x800000 in the image. A frame address cut to such
  /// a pointer and moved back into the window is the frame address. No
  /// window where StackWindowBytes is zero.
  uint64_t StackWindowBase = 0;
  unsigned StackWindowBytes = 0;
  /// The slots ARM64EC code calls its call checkers through, sorted
  /// (BinaryImage::HybridCallCheckers): a call through one is nothing to
  /// the route, as the checker gives back in x11 what to call for the
  /// destination x11 names and keeps the registers that pass arguments.
  std::vector<va_t> CallCheckers;
  /// The slots x64 code compiled for Control Flow Guard calls and jumps
  /// through, sorted (RuntimeCallablePointerSlotKind::GuardCFDispatch and
  /// GuardXFGDispatch): the dispatcher the system puts in one goes on to the
  /// address in DispatchedAddress, with everything else as its caller left
  /// it.
  std::vector<va_t> CallDispatchers;
  uint64_t DispatchedAddress = 0;
  /// The image's x64 code, its ranges sorted, where ARM64EC code goes on
  /// through a destination a call checker was given: the checker gives back
  /// the exit thunk that enters the x64 function there, so the jump after
  /// it leaves for a function of the image's x64 view.
  std::vector<std::pair<va_t, va_t>> CheckedX64Code;
  bool inCheckedX64Code(va_t Address) const {
    const auto It = std::upper_bound(
        CheckedX64Code.begin(), CheckedX64Code.end(), Address,
        [](va_t A, const std::pair<va_t, va_t> &R) { return A < R.first; });
    return It != CheckedX64Code.begin() && Address < std::prev(It)->second;
  }
  /// The caller keeps room on its stack for the arguments it passes in
  /// registers, and a function with a variable argument list puts them
  /// there: such a function has no save area in a frame of its own.
  bool CallerHomesArguments = false;
  /// Each argument position has one register for an argument, its integer
  /// cell or its floating one, as Win64 gives the first four: a function
  /// that takes an integer at a position takes no floating argument there,
  /// and one that takes a floating argument at a position does not take
  /// the integer cell there (sharedArgumentPositions).
  bool SharesArgumentPositions = false;
  /// An argument of two registers starts at an even one, so that the odd
  /// one before it stays unset, and such arguments are common, as the
  /// 64-bit ones of a machine with registers of four bytes are. A call
  /// that sets the two registers after an odd one it did not set is then
  /// taken to leave that one out.
  bool PadsArgumentPairs = false;
  /// The same holds of the arguments a function names, not only of the
  /// variable ones: a function that reads an argument register and not the
  /// odd one before it does not take that one, and nothing passes it.
  bool PadsNamedArgumentPairs = false;
  /// Cells that carry a result: the integer one, its second half and the
  /// floating one. UINT32_MAX where the convention has none.
  uint32_t IntegerResult = UINT32_MAX;
  uint32_t IntegerResultHigh = UINT32_MAX;
  uint32_t FloatResult = UINT32_MAX;
  /// The convention cannot pass an argument or a result address in the
  /// integer result cell. Its incoming value alone is then no result.
  bool DedicatedIntegerResult = false;
  /// The cells the unwinder enters an Itanium landing pad with the exception
  /// object and its selector in (landingPadRegisters), or UINT32_MAX.
  uint32_t ExceptionObject = UINT32_MAX;
  uint32_t ExceptionSelector = UINT32_MAX;
  /// Whether the code keeps the registers CallPreserved names as its
  /// convention does, so that a store of one into a slot read only to put
  /// it back saves it even past a restore of it: not Go's code, whose
  /// convention passes arguments in some of them and keeps none across a
  /// call.
  bool KeepsPreservedRegisters = true;
  /// Whether every landing pad of a function starts with one value of
  /// \p Cell, the same in each: the exception object and its selector, and
  /// a register a call keeps, as wide as an address, other than the stack
  /// pointer, which holds what the unwinder put back for the exception
  /// that entered.
  bool sharedAtLandingPads(uint32_t Cell) const {
    return Cell == ExceptionObject || Cell == ExceptionSelector ||
           (Cell < CallPreserved.size() && CallPreserved[Cell] &&
            Cell != StackPointer && cellBytes(Cell) == AddressBytes);
  }
  /// Whether the machine keeps the low byte of a value first in memory.
  /// Where the convention returns a value of two registers, the integer
  /// result cell then holds its low half and IntegerResultHigh its high
  /// half; a big-endian machine returns them the other way round.
  bool LittleEndian = true;
  /// Whether the convention returns the high half of a value of two
  /// registers in the integer result cell whatever the byte order, as the
  /// AVR returns a 32-bit value in r25:r24 above r23:r22
  /// (TargetRegInfo::IntegerReturnPairHighFirst).
  bool ResultHighHalfFirst = false;
  /// Whether the integer result cell holds the low half of a value of two
  /// registers.
  bool resultCellHoldsLowHalf() const {
    return LittleEndian && !ResultHighHalfFirst;
  }
  /// Whether a function may return one value in the integer result cell
  /// and IntegerResultHigh together: a value twice as wide as registers of
  /// four bytes, or of two as the AVR's pairs.
  bool returnsPairs() const {
    if (IntegerResult == UINT32_MAX || IntegerResultHigh == UINT32_MAX)
      return false;
    const unsigned Width = cellBytes(IntegerResult);
    return (Width == 4 || Width == 2) && cellBytes(IntegerResultHigh) == Width;
  }
  /// A run of the register file the route does not follow, with what it
  /// holds; empty when it follows all of it. On x86 the x87 register
  /// stack: the lifter numbers its registers in the order instructions are
  /// lifted, which is not the order they run in.
  uint64_t UnfollowedBegin = 0;
  uint64_t UnfollowedEnd = 0;
  const char *Unfollowed = "";
  /// The low bits a jump through a register clears in the address it goes
  /// to: a destination with them masked off is the destination.
  uint64_t JumpClears = 0;
  /// How the walk reads the machine's code: FunctionExplorer::setWalk()
  /// says what each of these is.
  bool ModeByAddress = false;
  bool GuardsInstructions = false;
  unsigned (*InstructionFollowers)(InstructionMode Mode, const uint8_t *Bytes,
                                   unsigned Size) = nullptr;
  uint64_t GuardFlags = 0;
  uint64_t GuardFlagsEnd = 0;
  /// The size of the instruction at \p Bytes where the architecture
  /// promises that those bytes are no instruction and trap, as a word of
  /// zeros does on PowerPC, where linkers pad code with it; zero for
  /// anything else. A path that reaches such bytes stops there. Null
  /// where the architecture promises nothing of the kind.
  unsigned (*IllegalInstruction)(const uint8_t *Bytes,
                                 size_t Available) = nullptr;
  /// The architecture's toolchains put after a call they know does not
  /// come back only no-ops the walk reads as filler, traps, data the
  /// function reads, or another function: after a call that only a finding
  /// of this route says never returns, anything else is the caller's own
  /// code, which the walk goes on to.
  bool FollowsInferredEnds = false;
  /// Every function of the image an indirect branch may reach starts with
  /// the marker that says so, as the image's property note says: one that
  /// starts without it is reached by no such branch, which the heading
  /// says (`__attribute__((nocf_check))`), as the compiler was told not to
  /// mark it.
  bool MarksBranchTargets = false;
  /// The processor enters the image at its entry and reads nothing the
  /// entry leaves in the result registers: only a call of it in the image
  /// reads its result, as an M-profile processor's reset vector shows.
  bool EntryResultUnread = false;
  /// The tables, by their first address and the one behind them, of the
  /// functions the processor calls itself, as for an interrupt: it reads
  /// nothing they leave in the registers, which it puts back to what they
  /// held.
  std::vector<std::pair<va_t, va_t>> HandlerTables;
  /// A function with a variable argument list is passed the further
  /// arguments as named ones of their kind, each integer and pointer one
  /// in the next integer register, each `double` in the next floating one,
  /// and those past either kind's registers in a word each on the stack,
  /// in order, as System V's x86-64 and AAPCS64 pass them. A call of a
  /// printf-family routine whose format is a constant string of the image
  /// then passes the arguments the format's conversions name, and no more.
  bool FormatArguments = false;
  /// The cell whose low byte a call of such a function sets to how many
  /// floating registers it passes arguments in, as System V's x86-64 sets
  /// AL; UINT32_MAX where the convention has none. A format whose
  /// conversions name another number of floating arguments is not the one
  /// the call passes.
  uint32_t FloatArgumentCount = UINT32_MAX;
  /// A function that reads every floating argument register, and computes with
  /// not the last, keeps them all for a variable argument list, whose floating
  /// arguments are passed there, as System V passes them on x86-64 and 32-bit
  /// PowerPC, and AAPCS64. Where the convention passes them in integer
  /// registers, such a function takes that many floating arguments.
  bool ListsUseFloatRegisters = false;
  /// The code keeps constants among its instructions and reads them by
  /// their address: such a read, of bytes the image never changes, is the
  /// bytes.
  bool ReadsLiteralsAmongCode = false;
  /// Reads the destination of a computed jump, a value of
  /// \p AddressBytes, as one of the forms the architecture's compilers
  /// give a jump through a table.
  bool (*MatchJumpTable)(const ValueGraph &Values, unsigned AddressBytes,
                         Value Destination, JumpTableShape &Shape) = nullptr;
  /// Adds to \p Named every address in [\p Begin, \p End) that one
  /// instruction of \p Code, the bytes at \p At, makes whole, as code does
  /// that names a jump table. Null where the architecture takes several
  /// instructions for an address.
  void (*FindNamedAddresses)(llvm::ArrayRef<uint8_t> Code, va_t At, va_t Begin,
                             va_t End,
                             llvm::SmallVectorImpl<va_t> &Named) = nullptr;
  /// Reads an intrinsic of the architecture's lifter as plain operations,
  /// or null where the architecture has none to read so.
  IntrinsicMeaning (*ReadIntrinsic)(ValueGraph &Values,
                                    const IntrinsicUse &Use) = nullptr;
  /// Moves the names of a register stack's registers in \p Function's
  /// operations from the order its walk lifted them in to the order control
  /// reaches them in, setting \p ReturnsOnStack where the function returns
  /// a value on the stack; false, with \p Why, where control leaves the
  /// stack at different depths. Null where the architecture has no such
  /// stack; then a function that uses its registers is left out.
  bool (*RebaseStack)(ExploredFunction &Function, const FunctionGraph &Graph,
                      const CallFacts *Facts, bool CanTakeInput, bool Listing,
                      bool &ReturnsOnStack, std::string &Why) = nullptr;
  /// Whether an import the C library catalog describes so returns its
  /// value on the register stack.
  bool (*CatalogReturnsOnStack)(const libc::LibCArity &Arity) = nullptr;
  /// The cells of the register stack, from StackCellBegin to StackCellEnd:
  /// a function that reads one where nothing it pushed lies there, what it
  /// was entered with or what a call left unknown, is left out.
  uint32_t StackCellBegin = UINT32_MAX;
  uint32_t StackCellEnd = UINT32_MAX;
  /// Cells whose value where the function starts is taken as a constant, in
  /// a function that names a register of the unfollowed range and leaves
  /// the environment of the bits Environment alone: x87's control word, as
  /// C's environment has it.
  struct EntryConstant {
    uint32_t Cell;
    uint64_t Bits;
    uint8_t Environment;
  };
  llvm::SmallVector<EntryConstant, 1> EntryConstants;
  /// Bytes of cells that the convention fixes where every function starts:
  /// the AVR's r1, the high byte of the pair that also holds r0, is zero.
  struct EntryByte {
    uint32_t Cell;
    uint8_t Within;
    uint8_t Bits;
  };
  llvm::SmallVector<EntryByte, 1> EntryBytes;
  /// False, with \p Why, for a function named \p Name (empty where it has
  /// none) that does not keep the convention the route reads functions
  /// by, as an AVR interrupt handler keeps every register of the code it
  /// interrupts: called with each round's graph.
  bool (*KeepsConvention)(const ExploredFunction &Function,
                          llvm::StringRef Name, const BinaryImage &Image,
                          std::string &Why) = nullptr;
  /// Settles what only the graph shows of a function's instructions, called
  /// with each round's graph before the function is evaluated: lifts again
  /// as one operation the instructions of a block that are one operation on
  /// the machine's register pairs, as the AVR's byte instructions are, or
  /// checks that code for an early MIPS processor keeps to its pipeline.
  /// False, with \p Why, for a function that cannot be read so.
  bool (*SettleGraph)(ExploredFunction &Function, const FunctionGraph &Graph,
                      const BinaryImage &Image, std::string &Why) = nullptr;
  /// Where 32-bit SEH's runtime puts the frame pointer it enters an
  /// __except body with: these bytes above the registration record the
  /// function put in fs:[0]. Zero where the platform has no such runtime.
  int64_t FrameAboveRegistration = 0;
  /// Names the text gives cells in place of their registers' own: x87's
  /// stack registers by the order values are pushed on the empty stack.
  llvm::SmallVector<std::pair<uint32_t, std::string>, 8> CellNames;
  /// Whether a function's value on the register stack is the floating
  /// result its text returns, as FloatResult names its place. Where it is
  /// not, a function that returns a value there is left out; its callers
  /// still read what it leaves.
  bool StackResultsReturned = false;
  /// The floating environments the instruction lifted as \p Ops reads or
  /// sets itself, as bits, one for each the architecture has: the rounding
  /// mode, or the flags floating operations raise. A function with one keeps
  /// that environment's floating operations as the lifter wrote them. Null
  /// where no instruction of the architecture does.
  uint8_t (*TouchesFloatingEnvironment)(llvm::ArrayRef<WalkOp> Ops) = nullptr;
  /// A callee nothing is known of may take the arguments it was passed
  /// off the stack as it returns, as several conventions of one platform
  /// have it; false where the platform's convention has every callee leave
  /// them. What such a callee took off is then found from where the
  /// function's own returns, joins and loops need the stack pointer.
  bool CalleesMayTakeArguments = false;
  /// Where callees may take their arguments: what each import of \p Image
  /// that something says it of takes off the stack as it returns, in
  /// bytes, put in \p Pops at every address of \p Imports that names it,
  /// a slot the loader binds it to or a stub that jumps through one.
  void (*ImportPops)(const BinaryImage &Image,
                     const llvm::DenseMap<va_t, std::string> &Imports,
                     llvm::DenseMap<va_t, int> &Pops) = nullptr;
  /// The argument positions an import named \p Name takes, as declarations
  /// NeverD carries for \p Image say where the C library catalog does not:
  /// how many, one for each parameter, which of the first eight take a
  /// floating value (bit 0 the first), and the bytes each passes. False
  /// where they say nothing.
  struct DeclaredPositions {
    unsigned Count = 0;
    unsigned Floating = 0;
    std::array<uint8_t, 24> Bytes{};
  };
  bool (*DeclaredImportPositions)(const BinaryImage &Image,
                                  llvm::StringRef Name,
                                  DeclaredPositions &Positions) = nullptr;
  /// The registers that carry arguments are not filled in order: a
  /// function of the image takes the ones its own code reads, as
  /// compilers pass the arguments of a function they see every call of.
  bool TakesAnyArgumentRegister = false;
  /// The convention passes arguments on the stack, and a callee may take
  /// them off it as it returns: ReturnPops gives, from the bytes of a
  /// return instruction, how many bytes it takes off beside the address it
  /// returns to. The stack pointer after a call is where the call found
  /// it plus what the callee takes off, which has to be known.
  bool ArgumentsOnStack = false;
  unsigned (*ReturnPops)(const uint8_t *Bytes, unsigned Size) = nullptr;
  /// A call lists what it passes in words on the stack, and a function
  /// names the words it reads there as parameters: the first lies
  /// StackArgumentsFrom bytes above where a call leaves the stack pointer,
  /// past any room the convention keeps there for the registers it passes,
  /// and StackArgumentsAtEntry bytes above where the callee starts with it,
  /// past the address the call returns to where that is on the stack too.
  /// Every convention with ArgumentsOnStack lists them.
  bool ListsStackArguments = false;
  unsigned StackArgumentsFrom = 0;
  unsigned StackArgumentsAtEntry = 0;
  /// How wide each such word is where that is not as wide as an address:
  /// the AVR passes its arguments on the stack two bytes each, as wide as
  /// its register pairs, below addresses of four.
  unsigned StackWordBytes = 0;
  unsigned stackWord() const {
    return StackWordBytes ? StackWordBytes : AddressBytes;
  }
  /// First byte of the low part of a stack word, in memory order.
  unsigned lowStackInset(unsigned Bytes) const {
    const unsigned Word = stackWord();
    return !LittleEndian && Bytes < Word ? Word - Bytes : 0;
  }
  /// A floating argument past the floating argument registers goes where
  /// an integer would, in the next integer register while one is left and
  /// only then on the stack, as RISC-V's convention passes it.
  bool FloatsPastRegistersTakeIntegerRegisters = false;
  /// A floating argument takes an argument position as an integer does,
  /// as N64 and the 64-bit PowerPC conventions number them, though it may
  /// go in a floating register past the positions the integer registers
  /// cover.
  bool FloatsTakeArgumentPositions = false;
  /// Where the words lie in room the caller keeps for them, a function's
  /// shape leaves out the words below its last one that it does not take
  /// (ArgumentShape::StackSkipped).
  bool LeavesOutUntakenStackWords = false;
  /// Lists stack arguments where the target's integer argument layout
  /// places them for the convention.
  void listStackArgumentsByLayout();
  /// Whether the instruction at \p Bytes only takes the address of the
  /// instruction after it, as a call of that instruction does, which
  /// position-independent code makes its own address with: the lifter
  /// writes that address as a plain number, and the walk marks it as the
  /// address it is. Null where the machine has no such instruction.
  bool (*TakesNextAddress)(const uint8_t *Bytes, unsigned Size) = nullptr;
  /// Whether the code at \p Target does nothing but load the address it
  /// was called from into a register and return, as the routines do that
  /// position-independent code calls for its own address: a call of it
  /// is that register written with the address of the next instruction.
  /// \p Register is the register's place in the register file.
  bool (*ReturnsCallAddress)(const BinaryImage &Image, va_t Target,
                             uint64_t &Register) = nullptr;
  /// The code ReturnsCallAddress names adds the address of the call, which
  /// the call leaves in the register at CallAddressLink, to the register
  /// instead: a call of it is that addition.
  bool CallAddressAdds = false;
  uint64_t CallAddressLink = 0;
  /// The convention has each frame start with the address of the frame
  /// of the caller, which a function stores as it makes its own: the
  /// convention's own bookkeeping, as a saved register is.
  bool LinksFrames = false;
  /// The value the image's functions guard their frames with, when it has
  /// one. It is read at ProtectorAddress of the memory address space
  /// ProtectorSpace, or, where ProtectorVariable is set, from the variable
  /// of that name another image defines, whose address the loader puts in
  /// a slot. ProtectorFailure is the routine a function calls when the
  /// copy in its frame was overwritten; null where there is no such guard.
  /// Where ProtectorRegister is set it is read ProtectorAddress past
  /// what that cell holds where the function starts: a register the
  /// convention gives to the thread and no function changes.
  uint8_t ProtectorSpace = 0;
  uint64_t ProtectorAddress = 0;
  uint32_t ProtectorRegister = UINT32_MAX;
  const char *ProtectorVariable = nullptr;
  const char *ProtectorFailure = nullptr;
  /// A routine of the image itself that position-independent code calls
  /// in place of ProtectorFailure, by its name; null where there is none.
  const char *ProtectorFailureOwn = nullptr;
  /// By cell: whether a call leaves it as it was, and whether it holds a
  /// truth value, as a flag does.
  std::vector<uint8_t> CallPreserved;
  std::vector<uint8_t> TruthValued;

  /// The cell holding register-file byte \p Offset and the byte's place in
  /// the cell; false when the register file has no such byte.
  bool locate(uint64_t Offset, uint32_t &Cell, unsigned &Within) const {
    if (Offset >= ByteCells.size())
      return locateInRanges(Offset, Cell, Within);
    const uint32_t Packed = ByteCells[Offset];
    if (Packed == NoByteCell)
      return false;
    Cell = Packed >> 8;
    Within = Packed & 0xff;
    return true;
  }

  unsigned cellBytes(uint32_t Cell) const {
    return Cell < CellWidths.size() ? CellWidths[Cell] : 0;
  }

  /// The cells below 64 a write of \p Size bytes at \p Offset touches, by
  /// bit: a partial write touches its whole cell, and a wide one can extend
  /// over the cells that follow. Whoever is told of the cells knows no other
  /// than those of the ranges, however many the model holds in one. \p First
  /// is the first of them; UINT32_MAX where the model has none there.
  uint64_t cellsWritten(uint64_t Offset, unsigned Size, uint32_t &First) const {
    unsigned Within = 0;
    First = UINT32_MAX;
    if (!locate(Offset, First, Within))
      return 0;
    unsigned Width = cellBytes(First);
    if (holdsVector(First)) {
      Width = VectorFile::PartBytes;
      First += Within / Width;
      Within %= Width;
    }
    if (First >= 64)
      return 0;
    uint64_t Mask = uint64_t(1) << First;
    for (unsigned Byte = Width, C = First + 1; Byte < Within + Size && C < 64;
         Byte += Width, ++C)
      Mask |= uint64_t(1) << C;
    return Mask;
  }

  /// The register-file offset of the first byte of \p Cell.
  uint64_t cellOffset(uint32_t Cell) const {
    return Cell < CellOffsets.size() ? CellOffsets[Cell] : 0;
  }

  /// Fills the roles from Target and Convention once Ranges is set.
  void bindConvention();

  /// The registers the machine has vectors in; Count is zero where the model
  /// always has them in cells.
  VectorFile Vectors;
  /// Has each vector register as \p View says from here on: in one cell, its
  /// first, which locate() and cellBytes() then give for its low bytes, or in
  /// the cells of the ranges. Those keep their numbers. What one function
  /// tells another of its cells is always said of the latter.
  void holdVectors(VectorView View);
  VectorView heldVectors() const { return Held; }
  /// Whether \p Cell is all this function reads of a vector register.
  bool holdsVector(uint32_t Cell) const {
    return Held &&
           Cell - Vectors.FirstCell <
               Vectors.Count * (Vectors.Stride / VectorFile::PartBytes) &&
           CellWidths[Cell] > VectorFile::PartBytes;
  }
  /// Whether \p Cell is of the register file that has the integer result, the
  /// general registers'. Flags and floating and vector registers are of others.
  bool isGeneral(uint32_t Cell) const {
    for (const CellRange &Range : Ranges)
      if ((Range.FirstCell <= Cell) != (Range.FirstCell <= IntegerResult))
        return false;
    return true;
  }

  /// Whether \p V reads the guard the image's functions keep in their
  /// frames, as the fields above say where it is kept. \p ImportAt gives
  /// the name of the variable another image defines whose address the
  /// loader puts in the slot at an address, or null.
  bool readsProtectorGuard(
      const ValueGraph &Values, Value V,
      llvm::function_ref<const std::string *(va_t)> ImportAt) const;
  /// Whether \p V is what the check of a kept guard computes: the
  /// difference, or the exclusive or, of a word of the frame and the
  /// guard, which is zero where the guard is intact.
  bool isProtectorCheck(
      const ValueGraph &Values, Value V,
      llvm::function_ref<const std::string *(va_t)> ImportAt) const;

private:
  /// locate() among the ranges, for a byte past the table.
  bool locateInRanges(uint64_t Offset, uint32_t &Cell, unsigned &Within) const;

  /// By byte of the register file up to kMaxRegisterTableBytes, its cell
  /// above its place in the cell's eight low bits, or NoByteCell; by cell,
  /// its width and its first byte. bindConvention() fills them from Ranges.
  static constexpr uint32_t NoByteCell = UINT32_MAX;
  std::vector<uint32_t> ByteCells;
  std::vector<uint8_t> CellWidths;
  std::vector<uint32_t> CellOffsets;
  VectorView Held = 0;
};

/// The address a computed transfer goes to, as the text names it:
/// \p Destination without the mask that clears the low bits the machine
/// clears of itself, where it has just that mask.
inline Value jumpTarget(const ValueGraph &Values,
                        const RegisterModel &Registers, Value Destination) {
  if (Destination == NoValue || Registers.JumpClears == 0 ||
      !Values.isOperation(Destination, NdOp::INT_AND))
    return Destination;
  const ValueNode &Masked = Values.node(Destination);
  const uint64_t Kept =
      ~Registers.JumpClears &
      (Registers.AddressBytes >= 8
           ? ~uint64_t(0)
           : (uint64_t(1) << (Registers.AddressBytes * 8)) - 1);
  return Values.asConstant(Masked.B) == std::optional<uint64_t>(Kept)
             ? Masked.A
             : Destination;
}

/// The cells of each architecture's register file.
RegisterModel x86RegisterModel(const BinaryImage &Image);
/// RegisterModel::ImportPops of 32-bit Windows.
void x86WindowsImportPops(const BinaryImage &Image,
                          const llvm::DenseMap<va_t, std::string> &Imports,
                          llvm::DenseMap<va_t, int> &Pops);
/// Whether \p Image is a Windows program its subsystem gives the user-mode
/// declarations, not a driver's.
bool windowsUserImage(const BinaryImage &Image);
/// Whether the Go runtime's function table describes \p Image: the module
/// the loader read from it, or, where a restricted read left that out, the
/// table itself.
bool goRuntimeImage(const BinaryImage &Image);
/// RegisterModel::DeclaredImportPositions of 64-bit Windows programs.
bool x64WindowsUserImportPositions(const BinaryImage &Image,
                                   llvm::StringRef Name,
                                   RegisterModel::DeclaredPositions &Positions);
RegisterModel aarch64RegisterModel(const BinaryImage &Image);
RegisterModel armRegisterModel(const BinaryImage &Image);
RegisterModel m68kRegisterModel(const BinaryImage &Image);
RegisterModel spuRegisterModel(const BinaryImage &Image);
/// Keep an indirect target live when a guarded SPU instruction
/// overwrites its source with the link before taking either path.
void holdSPUGuardedTarget(llvm::MutableArrayRef<LowOp> Ops);
RegisterModel mipsRegisterModel(const BinaryImage &Image);
RegisterModel powerPCRegisterModel(const BinaryImage &Image);
unsigned armInstructionFollowers(InstructionMode Mode, const uint8_t *Bytes,
                                 unsigned Size);
RegisterModel riscvRegisterModel(const BinaryImage &Image);
RegisterModel sparcRegisterModel(const BinaryImage &Image);
RegisterModel xtensaRegisterModel(const BinaryImage &Image);
RegisterModel avrRegisterModel(const BinaryImage &Image);
void findX64NamedAddresses(llvm::ArrayRef<uint8_t> Code, va_t At, va_t Begin,
                           va_t End, llvm::SmallVectorImpl<va_t> &Named);
bool matchX86JumpTable(const ValueGraph &Values, unsigned AddressBytes,
                       Value Destination, JumpTableShape &Shape);
bool matchAArch64JumpTable(const ValueGraph &Values, unsigned AddressBytes,
                           Value Destination, JumpTableShape &Shape);
bool matchARMJumpTable(const ValueGraph &Values, unsigned AddressBytes,
                       Value Destination, JumpTableShape &Shape);
bool matchMIPSJumpTable(const ValueGraph &Values, unsigned AddressBytes,
                        Value Destination, JumpTableShape &Shape);
bool matchPowerPCJumpTable(const ValueGraph &Values, unsigned AddressBytes,
                           Value Destination, JumpTableShape &Shape);
bool matchRISCVJumpTable(const ValueGraph &Values, unsigned AddressBytes,
                         Value Destination, JumpTableShape &Shape);
IntrinsicMeaning readAArch64Intrinsic(ValueGraph &Values,
                                      const IntrinsicUse &Use);
/// MIPS's reader for code of the legacy NaN encoding, and for that of the
/// 2008 one, whose conversions to an integer saturate as LowIR's do.
/// Where the MIPS model keeps COP1's eight condition codes, one byte each,
/// past the vector registers and before the R5900's high halves: a
/// comparison writes one, and the branches read them through FCCR.
inline constexpr uint64_t MIPSConditionCodes = 0x400;
inline constexpr unsigned MIPSConditionCodeCount = 8;
IntrinsicMeaning readMIPSIntrinsic(ValueGraph &Values, const IntrinsicUse &Use);
IntrinsicMeaning readMIPSIntrinsicNaN2008(ValueGraph &Values,
                                          const IntrinsicUse &Use);
uint8_t touchesMIPSFloatingEnvironment(llvm::ArrayRef<WalkOp> Ops);
/// RISC-V's floating instructions, with integer registers of four bytes and
/// of eight.
IntrinsicMeaning readRISCV32Intrinsic(ValueGraph &Values,
                                      const IntrinsicUse &Use);
IntrinsicMeaning readRISCV64Intrinsic(ValueGraph &Values,
                                      const IntrinsicUse &Use);
uint8_t touchesRISCVFloatingEnvironment(llvm::ArrayRef<WalkOp> Ops);
IntrinsicMeaning readX86Intrinsic(ValueGraph &Values, const IntrinsicUse &Use);
/// What Intel calls packed operation \p Name of readX86Intrinsic's on
/// registers of \p Bytes.
std::string nameOfX86Operation(uint8_t Name, unsigned Bytes);
/// What it calls a register of one element all over (NameRepeated).
std::string nameOfX86Repeated(unsigned ElementBytes, bool Floating,
                              unsigned Bytes);
/// The masked accesses to memory (RegisterModel::ReadsMasked) and their names.
MaskedMemory readsX86Masked(uint64_t Which);
std::string nameOfX86Masked(MaskedMemory Access, unsigned Bytes, bool ByBits);
/// The environments of x86FloatingEnvironmentUse (X86SSEEnvironment,
/// X87Environment) the function's instructions \p Ops read or set.
uint8_t touchesX86FloatingEnvironment(llvm::ArrayRef<WalkOp> Ops);
bool rebaseX87Stack(ExploredFunction &Function, const FunctionGraph &Graph,
                    const CallFacts *Facts, bool CanTakeInput, bool Listing,
                    bool &ReturnsOnStack, std::string &Why);
/// Bind physical MMX accesses to the image's owned x87 context.
bool bindMMXContext(const BinaryImage &Image, va_t Address,
                    std::vector<LowOp> &Ops);
/// Preserve unplaced x87 instructions in a partial listing.
bool listUnplacedX87(ExploredFunction &Function, const BinaryImage &Image,
                     const RegisterModel &Registers, const CallFacts &Facts);
/// The name of x87's register \p Slot once rebaseX87Stack has named the
/// registers: st0 for the first value pushed on the empty stack, st1 for
/// the next, and on.
std::string x87StackName(unsigned Slot);

/// The register model of \p Image, for an architecture and format
/// fastDecompileRefusal() accepts.
RegisterModel registerModel(const BinaryImage &Image);

} // namespace fast
} // namespace neverd

#endif // NEVERD_LIB_FAST_FASTREGISTERS_H

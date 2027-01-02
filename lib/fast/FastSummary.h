//===- FastSummary.h - What callees take ----------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What the fast route knows about the functions a call may reach: how many
/// of the convention's integer and floating argument cells each reads, and
/// which never return. The image's own functions are summarized from their
/// bodies before any text is written; an imported routine has what the C
/// library catalog declares.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTSUMMARY_H
#define NEVERD_LIB_FAST_FASTSUMMARY_H

#include "FastKeys.h"
#include "FastLibraryRecords.h"

#include "neverd/Common.h"
#include "neverd/fast/FastPrototype.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLFunctionalExtras.h"

#include <array>
#include <cstdint>

namespace neverd::fast {

/// The arguments a call or a jump to another function passes, as counts of
/// the convention's integer and floating argument cells, in order.
struct ArgumentShape {
  unsigned Integers = 0;
  unsigned Floats = 0;
  /// It is also passed the address its result goes to, in the register
  /// the convention keeps for that.
  bool ResultAddress = false;
  /// The integer cells among the counted ones that are not passed: the
  /// padding a convention leaves before an argument of two registers. Bit
  /// N is the cell at position N.
  uint8_t Skipped = 0;
  /// Where the convention passes arguments on the stack: the words of them
  /// it is passed there, each as wide as an address, the first right above
  /// the address the call returns to.
  uint8_t Stack = 0;
  /// The floating cells among the counted ones that are not passed, where
  /// each argument position has one register, an integer or a floating
  /// one (RegisterModel::SharesArgumentPositions): the floating cell of a
  /// position an integer argument takes. Bit N is the cell at position N.
  uint8_t FloatSkipped = 0;
  /// The first cells of pairs of integer registers that carry one
  /// 64-bit argument of a declared import. Both words remain live.
  uint8_t IntegerPairs = 0;
  /// Where a word on the stack passes a narrower argument, as a Win64 word
  /// of eight bytes does a 32-bit one: two bits a word, the first word's in
  /// bits 0 and 1, the bytes it passes being the address width shifted right
  /// by them. Zero for whole words.
  uint64_t StackWidths = 0;
  /// The words among the Stack ones it does not take, as the padding a
  /// convention leaves before an argument of two words: bit K is word K. A
  /// call passes none of them and its heading names none.
  uint32_t StackSkipped = 0;
  /// Declared widths at the integer argument positions. Zero leaves the
  /// whole register visible to the call.
  std::array<uint8_t, 8> RegisterBytes{};
  /// Where each kind of argument has registers of its own and the order the
  /// two come in is stated: bit K is set where the K-th register argument is
  /// a floating one. Zero lists the integer ones first.
  uint16_t FloatingAt = 0;
};

/// Whether \p Shape does not take its stack word \p K.
inline bool stackWordSkipped(const ArgumentShape &Shape, unsigned K) {
  return K < 32 && ((Shape.StackSkipped >> K) & 1);
}

/// The first \p Count stack words, as StackSkipped numbers them.
inline uint32_t lowWords(unsigned Count) {
  return Count >= 32 ? ~uint32_t(0) : (uint32_t(1) << Count) - 1;
}

/// The stack words \p Shape takes.
inline uint32_t stackWordsTaken(const ArgumentShape &Shape) {
  return lowWords(Shape.Stack) & ~Shape.StackSkipped;
}

/// The bytes stack word \p K of \p Shape passes, in words of \p Word bytes.
inline unsigned stackArgumentBytes(const ArgumentShape &Shape, unsigned K,
                                   unsigned Word) {
  return K < 32 ? Word >> ((Shape.StackWidths >> (2 * K)) & 3) : Word;
}

/// Sets what stack word \p K of \p Shape passes to \p Bytes of a word of
/// \p Word bytes; a width that is no power of two below the word leaves it
/// whole.
inline void setStackArgumentBytes(ArgumentShape &Shape, unsigned K,
                                  unsigned Bytes, unsigned Word) {
  if (K >= 32)
    return;
  unsigned Code = 0;
  while (Code < 3 && (Word >> Code) > Bytes)
    ++Code;
  if ((Word >> Code) != Bytes)
    Code = 0;
  Shape.StackWidths &= ~(uint64_t(3) << (2 * K));
  Shape.StackWidths |= uint64_t(Code) << (2 * K);
}

/// What lies where an integer argument register points, as far as a function,
/// and those it passes the register on to, read and write there: numbers of
/// one width, each at what the register points to or a number of whole
/// elements of that width on (elementAddress()), or something else.
struct ElementFact {
  enum Kind : uint8_t {
    /// Nothing but bytes is read or written there. Beside says that a function
    /// passes on the address of what lies further on.
    None,
    Integer2,
    Integer4,
    Integer8,
    /// One of them is a floating number.
    Float4,
    Float8,
    /// They are not all of one width, or lie elsewhere.
    Unlike,
  };
  uint8_t Of : 3;
  /// Some are counted to, as in an array.
  uint8_t Array : 1;
  /// Some lie a number of elements on that the code names, as in an array too
  /// but as a field of a record does as well.
  uint8_t Beside : 1;
  /// Of words as wide as an address: bytes are reached through one, or a
  /// routine takes it as a string; something else is; and one is a pointer.
  uint8_t Strings : 1;
  uint8_t Others : 1;
  uint8_t Pointers : 1;
  constexpr ElementFact(Kind Of = None)
      : Of(Of), Array(0), Beside(0), Strings(0), Others(0), Pointers(0) {}
  /// How wide each is, or zero where that is not one width.
  constexpr unsigned bytes() const {
    constexpr uint8_t Bytes[] = {0, 2, 4, 8, 4, 8, 0, 0};
    return Bytes[Of];
  }
  constexpr bool isFloating() const { return Of == Float4 || Of == Float8; }
  /// Adds what another function finds where the same register points, in code
  /// whose addresses are \p AddressBytes wide.
  void add(const ElementFact &Other, unsigned AddressBytes);
  bool operator==(const ElementFact &Other) const = default;
};

/// What a function does with the integer argument register at one
/// position, as far as a caller that passes a value there can tell: its own
/// body read together with what the functions it passes the register on to
/// do with it. A caller's own parameter that it only passes on is read as
/// the callee reads it.
struct ParameterFact {
  /// How memory is reached through the register: a bit for each way seen.
  enum : uint8_t {
    /// A byte is read or written at an address counted from it and from
    /// nothing else.
    ReadsByte = 1,
    /// Memory is reached through it in a way a plain pointer to bytes is
    /// not used: more than a byte wide, or at an address that adds another
    /// argument to it.
    ReadsOther = 2,
    /// An imported routine of the C library takes it as a string, by its
    /// declaration or by the format of the call.
    IsString = 4,
    /// Memory is reached at it itself or as many bytes from it as some number
    /// says.
    IsBase = 8,
    /// It indexes a recovered jump table or is added to an image
    /// address to index what lies there.
    IsIndex = 16,
    /// A declaration takes it as a pointer to anything, as `free` and
    /// `memcpy` do.
    IsPointer = 32,
  };
  /// The low bytes of the register that are read, where no more are: 1 for
  /// one, 2 for two and 3 for four; zero for the whole register, and where
  /// nothing is known.
  uint8_t Low : 2;
  uint8_t Uses : 6;
  /// What lies where it points.
  ElementFact At;
  /// The record of a library's headers it points to.
  RecordName Record = RecordName::None;
  constexpr ParameterFact() : Low(0), Uses(0) {}
  constexpr ParameterFact(unsigned Bytes, unsigned Uses, ElementFact At = {},
                          RecordName Record = RecordName::None)
      : Low(static_cast<uint8_t>(Bytes == 4   ? 3
                                 : Bytes <= 2 ? Bytes
                                              : 0)),
        Uses(static_cast<uint8_t>(Uses)), At(At), Record(Record) {}
  /// 1, 2 or 4, or zero for the whole register.
  constexpr unsigned bytes() const { return Low == 3 ? 4 : Low; }
  bool operator==(const ParameterFact &Other) const = default;
};

/// The integer argument positions a function's ParameterFacts cover.
inline constexpr unsigned kParameterFacts = 8;
using ParameterFacts = std::array<ParameterFact, kParameterFacts>;

/// A whole integer argument register a function passes on, at a call or a
/// jump to a destination whose facts are still to come, as it was passed
/// it: the destination, whether it is a slot, the position the function was
/// passed the register at and the position it passes it on at. Where some
/// path gave the register another value before, what is passed on may be
/// that value and Certain is not set: the destination still reads no more
/// bytes of the argument than it reads of what it is passed, but how it
/// reaches memory through it says nothing of the argument. Nor is it set for
/// an argument the function itself says points to bytes, which no destination
/// outranks.
struct ParameterPass {
  va_t Target;
  bool ThroughSlot;
  uint8_t From;
  uint8_t To;
  bool Certain = true;
};

/// What the declaration of a routine of the C library says of the result it
/// returns in the integer result register: a string, a pointer to anything, or
/// a value that is no pointer.
enum class DeclaredResult : uint8_t { Unknown, Number, String, Pointer };

/// What the callers of a function show together of what it takes in the integer
/// argument registers (settleGiven): a bit for each position.
struct GivenFacts {
  /// They give it strings of the image, and none another number but zero.
  uint8_t Strings = 0;
  /// It is a number of one byte, or of two, widened with zeros.
  uint8_t Bytes = 0;
  uint8_t Halves = 0;

  explicit operator bool() const { return Strings | Bytes | Halves; }
};

struct CalleeFacts {
  /// The arguments it takes, when ArgumentsKnown: a stub of an import
  /// nothing is known of has facts without them.
  ArgumentShape Arguments;
  /// What it does with each integer argument register it takes.
  ParameterFacts Parameters{};
  /// The record of the headers of the library it is a routine of that it
  /// returns a pointer to.
  RecordName ReturnsRecord = RecordName::None;
  bool ArgumentsKnown = true;
  /// Whether these facts were still to come (CallFacts::Later) when its
  /// callers were first read.
  bool CameLater = false;
  /// Whether Arguments.ResultAddress was read from the callee's own body.
  /// Where it was not, a caller that sets the register for the call and
  /// reads it nowhere else passes it.
  bool ResultAddressKnown = false;
  /// Further arguments may follow the ones counted.
  bool Variadic = false;
  DeclaredResult Returns = DeclaredResult::Unknown;
  /// A routine of the printf family: 1 + the integer argument position of
  /// its format, the last of the counted ones, whose conversions name the
  /// further arguments; zero for any other.
  uint8_t Format = 0;
  /// A message catalog's lookup (libintlFormatArguments()): the integer
  /// argument positions, from bit 0, of the messages whose conversions its
  /// result has; zero for any other.
  uint8_t Messages = 0;
  /// A routine of the C library that writes no memory its caller can read
  /// (libc::writesNoMemory()): a call of it may be written where a read of
  /// memory is, among the arguments of the call its result is passed to.
  bool WritesNoMemory = false;
  /// Arguments is what a prototype declares, which outranks what the body
  /// reads: a context capture stores every register, and none of them as
  /// an argument.
  bool Declared = false;
  /// What is stated of the function (FastPrototype.h), where its code bears
  /// that out: Arguments is then what it states.
  const StatedFunction *Stated = nullptr;
  /// The bytes a prototype says it takes in the integer argument register at
  /// \p Position, of \p Width bytes, or zero where none says.
  unsigned declaredBytes(unsigned Position, unsigned Width) const {
    if (!Declared || Position >= Arguments.RegisterBytes.size())
      return 0;
    if (const unsigned Bytes = Arguments.RegisterBytes[Position])
      return Bytes;
    // What is stated names every argument that leaves some unspecified.
    return Stated ? Width : 0;
  }
  /// Where the convention passes arguments on the stack: Arguments.Stack
  /// counts its arguments, as a catalog does, and one of them may take
  /// more than a word, so a call passes at least that many words.
  bool Counted = false;
  /// Whether Writes is known, and then the register cells below 64 the
  /// callee, or anything it calls, may write. A caller's value in any other
  /// cell is still there when the call returns, whatever the convention
  /// lets a callee change: compilers that see both rely on it.
  bool WritesKnown = false;
  uint64_t Writes = 0;
};

/// Interprocedural inputs consulted by a serial, on-demand reading. Include
/// negative lookups: the whole image may supply facts absent from the slice.
struct FunctionDependencies {
  llvm::DenseSet<va_t> Functions;
  llvm::DenseSet<va_t> Slots;
};

/// Positions a caller can leave unset. Only the first mask proves
/// that the receiving body does not need the argument.
struct KernelArgumentGaps {
  uint8_t Unused = 0;
  uint8_t Unspecified = 0;

  uint8_t mask() const { return Unused | Unspecified; }
};

/// Built between the two passes over the functions; read by every worker.
struct CallFacts {
  /// What the headers of the libraries the image joins say.
  LibraryRecords Records;
  /// By function entry, and by the address of a slot an import is bound to.
  llvm::DenseMap<va_t, CalleeFacts> Functions;
  /// Slot declarations owned by the image index outlive every reader.
  /// A reading that refines a thunk must first take its own copy.
  const llvm::DenseMap<va_t, CalleeFacts> *DeclaredSlots = nullptr;

  CalleeFacts &editSlot(va_t Address) {
    auto [At, New] = Slots.try_emplace(Address);
    if (New && DeclaredSlots)
      if (const auto *Known = lookup(*DeclaredSlots, Address))
        At->second = *Known;
    return At->second;
  }

  /// A single view can consult the image's declarations on demand. Its
  /// own facts still take precedence over those declarations.
  llvm::function_ref<const CalleeFacts *(va_t)> Stated;
  /// A whole native kernel listing with an unmodified argument inventory
  /// can check inputs against all direct callers.
  bool CheckKernelCalls = false;
  /// By caller and direct destination. A write at a particular site
  /// takes precedence over either mask.
  llvm::DenseMap<std::pair<va_t, va_t>, KernelArgumentGaps> KernelGaps;
  /// The entries, import stubs and import slots of the routines that read
  /// or set the floating environment (isFloatingEnvironmentRoutine). A
  /// function that calls one keeps its floating operations as they are.
  llvm::DenseSet<va_t> FloatingEnvironment;
  /// Entries whose callers use the scalar SPU argument convention.
  /// A body shown on its own can use extra words, a call cannot.
  llvm::DenseSet<va_t> ScalarSPUCallees;
  /// The image's checks of a stack protector's cookie, by entry, ascending.
  /// One that returns leaves every register but its argument's and the flags
  /// as its caller had them, which its own reading comes to say as well: a
  /// caller is read before that is known, and the result it returns stands
  /// in its register across the check.
  llvm::ArrayRef<va_t> CookieChecks;
  /// Where the convention passes arguments on the stack: by function
  /// entry, the bytes a function takes off the stack as it returns, beside
  /// the address it returns to, for the functions that take any; UnknownPops
  /// for one of which that is not known. A function that is not here
  /// takes nothing off.
  static constexpr int UnknownPops = -1;
  llvm::DenseMap<va_t, int> Pops;
  /// A moving or self-contradictory return cannot be described as
  /// argument cleanup even in a partial listing of the caller.
  llvm::DenseSet<va_t> UnbalancedStack;
  /// The same of the imports, by the address of the slot each is bound
  /// to, for those of which it is known. What one that is not here takes
  /// off is not known where the platform's callees may take arguments off,
  /// and is nothing elsewhere.
  llvm::DenseMap<va_t, int> SlotPops;
  /// Where a register stack carries floating results, as x87's does: the
  /// functions and stubs, by address, and the slots imports are bound to,
  /// whose calls leave a value pushed on it.
  llvm::DenseSet<va_t> StackResults;
  llvm::DenseSet<va_t> SlotStackResults;
  /// Where a function may return a value of two registers: the functions
  /// and stubs, by address, and the slots imports are bound to, whose
  /// calls return one.
  llvm::DenseSet<va_t> PairResults;
  llvm::DenseSet<va_t> SlotPairResults;
  /// The functions, by entry, that return nothing: no caller reads what
  /// they leave in the result cells.
  llvm::DenseSet<va_t> VoidResults;
  /// By function entry: the largest number a function returns in its
  /// integer result cell, for the functions that return there only
  /// constants and what such functions return.
  llvm::DenseMap<va_t, uint64_t> ResultBounds;
  /// By function entry: what the function's callers show of its parameters
  /// where its own code does not.
  llvm::DenseMap<va_t, GivenFacts> Given;
  /// During the first pass: the functions whose facts are still to come,
  /// by entry. What a call passes one of them is settled once its
  /// parameters are known, not guessed from the call.
  llvm::function_ref<bool(va_t)> Later;
  /// While a function is read a second time in the first pass: the register
  /// cells below 64 one whose facts are still to come may write.
  llvm::function_ref<uint64_t(va_t)> LaterWrites;

  FunctionDependencies *Dependencies = nullptr;
  /// Direct callees whose entry consumes the top floating stack value.
  llvm::DenseSet<va_t> StackInputs;
  /// Direct callees that set x1 in every exit block. Used by the
  /// kernel argument recheck before transitive writes are known.
  llvm::DenseSet<va_t> KernelSecondWrites;

  /// The selected convention and the evidence in this image allow the
  /// two result cells to be represented as one value. Other conventions
  /// may still use PairResults to keep inputs used solely by the second.
  bool JoinPairs = false;

  /// A direct caller of a full-width kernel result dereferenced the
  /// return register itself or a fixed field of that object.
  llvm::DenseSet<va_t> KernelPointerResults;

  /// Untyped arm64 Linux functions with a four-byte status. Call sites
  /// still see what was written to w0, without implicit sign extension.
  llvm::DenseSet<va_t> SignedKernelResults;

  bool joinsResult(va_t Target, bool ThroughSlot = false) const {
    return JoinPairs &&
           (ThroughSlot ? SlotPairResults : PairResults).contains(Target);
  }

  const CalleeFacts *find(va_t Target, bool ThroughSlot) const {
    if (!isAddressKey(Target))
      return nullptr;
    if (Dependencies)
      (ThroughSlot ? Dependencies->Slots : Dependencies->Functions)
          .insert(Target);
    if (!ThroughSlot)
      return ofFunction(Target);
    const CalleeFacts *Known = lookup(Slots, Target);
    return Known || !DeclaredSlots ? Known : lookup(*DeclaredSlots, Target);
  }

  /// The facts of the function at \p Entry where what is stated of it is
  /// among them, or null.
  const CalleeFacts *stated(va_t Entry) const {
    const CalleeFacts *Known =
        isAddressKey(Entry) ? ofFunction(Entry) : nullptr;
    return Known && Known->Stated ? Known : nullptr;
  }

private:
  llvm::DenseMap<va_t, CalleeFacts> Slots;

  static const CalleeFacts *lookup(const llvm::DenseMap<va_t, CalleeFacts> &Map,
                                   va_t Target) {
    const auto Known = Map.find(Target);
    return Known == Map.end() ? nullptr : &Known->second;
  }
  const CalleeFacts *ofFunction(va_t Entry) const {
    const CalleeFacts *Known = lookup(Functions, Entry);
    return Known || !Stated ? Known : Stated(Entry);
  }
};

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_FASTSUMMARY_H

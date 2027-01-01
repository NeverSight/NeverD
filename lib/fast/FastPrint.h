//===- FastPrint.h - Text of the fast route -------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Writes one evaluated function as pseudocode. A register that carries a
/// value between blocks is a variable named after it, assigned where a block
/// ends; inside a block values are expressions, and one that is used more
/// than once, or after memory may have changed under a read it contains,
/// gets a name where it is computed. The expressions are C: the printer
/// knows the type C gives each text it writes and inserts a cast where C
/// would otherwise compute something else than the value.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTPRINT_H
#define NEVERD_LIB_FAST_FASTPRINT_H

#include "FastEvaluate.h"
#include "FastFlow.h"
#include "FastGraph.h"
#include "FastImageNames.h"
#include "FastLoopTests.h"
#include "FastParameters.h"
#include "FastRegisters.h"
#include "FastStructure.h"
#include "FastValue.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"

#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace neverd {

struct BinaryImage;

namespace fast {

class FunctionPrinter {
public:
  FunctionPrinter(const BinaryImage &Image, const RegisterModel &Registers,
                  const ValueGraph &Values, const ImageNames &Names,
                  const llvm::DenseSet<va_t> &NeverReturns);

  /// Appends the text of the function to \p Out. Where the function saves
  /// a register again on a way a restore of it leads to, the liveness of
  /// \p Flow is revised as the saves the text leaves out read nothing.
  void print(const ExploredFunction &Function, const FunctionGraph &Graph,
             const FunctionBody &Body, FunctionFlow &Flow,
             const FunctionStructure &Structure, llvm::StringRef Name,
             std::string &Out, const llvm::DenseSet<va_t> *Empty = nullptr);

  /// Where print() is to record the lines it writes statements on: for
  /// each statement, by its first line, the byte where that line starts in
  /// the text print() appends to and the address of the instruction the
  /// statement was made from, in the order of the text. Null to record
  /// nothing, which costs nothing.
  void setLineMarks(std::vector<std::pair<size_t, va_t>> *Marks) {
    LineMarks = Marks;
  }
  /// The loops of the function printed next whose last test is known of
  /// every way into the loop, each with the test over what its head is
  /// entered with (findLoopTests): the line that opens such a loop carries
  /// the test where the text of the loop would end with it.
  void setLoopTests(llvm::ArrayRef<LoopTest> Tests) { LoopTests = Tests; }
  /// By integer argument position: the low bytes the text last printed
  /// reads of the register, 1, 2 or 4, or zero where it reads all of it;
  /// NoBytesRead where the register carries a floating value, of which the
  /// text says no integer width.
  static constexpr uint8_t NoBytesRead = 0xff;
  llvm::ArrayRef<uint8_t> parameterBytesRead() const { return BytesRead; }
  /// The destinations, each with whether it is a slot, that the text last
  /// printed passes one of those registers on to whole and reads at its
  /// low bytes there by what the facts say.
  llvm::ArrayRef<std::pair<va_t, bool>> narrowedDestinations() const {
    return NarrowedFrom;
  }

  /// Direct calls whose result register the last text read despite a
  /// provisional finding that the callee returns nothing.
  llvm::ArrayRef<va_t> voidResultReads() const { return VoidResultReads; }
  /// Which direct calls supplied a value in the listing, and whether the
  /// listing itself had any result to declare.
  llvm::ArrayRef<va_t> valueResultReads() const { return ValueResultReads; }
  bool printedVoid() const { return PrintedVoid; }

  static void typeName(std::string &To, unsigned Size, bool Signed);

private:
  /// Records that the line written next starts a statement made from the
  /// instruction at \p Address, where lines are recorded.
  void mark(va_t Address) {
    if (LineMarks && !Dry)
      LineMarks->emplace_back(Out->size(), Address);
  }
  std::vector<std::pair<size_t, va_t>> *LineMarks = nullptr;
  /// Operator precedence of the text a value prints as; higher binds
  /// tighter.
  enum : unsigned {
    PrecLowest = 0,
    PrecTernary = 1,
    PrecOr = 2,
    PrecAnd = 3,
    PrecBitOr = 4,
    PrecBitXor = 5,
    PrecBitAnd = 6,
    PrecEquality = 7,
    PrecRelational = 8,
    PrecShift = 9,
    PrecAdditive = 10,
    PrecMultiplicative = 11,
    PrecUnary = 12,
    PrecPrimary = 13,
  };

  /// How the number C reads a value's text as relates to the value.
  enum class Extension : uint8_t {
    /// It is the value read as an unsigned number.
    Zero,
    /// It is the value read as a signed number.
    Sign,
    /// The text's type is wider than the value and only its low bytes are
    /// the value's.
    Dirty,
  };
  /// What C makes of the text printed for a value. The text is written as
  /// C: where C would compute something else than the value, a cast says
  /// so, and these are what decides where.
  struct Shown {
    /// Bytes of the text's type once C has widened it to int: 4, 8 or 16.
    uint8_t Bytes = 8;
    /// The type is signed.
    bool Signed = false;
    Extension Ext = Extension::Zero;
    /// The text is an integer literal.
    bool Literal = false;
    /// Precedence of the text's outermost operator.
    uint8_t Prec = PrecPrimary;
  };
  /// What a use takes of a value's text.
  enum class Need : uint8_t {
    /// Its low bytes: the use cuts the text to the value's width.
    Bytes,
    /// The value, read either way.
    Number,
    /// The value as an unsigned number.
    Zero,
    /// A type at least as wide as the value.
    Wide,
    /// The value as a signed number.
    Signed,
    /// The value as a signed number of its own width.
    SignedWide,
    /// A flag helper takes the arithmetic width from its first argument.
    FlagWidth,
  };

  /// How one way out of a block is written.
  enum class Arm : uint8_t {
    /// No such way.
    None,
    /// Control arrives there by running off the end of what is written.
    Falls,
    Continue,
    Break,
    /// The destination is written right here.
    Inline,
    /// The destination only returns: it is written again here.
    Copy,
    Goto,
    /// The jump goes to another function.
    Leaves,
  };
  /// Writes the function's blocks as nested statements. With Dry set it
  /// writes nothing and only learns which blocks a goto names.
  void walk();
  /// One unsigned selector and a complete set of constant answers.
  bool writeReturnSwitch();
  /// Once the dry walk has left internal labels, try a complete control
  /// plan over the same blocks. Failure has not written or named anything.
  bool writeRegions();
  /// Each writes a part and says whether control can run off its end into
  /// \p Next: a block and all it dominates; a block and the blocks written
  /// after it; a block and the blocks that alone follow it.
  bool tree(uint32_t X, uint32_t Next);
  bool sequence(uint32_t X, uint32_t Next);
  bool own(uint32_t X, uint32_t Next);
  /// Marks a block nothing reaches, and the blocks only it leads to, as
  /// dealt with.
  void unreached(uint32_t Block);
  uint32_t firstWritten(llvm::ArrayRef<uint32_t> Blocks, size_t From,
                        uint32_t Next) const;
  bool branch(uint32_t X, const Statement &End, uint32_t Next);
  /// One test of a condition several blocks make together.
  struct JoinedTest {
    uint32_t Block;
    Value V;
    /// The condition takes the test as holding where V does not.
    bool Negated;
    /// Joined to the tests before it by `&&`; otherwise by `||`.
    bool And;
  };
  /// The choice that ends the block being written: its own test, then the
  /// tests of the blocks joined to it, and where the whole condition leads
  /// when it holds and when it does not, each with the block that way
  /// leaves from.
  struct Choice {
    llvm::SmallVector<JoinedTest, 4> Tests;
    uint32_t Taken = NoBlock;
    uint32_t TakenFrom = NoBlock;
    uint32_t Else = NoBlock;
    uint32_t ElseFrom = NoBlock;
  };
  Choice Chosen;
  /// Sets Chosen for the branch \p End that ends \p X. A block that
  /// nothing else leads to, that only tests, and that sends one way to
  /// where the condition so far already goes extends the condition: with
  /// `||` when it is reached where the condition fails, with `&&` where it
  /// holds. The source wrote such tests as one condition.
  void choose(uint32_t X, const Statement &End);
  /// The branch that is all \p Block does, where only \p From leads to it
  /// and it leaves nothing for later blocks to read; null otherwise.
  const Statement *onlyTests(uint32_t Block, uint32_t From) const;
  /// A choice both ways of which only give one register a value and go on
  /// to the same block: that register, the value it gets where the
  /// condition holds and where it does not, and the two blocks. The source
  /// wrote it as one conditional expression.
  struct Selection {
    uint32_t Cell = UINT32_MAX;
    Value Holds = NoValue;
    Value Fails = NoValue;
    uint32_t HoldsIn = NoBlock;
    uint32_t FailsIn = NoBlock;
  };
  Selection Selected;
  /// The block the tests of the condition being written all lead to where
  /// it fails, or all where it holds, and nothing else leads to: that arm
  /// of its `if`, though several edges enter it. NoBlock for none.
  uint32_t JoinArm = NoBlock;
  /// The block Chosen was just set for, by sharedArm: its own text takes
  /// the choice as it is.
  uint32_t ChosenFor = NoBlock;
  /// The block \p X's condition, with the tests joined to it, leads to by
  /// more than one of its tests and that nothing else leads to.
  uint32_t sharedArm(uint32_t X);
  /// Sets Selected for the choice Chosen holds, where it is one of two
  /// values and both ways go on to \p Next.
  void select(uint32_t Next);
  /// Whether \p Block, which only \p From leads to, writes nothing but
  /// one integer register a later block reads, \p Cell with \p V, and
  /// goes on to \p Onward.
  bool onlyAssigns(uint32_t Block, uint32_t From, uint32_t &Cell, Value &V,
                   uint32_t &Onward) const;
  /// The branch \p Block ends with where its text is that test alone, or
  /// the call the test reads and the test; null where it writes more.
  const Statement *testOf(uint32_t Block) const;
  /// The call of \p Block that its test alone reads, once and among
  /// constants: the statement right before the branch the block ends with,
  /// whose result no later block is handed. It is written where the test
  /// reads it. NoStatement for a block with no such call.
  uint32_t callInTest(uint32_t Block) const;
  /// The call of \p Block whose integer result the return the block ends
  /// with gives back, read once among constants and registers: the
  /// statement right before the return. It is written in the return, as
  /// `return f(x);`. NoStatement for a block with no such call.
  uint32_t callInReturn(uint32_t Block) const;
  /// Adds to CallsInTests each call of \p Block whose integer result the
  /// call right after it is passed once, and nothing else reads: it is
  /// written among that call's arguments, `g(a, strlen(a))`, where the other
  /// arguments read no memory it may write. Called once the block's values
  /// are marked.
  void callsInArguments(uint32_t Block);
  /// The calls written in the tests of the block being written, in the
  /// return it ends with, and in the arguments of the calls after them.
  llvm::SmallVector<uint32_t, 4> CallsInTests;
  /// Writes the first \p Count tests of \p Whole as one condition, or its
  /// negation.
  void tests(const Choice &Whole, size_t Count, bool Negated, unsigned Parent);
  bool table(uint32_t X, const Statement &End, uint32_t Next);
  Arm armOf(uint32_t From, uint32_t To, uint32_t Next) const;
  bool arm(Arm Kind, uint32_t From, uint32_t To, uint32_t Next);
  /// A `break` or `continue` written for the way from \p From to \p To
  /// also writes the blocks that way only passes.
  void passTo(Arm Kind, uint32_t From, uint32_t To);
  void jump(Arm Kind, uint32_t To, const Statement *End);
  /// The branch or computed jump that ends block \p Id, if any and if the
  /// text writes it, as findEnds() found it.
  const Statement *endOf(uint32_t Id) const { return Ends[Id]; }
  void findEnds();
  static const Statement *endStatement(llvm::ArrayRef<Statement> Statements);
  /// The ordinary successor of a block without an explicit terminator.
  uint32_t onward(uint32_t Id) const;
  void condition(Value V, bool Negated, unsigned Parent);
  Shown comparison(Value V, bool Negated, unsigned Parent);
  /// Register or literal at the base of a short integer view, or NoValue.
  /// With an incoming literal, require every view to preserve that value.
  Value simpleReturnBase(Value V, std::optional<uint64_t> Literal = {}) const;
  /// Whether the integer return in Tail preserves the complete literal
  /// written to Cell on this edge.
  bool returnsLiteral(uint32_t Tail, uint32_t Cell, Value V) const;
  /// The block's statements and the registers it assigns where it ends.
  /// \p Tail: the block that only returns which the block goes straight on
  /// to, when it does. True when the block's text then ends with that
  /// return, written with the value the block computed for it.
  bool blockBody(uint32_t Id, uint32_t Tail = NoBlock);
  void reference(Value V, uint32_t Order);
  /// The memory order that reads under \p Order see the memory of: the
  /// one before the stores the text leaves out, in the block being
  /// written, that lie between.
  uint32_t sameOrder(uint32_t Order) const;
  void revisit(Value V, uint32_t Order);
  /// Counts how deep each value the block refers to nests and finds those
  /// that need a name.
  void settleMarked();
  /// Names every value inside \p V that needs a name and has none yet.
  void prepare(Value V);
  void prepareInside(Value V);
  void define(Value V);
  /// Each prints a value and says what C makes of the text.
  /// How many low bytes C computes, at least, for a value of \p Size bytes:
  /// no type it computes in is narrower than an int.
  static unsigned lowWanted(unsigned Size) {
    return Size <= 2 ? 4 : Size == 4 || Size == 8 ? Size : 0;
  }
  /// \p Low, where it is not zero, is how many low bytes of the value are
  /// wanted: what C computes above them is nothing to anyone.
  Shown value(Value V, unsigned Parent, unsigned Low = 0);
  Shown body(Value V, unsigned Parent, unsigned Low = 0);
  /// \p Whole: the constant is all of an operand, where the address of a
  /// string is written as the string.
  Shown constant(const ValueNode &N, bool Whole);
  /// The literal for \p Bits.
  Shown literal(uint64_t Bits);
  /// Prints \p V for a use that takes \p N of it, with a cast where the
  /// text alone would not give that.
  Shown operand(Value V, unsigned Parent, Need N);
  /// The text from \p At on, printed for a value of \p Size bytes, made to
  /// give \p N.
  Shown fit(size_t At, unsigned Size, Need N, const Shown &T);
  /// Puts a cast to the type of \p Size bytes before the text in
  /// [\p Begin, \p End).
  Shown cast(size_t Begin, size_t End, unsigned Size, bool Signed,
             const Shown &Was);
  /// \p L \p Operator \p R, or \p L \p Operator the literal \p Literal
  /// (the address \p Literal with \p Address set) when \p R names no
  /// value, for an operation of \p Size bytes whose low bytes follow from
  /// its operands' low bytes.
  /// Whether \p V is written as a pointer of C: the address of a frame
  /// slot, or a variable the text declares a pointer.
  bool pointerText(Value V) const;
  /// \p V as an operand of arithmetic, at \p Prec: such a pointer as a
  /// number as wide as an address.
  Shown numberOperand(Value V, unsigned Prec, unsigned Low = 0);
  /// Preserve the address bits of a kernel pointer in an integer slot.
  Shown integerAssignment(Value V, unsigned Prec);
  /// \p Bare, where it is one of the operands, is a pointer the sum moves
  /// by a number of bytes and is written as itself, not as a number.
  Shown arithmetic(const char *Operator, unsigned Prec, Value L, Value R,
                   unsigned Parent, unsigned Size, NdOp Opcode,
                   uint64_t Literal = 0, bool Address = false,
                   Value Bare = NoValue);
  /// What C makes of a variable declared with the type of \p Size bytes.
  Shown typed(unsigned Size, unsigned Prec) const;
  /// Floating values: by value, the bytes of the floating format its text
  /// is written in (4 float, 8 double, 10 the x87's extended long double),
  /// or zero for one written as an integer; and by cell, the format of a
  /// cell that holds only floating values of that format in the function,
  /// written as a variable of its type.
  std::vector<uint8_t> FloatOf;
  std::vector<uint8_t> CellFloat;
  std::vector<uint8_t> FloatWant;
  std::vector<uint8_t> IntegerUse;
  std::vector<uint8_t> FloatLive;
  std::vector<uint8_t> FloatState;
  std::vector<uint8_t> CellState;
  std::vector<std::pair<uint32_t, Value>> FloatMembers;
  std::vector<uint32_t> FloatVotes;
  /// By value: the change of a floating value's sign bit it is written as
  /// (SignIdiom), and the values such a change is made of that the text
  /// does not show for it.
  std::vector<uint8_t> FloatIdiom;
  std::vector<uint8_t> FloatAbsorbed;
  enum SignIdiom : uint8_t {
    NoSignIdiom,
    /// The value without its sign: X with the sign bit cleared.
    AbsoluteIdiom,
    /// The value negated: X with the sign bit flipped.
    NegatedIdiom,
    /// X with the sign of Y, or of Y negated.
    CopySignIdiom,
    CopyNegatedSignIdiom
  };
  /// The change of a sign bit integer operations make \p V, of a value of
  /// four or eight bytes, and what it changes: \p X, and the value \p Y
  /// gives the sign; \p Parts gets the operations the change is made of
  /// besides \p V.
  SignIdiom signIdiom(Value V, Value &X, Value &Y,
                      llvm::SmallVectorImpl<Value> *Parts = nullptr) const {
    const ValueNode &N = Values.node(V);
    if (N.Kind != ValueKind::Operation || (N.Size != 4 && N.Size != 8) ||
        (N.Opcode != NdOp::INT_AND && N.Opcode != NdOp::INT_OR &&
         N.Opcode != NdOp::INT_XOR))
      return NoSignIdiom;
    return signIdiomOf(V, X, Y, Parts);
  }
  SignIdiom signIdiomOf(Value V, Value &X, Value &Y,
                        llvm::SmallVectorImpl<Value> *Parts) const;
  /// By cell: whether the text names it, and whether the heading takes it;
  /// and the floating cells declared at the top of the body.
  std::vector<uint8_t> CellNamed;
  std::vector<uint8_t> Parameters;
  std::vector<uint32_t> FloatDeclared;
  /// By cell, for every function: whether its text assigns the register,
  /// and whether its heading takes it. A register the text assigns and the
  /// heading does not take is a variable of the function, declared at the
  /// top of its body with the registers of its width.
  std::vector<uint8_t> CellAssigned;
  std::vector<uint8_t> CellTaken;
  std::vector<uint32_t> RegistersDeclared;
  /// The registers kept whole that the heading takes the first part of.
  std::vector<uint32_t> TakenInPart;
  /// By cell: the bytes of an integer argument register the function's
  /// text reads, where every read in it of what a block was entered with
  /// in the register is a read of its low bytes; zero for any other cell.
  /// The heading gives such a parameter that width, and the text reads its
  /// name at it: `uint32_t rdi`.
  std::vector<uint8_t> ParameterBytes;
  /// Incoming integers whose declared sign is also the cell's sign.
  llvm::SmallVector<uint32_t, 4> SignedParameters;
  Shown entryType(const ValueNode &N, unsigned Bytes) const;
  /// What reads the body for them, as the first pass does for the facts
  /// callers are given.
  ParameterReads ParameterReader;
  std::array<uint8_t, kParameterFacts> BytesRead{};
  /// The body's calls and jumps to named destinations, by statement.
  std::vector<uint32_t> NamedTransfers;
  llvm::SmallVector<std::pair<va_t, bool>, 4> NarrowedFrom;
  llvm::SmallVector<va_t, 2> VoidResultReads;
  llvm::SmallVector<va_t, 2> ValueResultReads;
  const llvm::DenseSet<va_t> *EmptyResults = nullptr;
  bool PrintedVoid = false;
  /// What is stated of the function printed, or null.
  const StatedFunction *Stated = nullptr;
  /// The source argument in this arm64 kernel register, if known.
  const StatedArgument *kernelParameter(uint32_t Cell) const;
  /// Sets ParameterBytes to the widths \p Told states, as far as the text
  /// keeps to them.
  void stateParameters(const ArgumentShape &Told);
  /// Keep a right-aligned declaration where only the low bytes of an
  /// incoming whole word reach a use.
  void stateStackParameters(const ArgumentShape &Told);
  /// Finds ParameterBytes for the function printed.
  void narrowParameters();
  /// What the callers of the function printed show of its parameters.
  GivenFacts givenFacts() const;
  /// Narrows ParameterBytes of the parameters \p Listed has a bit for to
  /// what every caller of the function gives, where the text can say so.
  void narrowGivenParameters(uint32_t Listed);
  /// The loops of the function printed whose last test could open them,
  /// from setLoopTests().
  llvm::ArrayRef<LoopTest> LoopTests;
  /// By block, from the last walk without text: for a loop's head, one
  /// more than the index in LoopTests of the test its opening line carries;
  /// zero for a head whose line carries none. The loop's text ends with
  /// the test, one way going round and the other leaving as a `break`
  /// does, and the text can read the registers the test names where the
  /// head starts.
  std::vector<uint32_t> TestsAtTop;
  /// The test LoopTests has for the loop \p Head heads, or null.
  const LoopTest *loopTest(uint32_t Head) const;
  /// That test where \p Latch is the loop's last block and the text can
  /// read it where the head starts: every register it names holds a whole
  /// number there, read no wider than its heading declares it. Null for
  /// none.
  const LoopTest *testAtTop(uint32_t Head, uint32_t Latch) const;
  /// Whether the test the block \p Latch ends with is the one the line
  /// that opens its loop carries.
  bool testAtTopOf(uint32_t Latch) const;
  /// What is settled of each test in LoopTests before the text is
  /// written. A test the text cannot read where the head starts, and one
  /// whose test before the loop has to stay, is refused before the first
  /// walk; a test before a loop that can go goes unwritten from the first
  /// walk on (GuardsLeftOut by block: one more than the test's index;
  /// GuardsStood says of one walk that it did). A loop whose way out is
  /// not written as a `break` asks in TopsWanted and, between walks, is
  /// made to lead on to the block its test leaves it for (ExitOf by head).
  /// A loop made ready whose opening line does not come to carry the test
  /// is made as it was and never asks again.
  enum : uint8_t { TopUndecided, TopApplied, TopRefused };
  std::vector<uint8_t> TopState;
  std::vector<uint32_t> ExitOf;
  std::vector<uint32_t> GuardsLeftOut;
  std::vector<uint8_t> GuardsStood;
  llvm::SmallVector<uint32_t, 4> TopsWanted;
  bool TopsRefused = false;
  /// Makes the loop of the test \p Index as it was, for good.
  void refuseTop(uint32_t Index);
  /// Whether the test that decides whether the loop of \p Top is entered
  /// can go unwritten, with the way to the loop written as what follows:
  /// \p Other is where its other way leads. That way and the way out of
  /// the loop each only return, and return one value; or they join with
  /// the registers read from there on holding the same; or the first
  /// comes, through blocks that write nothing, to where the second leads.
  /// The block between the test and the loop only gives registers values
  /// that can be computed where the test would have passed them by.
  bool leavesOutGuard(const LoopTest &Top, uint32_t Other) const;
  /// Whether computing \p Root reads only registers, the frame and the
  /// image, and divides nothing: it can be computed where a test would
  /// have passed it by.
  bool readsNothingGuarded(Value Root) const;
  /// The parameters the function printed keeps in frame slots, each with
  /// its slot's offset: the text names such a parameter as the slot.
  llvm::SmallVector<std::pair<uint32_t, int64_t>, 8> Homes;
  /// What a variable the text declares a pointer points to.
  enum class Pointee : uint16_t {
    /// It is no pointer.
    None,
    /// Nothing told, `void *`: memory is read or written at it itself or a
    /// number of bytes from it, and not only by the byte, so it is the
    /// address of a record of which nothing else is known.
    Nothing,
    /// Bytes: every access through it is of one, or the function passes it
    /// where a routine of the C library takes a string.
    Byte,
    /// Numbers of one width, every access through it being of one, at what it
    /// points to or a number of them on that the function counts.
    Integer2,
    Integer4,
    Integer8,
    Float4,
    Float8,
    /// Pointers to bytes, and pointers of which nothing is told.
    Strings,
    Pointers,
    /// The first record library headers name (RecordName), and past it the
    /// others.
    Record,
  };
  static Pointee recordPointee(RecordName Of) {
    return static_cast<Pointee>(static_cast<unsigned>(Pointee::Record) +
                                static_cast<unsigned>(Of) - 1);
  }
  static bool isRecord(Pointee To) { return To >= Pointee::Record; }
  /// The record \p To is.
  static RecordName recordOf(Pointee To) {
    return static_cast<RecordName>(static_cast<unsigned>(To) -
                                   static_cast<unsigned>(Pointee::Record) + 1);
  }
  /// How the text declares a pointer to \p To, up to its name.
  static llvm::StringRef pointerType(Pointee To);
  /// What a word read through a pointer to \p Of points to.
  static Pointee wordPointee(Pointee Of);
  /// How many bytes one of what \p To names takes, zero where nothing is told.
  unsigned elementBytes(Pointee To) const;
  /// Whether an access of \p Size bytes, floating or not, reads one of what
  /// \p To names.
  bool isElement(Pointee To, unsigned Size, bool Float) const;
  /// The integer argument registers the heading declares pointers.
  llvm::SmallVector<std::pair<uint32_t, Pointee>, 8> RegisterPointers;
  Pointee registerPointee(uint32_t Cell) const {
    for (const auto &[Pointer, To] : RegisterPointers)
      if (Pointer == Cell)
        return To;
    return Pointee::None;
  }
  /// Of those, the registers the heading itself declares a pointer, not a
  /// slot it keeps one in: what the text assigns them it assigns as the
  /// pointer they are.
  llvm::SmallVector<uint32_t, 8> PointerRegisters;
  /// Whether a slot of the frame is declared a pointer (SlotUse::Points), as
  /// a parameter's slot may be.
  bool SlotPointers = false;
  /// Whether a variable is declared a pointer to pointers.
  bool PointersToPointers = false;
  /// How wide the elements are of what the variables declared pointers point
  /// to, and of what the words read through them do, each width a bit of its
  /// own.
  unsigned ElementWidths = 0;
  /// The statements that store a value as wide as an address in a slot of
  /// the frame.
  std::vector<uint32_t> SlotStores;
  /// What the function reads and writes through an address that is no
  /// frame slot's.
  std::vector<MemoryAccess> Dereferences;
  /// The import \p S calls by name; empty for any other transfer.
  llvm::StringRef importCalled(const Statement &S) const;
  /// Finds the variables the text declares pointers, RegisterPointers among
  /// the integer argument registers the heading lists, which \p Listed has a
  /// bit for by position, and the slots of the frame.
  void findPointers(uint32_t Listed, const CalleeFacts *Prototype,
                    llvm::SmallVectorImpl<uint32_t> &IncomingPointers);
  /// Tells pointers to pointers among \p Candidates, those findPointers()
  /// looked at, each with what it points to so far.
  void
  findPointersToPointers(llvm::ArrayRef<ParameterReads::Candidate> Candidates,
                         llvm::ArrayRef<Pointee> Points);
  /// Tells those of \p Slots, slots of the function's own frame, that nothing
  /// done with them says what they point to, from what the function stores in
  /// them.
  void findGivenPointers(llvm::ArrayRef<ParameterReads::Candidate> Slots);
  /// Has the text declare the variable \p W stands for a pointer to \p To.
  void declarePointer(const ParameterReads::Candidate &W, Pointee To);
  /// What the text of \p V points to, where it is the name of a variable the
  /// text declares a pointer, or an element that is one read through such a
  /// variable.
  Pointee pointee(Value V) const;
  /// The same of what \p V is a read of, whatever the text calls the value
  /// once it is read.
  Pointee readPointee(Value V) const;
  /// What the word \p Address names points to, where such a variable points to
  /// pointers and that is one of them.
  Pointee pointeeAt(Value Address) const;
  /// \p Address as that of an element of \p Size bytes, floating or not,
  /// that a variable the text declares a pointer points to.
  std::optional<ElementAddress> elementAt(Value Address, unsigned Size,
                                          bool Float) const;
  /// Whether the text names \p V by a name given to it.
  bool isNamed(Value V) const {
    return TempOf[V] != 0 || (UseAssigned && Assigned.count(V) != 0);
  }
  /// Writes \p V as what a variable declared a pointer to \p To is given: a
  /// pointer, cast to one where its text is a number.
  void pointerValue(Value V, Pointee To);
  /// Writes \p V, where it is a read of a pointer from memory that nothing
  /// else names, as a read of a pointer to \p To, `*(void **)`, and says
  /// whether it did.
  bool pointerLoad(Value V, Pointee To);
  /// Finds the frame slots that are parameters of the function printed,
  /// among the integer argument registers its heading lists, which
  /// \p Listed has a bit for by position, and leaves the stores that put
  /// them there out of the text.
  void findParameterHomes(uint32_t Listed);
  /// Whether the text of \p V is a name or a number: a register, a frame
  /// slot, a parameter at its own width, a constant, or a value the block
  /// being written names.
  bool plainText(Value V) const;
  /// Whether \p N, what a block was entered with in a cell, is a value
  /// every landing pad starts with, as the exception's selector is: no read
  /// of the register the function was entered with, as the flow counts it.
  bool padValue(const ValueNode &N) const;
  /// Finds them for the function printed.
  void floatTypes();
  /// The text of \p V where a floating value of \p Bytes is wanted: what
  /// holds the bits of a value of another type is reinterpreted, never
  /// converted.
  Shown floatValue(Value V, unsigned Parent, unsigned Bytes);
  /// The text of the floating operation \p V.
  Shown floatBody(Value V, unsigned Parent);
  /// Finds the format of the floating numbers the function returns, before the
  /// first of its returns is written: C converts what each gives to the type
  /// the heading has, so all of them give a number, or all give its bits.
  void findReturnFormat();
  /// The floating format \p V, what one of them gives, is known to have by
  /// itself, or zero.
  unsigned formatReturned(Value V) const;
  /// The text of \p V as the floating result a function returns.
  void floatResult(Value V);
  /// Whether \p V, as wide as the register floating results are returned in,
  /// is the low part of a register kept whole, and every operation that leaves
  /// a value there makes a floating number of that width.
  bool keepsDouble(Value V) const;
  /// The floating format the lanes of \p V, a named operation given with
  /// them, read their operands in, or zero.
  unsigned laneFormat(Value V) const;
  /// The value \p V only widens, or puts in place of low bytes, where the
  /// low \p Bytes of \p V are that value's: what a narrower result reads.
  Value lowPart(Value V, unsigned Bytes) const;
  /// The bits \p V holds where it is a read at a constant address of
  /// memory the image never changes, or of bytes of one: the file's.
  std::optional<uint64_t> fixedBits(Value V) const;
  /// A floating constant of \p Bytes whose bits are \p Bits, under an
  /// operator of precedence \p Parent.
  Shown floatLiteral(uint64_t Bits, unsigned Bytes, unsigned Parent);
  /// The literal of type \p Bytes of the floating number \p V is, a
  /// constant or memory the image never changes, where it is a whole
  /// number every format holds exactly.
  std::optional<std::string> wholeLiteral(Value V, unsigned Bytes);
  void address(uint64_t Address, bool Whole);
  /// The text at \p Address when read-only memory holds a printable string
  /// there, quoted and escaped; empty otherwise.
  const std::string &quoted(uint64_t Address);
  /// The same of the constant \p V, where its value is an address.
  const std::string &stringOf(Value V);
  /// Finds the function's stack protector: the guard value stored in a
  /// frame slot where the function starts, and the comparisons of the slot
  /// with the guard that lead to the routine reporting an overwritten
  /// frame. Nothing else may read or write the slot or take its address.
  /// The store, the comparisons and the reports are then left out, with a
  /// note.
  void findProtector();
  /// Whether \p Block does nothing but return.
  bool onlyReturns(uint32_t Block) const;
  /// Whether \p Block is a `return;` the source wrote, as code compiled
  /// without optimization keeps one: a block of its own that does nothing,
  /// no statement and no register given a value, and leads into the block
  /// that only returns, and returns nothing. Every way to it is one way of
  /// a test and a jump, the test's to it or its own onward, and the walk
  /// is inside no loop or `switch`. The way to it is written `return;` in
  /// the `if` rather than as the end of what the `if` holds.
  bool writtenReturn(uint32_t Block) const;
  /// The block that only returns which \p Block is, or leads to through
  /// blocks that write nothing; NoBlock when there is none.
  uint32_t returnAt(uint32_t Block) const;
  /// Whether a shared return would read an integer result only another
  /// path wrote, on the edge from \p From to \p To.
  bool unwrittenResult(uint32_t From, uint32_t To) const;
  /// Writes the return reached from \p From again, without a label.
  void copy(uint32_t From, uint32_t Tail);
  /// Whether the return at \p Tail hands back what each path left in the
  /// result register for it, so that each path's own `return` says what it
  /// returns. A return of nothing, or of a value the paths share, is one
  /// place they join.
  bool returnsWhatEachPathSet(uint32_t Tail) const;
  /// Finds the stores that only save a register the convention preserves:
  /// the incoming value of such a register put in a frame slot that nothing
  /// else writes and that is read only to put the value back. Where a path
  /// from a restore saves the register again, revises the liveness of \p Fl
  /// so those saves read nothing.
  void findSaves(FunctionFlow &Fl);
  /// Leave out the stores of the argument registers a function that takes
  /// a variable argument list keeps for it.
  void findArgumentSaves();
  /// Writes \p Returned, what the function returns in the integer result
  /// register: only the bytes that are its result, where it is narrower
  /// (FunctionFlow::resultBytes()).
  void returnedInteger(Value Returned);
  bool returnsPointer() const;
  /// A read or write of memory at \p Address, of \p Size bytes, as an
  /// integer, or as the floating format of \p Float bytes where that is
  /// not zero.
  Shown memory(Value Address, unsigned Size, uint8_t Space, unsigned Float = 0);
  /// A pointer to those bytes, for an operation that reads and writes them
  /// at once.
  void pointerTo(Value Address, unsigned Size, uint8_t Space);
  /// Whether \p Address, which names an import, is the slot the loader
  /// binds to it rather than a stub that jumps to it.
  bool isImportSlot(uint64_t Address) const;
  /// The import whose address \p Read, a read of memory, gives: the read
  /// of the whole slot the loader binds to it. Null for any other read.
  const std::string *importReadAt(const ValueNode &Read) const;
  /// The name of the frame slot at \p Offset from the entry stack pointer.
  void slot(int64_t Offset);
  /// The prefix IDA names a data item read or written \p Size bytes wide
  /// by (`byte`, `word`, `dword`, `qword`; `flt` and `dbl` for a floating
  /// one of \p Float bytes), or null where it names none C declares so.
  static const char *widthPrefix(unsigned Size, unsigned Float);
  void statement(const Statement &S, uint32_t Index, size_t &NextUsedResult);
  void followingTransfer(const Statement &S);
  void callExpression(const Statement &S, bool AsBits);
  void callee(const Statement &S, bool AsBits = false);
  /// The comment after a jump that leaves the function for \p Target.
  llvm::StringRef jumpNote(va_t Target) const;
  void arguments(const Statement &S);
  void label(uint32_t Block);
  /// The name of an entry value \p N: its cell's, or what a landing pad
  /// starts with in it.
  void entryName(const ValueNode &N);
  void indent();
  void hex(uint64_t Bits);
  void decimal(uint64_t Bits);
  void type(unsigned Size, bool Signed = false);
  void cellName(uint32_t Cell);
  void temp(uint32_t Number);
  /// Whether \p V is written where it is used however often that is: a
  /// register, a number, a result, and with \p Slots a frame variable,
  /// or one of these widened, narrowed or moved by a number.
  bool isCheap(Value V, bool Slots = true) const {
    const ValueNode &N = Values.node(V);
    switch (N.Kind) {
    case ValueKind::Constant:
    case ValueKind::Stack:
    case ValueKind::Entry:
    case ValueKind::Result:
    case ValueKind::Clobbered:
      return true;
    case ValueKind::Load:
      return Slots && isPlainSlot(V);
    case ValueKind::Operation:
      // The operations isCheapOperation() finds cheap ones among.
      switch (N.Opcode) {
      case NdOp::INT_ZEXT:
      case NdOp::INT_SEXT:
      case NdOp::SUBBYTES:
      case NdOp::INT_ADD:
      case NdOp::INT_MULT:
      case NdOp::INT_LEFT:
        return isCheapOperation(V, Slots);
      default:
        return false;
      }
    default:
      return false;
    }
  }
  /// isCheap() of a read of memory, and of an operation that may be cheap.
  bool isPlainSlot(Value V) const;
  bool isCheapOperation(Value V, bool Slots) const;
  uint32_t newTemp() { return ++Temps; }

  const BinaryImage &Image;
  const RegisterModel &Registers;
  const ValueGraph &Values;
  const ImageNames &Names;
  const llvm::DenseSet<va_t> &NeverReturns;
  /// The names registerName() has made, and by cell the place of its name
  /// among them, counted from one, or zero before it is asked for. A function
  /// names few of the many cells a machine has, and most of the printers a
  /// small program's passes make print nothing.
  std::deque<std::string> CellNames;
  std::vector<uint32_t> CellNameAt;
  const std::string &registerName(uint32_t Cell);
  std::string spellRegister(uint32_t Cell) const;
  /// Drops the names of the vector registers that the function being printed
  /// has otherwise than the one before, and how those are held that
  /// CellNames has now.
  void nameVectors();
  VectorView NamedVectors = 0;
  /// The name of the first part of the vector register whose low bytes
  /// \p Cell holds, however wide the cell is.
  std::string firstPartName(uint32_t Cell) const;

  const ExploredFunction *Function = nullptr;
  const FunctionGraph *Graph = nullptr;
  const FunctionBody *Body = nullptr;
  const FunctionFlow *Flow = nullptr;
  const FunctionStructure *Structure = nullptr;
  std::string *Out = nullptr;
  /// The loops and switches around what is being written, innermost last.
  struct Enclosing {
    bool IsLoop;
    uint32_t Head;
    /// Where a break out of it arrives.
    uint32_t Exit;
    bool BreakUsed;
    /// For a loop: where the line that opens it begins and ends in the
    /// text, and whether the loop held nothing but the tests of one
    /// condition and was written whole, as `while (c);`, in that line's
    /// place.
    size_t LineBegin = 0;
    size_t LineEnd = 0;
    bool Waits = false;
  };
  std::vector<Enclosing> Around;
  std::vector<uint8_t> Emitted;
  /// Children in the dominator tree, built lazily by unreached().
  struct DominatorLinks {
    uint32_t FirstChild = NoBlock;
    uint32_t Sibling = NoBlock;
  };
  std::vector<DominatorLinks> Dominated;
  /// By block: for one that ends in a stack protector comparison, the
  /// block that follows when the guard is intact; and whether the block
  /// only reports an overwritten guard and is left out.
  std::vector<uint32_t> Survivor;
  /// By block: where it goes on to when it writes nothing, else NoBlock.
  std::vector<uint32_t> Forward;
  std::vector<uint8_t> Omitted;
  bool Protected = false;
  /// By block, from the walks without text: written after another block
  /// of its level; reached by running off the end of what precedes it; and
  /// neither that nor named by a goto, so not written at all.
  std::vector<uint8_t> Sequenced;
  std::vector<uint8_t> FallenInto;
  std::vector<uint8_t> Dead;
  std::vector<uint8_t> Touches;
  /// By statement: nonzero for one the text leaves out, a store that only
  /// saves a register or an intrinsic that only gives a value nothing
  /// reads.
  std::vector<uint8_t> Saves;
  /// The values frame slots of the block being written were just given,
  /// each with its slot: until the slot is stored to again, or something
  /// else may have changed it, the text reads such a value as the slot,
  /// which is where code compiled without optimization reads it from.
  /// TempOf of a held value is HeldBase plus its place here, so that
  /// whatever asks whether a value has a name finds it has one, and temp()
  /// writes the slot.
  struct HeldValue {
    Value V;
    Value Address;
    int64_t Offset;
    uint8_t Size;
  };
  llvm::SmallVector<HeldValue, 8> Held;
  static constexpr uint32_t HeldBase = uint32_t(1) << 31;
  /// By statement: whether it stores to a slot of the frame, and for one
  /// storesWhole() was asked of, what it found.
  enum : uint8_t { NoFrameStore, FrameStore, WholeStore, OtherStore };
  std::vector<uint8_t> FrameStores;
  /// Takes the effect of statement \p Index, \p S, on Held: a store to a
  /// slot of the frame ends what overlapping slots held and may give this
  /// one a value to hold; any other change of memory ends them all where
  /// the function makes a value of an address of its frame.
  void holdAfter(const Statement &S, uint32_t Index) {
    const uint8_t Kind = FrameStores[Index];
    if (Kind == NoFrameStore ? S.ChangesMemory && !Held.empty()
                             : Kind != OtherStore || !Held.empty())
      heldAfter(S, Index);
  }
  /// The part of holdAfter() for a statement that may change what is held.
  void heldAfter(const Statement &S, uint32_t Index);
  /// Whether the store to the frame \p S, statement \p Index, is written
  /// and stores a whole value that is no number, address of the frame or
  /// floating value in a slot the text writes as one variable of that
  /// width: what wholeStore() finds, kept in FrameStores.
  bool storesWhole(const Statement &S, uint32_t Index);
  bool wholeStore(const Statement &S, uint32_t Index) const;
  /// Ends what every slot held.
  void releaseHeld();
  /// Whether the function printed makes a value of an address of its
  /// frame, found when first asked: only then can a store through a
  /// pointer, or a call, change a slot the text writes as a variable.
  enum : uint8_t {
    FrameUnasked,
    FrameTaken,
    FrameKept
  } FrameAsked = FrameUnasked;
  /// What Reads says of the operands of the function's operations and
  /// pieces and of the values it stores, all together: an address of the
  /// frame among them is one the function computes with or stores.
  uint8_t FrameComputed = 0;
  bool takesFrameAddress();
  /// Set while the sums are written that make up an address a load or
  /// store goes through: they keep the order the code has them in, the
  /// base first.
  bool AsAddress = false;
  /// The store whose value is being written: the value, where it is
  /// stored and how many bytes. No value otherwise.
  Value UpdatedWith = NoValue;
  Value UpdatedAt = NoValue;
  uint8_t UpdatedBytes = 0;
  /// Whether \p V reads what the store being written stores to: the
  /// variable an assignment updates.
  bool readsUpdated(Value V) const;
  /// Whether the code has block \p Taken, where a test's jump goes, laid
  /// out as the `else` of the way it keeps, \p Kept: right after that way,
  /// which ends with a jump over it.
  bool laidOutAsElse(uint32_t Kept, uint32_t Taken) const;
  /// Whether the code read \p First before \p Second, both read from
  /// variables or memory: the text then writes First on the left.
  bool readBefore(Value First, Value Second) const;
  /// The calls of the block being written whose result the statement after
  /// each stores in a frame slot and nothing else reads: each is written
  /// as the assignment to the slot.
  llvm::SmallVector<uint32_t, 4> StoredResults;
  /// The stores of the block being written that gave a slot a value to
  /// hold, in their order, as heldAfter() met them.
  llvm::SmallVector<uint32_t, 8> HeldStores;
  /// The bytes of the integer result, where they are known, or zero
  /// (FunctionFlow::resultBytes()).
  unsigned ResultBytes = 0;
  std::vector<uint8_t> Used;
  /// Casts and local declarations are inserted after their contents are known.
  std::string InsertionScratch;
  llvm::DenseMap<uint64_t, std::string> Quoted;
  unsigned Level = 1;
  bool Dry = false;
  /// Where the text of a `return;` that ends the function's own tree
  /// begins and ends, or equal offsets when there is none: a function that
  /// returns nothing ends where its text does.
  size_t EndingReturnBegin = 0;
  size_t EndingReturnEnd = 0;
  /// What the function's `return` statements give back, as their text
  /// types it: the widest integer in bytes, the widest floating format in
  /// bytes, and whether a jump to another function hands back what that
  /// one returns. Zero and false where no `return` written gives a value:
  /// the heading then says `void`.
  unsigned ReturnedBytes = 0;
  unsigned ReturnedFloatBytes = 0;
  /// The format findReturnFormat() found; zero where they give bits, or a
  /// register stack holds what they give.
  unsigned ReturnFormat = 0;
  bool ReturnsCalled = false;
  /// The widest value a `return` gives back whose text is a narrower signed
  /// type C widens by its sign, as the machine widened it: `(int32_t)x` of
  /// a register the function sign-extended. The heading declares the value
  /// that wide, so its callers read what the register holds.
  unsigned ReturnedSignBytes = 0;
  /// Records the width of one value a `return` gives back.
  void returned(unsigned Bytes, bool Float = false) {
    unsigned &Widest = Float ? ReturnedFloatBytes : ReturnedBytes;
    Widest = std::max(Widest, Bytes);
  }
  /// The type the heading gives the function, from what its returns gave.
  void returnTypeName(std::string &To);

  /// By value: the block that last marked it, how often the block's text
  /// refers to it, the latest memory order it was referred to under, its
  /// name, and whether it needs one.
  std::vector<uint32_t> MarkedIn;
  std::vector<uint32_t> Uses;
  std::vector<uint32_t> LastOrder;
  std::vector<uint32_t> TempOf;
  /// The call results declared as bits though a floating cell carries
  /// them out of their block, by name: what they are assigned to reads
  /// their bits.
  llvm::DenseSet<uint32_t> BitTemps;
  std::vector<uint8_t> Needs;
  /// isCheap() keeps there what it found of a frame slot.
  mutable std::vector<uint8_t> Reads;
  std::vector<uint8_t> Depth;
  /// A value of the block was found to need a name once values made of it
  /// were settled: what those say of the names inside them leaves it out.
  bool NamedLate = false;
  std::vector<uint32_t> PreparedIn;
  /// What endOf() answers, by block.
  std::vector<const Statement *> Ends;
  /// The values the block being printed refers to, of the kinds whose uses
  /// say whether they need a name.
  std::vector<Value> Marked;
  /// Those of the other kinds that a block named where it ends.
  std::vector<Value> NamedAtEnd;
  std::vector<Value> Named;
  std::vector<uint64_t> Queue;
  std::vector<uint8_t> DoneScratch;
  /// How the function reads and writes one frame slot.
  struct SlotUse {
    /// The bytes of every read and write of it; zero where they differ.
    uint8_t Bytes = 0;
    /// A read-only whole word named by its declared low bytes.
    uint8_t ArgumentInset = 0;
    /// The bytes of the widest one.
    uint8_t Widest = 0;
    /// At least one store needs storage in the text. An outgoing word
    /// already passed as a call operand need not widen a parameter.
    bool Stored = false;
    /// A read or write at a different offset touches some of its bytes.
    bool Overlaps = false;
    /// The text names it.
    bool Named = false;
    /// It lies inside a wider slot that starts lower, at Container, and is
    /// written as part of that one.
    bool Inside = false;
    /// It overlaps another slot that neither holds: it is written as bytes
    /// of the array of bytes the slots that overlap so make together, from
    /// Container on, Span bytes as the slot at Container records.
    bool Array = false;
    uint32_t Span = 0;
    /// The first value that is a read of the slot, whole or not.
    Value FirstLoad = UINT32_MAX;
    int64_t Container = 0;
    /// The cell, plus one, of the parameter the slot is: the function keeps
    /// it there from its start and the text names the slot as the parameter.
    uint32_t Home = 0;
    /// The lowest memory order a read of the slot was made under.
    uint32_t FirstRead = UINT32_MAX;
    /// How many of the operations that read the slot's value whole read it
    /// as a signed number (a signed comparison, a sign extension, a signed
    /// division, an arithmetic shift), and how many as an unsigned one.
    uint16_t SignedReads = 0;
    uint16_t UnsignedReads = 0;
    /// An operation reads the slot, or a value stored whole in it, as a
    /// signed number, used or not.
    bool SignedRead = false;
    /// What it points to, where the text declares it a pointer.
    Pointee Points = Pointee::None;
    /// The first value read from the slot whole or stored in it whole.
    Value FirstValue = UINT32_MAX;
    /// Position among the frame slots considered by findPointers(), in
    /// first store order and excluding the register parameters.
    uint32_t CandidateIndex = UINT32_MAX;
  };
  /// Counts the reads of each slot as a signed and as an unsigned number
  /// that the text can show (SlotUse::SignedReads).
  void slotSignedness(const FunctionGraph &G, const FunctionBody &B,
                      const FunctionFlow &Fl);
  /// What the setup's scans and slotSignedness() find of each value: an
  /// operation reads it as a signed number, it is stored whole in a slot,
  /// the text can show it.
  enum : uint8_t { SeenSigned = 1, SeenStored = 2, SeenLive = 4 };
  std::vector<uint8_t> SignedSeen;
  /// Each value stored whole in a slot, with the slot's offset.
  std::vector<std::pair<Value, int64_t>> StoredIn;
  /// Whether an operation reads a slot below the entry stack pointer, or a
  /// value stored whole in one, as a signed number.
  bool SignedSlotRead = false;
  /// Notes that an operation reads \p V as a signed number, and so the
  /// slot below the entry stack pointer it may read.
  void signedRead(Value V);
  /// Whether \p Use, the slot at \p Offset, is a variable the text can
  /// declare an integer of either signedness.
  static bool integerVariable(int64_t Offset, const SlotUse &Use);
  /// Whether the text declares \p Use, the slot at \p Offset, a signed
  /// integer: the operations that read it as a number read it as a signed
  /// one.
  bool signedSlot(int64_t Offset, const SlotUse &Use) const;
  /// The frame slots read or written, by offset from the entry stack
  /// pointer.
  llvm::DenseMap<int64_t, SlotUse> SlotBytes;
  /// The slots of the frame the text declares.
  struct DeclaredSlot {
    int64_t Offset;
    /// The widest access of the slot; zero for an object the function only
    /// hands out by its address.
    uint8_t Bytes;
    /// The bytes of the frame such an object may have.
    uint32_t Room;
  };
  std::vector<DeclaredSlot> Declared;
  /// Stands in the text before the name of an object the function only
  /// hands out by its address, until declareObjects() has settled whether
  /// the name of the object is its address, as an array's is, or `&` is
  /// written before it.
  static constexpr char ObjectAddress = '\1';
  /// The offsets of those objects, as often as the text names each.
  std::vector<int64_t> ObjectsNamed;
  /// Adds each object the text of the function, from \p Start of \p Text,
  /// only names the address of to Declared: the bytes from it up to the
  /// next slot or object of the frame.
  void declareObjects(std::string &Text, size_t Start);
  /// Whether an object of \p Room bytes at \p Offset is declared one
  /// integer and not an array of bytes.
  bool integerObject(int64_t Offset, uint32_t Room) const;
  /// The block's reads that are used after memory changes, by order.
  std::vector<std::pair<uint32_t, Value>> Stale;
  /// The memory orders of the block being written that follow a store the
  /// text leaves out, each with what sameOrder() answers for it.
  llvm::SmallVector<std::pair<uint32_t, uint32_t>, 8> SameOrder;
  /// Results of the block's statements that its text refers to.
  std::vector<std::pair<uint32_t, Value>> ResultsUsed;
  std::vector<Value> Work;
  std::vector<uint8_t> NeedsLabel;
  /// What the block being printed assigns where it ends: a register, and
  /// the value or the call result it takes.
  struct Assignment {
    uint32_t Cell;
    /// The value, or NoValue for result Number of call Statement, which
    /// Temp names.
    Value V;
    uint32_t Temp;
    uint64_t Reads;
    uint32_t Statement;
    uint32_t Number;
  };
  std::vector<Assignment> Pending;
  /// Writes \p S, an access to those elements of a vector in memory that a
  /// mask names (RegisterModel::ReadsMasked), as C's function for it, and
  /// says whether it is one.
  bool maskedAccess(const Statement &S);
  /// Whether \p V is a vector each element of which only says what the bit of
  /// a mask is.
  bool spreadsMask(Value V) const;
  /// Writes the name that \p A, an assignment of a carried call result,
  /// gives its cell.
  void carriedTemp(const Assignment &A);
  /// The text of the floating result a call of the block left in the register,
  /// as the function returns it.
  void resultLeft(const Assignment &A);
  /// While the transfer that ends a block prints: values the assignments
  /// before it put in registers, by value, as cell plus one.
  llvm::DenseMap<Value, uint32_t> Assigned;
  bool UseAssigned = false;
  uint32_t Stamp = 0;
  uint32_t Temps = 0;
};

} // namespace fast
} // namespace neverd

#endif // NEVERD_LIB_FAST_FASTPRINT_H

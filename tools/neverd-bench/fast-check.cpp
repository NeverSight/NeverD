//===- fast-check.cpp - Fast decompile value check ------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Checks the fast decompile route's block evaluation against the concrete
/// LowIR emulator. For each block the route evaluates, the emulator runs the
/// block's lifted operations from pseudo-random registers and memory, and
/// the values the route derived for every store, every branch condition,
/// every call's argument registers and every register the block leaves
/// written must compute to what the emulator holds. A block with an
/// operation the emulator does not carry out exactly is counted and skipped.
///
//===----------------------------------------------------------------------===//

#include "FastEvaluate.h"
#include "FastExplore.h"
#include "FastFlow.h"
#include "FastGraph.h"
#include "FastImageBytes.h"
#include "FastRegisters.h"
#include "FastValue.h"
#include "FastWalk.h"

#include "neverd/decode/Decoder.h"
#include "neverd/fast/FastDecompile.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/FuncDetector.h"
#include "neverd/ir/low/NdOpEmulator.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ExecutableCodeOwnerIndex.h"
#include "neverd/support/BinaryLoading.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

using namespace neverd;
using namespace neverd::fast;

namespace {

llvm::cl::opt<std::string> Input(llvm::cl::Positional, llvm::cl::Required,
                                 llvm::cl::desc("<input image>"));
llvm::cl::opt<unsigned> Trials("trials", llvm::cl::init(2),
                               llvm::cl::desc("Random states for each block"));
llvm::cl::opt<unsigned>
    MaxReports("max-reports", llvm::cl::init(20),
               llvm::cl::desc("Mismatches printed in full"));
llvm::cl::opt<std::string>
    Only("only", llvm::cl::init(""),
         llvm::cl::desc("Check only the function at this hexadecimal entry"));
llvm::cl::opt<std::string>
    WalkFile("walk", llvm::cl::init(""),
             llvm::cl::desc("Instead of checking values, write each "
                            "function's instructions and where they lead "
                            "to this file"));

llvm::cl::opt<bool>
    ShowOps("ops", llvm::cl::init(false),
            llvm::cl::desc("With --only, also print the operations the walk "
                           "lifted for the function"));

uint64_t mix(uint64_t X) {
  X ^= X >> 33;
  X *= 0xFF51AFD7ED558CCDULL;
  X ^= X >> 33;
  X *= 0xC4CEB9FE1A85EC53ULL;
  return X ^ (X >> 33);
}

uint64_t maskOf(unsigned Size) {
  return Size >= 8 ? ~uint64_t{0} : (uint64_t{1} << (Size * 8)) - 1;
}

/// The smallest writable range of an image that register values are drawn
/// from: a block reads and writes a little way off the addresses it is
/// given, and a range any smaller leaves too few of those inside it. The
/// data of a small 32-bit image is under a page.
constexpr uint64_t MinPointerSpan = 0x400;

struct Counts {
  uint64_t Blocks = 0, Checked = 0, Skipped = 0, Values = 0, Mismatches = 0;
  std::map<std::string, uint64_t> SkipReasons;
};

/// One block under one random state.
class BlockCheck {
public:
  BlockCheck(const BinaryImage &Image, const RegisterModel &Registers,
             const ValueGraph &Values, const ExploredFunction &Function,
             const FunctionGraph &Graph, const FunctionBody &Body,
             const FunctionFlow &Flow)
      : Image(Image), Registers(Registers), Values(Values), Function(Function),
        Graph(Graph), Body(Body), Flow(Flow), Emulator(Image),
        Calculator(Image) {
    Emulator.setStrictMode(true);
    Calculator.setStrictMode(true);
    for (const Segment &Seg : Image.Segments)
      if (Seg.isWritable() && Seg.isReadable() && Seg.Size > WritableSpan) {
        WritableBase = Seg.VA;
        WritableSpan = Seg.Size;
      }
    findFlagsLiveOut();
  }

  /// Empty when every checked value agreed; otherwise why the block was
  /// skipped (Skip set) or what differed.
  std::string run(uint32_t Id, uint64_t Seed, bool &Skip, uint64_t &Compared);

private:
  /// FlagsLiveOut of the function's machine code.
  void findFlagsLiveOut();
  uint64_t initial(uint32_t Cell) const {
    const uint64_t Bits = mix(Seed ^ (uint64_t(Cell) << 20) ^ 0x1234);
    if (Registers.cellBytes(Cell) == 1)
      return Bits & 1;
    return Pointers ? pointer(Bits) : Bits;
  }
  /// \p Bits as an address in the middle of the image's writable memory,
  /// where the emulator lets a block read and write.
  uint64_t pointer(uint64_t Bits) const {
    // Aligned, as a machine that traps on other addresses needs them.
    return (WritableBase + WritableSpan / 4 + Bits % (WritableSpan / 2)) &
           ~uint64_t(7);
  }
  uint8_t initialByte(uint64_t Address) const {
    return static_cast<uint8_t>(mix(Seed ^ Address ^ 0xABCDEF) >> 17);
  }
  /// The byte at \p Address as a read under memory order \p Order sees it.
  std::optional<uint8_t> memoryByte(uint64_t Address, uint32_t Order);
  std::optional<uint64_t> memoryRead(uint64_t Address, unsigned Size,
                                     uint32_t Order);
  std::optional<uint64_t> eval(Value V);
  std::optional<uint64_t> operand(const NdVar &Var);
  bool prepareLoad(const LowOp &Op);
  uint64_t havoc(uint32_t Statement, uint32_t Cell) const {
    const uint64_t Bits =
        mix(Seed ^ (uint64_t(Statement) << 32) ^ (uint64_t(Cell) << 8) ^ 0x77);
    if (Registers.cellBytes(Cell) == 1)
      return Bits & 1;
    return Pointers ? pointer(Bits) : Bits;
  }

  const BinaryImage &Image;
  const RegisterModel &Registers;
  const ValueGraph &Values;
  const ExploredFunction &Function;
  const FunctionGraph &Graph;
  const FunctionBody &Body;
  /// Which registers a later block reads: the route keeps no value for
  /// the others, as a flag the next instruction writes again.
  const FunctionFlow &Flow;
  /// By block, the flags a path on from its end may read before writing
  /// them, by the operations of the machine code. The evaluator writes no
  /// flag that every path on writes again first, and the flow over its
  /// values takes such a flag to pass unwritten through the block whose
  /// write it left out, as a test before a jump on its zero flag does of
  /// the carry. Every flag where the function may leave.
  std::vector<uint64_t> FlagsLiveOut;
  NdOpEmulator Emulator;
  NdOpEmulator Calculator;
  uint64_t Seed = 0;
  uint32_t Block = 0;
  uint64_t StackBase = 0;
  /// The image's largest writable range, and whether this run draws its
  /// register values from it.
  uint64_t WritableBase = 0;
  uint64_t WritableSpan = 0;
  bool Pointers = false;
  llvm::DenseMap<Value, uint64_t> Memo;
  llvm::DenseMap<uint32_t, uint64_t> Known;
  /// Bytes written, by address: the order of the store that wrote each and
  /// its value, oldest first.
  std::map<uint64_t, std::vector<std::pair<uint32_t, uint8_t>>> Written;
  /// Addresses whose initial byte the emulator has been given.
  llvm::DenseMap<uint64_t, uint8_t> Seeded;
  std::string Trouble;
};

void BlockCheck::findFlagsLiveOut() {
  const size_t Blocks = Graph.Blocks.size();
  std::vector<uint64_t> Reads(Blocks, 0), Writes(Blocks, 0), LiveIn(Blocks, 0);
  FlagsLiveOut.assign(Blocks, ~uint64_t(0));
  const auto flagOf = [&](const NdVar &Var, uint32_t &Cell) {
    unsigned Within = 0;
    return Var.isReg() && Registers.locate(Var.Offset, Cell, Within) &&
           Cell < 64 && Registers.TruthValued[Cell];
  };
  for (uint32_t Id = 0; Id < Blocks; ++Id) {
    const auto &B = Graph.Blocks[Id];
    for (uint32_t I = B.First; I != B.First + B.Count; ++I) {
      const ExploredInstruction &Insn = Function.Instructions[I];
      for (uint32_t K = Insn.First; K != Insn.First + Insn.Count; ++K) {
        const LowOp &Op = Function.Ops[K];
        uint32_t Cell = 0;
        for (uint8_t J = 0; J < Op.NumInputs; ++J)
          if (flagOf(Op.Inputs[J], Cell) && !((Writes[Id] >> Cell) & 1))
            Reads[Id] |= uint64_t(1) << Cell;
        // Only a whole write of a flag's byte takes the place of its value.
        if (Op.Output.Size == 1 && flagOf(Op.Output, Cell))
          Writes[Id] |= uint64_t(1) << Cell;
      }
    }
  }
  for (bool Changed = true; Changed;) {
    Changed = false;
    for (uint32_t Id : llvm::reverse(Graph.Order)) {
      const auto &B = Graph.Blocks[Id];
      const ExploredInstruction &Last =
          Function.Instructions[B.First + B.Count - 1];
      uint64_t Out = 0;
      bool Follows = false;
      Graph.forEachSuccessor(B, [&](uint32_t To) {
        Out |= LiveIn[To];
        Follows = true;
      });
      if (!Follows || Last.LeavesFunction)
        Out = ~uint64_t(0);
      const uint64_t In = Reads[Id] | (Out & ~Writes[Id]);
      if (Out != FlagsLiveOut[Id] || In != LiveIn[Id]) {
        FlagsLiveOut[Id] = Out;
        LiveIn[Id] = In;
        Changed = true;
      }
    }
  }
}

std::optional<uint8_t> BlockCheck::memoryByte(uint64_t Address,
                                              uint32_t Order) {
  if (const auto History = Written.find(Address); History != Written.end())
    for (auto It = History->second.rbegin(); It != History->second.rend(); ++It)
      if (It->first < Order)
        return It->second;
  if (const auto Given = Seeded.find(Address); Given != Seeded.end())
    return Given->second;
  // Never read by the emulator: the image's byte, or nothing to compare.
  if (const Segment *Seg = Image.getSegmentFor(Address);
      Seg && Address - Seg->VA < Seg->Data.size())
    return Seg->Data[Address - Seg->VA];
  return std::nullopt;
}

std::optional<uint64_t> BlockCheck::memoryRead(uint64_t Address, unsigned Size,
                                               uint32_t Order) {
  uint64_t Bits = 0;
  for (unsigned I = 0; I < Size; ++I) {
    const std::optional<uint8_t> Byte = memoryByte(Address + I, Order);
    if (!Byte)
      return std::nullopt;
    // The byte at the lowest address is the lowest of the value, or on a
    // big-endian machine the highest.
    Bits |= uint64_t(*Byte)
            << (8 * (archLittleEndian(Image.Arch) ? I : Size - 1 - I));
  }
  return Bits;
}

std::optional<uint64_t> BlockCheck::operand(const NdVar &Var) {
  if (Var.isConst())
    return Var.Offset & maskOf(Var.Size);
  if (Var.Size > 8)
    return std::nullopt;
  const std::optional<uint64_t> Bits = Emulator.getRegister(Var.Offset);
  if (!Bits)
    return std::nullopt;
  return *Bits & maskOf(Var.Size);
}

std::optional<uint64_t> BlockCheck::eval(Value V) {
  if (const auto Done = Memo.find(V); Done != Memo.end())
    return Done->second;
  const ValueNode N = Values.node(V);
  if (N.Size > 8)
    return std::nullopt;
  std::optional<uint64_t> Bits;
  switch (N.Kind) {
  case ValueKind::None:
    return std::nullopt;
  case ValueKind::Constant:
    Bits = Values.constantBits(V);
    break;
  case ValueKind::Stack:
    Bits = StackBase + static_cast<uint64_t>(Values.stackOffset(V));
    break;
  case ValueKind::Entry:
    if (N.B != Block)
      return std::nullopt;
    Bits = initial(N.A);
    break;
  case ValueKind::Load: {
    const std::optional<uint64_t> Address = eval(N.A);
    if (!Address || N.Aux != 0)
      return std::nullopt;
    Bits = memoryRead(*Address, N.Size, N.B);
    break;
  }
  case ValueKind::Result: {
    const Statement &S = Body.Statements[N.A];
    if (S.Kind != StatementKind::Call)
      return std::nullopt;
    const uint32_t Cells[3] = {Registers.IntegerResult,
                               Registers.IntegerResultHigh,
                               Registers.FloatResult};
    if (N.B > 2 || Cells[N.B] == UINT32_MAX)
      return std::nullopt;
    Bits = havoc(N.A, Cells[N.B]);
    break;
  }
  case ValueKind::Clobbered:
    Bits = havoc(N.A, N.B);
    break;
  case ValueKind::Piece: {
    const std::optional<uint64_t> Old = eval(N.A), New = eval(N.B);
    if (!Old || !New)
      return std::nullopt;
    const uint64_t Mask = maskOf(Values.node(N.B).Size) << (N.C * 8);
    Bits = (*Old & ~Mask) | ((*New << (N.C * 8)) & Mask);
    break;
  }
  case ValueKind::Operation: {
    // The emulator computes the operation from constant inputs.
    LowOp Op;
    Op.Opcode = N.Opcode;
    Op.Output = NdVar::tmp(0x20000, N.Size);
    for (Value Operand : {N.A, N.B, N.C}) {
      if (Operand == NoValue)
        continue;
      const std::optional<uint64_t> In = eval(Operand);
      if (!In)
        return std::nullopt;
      Op.addInput(NdVar::cst(*In, Values.node(Operand).Size));
    }
    Calculator.reset();
    if (!Calculator.step(Op))
      return std::nullopt;
    Bits = Calculator.getRegister(0x20000);
    break;
  }
  }
  if (!Bits)
    return std::nullopt;
  *Bits &= maskOf(N.Size);
  Memo[V] = *Bits;
  return Bits;
}

bool BlockCheck::prepareLoad(const LowOp &Op) {
  // Give the emulator the initial bytes of what it is about to read, where
  // the image holds none and nothing wrote them.
  const std::optional<uint64_t> Address = operand(Op.Inputs[0]);
  if (!Address)
    return false;
  for (unsigned I = 0; I < Op.Output.Size; ++I) {
    const uint64_t At = *Address + I;
    if (Written.count(At) || Seeded.count(At))
      continue;
    if (const Segment *Seg = Image.getSegmentFor(At);
        Seg && At - Seg->VA < Seg->Data.size())
      continue;
    const uint8_t Byte = initialByte(At);
    LowOp Seed;
    Seed.Opcode = NdOp::STORE;
    Seed.addInput(NdVar::cst(At, 8));
    Seed.addInput(NdVar::cst(Byte, 1));
    if (!Emulator.step(Seed))
      return false;
    Seeded[At] = Byte;
  }
  return true;
}

std::string BlockCheck::run(uint32_t Id, uint64_t TheSeed, bool &Skip,
                            uint64_t &Compared) {
  Skip = false;
  Seed = TheSeed;
  Block = Id;
  Memo.clear();
  Known.clear();
  Written.clear();
  Seeded.clear();
  Emulator.reset();
  Emulator.clearSkips();
  // Even seeds draw register values from writable memory, so that reads
  // and writes through them are ones the emulator carries out.
  Pointers = WritableSpan >= MinPointerSpan && (Seed & 1) == 0;
  StackBase = Pointers ? (WritableBase + WritableSpan / 2) & ~uint64_t(15)
                       : (mix(Seed ^ 0x5555) & 0x00007FFFFFFFF000ULL) |
                             0x100000000000ULL;
  const auto SkipFor = [&](std::string Why) {
    Skip = true;
    return Why;
  };

  const fast::Block &G = Graph.Blocks[Id];
  const BlockBody &B = Body.Blocks[Id];
  for (const CellValue &Fact : Body.known(B)) {
    const std::optional<uint64_t> Bits = eval(Fact.V);
    if (!Bits)
      return SkipFor("an entry fact is not a scalar");
    Known[Fact.Cell] = *Bits;
  }
  auto Start = [&](uint32_t Cell) {
    if (const auto Fact = Known.find(Cell); Fact != Known.end())
      return Fact->second;
    return initial(Cell);
  };

  // Every register the block's operations name starts with a value.
  for (uint32_t I = G.First; I != G.First + G.Count; ++I) {
    const ExploredInstruction &Insn = Function.Instructions[I];
    for (uint32_t K = Insn.First; K != Insn.First + Insn.Count; ++K) {
      const LowOp &Op = Function.Ops[K];
      auto Seen = [&](const NdVar &Var) {
        if (!Var.isReg())
          return true;
        uint32_t Cell = 0;
        unsigned Within = 0;
        if (!Registers.locate(Var.Offset, Cell, Within) || Within != 0 ||
            Var.Size > Registers.cellBytes(Cell))
          return false;
        Emulator.setRegister(Registers.cellOffset(Cell), Start(Cell));
        return true;
      };
      if (!Seen(Op.Output))
        return SkipFor("a register view the emulator does not alias");
      for (uint8_t J = 0; J < Op.NumInputs; ++J)
        if (!Seen(Op.Inputs[J]))
          return SkipFor("a register view the emulator does not alias");
    }
  }
  for (uint32_t Cell : Registers.IntegerArguments)
    Emulator.setRegister(Registers.cellOffset(Cell), Start(Cell));
  Emulator.setRegister(Registers.cellOffset(Registers.StackPointer),
                       Start(Registers.StackPointer));
  // The slot the convention keeps the module register in holds what the
  // route knows it to hold where the block starts.
  if (Registers.ModuleSave != UINT32_MAX)
    if (const auto Kept = Known.find(Registers.ModuleSave);
        Kept != Known.end()) {
      const unsigned Width = Registers.cellBytes(Registers.ModuleSave);
      const uint64_t At = Start(Registers.StackPointer) +
                          static_cast<uint64_t>(Registers.ModuleSaveOffset);
      LowOp Slot;
      Slot.Opcode = NdOp::STORE;
      Slot.addInput(NdVar::cst(At, 8));
      Slot.addInput(NdVar::cst(Kept->second, static_cast<uint16_t>(Width)));
      if (!Emulator.step(Slot))
        return SkipFor("a write the emulator does not carry out");
      for (unsigned I = 0; I < Width; ++I)
        Seeded[At + I] = static_cast<uint8_t>(
            Kept->second >>
            (8 * (archLittleEndian(Image.Arch) ? I : Width - 1 - I)));
    }

  const llvm::ArrayRef<Statement> Statements = Body.statements(B);
  size_t Next = 0;
  auto Compare = [&](Value V, std::optional<uint64_t> Held, const char *What,
                     va_t At) {
    if (V == NoValue || !Held)
      return;
    const std::optional<uint64_t> Derived = eval(V);
    if (!Derived)
      return;
    ++Compared;
    if ((*Derived ^ *Held) & maskOf(Values.node(V).Size))
      if (Trouble.empty())
        Trouble = std::string(What) + " at 0x" + llvm::utohexstr(At) +
                  ": the route derives 0x" + llvm::utohexstr(*Derived) +
                  ", the emulator holds 0x" +
                  llvm::utohexstr(*Held & maskOf(Values.node(V).Size));
  };
  auto Snapshot = [&](const Statement &S, va_t At) {
    const llvm::ArrayRef<Value> Operands = Body.operands(S);
    for (unsigned K = 0; K < Registers.IntegerArguments.size(); ++K)
      Compare(Operands[K],
              Emulator.getRegister(
                  Registers.cellOffset(Registers.IntegerArguments[K])),
              "an argument register", At);
  };
  Trouble.clear();

  for (uint32_t I = G.First; I != G.First + G.Count; ++I) {
    const ExploredInstruction &Insn = Function.Instructions[I];
    for (uint32_t K = Insn.First; K != Insn.First + Insn.Count; ++K) {
      const LowOp &Op = Function.Ops[K];
      switch (Op.Opcode) {
      case NdOp::INTRINSIC:
        // A check the route leaves out for this machine: the emulator
        // carries it out, and a trial it fails in compares nothing.
        if (Registers.LeavesOutCheck && Op.NumInputs >= 1 &&
            Op.Inputs[0].isConst() &&
            Registers.LeavesOutCheck(Op.Inputs[0].Offset)) {
          if (!Emulator.step(Op))
            return SkipFor("a check the text leaves out fails");
          break;
        }
        [[fallthrough]];
      case NdOp::ATOMIC_XCHG:
      case NdOp::ATOMIC_ADD:
      case NdOp::ATOMIC_CMPXCHG:
        return SkipFor("an intrinsic or atomic operation");
      case NdOp::LOAD:
        if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
          return SkipFor("a segment-relative read");
        if (!prepareLoad(Op) || !Emulator.step(Op))
          return SkipFor("a read the emulator does not carry out");
        break;
      case NdOp::STORE: {
        if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
          return SkipFor("a segment-relative write");
        if (Next >= Statements.size() ||
            Statements[Next].Kind != StatementKind::Store)
          return "the route has no store for the one at 0x" +
                 llvm::utohexstr(Insn.Address);
        const Statement &S = Statements[Next++];
        const std::optional<uint64_t> Address = operand(Op.Inputs[0]);
        const std::optional<uint64_t> Stored = operand(Op.Inputs[1]);
        Compare(S.A, Address, "a store's address", Insn.Address);
        Compare(S.B, Stored, "a stored value", Insn.Address);
        if (!Address || !Stored)
          return SkipFor("a store of something the emulator cannot show");
        for (unsigned Byte = 0; Byte < Op.Inputs[1].Size; ++Byte)
          Written[*Address + Byte].emplace_back(
              S.Order,
              static_cast<uint8_t>(*Stored >>
                                   (8 * (archLittleEndian(Image.Arch)
                                             ? Byte
                                             : Op.Inputs[1].Size - 1 - Byte))));
        if (!Emulator.step(Op))
          return SkipFor("a write the emulator does not carry out");
        break;
      }
      case NdOp::COND_BR: {
        if (Next >= Statements.size() ||
            Statements[Next].Kind != StatementKind::Branch)
          return "the route has no branch for the one at 0x" +
                 llvm::utohexstr(Insn.Address);
        const Statement &S = Statements[Next++];
        const std::optional<uint64_t> Taken = operand(Op.Inputs[1]);
        Compare(S.A,
                Taken ? std::optional<uint64_t>(*Taken != 0) : std::nullopt,
                "a branch condition", Insn.Address);
        break;
      }
      case NdOp::CALL:
      case NdOp::INDIR_CALL:
      case NdOp::INDIR_BR: {
        if (Next >= Statements.size() ||
            (Statements[Next].Kind != StatementKind::Call &&
             Statements[Next].Kind != StatementKind::ComputedJump))
          return "the route has no transfer for the one at 0x" +
                 llvm::utohexstr(Insn.Address);
        const uint32_t Index = B.FirstStatement + static_cast<uint32_t>(Next);
        const Statement &S = Statements[Next++];
        if (S.A != NoValue)
          Compare(S.A, operand(Op.Inputs[0]), "a computed destination",
                  Insn.Address);
        Snapshot(S, Insn.Address);
        if (Op.Opcode == NdOp::INDIR_BR)
          break;
        // The callee leaves anything in the registers a call does not keep.
        // What the image says of a callee that returns with the module
        // register as it found it is taken as the route takes it.
        for (uint32_t Cell = 0; Cell < Registers.CellCount; ++Cell)
          if (!Registers.CallPreserved[Cell] &&
              !(Insn.KeepsModule && Op.Opcode == NdOp::CALL &&
                Cell == Registers.ModuleRegister) &&
              Emulator.getRegister(Registers.cellOffset(Cell)))
            Emulator.setRegister(Registers.cellOffset(Cell),
                                 havoc(Index, Cell));
        for (uint32_t Cell :
             {Registers.IntegerResult, Registers.IntegerResultHigh})
          if (Cell != UINT32_MAX)
            Emulator.setRegister(Registers.cellOffset(Cell),
                                 havoc(Index, Cell));
        break;
      }
      case NdOp::BRANCH:
        if (Next < Statements.size() &&
            Statements[Next].Kind == StatementKind::TailCall)
          Snapshot(Statements[Next++], Insn.Address);
        break;
      case NdOp::RETURN:
        if (Next < Statements.size() &&
            Statements[Next].Kind == StatementKind::Return) {
          const Statement &S = Statements[Next++];
          Compare(Body.operands(S)[0],
                  Emulator.getRegister(
                      Registers.cellOffset(Registers.IntegerResult)),
                  "the result register at a return", Insn.Address);
        }
        break;
      case NdOp::NOP:
        break;
      default:
        if (Op.Output.Size > 8)
          return SkipFor("a value wider than eight bytes");
        if (!Emulator.step(Op))
          return SkipFor(std::string("the emulator does not carry out ") +
                         ndOpName(Op.Opcode));
        break;
      }
      if (Emulator.skips().any())
        return SkipFor("an operation the emulator approximates");
    }
  }

  const va_t End = Function.Instructions[G.First + G.Count - 1].Address;
  for (const CellValue &Out : Body.outs(B)) {
    if (Out.Cell == Registers.ModuleSave) {
      // No register of the machine: the slot of the frame it stands for.
      const std::optional<uint64_t> Top =
          Emulator.getRegister(Registers.cellOffset(Registers.StackPointer));
      if (!Top || !Values.isConstant(Out.V))
        continue;
      LowOp Slot;
      Slot.Opcode = NdOp::LOAD;
      Slot.Output = NdVar::tmp(
          UINT64_C(0x7FFFFE00),
          static_cast<uint16_t>(Registers.cellBytes(Registers.ModuleSave)));
      Slot.addInput(NdVar::cst(
          *Top + static_cast<uint64_t>(Registers.ModuleSaveOffset), 8));
      if (prepareLoad(Slot) && Emulator.step(Slot))
        Compare(Out.V, operand(Slot.Output),
                "the slot the module register is kept in where the block ends",
                End);
      continue;
    }
    if (Registers.cellBytes(Out.Cell) > 8 || !Flow.liveOut(Id, Out.Cell))
      continue;
    if (Out.Cell < 64 && Registers.TruthValued[Out.Cell] &&
        !((FlagsLiveOut[Id] >> Out.Cell) & 1))
      continue;
    const std::string What = "the register at offset " +
                             std::to_string(Registers.cellOffset(Out.Cell)) +
                             " where the block ends";
    Compare(Out.V, Emulator.getRegister(Registers.cellOffset(Out.Cell)),
            What.c_str(), End);
  }
  return Trouble;
}

int fail(llvm::StringRef Message) {
  llvm::errs() << "neverd-fast-check: " << Message << '\n';
  return 1;
}

int run() {
  auto Loaded = loadBinary(Input.getValue());
  if (!Loaded)
    return fail(llvm::toString(Loaded.takeError()));
  BinaryImage &Image = *Loaded;
  if (const std::optional<std::string> Why = fastDecompileRefusal(Image))
    return fail(*Why);
  Decoder Detecting;
  if (!Detecting.init(Image))
    return fail("no decoder for the image");
  const std::vector<std::pair<va_t, std::string>> Functions =
      FuncDetector().detect(Image, Detecting);
  std::vector<va_t> Entries;
  for (const auto &[Entry, Name] : Functions)
    Entries.push_back(Entry);
  llvm::sort(Entries);
  Entries.erase(std::unique(Entries.begin(), Entries.end()), Entries.end());

  uint64_t Wanted = 0;
  if (!Only.empty() && llvm::StringRef(Only).getAsInteger(16, Wanted))
    return fail("--only takes a hexadecimal address");

  if (!WalkFile.empty()) {
    std::error_code Failure;
    llvm::raw_fd_ostream Out(WalkFile.getValue(), Failure);
    if (Failure)
      return fail("cannot write " + WalkFile.getValue() + ": " +
                  Failure.message());
    if (llvm::Error Problem = fastWalk(Image, Functions, Out))
      return fail(llvm::toString(std::move(Problem)));
    return 0;
  }

  const ExecutableCodeOwnerIndex Owners(Image);
  const libc::NoReturnTargetIndex NoReturn(Image);
  const RegisterModel Registers = registerModel(Image);
  FunctionExplorer Explorer(Image, Entries, Owners, NoReturn);
  Explorer.setReturnPops(Registers.ReturnPops, Registers.TakesNextAddress,
                         Registers.ReturnsCallAddress);
  Explorer.setResolver(Registers.ResolveTarget, Registers.ModuleRegisterAt,
                       Registers.StackRegisterAt, Registers.ModuleSaveOffset,
                       Registers.ModuleSave != UINT32_MAX
                           ? Registers.cellBytes(Registers.ModuleSave)
                           : 0);
  Explorer.setWalk(Registers.ModeByAddress, Registers.GuardsInstructions,
                   Registers.InstructionFollowers, Registers.GuardFlags,
                   Registers.GuardFlagsEnd, Registers.IllegalInstruction);
  ExploredFunction Function;
  FunctionGraph Graph;
  ValueGraph Values;
  BlockEvaluator Evaluator(Registers, Values);
  // The constants a machine keeps among its code are read as the route
  // reads them.
  const std::vector<va_t> RelocatedAt = Registers.ReadsLiteralsAmongCode
                                            ? relocatedAddresses(Image)
                                            : std::vector<va_t>();
  if (Registers.ReadsLiteralsAmongCode)
    Evaluator.setLiterals(&Image, RelocatedAt);
  if (Registers.ModuleAddress || Registers.LinkageSlot)
    Evaluator.setModuleImage(&Image, Registers.SharedModuleAddress
                                         ? Registers.SharedModuleAddress(Image)
                                         : std::nullopt);
  FunctionBody Body;
  Counts Total;
  uint64_t Evaluated = 0, Refused = 0;
  unsigned Reported = 0;
  for (va_t Entry : Entries) {
    if (!Only.empty() && Entry != Wanted)
      continue;
    Explorer.explore(Entry, Function);
    std::string Why = Function.Refusal;
    // What a call comes back to could not be read: the route reads on
    // only where the function's values show the call to stay away, which
    // this check does not follow.
    if (Why.empty() && Function.Unread != InvalidVA)
      Why = Function.UnreadWhy;
    if (ShowOps && !Only.empty()) {
      const auto Operand = [](const NdVar &Var) {
        return (Var.isConst() ? "cst:0x"
                : Var.isReg() ? "reg:0x"
                              : "tmp:0x") +
               llvm::utohexstr(Var.Offset) + ":" + std::to_string(Var.Size);
      };
      for (const ExploredInstruction &Insn : Function.Instructions)
        for (uint32_t I = Insn.First; I != Insn.First + Insn.Count; ++I) {
          const LowOp &Op = Function.Ops[I];
          llvm::outs() << "0x" << llvm::utohexstr(Insn.Address) << "  "
                       << ndOpName(Op.Opcode);
          if (Op.Output.Size)
            llvm::outs() << ' ' << Operand(Op.Output) << " <-";
          for (uint8_t K = 0; K < Op.NumInputs; ++K)
            llvm::outs() << ' ' << Operand(Op.Inputs[K]);
          llvm::outs() << '\n';
        }
      if (!Why.empty())
        llvm::outs() << "refused: " << Why << '\n';
    }
    if (Why.empty()) {
      Graph.build(Function, {});
      Evaluator.evaluate(Function, Graph, nullptr, Body, Why);
    }
    if (!Why.empty()) {
      ++Refused;
      continue;
    }
    ++Evaluated;
    FunctionFlow Flow(Registers, Values);
    Flow.analyze(Graph, Body, nullptr);
    BlockCheck Check(Image, Registers, Values, Function, Graph, Body, Flow);
    for (uint32_t Id : Graph.Order) {
      ++Total.Blocks;
      bool AnyChecked = false;
      for (unsigned Trial = 0; Trial < Trials; ++Trial) {
        bool Skip = false;
        uint64_t Compared = 0;
        const std::string Result = Check.run(
            Id,
            (mix(Entry ^ (uint64_t(Id) << 24) ^ Trial) & ~uint64_t(1)) |
                (Trial & 1),
            Skip, Compared);
        Total.Values += Compared;
        if (Skip) {
          if (Trial + 1 == Trials && !AnyChecked)
            ++Total.SkipReasons[Result];
          continue;
        }
        AnyChecked = true;
        if (!Result.empty()) {
          ++Total.Mismatches;
          if (Reported++ < MaxReports)
            llvm::outs()
                << "MISMATCH function 0x" << llvm::utohexstr(Entry)
                << " block 0x"
                << llvm::utohexstr(
                       Function.Instructions[Graph.Blocks[Id].First].Address)
                << ": " << Result << '\n';
          break;
        }
      }
      if (AnyChecked)
        ++Total.Checked;
      else
        ++Total.Skipped;
    }
  }
  llvm::outs() << "functions evaluated " << Evaluated << ", refused " << Refused
               << "; blocks " << Total.Blocks << ", checked " << Total.Checked
               << ", skipped " << Total.Skipped << "; values compared "
               << Total.Values << "; mismatching blocks " << Total.Mismatches
               << '\n';
  for (const auto &[Why, Count] : Total.SkipReasons)
    llvm::outs() << "  skipped " << Count << ": " << Why << '\n';
  return Total.Mismatches ? 2 : 0;
}

} // namespace

int main(int Argc, char **Argv) {
  llvm::cl::ParseCommandLineOptions(
      Argc, Argv, "Check fast decompile values against the LowIR emulator\n");
  return run();
}

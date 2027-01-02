//===- FastEvaluate.cpp - Block evaluation for the fast route -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The fast route's evaluation of lifted operations into values and
/// statements.
///
//===----------------------------------------------------------------------===//

#include "FastEvaluate.h"

#include "FastImageBytes.h"
#include "FastImageNames.h"
#include "FastOperation.h"
#include "FastPrototype.h"
#include "FastVectors.h"
#include "PowerPC/FastPowerPCLinkage.h"

#include "neverd/ArchSupport.h"
#include "neverd/fast/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/intrinsics/ARM/ARM7Memory.h"
#include "neverd/ir/intrinsics/IntrinsicValueEffects.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/ARM7Address.h"
#include "neverd/ir/low/GuardedZeroSelect.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/low/LowIntrinsicOutputs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/COFFStackProbe.h"
#include "neverd/loader/ReadOnlyBytes.h"
#include "neverd/loader/X86LinuxPatchSites.h"
#include "neverd/support/GraphCycles.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/bit.h"
#include "llvm/Support/Compiler.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/KnownBits.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iterator>
#include <limits>
#include <optional>
#include <utility>

using namespace neverd;
using namespace neverd::fast;

namespace {

std::string hex(va_t Address) { return "0x" + llvm::utohexstr(Address); }

// A bit scan keeps its old destination only on zero. Test the evaluated
// source: a private spill and reload can still name the exact incoming
// value, while a partial write or an intervening call can change it.
bool excludesScanZero(const ExploredFunction &F, const FunctionGraph &G,
                      const RegisterModel &Registers, const ValueGraph &Values,
                      uint32_t Current, Value Condition) {
  const Block &B = G.Blocks[Current];
  if (Current == G.Entry || B.ExceptionEntry || B.PredCount != 1 ||
      !Values.isOperation(Condition, NdOp::INT_EQUAL))
    return false;
  const auto &Test = Values.node(Condition);
  const Value Tested = Values.asConstant(Test.B) == 0   ? Test.A
                       : Values.asConstant(Test.A) == 0 ? Test.B
                                                        : NoValue;
  if (Tested == NoValue)
    return false;
  const auto &Source = Values.node(Tested);
  if (Source.Kind != ValueKind::Entry || Source.B != Current)
    return false;
  const Block &Pred = G.Blocks[G.preds(B).front()];
  if (Pred.Count < 2 || Pred.Taken == Pred.Next || Pred.CaseCount)
    return false;
  const auto &Jump = F.Instructions[Pred.First + Pred.Count - 1];
  const auto &Compare = F.Instructions[Pred.First + Pred.Count - 2];
  if (Jump.Leaves != Transfer::ConditionalJump || Jump.Gap || Compare.Gap)
    return false;
  // Replay only the comparison and branch. Bind their occurrence operands
  // without editing shared instruction templates.
  std::vector<LowOp> Ops;
  Ops.reserve(Compare.Count + Jump.Count);
  for (const auto *I : {&Compare, &Jump})
    for (const auto &Op : F.Ops[*I])
      Ops.push_back(F.Ops.expand(*I, Op));
  const auto Reg = guardedNonzeroRegister(Ops, Pred.Taken == Current);
  uint32_t Cell = 0;
  unsigned Within = 0;
  return Reg && Registers.locate(Reg->Offset, Cell, Within) &&
         Cell == Source.A && Within + Reg->Size <= Source.Size;
}

/// Whether an operation only computes a value from its inputs.
constexpr bool computesValue(NdOp Opcode) {
  switch (Opcode) {
  case NdOp::LOAD:
  case NdOp::STORE:
  case NdOp::ATOMIC_XCHG:
  case NdOp::ATOMIC_ADD:
  case NdOp::ATOMIC_CMPXCHG:
  case NdOp::BRANCH:
  case NdOp::COND_BR:
  case NdOp::INDIR_BR:
  case NdOp::CALL:
  case NdOp::INDIR_CALL:
  case NdOp::RETURN:
  case NdOp::NOP:
  case NdOp::INTRINSIC:
  case NdOp::_COUNT:
    return false;
  default:
    return true;
  }
}

bool isPure(NdOp Opcode) {
  static constexpr auto Pure = [] {
    std::array<bool, UINT8_MAX + 1> Flags{};
    for (size_t I = 0; I < Flags.size(); ++I)
      Flags[I] = computesValue(static_cast<NdOp>(I));
    return Flags;
  }();
  return Pure[static_cast<uint8_t>(Opcode)];
}

} // namespace

BlockEvaluator::BlockEvaluator(const RegisterModel &Registers,
                               ValueGraph &Graph)
    : Registers(Registers), Values(Graph), Cells(Registers.CellCount),
      ArgumentPosition(Registers.CellCount, 0),
      ResultPlace(Registers.CellCount, NoResult) {
  TouchedBits.assign((Registers.CellCount + 63) / 64, 0);
  EntryFacts.resize(Registers.CellCount);
  Values.setAddressBytes(Registers.AddressBytes, Registers.SignedPointerBytes);
  Values.setLittleEndian(Registers.LittleEndian);
  Values.setStackWindow(Registers.StackWindowBase, Registers.StackWindowBytes);
  uint8_t Position = 0;
  for (uint32_t Cell : Registers.IntegerArguments)
    ArgumentPosition[Cell] = ++Position;
  for (uint32_t Cell : Registers.FloatArguments)
    ArgumentPosition[Cell] = ++Position;
  for (unsigned K = 0; K < 3; ++K)
    if (const uint32_t Cell = resultCell(K); Cell < Registers.CellCount)
      ResultPlace[Cell] = static_cast<uint8_t>(K);
  for (uint32_t Cell = 0; Cell < 64 && Cell < Registers.CellCount; ++Cell)
    if (Registers.TruthValued[Cell]) {
      AllFlags |= uint64_t(1) << Cell;
      const uint64_t Begin = Registers.cellOffset(Cell);
      FlagBytesBegin = std::min(FlagBytesBegin, Begin);
      FlagBytesEnd = std::max(FlagBytesEnd, Begin + Registers.cellBytes(Cell));
      if (Registers.CallPreserved[Cell])
        KeptFlags |= uint64_t(1) << Cell;
    }
  for (uint32_t Cell = 0; Cell < 64 && Cell < Registers.CellCount; ++Cell)
    if (!Registers.CallPreserved[Cell])
      Unpreserved |= uint64_t(1) << Cell;
  for (uint32_t Cell : Registers.IntegerArguments)
    if (Cell < 64 && Cell != Registers.IntegerResult)
      OnlyArguments |= uint64_t(1) << Cell;
  OnlyArguments &= Unpreserved;
}

bool BlockEvaluator::fail(std::string Reason) {
  if (Refusal.empty())
    Refusal = std::move(Reason);
  return false;
}

bool BlockEvaluator::padValue(Value V) const {
  if (V == NoValue || FirstLandingPad == NoBlock)
    return false;
  const ValueNode &N = Values.node(V);
  return N.Kind == ValueKind::Entry && N.B == FirstLandingPad &&
         Registers.sharedAtLandingPads(N.A);
}

Value BlockEvaluator::heldFact(uint32_t Cell) {
  const CellState &S = Cells[Cell];
  // A call wrote it since: what that call left, which no edge carries.
  if (lostTick(Cell) > S.Stamp)
    return NoValue;
  Value V = NoValue;
  if (!S.Touched || S.V == NoValue) {
    if (const Value *Known = EntryFacts.find(Cell))
      V = *Known;
  } else if (S.Low == NoValue && S.Part == 0 &&
             Values.node(S.V).Size == Registers.cellBytes(Cell)) {
    V = S.V;
  }
  return V != NoValue && (Values.isConstant(V) || Values.isStackRelative(V))
             ? V
             : NoValue;
}

bool BlockEvaluator::coveredByLandingPad(va_t At) const {
  const auto &Code = Function->GuardedCode;
  const auto After =
      llvm::upper_bound(Code, At, [](va_t A, const std::pair<va_t, va_t> &R) {
        return A < R.first;
      });
  return After != Code.begin() && At < std::prev(After)->second;
}

void BlockEvaluator::keepAtThrowingCall(va_t At) {
  if (KeptCells.empty()) {
    for (uint32_t Cell = 0; Cell < Registers.CellCount; ++Cell)
      if (Registers.CallPreserved[Cell] && Cell != Registers.StackPointer)
        KeptCells.push_back(Cell);
    // The stack pointer last, which the unwinder sets apart from them.
    if (Registers.StackPointer < Registers.CellCount)
      KeptCells.push_back(Registers.StackPointer);
  }
  if (!ThrowingCalls.empty() && At < ThrowingCalls.back().At)
    ThrowingCallsSorted = false;
  ThrowingCalls.push_back({At, static_cast<uint32_t>(KeptValues.size())});
  for (uint32_t Cell : KeptCells) {
    Value V = heldFact(Cell);
    if (Cell == Registers.StackPointer && V != NoValue) {
      // It enters the pad where the call returns to, with the arguments
      // pushed for the call taken off as the frame's description says.
      const std::optional<uint64_t> Pushed = pushedArgumentBytes(At);
      V = !Pushed || !Values.isStackRelative(V)
              ? NoValue
              : Values.stack(Values.stackOffset(V) +
                                 static_cast<int64_t>(*Pushed),
                             Values.node(V).Size, Values.stackAfter(V));
    }
    KeptValues.push_back(V);
  }
}

std::optional<uint64_t> BlockEvaluator::pushedArgumentBytes(va_t At) const {
  if (!Function->PushedArgumentBytesKnown)
    return std::nullopt;
  const auto &Sizes = Function->PushedArgumentBytes;
  const auto After = llvm::upper_bound(
      Sizes, At, [](va_t A, const std::pair<va_t, uint64_t> &Size) {
        return A < Size.first;
      });
  return After == Sizes.begin() ? 0 : std::prev(After)->second;
}

void BlockEvaluator::enterLandingPad(va_t Pad) {
  // What each call the pad covers kept; nothing where one of them is not
  // read yet, where a range of the pad holds code but no call, as only a
  // fault of another instruction can raise from there, or where the
  // personality lets any instruction raise. A range holding no code the walk
  // reached raises from nowhere it knows of: code no path reaches, or code a
  // later pass reaches and evaluates this again with.
  if (!Function->LandingFromCallsOnly)
    return;
  if (!ThrowingCallsSorted) {
    llvm::stable_sort(ThrowingCalls,
                      [](const ThrowingCall &L, const ThrowingCall &R) {
                        return L.At < R.At;
                      });
    ThrowingCallsSorted = true;
  }
  const auto ByAt = [](const ThrowingCall &L, const ThrowingCall &R) {
    return L.At < R.At;
  };
  llvm::SmallVector<uint32_t, 8> Covered;
  const auto &Instructions = Function->Instructions;
  const auto Ranges = std::equal_range(
      Function->LandingRanges.begin(), Function->LandingRanges.end(),
      ExploredFunction::LandingRange{0, 0, Pad},
      [](const ExploredFunction::LandingRange &L,
         const ExploredFunction::LandingRange &R) { return L.Pad < R.Pad; });
  for (const ExploredFunction::LandingRange &Range :
       llvm::make_range(Ranges.first, Ranges.second)) {
    bool RangeCode = false, RangeCalls = false;
    for (auto It = llvm::lower_bound(Instructions, Range.Begin,
                                     [](const ExploredInstruction &I, va_t A) {
                                       return I.Address < A;
                                     });
         It != Instructions.end() && It->Address < Range.End; ++It) {
      RangeCode = true;
      if (!It->Calls)
        continue;
      const auto Kept =
          std::equal_range(ThrowingCalls.begin(), ThrowingCalls.end(),
                           ThrowingCall{It->Address, 0}, ByAt);
      if (Kept.first == Kept.second)
        return;
      for (const ThrowingCall &Call : llvm::make_range(Kept.first, Kept.second))
        Covered.push_back(Call.FirstKept);
      RangeCalls = true;
    }
    if (RangeCode && !RangeCalls)
      return;
  }
  if (Covered.empty())
    return;
  // As every edge into a block gives it, only a constant or an address of
  // the frame: another value another block computed the block cannot read
  // again where it starts.
  for (size_t K = 0; K < KeptCells.size(); ++K) {
    const Value V = KeptValues[Covered.front() + K];
    if (V != NoValue && llvm::all_of(Covered, [&](uint32_t First) {
          return KeptValues[First + K] == V;
        }))
      EntryFacts[KeptCells[K]] = V;
  }
}

Value BlockEvaluator::entryValue(uint32_t Cell) {
  if (const Value *Known = EntryFacts.find(Cell))
    return *Known;
  // A cell retains its first read until block exit. Retrying the
  // evaluation clears the graph before revisiting this block.
  return Values.entryOnFirstCellRead(Cell, Current, Registers.cellBytes(Cell));
}

LLVM_ATTRIBUTE_ALWAYS_INLINE void BlockEvaluator::settle(uint32_t Cell) {
  CellState &S = Cells[Cell];
  if (!S.Touched) {
    S.Touched = true;
    TouchedBits[Cell >> 6] |= uint64_t(1) << (Cell & 63);
  }
  if (const uint32_t Lost = lostTick(Cell); Lost > S.Stamp) {
    // A call wrote it since: a result where the convention returns one,
    // otherwise whatever the callee left.
    const unsigned Width = Registers.cellBytes(Cell);
    const uint32_t By = lostBy(Cell);
    const bool Integer =
        Cell == Registers.IntegerResult || Cell == Registers.IntegerResultHigh;
    if (Integer && Body->Statements[By].Kind == StatementKind::Call &&
        Body->Statements[By].Size == 2 * Width) {
      // A half of the one value of two registers the call returned: the
      // integer result cell holds the low half where the machine keeps the
      // low byte first and its convention puts no high half there.
      const bool Low = (Cell == Registers.IntegerResult) ==
                       Registers.resultCellHoldsLowHalf();
      S.V =
          Values.bytes(Values.result(By, 0, 2 * Width), Low ? 0 : Width, Width);
    } else if (Cell == Registers.IntegerResult) {
      S.V = Values.result(By, 0, Width);
    } else if (Cell == Registers.IntegerResultHigh &&
               !Body->Statements[By].OneResult) {
      S.V = Values.result(By, 1, Width);
      Body->HasSecondResults = true;
    } else if (Cell == Registers.FloatResult)
      S.V = Values.result(By, 2, Width);
    else
      S.V = Values.clobbered(By, Cell, Width);
    S.Part = 0;
    S.Low = NoValue;
    S.LowSize = 0;
    S.Stamp = Lost;
  } else if (S.V == NoValue) {
    S.V = entryValue(Cell);
    S.Part = 0;
  }
}

Value BlockEvaluator::cell(uint32_t Cell) {
  settle(Cell);
  CellState &S = Cells[Cell];
  const unsigned Width = Registers.cellBytes(Cell);
  Value Whole = S.Part == 0 && Values.node(S.V).Size == Width
                    ? S.V
                    : Values.bytes(S.V, S.Part * Width, Width);
  if (S.Low != NoValue) {
    Body->ReadsSecondResults |= Cell == Registers.IntegerResultHigh;
    Whole = Values.piece(Whole, S.Low, 0, S.Rest);
    S.V = Whole;
    S.Part = 0;
    S.Low = NoValue;
    S.LowSize = 0;
    S.Rest = ValueGraph::Whole;
  }
  return Whole;
}

LLVM_ATTRIBUTE_ALWAYS_INLINE void
BlockEvaluator::setCell(uint32_t Cell, Value V, unsigned Part) {
  CellState &S = Cells[Cell];
  if (!S.Touched) {
    S.Touched = true;
    TouchedBits[Cell >> 6] |= uint64_t(1) << (Cell & 63);
  }
  S.V = V;
  S.Part = static_cast<uint8_t>(Part);
  S.Low = NoValue;
  S.LowSize = 0;
  S.Rest = ValueGraph::Whole;
  S.Stamp = ++Tick;
}

uint8_t BlockEvaluator::restOf(uint32_t Cell) const {
  const CellState &S = Cells[Cell];
  if (S.Stamp <= lostTick(Cell))
    return ValueGraph::LowOnly;
  // An earlier write of the low bytes says it of this one too.
  if (S.Low != NoValue)
    return S.Rest;
  if (const ValueNode &N = Values.node(S.V);
      S.Part == 0 && N.Kind == ValueKind::Piece)
    return N.Aux;
  bool Read = false;
  if (ResultPlace[Cell] == 0)
    Read = (ResultUses[0] & ResultReadSince) && ResultReader != Instruction;
  if (const uint8_t Position = ArgumentPosition[Cell]; Position != 0)
    Read |= ((ReadSinceWritten >> (Position - 1)) & 1) &&
            FirstReader[Position - 1] != Instruction;
  return Read ? ValueGraph::LowOnly : ValueGraph::Whole;
}

bool BlockEvaluator::changesInPlace(uint32_t Cell, Value New) {
  const ValueNode N = Values.node(New);
  if (N.Kind != ValueKind::Operation)
    return false;
  // A compiler works on the low byte of a wider value where the operation
  // leaves the rest alone; a sum would lose its carry.
  switch (N.Opcode) {
  case NdOp::INT_AND:
  case NdOp::INT_OR:
  case NdOp::INT_XOR:
  case NdOp::INT_NOT:
    break;
  default:
    return false;
  }
  const Value Held = cell(Cell);
  if (Values.lowOnly(Held) != NoValue)
    return false;
  const Value Old = Values.bytes(Held, 0, N.Size);
  return !Values.isConstant(Old) && (N.A == Old || N.B == Old);
}

bool BlockEvaluator::startsAnother(va_t Address) const {
  if (Address == Function->Entry || !isAddressKey(Address))
    return false;
  return ImportSlots &&
         (ImportSlots->Functions.count(Address) ||
          std::binary_search(ImportSlots->Bound.ImportStubs.begin(),
                             ImportSlots->Bound.ImportStubs.end(), Address));
}

std::optional<va_t> BlockEvaluator::functionHeldAt(va_t Slot,
                                                   unsigned Bytes) const {
  if (!FixedImage || !ImportSlots || ImportSlots->importAt(Slot))
    return std::nullopt;
  if (Registers.SignedPointerBytes && (Bytes != Registers.SignedPointerBytes ||
                                       Bytes != FixedImage->getPointerSize()))
    return std::nullopt;
  std::optional<uint64_t> Held = objectCodePointer(*FixedImage, Slot);
  if (!Held)
    Held = settledAddress(*FixedImage, ImportSlots->RelocatedAt,
                          ImportSlots->RelativeAt, Slot, Bytes);
  if (!Held)
    return std::nullopt;
  const va_t Entry = *Held & ~Registers.JumpClears;
  return isAddressKey(Entry) && ImportSlots->Functions.count(Entry)
             ? std::optional(Entry)
             : std::nullopt;
}

uint8_t BlockEvaluator::resultBytesRead(unsigned Bytes) const {
  if (Bytes > sizeof(int32_t) && Registers.widensResults())
    return 0;
  // A sum computed as an address, for its low bytes alone, reads whole
  // registers. The one low byte is what a parity flag is of.
  for (const WalkOp &Op : CurrentOps)
    if (Op.Opcode == NdOp::SUBBYTES && Op.Inputs[0].isTemp() &&
        Op.Inputs[0].Size == Bytes && Op.Output.Size > 1 &&
        Op.Inputs[1].isConst() && Op.Inputs[1].Offset == 0)
      Bytes = std::min<unsigned>(Bytes, Op.Output.Size);
  return static_cast<uint8_t>(std::min(Bytes, 8u));
}

bool BlockEvaluator::onlyCopies() const {
  return llvm::all_of(CurrentOps, [&](const WalkOp &Op) {
    if ((Op.Opcode != NdOp::COPY && Op.Opcode != NdOp::INT_ZEXT &&
         Op.Opcode != NdOp::INT_SEXT && Op.Opcode != NdOp::SUBBYTES) ||
        Op.Elements != 0)
      return false;
    uint32_t Cell = 0;
    unsigned Within = 0;
    return !Op.Output.isReg() ||
           (Registers.locate(Op.Output.Offset, Cell, Within) &&
            Registers.isGeneral(Cell));
  });
}

void BlockEvaluator::noteResultRead(uint8_t K, uint32_t Cell, unsigned Bytes) {
  uint8_t &Use = ResultUses[K];
  if (K != 1) {
    if (BeforeRead.Instruction != Instruction)
      BeforeRead = {.Instruction = Instruction,
                    .Reader = ResultReader,
                    .Uses = Use,
                    .Place = K};
    ++BeforeRead.Reads;
  }
  if (!(Use & (ResultWritten | ResultLeftByCall))) {
    Use |= ResultReadFirst;
  } else if (!(Use & ResultWritten) || ResultWriter[K] != Instruction) {
    if (K == 0) {
      if (!(Use & ResultReadSince))
        ResultReader = Instruction;
      if (!(Use & ResultTakenSince) && !onlyCopies())
        Use |= ResultTakenSince;
    }
    Use |= ResultReadSince;
  }
  if (Use & ResultPastCall)
    Use |= ResultReadPastCall;
  // An instruction reads an integer result a call left.
  const uint32_t Lost = K != 1 ? lostTick(Cell) : 0;
  if (Lost == 0 || (Cells[Cell].Touched && Cells[Cell].Stamp > Lost))
    return;
  Statement &Call = Body->Statements[lostBy(Cell)];
  if (Call.Kind != StatementKind::Call)
    return;
  if (BeforeRead.Call == NoStatement) {
    BeforeRead.Call = lostBy(Cell);
    BeforeRead.CallRead = K == 0 ? Call.ResultRead : Call.SecondRead;
    BeforeRead.CallBytes = Call.ResultBytes;
  }
  if (K != 0) {
    Call.SecondRead = !Call.OneResult;
    Body->ReadsSecondResults |= Call.SecondRead;
    return;
  }
  Call.ResultRead = true;
  if (Bytes > Call.ResultBytes)
    Call.ResultBytes =
        std::max<uint8_t>(Call.ResultBytes, resultBytesRead(Bytes));
}

LLVM_ATTRIBUTE_ALWAYS_INLINE void BlockEvaluator::noteRead(uint32_t Cell,
                                                           unsigned Bytes) {
  if (Cell == Registers.ResultAddress && AddressWriter != Instruction)
    AddressRead = true;
  if (const uint8_t K = ResultPlace[Cell]; K != NoResult)
    noteResultRead(K, Cell, Bytes);
  const uint8_t Position = ArgumentPosition[Cell];
  if (Position == 0)
    return;
  const uint16_t Bit = uint16_t(1) << (Position - 1);
  ArgumentsTouched |= Bit;
  if (Registers.SharesArgumentPositions &&
      !((SinceCall.Set & Bit) && WrittenBy[Position - 1] == Instruction))
    (onlyTests() ? SinceCall.Tested : SinceCall.Used) |= Bit;
  // The instruction that writes a register may read it back to finish the
  // write.
  if (Cells[Cell].Stamp > lostTick(Cell) &&
      WrittenBy[Position - 1] != Instruction) {
    if (!(ReadSinceWritten & Bit))
      FirstReader[Position - 1] = Instruction;
    ReadSinceWritten |= Bit;
  }
}

void BlockEvaluator::forgetResultRead(uint8_t Place) {
  if (BeforeRead.Instruction != Instruction || BeforeRead.Reads != 1 ||
      BeforeRead.Place != Place)
    return;
  ResultUses[Place] = BeforeRead.Uses;
  ResultReader = BeforeRead.Reader;
  if (BeforeRead.Call == NoStatement)
    return;
  Statement &Call = Body->Statements[BeforeRead.Call];
  Call.ResultBytes = BeforeRead.CallBytes;
  if (Place == 0)
    Call.ResultRead = BeforeRead.CallRead;
  else
    Call.SecondRead = BeforeRead.CallRead;
}

void BlockEvaluator::forgetIdleRead(const WalkOp &Op, Value A, Value B,
                                    Value Made) {
  if (!Values.isConstant(Made))
    return;
  for (const auto &[Input, V] :
       {std::pair(&Op.Inputs[0], A), std::pair(&Op.Inputs[1], B)}) {
    uint32_t Cell = 0;
    unsigned Within = 0;
    if (Input->isReg() && !Values.isConstant(V) &&
        Registers.locate(Input->Offset, Cell, Within) &&
        ResultPlace[Cell] == BeforeRead.Place)
      forgetResultRead(BeforeRead.Place);
  }
}

LLVM_ATTRIBUTE_ALWAYS_INLINE void BlockEvaluator::noteWrite(uint32_t Cell) {
  if (Cell == Registers.ResultAddress) {
    AddressWriter = Instruction;
    AddressRead = false;
  }
  const bool Over = LeavesOver == Instruction && leavesOver(Cell);
  if (const uint8_t K = ResultPlace[Cell]; K != NoResult) {
    ResultUses[K] = (ResultUses[K] & ResultReadFirst) | ResultWritten |
                    (Over ? ResultLeftOver : 0);
    ResultWriter[K] = Instruction;
  }
  const uint8_t Position = ArgumentPosition[Cell];
  if (Position == 0)
    return;
  const uint16_t Bit = uint16_t(1) << (Position - 1);
  ArgumentsTouched |= Bit;
  WrittenBy[Position - 1] = Instruction;
  ReadSinceWritten &= ~Bit;
  LeftOver = Over ? LeftOver | Bit : LeftOver & ~Bit;
  SinceCall = ArgumentHistory{static_cast<uint8_t>(Bit), 0, 0}.after(SinceCall);
  // As if something had read it: nothing was set there.
  if (Over)
    SinceCall.Used |= static_cast<uint8_t>(Bit);
}

bool BlockEvaluator::movesStack() const {
  return llvm::any_of(CurrentOps, [&](const WalkOp &Op) {
    uint32_t Cell = 0;
    unsigned Within = 0;
    return Op.Output.isReg() && Op.Output.Size &&
           Registers.locate(Op.Output.Offset, Cell, Within) &&
           Cell == Registers.StackPointer;
  });
}

void BlockEvaluator::notePush(int64_t Offset, Value V) {
  const ValueNode &N = Values.node(V);
  uint32_t Leftover = UINT32_MAX;
  if (N.Kind == ValueKind::Clobbered)
    Leftover = N.B;
  else if (N.Kind == ValueKind::Entry && N.A < 64 &&
           !Registers.CallPreserved[N.A] &&
           (N.B == Graph->Entry ||
            (N.B == Current && !((writtenBefore(Current) >> N.A) & 1))))
    Leftover = N.A;
  Pushed.push_back(
      {Offset, static_cast<uint32_t>(Body->Statements.size() - 1), Leftover});
}

void BlockEvaluator::notePop(int64_t Offset) {
  // The room is the function's own, below what it was entered with.
  if (Offset >= 0)
    return;
  const auto Last = llvm::find_if(
      llvm::reverse(Pushed), [&](const Push &P) { return P.Offset == Offset; });
  uint32_t From = UINT32_MAX;
  if (Last != Pushed.rend()) {
    // A value it pushed is taken back as that, and so is a register pushed
    // only to be popped into another, with no call between the two.
    if (Last->Leftover == UINT32_MAX ||
        (Body->Statements[Last->Statement].Block == Current &&
         (LastCall == NoStatement || LastCall < Last->Statement)))
      return;
    From = Last->Leftover;
  }
  LeavesOver = Instruction;
  PutsBack = From;
}

bool BlockEvaluator::leavesOver(uint32_t Cell) const {
  // The register's own value again; or the first argument, which code
  // written by hand keeps so to return it.
  return Cell != PutsBack && !(Cell == Registers.IntegerResult &&
                               !Registers.IntegerArguments.empty() &&
                               PutsBack == Registers.IntegerArguments.front());
}

bool BlockEvaluator::onlyTests() {
  if (TestsAsked == Instruction)
    return OnlyTests;
  TestsAsked = Instruction;
  OnlyTests = llvm::none_of(CurrentOps, [&](const WalkOp &Op) {
    uint32_t Cell = 0;
    unsigned Within = 0;
    return Op.Opcode == NdOp::STORE || Op.Opcode == NdOp::CALL ||
           Op.Opcode == NdOp::INDIR_CALL || Op.Opcode == NdOp::INTRINSIC ||
           (Op.Output.isReg() &&
            !(Registers.locate(Op.Output.Offset, Cell, Within) &&
              Registers.TruthValued[Cell]));
  });
  return OnlyTests;
}

LLVM_ATTRIBUTE_ALWAYS_INLINE Value BlockEvaluator::read(const WalkVar &Var) {
  if (Var.isConst())
    return Values.constant(Var.Offset, Var.Size,
                           isAddressProvenance(Var.Provenance) ? 1 : 0);
  if (Var.isTemp()) {
    if (const auto V = Temps.get(Var.Offset)) {
      if (Values.node(*V).Size != Var.Size) {
        fail("a temporary is read at a width it was not written at");
        return NoValue;
      }
      return *V;
    }
    fail("a temporary is read before it is written");
    return NoValue;
  }
  return readRegister(Var);
}

Value BlockEvaluator::readRegister(const WalkVar &Var) {
  if (!Var.isReg()) {
    fail("an operand names memory directly");
    return NoValue;
  }
  uint32_t Cell = 0;
  unsigned Within = 0;
  if (!Registers.locate(Var.Offset, Cell, Within)) {
    fail("a register outside the register file is read");
    return NoValue;
  }
  const unsigned Width = Registers.cellBytes(Cell);
  if (Within + Var.Size <= Width && Var.Size)
    noteRead(Cell, Within + Var.Size);
  else
    for (unsigned K = 0; K * Width < Within + Var.Size; ++K)
      noteRead(Cell + K, Width);
  // A duplicated stack value can have moved to another slot. Only the
  // original top may come from the entry, and only for a proven consumer.
  if (StackNamed && Cell >= Registers.StackCellBegin &&
      Cell < Registers.StackCellEnd) {
    const ValueNode &Held = Values.node(cell(Cell));
    if ((Held.Kind == ValueKind::Entry && Held.B == Graph->Entry &&
         (!Function->TakesStackInput || Held.A != Registers.StackCellBegin)) ||
        Held.Kind == ValueKind::Clobbered) {
      fail(std::string("it reads ") + Registers.Unfollowed +
           " where it pushed nothing, at " + hex(InstructionAt));
      return NoValue;
    }
  }
  if (Within + Var.Size > Width && Registers.holdsVector(Cell)) {
    fail("more of a vector register is read than the function has of it");
    return NoValue;
  }
  if (Within + Var.Size <= Width) {
    settle(Cell);
    CellState &S = Cells[Cell];
    if (S.Low != NoValue && Within + Var.Size <= S.LowSize)
      return Values.bytes(S.Low, Within, Var.Size);
    if (S.Low != NoValue)
      return Values.bytes(cell(Cell), Within, Var.Size);
    if (Within == 0 && S.Part == 0 && Values.node(S.V).Size == Var.Size)
      return S.V;
    return Values.bytes(S.V, S.Part * Width + Within, Var.Size);
  }
  if (Within != 0 || Var.Size % Width != 0) {
    fail("a register read does not align with the register file's cells");
    return NoValue;
  }
  const unsigned Count = Var.Size / Width;
  // The cells of one value written whole read back as that value.
  bool Whole = true;
  for (unsigned K = 0; K < Count && Whole; ++K) {
    settle(Cell + K);
    const CellState &S = Cells[Cell + K];
    Whole = S.Low == NoValue && S.Part == K && S.V == Cells[Cell].V;
  }
  if (Whole && Values.node(Cells[Cell].V).Size == Var.Size)
    return Cells[Cell].V;
  // A register of more than two cells is two halves, each of them a register.
  if (Count > 2 && llvm::isPowerOf2_32(Count) && Registers.NamesElements) {
    llvm::SmallVector<Value, 8> Parts;
    for (unsigned K = 0; K < Count; ++K)
      Parts.push_back(cell(Cell + K));
    for (; Parts.size() > 1; Parts.truncate(Parts.size() / 2))
      for (size_t I = 0; I < Parts.size() / 2; ++I)
        Parts[I] = Values.joined(Parts[2 * I + 1], Parts[2 * I]);
    return Parts.front();
  }
  Value Joined = cell(Cell + Count - 1);
  for (unsigned K = Count - 1; K-- > 0;)
    Joined = Values.joined(Joined, cell(Cell + K));
  return Joined;
}

LLVM_ATTRIBUTE_ALWAYS_INLINE bool BlockEvaluator::write(const WalkVar &Var,
                                                        Value V) {
  if (V == NoValue)
    return false;
  if (Values.node(V).Size != Var.Size)
    return fail("an operation's result has another width than its output");
  if (Var.isTemp()) {
    Temps.set(Var.Offset, V);
    return true;
  }
  return writeRegister(Var, V);
}

bool BlockEvaluator::writeRegister(const WalkVar &Var, Value V) {
  if (!Var.isReg())
    return fail("an operation writes something other than a register");
  uint32_t Cell = 0;
  unsigned Within = 0;
  if (!Registers.locate(Var.Offset, Cell, Within))
    return fail("a register outside the register file is written");
  const unsigned Width = Registers.cellBytes(Cell);
  // Nothing of the function reads what a vector register has above its cell.
  if (Within + Var.Size > Width && Registers.holdsVector(Cell)) {
    if (Within != 0)
      return fail("a write runs past what the function has of a register");
    noteWrite(Cell);
    setCell(Cell, Values.bytes(V, 0, Width), 0);
    return true;
  }
  // A setcc of a register's low byte writes the whole register back, the
  // rest of it as it read it.
  Value Low = NoValue;
  uint8_t Rest = ValueGraph::Whole;
  if (Within == 0 && Var.Size < Width) {
    Rest = restOf(Cell);
    if (Rest == ValueGraph::LowOnly && Cells[Cell].Low == NoValue &&
        changesInPlace(Cell, V))
      Rest = ValueGraph::Whole;
  } else if (Within == 0 && Var.Size == Width &&
             Values.isOperation(V, NdOp::INT_OR)) {
    const CellState &S = Cells[Cell];
    Value Old = NoValue;
    if (S.V != NoValue && S.Part == 0 && S.Low == NoValue &&
        Values.lowBytesWritten(V, Old, Low) && Old == S.V) {
      Rest = restOf(Cell);
      if (const uint8_t K = ResultPlace[Cell]; K == 0 || K == 2)
        forgetResultRead(K);
    }
    if (Rest == ValueGraph::LowOnly)
      V = Values.piece(Old, Low, 0, Rest);
  }
  if (Within + Var.Size <= Width && Var.Size)
    noteWrite(Cell);
  else
    for (unsigned K = 0; K * Width < Within + Var.Size; ++K)
      noteWrite(Cell + K);
  // Another stack pointer has another slot for the module register.
  if (Cell == Registers.StackPointer && Registers.ModuleSave != UINT32_MAX &&
      !(Within == 0 && Var.Size == Width && V == cell(Cell)))
    setCell(Registers.ModuleSave,
            Values.entry(Registers.ModuleSave, Current,
                         Registers.cellBytes(Registers.ModuleSave)),
            0);
  if (Within == 0 && Var.Size == Width) {
    setCell(Cell, V, 0);
    return true;
  }
  if (Within == 0 && Var.Size % Width == 0) {
    for (unsigned K = 0; K < Var.Size / Width; ++K)
      setCell(Cell + K, V, K);
    return true;
  }
  if (Within + Var.Size > Width)
    return fail("a register write does not align with the register file's "
                "cells");
  CellState &S = Cells[Cell];
  if (Within == 0 && (S.Low == NoValue || S.LowSize <= Var.Size)) {
    // The low bytes alone: what the rest holds is read only if something
    // asks for it, which the widening write that usually follows never does.
    if (!S.Touched) {
      S.Touched = true;
      TouchedBits[Cell >> 6] |= uint64_t(1) << (Cell & 63);
    }
    if (lostTick(Cell) > S.Stamp)
      settle(Cell);
    S.Low = V;
    S.LowSize = static_cast<uint8_t>(Var.Size);
    S.Rest = Rest;
    S.Stamp = ++Tick;
    return true;
  }
  Body->ReadsSecondResults |= Cell == Registers.IntegerResultHigh;
  setCell(Cell, Values.piece(cell(Cell), V, Within), 0);
  return true;
}

bool BlockEvaluator::clearAbove(const WalkOp &Op, unsigned Kept) {
  uint32_t Cell = 0;
  unsigned Within = 0;
  if (!Registers.locate(Op.Output.Offset, Cell, Within) || Within)
    return false;
  const unsigned Width = Registers.cellBytes(Cell);
  if (Registers.holdsVector(Cell))
    return Width <= Kept;
  if (Kept % Width != 0 || Op.Output.Size % Width != 0)
    return false;
  const Value Zero = Values.constant(0, Width);
  for (unsigned K = Kept / Width; K < Op.Output.Size / Width; ++K) {
    noteWrite(Cell + K);
    setCell(Cell + K, Zero, 0);
  }
  return true;
}

/// The low word of an ABI pointer, plus a displacement, sign extended back
/// to a register. Keep the origin only for a stack or image address. An
/// arbitrary register can have significant high bits.
static Value signedAddress(ValueGraph &Values, Value Word, unsigned Width) {
  const unsigned Bytes = Values.node(Word).Size;
  int64_t By = 0;
  if (Values.isOperation(Word, NdOp::INT_ADD)) {
    const auto &Add = Values.node(Word);
    if (Add.B == NoValue || !Values.isConstant(Add.B) ||
        Values.node(Add.B).Aux != ValueGraph::NotAddress ||
        Values.node(Add.B).Size != Bytes)
      return NoValue;
    By = Values.signedConstant(Add.B);
    Word = Add.A;
  }
  if (Word == NoValue || !Values.isOperation(Word, NdOp::SUBBYTES))
    return NoValue;
  const auto &Part = Values.node(Word);
  if (Part.Size != Bytes || Values.asConstant(Part.B) != 0 ||
      Values.node(Part.A).Size != Width)
    return NoValue;
  const auto Base = Part.A;
  const unsigned Bits = Bytes * 8;
  if (Values.isStackRelative(Base)) {
    int64_t Offset;
    if (llvm::AddOverflow(Values.stackOffset(Base), By, Offset) ||
        !llvm::isIntN(Bits, Offset))
      return NoValue;
    return Values.stack(Offset, Width, Values.stackAfter(Base));
  }
  if (!Values.isConstant(Base) ||
      Values.node(Base).Aux != ValueGraph::IsAddress)
    return NoValue;
  const uint64_t Address = Values.constantBits(Base) + By;
  return Values.constant(llvm::SignExtend64(Address, Bits), Width,
                         ValueGraph::IsAddress);
}

struct PointerSlotRead {
  va_t Slot;
  uint32_t Order;
  unsigned Bytes;

  bool overlaps(va_t At, unsigned Size) const {
    // Either start lies in the other range. Compare distances modulo the
    // pointer width so n32's sign extension and a wrapping end are harmless.
    const auto Mask = llvm::maskTrailingOnes<uint64_t>(Bytes * 8);
    return ((At - Slot) & Mask) < Bytes || ((Slot - At) & Mask) < Size;
  }
};

/// A loaded pointer must have the ABI pointer width and reach the jump
/// with the promised extension.
static const ValueNode *pointerLoad(const ValueGraph &Values,
                                    const RegisterModel &Registers,
                                    Value Target) {
  unsigned Width = Registers.AddressBytes;
  if (Registers.SignedPointerBytes) {
    const auto &Extended = Values.node(Target);
    if (!Values.isOperation(Target, NdOp::INT_SEXT) || Extended.Size != Width)
      return nullptr;
    Target = Extended.A;
    Width = Registers.SignedPointerBytes;
  }
  const auto &Read = Values.node(Target);
  if (Read.Kind != ValueKind::Load || Read.Aux != 0 || Read.Size != Width)
    return nullptr;
  return &Read;
}

/// The ELF slot key is the narrow virtual address.
static std::optional<PointerSlotRead>
readPointerSlot(const ValueGraph &Values, const RegisterModel &Registers,
                Value Target) {
  const auto *Read = pointerLoad(Values, Registers, Target);
  if (!Read)
    return std::nullopt;
  const unsigned Width = Read->Size;
  const auto Slot = Values.asConstant(Read->A);
  if (!Slot)
    return std::nullopt;
  if (!Registers.SignedPointerBytes)
    return PointerSlotRead{*Slot, Read->B, Width};
  if (uint64_t(llvm::SignExtend64(*Slot, Width * 8)) != *Slot)
    return std::nullopt;
  return PointerSlotRead{*Slot & llvm::maskTrailingOnes<uint64_t>(Width * 8),
                         Read->B, Width};
}

// A call can use a pointer loaded on the incoming edges. Use the same
// reaching definitions when requesting a base proof and checking its result.
template <typename Predicate>
static bool everyIncomingTarget(const ValueGraph &Values,
                                const RegisterModel &Registers, Value Target,
                                const FunctionGraph &Graph,
                                const FunctionBody &Body, uint32_t BlockId,
                                Predicate Accept) {
  const ValueNode &N = Values.node(Target);
  if (N.Kind != ValueKind::Entry || N.A != Registers.EntryAddress ||
      N.B != BlockId || N.Size != Registers.AddressBytes)
    return false;
  const Block &B = Graph.Blocks[BlockId];
  if (BlockId == Graph.Entry || B.Joined || B.ExceptionEntry || B.LandingPad ||
      B.Dominator == NoBlock || !B.PredCount)
    return false;
  for (uint32_t Pred : Graph.preds(B)) {
    const BlockBody &P = Body.Blocks[Pred];
    if (Pred == BlockId || !P.Evaluated)
      return false;
    const auto Outs = Body.outs(P);
    const auto It = llvm::find_if(
        Outs, [&](const CellValue &Out) { return Out.Cell == N.A; });
    if (It == Outs.end())
      return false;
    if (!Accept(It->V, P))
      return false;
  }
  return true;
}

bool BlockEvaluator::mayReadAddressTable(const Statement &Call) const {
  if (!TableImage)
    return false;
  const auto NeedsBase = [&](Value V) {
    const auto *Read = pointerLoad(Values, Registers, V);
    return Read && Values.isOperation(Read->A, NdOp::INT_ADD) &&
           Values.isConstant(Values.node(Read->A).B);
  };
  if (NeedsBase(Call.A))
    return true;
  if (!isMIPS(TableImage->Arch) || !TableImage->isELF())
    return false;
  bool Missing = false;
  return everyIncomingTarget(
             Values, Registers, Call.A, *Graph, *Body, Call.Block,
             [&](Value V, const BlockBody &) {
               if (!NeedsBase(V))
                 return readPointerSlot(Values, Registers, V).has_value();
               Missing = true;
               return true;
             }) &&
         Missing;
}

/// A store in the frame or to disjoint image bytes cannot rebind the
/// import. Other writes, including one in the jump's delay slot, may do so.
static bool keepsImportRead(const ValueGraph &Values,
                            llvm::ArrayRef<Statement> Statements,
                            const PointerSlotRead &Read, uint32_t From) {
  for (const Statement &S : llvm::reverse(Statements)) {
    if (S.Order < From)
      break;
    if (!S.ChangesMemory)
      continue;
    if (S.Kind != StatementKind::Store || S.Space != 0 || !S.Size)
      return false;
    if (Values.isStackRelative(S.A))
      continue;
    const auto At = Values.asConstant(S.A);
    if (!At || Read.overlaps(*At, S.Size))
      return false;
  }
  return true;
}

/// MIPS can load t9 before a branch or in its delay slot. At a join the
/// loads have different memory orders even if every edge read the same slot.
static std::optional<va_t> importSlot(const ValueGraph &Values,
                                      const RegisterModel &Registers,
                                      Value Target, const FunctionGraph &Graph,
                                      const FunctionBody &Body, uint32_t Id,
                                      bool MIPS) {
  const Statement &Jump = Body.Statements[Id];
  const BlockBody &Here = Body.Blocks[Jump.Block];
  const auto Prefix = llvm::ArrayRef(Body.Statements)
                          .slice(Here.FirstStatement, Id - Here.FirstStatement);
  if (const auto Read = readPointerSlot(Values, Registers, Target)) {
    if (MIPS && Jump.Order != Read->Order &&
        !keepsImportRead(Values, Prefix, *Read, Read->Order))
      return std::nullopt;
    return Read->Slot;
  }
  if (!MIPS || Jump.Kind != StatementKind::Call)
    return std::nullopt;
  std::optional<va_t> Slot;
  const bool Same = everyIncomingTarget(
      Values, Registers, Target, Graph, Body, Jump.Block,
      [&](Value V, const BlockBody &P) {
        const auto Read = readPointerSlot(Values, Registers, V);
        if (!Read || (Slot && *Slot != Read->Slot) ||
            (!Slot && !keepsImportRead(Values, Prefix, *Read, 0)) ||
            (Read->Order != P.OrderOut &&
             !keepsImportRead(Values, Body.statements(P), *Read, Read->Order)))
          return false;
        Slot = Read->Slot;
        return true;
      });
  return Same ? Slot : std::nullopt;
}

Value BlockEvaluator::address(Value V) const {
  // A lifter may widen an address past the machine's own width with
  // zeros before it reads through it: the address is the one widened.
  if (V == NoValue || Values.node(V).Size <= Registers.AddressBytes)
    return V;
  const ValueNode &N = Values.node(V);
  if (N.Kind == ValueKind::Operation && N.Opcode == NdOp::INT_ZEXT &&
      Values.node(N.A).Size == Registers.AddressBytes)
    return N.A;
  return V;
}

/// The allocation following the call decides whether to inspect a helper.
/// Only the immutable caller and the complete helper prove the identity of
/// RAX on normal return.
static bool checkedStackProbe(const BinaryImage &Image,
                              const RegisterModel &Registers,
                              const ExploredFunction &F,
                              const ExploredInstruction &Insn, va_t Target) {
  const auto *Next = &Insn + 1;
  if (Next >= F.Instructions.data() + F.Instructions.size() || Next->Gap ||
      !Next->Count || Next->Address != Insn.Address + Insn.Size)
    return false;
  const auto IsCell = [&](const WalkVar &V, uint32_t Cell) {
    return V.isReg() && V.Size == Registers.AddressBytes &&
           V.Offset == Registers.cellOffset(Cell);
  };
  if (llvm::none_of(F.Ops[*Next], [&](const WalkOp &Op) {
        return Op.Opcode == NdOp::INT_SUB && Op.NumInputs == 2 &&
               IsCell(Op.Output, Registers.StackPointer) &&
               IsCell(Op.Inputs[0], Registers.StackPointer) &&
               IsCell(Op.Inputs[1], Registers.IntegerResult);
      }))
    return false;
  const auto Probe =
      coff_loader::getCheckedX64StackProbeCall(Image, Insn.Address);
  return Probe && Probe->Helper.Begin == Target;
}

uint64_t BlockEvaluator::releasedNext(const ExploredInstruction &Insn) const {
  const ExploredInstruction *Next = &Insn + 1;
  if (Next >= Function->Instructions.data() + Function->Instructions.size() ||
      Next->Address != Insn.Address + Insn.Size)
    return 0;
  const auto IsStackPointer = [&](const WalkVar &Var) {
    uint32_t Cell = 0;
    unsigned Within = 0;
    return Var.isReg() && Var.Size == Registers.AddressBytes &&
           Registers.locate(Var.Offset, Cell, Within) &&
           Cell == Registers.StackPointer && Within == 0;
  };
  // The first write of the stack pointer adds the bytes to it as the call
  // left it: LEAVE first gives it the frame register's value.
  for (const WalkOp &Op : Function->Ops[*Next]) {
    if (!IsStackPointer(Op.Output))
      continue;
    if (Op.Opcode == NdOp::INT_ADD && Op.NumInputs == 2 &&
        IsStackPointer(Op.Inputs[0]) && Op.Inputs[1].isConst())
      return Op.Inputs[1].Offset;
    return 0;
  }
  return 0;
}

static bool constantFromStack(const WalkOp &Op, WalkVar Stack) {
  return Op.NumInputs == 2 && Op.Inputs[0] == Stack && Op.Inputs[1].isConst() &&
         Op.Bind == WalkOp::Binding::None;
}

// Accept only a stand-alone stack adjustment, including the temporary
// and copy of an effective address. A load with post-increment raises
// the stack pointer too, but reads a saved value.
static uint64_t callerRelease(llvm::ArrayRef<WalkOp> Ops, WalkVar Stack) {
  if (Ops.empty())
    return 0;
  const WalkOp &Add = Ops.front();
  if (Add.Opcode != NdOp::INT_ADD || !constantFromStack(Add, Stack))
    return 0;
  if ((Ops.size() == 1 && Add.Output == Stack) ||
      (Ops.size() == 2 && Add.Output.isTemp() &&
       Add.Output.Size == Stack.Size && Ops.back().Opcode == NdOp::COPY &&
       Ops.back().NumInputs == 1 && Ops.back().Inputs[0] == Add.Output &&
       Ops.back().Output == Stack))
    return Add.Inputs[1].Offset;
  return 0;
}

static bool touchesStackPointer(const WalkVar &V, WalkVar Stack) {
  return V.isReg() && V.Size && V.Offset < Stack.Offset + Stack.Size &&
         V.Offset + V.Size > Stack.Offset;
}

// Walking backwards from a release, account for a whole word pushed
// for a later call. Independent work can touch memory only above the
// outstanding bytes. An address taken for any other use stops the walk.
static bool beforeRelease(llvm::ArrayRef<WalkOp> Ops, WalkVar Stack,
                          unsigned Word, bool BeforeCall, uint64_t &Bytes) {
  const auto Independent = [&](const WalkOp &Step,
                               std::optional<WalkVar> Address = std::nullopt) {
    if ((!isPure(Step.Opcode) && Step.Opcode != NdOp::NOP) ||
        touchesStackPointer(Step.Output, Stack) || Step.Output == Address)
      return false;
    for (unsigned K = 0; K < Step.NumInputs; ++K)
      if (touchesStackPointer(Step.Inputs[K], Stack) ||
          Step.Inputs[K] == Address)
        return false;
    return true;
  };
  // A push reads its source before it decrements the stack pointer.
  const uint64_t After = Bytes;
  uint64_t Lowest = fast::limits::kMaxStackReach;
  while (!Ops.empty()) {
    const WalkOp &Op = Ops.front();
    Ops = Ops.drop_front();
    if ((Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB) &&
        constantFromStack(Op, Stack)) {
      const uint64_t Offset = Op.Inputs[1].Offset;
      const bool Push = Op.Opcode == NdOp::INT_SUB;
      if (Push) {
        if (!BeforeCall || Op.Output != Stack || Offset != Word || Bytes < Word)
          return false;
        Bytes -= Word;
      } else if (!Op.Output.isTemp() || Op.Output.Size != Stack.Size ||
                 After != Bytes || Offset >= fast::limits::kMaxStackReach) {
        return false;
      }
      if (!Push)
        Lowest = std::min(Lowest, Offset);
      // A strict-alignment core checks the address before the access.
      if (Ops.size() >= 2 && Ops[0].Opcode == NdOp::INT_ZEXT &&
          Ops[0].NumInputs == 1 && Ops[0].Inputs[0] == Op.Output &&
          Ops[0].Output.isTemp() && Ops[1].Opcode == NdOp::INTRINSIC &&
          Ops[1].NumInputs == 3 && Ops[1].Inputs[0].isConst() &&
          Ops[1].Inputs[0].Offset ==
              static_cast<uint64_t>(Intrinsic::RequireAligned) &&
          Ops[1].Inputs[1] == Ops[0].Output && Ops[1].Inputs[2].isConst())
        Ops = Ops.drop_front(2);
      // A move can set flags between forming the address and storing.
      while (!Ops.empty() && Independent(Ops.front(), Op.Output))
        Ops = Ops.drop_front();
      if (Ops.empty())
        return false;
      const WalkOp &Access = Ops.front();
      if (Access.Opcode == NdOp::STORE && Access.NumInputs == 2) {
        if (touchesStackPointer(Access.Inputs[1], Stack) ||
            Access.Inputs[1] == Op.Output ||
            (Push && Access.Inputs[1].Size != Word))
          return false;
      } else if (Push || Access.Opcode != NdOp::LOAD || Access.NumInputs != 1 ||
                 touchesStackPointer(Access.Output, Stack))
        return false;
      if (Access.Inputs[0] != Op.Output)
        return false;
      Ops = Ops.drop_front();
      continue;
    }
    if (!Independent(Op))
      return false;
  }
  return Lowest >= Bytes;
}

// A single adjustment can give back both outgoing words and space
// allocated separately at entry. Only split off that space when each
// of its words has a store and a subsequent read across a call. Match
// the stack depth at the first release, before any reuse of this space.
static std::pair<uint32_t, uint64_t>
releaseWithLocals(const ExploredFunction &F, const Block &B, WalkVar Stack,
                  const RegisterModel &Registers) {
  const unsigned Word = Registers.stackWord();
  const auto &First = F.Instructions[B.First];
  const auto Entry = F.Ops[First];
  if (First.Gap || First.Calls || First.Leaves != Transfer::None ||
      Entry.size() != 1 || Entry.front().Opcode != NdOp::INT_SUB ||
      Entry.front().Output != Stack || !constantFromStack(Entry.front(), Stack))
    return {};
  const uint64_t Local = Entry.front().Inputs[1].Offset;
  if (!Local || Local % Word || Local >= fast::limits::kMaxStackReach)
    return {};
  uint64_t Pushed = 0, Stored = 0, Saved = 0, Read = 0;
  for (uint32_t I = 1; I < B.Count; ++I) {
    const auto &Insn = F.Instructions[B.First + I];
    if (Insn.Gap || Insn.Leaves != Transfer::None)
      return {};
    if (Insn.Calls) {
      Saved = Stored;
      continue;
    }
    const auto Ops = F.Ops[Insn];
    if (const uint64_t Release = callerRelease(Ops, Stack)) {
      if (Pushed && Local == Read && Release == Pushed + Local)
        return {I, Pushed};
      return {};
    }
    std::optional<WalkVar> Address;
    uint64_t Offset = 0;
    bool Push = false;
    for (const WalkOp &Op : Ops) {
      if (touchesStackPointer(Op.Output, Stack)) {
        if (Push || Op.Opcode != NdOp::INT_SUB || Op.Output != Stack ||
            !constantFromStack(Op, Stack) || Op.Inputs[1].Offset != Word)
          return {};
        Pushed += Word;
        Push = true;
        Address.reset();
        continue;
      }
      if (Op.Opcode == NdOp::INT_ADD && Op.Output.isTemp() &&
          Op.Output.Size == Stack.Size && constantFromStack(Op, Stack)) {
        Address = Op.Output;
        Offset = Op.Inputs[1].Offset;
        continue;
      }
      if (Op.Opcode != NdOp::LOAD && Op.Opcode != NdOp::STORE)
        continue;
      if (!Op.NumInputs || (Op.Inputs[0] != Stack && Op.Inputs[0] != Address))
        return {};
      const uint64_t At = Op.Inputs[0] == Stack ? 0 : Offset;
      Address.reset();
      if (Op.Opcode == NdOp::STORE) {
        if (Op.NumInputs != 2 || Op.Inputs[1].Size != Word || At % Word)
          return {};
        if (Push && Op.Inputs[0] == Stack)
          Push = false;
        else if (At >= Pushed && At < Pushed + Local) {
          // Count consecutive stores only. A replacement after a call
          // would not be a value saved across it.
          if (At != Pushed + Stored)
            return {};
          Stored += Word;
        }
      } else if (Read < Saved && Op.Output.Size <= Word &&
                 llvm::isPowerOf2_32(Op.Output.Size) &&
                 At ==
                     Pushed + Read + Registers.lowStackInset(Op.Output.Size)) {
        // A promoted local can be saved as a whole word and read back
        // as just its low byte or halfword.
        Read += Word;
      }
    }
    if (Push)
      return {};
  }
  return {};
}

void BlockEvaluator::stackReleases(
    llvm::SmallVectorImpl<uint8_t> &Releases) const {
  const Block &B = Graph->Blocks[Current];
  Releases.resize(B.Count);
  const auto Stack = WalkVar::reg(Registers.cellOffset(Registers.StackPointer),
                                  Registers.AddressBytes);
  const unsigned Word = Registers.stackWord();
  std::pair<uint32_t, uint64_t> FrameRelease{};
  if (Current == Graph->Entry)
    FrameRelease = releaseWithLocals(*Function, B, Stack, Registers);
  // Two arms may share one adjustment at their join. Look only at
  // the first instruction on the block's sole continuation. A jump
  // must transfer control without performing any other operation.
  const auto Valid = [&](uint64_t Bytes) {
    return Bytes < fast::limits::kMaxStackReach && Bytes % Word == 0 ? Bytes
                                                                     : 0;
  };
  const auto &Last = Function->Instructions[B.First + B.Count - 1];
  uint32_t End = B.Count;
  uint32_t Next = NoBlock;
  if (!Last.Gap && !Last.LeavesFunction && !Last.FallsIntoEntry) {
    if (Last.Leaves == Transfer::None)
      Next = B.Next;
    else if (Last.Leaves == Transfer::Jump && !Last.Calls && !Last.SlotAt) {
      const auto Ops = Function->Ops[Last];
      if (Ops.size() == 1 && Ops.front().Opcode == NdOp::BRANCH) {
        Next = B.Taken;
        --End;
      }
    }
  }
  uint64_t Remaining = 0;
  if (Next != NoBlock && Next != Current && Next != Graph->Entry) {
    const Block &To = Graph->Blocks[Next];
    const auto &First = Function->Instructions[To.First];
    if (!To.ExceptionEntry && !First.Gap && !First.Calls &&
        First.Leaves == Transfer::None)
      Remaining = Valid(callerRelease(Function->Ops[First], Stack));
  }
  // Work back once per block. A shared adjustment pays for the words
  // pushed between two calls first. Only the remainder can belong to
  // the earlier call. Each call still needs stores for all its words.
  uint64_t AtCall = 0;
  uint32_t Call = 0;
  const auto Record = [&](uint64_t Bytes) {
    if (Bytes && Bytes / Word <= fast::limits::kMaxStackArguments)
      Releases[Call] = static_cast<uint8_t>(Bytes / Word);
  };
  for (uint32_t I = End; I; --I) {
    const ExploredInstruction &Insn = Function->Instructions[B.First + I - 1];
    uint64_t Release = 0;
    if (!Insn.Gap && Insn.Leaves == Transfer::None) {
      if (Insn.Calls) {
        if (AtCall) {
          Record(AtCall - Remaining);
          if (AtCall == Remaining)
            Remaining = 0;
        }
        Call = I - 1;
        AtCall = Remaining;
        continue;
      }
      const auto Ops = Function->Ops[Insn];
      Release = FrameRelease.second && FrameRelease.first == I - 1
                    ? FrameRelease.second
                    : callerRelease(Ops, Stack);
      if (!Release && Remaining &&
          beforeRelease(Ops, Stack, Word, AtCall != 0, Remaining))
        continue;
    }
    Record(AtCall);
    AtCall = 0;
    Remaining = Valid(Release);
  }
  Record(AtCall);
}

bool BlockEvaluator::replacesStackBeforeUse() {
  const uint64_t SP = Registers.cellOffset(Registers.StackPointer);
  const unsigned Width = Registers.AddressBytes;
  const auto Touches = [&](const WalkVar &V) {
    return V.isReg() && V.Size && V.Offset < SP + Width &&
           V.Offset + V.Size > SP;
  };
  const auto Scan = [&](const Block &B, uint32_t Start) -> std::optional<bool> {
    for (uint32_t I = Start; I < B.First + B.Count; ++I) {
      const ExploredInstruction &Insn = Function->Instructions[I];
      // Calls use the incoming stack even without an explicit operand.
      if (Insn.Gap || Insn.Calls || Insn.Intrinsic)
        return false;
      for (const WalkOp &Op : Function->Ops[Insn]) {
        for (unsigned K = 0; K < Op.NumInputs; ++K)
          if (Touches(Op.Inputs[K]))
            return false;
        if (Touches(Op.Output))
          return Op.Output.Offset == SP && Op.Output.Size == Width &&
                 (isPure(Op.Opcode) || Op.Opcode == NdOp::LOAD);
      }
    }
    return std::nullopt;
  };
  const Block &Here = Graph->Blocks[Current];
  if (auto Local = Scan(Here, Instruction))
    return *Local;
  const auto Beyond = [&](const Block &B) {
    const auto Reset = [&](uint32_t To) {
      return To != NoBlock && ResetsStack[To];
    };
    const auto &Last = Function->Instructions[B.First + B.Count - 1];
    if (Last.LeavesFunction || Last.FallsIntoEntry)
      return false;
    switch (Last.Leaves) {
    case Transfer::None:
      return Reset(B.Next);
    case Transfer::Jump:
      return Reset(B.Taken);
    case Transfer::ConditionalJump:
      return Reset(B.Next) && Reset(B.Taken);
    default:
      return false;
    }
  };
  if (ResetsStack.empty()) {
    // A back edge whose destination has not been visited proves nothing.
    ResetsStack.assign(Graph->Blocks.size(), 0);
    for (uint32_t Id : llvm::reverse(Graph->Order)) {
      const Block &B = Graph->Blocks[Id];
      const auto Local = Scan(B, B.First);
      ResetsStack[Id] = Local ? *Local : Beyond(B);
    }
  }
  return Beyond(Here);
}

void BlockEvaluator::enterFrame() {
  // An __except body of 32-bit SEH: the runtime enters it with the frame
  // pointer at the registration record the function's first block put in
  // fs:[0], less the record's place in the frame, and every slot of the
  // frame that block stored and nothing else stores holds what the block
  // stored there, as the stack pointer the body puts back does. A callee
  // and a store through a pointer are taken to leave such a slot alone, as
  // with a saved register.
  const uint32_t First = Graph->Entry;
  if (First == NoBlock || !Body->Blocks[First].Evaluated)
    return;
  const llvm::ArrayRef<Statement> Prologue =
      Body->statements(Body->Blocks[First]);
  Value Record = NoValue;
  for (const Statement &S : Prologue)
    if (S.Kind == StatementKind::Store &&
        S.Space == static_cast<uint8_t>(NdMemoryAddressSpace::X86FS) &&
        Values.asConstant(S.A) == std::optional<uint64_t>(0) &&
        S.Size == Registers.AddressBytes && Values.isStackRelative(S.B) &&
        !Values.stackAfter(S.B)) {
      Record = S.B;
      break;
    }
  if (Record == NoValue)
    return;
  EntryFacts[Registers.FramePointer] = Values.stack(
      Values.stackOffset(Record) + Registers.FrameAboveRegistration,
      Registers.AddressBytes);
  // How many of the function's stores write the slot's bytes.
  const auto Stores = [&](int64_t Offset, int64_t End) {
    unsigned Count = 0;
    for (uint32_t Id = 0; Id < Body->Blocks.size(); ++Id) {
      const BlockBody &Other = Body->Blocks[Id];
      if (!Other.Evaluated || Id == Current)
        continue;
      for (const Statement &S : Body->statements(Other))
        if (S.Kind == StatementKind::Store && S.Space == 0 &&
            Values.isStackRelative(S.A)) {
          const int64_t At = Values.stackOffset(S.A);
          Count += At < End && Offset < At + S.Size;
        }
    }
    return Count;
  };
  for (const Statement &S : Prologue) {
    if (S.Kind != StatementKind::Store || S.Space != 0 ||
        !Values.isStackRelative(S.A) || Values.stackAfter(S.A))
      continue;
    const int64_t Offset = Values.stackOffset(S.A);
    if (Stores(Offset, Offset + S.Size) == 1)
      storeInFrame(Offset, 0, S.B);
  }
}

void BlockEvaluator::clearFrame() {
  Frame.clear();
  LargeFrame.clear();
}

Value BlockEvaluator::storedInFrame(int64_t Offset, uint32_t After) const {
  if (After != FrameAfter)
    return NoValue;
  if (!LargeFrame.empty()) {
    const auto It = LargeFrame.find(Offset);
    return It == LargeFrame.end() ? NoValue : It->second;
  }
  for (const FrameSlot &Slot : Frame)
    if (Slot.Offset == Offset)
      return Slot.V;
  return NoValue;
}

void BlockEvaluator::storeInFrame(int64_t Offset, uint32_t After, Value V) {
  if (FrameAfter != After) {
    clearFrame();
    FrameAfter = After;
  }
  const unsigned Size = Values.node(V).Size;
  const auto Overlaps = [&](int64_t At, Value Old) {
    return frameSlotsOverlap(Offset, Size, At, Values.node(Old).Size);
  };
  if (LargeFrame.empty()) {
    llvm::erase_if(Frame, [&](const FrameSlot &Slot) {
      return Overlaps(Slot.Offset, Slot.V);
    });
    if (Frame.size() < fast::limits::kMaxLinearFrameSlots) {
      Frame.push_back({Offset, V});
      return;
    }
    for (const FrameSlot &Slot : Frame)
      LargeFrame.emplace(Slot.Offset, Slot.V);
    Frame.clear();
  }
  // Only the immediate predecessor can reach into the new store from
  // below. Above it, every slot starting within the new bytes goes away.
  auto Next = LargeFrame.lower_bound(Offset);
  if (Next != LargeFrame.begin()) {
    const auto Previous = std::prev(Next);
    if (Overlaps(Previous->first, Previous->second))
      LargeFrame.erase(Previous);
  }
  while (Next != LargeFrame.end() &&
         uint64_t(Next->first) - uint64_t(Offset) < Size)
    Next = LargeFrame.erase(Next);
  LargeFrame.emplace_hint(Next, Offset, V);
}

void BlockEvaluator::memoryChanged(bool StackOnly) {
  if (!StackOnly)
    clearFrame();
  Order = ++NextOrder;
}

bool BlockEvaluator::carriedFrom(uint32_t From, Value Here, Value There) const {
  const BlockBody &Before = Body->Blocks[From];
  llvm::SmallVector<std::pair<Value, Value>, 8> Pairs{{Here, There}};
  unsigned Budget = limits::kMaxCarriedNodes;
  while (!Pairs.empty()) {
    const auto [H, T] = Pairs.pop_back_val();
    if (H == T)
      continue;
    if (H == NoValue || T == NoValue || Budget-- == 0)
      return false;
    const ValueNode &A = Values.node(H);
    const ValueNode &B = Values.node(T);
    if (A.Size != B.Size)
      return false;
    if (A.Kind == ValueKind::Entry && A.B == Current) {
      // What the block before left in the cell, or what it held where that
      // block starts where neither the block nor a call of it wrote it.
      Value Carried = NoValue;
      for (const CellValue &Out : Body->outs(Before))
        if (Out.Cell == A.A)
          Carried = Out.V;
      if (Carried != NoValue) {
        if (Carried != T)
          return false;
        continue;
      }
      const bool CallLeft =
          A.A < 64 ? (Before.Lost >> A.A & 1) != 0
                   : Before.WideLost && !Registers.CallPreserved[A.A];
      if (!CallLeft) {
        if (B.Kind != ValueKind::Entry || B.A != A.A || B.B != From)
          return false;
        continue;
      }
      // A call left the cell what it returns there, or what the callee
      // left where the convention returns nothing in it.
      const uint32_t ResultCells[3] = {Registers.IntegerResult,
                                       Registers.IntegerResultHigh,
                                       Registers.FloatResult};
      const uint32_t *Number = llvm::find(ResultCells, A.A);
      if (Number == std::end(ResultCells))
        return false;
      const uint32_t K = static_cast<uint32_t>(Number - ResultCells);
      if (Before.ResultOf[K] == NoStatement || B.Kind != ValueKind::Result ||
          B.A != Before.ResultOf[K] || B.B != K)
        return false;
      continue;
    }
    if (A.Kind != B.Kind || A.Opcode != B.Opcode)
      return false;
    if (A.Kind == ValueKind::Operation) {
      Pairs.push_back({A.A, B.A});
      Pairs.push_back({A.B, B.B});
      Pairs.push_back({A.C, B.C});
    } else if (A.Kind == ValueKind::Piece && A.C == B.C) {
      Pairs.push_back({A.A, B.A});
      Pairs.push_back({A.B, B.B});
    } else {
      return false;
    }
  }
  return true;
}

uint32_t BlockEvaluator::onlyWayIn() const {
  // A block evaluated before this one, which reaches it one way only and
  // is the only way in: no path starts here, as one does where the function
  // or unwinding enters.
  const Block &Here = Graph->Blocks[Current];
  const llvm::ArrayRef<uint32_t> Preds = Graph->preds(Here);
  if (Preds.size() != 1 || Here.Dominator != Preds.front())
    return NoBlock;
  const uint32_t From = Preds.front();
  const Block &Before = Graph->Blocks[From];
  if (Before.OrderIndex == NoBlock || Before.OrderIndex >= Here.OrderIndex ||
      (Before.Taken == Current) == (Before.Next == Current))
    return NoBlock;
  return From;
}

Value BlockEvaluator::carriedValue(Value V) const {
  const ValueNode &N = Values.node(V);
  if (N.Kind != ValueKind::Entry || N.B != Current)
    return V;
  const uint32_t From = onlyWayIn();
  if (From == NoBlock)
    return V;
  for (const CellValue &Out : Body->outs(Body->Blocks[From]))
    if (Out.Cell == N.A)
      return Values.node(Out.V).Size == N.Size ? Out.V : V;
  return V;
}

bool BlockEvaluator::numberFacts(Value V, double &Below) const {
  Below = 0;
  const uint32_t From = onlyWayIn();
  if (From == NoBlock)
    return false;
  const Block &Before = Graph->Blocks[From];
  const llvm::ArrayRef<Statement> Statements =
      Body->statements(Body->Blocks[From]);
  if (Statements.empty() || Statements.back().Kind != StatementKind::Branch)
    return false;
  // Whether an operand is the value read here as the block before had it,
  // or its magnitude or negation, which are NaN where it is.
  const auto Names = [&](Value Operand, bool Magnitude) {
    const ValueNode &N = Values.node(Operand);
    if (N.Kind == ValueKind::Operation &&
        (N.Opcode == NdOp::FLOAT_ABS ||
         (!Magnitude && N.Opcode == NdOp::FLOAT_NEG)))
      return carriedFrom(From, V, N.A);
    return !Magnitude && carriedFrom(From, V, Operand);
  };
  // The tests that hold on the way here: the branch's condition where its
  // jump goes here, its negation where it runs on; and of each, the parts
  // of a conjunction that holds and of a disjunction that does not. The
  // graph writes truth values combined by integer operations as these.
  llvm::SmallVector<std::pair<Value, bool>, 8> Tests{
      {Statements.back().A, Before.Taken == Current}};
  bool Number = false;
  for (unsigned Budget = limits::kMaxConditionNodes;
       !Tests.empty() && Budget != 0; --Budget) {
    const auto [Test, Holds] = Tests.pop_back_val();
    const ValueNode &C = Values.node(Test);
    if (C.Kind != ValueKind::Operation)
      continue;
    switch (C.Opcode) {
    case NdOp::BOOL_NOT:
      Tests.push_back({C.A, !Holds});
      break;
    case NdOp::BOOL_AND:
      if (Holds) {
        Tests.push_back({C.A, true});
        Tests.push_back({C.B, true});
      }
      break;
    case NdOp::BOOL_OR:
      if (!Holds) {
        Tests.push_back({C.A, false});
        Tests.push_back({C.B, false});
      }
      break;
    // An ordered comparison that holds: neither operand is NaN. One that
    // the magnitude is less than a bound: the bound.
    case NdOp::FLOAT_LESS:
      if (Holds && Names(C.A, /*Magnitude=*/true)) {
        if (const std::optional<double> Bound = positiveBound(C.B);
            Bound && (Below == 0 || *Bound < Below))
          Below = *Bound;
      }
      [[fallthrough]];
    case NdOp::FLOAT_LESSEQUAL:
    case NdOp::FLOAT_EQUAL:
      if (Holds && (Names(C.A, false) || Names(C.B, false)))
        Number = true;
      break;
    // Unequal or unordered: where that fails, both are numbers.
    case NdOp::FLOAT_NOTEQUAL:
      if (!Holds && (Names(C.A, false) || Names(C.B, false)))
        Number = true;
      break;
    default:
      break;
    }
  }
  if (!Number)
    Below = 0;
  return Number;
}

std::optional<double> BlockEvaluator::positiveBound(Value K) const {
  // A constant, or bytes the image never changes.
  std::optional<uint64_t> Fixed = Values.asConstant(K);
  const ValueNode &Read = Values.node(K);
  if (!Fixed && FixedImage && Read.Kind == ValueKind::Load && Read.Aux == 0)
    if (const std::optional<uint64_t> At = Values.asConstant(Read.A))
      Fixed = unrelocatedBytes(*FixedImage, FixedRelocations, *At, Read.Size);
  if (!Fixed)
    return std::nullopt;
  double Bound = 0;
  if (Read.Size == 8) {
    std::memcpy(&Bound, &*Fixed, sizeof Bound);
  } else if (Read.Size == 4) {
    const uint32_t Narrow = static_cast<uint32_t>(*Fixed);
    float Single = 0;
    std::memcpy(&Single, &Narrow, sizeof Single);
    Bound = Single;
  } else {
    return std::nullopt;
  }
  if (!(Bound > 0) || !std::isfinite(Bound))
    return std::nullopt;
  return Bound;
}

uint32_t BlockEvaluator::incomingWords(int64_t Offset, unsigned Size) const {
  if (!Registers.ListsStackArguments || Size == 0)
    return 0;
  const int64_t Word = Registers.stackWord();
  // A word past the last a call lists is none.
  const int64_t First = Registers.StackArgumentsAtEntry;
  const int64_t Last = First + int64_t(fast::limits::kMaxStackArguments) * Word;
  const int64_t End = std::min(Offset + int64_t(Size), Last);
  if (End <= First || Offset >= Last)
    return 0;
  const unsigned Low =
      Offset > First ? static_cast<unsigned>((Offset - First) / Word) : 0;
  const unsigned High = static_cast<unsigned>((End - First + Word - 1) / Word);
  return static_cast<uint32_t>(((uint64_t(1) << High) - 1) &
                               ~((uint64_t(1) << Low) - 1));
}

bool BlockEvaluator::knownAligned(Value Address, uint64_t Alignment) {
  if (!llvm::isPowerOf2_64(Alignment) || Alignment > limits::kMaxStackResidue)
    return false;
  // An image is loaded at a multiple of its alignment, so an address of it
  // has the same low bits wherever it lies.
  const unsigned Bits = llvm::Log2_64(Alignment);
  if (Values.knownTrailingZeros(Address, limits::kMaxAlignmentDepth) >= Bits)
    return true;
  // The convention aligns the stack pointer a function starts with, and a
  // check that passed of another frame address says what it is: this one
  // passes where its distance from it does.
  if (!Values.isStackRelative(Address) || Values.stackAfter(Address) != 0)
    return false;
  const uint64_t Offset = static_cast<uint64_t>(Values.stackOffset(Address));
  const uint64_t Mask = Alignment - 1;
  if (Residue.Bits >= Bits && ((Residue.Residue + Offset) & Mask) == 0)
    return true;
  // One that an earlier check of the function has fail does so for certain,
  // and says no more of the stack pointer.
  const uint64_t Known =
      (uint64_t(1) << std::min<unsigned>(Residue.Bits, Bits)) - 1;
  if (Residue.ByConvention || ((Residue.Residue + Offset) & Known) == 0) {
    // Where this one passes, the stack pointer is known so far.
    Residue.Bits = static_cast<uint8_t>(Bits);
    Residue.ByConvention = false;
    Residue.Residue = (0 - Offset) & Mask;
  }
  return false;
}

BlockEvaluator::StackResidue BlockEvaluator::enteredResidue() const {
  StackResidue Entered;
  if (!FixedImage)
    return Entered;
  // As functionEntryKind() has it: the kernel leaves no return address where
  // it starts a program, so code there that returns was called.
  StackEntryKind Kind = FixedImage->stackEntryKindAt(Function->Entry);
  if (Function->EntersBelowErrorCode)
    Kind = StackEntryKind::ProcessEntry;
  else if (Kind == StackEntryKind::ProcessEntry &&
           llvm::any_of(Function->Instructions,
                        [](const ExploredInstruction &Insn) {
                          return Insn.Leaves == Transfer::Return;
                        }))
    Kind = StackEntryKind::Call;
  const uint64_t Alignment =
      guaranteedEntryStackAlignment(FixedImage->Arch, FixedImage->Format, Kind);
  Entered.Bits = static_cast<uint8_t>(llvm::Log2_64(Alignment));
  Entered.ByConvention = true;
  Entered.Residue =
      syntheticEntryStackResidue(FixedImage->Arch, FixedImage->Format, Kind) &
      (Alignment - 1);
  return Entered;
}

Value BlockEvaluator::loadAt(Value Address, unsigned Size, uint8_t Space) {
  // The slot the convention keeps the module register in, where what it
  // holds is known: no callee writes it.
  if (Registers.ModuleSave != UINT32_MAX && Space == 0 &&
      Values.isStackRelative(Address) &&
      Size == Registers.cellBytes(Registers.ModuleSave))
    if (const Value Top = cell(Registers.StackPointer);
        Values.isStackRelative(Top) &&
        Values.stackAfter(Address) == Values.stackAfter(Top) &&
        Values.stackOffset(Address) ==
            Values.stackOffset(Top) + Registers.ModuleSaveOffset)
      if (const Value Kept = cell(Registers.ModuleSave);
          Values.isConstant(Kept))
        return Kept;
  if (Space == 0 && Values.isStackRelative(Address)) {
    const int64_t Offset = Values.stackOffset(Address);
    const uint32_t After = Values.stackAfter(Address);
    if (const Value V = storedInFrame(Offset, After);
        V != NoValue && Values.node(V).Size == Size)
      return V;
    if (After == 0) {
      BlockBody &Out = Body->Blocks[Current];
      Out.IncomingRead |= incomingWords(Offset, Size) & ~Out.IncomingStored;
    }
    // A slot taken to hold a constant, in a block every path enters past a
    // block that stores it.
    if (Given && After == 0)
      for (size_t K = 0; K < Given->Slots.size(); ++K)
        if (Given->Slots[K].Offset == Offset && Given->Slots[K].Bytes == Size &&
            SlotCovered[K][Current]) {
          Body->Blocks[Current].AssumedSlotReads |= uint8_t(1u << K);
          return Values.constant(Given->Slots[K].Bits, Size,
                                 Given->Slots[K].Address);
        }
  }
  // An address the image's own table holds, which only moves with the
  // image.
  if (TableImage && Space == 0 && Size == TableImage->getPointerSize())
    if (const std::optional<uint64_t> At = Values.asConstant(Address);
        At && *At >= TableBegin && *At - TableBegin <= TableEnd - TableBegin &&
        TableEnd - *At >= Size && !(ImportSlots && ImportSlots->importAt(*At)))
      if (const std::optional<uint64_t> Bits =
              unrelocatedBytes(*TableImage, {}, *At, Size, false,
                               /*Writable=*/true))
        return Values.constant(*Bits, Size, ValueGraph::IsAddress);
  // A constant the code keeps among its instructions.
  if (LiteralImage && Space == 0)
    if (const std::optional<uint64_t> At = Values.asConstant(Address)) {
      if (const std::optional<uint64_t> Bits =
              unrelocatedBytes(*LiteralImage, LiteralRelocations, *At, Size,
                               /*AmongCode=*/true))
        return Values.constant(*Bits, Size);
      if (const std::optional<CodeLiteral> Literal =
              relocatedLiteral(*LiteralImage, *At, Size))
        return Values.constant(Literal->Bits, Size,
                               Literal->IsAddress ? ValueGraph::IsAddress : 0);
    }
  return Values.load(Address, Order, Size, Space);
}

uint32_t BlockEvaluator::addStatement(StatementKind Kind, va_t At) {
  Statement S;
  S.Kind = Kind;
  S.Block = Current;
  S.Order = Order;
  S.Address = At;
  S.FirstOperand = static_cast<uint32_t>(Body->Operands.size());
  Body->Statements.push_back(S);
  return static_cast<uint32_t>(Body->Statements.size() - 1);
}

void BlockEvaluator::storeAt(Value Address, Value V, uint8_t Space, va_t At) {
  const uint32_t Id = addStatement(StatementKind::Store, At);
  Statement &S = Body->Statements[Id];
  S.A = Address;
  S.B = V;
  S.Size = Values.node(V).Size;
  S.Space = Space;
  S.ChangesMemory = true;
  const bool InFrame = Space == 0 && Values.isStackRelative(Address);
  if (InFrame) {
    const int64_t Offset = Values.stackOffset(Address);
    const uint32_t After = Values.stackAfter(Address);
    storeInFrame(Offset, After, V);
    if (After == 0) {
      Body->Blocks[Current].IncomingStored |= incomingWords(Offset, S.Size);
      Body->FrameStores.push_back(Id);
      // A call can clear the block's ordinary store forwarding between a
      // save and a reload. Start the checked fact at the actual save and
      // stop at the first overlapping change, including a partial store.
      // The next pass rebuilds SlotCovered before evaluating any block.
      if (Given)
        for (size_t K = 0; K < Given->Slots.size(); ++K)
          Given->Slots[K].observeStore(Values, Offset, S,
                                       SlotCovered[K][Current]);
      if (const ValueNode &Kept = Values.node(V);
          Kept.Kind == ValueKind::Entry && Kept.Size == Registers.AddressBytes)
        Body->KeepsArguments |=
            Kept.B != Graph->Entry || Graph->Blocks[Kept.B].PredCount != 0 ||
            llvm::is_contained(Registers.IntegerArguments, Kept.A);
    }
    // The slot the convention keeps the module register in now holds
    // this; a store that only overlaps it leaves it unknown.
    if (Registers.ModuleSave != UINT32_MAX)
      if (const Value Top = cell(Registers.StackPointer);
          Values.isStackRelative(Top) && Values.stackAfter(Top) == After) {
        const unsigned Width = Registers.cellBytes(Registers.ModuleSave);
        const int64_t Slot =
            Values.stackOffset(Top) + Registers.ModuleSaveOffset;
        if (Offset == Slot && Values.node(V).Size == Width)
          setCell(Registers.ModuleSave, V, 0);
        else if (frameSlotsOverlap(Offset, S.Size, Slot, Width))
          setCell(Registers.ModuleSave,
                  Values.entry(Registers.ModuleSave, Current, Width), 0);
      }
  }
  memoryChanged(InFrame);
}

bool BlockEvaluator::worksInArgument(uint32_t Cell) const {
  if (const uint8_t Position = ArgumentPosition[Cell];
      LeftOver && Position && ((LeftOver >> (Position - 1)) & 1))
    return true;
  // Where the convention widens a narrower argument, a register that got
  // fewer bytes, over what it merely still held, was not set for a call:
  // the compiler kept a condition or a byte of its own there.
  const CellState &State = Cells[Cell];
  if (Registers.ExtendedArgumentBytes == 0 || State.Stamp <= lostTick(Cell))
    return false;
  Value Low = NoValue;
  if (State.Low != NoValue)
    Low = State.Rest == ValueGraph::LowOnly ? State.Low : NoValue;
  else if (State.Part == 0)
    Low = Values.lowOnly(State.V);
  return Low != NoValue &&
         Values.node(Low).Size < std::min(Registers.ExtendedArgumentBytes,
                                          Registers.cellBytes(Cell));
}

bool BlockEvaluator::passesSecond() const {
  const uint32_t High = Registers.IntegerResultHigh;
  if (LastCall == NoStatement || High >= Registers.CellCount)
    return false;
  const unsigned Position = ArgumentPosition[High];
  if (Position == 0 || Position > Registers.IntegerArguments.size() ||
      (High < 64 ? LostBy[High] : WideLostBy) != LastCall)
    return false;
  // Whatever the call may change, code that sets one argument for the next
  // one sets those before it: a compiler that sees what the call leaves
  // alone is no reason to take what stands there for an argument.
  return llvm::all_of(
      llvm::ArrayRef(Registers.IntegerArguments).take_front(Position - 1),
      [&](uint32_t Cell) {
        return Cell == Registers.IntegerResult ||
               Cells[Cell].Stamp > WideLostTick;
      });
}

void BlockEvaluator::snapshotArguments(Statement &S) {
  // Evaluation can resolve an indirect target the floating stack pass
  // could not name. An opaque bank cannot supply that callee's ST0.
  if (!Function->FloatingFailure.empty() && S.A == NoValue && !S.ThroughSlot &&
      Facts && isAddressKey(S.Target) && Facts->StackInputs.contains(S.Target))
    S.MissingStackInput = true;
  // The cells the convention passes arguments in, then the stack pointer,
  // above which the remaining arguments lie.
  S.FirstOperand = static_cast<uint32_t>(Body->Operands.size());
  S.ArgumentsUntouched = static_cast<uint16_t>(~ArgumentsTouched);
  S.SinceCall = SinceCall;
  S.AfterCall = LastCall != NoStatement;
  S.LeftSome = LeftSome;
  S.PassesSecond = passesSecond();
  unsigned Position = 0;
  // Where the convention leaves the rest of a narrower argument's register
  // unspecified, low bytes written over what the register merely still held
  // are the whole argument, but where the callee is stated to take more. The
  // bytes written for the call before this one are gone.
  const auto Passed = [&](uint32_t Cell) {
    const CellState &State = Cells[Cell];
    const bool Pending = State.Low != NoValue && State.Stamp > lostTick(Cell);
    Value Low = NoValue;
    if (Pending)
      Low = State.Rest == ValueGraph::LowOnly ? State.Low : NoValue;
    else if (const Value V = cell(Cell); (Low = Values.lowOnly(V)) == NoValue)
      return V;
    const unsigned Width = Registers.cellBytes(Cell);
    if (Low == NoValue)
      return cell(Cell);
    if (const CalleeFacts *Callee =
            Facts && S.A == NoValue && isAddressKey(S.Target)
                ? Facts->find(S.Target, S.ThroughSlot)
                : nullptr;
        Callee &&
        Callee->declaredBytes(Position, Width) > Values.node(Low).Size)
      return cell(Cell);
    return Values.zeroExtended(Low, Width);
  };
  auto Take = [&](uint32_t Cell) {
    const CellState &State = Cells[Cell];
    const uint32_t Lost = lostTick(Cell);
    const uint16_t Bit = uint16_t(1) << Position;
    const bool Integer = Position < Registers.IntegerArguments.size();
    if (Integer && worksInArgument(Cell)) {
      // Nothing says the call is passed it.
    } else if (State.Stamp > Lost) {
      S.ArgumentsWritten |= Bit;
      S.ArgumentsUnread |= Bit & ~ReadSinceWritten;
    } else if (Lost == 0 && State.Stamp == 0) {
      S.ArgumentsInherited |= Bit;
    }
    const bool Narrows = Integer && Registers.ExtendedArgumentBytes == 0;
    Body->Operands.push_back(Narrows ? Passed(Cell) : cell(Cell));
    ++Position;
  };
  for (uint32_t Cell : Registers.IntegerArguments)
    Take(Cell);
  for (uint32_t Cell : Registers.FloatArguments)
    Take(Cell);
  if (const uint32_t Cell = Registers.ResultAddress; Cell != UINT32_MAX) {
    const CellState &State = Cells[Cell];
    const uint32_t Lost = lostTick(Cell);
    if (State.Stamp > Lost)
      S.ResultAddress =
          AddressRead ? AddressWritten : AddressWritten | AddressUnread;
    else if (Lost == 0 && State.Stamp == 0)
      S.ResultAddress = AddressInherited;
    Body->Operands.push_back(cell(Cell));
  }
  Body->Operands.push_back(cell(Registers.StackPointer));
  S.OperandCount =
      static_cast<uint32_t>(Body->Operands.size()) - S.FirstOperand;
  formatArguments(S);
}

std::optional<FormatArguments>
neverd::fast::passedFormat(const BinaryImage &Image, const ValueGraph &Values,
                           const FunctionBody &Body, const CallFacts &Facts,
                           const RegisterModel &Registers, Value V,
                           FormatCache *Known) {
  const auto At = [&](Value Address) -> std::optional<FormatArguments> {
    const std::optional<uint64_t> Bits = Values.asConstant(Address);
    if (!Bits || !isAddressKey(*Bits))
      return std::nullopt;
    if (!Known)
      return formatArguments(Image, *Bits);
    const auto [Kept, New] = Known->try_emplace(*Bits);
    if (New)
      Kept->second = formatArguments(Image, *Bits);
    return Kept->second;
  };
  if (Values.isConstant(V))
    return At(V);
  // The integer result of a lookup of messages the call before it made.
  const ValueNode &N = Values.node(V);
  if (N.Kind != ValueKind::Result || N.B != 0 || N.A >= Body.Statements.size())
    return std::nullopt;
  const Statement &Lookup = Body.Statements[N.A];
  if (Lookup.Kind != StatementKind::Call || Lookup.A != NoValue)
    return std::nullopt;
  const CalleeFacts *Catalog = Facts.find(Lookup.Target, Lookup.ThroughSlot);
  if (!Catalog || !Catalog->Messages)
    return std::nullopt;
  const llvm::ArrayRef<Value> Operands = Body.operands(Lookup);
  std::optional<FormatArguments> Same;
  for (unsigned P = 0; P < 8; ++P) {
    if (!((Catalog->Messages >> P) & 1))
      continue;
    if (P >= Registers.IntegerArguments.size() || P >= Operands.size())
      return std::nullopt;
    const std::optional<FormatArguments> Each = At(Operands[P]);
    if (!Each || (Same && (Each->Count != Same->Count ||
                           Each->Floating != Same->Floating)))
      return std::nullopt;
    // What the messages read differently is not said.
    const uint64_t Strings = Same ? Same->Strings : ~uint64_t(0);
    const uint64_t Pointers = Same ? Same->Pointers : ~uint64_t(0);
    Same = Each;
    Same->Strings &= Strings;
    Same->Pointers &= Pointers;
  }
  return Same;
}

void BlockEvaluator::formatArguments(Statement &S) {
  S.FormatIntegers = 0;
  S.FormatFloats = 0;
  if (!Registers.FormatArguments || !Facts || !FixedImage || S.A != NoValue)
    return;
  const CalleeFacts *Callee = Facts->find(S.Target, S.ThroughSlot);
  if (!Callee || !Callee->Variadic || !Callee->Format ||
      Callee->Format > Registers.IntegerArguments.size())
    return;
  const std::optional<FormatArguments> Named = passedFormat(
      *FixedImage, Values, *Body, *Facts, Registers,
      Body->Operands[S.FirstOperand + Callee->Format - 1], &Formats);
  if (!Named)
    return;
  const unsigned Floats = Named->floats();
  // A call that says how many floating registers it passes arguments in
  // passes a format that names as many.
  if (Registers.FloatArgumentCount != UINT32_MAX)
    if (const Value Count = heldFact(Registers.FloatArgumentCount);
        Count != NoValue && Values.isConstant(Count) &&
        (Values.constantBits(Count) & 0xFF) != Floats)
      return;
  S.FormatIntegers = static_cast<uint8_t>(Callee->Format + Named->integers());
  S.FormatFloats = static_cast<uint8_t>(Floats);
  Body->FormatsFloats |= Floats != 0;
}

// A tail jump may only need to promote a later argument in place.
// The value must come from the low bytes of the very word it replaces.
static bool promotesStackWord(const RegisterModel &Registers,
                              const ValueGraph &Values, Value Stored,
                              int64_t At) {
  if (Stored == NoValue)
    return false;
  const auto &Wide = Values.node(Stored);
  if (Wide.Kind != ValueKind::Operation || Wide.Size != Registers.stackWord() ||
      (Wide.Opcode != NdOp::INT_ZEXT && Wide.Opcode != NdOp::INT_SEXT))
    return false;
  const auto &Part = Values.node(Wide.A);
  return Part.Kind == ValueKind::Load && !Part.Aux && Part.Size < Wide.Size &&
         llvm::isPowerOf2_32(Part.Size) && Values.isStack(Part.A) &&
         Values.stackOffset(Part.A) == At + Registers.lowStackInset(Part.Size);
}

void BlockEvaluator::listStackArguments(uint32_t Id, bool Leaves,
                                        Value StackPointer, unsigned Released) {
  const unsigned Word = Registers.stackWord();
  const unsigned Address = Registers.AddressBytes;
  // A call's words start at the stack pointer, past any room the
  // convention keeps there for registers. A jump that leaves the function
  // has given its frame back: the words lie above the address the
  // function's own caller is returned to, as they did for it.
  const unsigned Past =
      Leaves ? Registers.StackArgumentsAtEntry : Registers.StackArgumentsFrom;
  const auto First = [&] {
    return Past ? Values.operation(NdOp::INT_ADD, Address, StackPointer,
                                   Values.constant(Past, Address))
                : StackPointer;
  };
  // Where arguments are pushed, what the call shows: the words from the
  // stack pointer up that the block stored since its last call, as far as
  // they go without a gap. A register a call must give back, stored as the
  // function found it, is a saved register and no argument: as the block
  // found it where no path from the function's start to the block may have
  // written it.
  const bool Pushed = Registers.ArgumentsOnStack;
  // A caller that releases its arguments in this block can also show
  // them. Require every released word to have been stored in this block,
  // below the entry stack pointer. Adjacent locals are still live.
  // On a tail jump the caller has no return site at which to release
  // words. With its frame given back, the consecutive argument slots
  // it rewrote above the return address show what it passes instead.
  const auto &Transfer = Body->Statements[Id];
  const bool Replaced = Leaves && Transfer.Kind == StatementKind::TailCall &&
                        Transfer.A == NoValue && !Transfer.ThroughSlot &&
                        callerReleasesArguments() &&
                        Values.isStack(StackPointer) &&
                        Values.stackOffset(StackPointer) == 0;
  const unsigned Limit =
      Pushed || Replaced ? fast::limits::kMaxStackArguments : Released;
  Value Top = Limit ? First() : NoValue;
  unsigned Shown = 0;
  if (Replaced ||
      (Limit && !Leaves &&
       (Pushed ? Values.isStackRelative(Top)
               : Values.isStack(Top) &&
                     Values.stackOffset(Top) <= -int64_t(Released) * Word)))
    for (int64_t At = Values.stackOffset(Top); Shown < Limit;) {
      const Value Stored = storedInFrame(At, Values.stackAfter(Top));
      if (Stored == NoValue)
        break;
      const ValueNode &N = Values.node(Stored);
      if ((Pushed ? N.Size % Word != 0 : N.Size != Word) ||
          (N.Kind == ValueKind::Entry && Registers.CallPreserved[N.A] &&
           N.B == Current &&
           !(N.A < 64 && ((writtenBefore(Current) >> N.A) & 1))))
        break;
      Shown += N.Size / Word;
      At += N.Size;
    }
  // On a convention with no skipped words, a later argument read
  // and promoted in place leaves the untouched earlier ones in their
  // incoming slots. Stop at the first intervening write.
  if (Replaced && !Registers.LeavesOutUntakenStackWords && Shown < Limit) {
    const auto &Block = Body->Blocks[Current];
    const uint32_t Writes = Block.IncomingStored & ~lowWords(Shown);
    if (Writes) {
      const unsigned K = llvm::countr_zero(Writes);
      if (K > Shown && K < Limit && ((Block.IncomingRead >> K) & 1)) {
        const int64_t At = Values.stackOffset(Top) + int64_t(K) * Word;
        if (promotesStackWord(Registers, Values,
                              storedInFrame(At, Values.stackAfter(Top)), At))
          Shown = K + 1;
      }
    }
  }
  // A callee whose parameters are known takes those; a variadic one at
  // least those, and so does one whose arguments were only counted, since
  // an argument may take more than a word. One whose facts are still to
  // come is read later. A jump to something nothing is known of passes on
  // what the function itself was passed. Where the outgoing words lie in
  // room the function's frame keeps for them, they are as likely its
  // lowest locals: only a callee known to take words is passed any, and
  // only those it takes.
  unsigned Count = !Released || Shown == Released ? Shown : 0;
  unsigned Taken = 0;
  // Whose shape says how wide each word's argument is.
  const ArgumentShape *Widths = nullptr;
  const StatedFunction *Stated = nullptr;
  if (Pushed && Leaves && Facts)
    if (const CalleeFacts *Own = Facts->find(Function->Entry, false)) {
      Count = Own->Arguments.Stack;
      Widths = &Own->Arguments;
    }
  {
    const Statement &S = Body->Statements[Id];
    if (Facts && S.A == NoValue) {
      if (const CalleeFacts *Callee = Facts->find(S.Target, S.ThroughSlot);
          Callee && Callee->ArgumentsKnown) {
        Taken = Callee->Arguments.Stack;
        Widths = &Callee->Arguments;
        Stated = Callee->Stated;
        // A partial register write can leave an unrelated incoming value
        // in the high bytes. Keep the full cell for subsequent instructions
        // and take only the declared part for this call.
        if (Callee->Declared)
          for (unsigned I = 0;
               I < Widths->Integers && I < Widths->RegisterBytes.size(); ++I) {
            const unsigned Bytes = Widths->RegisterBytes[I];
            Value &V = Body->Operands[S.FirstOperand + I];
            if (Bytes && Bytes < Address &&
                Values.node(V).Kind == ValueKind::Piece)
              V = Values.bytes(V, 0, Bytes);
          }
        Count = Pushed && (Callee->Variadic || Callee->Counted)
                    ? std::max<unsigned>(Taken, Shown)
                    : Taken;
        // A format names the arguments past either kind's registers too, a
        // word each.
        if (S.FormatIntegers) {
          const unsigned Integers = Registers.IntegerArguments.size();
          const unsigned Floats = Registers.positionalFloats();
          Taken = Count =
              (S.FormatIntegers > Integers ? S.FormatIntegers - Integers : 0) +
              (S.FormatFloats > Floats ? S.FormatFloats - Floats : 0);
          Widths = nullptr;
        }
      } else if (!Callee && !S.ThroughSlot && Facts->Later &&
                 Facts->Later(S.Target)) {
        Count = 0;
      }
    }
  }
  Count = std::min(Count, fast::limits::kMaxStackArguments);
  if (Count && Top == NoValue)
    Top = First();
  for (unsigned K = 0; K < Count; ++K) {
    // A word the callee does not take is passed as nothing.
    if (Widths && stackWordSkipped(*Widths, K)) {
      Body->Operands.push_back(NoValue);
      continue;
    }
    const Value At =
        Values.operation(NdOp::INT_ADD, Address, Top,
                         Values.constant(uint64_t(K) * Word, Address));
    unsigned Bytes = Widths ? stackArgumentBytes(*Widths, K, Word) : Word;
    unsigned Inset = Stated && Bytes < Word && !Registers.LittleEndian
                         ? statedStackInset(Registers, *Stated, K, Bytes)
                         : 0;
    // A word the block stored as wide as the callee reads it or wider, as
    // a push stores a whole word for a narrower argument, is passed as it
    // was stored: what the callee reads of it is that value's.
    if (Bytes < Word && Values.isStackRelative(At))
      if (const Value V =
              storedInFrame(Values.stackOffset(At), Values.stackAfter(At));
          V != NoValue) {
        const unsigned Stored = Values.node(V).Size;
        if (Stored > Bytes && Stored <= Word && Stored >= Inset + Bytes) {
          Bytes = Stored;
          Inset = 0;
        }
      }
    const Value Start = Inset
                            ? Values.operation(NdOp::INT_ADD, Address, At,
                                               Values.constant(Inset, Address))
                            : At;
    Body->Operands.push_back(loadAt(Start, Bytes, 0));
  }
  Statement &S = Body->Statements[Id];
  S.StackArguments = static_cast<uint8_t>(Count);
  S.StackArgumentsTaken = static_cast<uint8_t>(std::min(Taken, Count));
  S.OperandCount =
      static_cast<uint32_t>(Body->Operands.size()) - S.FirstOperand;
}

void BlockEvaluator::tellStackArguments(const FunctionGraph &Graph,
                                        const CallFacts &Known,
                                        FunctionBody &B) {
  Body = &B;
  Facts = &Known;
  Given = nullptr;
  const auto Lacks = [&](const Statement &S) {
    if ((S.Kind != StatementKind::Call && S.Kind != StatementKind::TailCall &&
         S.Kind != StatementKind::RunsInto) ||
        S.A != NoValue || S.ThroughSlot)
      return false;
    const CalleeFacts *Callee = Known.find(S.Target, false);
    return Callee && Callee->CameLater && Callee->ArgumentsKnown &&
           Callee->Arguments.Stack != 0;
  };
  for (uint32_t Id : Graph.Order) {
    BlockBody &Block = B.Blocks[Id];
    if (llvm::none_of(B.statements(Block), Lacks))
      continue;
    // The frame as each call found it, and the words above it stored to by
    // then, from the stores before the call.
    Current = Id;
    clearFrame();
    const uint32_t Stored = std::exchange(Block.IncomingStored, 0);
    for (uint32_t K = Block.FirstStatement, End = K + Block.StatementCount;
         K != End; ++K) {
      Statement &S = B.Statements[K];
      if (Lacks(S)) {
        // They follow its other operands, the last of which is the stack
        // pointer.
        const uint32_t From = S.FirstOperand;
        S.FirstOperand = static_cast<uint32_t>(B.Operands.size());
        for (uint32_t J = 0; J != S.OperandCount; ++J)
          B.Operands.push_back(Value(B.Operands[From + J]));
        Order = S.Order;
        listStackArguments(K, S.Kind != StatementKind::Call, B.Operands.back());
      }
      if (!S.ChangesMemory)
        continue;
      if (S.Kind != StatementKind::Store || S.Space != 0 ||
          !Values.isStackRelative(S.A)) {
        clearFrame();
        continue;
      }
      const int64_t Offset = Values.stackOffset(S.A);
      const uint32_t After = Values.stackAfter(S.A);
      storeInFrame(Offset, After, S.B);
      if (After == 0)
        Block.IncomingStored |= incomingWords(Offset, S.Size);
    }
    Block.IncomingStored = Stored;
  }
}

/// Whether \p Callee, what is known of a function called, or null, says that
/// it returns nothing, or a value of one register.
static bool returnsOne(const RegisterModel &Registers,
                       const CalleeFacts *Callee) {
  const StatedFunction *Known = Callee ? Callee->Stated : nullptr;
  if (!Known)
    return false;
  return Known->Returns == StatedFunction::Result::Integer
             ? Known->ResultBytes <=
                   Registers.cellBytes(Registers.IntegerResult)
             : Known->Returns != StatedFunction::Result::Unknown;
}

// For a function whose body was read, the cells it or its callees write;
// otherwise all the convention lets it.
uint64_t BlockEvaluator::writtenBy(const CallFacts &Facts,
                                   const CalleeFacts *Callee,
                                   va_t Target) const {
  uint64_t Written = Unpreserved;
  if (!CallsWriteAll) {
    if (Callee && Callee->WritesKnown)
      Written &= Callee->Writes;
    if (Facts.LaterWrites)
      Written &= Facts.LaterWrites(Target);
  }
  if (checksCookie(Facts, Target)) {
    // An x64 check rotates its argument, which a PE32 one only reads.
    Written &= AllFlags | (Registers.IntegerArguments.empty()
                               ? 0
                               : uint64_t(1) << Registers.IntegerArguments[0]);
  }
  return Written;
}

// Everything an evaluation reads of a callee has a place here, each as the
// evaluation uses it: what is not known often reads as something known does,
// and a body need not be read again to find that out.
bool BlockEvaluator::factsTaken(const CallFacts &Facts, va_t Target,
                                bool ThroughSlot, bool Bounds, bool Words,
                                llvm::SmallVectorImpl<uint64_t> &Taken) const {
  uint64_t Flags = 0;
  unsigned At = 0;
  const auto Flag = [&](uint64_t Bits, unsigned Width) {
    Flags |= Bits << At;
    At += Width;
    assert(At <= 64 && Bits <= llvm::maskTrailingOnes<uint64_t>(Width));
  };
  const auto Has = [&](const llvm::DenseSet<va_t> &Direct,
                       const llvm::DenseSet<va_t> &Slots) {
    return (ThroughSlot ? Slots : Direct).contains(Target);
  };
  const CalleeFacts *Callee = Facts.find(Target, ThroughSlot);
  // How it returns.
  Flag(!ThroughSlot && returnsOne(Registers, Callee), 1);
  Flag(Facts.joinsResult(Target, ThroughSlot), 1);
  // What its register arguments are cut to.
  const bool Declared = Callee && Callee->Declared;
  Flag(Declared, 1);
  Flag(Declared && Callee->Stated, 1);
  Flag(Declared ? Callee->Arguments.Integers : 0, 8);
  // The further arguments a format names, and the messages a lookup returns.
  const bool Shape = Callee && Callee->ArgumentsKnown;
  const uint8_t Format = Callee && Callee->Variadic ? Callee->Format : 0;
  Flag(Format, 8);
  Flag(Format && Shape, 1);
  Flag(Callee ? Callee->Messages : 0, 8);
  // The words it is passed on the stack. Where arguments are pushed, a call
  // of what nothing is known of passes the ones it shows, and one of a
  // function whose facts are still to come passes none yet.
  const unsigned Takes =
      Registers.ListsStackArguments && Shape ? Callee->Arguments.Stack : 0;
  const bool Told = Takes && !Words && !ThroughSlot && Callee->CameLater &&
                    tellsStackArguments();
  const bool Pushed = Registers.ArgumentsOnStack;
  Flag(Told ? 0 : Takes, 8);
  Flag(Shape ? Pushed && (Callee->Variadic || Callee->Counted)
             : (Pushed || callerReleasesArguments()) &&
                   (Callee || ThroughSlot || !Facts.Later ||
                    !Facts.Later(Target)),
       1);
  // Whether the caller's cleanup can be told, which only a listing asks.
  Flag(Pushed && !ThroughSlot && Facts.UnbalancedStack.contains(Target), 1);
  if (Registers.RebaseStack) {
    Flag(!ThroughSlot && Facts.StackInputs.contains(Target), 1);
    Flag(Has(Facts.StackResults, Facts.SlotStackResults), 1);
  }
  Taken.push_back(Flags);
  if (!ThroughSlot)
    Taken.push_back(writtenBy(Facts, Callee, Target));
  if (Declared) {
    uint64_t Bytes = 0;
    static_assert(sizeof(Callee->Arguments.RegisterBytes) == sizeof(Bytes));
    std::memcpy(&Bytes, Callee->Arguments.RegisterBytes.data(), sizeof(Bytes));
    Taken.push_back(Bytes);
  }
  if (Takes && !Told) {
    Taken.push_back(Callee->Arguments.StackWidths);
    Taken.push_back(Callee->Arguments.StackSkipped);
  }
  if (Pushed) {
    const llvm::DenseMap<va_t, int> &Known =
        ThroughSlot ? Facts.SlotPops : Facts.Pops;
    const auto Pops = Known.find(Target);
    Taken.push_back(
        static_cast<uint64_t>(Pops != Known.end() ? Pops->second
                              : ThroughSlot && Registers.CalleesMayTakeArguments
                                  ? CallFacts::UnknownPops
                                  : 0));
  }
  if (Bounds && !ThroughSlot) {
    const auto Bound = Facts.ResultBounds.find(Target);
    const bool Known = Bound != Facts.ResultBounds.end();
    Taken.push_back(Known);
    Taken.push_back(Known ? Bound->second : 0);
  }
  return Told;
}

void BlockEvaluator::ownFactsTaken(
    const CallFacts &Facts, va_t Entry, bool Leaves,
    llvm::SmallVectorImpl<uint64_t> &Taken) const {
  const CalleeFacts *Stated = Facts.stated(Entry);
  Taken.push_back(
      (Stated ? 1 + static_cast<uint64_t>(Stated->Stated->Returns) : 0) |
      uint64_t(Facts.joinsResult(Entry)) << 8 |
      uint64_t(Stated ? Stated->Stated->ResultBytes : 0) << 32);
  if (!Leaves || !Registers.ListsStackArguments || !Registers.ArgumentsOnStack)
    return;
  const CalleeFacts *Own = Facts.find(Entry, false);
  const unsigned Words = Own ? Own->Arguments.Stack : 0;
  Taken.push_back(Words);
  if (Words) {
    Taken.push_back(Own->Arguments.StackWidths);
    Taken.push_back(Own->Arguments.StackSkipped);
  }
}

void BlockEvaluator::snapshotResults(Statement &S) {
  S.FirstOperand = static_cast<uint32_t>(Body->Operands.size());
  for (uint32_t Cell : {Registers.IntegerResult, Registers.IntegerResultHigh,
                        Registers.FloatResult}) {
    Value V = Cell == UINT32_MAX ? NoValue : cell(Cell);
    // Callers know a result by the cells of the ranges.
    if (V != NoValue && Registers.holdsVector(Cell))
      V = Values.bytes(V, 0, VectorFile::PartBytes);
    Body->Operands.push_back(V);
  }
  // A floating result stated narrower than the register is its low bytes: a
  // function that converts to float writes a lane above them too. What an
  // earlier block left there stays the register, which the text looks up in
  // that block.
  if (OwnStated && OwnStated->Returns == StatedFunction::Result::Floating) {
    Value &Floating = Body->Operands[S.FirstOperand + 2];
    if (const ValueNode &N = Values.node(Floating);
        N.Kind != ValueKind::Entry && OwnStated->ResultBytes &&
        OwnStated->ResultBytes < N.Size)
      Floating = Values.bytes(Floating, 0, OwnStated->ResultBytes);
  }
  // Low bytes written over what the result register merely still held are
  // the whole result, but where the function is stated to return more.
  if (Registers.IntegerResult != UINT32_MAX && !ReturnsPair) {
    Value &Integer = Body->Operands[S.FirstOperand];
    if (const Value Low = Values.lowOnly(Integer); Low != NoValue) {
      if (!OwnStated || OwnStated->Returns != StatedFunction::Result::Integer ||
          OwnStated->ResultBytes <= Values.node(Low).Size)
        Integer = Values.zeroExtended(Low, Values.node(Integer).Size);
    }
  }
  // A function that returns a value of two registers gives back both
  // halves as its integer result.
  if (ReturnsPair) {
    Body->ReadsSecondResults = true;
    Value &Integer = Body->Operands[S.FirstOperand];
    const Value Second = Body->Operands[S.FirstOperand + 1];
    Integer = Registers.resultCellHoldsLowHalf()
                  ? Values.joined(Second, Integer)
                  : Values.joined(Integer, Second);
  }
  Body->Operands.push_back(cell(Registers.StackPointer));
  S.OperandCount =
      static_cast<uint32_t>(Body->Operands.size()) - S.FirstOperand;
}

void BlockEvaluator::markAllUnseen() {
  const FunctionGraph &G = *Graph;
  Unseen.assign(Function->Ops.size(), 0);
  // The number of a template is local to its table. A module save can
  // also change Extra, which the cached transfer does not record.
  Marks = Shared && Shared == Function->Ops.templates().get() &&
                  Registers.ModuleSave >= 64
              ? Shared->Lifts.get()
              : nullptr;
  // Until the reverse walk reaches a successor, it may read every flag.
  FlagsIn.assign(G.Blocks.size(), AllFlags);
  BlockWrites.assign(G.Blocks.size(), 0);
  RegisterWrites = 0;
  SeenOperations = 0;
  // Backwards over the order, which reaches a block's successors before
  // it but for the edges that close loops.
  for (uint32_t Id : llvm::reverse(G.Order))
    FlagsIn[Id] = markUnseen(Id, flagsOut(Id));
}

uint64_t BlockEvaluator::flagsOut(uint32_t Id) const {
  const FunctionGraph &G = *Graph;
  const Block &B = G.Blocks[Id];
  const ExploredInstruction &Last =
      Function->Instructions[B.First + B.Count - 1];
  // What a block of the function may read where it starts; every flag for
  // one not reached yet, which only an edge that closes a loop leads to.
  const auto At = [&](uint32_t To) {
    return To != NoBlock ? FlagsIn[To] : AllFlags;
  };
  // A way out of the function, by a return, a jump or a fall into another
  // function, a call that does not come back or a stop, passes on only
  // what calls keep: a caller reads any other flag as the call left it,
  // whatever the function wrote there. A computed jump may go anywhere.
  switch (Last.Leaves) {
  case Transfer::None:
    return B.Next != NoBlock ? At(B.Next) : KeptFlags;
  case Transfer::Jump:
    return Last.LeavesFunction ? KeptFlags : At(B.Taken);
  case Transfer::ConditionalJump:
    return (Last.LeavesFunction ? KeptFlags : At(B.Taken)) | At(B.Next);
  case Transfer::Return:
  case Transfer::Stop:
    return KeptFlags;
  case Transfer::IndirectJump:
    break;
  }
  return AllFlags;
}

uint64_t BlockEvaluator::markUnseen(uint32_t Id, uint64_t FlagsOut) {
  const Block &B = Graph->Blocks[Id];
  // Backwards over the block. Where it ends the flags of FlagsOut may be
  // read; inside it a flag is dead from a write back to the read or write
  // before it. A temporary lives within its instruction.
  // Count even outputs that are dead here. A loop needs all possible
  // writes, and the summary needs just the function's own register writes.
  uint64_t LiveFlags = FlagsOut, Own = 0, Extra = 0;
  for (uint32_t I = B.First + B.Count; I-- > B.First;) {
    const ExploredInstruction &Insn = Function->Instructions[I];
    if (Insn.Gap) {
      // Keep potential flag inputs alive and invalidate loop facts for
      // every cell the unknown operation may have written.
      LiveFlags = AllFlags;
      if (Insn.Leaves == Transfer::Stop)
        continue;
      for (uint64_t Offset : Function->Gaps.find(Insn.Address)->second.Writes) {
        uint32_t Cell;
        unsigned Within;
        if (Registers.locate(Offset, Cell, Within) && Cell < 64)
          Own |= uint64_t(1) << Cell;
      }
      continue;
    }
    // A callee that can take its arguments off the stack can also
    // change the stack pointer, even where a call normally preserves it.
    if (Insn.Calls) {
      Extra |= Unpreserved;
      if (Registers.CalleesMayTakeArguments && Registers.StackPointer < 64)
        Extra |= uint64_t(1) << Registers.StackPointer;
    }
    using Mark = LiftTemplates::Lift;
    Mark *Publish = nullptr;
    if (Insn.Template && Marks) {
      Mark &M = Marks[Insn.Template - 1];
      auto Status = M.Marked.load(std::memory_order_acquire);
      // Only the flags written by the lift can change which operations
      // survive. Other live flags flow through unchanged.
      if (Status == Mark::Ready && (LiveFlags & M.Own) == M.Out) {
        if (M.Seen != Insn.Count)
          std::memcpy(Unseen.data() + Function->Ops.offset(Insn), M.Dead,
                      Insn.Count);
        SeenOperations += M.Seen;
        LiveFlags = (LiveFlags & ~M.Own) | M.In;
        Own |= M.Own;
        continue;
      }
      // Never wait on a worker or overwrite a published result.
      if (Status == Mark::Empty &&
          M.Marked.compare_exchange_strong(Status, Mark::Filling,
                                           std::memory_order_relaxed)) {
        Publish = &M;
        M.Out = LiveFlags;
      }
    }
    const llvm::ArrayRef<WalkOp> Ops = Function->Ops[Insn];
    const size_t First = Function->Ops.offset(Insn);
    uint64_t LiveSlots = 0;
    LiveTemps.clear();
    uint64_t LocalWrites = 0, Reads = 0;
    unsigned Dead = 0;
    const uint64_t Prior = SeenOperations;
    for (size_t K = Ops.size(); K-- > 0;) {
      const WalkOp &Op = Ops[K];
      bool Seen = true;
      if (Op.Output.isTemp()) {
        if (const uint64_t Bit = InstructionTemps::bit(Op.Output.Offset)) {
          Seen = LiveSlots & Bit;
          LiveSlots &= ~Bit;
        } else {
          const auto Live = llvm::find(LiveTemps, Op.Output.Offset);
          Seen = Live != LiveTemps.end();
          if (Seen)
            LiveTemps.erase(Live);
        }
      } else if (Op.Output.isReg() && Op.Output.Size) {
        const WalkVar To = Op.written();
        uint32_t Cell = UINT32_MAX;
        const uint64_t Writes =
            Registers.cellsWritten(To.Offset, To.Size, Cell);
        // What a call returns, its callee wrote.
        if (Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL)
          LocalWrites |= Writes;
        // A new stack pointer names a different module save slot.
        if (Registers.ModuleSave < 64 && Cell == Registers.StackPointer)
          Extra |= uint64_t(1) << Registers.ModuleSave;
        if (Op.Output.Size == 1 && Writes && Registers.TruthValued[Cell]) {
          Seen = (LiveFlags >> Cell) & 1;
          LiveFlags &= ~(uint64_t(1) << Cell);
        }
      }
      // Any store can overlap that slot.
      if (Op.Opcode == NdOp::STORE && Registers.ModuleSave < 64)
        Extra |= uint64_t(1) << Registers.ModuleSave;
      if (!Seen && (isPure(Op.Opcode) || Op.Opcode == NdOp::LOAD)) {
        // Bypass a run of dead flag and temporary writes in one step.
        // Long uncached lifts resume at the next run if the byte fills.
        Dead = std::min<unsigned>(Dead + 1, UINT8_MAX);
        Unseen[First + K] = static_cast<uint8_t>(Dead);
        continue;
      }
      Dead = 0;
      ++SeenOperations;
      for (uint8_t J = 0; J < Op.NumInputs; ++J) {
        const WalkVar &In = Op.Inputs[J];
        if (In.isTemp()) {
          if (const uint64_t Bit = InstructionTemps::bit(In.Offset))
            LiveSlots |= Bit;
          else if (!llvm::is_contained(LiveTemps, In.Offset))
            LiveTemps.push_back(In.Offset);
        } else if (In.isReg() && In.Offset < FlagBytesEnd &&
                   (In.Offset >= FlagBytesBegin ||
                    In.Offset + In.Size > FlagBytesBegin)) {
          uint32_t Cell = 0;
          unsigned Within = 0;
          for (unsigned Byte = 0; Byte < In.Size; ++Byte)
            if (Registers.locate(In.Offset + Byte, Cell, Within) && Cell < 64 &&
                Registers.TruthValued[Cell]) {
              Reads |= uint64_t(1) << Cell;
              LiveFlags |= uint64_t(1) << Cell;
            }
        }
      }
    }
    Own |= LocalWrites;
    if (Publish) {
      // A read may require a flag even when it was dead on exit. Do not
      // cache unrelated live-through bits from the first occurrence.
      Publish->Out &= LocalWrites;
      Publish->In = LiveFlags & (LocalWrites | Reads);
      Publish->Own = LocalWrites;
      Publish->Seen = static_cast<uint8_t>(SeenOperations - Prior);
      if (Publish->Seen != Ops.size())
        std::memcpy(Publish->Dead, Unseen.data() + First, Ops.size());
      Publish->Marked.store(Mark::Ready, std::memory_order_release);
    }
  }
  RegisterWrites |= Own;
  BlockWrites[Id] = Own | Extra;
  return LiveFlags;
}

void BlockEvaluator::level(const WalkOp &Op, Value &A, Value &B) {
  const unsigned SizeA = Values.node(A).Size, SizeB = Values.node(B).Size;
  // An operand narrower than the width an operation works at is read as
  // the emulator of these operations reads it: with zeros above it, or
  // with its sign for a signed comparison. One wider is cut.
  const auto Unsigned = [&](Value V, unsigned Width) {
    const unsigned Size = Values.node(V).Size;
    return Size < Width   ? Values.zeroExtended(V, Width)
           : Size > Width ? Values.bytes(V, 0, Width)
                          : V;
  };
  const auto Signed = [&](Value V, unsigned Width) {
    return Values.node(V).Size < Width
               ? Values.operation(NdOp::INT_SEXT, Width, V)
               : V;
  };
  switch (Op.Opcode) {
  case NdOp::INT_ADD:
  case NdOp::INT_SUB:
  case NdOp::INT_MULT:
  case NdOp::INT_AND:
  case NdOp::INT_OR:
  case NdOp::INT_XOR:
    if (Op.Output.Size <= 8 &&
        (SizeA != Op.Output.Size || SizeB != Op.Output.Size)) {
      A = Unsigned(A, Op.Output.Size);
      B = Unsigned(B, Op.Output.Size);
    }
    return;
  case NdOp::INT_EQUAL:
  case NdOp::INT_NOTEQUAL:
  case NdOp::INT_LESS:
  case NdOp::INT_LESSEQUAL:
    if (SizeA != SizeB && SizeA <= 8 && SizeB <= 8) {
      A = Unsigned(A, std::max(SizeA, SizeB));
      B = Unsigned(B, std::max(SizeA, SizeB));
    }
    return;
  case NdOp::INT_SLESS:
  case NdOp::INT_SLESSEQUAL:
    if (SizeA != SizeB && SizeA <= 8 && SizeB <= 8) {
      A = Signed(A, std::max(SizeA, SizeB));
      B = Signed(B, std::max(SizeA, SizeB));
    }
    return;
  case NdOp::INT_CARRY:
  case NdOp::INT_SOVF:
  case NdOp::INT_SBOR:
    // These work at the width of their first operand.
    if (SizeA != SizeB && SizeA <= 8)
      B = Unsigned(B, SizeA);
    return;
  default:
    return;
  }
}

// A computation or a load from outside the frame can survive a cut.
// Incoming arguments begin above the return slot. A post-call address
// with unknown cleanup cannot establish such a slot.
static bool isPreparedValue(const ValueGraph &Values, Value V) {
  const ValueNode &N = Values.node(V);
  if (N.Kind != ValueKind::Load)
    return N.Kind == ValueKind::Constant || N.Kind == ValueKind::Operation;
  return !Values.isStackRelative(N.A) ||
         (Values.isStack(N.A) &&
          Values.stackOffset(N.A) >= Values.node(N.A).Size);
}

Value neverd::fast::cellAtEnd(const RegisterModel &Registers,
                              const FunctionBody &Body, ValueGraph &Values,
                              uint32_t Block, uint32_t Cell) {
  const BlockBody &B = Body.Blocks[Block];
  for (const CellValue &Out : Body.outs(B))
    if (Out.Cell == Cell)
      return Out.V;
  const unsigned Width = Registers.cellBytes(Cell);
  if (Cell < 64 ? (B.Lost >> Cell) & 1
                : B.WideLost && !Registers.CallPreserved[Cell]) {
    // What a call of the block left there.
    const uint32_t Results[3] = {Registers.IntegerResult,
                                 Registers.IntegerResultHigh,
                                 Registers.FloatResult};
    for (unsigned K = 0; K < 3; ++K)
      if (Cell == Results[K] && B.ResultOf[K] != NoStatement)
        return Values.result(B.ResultOf[K], K, Width);
    return Values.clobbered(B.LastCall, Cell, Width);
  }
  for (const CellValue &Fact : Body.known(B))
    if (Fact.Cell == Cell)
      return Fact.V;
  return Values.entry(Cell, Block, Width);
}

namespace {

// The consecutive bytes that initialize a local string through its
// terminator. Do not extend the buffer to an adjacent local merely because
// another byte-sized variable follows it.
uint32_t initializedStringBytes(const FunctionGraph &Graph,
                                const FunctionBody &Body,
                                const ValueGraph &Values, uint32_t Call,
                                int64_t Base) {
  uint32_t At = Body.Statements[Call].Block;
  uint32_t End = Call;
  int64_t Next = 0;
  uint32_t Span = 0;
  unsigned Budget = fast::limits::kMaxSourceValues;
  for (unsigned Depth = 0; Depth < fast::limits::kMaxGuardChain; ++Depth) {
    const BlockBody &B = Body.Blocks[At];
    while (End > B.FirstStatement) {
      if (Budget-- == 0)
        return 0;
      const Statement &S = Body.Statements[--End];
      if (!S.ChangesMemory)
        continue;
      if (S.Kind != StatementKind::Store || S.Space || S.Size != 1 ||
          !Values.isStack(S.A))
        return 0;
      const int64_t Offset = Values.stackOffset(S.A);
      if (Offset < Base || Offset >= 0)
        return 0;
      if (!Span) {
        if (Values.asConstant(S.B) != 0)
          return 0;
        Span = static_cast<uint32_t>(Offset - Base + 1);
      } else if (Offset != Next)
        return 0;
      if (Offset == Base)
        return Span;
      Next = Offset - 1;
    }
    const Block &G = Graph.Blocks[At];
    if (G.PredCount != 1 || G.ExceptionEntry || At == Graph.Entry)
      break;
    At = Graph.preds(G).front();
    const BlockBody &Pred = Body.Blocks[At];
    End = Pred.FirstStatement + Pred.StatementCount;
  }
  return 0;
}

// Use equality only on its own edge, with the value the register
// actually carries across it. A delay slot can replace the tested value.
Value indexOnEdge(const FunctionGraph &Graph, const FunctionBody &Body,
                  const ValueGraph &Values, uint32_t Pred, uint32_t To,
                  Value V) {
  const Block &P = Graph.Blocks[Pred];
  const auto Statements = Body.statements(Body.Blocks[Pred]);
  if ((P.Taken == To) == (P.Next == To) || P.CaseCount || Statements.empty() ||
      Statements.back().Kind != StatementKind::Branch)
    return V;
  const Value Test = Statements.back().A;
  if (!Values.isOperation(Test,
                          P.Taken == To ? NdOp::INT_EQUAL : NdOp::INT_NOTEQUAL))
    return V;
  const ValueNode &C = Values.node(Test);
  if (C.A != V && C.B != V)
    return V;
  const Value Other = C.A == V ? C.B : C.A;
  if (Values.isConstant(Other) && !Values.node(Other).Aux &&
      Values.node(Other).Size == Values.node(V).Size)
    return Other;
  return V;
}

// A branch can append one byte and increment an index, or leave it alone.
// At a join keep the displacement common to every path and the largest
// constant reached on any path. A length contributes only an observed span.
struct FrameIndices {
  uint32_t Bias = 0;
  uint32_t Last = 0;
  uint32_t StringBytes = 0;
};

std::optional<FrameIndices>
frameByteRange(const RegisterModel &Registers, const ImageNames &Names,
               const FunctionGraph &Graph, const FunctionBody &Body,
               ValueGraph &Values, Value Index, int64_t Offset) {
  // Paths that append individual bytes repeatedly meet at the same
  // register. Visit each value once. A revisit before it is known is a
  // cycle, for which this proof gives no range.
  const unsigned Word = Registers.AddressBytes;
  llvm::SmallDenseMap<Value, std::optional<FrameIndices>, 16> Seen;
  auto Visit = [&](auto &&Self, Value V) -> std::optional<FrameIndices> {
    if (auto It = Seen.find(V); It != Seen.end())
      return It->second;
    if (Seen.size() >= fast::limits::kMaxSourceValues)
      return std::nullopt;
    Seen.try_emplace(V, std::nullopt);
    // cellAtEnd can grow the value graph.
    const ValueNode N = Values.node(V);
    if (N.Size != Word)
      return std::nullopt;
    FrameIndices Range;
    if (const auto C = Values.asConstant(V)) {
      if (*C > INT32_MAX)
        return std::nullopt;
      Range.Last = static_cast<uint32_t>(*C);
    } else if (N.Kind == ValueKind::Entry) {
      const Block &B = Graph.Blocks[N.B];
      if (B.Dominator == NoBlock || B.ExceptionEntry || !B.PredCount ||
          B.PredCount > fast::limits::kMaxSourceValues)
        return std::nullopt;
      Range.Bias = UINT32_MAX;
      for (uint32_t Pred : Graph.preds(B)) {
        if (!Body.Blocks[Pred].Evaluated)
          return std::nullopt;
        const Value Out = cellAtEnd(Registers, Body, Values, Pred, N.A);
        const auto Path =
            Self(Self, indexOnEdge(Graph, Body, Values, Pred, N.B, Out));
        if (!Path)
          return std::nullopt;
        Range.Bias = std::min(Range.Bias, Path->Bias);
        Range.Last = std::max(Range.Last, Path->Last);
        Range.StringBytes = std::max(Range.StringBytes, Path->StringBytes);
      }
    } else if (Values.isOperation(V, NdOp::INT_ADD)) {
      const bool Left = Values.isConstant(N.A);
      const Value Delta = Left ? N.A : N.B;
      const auto Add = Values.asConstant(Delta);
      if (!Add || Values.node(Delta).Size != Word)
        return std::nullopt;
      const auto Base = Self(Self, Left ? N.B : N.A);
      if (!Base || Base->StringBytes || *Add > INT32_MAX - Base->Last)
        return std::nullopt;
      Range.Bias = Base->Bias + static_cast<uint32_t>(*Add);
      Range.Last = Base->Last + static_cast<uint32_t>(*Add);
    } else if (N.Kind == ValueKind::Result && N.B == 0) {
      // On normal return from strlen(buf), buf + length addresses the
      // terminator in that same object. A different argument or a truncated
      // result gives no such guarantee.
      const Statement &S = Body.Statements[N.A];
      if (S.Kind != StatementKind::Call || S.A || !S.ThroughSlot ||
          Registers.IntegerArguments.empty() || Body.operands(S).empty())
        return std::nullopt;
      const std::string *Name = Names.importAt(S.Target);
      const Value Arg = Body.operands(S).front();
      if (!Name || *Name != "strlen" || !Values.isStack(Arg) ||
          Values.node(Arg).Size != Word || Values.stackOffset(Arg) != Offset)
        return std::nullopt;
      Range.StringBytes = std::max(
          1u, initializedStringBytes(Graph, Body, Values, N.A, Offset));
    } else {
      return std::nullopt;
    }
    Seen[V] = Range;
    return Range;
  };
  return Visit(Visit, Index);
}

// In a byte write to buf[i], a compiler may form the buffer's frame offset
// in pieces. Prove the final address without treating each summand as a
// pointer the function could have handed to another operation.
Value frameByteAddress(const RegisterModel &Registers, const ImageNames &Names,
                       const FunctionGraph &Graph, const FunctionBody &Body,
                       ValueGraph &Values, Value Address, uint32_t &Span) {
  const unsigned Word = Registers.AddressBytes;
  if (!Values.isOperation(Address, NdOp::INT_ADD))
    return NoValue;
  Value Frame = NoValue, Index = NoValue;
  int64_t Offset = 0;
  llvm::SmallVector<Value, 8> Terms{Address};
  unsigned Budget = fast::limits::kMaxAddressTerms;
  while (!Terms.empty()) {
    if (Budget-- == 0)
      return NoValue;
    const Value Term = Terms.pop_back_val();
    const ValueNode &N = Values.node(Term);
    if (N.Size != Word)
      return NoValue;
    if (Values.isOperation(Term, NdOp::INT_ADD)) {
      Terms.push_back(N.A);
      Terms.push_back(N.B);
    } else if (Values.isStack(Term)) {
      if (Frame != NoValue)
        return NoValue;
      Frame = Term;
    } else if (Values.isConstant(Term)) {
      if (llvm::AddOverflow(Offset, Values.signedConstant(Term), Offset))
        return NoValue;
    } else {
      if (Index != NoValue)
        return NoValue;
      Index = Term;
    }
  }
  if (!Frame || !Index ||
      llvm::AddOverflow(Offset, Values.stackOffset(Frame), Offset) ||
      !llvm::isIntN(Word * 8, Offset) || Offset >= 0)
    return NoValue;
  const auto Range =
      frameByteRange(Registers, Names, Graph, Body, Values, Index, Offset);
  if (!Range || Offset + Range->Last >= 0)
    return NoValue;
  const uint32_t Bias = Range->Bias;
  const uint32_t Bytes = std::max(Range->Last - Bias + 1, Range->StringBytes);
  Offset += Bias;
  if (Offset < Values.stackOffset(Frame))
    return NoValue;
  // Never subsume an independently saved word in an inferred buffer.
  // Keep the old expression if the frame needs more than a linear scan.
  if (Body.FrameStores.size() > fast::limits::kMaxLinearFrameSlots)
    return NoValue;
  for (uint32_t Id : Body.FrameStores) {
    const Statement &Store = Body.Statements[Id];
    if (Store.Size > 1 &&
        frameSlotsOverlap(Offset, Bytes, Values.stackOffset(Store.A),
                          Store.Size))
      return NoValue;
  }
  if (Bias)
    Index = Values.operation(NdOp::INT_SUB, Word, Index,
                             Values.constant(Bias, Word));
  if (Bytes > 1)
    Span = Bytes;
  return Values.operation(NdOp::INT_ADD, Word, Values.stack(Offset, Word),
                          Index);
}

} // namespace

void neverd::fast::normalizeFrameByteStores(const BinaryImage &Image,
                                            const RegisterModel &Registers,
                                            const ImageNames &Names,
                                            const FunctionGraph &Graph,
                                            FunctionBody &Body,
                                            ValueGraph &Values) {
  if (!isMIPSO32(Image.Arch) || !Image.isELF() ||
      Image.getPointerSize() != Registers.AddressBytes)
    return;
  for (Statement &S : Body.Statements)
    if (S.Kind == StatementKind::Store && S.Space == 0 && S.Size == 1)
      if (const Value Address = frameByteAddress(
              Registers, Names, Graph, Body, Values, S.A, S.IndexedFrameBytes))
        S.A = Address;
}

bool FunctionBody::hasIndependentEffect(const ValueGraph &Values,
                                        bool IncludeStack) const {
  return llvm::any_of(Statements, [&](const Statement &S) {
    if (S.Kind != StatementKind::Store)
      return S.Kind == StatementKind::Atomic ||
             S.Kind == StatementKind::Intrinsic ||
             (IncludeStack && S.Kind == StatementKind::Call);
    if (S.Space || !Values.isStackRelative(S.A))
      return true;
    // A push after advancing ESP can overwrite the incoming return
    // address or an argument. Even a register copy is observable there.
    // A displacement from an unresolved call has no such origin.
    if (Values.isStack(S.A)) {
      if (Values.stackOffset(S.A) >= 0)
        return true;
      // A push can be the only use of a load from outside the frame.
      // The read precedes the disputed call and needs no cleanup fact.
      if (Values.node(S.B).Kind == ValueKind::Load)
        return isPreparedValue(Values, S.B);
    }
    return IncludeStack && isPreparedValue(Values, S.B);
  });
}

// A whole, ordinary load of the incoming return slot. A location
// relative to an unresolved cleanup has no such interpretation.
static bool readsReturnSlot(const ValueGraph &Values, const ValueNode &N,
                            unsigned Width) {
  return N.Kind == ValueKind::Load && !N.Aux && N.Size == Width &&
         Values.isStack(N.A) && Values.stackOffset(N.A) == 0;
}

// A register assignment has no statement of its own. Mark the actual
// write while the lift is available, never a zero-length stop.
static va_t lastWriter(const ExploredFunction &Function,
                       const RegisterModel &Registers, uint32_t Cell,
                       llvm::ArrayRef<ExploredInstruction> Prefix) {
  if (Cell < 64)
    for (const auto &Insn : llvm::reverse(Prefix))
      for (const WalkOp &Op : Function.Ops[Insn]) {
        const WalkVar To = Op.written();
        uint32_t First;
        if (To.isReg() && To.Size &&
            (Registers.cellsWritten(To.Offset, To.Size, First) &
             (uint64_t(1) << Cell)))
          return Insn.Address;
      }
  return InvalidVA;
}

void FunctionBody::recordIncomingCopy(const ExploredFunction &Function,
                                      const ValueGraph &Values,
                                      const RegisterModel &Registers,
                                      bool KeepStackWork) {
  if (Statements.size() != 1 || Statements.front().Kind != StatementKind::Gap)
    return;
  uint32_t Copy = UINT32_MAX;
  for (const auto &Out : Outs) {
    if (KeepStackWork && Out.Cell == Registers.StackPointer &&
        Values.isStack(Out.V) && Values.stackOffset(Out.V) > 0)
      continue;
    const auto &N = Values.node(Out.V);
    const bool Argument =
        llvm::is_contained(Registers.IntegerArguments, Out.Cell);
    if (Copy != UINT32_MAX || Out.Cell == Registers.StackPointer ||
        Registers.cellBytes(Out.Cell) != Registers.AddressBytes ||
        N.Size != Registers.AddressBytes)
      return;
    // A whole preserved input copied to an argument register stands on
    // its own when the frame is untouched. It proves no callee signature.
    const bool Forwarded =
        Argument && Outs.size() == 1 && N.Kind == ValueKind::Entry &&
        N.B == Statements.front().Block && N.A != Out.Cell &&
        N.A != Registers.StackPointer && Registers.CallPreserved[N.A];
    if (!Forwarded &&
        !(KeepStackWork && (Registers.CallPreserved[Out.Cell] || Argument) &&
          readsReturnSlot(Values, N, Registers.AddressBytes)))
      return;
    Copy = Out.Cell;
  }
  const auto Prefix =
      llvm::ArrayRef<ExploredInstruction>(Function.Instructions).drop_back();
  if (const va_t At = lastWriter(Function, Registers, Copy, Prefix);
      At != InvalidVA)
    BeforeCall = {Statements.front().Block, Copy, At};
}

// At a runtime exit the flow keeps written registers live. Require a
// complete value from this block that survives up to the transfer.
uint32_t BlockEvaluator::preparedRegister(bool IncludeSaved) const {
  const auto Prepared = [&](uint32_t Cell) {
    const CellState &S = Cells[Cell];
    if (S.Stamp <= lostTick(Cell) || S.Part || S.Low != NoValue ||
        S.V == NoValue || Values.node(S.V).Size != Registers.cellBytes(Cell))
      return false;
    if (isPreparedValue(Values, S.V))
      return true;
    if (!IncludeSaved)
      return false;
    // The old word must still be saved when a register takes the
    // incoming return word, or an argument register takes a different
    // preserved register. A register copy by itself is insufficient.
    const auto &N = Values.node(S.V);
    // This assignment precedes the call. An incoming argument still
    // supplies its value here even if the call could later destroy it.
    const auto IsArgument = [&](uint32_t C) {
      return llvm::is_contained(Registers.IntegerArguments, C);
    };
    if (!readsReturnSlot(Values, N, Registers.AddressBytes) &&
        !(N.Kind == ValueKind::Entry && N.B == Current && N.A != Cell &&
          N.A != Registers.StackPointer && IsArgument(Cell) &&
          (Registers.CallPreserved[N.A] || IsArgument(N.A))))
      return false;
    const CellState &Stack = Cells[Registers.StackPointer];
    const int64_t Slot = -int64_t(Registers.AddressBytes);
    if (Stack.Part || Stack.Low != NoValue || !Values.isStack(Stack.V) ||
        Values.stackOffset(Stack.V) > Slot)
      return false;
    const auto SavedAt = [&](int64_t At) {
      const ValueNode &Saved = Values.node(storedInFrame(At, 0));
      return Saved.Kind == ValueKind::Entry && Saved.A == Cell &&
             Saved.B == Current && Saved.Size == N.Size;
    };
    // The register receiving the original return word may itself be
    // the last one pushed. An unrelated save proves nothing about it.
    const int64_t At = Values.stackOffset(Stack.V);
    return SavedAt(Slot) ||
           (At < Slot && At % Slot == 0 &&
            readsReturnSlot(Values, N, Registers.AddressBytes) && SavedAt(At));
  };
  for (uint32_t Cell : Registers.IntegerArguments)
    if (Prepared(Cell))
      return Cell;
  // A frame register can hold an incoming argument rather than a frame
  // address. Require a complete load above the original return slot.
  if (IncludeSaved && Registers.FramePointer < Registers.CellCount &&
      Prepared(Registers.FramePointer)) {
    const auto &N = Values.node(Cells[Registers.FramePointer].V);
    if (N.Kind == ValueKind::Load && Values.isStack(N.A))
      return Registers.FramePointer;
  }
  // An unfinished PE32 path can also leave a computation in a saved
  // register. Exclude frame setup and copies of incoming values.
  if (IncludeSaved)
    for (uint32_t Cell = 0; Cell < Registers.CellCount && Cell < 64; ++Cell)
      if (Registers.CallPreserved[Cell] && Cell != Registers.StackPointer &&
          Cell != Registers.FramePointer &&
          Registers.cellBytes(Cell) == Registers.AddressBytes && Prepared(Cell))
        return Cell;
  return UINT32_MAX;
}

bool BlockEvaluator::copiedReturnAt(Value Top) const {
  if (!Values.isStack(Top))
    return false;
  const int64_t Slot = -int64_t(Registers.AddressBytes);
  // Other saves may separate the restored register from the word RET
  // consumes. Prove the copy at the actual top of the stack.
  const int64_t At = Values.stackOffset(Top);
  if (At > 2 * Slot || At % Slot ||
      !readsReturnSlot(Values, Values.node(storedInFrame(At, 0)),
                       Registers.AddressBytes))
    return false;
  const Value SavedCellValue = storedInFrame(Slot, 0);
  const auto &Saved = Values.node(SavedCellValue);
  if (Saved.Kind != ValueKind::Entry || Saved.B != Current ||
      Saved.Size != Registers.AddressBytes)
    return false;
  const CellState &S = Cells[Saved.A];
  return S.Stamp > lostTick(Saved.A) && !S.Part && S.Low == NoValue &&
         S.V == SavedCellValue;
}

void BlockEvaluator::recordRegisterWriter() {
  const auto Gap = Function->Gaps.find(InstructionAt);
  const bool StackStop =
      Gap != Function->Gaps.end() && Gap->second.StackBoundary;
  if (StackStop && Body->Unknowns.empty() &&
      Registers.StackPointer < Cells.size()) {
    const CellState &Stack = Cells[Registers.StackPointer];
    if (!Stack.Part && Stack.Low == NoValue && copiedReturnAt(Stack.V))
      Body->FirstExposedSlot = Values.stackOffset(Stack.V);
  }
  const uint32_t Cell = preparedRegister(StackStop);
  if (Cell >= 64)
    return;
  const Block &B = Graph->Blocks[Current];
  const auto Prefix =
      llvm::ArrayRef<ExploredInstruction>(Function->Instructions)
          .slice(B.First, Instruction - 1 - B.First);
  if (const va_t At = lastWriter(*Function, Registers, Cell, Prefix);
      At != InvalidVA)
    Body->BeforeCall = {Current, Cell, At};
}

// Check the surviving register writes while the failing block still owns
// its cells. The next attempt rebuilds from the entry and must establish
// an independent effect again, without the disputed return.
bool BlockEvaluator::canStopBeforeReturn(Value Top) const {
  if (!AllowSymbolicStack)
    return false;
  // Pending cleanups can still depend on the return. In that case
  // require an independent effect outside the disputed stack.
  if (!Body->Unknowns.empty())
    return Body->hasIndependentEffect(Values, false);
  // A later arm may not have been evaluated yet.
  if (Graph->Order.size() > 1 || Body->hasIndependentEffect(Values, true))
    return true;
  if (FailedReturn != ReturnStackFailure::Displaced)
    return false;
  if (preparedRegister(true) != UINT32_MAX || copiedReturnAt(Top))
    return true;
  // An explicit adjustment can stand alone even where RET cannot be
  // quoted. Exclude implicit movement such as a pop or frame teardown.
  if (Values.stackOffset(Top) <= 0 || Instruction < 2 ||
      Instruction != Function->Instructions.size())
    return false;
  for (const auto &Insn :
       llvm::ArrayRef<ExploredInstruction>(Function->Instructions).drop_back())
    if (Insn.Gap || Insn.Calls || Insn.Leaves != Transfer::None ||
        !llvm::all_of(Function->Ops[Insn],
                      [](const WalkOp &Op) { return isPure(Op.Opcode); }))
      return false;
  return true;
}

// The listing may encounter a shared epilogue with a different incoming
// frame. Stop that path at the actual near RET. Never turn it into a C
// return or use it to infer a cleanup. A fragment can also unwind its
// incoming frame without having established one in this entry.
bool BlockEvaluator::keepMachineReturn(const ExploredInstruction &Insn,
                                       Value Top) {
  if (!AllowSymbolicStack || !FixedImage || FixedImage->Arch != Arch::X86 ||
      FixedImage->Format != BinaryFormat::COFF ||
      Insn.Leaves != Transfer::Return || Insn.FallsIntoEntry ||
      (Insn.Size != 1 && Insn.Size != 3))
    return false;
  // A frame teardown such as LEAVE has popped one word from the
  // incoming EBP. This proves the source of ESP, not the return address.
  const auto UsesIncomingFrame = [&] {
    const ValueNode &Add = Values.node(Top);
    if (Add.Kind != ValueKind::Operation || Add.Opcode != NdOp::INT_ADD ||
        Add.Size != Registers.AddressBytes)
      return false;
    const ValueNode &Frame = Values.node(Add.A);
    const auto Advance = Values.asConstant(Add.B);
    // A pointer passed on the stack can supply a whole saved context.
    // Require consecutive full words from that pointer, still held in
    // distinct saved registers. This proves the restores, not the target.
    if (Frame.Kind == ValueKind::Load && !Frame.Aux &&
        Frame.Size == Registers.AddressBytes && Values.isStack(Frame.A) &&
        Values.stackOffset(Frame.A) >= Registers.AddressBytes && Advance) {
      const unsigned Word = Registers.AddressBytes;
      const uint64_t Words = *Advance / Word;
      if (*Advance % Word || Words < 2 ||
          Words > std::numeric_limits<uint64_t>::digits)
        return false;
      uint64_t Restored = 0;
      for (uint32_t Cell = 0; Cell < Registers.CellCount; ++Cell) {
        const auto &S = Cells[Cell];
        if (!Registers.CallPreserved[Cell] || Cell == Registers.StackPointer ||
            Registers.cellBytes(Cell) != Word || S.Stamp <= lostTick(Cell) ||
            S.Part || S.Low != NoValue || S.V == NoValue)
          continue;
        const ValueNode &Load = Values.node(S.V);
        if (Load.Kind != ValueKind::Load || Load.Aux || Load.Size != Word)
          continue;
        if (Load.A == Add.A) {
          Restored |= 1;
          continue;
        }
        const ValueNode &At = Values.node(Load.A);
        if (At.Kind == ValueKind::Operation && At.Opcode == NdOp::INT_ADD &&
            At.A == Add.A && At.Size == Word)
          if (const auto Offset = Values.asConstant(At.B);
              Offset && *Offset < *Advance && !(*Offset % Word))
            Restored |= uint64_t(1) << (*Offset / Word);
      }
      return llvm::popcount(Restored) == Words;
    }
    if (Advance != Registers.AddressBytes || Frame.Kind != ValueKind::Entry)
      return false;
    // A jump to a separate epilogue gives the cell a new block entry.
    // It still holds the incoming frame only if no predecessor wrote it.
    if (Frame.B != Graph->Entry &&
        (Frame.B != Current || Frame.A >= 64 ||
         (writtenBefore(Current) & (uint64_t(1) << Frame.A))))
      return false;
    if (Frame.A == Registers.FramePointer)
      return true;
    // Another saved register can supply the frame. Require that it
    // actually reloads its own word from that same incoming address.
    if (Frame.A >= Cells.size() || !Registers.CallPreserved[Frame.A])
      return false;
    const auto &State = Cells[Frame.A];
    if (State.Stamp <= lostTick(Frame.A) || State.Part || State.Low != NoValue)
      return false;
    const auto &Restored = Values.node(State.V);
    return Restored.Kind == ValueKind::Load && Restored.Aux == 0 &&
           Restored.Size == Registers.AddressBytes && Restored.A == Add.A;
  };
  // A copy of the return word can sit below a register save. The
  // saved register must again hold that word and the copy
  // must still occupy the exact word consumed by RET.
  // PUSH r32 followed by RET imm16 transfers through the register.
  // The nonzero adjustment advances ESP beyond its entry position,
  // even though RET reads the word immediately below that position.
  // Require both the exact adjacent push and its surviving stack word.
  const auto AdjustedTransfer = [&] {
    const int64_t Slot = -int64_t(Registers.AddressBytes);
    if (!Insn.Pops || Insn.Size != 3 || Insn.Address != Function->Entry + 1 ||
        Function->Instructions.size() != 2 || Values.stackOffset(Top) != Slot)
      return false;
    const auto &Word = Values.node(storedInFrame(Slot, 0));
    if (Word.Kind != ValueKind::Entry || Word.B != Graph->Entry ||
        Word.Size != Registers.AddressBytes || Word.A == Registers.StackPointer)
      return false;
    const auto Push = readImmutableCodeBytes(*FixedImage, Function->Entry, 1);
    return Push && (Push->front() & 0xf8) == 0x50;
  };
  // ESP above the incoming address has already passed it. Below
  // it, require an independent effect or register value beyond frame setup.
  // With no frame origin, a complete register write or external store
  // can still stand alone. A symbolic post-call position cannot prove
  // a displaced return.
  // A direct call or a call through a full pointer loaded outside
  // the frame remains observable when a later instruction replaces
  // ESP. Its cleanup must still pass the ordinary checks.
  const auto HasIndependentCall = [&] {
    return llvm::any_of(Body->Statements, [&](const Statement &S) {
      if (S.Kind != StatementKind::Call)
        return false;
      if (S.A == NoValue)
        return true;
      const ValueNode &Pointer = Values.node(S.A);
      return Pointer.Kind == ValueKind::Load && !Pointer.Aux &&
             Pointer.Size == Registers.AddressBytes &&
             !Values.isStackRelative(Pointer.A);
    });
  };
  const bool ThroughPush =
      !Body->UnverifiedReturn && Values.isStack(Top) && AdjustedTransfer();
  const bool KeepEffects =
      !Body->UnverifiedReturn &&
      (Values.isStack(Top)
           ? Values.stackOffset(Top) > 0 || copiedReturnAt(Top) ||
                 ThroughPush || preparedRegister(true) != UINT32_MAX ||
                 Body->hasIndependentEffect(Values, true)
           : !basedStack(Top) && (preparedRegister() != UINT32_MAX ||
                                  Body->hasIndependentEffect(Values, false) ||
                                  HasIndependentCall()));
  if (!KeepEffects && Insn.Address >= Function->Entry &&
      !Function->OverlappingStreams && !UsesIncomingFrame() &&
      !Body->UnverifiedReturn && !llvm::any_of(Graph->Order, [&](uint32_t Id) {
        const Block &B = Graph->Blocks[Id];
        const auto &Last = Function->Instructions[B.First + B.Count - 1];
        return Last.Leaves == Transfer::ConditionalJump || B.CaseCount;
      }))
    return false;
  // The loader knows the extent of PE32 fixups. A preceding four-byte
  // field can end just before this instruction without changing its bytes.
  const auto Bytes =
      readImmutableCodeBytes(*FixedImage, Insn.Address, Insn.Size);
  if (!Bytes || (Insn.Size == 1 ? Bytes->front() != 0xc3
                                : Bytes->front() != 0xc2 ||
                                      llvm::support::endian::read16le(
                                          Bytes->data() + 1) != Insn.Pops))
    return false;
  const uint32_t Id = addStatement(StatementKind::Gap, Insn.Address);
  Body->Statements[Id].Jump = JumpKind::Runtime;
  Body->UnverifiedReturn = true;
  if (ThroughPush)
    Body->FirstExposedSlot = Values.stackOffset(Top);
  return true;
}

bool BlockEvaluator::divisionFits(llvm::ArrayRef<Value> Operands) const {
  // A dividend that is a number of half its width at most, widened as the
  // division reads it, by a constant.
  if (Operands.size() != 3)
    return false;
  const ValueNode &Dividend = Values.node(Operands[0]);
  const std::optional<uint64_t> By = Values.asConstant(Operands[1]);
  const std::optional<uint64_t> Signed = Values.asConstant(Operands[2]);
  const bool Zeros = Values.isOperation(Operands[0], NdOp::INT_ZEXT);
  if (!By || *By == 0 || !Signed ||
      !(Zeros || Values.isOperation(Operands[0], NdOp::INT_SEXT)))
    return false;
  const unsigned Bytes = Values.node(Operands[1]).Size;
  const unsigned Half = Values.node(Dividend.A).Size;
  if (*Signed == 0)
    return Zeros && Half <= Bytes;
  // By minus one the least number has no quotient, and what was widened with
  // zeros is a number of the half only where it is narrower than that, or
  // divided by more than one.
  return Half <= Bytes && *By != llvm::maskTrailingOnes<uint64_t>(Bytes * 8) &&
         (!Zeros || Half < Bytes || *By != 1);
}

static llvm::KnownBits arm7AddressBits(const ValueGraph &Values, Value V,
                                       unsigned &Remaining) {
  const llvm::KnownBits Unknown(32);
  if (V == NoValue || Values.node(V).Size != sizeof(uint32_t))
    return Unknown;
  if (const auto At = Values.asConstant(V))
    return arm7::constantAddress(*At);
  const auto &N = Values.node(V);
  if (!Remaining || N.Kind != ValueKind::Operation || N.A == NoValue ||
      N.B == NoValue)
    return Unknown;
  --Remaining;
  return arm7::addressOperation(N.Opcode, [&](unsigned Index) {
    return arm7AddressBits(Values, Index ? N.B : N.A, Remaining);
  });
}

bool BlockEvaluator::evaluateInstruction(
    const ExploredInstruction &Insn, llvm::SmallVectorImpl<uint8_t> &Releases) {
  Temps.clear();
  InstructionAt = Insn.Address;
  if (Insn.Gap) {
    const uint32_t Id = addStatement(StatementKind::Gap, Insn.Address);
    if (Insn.Leaves == Transfer::Stop) {
      Body->Statements[Id].Jump = JumpKind::Runtime;
      if (!Insn.Size && FixedImage && FixedImage->Arch == Arch::X86 &&
          FixedImage->Format == BinaryFormat::COFF) {
        Body->StoppedAtGap = true;
        recordRegisterWriter();
      }
      return true;
    }
    const auto &Gap = Function->Gaps.find(Insn.Address)->second;
    if (Gap.OpaqueFloating) {
      Body->OpaqueFloating = true;
      Body->Statements[Id].ChangesMemory = true;
      memoryChanged(false);
    }
    for (uint64_t Offset : Gap.Writes) {
      uint32_t Cell;
      unsigned Within;
      if (!Registers.locate(Offset, Cell, Within) || Within)
        return fail("a skipped instruction writes an unknown register");
      noteWrite(Cell);
      setCell(Cell, Values.clobbered(Id, Cell, Registers.cellBytes(Cell)), 0);
    }
  }
  const llvm::ArrayRef<WalkOp> Ops = Function->Ops[Insn];
  CurrentOps = Ops;
  const size_t First = Function->Ops.offset(Insn);
  uint32_t DivisionCheck = NoStatement;
  for (size_t Index = 0; Index < Ops.size(); ++Index) {
    if (const uint8_t Skip = Unseen[First + Index]) {
      Index += Skip - 1;
      continue;
    }
    const WalkOp &Op = Ops[Index];
    // A device can change on each access. Keep the effect in instruction
    // order even when no register uses the value the device returned.
    const auto DeviceAccess = [&](Value Address, unsigned Bytes,
                                  Value Stored) -> std::optional<uint32_t> {
      if (!FixedImage || !FixedImage->ARMGameBoyAdvance ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
        return std::nullopt;
      unsigned Remaining = neverd::limits::ir::kARM7DeviceAddressDepth;
      const auto Range = arm7AddressBits(Values, Address, Remaining);
      if (!arm7::mayTouchDevice(*FixedImage, Range, Bytes))
        return std::nullopt;
      const uint32_t Id =
          addStatement(StatementKind::DeviceAccess, Insn.Address);
      Statement &S = Body->Statements[Id];
      S.Opcode = Stored == NoValue ? NdOp::LOAD : NdOp::STORE;
      S.Size = static_cast<uint8_t>(Bytes);
      Body->Operands.push_back(Address);
      S.OperandCount = 1;
      if (Stored != NoValue) {
        Body->Operands.push_back(Stored);
        ++S.OperandCount;
      }
      S.ChangesMemory = true;
      memoryChanged(false);
      return Id;
    };
    if (isPure(Op.Opcode)) {
      if (Op.NumInputs > 3)
        return fail(std::string("the operation ") + ndOpName(Op.Opcode) +
                    " at " + hex(Insn.Address) + " has " +
                    std::to_string(Op.NumInputs) + " inputs");
      if (const unsigned Kept = Op.keptBytes(); Kept && clearAbove(Op, Kept))
        continue;
      Value A = NoValue, B = NoValue, C = NoValue;
      if (Op.Bind == WalkOp::Binding::None) {
        // The walk keeps the first two operands inline. Read in order and
        // never touch the extended operand storage on unary or binary ops.
        // What the program counter holds while the instruction runs, and
        // the address a call leaves in a register to come back to, are the
        // lifter's account of where execution is: constants, but no
        // addresses the function keeps.
        if (Op.Opcode == NdOp::COPY && Op.Output.isReg() &&
            Registers.countsExecution(Op.Output.Offset) &&
            Op.Inputs[0].isConst())
          A = Values.counter(Op.Inputs[0].Offset, Op.Inputs[0].Size,
                             isAddressProvenance(Op.Inputs[0].Provenance) ? 1
                                                                          : 0);
        else if (Op.NumInputs && (A = read(Op.Inputs[0])) == NoValue)
          return false;
        if (Op.Opcode == NdOp::SELECT && Op.NumInputs == 3 &&
            Op.Output.isReg() && Op.Inputs[1] == Op.Output &&
            Op.Inputs[2].Size == Op.Output.Size &&
            llvm::any_of(Ops.take_front(Index),
                         [](const WalkOp &Prev) {
                           return Prev.Opcode == NdOp::LZCOUNT;
                         }) &&
            excludesScanZero(*Function, *Graph, Registers, Values, Current,
                             A)) {
          // Do not mark the old destination as an incoming parameter.
          const Value V = read(Op.Inputs[2]);
          if (V == NoValue || !write(Op.Output, V))
            return false;
          continue;
        }
        if (Op.NumInputs >= 2 && (B = read(Op.Inputs[1])) == NoValue)
          return false;
        if (Op.NumInputs == 3 && (C = read(Op.Inputs[2])) == NoValue)
          return false;
      } else if (Op.Bind == WalkOp::Binding::NextPC ||
                 Op.Bind == WalkOp::Binding::Immediate32) {
        const auto Input = WalkOperations::boundInput(Insn, Op);
        if (Op.Bind == WalkOp::Binding::NextPC && Op.Output.isReg() &&
            Registers.countsExecution(Op.Output.Offset))
          A = Values.counter(Input.Offset, Input.Size,
                             isAddressProvenance(Input.Provenance) ? 1 : 0);
        else
          A = read(Input);
      } else {
        if ((A = read(Op.Inputs[0])) == NoValue)
          return false;
        B = read(WalkOperations::boundInput(Insn, Op));
      }
      Value Made;
      if (Op.Elements) {
        Made = Values.elements(Op.Elements, Op.Output.Size, A, B, C);
      } else {
        if (Op.NumInputs == 2 && (Values.node(A).Size != Op.Output.Size ||
                                  Values.node(B).Size != Op.Output.Size))
          level(Op, A, B);
        Made = NoValue;
        if (Registers.SignedPointerBytes && Op.Opcode == NdOp::INT_SEXT &&
            Op.Output.Size == Registers.AddressBytes &&
            Values.node(A).Size == Registers.SignedPointerBytes)
          Made = signedAddress(Values, A, Op.Output.Size);
        if (Made == NoValue)
          Made = Values.operation(Op.Opcode, Op.Output.Size, A, B, C);
      }
      // `or %edi, %eax` with every bit of edi set reads no result in eax.
      if (Op.NumInputs == 2 && BeforeRead.Instruction == Instruction &&
          BeforeRead.Reads == 1)
        forgetIdleRead(Op, A, B, Made);
      if (!write(Op.Output, Made))
        return fail("the operation " + std::string(ndOpName(Op.Opcode)) +
                    " at " + hex(Insn.Address) + " has no output");
      continue;
    }
    switch (Op.Opcode) {
    case NdOp::NOP:
      break;
    case NdOp::LOAD: {
      if (Op.NumInputs != 1)
        return fail("a memory read at " + hex(Insn.Address) +
                    " has an unexpected shape");
      const Value Address = address(read(Op.Inputs[0]));
      if (Registers.PopsRoom && Address != NoValue && Values.isStack(Address) &&
          movesStack())
        notePop(Values.stackOffset(Address));
      if (Address == NoValue)
        return false;
      if (const auto Id = DeviceAccess(Address, Op.Output.Size, NoValue)) {
        if (!write(Op.Output, Values.result(*Id, 0, Op.Output.Size)))
          return false;
      } else if (!write(Op.Output,
                        loadAt(Address, Op.Output.Size,
                               static_cast<uint8_t>(Op.MemoryAddressSpace))))
        return false;
      break;
    }
    case NdOp::STORE: {
      if (Op.NumInputs != 2)
        return fail("a memory write at " + hex(Insn.Address) +
                    " has an unexpected shape");
      const Value Address = address(read(Op.Inputs[0]));
      const Value V = read(Op.Inputs[1]);
      if (Address == NoValue || V == NoValue)
        return false;
      if (DeviceAccess(Address, Values.node(V).Size, V))
        break;
      // A compiler may reserve a word with PUSH of an incoming register
      // and immediately replace the whole word. The stack adjustment stays.
      // No intervening instruction or memory read can have seen the store.
      if (FixedImage && FixedImage->Arch == Arch::X64 &&
          Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
          Op.MemoryOrdering == NdMemoryOrdering::None &&
          Values.isStack(Address) && Values.stackOffset(Address) <= -8 &&
          Values.node(V).Size == 8 &&
          Body->Statements.size() > Body->Blocks[Current].FirstStatement &&
          Instruction > Graph->Blocks[Current].First + 1) {
        const Statement &Last = Body->Statements.back();
        const auto &Prior = Function->Instructions[Instruction - 2];
        if (Last.Kind == StatementKind::Store &&
            Last.Address == Prior.Address && !Last.Space && Last.Size == 8 &&
            Values.isStack(Last.A) &&
            Values.stackOffset(Last.A) == Values.stackOffset(Address) &&
            Values.node(Last.B).Kind == ValueKind::Entry && !Prior.Gap &&
            Prior.Count == 2 &&
            llvm::all_of(Ops.take_front(Index),
                         [](const WalkOp &P) { return isPure(P.Opcode); })) {
          const auto Push = Function->Ops[Prior];
          if (Push[0].Opcode == NdOp::INT_SUB &&
              Push[1].Opcode == NdOp::STORE &&
              Push[1].MemoryOrdering == NdMemoryOrdering::None)
            Body->Statements.pop_back();
        }
      }
      const size_t Before = Body->Statements.size();
      storeAt(Address, V, static_cast<uint8_t>(Op.MemoryAddressSpace),
              Insn.Address);
      if (Body->Statements.size() != Before + 1)
        break;
      // The address of the next instruction, which the walk marked an
      // address of the image where the instruction only takes it.
      if (const ValueNode &Stored = Values.node(V);
          Stored.Kind == ValueKind::Constant &&
          Stored.Aux == ValueGraph::IsAddress &&
          Values.asConstant(V) == Insn.Address + Insn.Size)
        Body->Statements.back().PushesNextAddress = true;
      if (Registers.PushesUnreadArguments && Values.isStackRelative(Address) &&
          movesStack()) {
        Body->Statements.back().Pushes = true;
        if (Registers.PopsRoom && Values.isStack(Address))
          notePush(Values.stackOffset(Address), V);
      }
      break;
    }
    case NdOp::ATOMIC_XCHG:
    case NdOp::ATOMIC_ADD:
    case NdOp::ATOMIC_CMPXCHG: {
      const uint32_t Id = addStatement(StatementKind::Atomic, Insn.Address);
      for (uint8_t I = 0; I < Op.NumInputs; ++I) {
        const Value V = read(Op.Inputs[I]);
        if (V == NoValue)
          return false;
        Body->Operands.push_back(V);
      }
      Statement &S = Body->Statements[Id];
      S.Opcode = Op.Opcode;
      S.Space = static_cast<uint8_t>(Op.MemoryAddressSpace);
      S.OperandCount = Op.NumInputs;
      S.Size = static_cast<uint8_t>(Op.Output.Size);
      S.ChangesMemory = true;
      memoryChanged(false);
      if (Op.Output.Size &&
          !write(Op.Output, Values.result(Id, 0, Op.Output.Size)))
        return false;
      break;
    }
    case NdOp::INTRINSIC: {
      if (Op.NumInputs == 0 || !Op.Inputs[0].isConst())
        return fail("an intrinsic at " + hex(Insn.Address) + " has no name");
      const auto Which = static_cast<Intrinsic>(Op.Inputs[0].Offset);
      // A check the machine makes at nearly every instruction.
      if (Registers.LeavesOutCheck &&
          Registers.LeavesOutCheck(Op.Inputs[0].Offset)) {
        Body->LeavesOutChecks = true;
        break;
      }
      // The accumulator is what it was run for, where it leaves anything
      // there.
      if (Registers.LeavesProgress &&
          Registers.LeavesProgress(Op.Inputs[0].Offset)) {
        LeavesOver = Instruction;
        PutsBack = Registers.IntegerResult;
      }
      llvm::SmallVector<Value, 8> Read;
      for (uint8_t I = 1; I < Op.NumInputs; ++I) {
        const Value V = read(Op.Inputs[I]);
        if (V == NoValue)
          return false;
        Read.push_back(V);
      }
      if (Which == Intrinsic::Arm7Ldrsh) {
        if (Read.size() != 1 || Op.Inputs[1].Size != 4 || Op.Output.Size != 4 ||
            Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
          return fail("invalid ARM7TDMI signed halfword load at " +
                      hex(Insn.Address));
        const Value Address = address(Read[0]);
        if (const auto At = Values.asConstant(Address)) {
          const unsigned Bytes = arm7SignedHalfwordBytes(*At);
          const auto Id = DeviceAccess(Address, Bytes, NoValue);
          const Value V =
              Id ? Values.result(*Id, 0, Bytes) : loadAt(Address, Bytes, 0);
          if (V == NoValue ||
              !write(Op.Output, Values.operation(NdOp::INT_SEXT, 4, V)))
            return false;
          continue;
        }
      }
      // A check such as CHK can examine a computed result before the
      // return. If the instruction only tests that value and updates
      // flags, its one read does not make the result a scratch value.
      // Keep the check itself, including its dependency on the value.
      if (BeforeRead.Instruction == Instruction && BeforeRead.Reads == 1 &&
          BeforeRead.Place == 0 && (BeforeRead.Uses & ResultWritten) &&
          onlyChecksForAFault(Which) &&
          llvm::all_of(Ops, [&](const WalkOp &Step) {
            if (&Step == &Op)
              return true;
            if (!isPure(Step.Opcode))
              return false;
            if (Step.Output.isTemp())
              return true;
            uint32_t Cell = 0;
            unsigned Within = 0;
            return Step.Output.isReg() &&
                   Registers.locate(Step.Output.Offset, Cell, Within) &&
                   Registers.TruthValued[Cell];
          }))
        forgetResultRead(0);
      if (Which == Intrinsic::RequireAligned && Read.size() == 2 &&
          Op.MemoryAddressSpace == NdMemoryAddressSpace::Default)
        if (const std::optional<uint64_t> Alignment =
                Values.asConstant(Read[1]);
            Alignment && knownAligned(address(Read[0]), *Alignment))
          continue;
      // One the architecture reads as a plain operation is that operation.
      if (Registers.ReadIntrinsic) {
        IntrinsicUse Use;
        Use.Which = Op.Inputs[0].Offset;
        Use.Operands = Read;
        Use.OutputBytes = Op.Output.Size;
        Use.FloatingTouched = FloatingTouched;
        Use.InstructionOps = Ops;
        Use.Space = static_cast<uint8_t>(Op.MemoryAddressSpace);
        Use.Load = [](void *Context, Value Address, unsigned Bytes,
                      uint8_t Space) {
          return static_cast<BlockEvaluator *>(Context)->loadAt(Address, Bytes,
                                                                Space);
        };
        Use.ReadRegister = [](void *Context, uint64_t Offset, unsigned Bytes) {
          return static_cast<BlockEvaluator *>(Context)->read(
              NdVar::reg(Offset, static_cast<uint16_t>(Bytes)));
        };
        Use.LoadContext = this;
        Use.Number = [](void *Context, Value V, double &Below) {
          return static_cast<const BlockEvaluator *>(Context)->numberFacts(
              V, Below);
        };
        Use.FactsContext = this;
        Use.Carried = [](void *Context, Value V) {
          return static_cast<const BlockEvaluator *>(Context)->carriedValue(V);
        };
        Use.Adjacent = [](void *Context, bool Next) -> llvm::ArrayRef<WalkOp> {
          const auto &E = *static_cast<const BlockEvaluator *>(Context);
          const Block &B = E.Graph->Blocks[E.Current];
          if (!E.Instruction)
            return {};
          const auto I = E.Instruction - 1;
          if (Next ? I + 1 >= B.First + B.Count : I <= B.First)
            return {};
          const auto &Here = E.Function->Instructions[I];
          const auto &Other = E.Function->Instructions[Next ? I + 1 : I - 1];
          if (Here.SlotAt || Other.SlotAt || Here.Gap || Other.Gap ||
              Here.Template || Other.Template ||
              (Next ? Here.Address + Here.Size != Other.Address
                    : Other.Address + Other.Size != Here.Address))
            return {};
          return E.Function->Ops[Other];
        };
        const IntrinsicMeaning Meaning = Registers.ReadIntrinsic(Values, Use);
        Value Result = NoValue;
        if (Meaning.Kind == IntrinsicMeaning::IsValue) {
          Result = Meaning.V;
        } else if (Meaning.Kind == IntrinsicMeaning::IsLoad) {
          Result = loadAt(Meaning.Address, Meaning.AccessBytes, 0);
          if (Meaning.AccessBytes < Op.Output.Size)
            Result = Values.operation(Meaning.Signed ? NdOp::INT_SEXT
                                                     : NdOp::INT_ZEXT,
                                      Op.Output.Size, Result);
          else if (Meaning.AccessBytes > Op.Output.Size)
            Result = Values.bytes(Result, 0, Op.Output.Size);
        } else if (Meaning.Kind == IntrinsicMeaning::IsStore) {
          storeAt(Meaning.Address, Meaning.V, 0, Insn.Address);
          continue;
        } else if (Meaning.Kind == IntrinsicMeaning::IsNothing) {
          continue;
        } else if (Meaning.Kind == IntrinsicMeaning::IsRegisterWrite) {
          Body->ReadIntrinsics = true;
          if (!write(NdVar::reg(Meaning.Register, Meaning.RegisterBytes),
                     Meaning.V))
            return false;
          continue;
        }
        if (Result != NoValue) {
          if (Meaning.Aligned != NoValue &&
              !knownAligned(Meaning.Aligned, Meaning.Alignment)) {
            Statement &Check = Body->Statements[addStatement(
                StatementKind::Intrinsic, Insn.Address)];
            Check.Target = static_cast<uint64_t>(Intrinsic::RequireAligned);
            Check.OperandCount = 2;
            Body->Operands.push_back(Meaning.Aligned);
            Body->Operands.push_back(Values.constant(Meaning.Alignment, 8));
          }
          Body->LeavesOutSigning |= Meaning.LeavesOutSigning;
          Body->ReadIntrinsics = true;
          if (!write(Op.Output, Result))
            return false;
          continue;
        }
      }
      const bool Divides = Registers.ChecksDivision &&
                           Registers.ChecksDivision(Op.Inputs[0].Offset);
      if (Divides && divisionFits(Read))
        break;
      const uint32_t Id = addStatement(StatementKind::Intrinsic, Insn.Address);
      Body->Operands.insert(Body->Operands.end(), Read.begin(), Read.end());
      Statement &S = Body->Statements[Id];
      S.Target = Op.Inputs[0].Offset;
      S.Space = static_cast<uint8_t>(Op.MemoryAddressSpace);
      S.OperandCount = Op.NumInputs - 1;
      S.Size = static_cast<uint8_t>(Op.Output.Size);
      if (Divides) {
        // What the division gives comes after the operands, once there is
        // any. A check that passes changes nothing.
        Body->Operands.insert(Body->Operands.end(), 2, NoValue);
        Body->ChecksDivisions = true;
        DivisionCheck = Id;
        break;
      }
      // Nor does one of an address's alignment.
      if (isSideeffectIntrinsic(Which) && Which != Intrinsic::RequireAligned) {
        S.ChangesMemory = true;
        memoryChanged(false);
      }
      // The results its following transports carry, in their order; its
      // own output, when none of them names it, comes after them.
      const llvm::ArrayRef<WalkOp> After = Ops.drop_front(Index + 1);
      const std::vector<WalkVar> Carried = collectLowIntrinsicOutputBindings(
          Op, After, intrinsicOutputCount(Which));
      // One after the first is numbered by the cell it is left in, which is
      // what the text calls it by, and by its place past the cells where it
      // is left in none of its own.
      llvm::SmallVector<uint32_t, 4> Numbers;
      const auto NumberOf = [&](const WalkVar &Left) {
        const uint32_t K = static_cast<uint32_t>(Numbers.size());
        uint32_t Cell = 0;
        unsigned Within = 0;
        uint32_t Number = ValueGraph::OtherResults + Registers.CellCount + K;
        if (K == 0)
          Number = 0;
        else if (Left.isReg() && Registers.locate(Left.Offset, Cell, Within) &&
                 Within == 0 &&
                 !llvm::is_contained(Numbers, ValueGraph::OtherResults + Cell))
          Number = ValueGraph::OtherResults + Cell;
        Numbers.push_back(Number);
        return Number;
      };
      // The two halves of one number are bytes of the first result.
      const bool OneNumber = Registers.GivesOneNumber &&
                             Registers.GivesOneNumber(Op.Inputs[0].Offset) &&
                             Carried.size() >= 2 &&
                             Carried[0].Size == Carried[1].Size;
      if (!Carried.empty())
        S.Size = static_cast<uint8_t>(Carried[0].Size * (OneNumber ? 2 : 1));
      bool OwnCarried = false;
      for (uint32_t K = 0; K < Carried.size(); ++K) {
        OwnCarried |= Carried[K] == Op.Output;
        const WalkOp *Transport = llvm::find_if(After, [&](const WalkOp &By) {
          return By.NumInputs && By.Inputs[0] == Carried[K];
        });
        const uint32_t Number = NumberOf(Transport->Output);
        Temps.set(Carried[K].Offset,
                  OneNumber && K < 2
                      ? Values.bytes(Values.result(Id, 0, S.Size),
                                     K * Carried[0].Size, Carried[0].Size)
                      : Values.result(Id, Number, Carried[K].Size));
      }
      if (Op.Output.Size && !OwnCarried &&
          !write(Op.Output,
                 Values.result(Id, NumberOf(Op.Output), Op.Output.Size)))
        return false;
      break;
    }
    case NdOp::COND_BR: {
      if (Op.NumInputs != 2)
        return fail("a conditional jump at " + hex(Insn.Address) +
                    " has an unexpected shape");
      const Value Condition = read(Op.Inputs[1]);
      if (Condition == NoValue)
        return false;
      const uint32_t Id = addStatement(StatementKind::Branch, Insn.Address);
      Body->Statements[Id].A = Condition;
      Body->Statements[Id].Target = Insn.Target;
      break;
    }
    case NdOp::BRANCH:
      if (Insn.Leaves == Transfer::Jump && Insn.LeavesFunction) {
        const uint32_t Id = addStatement(StatementKind::TailCall, Insn.Address);
        Body->Statements[Id].Target = Insn.Target;
        Body->Statements[Id].MissingStackInput =
            Function->MissingStackInputs.contains(Insn.Address);
        snapshotArguments(Body->Statements[Id]);
        if (Registers.ListsStackArguments)
          listStackArguments(Id, /*Leaves=*/true, cell(Registers.StackPointer));
      }
      break;
    case NdOp::INDIR_BR:
    case NdOp::INDIR_CALL:
    case NdOp::CALL: {
      if (Op.NumInputs < 1)
        return fail("a transfer at " + hex(Insn.Address) +
                    " names no destination");
      const bool Calls = Op.Opcode != NdOp::INDIR_BR;
      Value Destination = NoValue;
      if (!Op.Inputs[0].isConst()) {
        if ((Destination = read(Op.Inputs[0])) == NoValue)
          return false;
      } else if (Op.Opcode != NdOp::CALL &&
                 std::binary_search(Registers.CallDispatchers.begin(),
                                    Registers.CallDispatchers.end(),
                                    Op.Inputs[0].Offset)) {
        // Through a dispatcher's slot the transfer goes where the register
        // it reads says. Code that never sets it only hands on what its own
        // caller asked for, as a dispatcher of the image does.
        const Value Address =
            read(NdVar::reg(Registers.DispatchedAddress,
                            static_cast<uint16_t>(Registers.AddressBytes)));
        if (Address == NoValue)
          return false;
        if (Graph->Blocks[Current].Dominator != NoBlock ||
            Values.node(Address).Kind != ValueKind::Entry)
          Destination = Address;
      }
      // ARM64EC code calls a checker the system fills, with x11 naming the
      // destination: it gives back in x11 what to call for it and keeps the
      // registers that pass arguments. As a call it is nothing; the call of
      // x11 after it calls the destination.
      if (Calls && Destination != NoValue && !Registers.CallCheckers.empty()) {
        const ValueNode &Read =
            Values.node(jumpTarget(Values, Registers, Destination));
        if (Read.Kind == ValueKind::Load && Read.Aux == 0 &&
            Read.Size == Registers.AddressBytes)
          if (const std::optional<uint64_t> Slot = Values.asConstant(Read.A);
              Slot && std::binary_search(Registers.CallCheckers.begin(),
                                         Registers.CallCheckers.end(), *Slot)) {
            AfterChecker = true;
            break;
          }
      }

      // The address the transfer goes to where that is a constant: a
      // direct call's operand, or what earlier instructions of the block
      // left in the register it goes through, as a far call makes it.
      std::optional<va_t> Named;
      if (Op.Opcode == NdOp::CALL && Op.Inputs[0].isConst())
        Named = Op.Bind == WalkOp::Binding::Target ? Insn.Target
                                                   : Op.Inputs[0].Offset;
      else if (Destination != NoValue)
        // Less the low bits a jump through a register clears, as ARM's mark
        // of Thumb code.
        if (const Value Target = jumpTarget(Values, Registers, Destination);
            Values.isConstant(Target) &&
            Values.node(Target).Size == Registers.AddressBytes &&
            isAddressKey(Values.constantBits(Target) & ~Registers.JumpClears))
          Named = Values.constantBits(Target) & ~Registers.JumpClears;
      // Or what a slot at a constant address holds for good: a pointer to a
      // function that the image may know by that pointer alone.
      if (Op.Opcode != NdOp::CALL && !Named) {
        if (Destination == NoValue) {
          Named = functionHeldAt(Op.Inputs[0].Offset, Registers.AddressBytes);
        } else if (const auto Read = readPointerSlot(
                       Values, Registers,
                       jumpTarget(Values, Registers, Destination))) {
          Named = functionHeldAt(Read->Slot, Read->Bytes);
        }
      }
      // A call of linkage code that goes on through a slot at a register
      // of this function's is a call through that slot, where the register
      // holds a constant there and the slot is an import's.
      std::optional<va_t> Through;
      if (Op.Opcode == NdOp::CALL && Named && ModuleImage &&
          Registers.LinkageSlot && ImportSlots) {
        uint64_t Register = 0, Displacement = 0;
        if (Registers.LinkageSlot(*ModuleImage, *Named, Register,
                                  Displacement)) {
          const Value Base = read(NdVar::reg(
              Register, static_cast<uint16_t>(Registers.AddressBytes)));
          if (Base == NoValue)
            return false;
          if (const std::optional<uint64_t> At = Values.asConstant(Base)) {
            const va_t Slot =
                (*At + Displacement) &
                llvm::maskTrailingOnes<uint64_t>(Registers.AddressBytes * 8);
            if (ImportSlots->importAt(Slot))
              Through = Slot;
          }
        }
      }
      // A jump to a constant address that starts another function leaves
      // for that function, as a direct jump there does; so does ARM64EC
      // code's jump to the image's x64 code through the destination a call
      // checker was given, which the exit thunk the checker gives back
      // enters.
      const bool Checked = std::exchange(AfterChecker, false);
      const bool Leaves = !Calls && Named &&
                          (startsAnother(*Named) ||
                           (Checked && Registers.inCheckedX64Code(*Named)));
      const uint32_t Id = addStatement(Calls    ? StatementKind::Call
                                       : Leaves ? StatementKind::TailCall
                                                : StatementKind::ComputedJump,
                                       Insn.Address);
      if (Calls && !Function->LandingRanges.empty() &&
          coveredByLandingPad(Insn.Address))
        keepAtThrowingCall(Insn.Address);
      if (Leaves) {
        Body->Statements[Id].Target = *Named;
        snapshotArguments(Body->Statements[Id]);
        if (Registers.ListsStackArguments)
          listStackArguments(Id, /*Leaves=*/true, cell(Registers.StackPointer));
        break;
      }
      {
        Statement &S = Body->Statements[Id];
        S.MissingStackInput =
            Calls && !Function->MissingStackInputs.empty() &&
            Function->MissingStackInputs.contains(Insn.Address);
        S.A = Destination;
        if (Calls && Named) {
          S.A = NoValue;
          S.Target = *Named;
          if (ModuleImage)
            if (const auto Required = descriptorImportTOC(*ModuleImage, *Named))
              S.BoundModuleImport =
                  Values.asConstant(cell(Registers.ModuleRegister)) == Required;
        } else if (Destination == NoValue) {
          // The computed forms name the slot that holds the destination.
          S.Target = Op.Inputs[0].Offset;
          S.ThroughSlot = true;
        }
        if (Through) {
          S.Target = *Through;
          S.ThroughSlot = true;
        }
        if (S.A != NoValue && ImportSlots) {
          const Value Target = jumpTarget(Values, Registers, Destination);
          const bool MIPS =
              FixedImage && isMIPS(FixedImage->Arch) && FixedImage->isELF();
          if (const auto Slot = importSlot(Values, Registers, Target, *Graph,
                                           *Body, Id, MIPS);
              Slot && ImportSlots->importAt(*Slot)) {
            S.A = NoValue;
            S.Target = *Slot;
            S.ThroughSlot = true;
          }
        }
        S.NeverReturns = Calls && Insn.CallNeverReturns;
        S.Size =
            static_cast<uint8_t>(Registers.cellBytes(Registers.IntegerResult));
        // What returns a value of two registers returns it whole.
        if (Calls && Facts && S.A == NoValue &&
            Facts->joinsResult(S.Target, S.ThroughSlot))
          S.Size = static_cast<uint8_t>(2 * S.Size);
        // A checked page probe consumes RAX outside the ordinary calling
        // convention. Only carry an exact allocation over the call.
        if (Named && Op.Opcode == NdOp::CALL && FixedImage &&
            FixedImage->Arch == Arch::X64 &&
            FixedImage->Format == BinaryFormat::COFF &&
            Registers.IntegerResult < 64 &&
            checkedStackProbe(*FixedImage, Registers, *Function, Insn,
                              *Named)) {
          const Value Bytes = cell(Registers.IntegerResult);
          if (Values.isConstant(Bytes) &&
              Values.constantBits(Bytes) <=
                  coff_loader::X64StackProbeCall::MaximumAllocation)
            S.B = Bytes;
        }
        if (Calls && S.A != NoValue && !S.ThroughSlot && ModuleImage &&
            usesCellPPUDescriptors(*ModuleImage)) {
          const Value Target = jumpTarget(Values, Registers, S.A);
          const Value TOC = cell(Registers.ModuleRegister);
          if (const Value Descriptor =
                  cellPPUDescriptor(Values, Target, TOC, S.Order);
              Descriptor != NoValue)
            S.A = Descriptor;
        }
        snapshotArguments(S);
      }
      if (Calls && Registers.ListsStackArguments &&
          stackProbeBytes(Body->Statements[Id]) == NoValue) {
        unsigned Released = 0;
        if (callerReleasesArguments()) {
          if (Releases.empty())
            stackReleases(Releases);
          Released = Releases[Instruction - 1 - Graph->Blocks[Current].First];
        }
        listStackArguments(Id, /*Leaves=*/false, cell(Registers.StackPointer),
                           Released);
      }
      // A jump through an import's slot leaves for the import with the
      // frame given back: it passes on the words above the address its own
      // caller is returned to, as many as the import takes.
      if (!Calls && Registers.ListsStackArguments &&
          !Registers.ArgumentsOnStack && Body->Statements[Id].ThroughSlot &&
          Body->Statements[Id].A == NoValue)
        listStackArguments(Id, /*Leaves=*/true, cell(Registers.StackPointer));
      if (Calls) {
        Body->Statements[Id].ChangesMemory = true;
        LastCall = Id;
        uint64_t Written = Unpreserved;
        // The check of a stack cookie stands between what a function
        // returns and its return.
        bool Checks = false, ByWalk = false;
        if (Facts && Named) {
          const CalleeFacts *Callee = Facts->find(*Named, false);
          Written = writtenBy(*Facts, Callee, *Named);
          Checks = checksCookie(*Facts, *Named);
          ByWalk =
              Facts->LaterWrites && !Checks && !(Callee && Callee->WritesKnown);
          Body->Statements[Id].OneResult = returnsOne(Registers, Callee);
        }
        if (stackProbeBytes(Body->Statements[Id]) != NoValue)
          Written &= ~(uint64_t(1) << Registers.IntegerResult);
        // What is called returns with the module register as it found it.
        if (Insn.KeepsModule && Op.Opcode == NdOp::CALL &&
            Registers.ModuleRegister < 64)
          Written &= ~(uint64_t(1) << Registers.ModuleRegister);
        // Keep the instrumentation call visible. A checked, inactive
        // __fentry__ returns with the argument registers untouched even
        // when the selected function is the only body being read.
        const bool PreservesRegisters =
            FixedImage && FixedImage->X86LinuxSites && Named &&
            Op.Opcode == NdOp::CALL &&
            FixedImage->X86LinuxSites->isPreservingProbe(
                *FixedImage, Function->Entry, Insn.Address, *Named);
        if (PreservesRegisters)
          Written = 0;
        SinceCall = {};
        LeftSome |= ByWalk && (Written & OnlyArguments) != OnlyArguments;
        const uint32_t Now = ++Tick;
        LostCells |= Written;
        for (uint64_t Left = Written; Left; Left &= Left - 1) {
          const unsigned Cell = llvm::countr_zero(Left);
          LostTick[Cell] = Now;
          LostBy[Cell] = Id;
        }
        if (!PreservesRegisters) {
          WideLostTick = Now;
          WideLostBy = Id;
        }
        for (unsigned K = 0; K < 3; ++K) {
          const uint32_t Cell = resultCell(K);
          if (Cell == UINT32_MAX)
            continue;
          if (Cell < 64 ? (Written >> Cell) & 1
                        : !PreservesRegisters && !Registers.CallPreserved[Cell])
            ResultUses[K] =
                (ResultUses[K] & ResultReadFirst) | ResultLeftByCall;
          else if (!Checks)
            ResultUses[K] =
                (ResultUses[K] & ~ResultReadPastCall) | ResultPastCall;
        }
        memoryChanged(false);
        // The callee took its own arguments off the stack, where it does:
        // by what is known of the function called, or of the import whose
        // slot the call goes through, or by what this function's returns,
        // joins and loops showed of the call. Nothing else is known of a
        // callee; whether that means it took nothing off is the platform's
        // to say.
        if (Registers.ArgumentsOnStack && !Body->Statements[Id].NeverReturns) {
          Statement &Made = Body->Statements[Id];
          int Takes =
              Registers.CalleesMayTakeArguments ? CallFacts::UnknownPops : 0;
          if (Made.A == NoValue && !Made.ThroughSlot) {
            Takes = 0;
            if (Facts)
              if (const auto Known = Facts->Pops.find(Made.Target);
                  Known != Facts->Pops.end())
                Takes = Known->second;
          } else if (Made.A == NoValue && Facts) {
            if (const auto Known = Facts->SlotPops.find(Made.Target);
                Known != Facts->SlotPops.end())
              Takes = Known->second;
          }
          if (Takes == CallFacts::UnknownPops &&
              Registers.CalleesMayTakeArguments)
            if (const auto Found = TookOff.find(Insn.Address);
                Found != TookOff.end())
              Takes = Found->second;
          // A call the caller follows at once by releasing exactly the
          // words it listed for it is of a routine that leaves its
          // arguments: the caller would release them twice otherwise.
          if (Takes == CallFacts::UnknownPops && Made.StackArguments &&
              releasedNext(Insn) ==
                  uint64_t(Made.StackArguments) * Registers.AddressBytes)
            Takes = 0;
          // A solution for the caller constrains only the continuation.
          // A displaced callee has no verified return to that position.
          if (AllowSymbolicStack && Takes != CallFacts::UnknownPops && Facts &&
              Made.A == NoValue && !Made.ThroughSlot &&
              Facts->UnbalancedStack.contains(Made.Target)) {
            Made.PrintedCleanup = Statement::Cleanup::Conditional;
            Body->ConditionalStack = true;
          }
          const Value Top = cell(Registers.StackPointer);
          // An indirect call can leave any stack position. When every
          // path overwrites it first, keep the call without inferring a
          // convention. A direct callee with conflicting returns still
          // needs the ordinary proof.
          if (Takes == CallFacts::UnknownPops &&
              Registers.CalleesMayTakeArguments &&
              (Made.A != NoValue || Made.ThroughSlot) &&
              Index + 1 == Ops.size() && replacesStackBeforeUse()) {
            Made.PrintedCleanup = Statement::Cleanup::Unused;
            setCell(Registers.StackPointer,
                    Values.clobbered(Id, Registers.StackPointer,
                                     Registers.AddressBytes),
                    0);
          } else if (Takes == CallFacts::UnknownPops) {
            // A dynamically aligned pointer can still name addresses
            // relative to the call. Its zero is local to that call and
            // can never prove a return to the entry stack.
            const bool Relative = Values.isStackRelative(Top);
            if (!Registers.CalleesMayTakeArguments ||
                (!Relative && !AllowSymbolicStack))
              return fail("the call at " + hex(Insn.Address) +
                          ": what the function called takes off the stack "
                          "is not known");
            const uint32_t Before = Relative ? Values.stackAfter(Top) : 0;
            const int64_t Offset = Relative ? Values.stackOffset(Top) : 0;
            Body->Unknowns.push_back(
                {Insn.Address, Before, Id, Offset, basedStack(Top)});
            setCell(Registers.StackPointer,
                    Values.stack(Offset, Registers.AddressBytes,
                                 static_cast<uint32_t>(Body->Unknowns.size())),
                    0);
          } else if (Takes != 0) {
            setCell(
                Registers.StackPointer,
                Values.operation(NdOp::INT_ADD, Registers.AddressBytes, Top,
                                 Values.constant(static_cast<uint64_t>(Takes),
                                                 Registers.AddressBytes)),
                0);
          }
        }
      }
      break;
    }
    case NdOp::RETURN: {
      // Every return finds the stack pointer where the function started:
      // what a call was taken to take off the stack was right so far.
      if (Registers.ArgumentsOnStack) {
        const Value Top = cell(Registers.StackPointer);
        // After a call of unknown effect the return says what the calls
        // on the way to it took off.
        if (basedStack(Top) && Values.stackAfter(Top)) {
          // No nonnegative cleanup can move a position above entry
          // back down to it. Do not impose that impossible equation.
          if (Values.stackOffset(Top) > 0 && keepMachineReturn(Insn, Top))
            break;
          equate(Top, Values.stack(0, Registers.AddressBytes));
        } else if (!Values.isStack(Top) || Values.stackOffset(Top) != 0) {
          if (keepMachineReturn(Insn, Top))
            break;
          FailedReturn = Values.isStack(Top) ? ReturnStackFailure::Displaced
                                             : ReturnStackFailure::Unplaced;
          if (canStopBeforeReturn(Top))
            ConflictAt = Insn.Address;
          return fail("the stack pointer at the return at " +
                      hex(Insn.Address) + " is not where the function started");
        }
      }
      const uint32_t Id = addStatement(StatementKind::Return, Insn.Address);
      snapshotResults(Body->Statements[Id]);
      break;
    }
    default:
      return fail(std::string("the operation ") + ndOpName(Op.Opcode) + " at " +
                  hex(Insn.Address) + " is not one this route takes");
    }
  }
  if (!Refusal.empty())
    return false;
  if (DivisionCheck != NoStatement) {
    const Statement &Check = Body->Statements[DivisionCheck];
    Value *Given = &Body->Operands[Check.FirstOperand + Check.OperandCount];
    for (unsigned K : {0, 2})
      if (ResultWriter[K] == Instruction)
        *Given++ = cell(resultCell(K));
  }
  if (Insn.FallsIntoEntry) {
    // Code may run into another function's entry with its frame still in
    // place, as into an entry within a function: no place of the stack
    // pointer is taken from it.
    const uint32_t Id = addStatement(StatementKind::RunsInto, Insn.Address);
    Body->Statements[Id].Target = Insn.Address + Insn.Size;
    Body->Statements[Id].MissingStackInput =
        !Function->MissingStackInputs.empty() &&
        Function->MissingStackInputs.contains(Insn.Address);
    snapshotArguments(Body->Statements[Id]);
    if (Registers.ListsStackArguments)
      listStackArguments(Id, /*Leaves=*/true, cell(Registers.StackPointer));
  } else if (Insn.Leaves == Transfer::Stop) {
    addStatement(StatementKind::Stop, Insn.Address);
  }
  return true;
}

// Entry facts and results must observe all stamps before resetting any
// cell. Both the normal exit and the refusal path drain the same mask.
template <typename Fn>
static void drainCells(std::vector<uint64_t> &Mask, Fn Visit) {
  for (size_t Word = 0; Word < Mask.size(); ++Word) {
    for (uint64_t Bits = Mask[Word]; Bits; Bits &= Bits - 1)
      Visit(static_cast<uint32_t>(Word * 64 + llvm::countr_zero(Bits)));
    Mask[Word] = 0;
  }
}

bool BlockEvaluator::evaluateBlock(uint32_t Id) {
  const Block &B = Graph->Blocks[Id];
  BlockBody &Out = Body->Blocks[Id];
  Out.AssumedSlotReads = 0;
  Current = Id;
  // Every path here passed the block that dominates it, and what a check
  // there found holds here too.
  Residue = B.Dominator != NoBlock ? ResidueOut[B.Dominator] : enteredResidue();
  Tick = 0;
  ReadSinceWritten = 0;
  ArgumentsTouched = 0;
  LeftOver = 0;
  LeavesOver = 0;
  SinceCall = {};
  BeforeRead = {};
  ResultUses[0] = ResultUses[1] = ResultUses[2] = 0;
  LastCall = NoStatement;
  LeftSome = false;
  AfterChecker = false;
  if (LostCells) {
    std::fill(std::begin(LostTick), std::end(LostTick), 0);
    LostCells = 0;
  }
  WideLostTick = 0;
  clearFrame();
  EntryFacts.clear();
  Out.IncomingRead = 0;
  Out.IncomingStored = 0;

  // What every edge into the block agrees a cell holds. An edge whose
  // source is not evaluated yet (it closes a loop) is assumed to agree on
  // stack addresses, which is checked once it is.
  Out.FirstAssumed = static_cast<uint32_t>(Body->Assumed.size());
  uint32_t SinglePred = NoBlock;
  if (Id == Graph->Entry) {
    EntryFacts[Registers.StackPointer] =
        Values.stack(0, Registers.AddressBytes);
    if (ModuleImage && Registers.ModuleAddress && Graph->preds(B).empty())
      if (std::optional<va_t> Module =
              Registers.ModuleAddress(*ModuleImage, Function->Entry);
          Module || (Module = SharedModule))
        EntryFacts[Registers.ModuleRegister] = Body->Module = Values.constant(
            *Module, Registers.cellBytes(Registers.ModuleRegister),
            ValueGraph::IsAddress);
    if (Registers.EntryAddress != UINT32_MAX && Graph->preds(B).empty()) {
      const auto Address =
          Registers.EntryRegisterAddress
              ? Registers.EntryRegisterAddress(*ModuleImage, Function->Entry)
              : std::optional<va_t>(Function->Entry);
      if (Address)
        EntryFacts[Registers.EntryAddress] = Values.constant(
            *Address, Registers.cellBytes(Registers.EntryAddress),
            *Address || !Registers.EntryRegisterAddress ? ValueGraph::IsAddress
                                                        : 0);
    }
    // Bytes the convention fixes where every function starts, as the AVR's
    // zero register: the rest of the cell is what the function was given.
    if (Graph->preds(B).empty())
      for (const RegisterModel::EntryByte &Fixed : Registers.EntryBytes) {
        const unsigned Width = Registers.cellBytes(Fixed.Cell);
        EntryFacts[Fixed.Cell] =
            Values.piece(Values.entry(Fixed.Cell, Id, Width),
                         Values.constant(Fixed.Bits, 1), Fixed.Within);
      }
    // A cell the model takes as a constant where the function starts, as
    // C's floating environment has it, in a function that leaves that
    // alone: it holds it until an instruction writes it.
    if (ConstantCell != UINT32_MAX)
      EntryFacts[ConstantCell] =
          Values.constant(ConstantBits, Registers.cellBytes(ConstantCell));
  } else if (B.Joined) {
    // What paths left out of the graph bring here is most often the same
    // where it is an address, and another number where it is a number.
    for (const CellValue &Fact : Body->facts(Body->Blocks[B.Dominator]))
      if (!Values.isConstant(Fact.V) ||
          Values.node(Fact.V).Aux == ValueGraph::IsAddress)
        EntryFacts[Fact.Cell] = Fact.V;
  } else if (B.PredCount == 1 &&
             Body->Blocks[Graph->Preds[B.FirstPred]].Evaluated) {
    SinglePred = Graph->Preds[B.FirstPred];
    for (const CellValue &Fact : Body->facts(Body->Blocks[SinglePred]))
      EntryFacts[Fact.Cell] = Fact.V;
  } else {
    Scratch.clear();
    bool First = true, Pending = false;
    for (uint32_t Pred : Graph->preds(B)) {
      const BlockBody &P = Body->Blocks[Pred];
      if (!P.Evaluated) {
        Pending = true;
        continue;
      }
      const llvm::ArrayRef<CellValue> Known = Body->facts(P);
      if (First) {
        Scratch.assign(Known.begin(), Known.end());
        First = false;
        continue;
      }
      // The stack pointer may come by two ways that differ only in what
      // calls of unknown effect took off: the ways meet, so it is one
      // address, which says something of those calls.
      // Both ranges are sorted by cell. Intersect them in a single pass,
      // keeping the first predecessor's value for equal stack equations.
      size_t Kept = 0, At = 0;
      for (const CellValue &Candidate : Scratch) {
        while (At < Known.size() && Known[At].Cell < Candidate.Cell)
          ++At;
        if (At == Known.size())
          break;
        if (Known[At].Cell == Candidate.Cell &&
            (Known[At].V == Candidate.V ||
             (Candidate.Cell == Registers.StackPointer &&
              sameButForUnknowns(Candidate.V, Known[At].V))))
          Scratch[Kept++] = Candidate;
      }
      Scratch.resize(Kept);
    }
    // The edges not evaluated yet close loops. Where the block dominates
    // their sources, every path to them passes it, and a cell that no block
    // from here on writes comes back unchanged.
    bool Loops = Pending;
    if (Pending)
      for (uint32_t Pred : Graph->preds(B))
        if (!Body->Blocks[Pred].Evaluated && !Graph->dominates(Id, Pred))
          Loops = false;
    const uint64_t Rewritten =
        Loops && !Scratch.empty() ? loopWrites(Id) : ~uint64_t(0);
    for (const CellValue &Fact : Scratch) {
      if (Pending && (Fact.Cell >= 64 || ((Rewritten >> Fact.Cell) & 1))) {
        const bool Assume =
            (Fact.Cell == Registers.StackPointer && AssumeStackPointer) ||
            (Fact.Cell == Registers.FramePointer && AssumeFramePointer);
        // The module register and the slot it is kept in are written
        // again and again with the module's address.
        const bool AssumeItsModule = AssumeModule && Body->Module != NoValue &&
                                     Fact.V == Body->Module &&
                                     (Fact.Cell == Registers.ModuleRegister ||
                                      Fact.Cell == Registers.ModuleSave);
        // An address of the image in a cell that a computed jump is read
        // by: what writes the cell in the loop may write the same again.
        // Only an address is taken so, as only one is asked for: a count
        // the cell holds in another loop changes there, which gives the
        // cell up at that loop. Another cell holding an address so taken
        // keeps it the same way: code saves the jump's base in a register
        // where the loop needs the one it is read from, and puts it back.
        const bool AssumeGivenCell =
            Fact.Cell < 64 && Values.isConstant(Fact.V) &&
            Values.node(Fact.V).Aux == ValueGraph::IsAddress &&
            !givenRefusedAt(Id, Fact.Cell) &&
            (((GivenCells >> Fact.Cell) & 1) ||
             (!((RefusedCopies >> Fact.Cell) & 1) &&
              llvm::is_contained(GivenConstants, Values.constantBits(Fact.V))));
        // What a pad not evaluated yet leads here with: the one exception
        // object and selector every pad starts with, and the one value of
        // each register the unwinder puts back.
        const bool AssumeItsException =
            padValue(Fact.V) && Values.node(Fact.V).A == Fact.Cell &&
            !llvm::is_contained(ExceptionGivenUp, Fact.Cell);
        AssumedBy Why;
        if (AssumeItsException) {
          Why = AssumedBy::Exception;
        } else if (AssumeItsModule) {
          Why = AssumedBy::Module;
        } else if (Assume && Values.isStackRelative(Fact.V)) {
          Why = Fact.Cell == Registers.StackPointer ? AssumedBy::StackPointer
                                                    : AssumedBy::FramePointer;
        } else if (AssumeGivenCell) {
          Why = AssumedBy::Given;
          if (!llvm::is_contained(GivenConstants, Values.constantBits(Fact.V)))
            GivenConstants.push_back(Values.constantBits(Fact.V));
        } else {
          // An address of the image that is not taken past here: what a
          // computed jump may ask to have assumed.
          if (Fact.Cell < 64 && Values.isConstant(Fact.V) &&
              Values.node(Fact.V).Aux == ValueGraph::IsAddress)
            LostAddresses |= uint64_t(1) << Fact.Cell;
          continue;
        }
        Body->Assumed.push_back(Fact);
        AssumedWhy.push_back(Why);
      }
      EntryFacts[Fact.Cell] = Fact.V;
    }
  }
  if (B.LandingPad && B.PredCount == 0) {
    // Where every call the pad covers kept one fact of a register, the pad
    // starts knowing it. Otherwise every pad starts with one value of each
    // register it is entered with, as the function's first pad names it:
    // the exception object, its selector, and what the unwinder put back
    // for the exception that entered. A block only pads lead to, as a catch
    // past a test of the selector or one two pads jump to, knows them as
    // its edges agree.
    enterLandingPad(Function->Instructions[B.First].Address);
    for (uint32_t Cell = 0; Cell < Registers.CellCount; ++Cell)
      if (Registers.sharedAtLandingPads(Cell) && !EntryFacts.find(Cell))
        EntryFacts[Cell] =
            Values.entry(Cell, FirstLandingPad, Registers.cellBytes(Cell));
  }
  if (B.ExceptionEntry && Registers.FrameAboveRegistration &&
      Registers.FramePointer != UINT32_MAX &&
      std::binary_search(Function->FrameEntries.begin(),
                         Function->FrameEntries.end(),
                         Function->Instructions[B.First].Address))
    enterFrame();
  Out.AssumedCount =
      static_cast<uint32_t>(Body->Assumed.size()) - Out.FirstAssumed;
  // An exception entry may have acquired a frame pointer of its own.
  if (SinglePred != NoBlock && !B.ExceptionEntry) {
    const BlockBody &From = Body->Blocks[SinglePred];
    Out.FirstKnown = From.FirstFact;
    Out.KnownCount = From.FactCount;
  } else {
    Out.FirstKnown = static_cast<uint32_t>(Body->Facts.size());
    Body->Facts.insert(Body->Facts.end(), EntryFacts.begin(), EntryFacts.end());
    std::sort(
        Body->Facts.begin() + Out.FirstKnown, Body->Facts.end(),
        [](const CellValue &L, const CellValue &R) { return L.Cell < R.Cell; });
    Out.KnownCount = static_cast<uint32_t>(Body->Facts.size()) - Out.FirstKnown;
  }
  // Reads of the block's one predecessor's memory continue under its order.
  Out.FirstOrder = NextOrder + 1;
  Order =
      SinglePred != NoBlock ? Body->Blocks[SinglePred].OrderOut : ++NextOrder;

  Out.FirstStatement = static_cast<uint32_t>(Body->Statements.size());
  llvm::SmallVector<uint8_t> Releases;
  for (uint32_t I = B.First; I != B.First + B.Count; ++I) {
    Instruction = I + 1;
    if (!evaluateInstruction(Function->Instructions[I], Releases)) {
      // A reason that names no place gets the instruction's.
      if (!Refusal.empty() && Refusal.find("0x") == std::string::npos)
        Refusal += " at " + hex(Function->Instructions[I].Address);
      return false;
    }
  }
  Out.StatementCount =
      static_cast<uint32_t>(Body->Statements.size()) - Out.FirstStatement;
  Out.LastCall = LastCall;
  Out.OrderOut = Order;
  ResidueOut[Id] = Residue;
  if (const uint32_t Cell = Registers.IntegerResult; Cell != UINT32_MAX)
    if (const CellState &S = Cells[Cell]; S.Stamp > lostTick(Cell)) {
      const Value Low = S.Low != NoValue
                            ? (S.Rest == ValueGraph::LowOnly ? S.Low : NoValue)
                        : S.Part == 0 ? Values.lowOnly(S.V)
                                      : NoValue;
      if (Low != NoValue)
        Out.ResultLowBytes = Values.node(Low).Size;
    }
  Out.ResultUses[0] = ResultUses[0];
  Out.ResultUses[1] = ResultUses[1];
  Out.ResultUses[2] = ResultUses[2];

  // The cells written since the last call, or written before it and kept
  // by it; a cell the call redefined is the call's.
  Out.FirstOut = static_cast<uint32_t>(Body->Outs.size());
  Out.FirstFact = static_cast<uint32_t>(Body->Facts.size());
  // What the calls left, less what the block wrote after them.
  Out.Lost = LostCells;
  Out.WideLost = WideLostTick != 0;
  Out.LeftSome = LeftSome;
  Out.SinceCall = SinceCall;
  Out.ArgumentsSet = Out.ArgumentsLost = 0;
  unsigned Position = 0;
  auto Passes = [&](uint32_t Cell) {
    const uint32_t Lost = lostTick(Cell);
    const bool Integer = Position < Registers.IntegerArguments.size();
    if (Integer && worksInArgument(Cell))
      Out.ArgumentsLost |= uint16_t(1) << Position;
    else if (Cells[Cell].Stamp > Lost)
      Out.ArgumentsSet |= uint16_t(1) << Position;
    else if (Lost != 0)
      Out.ArgumentsLost |= uint16_t(1) << Position;
    ++Position;
  };

  for (uint32_t Cell : Registers.IntegerArguments)
    Passes(Cell);
  for (uint32_t Cell : Registers.FloatArguments)
    Passes(Cell);
  Out.ArgumentsUnreadOut =
      static_cast<uint16_t>(Out.ArgumentsSet & ~ReadSinceWritten);
  Out.ArgumentsUntouched = static_cast<uint16_t>(
      ~(ArgumentsTouched | Out.ArgumentsSet | Out.ArgumentsLost));
  // Only a call can supply a result. A fresh block already has
  // NoStatement in all three result slots.
  if (WideLostTick) {
    const uint32_t ResultCells[3] = {Registers.IntegerResult,
                                     Registers.IntegerResultHigh,
                                     Registers.FloatResult};
    for (unsigned K = 0; K < 3; ++K) {
      const uint32_t Cell = ResultCells[K];
      Out.ResultOf[K] =
          Cell != UINT32_MAX && lostTick(Cell) != 0 &&
                  !(Cells[Cell].Touched && Cells[Cell].Stamp > lostTick(Cell))
              ? lostBy(Cell)
              : NoStatement;
      if (K == 1 && Out.ResultOf[K] != NoStatement &&
          Body->Statements[Out.ResultOf[K]].OneResult)
        Out.ResultOf[K] = NoStatement;
    }
    // The halves of a value of two registers a call left are values of the
    // block's like any other: a later block reads each as its half.
    for (unsigned K = 0; K < 2; ++K)
      if (const uint32_t By = Out.ResultOf[K];
          By != NoStatement &&
          Body->Statements[By].Kind == StatementKind::Call &&
          Body->Statements[By].Size ==
              2 * Registers.cellBytes(ResultCells[K])) {
        Body->Outs.push_back({ResultCells[K], cell(ResultCells[K])});
        Out.ResultOf[K] = NoStatement;
      }
  }
  // What the block was given and did not change still holds where it ends.
  for (const auto &[Cell, V] : EntryFacts) {
    const CellState &S = Cells[Cell];
    if (S.Stamp == 0 && lostTick(Cell) == 0)
      Body->Facts.push_back({Cell, V});
  }
  drainCells(TouchedBits, [&](uint32_t Cell) {
    const CellState &S = Cells[Cell];
    if (S.Stamp != 0 && S.Stamp > lostTick(Cell)) {
      // Only a surviving write can supersede the last call. Account for
      // it here, without walking the entire call-clobbered set again.
      if (Cell < 64)
        Out.Lost &= ~(uint64_t(1) << Cell);
      // Full writes already have their final value. Only a partial
      // write or a multi-cell value needs to be assembled here.
      const Value V = S.Low == NoValue && S.Part == 0 &&
                              Values.node(S.V).Size == Registers.cellBytes(Cell)
                          ? S.V
                          : cell(Cell);
      Body->Outs.push_back({Cell, V});
      // So is the exception object or selector every landing pad starts
      // with, which any block may name, as a pad keeps one in a register a
      // call leaves alone across the destructors it runs.
      if (Registers.cellBytes(Cell) == Registers.AddressBytes
              ? Values.isStackRelative(V) || Values.isConstant(V) || padValue(V)
              : Registers.holdsVector(Cell) && Values.isNumbers(V))
        Body->Facts.push_back({Cell, V});
    }
    Cells[Cell] = CellState();
  });
  Out.OutCount = static_cast<uint32_t>(Body->Outs.size()) - Out.FirstOut;
  std::sort(
      Body->Facts.begin() + Out.FirstFact, Body->Facts.end(),
      [](const CellValue &L, const CellValue &R) { return L.Cell < R.Cell; });
  Out.FactCount = static_cast<uint32_t>(Body->Facts.size()) - Out.FirstFact;

  Out.Evaluated = true;
  // An edge from here that closes a loop is checked at once against what
  // a computed jump asked to have assumed where the loop starts: the rest
  // of the function need not be evaluated to know it fails.
  return bearsOutGiven(Id);
}

uint64_t BlockEvaluator::ownWrites() const {
  if (Graph->Order.size() == Graph->Blocks.size())
    return RegisterWrites;
  // The summary covers the entire walk, even blocks no path reaches
  // after a computed jump is resolved.
  return operationWrites(*Function);
}

uint64_t BlockEvaluator::operationWrites(const ExploredFunction &Walk) const {
  uint64_t All = 0;
  for (const ExploredInstruction &Insn : Walk.Instructions)
    for (const WalkOp &Op : Walk.Ops[Insn])
      if (Op.Output.isReg() && Op.Output.Size && Op.Opcode != NdOp::CALL &&
          Op.Opcode != NdOp::INDIR_CALL) {
        const WalkVar To = Op.written();
        uint32_t Cell = UINT32_MAX;
        All |= Registers.cellsWritten(To.Offset, To.Size, Cell);
      }
  return All;
}

uint64_t BlockEvaluator::writtenBefore(uint32_t Wanted) {
  // The blocks are evaluated in the graph's evaluation order, so a
  // predecessor that comes later closes a loop, and a block other than the
  // start that nothing comes before is where the function is also entered:
  // either may bring any cell written.
  const llvm::ArrayRef<uint32_t> Order = Graph->evaluationOrder();
  if (WrittenUpTo == 0) {
    WrittenBefore.assign(Graph->Blocks.size(), 0);
    WrittenKnown.assign(Graph->Blocks.size(), 0);
  }
  while (!WrittenKnown[Wanted] && WrittenUpTo < Order.size()) {
    const uint32_t Id = Order[WrittenUpTo++];
    const Block &B = Graph->Blocks[Id];
    uint64_t Written =
        Id != Graph->Entry && Graph->preds(B).empty() ? ~uint64_t(0) : 0;
    for (uint32_t Pred : Graph->preds(B))
      Written |= WrittenKnown[Pred] ? WrittenBefore[Pred] | BlockWrites[Pred]
                                    : ~uint64_t(0);
    WrittenBefore[Id] = Written;
    WrittenKnown[Id] = 1;
  }
  return WrittenBefore[Wanted];
}

uint64_t BlockEvaluator::loopWrites(uint32_t Head) {
  if (InLoop.empty())
    InLoop.assign(Graph->Blocks.size(), 0);
  // The loop's blocks: those that reach an edge back to the head without
  // passing the head.
  ++LoopStamp;
  uint64_t Mask = BlockWrites[Head];
  InLoop[Head] = LoopStamp;
  LoopWork.clear();
  for (uint32_t Pred : Graph->preds(Graph->Blocks[Head]))
    if (!Body->Blocks[Pred].Evaluated && InLoop[Pred] != LoopStamp) {
      InLoop[Pred] = LoopStamp;
      LoopWork.push_back(Pred);
    }
  while (!LoopWork.empty()) {
    const uint32_t Id = LoopWork.back();
    LoopWork.pop_back();
    Mask |= BlockWrites[Id];
    for (uint32_t Pred : Graph->preds(Graph->Blocks[Id]))
      if (InLoop[Pred] != LoopStamp) {
        InLoop[Pred] = LoopStamp;
        LoopWork.push_back(Pred);
      }
  }
  return Mask;
}

bool BlockEvaluator::evaluateOnce() {
  const FunctionGraph &G = *Graph;
  FunctionBody &B = *Body;
  B.clear();
  B.Vectors = Registers.heldVectors();
  B.Blocks.resize(G.Blocks.size());
  WrittenUpTo = 0;
  Values.clear(SeenOperations);
  Values.setEntryBlock(G.Entry != NoBlock && G.Blocks[G.Entry].PredCount == 0
                           ? G.Entry
                           : NoBlock);
  NextOrder = 0;
  AssumedWhy.clear();
  GivenConstants.clear();
  Pushed.clear();
  ThrowingCalls.clear();
  ThrowingCallsSorted = true;
  KeptValues.clear();
  FirstLandingPad = NoBlock;
  for (uint32_t P = 0; P < G.Blocks.size(); ++P)
    if (G.Blocks[P].LandingPad && G.Blocks[P].PredCount == 0) {
      FirstLandingPad = P;
      break;
    }
  LostAddresses = 0;
  // Where each slot that is taken to hold a constant holds it: in the
  // blocks no path reaches from where paths start without passing a block
  // that stores it there.
  ResidueOut.assign(G.Blocks.size(), StackResidue());
  SlotCovered.clear();
  if (Given)
    for (const Assumptions::Slot &Slot : Given->Slots) {
      std::vector<uint8_t> Open(G.Blocks.size(), 0);
      std::vector<uint8_t> Storing(G.Blocks.size(), 0);
      llvm::SmallVector<uint32_t, 16> Work;
      for (uint32_t Id : G.Order) {
        const Block &Candidate = G.Blocks[Id];
        for (uint32_t I = Candidate.First;
             I != Candidate.First + Candidate.Count; ++I)
          if (const va_t At = Function->Instructions[I].Address;
              Slot.namesStore(At))
            Storing[Id] = 1;
        if (Candidate.Dominator == NoBlock) {
          Open[Id] = 1;
          Work.push_back(Id);
        }
      }
      while (!Work.empty()) {
        const uint32_t Id = Work.pop_back_val();
        if (Storing[Id])
          continue;
        G.forEachSuccessor(G.Blocks[Id], [&](uint32_t To) {
          if (!Open[To]) {
            Open[To] = 1;
            Work.push_back(To);
          }
        });
      }
      for (uint8_t &Reached : Open)
        Reached = !Reached;
      SlotCovered.push_back(std::move(Open));
    }
  for (uint32_t Id : G.evaluationOrder())
    if (!evaluateBlock(Id)) {
      // Leave the cell table clean for the next function.
      drainCells(TouchedBits,
                 [&](uint32_t Cell) { Cells[Cell] = CellState(); });
      return false;
    }
  // The assumptions made about edges that close loops. One that does not
  // hold is given up, with every other of its kind or, where a computed
  // jump asked for it or a pad's value is assumed, for its cell: each fails
  // at most once. The pads' values that do not hold are given up together.
  bool GaveUpPadValues = false;
  for (uint32_t Id : G.Order) {
    const BlockBody &Head = B.Blocks[Id];
    for (uint32_t K = Head.FirstAssumed;
         K != Head.FirstAssumed + Head.AssumedCount; ++K) {
      const CellValue &Assumed = B.Assumed[K];
      const bool Fails =
          llvm::any_of(G.preds(G.Blocks[Id]), [&](uint32_t Pred) {
            const BlockBody &P = B.Blocks[Pred];
            return P.Evaluated &&
                   llvm::none_of(B.facts(P), [&](const CellValue &Known) {
                     return Known.Cell == Assumed.Cell &&
                            (Known.V == Assumed.V ||
                             (Assumed.Cell == Registers.StackPointer &&
                              sameButForUnknowns(Assumed.V, Known.V)));
                   });
          });
      if (!Fails)
        continue;
      switch (AssumedWhy[K]) {
      case AssumedBy::StackPointer:
        AssumeStackPointer = false;
        return false;
      case AssumedBy::FramePointer:
        AssumeFramePointer = false;
        return false;
      case AssumedBy::Module:
        AssumeModule = false;
        return false;
      case AssumedBy::Given:
        dropGiven(Id, K);
        return false;
      case AssumedBy::Exception:
        if (!llvm::is_contained(ExceptionGivenUp, Assumed.Cell))
          ExceptionGivenUp.push_back(Assumed.Cell);
        GaveUpPadValues = true;
        break;
      }
    }
  }
  return !GaveUpPadValues;
}

bool BlockEvaluator::evaluate(const ExploredFunction &F, const FunctionGraph &G,
                              const CallFacts *Known, FunctionBody &B,
                              std::string &Why, bool Listing) {
  Function = &F;
  Graph = &G;
  Facts = Known;
  const CalleeFacts *Own = Known ? Known->stated(F.Entry) : nullptr;
  OwnStated = Own ? Own->Stated : nullptr;
  Body = &B;
  AllowSymbolicStack = Listing;
  // A function that reads or sets the floating environment sees what its
  // floating operations did to it, in their order.
  FloatingTouched = 0;
  if (Registers.TouchesFloatingEnvironment && F.Intrinsics)
    for (const ExploredInstruction &Insn : F.Instructions)
      if (Insn.Intrinsic)
        FloatingTouched |= Registers.TouchesFloatingEnvironment(F.Ops[Insn]);
  // So does one that calls a routine of the environment, directly or
  // through the slot of its import.
  if (Known && !Known->FloatingEnvironment.empty())
    for (const ExploredInstruction &Insn : F.Instructions) {
      if (!Insn.Calls || FloatingTouched == UINT8_MAX)
        continue;
      const auto Environment = [&](va_t Address) {
        return Known->FloatingEnvironment.contains(Address);
      };
      if ((Insn.Target != InvalidVA && Environment(Insn.Target)) ||
          llvm::any_of(F.Ops[Insn], [&](const WalkOp &Op) {
            return Op.Opcode == NdOp::LOAD && Op.NumInputs &&
                   Op.Inputs[0].isConst() && Environment(Op.Inputs[0].Offset);
          }))
        FloatingTouched = UINT8_MAX;
    }
  // The constant is of the register stack's environment, which only a
  // function that names a register of that stack reads: every block of
  // another would carry it for nothing.
  StackNamed = F.UsesUnfollowed;
  ReturnsPair = Known && Known->joinsResult(F.Entry);
  ConstantCell = UINT32_MAX;
  if (F.UsesUnfollowed)
    for (const RegisterModel::EntryConstant &Known : Registers.EntryConstants)
      if (!(FloatingTouched & Known.Environment)) {
        ConstantCell = Known.Cell;
        ConstantBits = Known.Bits;
      }
  markAllUnseen();
  if (OwnRegisters)
    OwnRegisters->holdVectors(vectorsHeldBy(Registers, F, G));
  return reevaluate(Why);
}

bool BlockEvaluator::reevaluate(std::string &Why) {
  FunctionBody &B = *Body;
  Refusal.clear();
  // Instructions are numbered from the start of each function.
  TestsAsked = UINT32_MAX;
  assumeAll(/*Take=*/true);
  TookOff.clear();
  InLoop.clear();
  LoopStamp = 0;
  ResetsStack.clear();
  // An assumption that fails is dropped and the function evaluated again:
  // at most once for each of them. Where the last of what a computed jump
  // asked for is gone, the function would only be evaluated as it was
  // before the jump asked, so it is not. What calls of unknown effect on
  // the stack pointer took off, once found, is evaluated again with.
  // Only a listing can retain symbolic addresses after unresolved calls.
  unsigned Restarts = 0;
  for (unsigned Rounds = 0;;) {
    const bool Evaluated = evaluateOnce();
    // What was taken for lost from the start has to be so. Otherwise, and
    // where the evaluation ends early, it is made without that.
    if (TakenRefusals &&
        (Evaluated ? !showsTakenRefusals() : !Refusal.empty() || NothingLeft)) {
      Refusal.clear();
      assumeAll(/*Take=*/false);
      Restarts = 0;
      continue;
    }
    if (!Evaluated) {
      if (!Refusal.empty()) {
        Why = Refusal;
        return false;
      }
      if (NothingLeft)
        return false;
      if (Restarts++ == fast::limits::kMaxEvaluationRestarts) {
        Why = "what is assumed about its loops did not settle";
        return false;
      }
      continue;
    }
    if (B.Unknowns.empty())
      return true;
    bool Found = false;
    if (!solveStackEffects(Found)) {
      Why = Refusal;
      return false;
    }
    if (!Found) {
      if (!B.Equations.empty() && !solveCoupledEffects(Found)) {
        Why = Refusal;
        return false;
      }
      if (!Found && AllowSymbolicStack && listUnknownEffects())
        return true;
    }
    if (!Found || Rounds++ == fast::limits::kMaxStackEffectRounds) {
      const auto Open = llvm::find_if(B.Unknowns, [&](const auto &Call) {
        return !TookOff.count(Call.At);
      });
      const va_t At =
          UnbalancedCallAt != InvalidVA
              ? UnbalancedCallAt
              : (Open != B.Unknowns.end() ? Open->At : B.Unknowns.front().At);
      Why = "what the call at " + hex(At) + " takes off the stack is not known";
      return false;
    }
  }
}

void BlockEvaluator::equate(Value A, Value B) {
  // Each address lies above its offset by what the calls of unknown effect
  // it was made after took off: those of A's, less those of B's, make up
  // B's offset less A's.
  StackEquation E;
  E.Left = Values.stackAfter(A);
  E.Right = Values.stackAfter(B);
  E.Sum = Values.stackOffset(B) - Values.stackOffset(A);
  // Each call refers to an earlier prefix. Peel off the newer end
  // until the chains meet. Their common prefix cancels in full.
  uint32_t Left = E.Left, Right = E.Right;
  while (Left != Right) {
    uint32_t &Later = Left > Right ? Left : Right;
    E.Terms.emplace_back(Later, Left > Right ? 1 : -1);
    Later = Body->Unknowns[Later - 1].Before;
  }
  Body->Equations.push_back(std::move(E));
}

bool BlockEvaluator::basedStack(Value V) const {
  if (!Values.isStackRelative(V))
    return false;
  const uint32_t After = Values.stackAfter(V);
  return !After || Body->Unknowns[After - 1].Based;
}

bool BlockEvaluator::sameButForUnknowns(Value A, Value B) {
  if (!basedStack(A) || !basedStack(B) ||
      Values.stackAfter(A) == Values.stackAfter(B) ||
      Values.node(A).Size != Values.node(B).Size)
    return false;
  equate(A, B);
  return true;
}

bool BlockEvaluator::solveStackEffects(bool &Found) {
  Found = false;
  const std::vector<UnknownStackEffect> &Calls = Body->Unknowns;
  // What each call took off, by number; negative while not known.
  std::vector<int64_t> Took(Calls.size() + 1, -1);
  const auto Contradicts = [&](const StackEquation &E) {
    // A listing may stop before the first implicated call if another
    // path is independent. Never reuse a value from a rejected equation.
    if (AllowSymbolicStack && !E.Terms.empty()) {
      const auto First = std::min_element(E.Terms.begin(), E.Terms.end());
      ConflictAt = Calls[First->first - 1].At;
    }
    std::string Where;
    for (const auto &Term : E.Terms)
      Where += (Where.empty() ? "" : ", ") + hex(Calls[Term.first - 1].At);
    return fail("what the calls at " + Where +
                " take off the stack does not bring the stack pointer to "
                "one place where its paths meet or it returns");
  };
  for (bool Progress = true; Progress;) {
    Progress = false;
    for (const StackEquation &E : Body->Equations) {
      int64_t Rest = E.Sum;
      uint32_t Open = 0;
      int32_t OpenCount = 0;
      unsigned Opens = 0;
      int Sign = 0;
      bool OneSign = true;
      for (const auto &[Number, Times] : E.Terms) {
        if (Took[Number] >= 0) {
          Rest -= int64_t(Times) * Took[Number];
          continue;
        }
        ++Opens;
        Open = Number;
        OpenCount = Times;
        const int Way = Times > 0 ? 1 : -1;
        OneSign &= Sign == 0 || Sign == Way;
        Sign = Way;
      }
      if (Opens == 0) {
        if (Rest != 0)
          return Contradicts(E);
        continue;
      }
      // What a call takes off is never negative: amounts all counted one
      // way make no sum of the other sign, and a sum of zero only where
      // each is zero.
      if (OneSign) {
        if (Sign > 0 ? Rest < 0 : Rest > 0)
          return Contradicts(E);
        if (Rest == 0) {
          for (const auto &Term : E.Terms)
            if (Took[Term.first] < 0)
              Took[Term.first] = 0;
          Progress = true;
          continue;
        }
      }
      if (Opens != 1)
        continue;
      // A return takes off whole words, at most what its count of two
      // bytes says.
      if (Rest % OpenCount != 0)
        return Contradicts(E);
      const int64_t Bytes = Rest / OpenCount;
      if (Bytes < 0 || Bytes % Registers.AddressBytes != 0 ||
          Bytes > std::numeric_limits<uint16_t>::max())
        return Contradicts(E);
      Took[Open] = Bytes;
      Progress = true;
    }
  }
  for (uint32_t Number = 1; Number <= Calls.size(); ++Number)
    if (Took[Number] >= 0 &&
        TookOff
            .try_emplace(Calls[Number - 1].At,
                         static_cast<int32_t>(Took[Number]))
            .second)
      Found = true;
  return true;
}

bool BlockEvaluator::listUnknownEffects() {
  // A jump with an unplaced argument area still has a known destination.
  // Retain its live machine state as for any open transfer. Do not issue
  // a call with assumed parameters. A fallthrough after a conditional
  // branch is a separate statement and keeps the original predicate.
  for (Statement &S : Body->Statements) {
    if (S.Kind != StatementKind::TailCall && S.Kind != StatementKind::RunsInto)
      continue;
    const auto Args = Body->operands(S);
    if (Args.size() <= S.StackArguments)
      return false;
    if (Values.isStack(Args[Args.size() - S.StackArguments - 1]))
      continue;
    S.Kind = StatementKind::ComputedJump;
    S.Jump = JumpKind::Runtime;
    S.PrintedCleanup = Statement::Cleanup::Symbolic;
    S.StackArguments = S.StackArgumentsTaken = 0;
    S.OperandCount = 0;
  }
  for (const auto &Call : Body->Unknowns) {
    Statement &S = Body->Statements[Call.Statement];
    if (S.A == NoValue && !S.ThroughSlot && Facts &&
        Facts->UnbalancedStack.contains(S.Target)) {
      UnbalancedCallAt = Call.At;
      return false;
    }
    S.PrintedCleanup = Statement::Cleanup::Symbolic;
  }
  return true;
}

bool BlockEvaluator::solveCoupledEffects(bool &Found) {
  // P[i] is the cumulative cleanup in words along the chain ending at
  // call i. A join fixes P[left] - P[right]. Each call adds between zero
  // and the largest whole-word return immediate to its predecessor.
  const auto &Calls = Body->Unknowns;
  const unsigned Word = Registers.AddressBytes;
  const int64_t Max = std::numeric_limits<uint16_t>::max() / Word;
  const size_t N = Calls.size() + 1;
  const int64_t Limit = Max * static_cast<int64_t>(Calls.size());
  const auto Conflict = [&] {
    // No individual cleanup was proved. A listing can still retain work
    // before the first unknown call, without using the trial solution.
    if (AllowSymbolicStack)
      ConflictAt = Calls.front().At;
    return fail("what the calls including the one at " + hex(Calls.front().At) +
                " take off the stack does not bring the stack pointer to "
                "one place where its paths meet or it returns");
  };
  for (const StackEquation &E : Body->Equations)
    if (E.Sum % Word || E.Sum / Word < -Limit || E.Sum / Word > Limit)
      return Conflict();

  // Find one feasible assignment by relaxing lower bounds. Calls are
  // numbered after their predecessors, so two linear walks propagate
  // both bounds across an entire chain. A change on pass N proves a
  // positive cycle. Charge actual visits even for a very sparse graph.
  llvm::SmallVector<int64_t, 16> P(N, 0);
  const size_t Cost = Calls.size() + Body->Equations.size();
  size_t Budget = limits::kMaxStackConstraintVisits;
  for (size_t Pass = 1;; ++Pass) {
    if (Cost > Budget)
      return fail("the stack cleanup constraints exceed the work limit");
    Budget -= Cost;
    bool Changed = false;
    const auto Raise = [&](size_t I, int64_t Lower) {
      if (P[I] < Lower) {
        P[I] = Lower;
        Changed = true;
      }
    };
    for (const StackEquation &E : Body->Equations) {
      const int64_t Words = E.Sum / Word;
      Raise(E.Left, P[E.Right] + Words);
      Raise(E.Right, P[E.Left] - Words);
    }
    for (size_t I = 1; I < N; ++I)
      Raise(I, P[Calls[I - 1].Before]);
    for (size_t I = Calls.size(); I; --I)
      Raise(Calls[I - 1].Before, P[I] - Max);
    if (!Changed)
      break;
    if (Pass == N || P[0] != 0)
      return Conflict();
  }

  // Only tight bounds can force a difference. A path of tight bounds
  // gives one inequality on that difference, a path back the other.
  // Publish exactly the pairs connected in both directions. The actual
  // assignment above is never used to guess an ambiguous amount.
  std::vector<std::vector<size_t>> Tight(N);
  for (const StackEquation &E : Body->Equations) {
    Tight[E.Left].push_back(E.Right);
    Tight[E.Right].push_back(E.Left);
  }
  for (size_t I = 1; I < N; ++I) {
    const size_t Before = Calls[I - 1].Before;
    if (P[I] == P[Before])
      Tight[Before].push_back(I);
    if (P[I] == P[Before] + Max)
      Tight[I].push_back(Before);
  }
  const auto Component = stronglyConnectedComponents(Tight);
  for (size_t I = 1; I < N; ++I) {
    const auto &Call = Calls[I - 1];
    if (Component[I] == Component[Call.Before]) {
      const int64_t Words = P[I] - P[Call.Before];
      Found |=
          TookOff.try_emplace(Call.At, static_cast<int>(Words * Word)).second;
    }
  }
  return true;
}

void BlockEvaluator::assumeAll(bool Take) {
  AssumeStackPointer = AssumeFramePointer = AssumeModule = true;
  ExceptionGivenUp.clear();
  GivenCells = Given ? Given->Cells : 0;
  DroppedCells = 0;
  RefusedCopies = 0;
  RefusedGivenCells = 0;
  GivenRefusals.clear();
  TakenRefusals = 0;
  NothingLeft = false;
  FailedReturn = ReturnStackFailure::None;
  UnbalancedCallAt = ConflictAt = InvalidVA;
  if (!Take || !Given || Registers.CalleesMayTakeArguments)
    return;
  for (const auto &[At, Cell] : Given->LostAt) {
    const auto Starts = [&](const Block &B) {
      return Function->Instructions[B.First].Address;
    };
    const auto Head = llvm::partition_point(
        Graph->Blocks, [&](const Block &B) { return Starts(B) < At; });
    if (Head == Graph->Blocks.end() || Starts(*Head) != At)
      continue;
    GivenRefusals.emplace_back(Head - Graph->Blocks.begin(), Cell);
    RefusedGivenCells |= uint64_t(1) << Cell;
  }
  TakenRefusals = GivenRefusals.size();
}

llvm::SmallVector<std::pair<va_t, uint32_t>, 4> BlockEvaluator::lostAt() const {
  llvm::SmallVector<std::pair<va_t, uint32_t>, 4> Lost;
  for (const auto &[Head, Cell] : GivenRefusals)
    Lost.emplace_back(Function->Instructions[Graph->Blocks[Head].First].Address,
                      Cell);
  return Lost;
}

bool BlockEvaluator::showsTakenRefusals() {
  return llvm::all_of(llvm::ArrayRef(GivenRefusals).take_front(TakenRefusals),
                      [&](const auto &Refused) {
                        return callLosesInLoop(Refused.first, Refused.second);
                      });
}

bool BlockEvaluator::callLosesInLoop(uint32_t Head, uint32_t Cell) {
  // An edge from a block that comes no earlier in the order closes a loop.
  // Where some blocks have an order of their own, that is not looked into.
  if (!Graph->EvaluationOrder.empty())
    return false;
  const uint64_t Bit = uint64_t(1) << Cell;
  if (InLoop.empty())
    InLoop.assign(Graph->Blocks.size(), 0);
  ++LoopStamp;
  LoopWork.clear();
  const auto Visit = [&](uint32_t Id) {
    if (InLoop[Id] == LoopStamp)
      return;
    InLoop[Id] = LoopStamp;
    LoopWork.push_back(Id);
  };
  for (uint32_t Pred : Graph->preds(Graph->Blocks[Head]))
    if (Graph->Blocks[Pred].OrderIndex >= Graph->Blocks[Head].OrderIndex)
      Visit(Pred);
  while (!LoopWork.empty()) {
    const uint32_t Id = LoopWork.back();
    LoopWork.pop_back();
    const BlockBody &B = Body->Blocks[Id];
    if (B.Lost & Bit) {
      // What a call through a register changes may be known once more is
      // assumed of the register.
      if (llvm::none_of(Body->statements(B), [](const Statement &S) {
            return S.Kind == StatementKind::Call && S.A != NoValue;
          }))
        return true;
      continue;
    }
    if (Id == Head || (BlockWrites[Id] & Bit))
      continue;
    for (uint32_t Pred : Graph->preds(Graph->Blocks[Id]))
      Visit(Pred);
  }
  return false;
}

void BlockEvaluator::dropGiven(uint32_t Head, uint32_t Index) {
  // A loop may lose the cell to a call in its body while the code after it
  // sets the cell again: another loop can still keep it.
  const uint32_t Cell = Body->Assumed[Index].Cell;
  if (GivenRefusals.size() < fast::limits::kMaxGivenLoopRefusals) {
    GivenRefusals.emplace_back(Head, Cell);
    RefusedGivenCells |= uint64_t(1) << Cell;
    return;
  }
  const uint64_t Bit = uint64_t(1) << Cell;
  RefusedCopies |= Bit;
  GivenCells &= ~Bit;
  DroppedCells |= Bit;
  NothingLeft = GivenCells == 0 && Given->Slots.empty();
}

bool BlockEvaluator::givenRefusedAt(uint32_t Head, uint32_t Cell) const {
  return llvm::is_contained(GivenRefusals, std::make_pair(Head, Cell));
}

bool BlockEvaluator::bearsOutGiven(uint32_t Pred) {
  if (!GivenCells)
    return true;
  bool Holds = true;
  Graph->forEachSuccessor(Graph->Blocks[Pred], [&](uint32_t Head) {
    const BlockBody &H = Body->Blocks[Head];
    if (!Holds || !H.Evaluated)
      return;
    for (uint32_t K = H.FirstAssumed; K != H.FirstAssumed + H.AssumedCount; ++K)
      if (AssumedWhy[K] == AssumedBy::Given &&
          llvm::none_of(Body->facts(Body->Blocks[Pred]),
                        [&](const CellValue &Known) {
                          return Known.Cell == Body->Assumed[K].Cell &&
                                 Known.V == Body->Assumed[K].V;
                        })) {
        dropGiven(Head, K);
        Holds = false;
        return;
      }
  });
  return Holds;
}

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
#include "FastOperation.h"
#include "FastRegisters.h"
#include "FastValue.h"
#include "FastWalk.h"
#include "ResourceLimits.h"
#include "StringTransfer.h"

#include "neverd/decode/Decoder.h"
#include "neverd/fast/FastDecompile.h"
#include "neverd/ir/X86/X86FPState.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/FuncDetector.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/low/LowIntrinsicOutputs.h"
#include "neverd/ir/low/NdOpEmulator.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ExecutableCodeOwnerIndex.h"
#include "neverd/support/BinaryLoading.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/raw_ostream.h"

#include <bit>
#include <cmath>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

using namespace neverd;
using namespace neverd::fast;
using namespace neverd::bench;

namespace {

llvm::cl::opt<std::string> Input(llvm::cl::Positional, llvm::cl::Required,
                                 llvm::cl::desc("<input image>"));
llvm::cl::opt<bool>
    ImageOnly("image-only", llvm::cl::init(false),
              llvm::cl::desc("Disable supplemental x64 memory trials"));
llvm::cl::opt<unsigned> Trials("trials", llvm::cl::init(kCheckTrials),
                               llvm::cl::desc("Random states for each block"));
llvm::cl::opt<unsigned>
    MaxReports("max-reports", llvm::cl::init(kCheckMaxReports),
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

// Supplemental x64 trials use a disjoint, sparse RW mapping. No bytes are
// allocated until a trial reads them. Keep scaled indices and stack offsets
// inside the mapping, with distinct bases for thread-local address spaces.
constexpr uint64_t FSBase = kCheckArenaBase + kCheckArenaSize / 2;
constexpr uint64_t GSBase = FSBase + kCheckPointerSpan;

bool addTrialMemory(const BinaryImage &Image, BinaryImage &Memory) {
  if (Image.Arch != Arch::X64)
    return false;
  Segment Arena;
  Arena.VA = kCheckArenaBase;
  Arena.Size = kCheckArenaSize;
  Arena.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  for (const Segment &S : Image.Segments)
    if (Arena.contains(S.VA) || S.contains(Arena.VA))
      return false;
  Memory.Arch = Image.Arch;
  Memory.Bits = Image.Bits;
  Memory.Format = Image.Format;
  Memory.Segments = Image.Segments;
  Memory.Segments.push_back(std::move(Arena));
  Segment Low;
  Low.VA = kCheckCompactBase;
  Low.Size = kCheckCompactEnd - kCheckCompactBase;
  Low.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  if (llvm::none_of(Image.Segments, [&](const Segment &S) {
        return Low.contains(S.VA) || S.contains(Low.VA);
      }))
    Memory.Segments.push_back(std::move(Low));
  return true;
}

struct Counts {
  uint64_t Supplemental = 0, Initialized = 0, Unobserved = 0;
  uint64_t Direct = 0, Fallthrough = 0, Partial = 0, Recovered = 0;
  uint64_t Blocks = 0, Checked = 0, Skipped = 0, Values = 0, Mismatches = 0;
  /// Functions with a vector register in one cell.
  uint64_t HeldVectors = 0;
  std::map<std::string, uint64_t> SkipReasons;
};

// A plain jump or a run of NOPs has no register result to sample. Check
// its graph edge against the lifted destination or the fallthrough PC.
enum class EdgeCheck { Other, Direct, Fallthrough, Mismatch };

EdgeCheck checkEdge(const ExploredFunction &Function,
                    const FunctionGraph &Graph, const fast::Block &G) {
  va_t Next = Function.Instructions[G.First].Address;
  bool Jump = false;
  for (uint32_t I = G.First; I < G.First + G.Count; ++I) {
    const auto &Insn = Function.Instructions[I];
    const auto Ops = Function.Ops[Insn];
    if (Insn.Gap || !Insn.Size || Ops.size() != 1 || Insn.GuardsNext ||
        Insn.Joined || Insn.Threaded || Insn.LeavesFunction ||
        Insn.FallsIntoEntry || Insn.Address != Next ||
        Insn.Size > UINT64_MAX - Next)
      return EdgeCheck::Other;
    const auto &Op = Ops.front();
    if (Op.Opcode == NdOp::NOP && !Op.NumInputs && !Op.Output.Size) {
      Next += Insn.Size;
      continue;
    }
    if (Op.Opcode != NdOp::BRANCH || Op.NumInputs != 1 ||
        !Op.Inputs[0].isConst() || I + 1 != G.First + G.Count)
      return EdgeCheck::Other;
    Jump = true;
    Next = Op.Inputs[0].Offset;
  }
  const uint32_t To = Jump ? G.Taken : G.Next;
  if (!Jump && To == NoBlock && G.Taken == NoBlock)
    return EdgeCheck::Other;
  if (To >= Graph.Blocks.size() || (Jump ? G.Next : G.Taken) != NoBlock ||
      Function.Instructions[Graph.Blocks[To].First].Address != Next)
    return EdgeCheck::Mismatch;
  return Jump ? EdgeCheck::Direct : EdgeCheck::Fallthrough;
}

/// One block under one random state.
class BlockCheck {
public:
  /// \p Own is the model the function was evaluated with, which may have
  /// vector registers in one cell each. \p Registers has them in the cells of
  /// the ranges, as the emulator does here.
  BlockCheck(const BinaryImage &Image, const RegisterModel &Registers,
             const RegisterModel &Own, const ValueGraph &Values,
             const ExploredFunction &Function, const FunctionGraph &Graph,
             const FunctionBody &Body, const FunctionFlow &Flow,
             const BlockEvaluator &Evaluator,
             const BinaryImage *Original = nullptr)
      : Image(Image), Registers(Registers), Own(Own), Values(Values),
        Function(Function), Graph(Graph), Body(Body), Flow(Flow),
        Evaluator(Evaluator), Emulator(Image), Calculator(Image),
        Original(Original), Synthetic(Original != nullptr) {
    if (Synthetic) {
      Emulator.setStoreLimit(kCheckStoreEntries);
      Emulator.setMemoryAddressSpaceBase(NdMemoryAddressSpace::X86FS, FSBase);
      Emulator.setMemoryAddressSpaceBase(NdMemoryAddressSpace::X86GS, GSBase);
    }
    if (Image.Arch == Arch::X64)
      Emulator.setX86LinearAddressBits(kCheckLinearAddressBits);
    Emulator.setStrictMode(true);
    Calculator.setStrictMode(true);
    for (const Segment &Seg : Image.Segments)
      if (Seg.isWritable() && Seg.isReadable() && Seg.Size > WritableSpan) {
        WritableBase = Seg.VA;
        WritableSpan = Seg.Size;
      }
    findFlagsLiveOut();
  }

  enum class State {
    Original,
    Aligned,
    Compact,
    Initialized,
    Mixed,
    Indexed,
    ZeroIndex,
    Nearby,
    Wide,
    PackedPointers,
    SparseIndex,
    ByteIndex,
    RepeatedByte,
    WideIndex
  };
  /// Empty when every checked value agreed, otherwise why the block was
  /// skipped (Skip set) or what differed.
  std::string run(uint32_t Id, uint64_t Seed, bool &Skip, uint64_t &Compared,
                  State Kind, bool StackSlot);
  bool initializedGlobal() const { return UsedGlobal; }

private:
  /// FlagsLiveOut of the function's machine code.
  void findFlagsLiveOut();
  uint64_t initial(uint32_t Cell) const {
    const uint64_t Bits = mix(Seed ^ (uint64_t(Cell) << 20) ^ 0x1234);
    if (Registers.cellBytes(Cell) == 1)
      return Bits & 1;
    if (Synthetic && Cell == Registers.StackPointer)
      return StackBase;
    return Pointers ? pointer(Bits) : Bits;
  }
  /// Ordinary trials use the middle of the image's writable memory.
  /// Supplemental trials use deterministic pointers to sparse memory.
  uint64_t pointer(uint64_t Bits) const {
    // Some registers are indices. Vary both the index and the alignment
    // of the remaining pointers without changing the original trials.
    if (Layout == State::Indexed || Layout == State::ZeroIndex) {
      if (Bits & 1)
        return Layout == State::ZeroIndex ? 0 : (Bits >> 16) & kCheckIndexMask;
    }
    // Try cache-line aligned bases with fewer index registers, byte
    // offsets and full-width pointers. Only use the low range when it
    // is disjoint from every input segment.
    if (Layout == State::WideIndex || Layout == State::SparseIndex ||
        Layout == State::ByteIndex || Layout == State::PackedPointers) {
      if (Layout == State::SparseIndex && !(Bits & kCheckSparseMask))
        return (Bits >> 4) & kCheckSparseMask;
      if (Layout == State::ByteIndex && (Bits & 1))
        return (Bits >> 4) & kCheckByteIndexMask;
      if (Layout == State::WideIndex && (Bits & 1))
        return (Bits >> 8) & kCheckIndexMask;
      const uint64_t Base =
          Compact
              ? kCheckCompactSpan + Bits % kCheckCompactSpan
              : kCheckArenaBase + kCheckPointerSpan + Bits % kCheckPointerSpan;
      return Base & ~(kCheckPointerAlignment - 1);
    }
    if (Compact && Layout == State::RepeatedByte)
      return UINT64_C(0x01010101) * (1 + Seed % kCheckFillMax);
    if (Compact && Layout == State::Nearby)
      return (4 * kCheckCompactSpan + Bits % kCheckNearbySpan) & ~uint64_t(63);
    if (Layout == State::Mixed && !(Bits & 3))
      return (Bits >> 8) & 0xff;
    if (Compact && Layout == State::Mixed)
      return ((kCheckCompactSpan + Bits % kCheckCompactSpan) & ~uint64_t(15)) +
             8;
    if (Compact)
      return (kCheckCompactSpan + Bits % kCheckCompactSpan) & ~uint64_t(31);
    if (Synthetic)
      return (kCheckArenaBase + kCheckPointerSpan + Bits % kCheckPointerSpan) &
             ~uint64_t(31);
    // Aligned, as a machine that traps on other addresses needs them.
    return (WritableBase + WritableSpan / 4 + Bits % (WritableSpan / 2)) &
           ~uint64_t(7);
  }
  uint8_t initialByte(uint64_t Address) const {
    if (Synthetic) {
      // Exercise unaligned loads and arrays of 32-bit pointers as well
      // as the naturally aligned 64-bit words used in ordinary trials.
      if (Compact && Layout == State::RepeatedByte)
        return static_cast<uint8_t>(pointer(0));
      const uint64_t Mask = Layout == State::PackedPointers ? 3 : 7;
      const uint64_t Word = pointer(mix(Seed ^ (Address & ~Mask)));
      return static_cast<uint8_t>(Word >> ((Address & Mask) * 8));
    }
    return static_cast<uint8_t>(mix(Seed ^ Address ^ 0xABCDEF) >> 17);
  }
  /// The byte at \p Address as a read under memory order \p Order sees it.
  std::optional<uint8_t> memoryByte(uint64_t Address, uint32_t Order);
  std::optional<uint64_t> memoryRead(uint64_t Address, unsigned Size,
                                     uint32_t Order);
  using Bytes = std::vector<uint8_t>;
  std::optional<uint64_t> eval(Value V);
  std::optional<Bytes> wide(Value V);
  std::optional<Bytes> elements(Value V);
  bool calculate(const ValueNode &N);
  bool syncView(const NdVar &Var, bool After);
  std::optional<uint64_t> operand(const NdVar &Var);
  std::optional<uint64_t> linear(uint64_t Offset,
                                 NdMemoryAddressSpace Space) const {
    if (Space == NdMemoryAddressSpace::Default)
      return Offset;
    if (Synthetic && Space == NdMemoryAddressSpace::X86FS)
      return FSBase + Offset;
    if (Synthetic && Space == NdMemoryAddressSpace::X86GS)
      return GSBase + Offset;
    return std::nullopt;
  }
  bool prepareLoad(const LowOp &Op);
  bool prepareBytes(const NdVar &Pointer, NdMemoryAddressSpace Space,
                    unsigned Size);
  bool compareOperands(const LowOp &Op, const Statement &S, unsigned First,
                       uint64_t &Compared);
  std::string checkIntrinsic(const LowOp &Op, const ExploredInstruction &Insn,
                             const BlockBody &B, size_t &Next,
                             uint64_t &Compared);
  bool checkTransfer(const LowOp &Op, const ExploredInstruction &Insn,
                     const Statement &S, uint32_t Index, uint64_t &Compared);
  bool checkMaskedStore(const LowOp &Op, const Statement &S, unsigned Width,
                        uint64_t &Compared);
  void recordWrite(uint64_t Address, unsigned Width, uint64_t Bits,
                   uint32_t Order);
  bool checkWriteBack(uint64_t Address, uint16_t Width, uint64_t Updated,
                      uint64_t &Compared);
  bool checkAtomic(const LowOp &Op, const Statement &S, uint32_t Index,
                   uint64_t &Compared);
  /// Notes the registers \p Op of instruction \p Index reads, and the one it
  /// writes.
  void noteReads(const LowOp &Op, uint32_t Index);
  void noteWrite(const LowOp &Op, uint32_t Index);
  /// Whether \p Derived is the low bytes of \p Held that Written says are all
  /// of a narrow argument or result in \p Cell.
  bool isNarrow(uint32_t Cell, uint64_t Derived, uint64_t Held) const;
  /// Whether \p Derived, the bytes of \p V, and what the emulator holds are
  /// the same, or \p V is made with a fused operation and they differ only in
  /// the bits of NaNs: the instruction gives a NaN it subtracts or negates
  /// back with its sign, and the graph has the negation apart.
  bool agrees(Value V, llvm::ArrayRef<uint8_t> Derived,
              llvm::ArrayRef<uint8_t> Held) const;
  uint64_t havoc(uint32_t Statement, uint32_t Cell) const {
    const uint64_t Bits =
        mix(Seed ^ (uint64_t(Statement) << 32) ^ (uint64_t(Cell) << 8) ^ 0x77);
    if (Registers.cellBytes(Cell) == 1)
      return Bits & 1;
    return Pointers ? pointer(Bits) : Bits;
  }

  const BinaryImage &Image;
  const RegisterModel &Registers;
  const RegisterModel &Own;
  const ValueGraph &Values;
  const ExploredFunction &Function;
  const FunctionGraph &Graph;
  const FunctionBody &Body;
  /// Which registers a later block reads: the route keeps no value for
  /// the others, as a flag the next instruction writes again.
  const FunctionFlow &Flow;
  const BlockEvaluator &Evaluator;
  /// By block, the flags a path on from its end may read before writing
  /// them, by the operations of the machine code. The evaluator writes no
  /// flag that every path on writes again first, and the flow over its
  /// values takes such a flag to pass unwritten through the block whose
  /// write it left out, as a test before a jump on its zero flag does of
  /// the carry. Every flag where the function may leave.
  std::vector<uint64_t> FlagsLiveOut;
  NdOpEmulator Emulator;
  NdOpEmulator Calculator;
  const BinaryImage *Original;
  bool Synthetic;
  bool Initialize = false;
  bool UsedGlobal = false;
  bool Compact = false;
  State Layout = State::Original;
  uint64_t Seed = 0;
  uint32_t Block = 0;
  uint64_t StackBase = 0;
  /// The image's largest writable range, and whether this run draws its
  /// register values from it.
  uint64_t WritableBase = 0;
  uint64_t WritableSpan = 0;
  bool Pointers = false;
  llvm::DenseMap<Value, uint64_t> Memo;
  std::map<Value, Bytes> WideMemo;
  std::map<std::pair<uint32_t, uint32_t>, Bytes> Results;
  llvm::DenseMap<uint32_t, uint64_t> Known;
  /// What the block did with a register of the convention since its start or
  /// its last call: how many low bytes it wrote together, and the first
  /// instruction that read them since. Above bytes written alone lies what
  /// the register merely still holds, from before the block or the call or
  /// of a value that another instruction read, which was made for that one:
  /// the convention gives it no meaning in an argument or a result.
  struct RegisterUse {
    unsigned Bytes = 0;
    std::optional<uint32_t> Reader;
  };
  llvm::DenseMap<uint32_t, RegisterUse> Uses;
  /// The last temporary that holds a whole register, of which instruction
  /// Index sets only the low bytes.
  struct {
    uint32_t Index = UINT32_MAX;
    uint32_t Cell = 0;
    unsigned Bytes = 0;
    uint64_t Temp = 0;
  } LowSet;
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
  const auto flagOf = [&](const WalkVar &Var, uint32_t &Cell) {
    unsigned Within = 0;
    return Var.isReg() && Registers.locate(Var.Offset, Cell, Within) &&
           Cell < 64 && Registers.TruthValued[Cell];
  };
  for (uint32_t Id = 0; Id < Blocks; ++Id) {
    const auto &B = Graph.Blocks[Id];
    for (uint32_t I = B.First; I != B.First + B.Count; ++I) {
      const ExploredInstruction &Insn = Function.Instructions[I];
      for (const WalkOp &Op : Function.Ops[Insn]) {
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
  if (Var.Size > 8)
    return std::nullopt;
  if (Var.isConst())
    return Var.Offset & maskOf(Var.Size);
  const std::optional<uint64_t> Bits = Emulator.getRegister(Var.Offset);
  if (!Bits)
    return std::nullopt;
  return *Bits & maskOf(Var.Size);
}

// The concrete emulator addresses a register by its starting offset. Keep
// full scalar cells authoritative between operations, materializing the
// x64 subregister or vector view at each read and splitting every write.
bool BlockCheck::syncView(const NdVar &Var, bool After) {
  if (!Var.isReg())
    return true;
  uint32_t Cell = 0;
  unsigned Within = 0;
  if (!Registers.locate(Var.Offset, Cell, Within))
    return false;
  if (Within) {
    const auto Base = Registers.cellOffset(Cell);
    auto Full = Emulator.getRegister(Base);
    if (!Full)
      return false;
    const unsigned Shift = Within * 8;
    const auto Mask = maskOf(Var.Size);
    if (After) {
      const auto Part = operand(Var);
      if (!Part)
        return false;
      Emulator.setRegister(Base, (*Full & ~(Mask << Shift)) | (*Part << Shift));
    } else
      Emulator.setRegister(Var.Offset, (*Full >> Shift) & Mask);
  } else if (Var.Size > 8) {
    if (After) {
      auto Result = Emulator.getRegisterBytes(Var.Offset);
      if (!Result || Result->size() < Var.Size)
        return false;
      for (unsigned I = 0; I < Var.Size; I += 8)
        Emulator.setRegister(Var.Offset + I, llvm::support::endian::read64le(
                                                 Result->data() + I));
    } else {
      Bytes Data(Var.Size);
      for (unsigned I = 0; I < Var.Size; I += 8) {
        auto Part = Emulator.getRegister(Var.Offset + I);
        if (!Part)
          return false;
        llvm::support::endian::write64le(Data.data() + I, *Part);
      }
      Emulator.setRegisterBytes(Var.Offset, Data);
    }
  }
  return true;
}

void BlockCheck::noteReads(const LowOp &Op, uint32_t Index) {
  for (unsigned K = 0; K < Op.NumInputs; ++K) {
    uint32_t Cell = 0;
    unsigned Within = 0;
    if (Op.Inputs[K].isReg() &&
        Registers.locate(Op.Inputs[K].Offset, Cell, Within))
      if (RegisterUse &Use = Uses[Cell]; !Use.Reader)
        Use.Reader = Index;
  }
}

void BlockCheck::noteWrite(const LowOp &Op, uint32_t Index) {
  uint32_t Cell = 0;
  unsigned Within = 0;
  if (Op.Output.isTemp()) {
    // A truth value set in the low byte of a register is lifted as the whole
    // register with that byte cleared and the value put there.
    if (Op.Opcode == NdOp::INT_AND && Op.Inputs[0].isReg() &&
        Op.Inputs[1].isConst() &&
        Registers.locate(Op.Inputs[0].Offset, Cell, Within) && !Within &&
        Op.Output.Size == Registers.cellBytes(Cell)) {
      const uint64_t Low = ~Op.Inputs[1].Offset & maskOf(Op.Output.Size);
      for (unsigned Bytes : {1u, 2u, 4u})
        if (Low == maskOf(Bytes))
          LowSet = {Index, Cell, Bytes, Op.Output.Offset};
    } else if (Op.Opcode == NdOp::INT_OR && Op.Inputs[0].isTemp() &&
               LowSet.Index == Index && LowSet.Temp == Op.Inputs[0].Offset)
      LowSet.Temp = Op.Output.Offset;
    return;
  }
  if (!Op.Output.isReg() || !Registers.locate(Op.Output.Offset, Cell, Within))
    return;
  const unsigned Width = Registers.cellBytes(Cell);
  RegisterUse &Use = Uses[Cell];
  unsigned Bytes = Within ? Width : std::min<unsigned>(Op.Output.Size, Width);
  const bool FromItself = llvm::any_of(
      llvm::ArrayRef(Op.Inputs, Op.NumInputs), [&](const NdVar &Input) {
        return Input.isReg() && Input.Offset == Op.Output.Offset;
      });
  // Bits changed in the low bytes leave the rest a part of the value.
  if (FromItself &&
      (Op.Opcode == NdOp::INT_AND || Op.Opcode == NdOp::INT_OR ||
       Op.Opcode == NdOp::INT_XOR || Op.Opcode == NdOp::INT_NOT)) {
    Use = {Use.Bytes ? std::max(Use.Bytes, Bytes) : Width, std::nullopt};
    return;
  }
  // A copy holds what the register copied does.
  if (Op.Opcode == NdOp::COPY && Op.Inputs[0].isTemp()) {
    if (LowSet.Index == Index && LowSet.Cell == Cell &&
        LowSet.Temp == Op.Inputs[0].Offset)
      Bytes = LowSet.Bytes;
  } else if (uint32_t From = 0;
             (Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::INT_ZEXT) &&
             Op.Inputs[0].isReg() &&
             Registers.locate(Op.Inputs[0].Offset, From, Within) && !Within) {
    if (const unsigned Held = Uses.lookup(From).Bytes)
      Bytes = std::min(Bytes, Held);
  }
  const bool Leftover = !Use.Bytes || (Use.Reader && *Use.Reader != Index);
  Use = {Leftover ? Bytes : std::max(Use.Bytes, Bytes), std::nullopt};
}

bool BlockCheck::isNarrow(uint32_t Cell, uint64_t Derived,
                          uint64_t Held) const {
  const unsigned Bytes = Uses.lookup(Cell).Bytes;
  return Bytes && Bytes < Registers.cellBytes(Cell) &&
         Derived == (Held & maskOf(Bytes));
}

bool BlockCheck::agrees(Value V, llvm::ArrayRef<uint8_t> Derived,
                        llvm::ArrayRef<uint8_t> Held) const {
  if (Derived == Held)
    return true;
  // What it is made of, once each, until a fused operation.
  llvm::SmallDenseSet<Value, 32> Seen;
  llvm::SmallVector<Value, 32> Work = {V};
  unsigned Bytes = 0;
  while (!Work.empty() && !Bytes) {
    const Value At = Work.pop_back_val();
    if (At == NoValue || !Seen.insert(At).second)
      continue;
    const ValueNode &N = Values.node(At);
    if (N.Kind == ValueKind::Operation && N.Opcode == NdOp::FLOAT_FMA)
      Bytes = N.Size;
    else if (N.Kind == ValueKind::Operation)
      Work.append({N.A, N.B, N.C});
    else if (N.Kind == ValueKind::Piece)
      Work.append({N.A, N.B});
  }
  if ((Bytes != 4 && Bytes != 8) || Derived.size() != Held.size() ||
      Derived.size() % Bytes)
    return false;
  const auto IsNaN = [&](llvm::ArrayRef<uint8_t> Lane) {
    return Bytes == 8
               ? std::isnan(llvm::support::endian::read<
                            double, llvm::endianness::little>(Lane.data()))
               : std::isnan(llvm::support::endian::read<
                            float, llvm::endianness::little>(Lane.data()));
  };
  for (; !Derived.empty();
       Derived = Derived.drop_front(Bytes), Held = Held.drop_front(Bytes))
    if (Derived.take_front(Bytes) != Held.take_front(Bytes) &&
        !(IsNaN(Derived) && IsNaN(Held)))
      return false;
  return true;
}

// Scalar SSE arithmetic read as plain operations by FastX86Intrinsics.
// The value graph has only the low lane, not the state or upper lanes.
std::optional<X86FPArithKind> x86BinaryArithmetic(NdOp Opcode) {
  switch (Opcode) {
  case NdOp::FLOAT_ADD:
    return X86FPArithKind::Add;
  case NdOp::FLOAT_SUB:
    return X86FPArithKind::Subtract;
  case NdOp::FLOAT_MULT:
    return X86FPArithKind::Multiply;
  case NdOp::FLOAT_DIV:
    return X86FPArithKind::Divide;
  default:
    return std::nullopt;
  }
}

// Recursive evaluation uses one calculator. Evaluate every child before
// loading any of the parent's temporaries.
constexpr uint64_t CalculationResult = TmpBase;
bool BlockCheck::calculate(const ValueNode &N) {
  LowOp Op;
  Op.Opcode = N.Opcode;
  Op.Output = NdVar::tmp(CalculationResult, N.Size);
  Bytes Inputs[3];
  for (Value Child : {N.A, N.B, N.C}) {
    if (Child == NoValue)
      continue;
    const auto Width = Values.node(Child).Size;
    if (Width <= 8) {
      const auto In = eval(Child);
      if (!In)
        return false;
      Op.addInput(NdVar::cst(*In, Width));
    } else {
      auto In = wide(Child);
      if (!In)
        return false;
      Inputs[Op.NumInputs] = std::move(*In);
      Op.addInput(NdVar::tmp(CalculationResult + 1 + Op.NumInputs, Width));
    }
  }
  Calculator.reset();
  Calculator.clearSkips();
  // The host's floating arithmetic can give a different NaN sign or
  // payload. Evaluate the graph's own operands under the target rules,
  // independently of the lifted instruction and its live MXCSR.
  if (Image.Arch == Arch::X64 && Op.NumInputs == 2 &&
      (N.Size == 4 || N.Size == 8) && Op.Inputs[0].Size == N.Size &&
      Op.Inputs[1].Size == N.Size) {
    if (const auto Kind = x86BinaryArithmetic(N.Opcode)) {
      const uint16_t Control = makeX86FPArithControl(
          *Kind, N.Size == 8, true, false, X86FPRounding::MXCSR);
      LowOp Lane;
      Lane.Opcode = NdOp::INTRINSIC;
      Lane.Output = NdVar::tmp(CalculationResult, 16);
      Lane.addInput(NdVar::cst(unsigned(Intrinsic::X86FPArith), 2));
      Lane.addInput(NdVar::cst(Control, 2));
      Lane.addInput(NdVar::cst(Op.Inputs[0].Offset, 16));
      Lane.addInput(NdVar::cst(Op.Inputs[1].Offset, 16));
      Lane.addInput(NdVar::cst(0, 16)); // No addend.
      Lane.addInput(NdVar::cst(1, 1));  // Only lane zero.
      return Calculator.step(Lane) && !Calculator.skips().any();
    }
  }
  // An x64 scalar conversion can feed a later packed instruction through
  // a pure FAST value. Evaluate one active lane with the same conversion
  // used by the scalar state operation, leaving the live MXCSR untouched.
  if (Image.Arch == Arch::X64 && N.Opcode == NdOp::FLOAT_FLOAT2FLOAT &&
      Op.NumInputs == 1 && Op.Inputs[0].isConst() &&
      ((Op.Inputs[0].Size == 4 && N.Size == 8) ||
       (Op.Inputs[0].Size == 8 && N.Size == 4))) {
    const uint16_t Control = makeX86FPConvertControl(
        X86FPConvertKind::FloatToFloat, Op.Inputs[0].Size == 8, N.Size == 8,
        false, false, X86FPRounding::MXCSR, 1);
    LowOp Lane;
    Lane.Opcode = NdOp::INTRINSIC;
    Lane.Output = NdVar::tmp(CalculationResult, 16);
    Lane.addInput(NdVar::cst(unsigned(Intrinsic::X86FPConvert), 2));
    Lane.addInput(NdVar::cst(Control, 2));
    Lane.addInput(NdVar::cst(Op.Inputs[0].Offset, 16));
    Lane.addInput(NdVar::cst(1, 1));
    return Calculator.step(Lane) && !Calculator.skips().any();
  }
  for (unsigned I = 0; I < Op.NumInputs; ++I)
    if (!Inputs[I].empty())
      Calculator.setRegisterBytes(Op.Inputs[I].Offset, Inputs[I]);
  return Calculator.step(Op) && !Calculator.skips().any();
}

// An operation done to each element of vectors, worked out from what its
// name says it does and not from how the graph takes one element out of it.
std::optional<BlockCheck::Bytes> BlockCheck::elements(Value V) {
  const ValueNode N = Values.node(V);
  const uint8_t Code = Values.elementsOf(V);
  const ElementOperation &Op = elementOperation(Code);
  const unsigned Width = elementBytes(Code);
  Bytes In[3];
  for (unsigned K = 0; K != 3; ++K) {
    const Value Operand = K == 0 ? N.A : K == 1 ? N.B : N.C;
    if (Operand == NoValue)
      continue;
    if (Values.node(Operand).Size > 8) {
      auto Data = wide(Operand);
      if (!Data)
        return std::nullopt;
      In[K] = std::move(*Data);
      continue;
    }
    const auto Bits = eval(Operand);
    if (!Bits)
      return std::nullopt;
    for (unsigned I = 0; I != Values.node(Operand).Size; ++I)
      In[K].push_back(static_cast<uint8_t>(*Bits >> (I * 8)));
  }
  // Element E of an operand, or the one number it is for all of them.
  const auto At = [&](unsigned K, unsigned E) {
    const unsigned First = In[K].size() == Width ? 0 : E * Width;
    uint64_t Bits = 0;
    for (unsigned I = 0; I != Width; ++I)
      Bits |= uint64_t(In[K].at(First + I)) << (I * 8);
    return Bits;
  };
  const auto Chosen = [&](unsigned K, unsigned E) {
    return (In[K].at(E / 8) >> (E % 8)) & 1;
  };
  const unsigned Bits = Width * 8;
  const auto Signed = [&](uint64_t X) { return llvm::SignExtend64(X, Bits); };
  const auto Less = [&](uint64_t X, uint64_t Y) {
    return Op.Opcode == NdOp::INT_LESS || Op.Opcode == NdOp::INT_LESSEQUAL
               ? X < Y
               : Signed(X) < Signed(Y);
  };
  const auto Holds = [&](uint64_t X, uint64_t Y) {
    switch (Op.Opcode) {
    case NdOp::INT_EQUAL:
      return X == Y;
    case NdOp::INT_NOTEQUAL:
      return X != Y;
    case NdOp::INT_LESSEQUAL:
    case NdOp::INT_SLESSEQUAL:
      return !Less(Y, X);
    default:
      return Less(X, Y);
    }
  };
  const auto Each = [&](uint64_t X, uint64_t Y) -> std::optional<uint64_t> {
    switch (Op.Opcode) {
    case NdOp::INT_ADD:
      return X + Y;
    case NdOp::INT_SUB:
      return X - Y;
    case NdOp::INT_MULT:
      return X * Y;
    case NdOp::INT_LEFT:
      return Y < Bits ? X << Y : 0;
    case NdOp::INT_RIGHT:
      return Y < Bits ? X >> Y : 0;
    case NdOp::INT_ASHR:
      return static_cast<uint64_t>(Signed(X) >>
                                   std::min<uint64_t>(Y, Bits - 1));
    default:
      return std::nullopt;
    }
  };
  Bytes Result;
  if (Op.makesMask()) {
    // A bit for each element of the operands, none above them.
    Result.assign(N.Size, 0);
    for (unsigned E = 0; E != In[0].size() / Width; ++E)
      if (Op.Does == ElementOperation::Gathered ? Signed(At(0, E)) < 0
          : Op.Does == ElementOperation::Compared
              ? Holds(At(0, E), At(1, E))
              : Holds(At(0, E) & At(1, E), 0))
        Result.at(E / 8) |= static_cast<uint8_t>(1u << (E % 8));
    return Result;
  }
  for (unsigned E = 0; E != N.Size / Width; ++E) {
    std::optional<uint64_t> Made = 0;
    switch (Op.Does) {
    case ElementOperation::Each:
      Made = Each(At(0, E), At(1, E));
      break;
    case ElementOperation::Equal:
      Made = At(0, E) == At(1, E) ? ~uint64_t(0) : 0;
      break;
    case ElementOperation::Greater:
      Made = Signed(At(0, E)) > Signed(At(1, E)) ? ~uint64_t(0) : 0;
      break;
    case ElementOperation::Least:
      Made = Less(At(0, E), At(1, E)) ? At(0, E) : At(1, E);
      break;
    case ElementOperation::Greatest:
      Made = Less(At(0, E), At(1, E)) ? At(1, E) : At(0, E);
      break;
    case ElementOperation::Signs:
      Made = Chosen(0, E) ? uint64_t(1) << (Bits - 1) : 0;
      break;
    case ElementOperation::Ones:
      Made = Chosen(0, E) ? ~uint64_t(0) : 0;
      break;
    case ElementOperation::Kept:
      Made = Chosen(0, E) ? At(1, E) : 0;
      break;
    case ElementOperation::Merged:
      Made = Chosen(1, E) ? At(2, E) : At(0, E);
      break;
    case ElementOperation::Low:
    case ElementOperation::High: {
      // Eight bytes of each operand by turns, of every sixteen.
      const unsigned Lane = 16 / Width, Half = E % Lane / 2;
      Made = At(E % 2, E - E % Lane + Half +
                           (Op.Does == ElementOperation::High ? Lane / 2 : 0));
      break;
    }
    case ElementOperation::Shuffled:
      Made = At(0, E - E % 4 + ((In[1].at(0) >> (E % 4 * 2)) & 3));
      break;
    case ElementOperation::Halves: {
      const auto Low = [&](unsigned K) {
        const uint64_t Half = At(K, E) & maskOf(Width / 2);
        return Op.Opcode == NdOp::INT_SEXT
                   ? static_cast<uint64_t>(llvm::SignExtend64(Half, Bits / 2))
                   : Half;
      };
      Made = Low(0) * Low(1);
      break;
    }
    case ElementOperation::Repeated:
      Made = In[0].at(E % In[0].size());
      break;
    case ElementOperation::Gathered:
    case ElementOperation::Compared:
    case ElementOperation::Tested:
      return std::nullopt;
    }
    if (!Made)
      return std::nullopt;
    for (unsigned I = 0; I != Width; ++I)
      Result.push_back(static_cast<uint8_t>(*Made >> (I * 8)));
  }
  return Result;
}

// What the text calls by a packed instruction's name is the numbers of its
// lanes, which the graph keeps beside it.
std::optional<BlockCheck::Bytes> BlockCheck::wide(Value V) {
  if (Values.hasLanes(V))
    V = Values.lanesOf(V);
  if (const auto Done = WideMemo.find(V); Done != WideMemo.end())
    return Done->second;
  if (Values.elementsOf(V)) {
    auto Made = elements(V);
    if (Made)
      WideMemo.emplace(V, *Made);
    return Made;
  }
  const ValueNode N = Values.node(V);
  if (N.Size <= 8 || Image.Arch != Arch::X64)
    return std::nullopt;
  Bytes Result(N.Size);
  if (N.Kind == ValueKind::Result && N.B == 0) {
    auto It = Results.find({N.A, N.B});
    if (It == Results.end() || It->second.size() != N.Size)
      return std::nullopt;
    return It->second;
  }
  if (N.Kind == ValueKind::Constant) {
    llvm::support::endian::write64le(Result.data(), Values.constantBits(V));
  } else if (N.Kind == ValueKind::Load) {
    const auto Offset = eval(N.A);
    if (!Offset)
      return std::nullopt;
    const auto Address =
        linear(*Offset, static_cast<NdMemoryAddressSpace>(N.Aux));
    if (!Address || uint64_t(N.Size - 1) > UINT64_MAX - *Address)
      return std::nullopt;
    for (unsigned I = 0; I < N.Size; ++I) {
      const auto Byte = memoryByte(*Address + I, N.B);
      if (!Byte)
        return std::nullopt;
      Result[I] = *Byte;
    }
  } else if (N.Kind == ValueKind::Entry && N.B == Block) {
    for (unsigned I = 0; I < N.Size; I += 8)
      llvm::support::endian::write64le(Result.data() + I, initial(N.A + I / 8));
  } else if (N.Kind == ValueKind::Clobbered) {
    for (unsigned I = 0; I < N.Size; I += 8)
      llvm::support::endian::write64le(Result.data() + I,
                                       havoc(N.A, N.B + I / 8));
  } else if (N.Kind == ValueKind::Operation && calculate(N)) {
    auto Data = Calculator.getRegisterBytes(CalculationResult);
    if (!Data || Data->size() != N.Size)
      return std::nullopt;
    Result = std::move(*Data);
  } else
    return std::nullopt;
  WideMemo.emplace(V, Result);
  return Result;
}

std::optional<uint64_t> BlockCheck::eval(Value V) {
  if (Values.hasLanes(V))
    V = Values.lanesOf(V);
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
    const auto Offset = eval(N.A);
    if (!Offset)
      return std::nullopt;
    const auto Address =
        linear(*Offset, static_cast<NdMemoryAddressSpace>(N.Aux));
    if (!Address)
      return std::nullopt;
    Bits = memoryRead(*Address, N.Size, N.B);
    break;
  }
  case ValueKind::Result: {
    const Statement &S = Body.Statements[N.A];
    if (S.Kind != StatementKind::Call) {
      const auto It = Results.find({N.A, N.B});
      if (It == Results.end() || It->second.size() < N.Size)
        return std::nullopt;
      Bits = 0;
      for (unsigned I = 0; I < N.Size; ++I)
        *Bits |= uint64_t(It->second[I]) << (I * 8);
      break;
    }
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
    if (!Old || !New || N.C >= 8)
      return std::nullopt;
    const uint64_t Mask = maskOf(Values.node(N.B).Size) << (N.C * 8);
    Bits = (*Old & ~Mask) | ((*New << (N.C * 8)) & Mask);
    break;
  }
  case ValueKind::Operation: {
    if (Values.elementsOf(V)) {
      const auto Made = elements(V);
      if (!Made)
        return std::nullopt;
      Bits = 0;
      for (unsigned I = 0; I < N.Size; ++I)
        *Bits |= uint64_t((*Made)[I]) << (I * 8);
      break;
    }
    if (!calculate(N))
      return std::nullopt;
    Bits = Calculator.getRegister(CalculationResult);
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
  const auto Memory = lowMemoryOperands(Op);
  return Memory.Complete && prepareBytes(*Memory.Address, Op.MemoryAddressSpace,
                                         Memory.AccessSize);
}

bool BlockCheck::prepareBytes(const NdVar &Pointer, NdMemoryAddressSpace Space,
                              unsigned Size) {
  // Give the emulator the initial bytes of what it is about to read, where
  // the image holds none and nothing wrote them.
  const auto Offset = operand(Pointer);
  if (!Offset)
    return false;
  const auto Address = linear(*Offset, Space);
  if (!Address || !Size || Size - 1 > UINT64_MAX - *Address)
    return false;
  // Only the final supplemental states model a process that has already
  // initialized some zero-filled writable globals. Never replace an image
  // constant, a byte seen earlier in this block, or an unaligned slice.
  const auto ZeroWord = [&] {
    if (!Initialize || Size != 8 || (*Address & 7))
      return false;
    const auto *Seg = Original->getSegmentFor(*Address);
    if (!Seg || !Seg->isWritable() || !Seg->isReadable() ||
        Seg->isExecutable() || !Seg->contains(*Address + 7) ||
        Original->readOnlyAfterRelocations(*Address, 8))
      return false;
    const uint64_t ByteOffset = *Address - Seg->VA;
    if (ByteOffset >= Seg->Data.size() || Seg->Data.size() - ByteOffset < 8 ||
        llvm::support::endian::read64le(Seg->Data.data() + ByteOffset) != 0)
      return false;
    for (unsigned I = 0; I < 8; ++I)
      if (Written.count(*Address + I) || Seeded.count(*Address + I))
        return false;
    return true;
  }();
  UsedGlobal |= ZeroWord;
  const auto Missing = [&](uint64_t At) {
    if (Written.count(At) || Seeded.count(At))
      return false;
    const Segment *Seg = Image.getSegmentFor(At);
    return ZeroWord || !Seg || At - Seg->VA >= Seg->Data.size();
  };
  for (unsigned I = 0; I < Size;) {
    const uint64_t At = *Address + I;
    if (!Missing(At)) {
      // A later aligned read must see this byte even if its first use
      // covered only part of an initially zero word.
      if (Initialize && !Written.count(At) && !Seeded.count(At)) {
        const auto *Seg = Image.getSegmentFor(At);
        Seeded[At] = Seg->Data[At - Seg->VA];
      }
      ++I;
      continue;
    }
    // Seed a contiguous run in one store. A byte at a time exhausts the
    // strict emulator's store limit on a handful of vector loads.
    unsigned Span = 1;
    while (Span < 8 && Span < Size - I && Missing(At + Span))
      ++Span;
    const unsigned Width = std::bit_floor(Span);
    uint64_t Bits = 0;
    for (unsigned K = 0; K < Width; ++K) {
      const uint8_t Byte = initialByte(At + K);
      Seeded[At + K] = Byte;
      Bits |= uint64_t(Byte)
              << (8 * (archLittleEndian(Image.Arch) ? K : Width - 1 - K));
    }
    LowOp Seed;
    Seed.Opcode = NdOp::STORE;
    Seed.addInput(NdVar::cst(At, 8));
    Seed.addInput(NdVar::cst(Bits, Width));
    if (!Emulator.step(Seed))
      return false;
    I += Width;
  }
  return true;
}

bool BlockCheck::compareOperands(const LowOp &Op, const Statement &S,
                                 unsigned First, uint64_t &Compared) {
  const auto Args = Body.operands(S);
  if (Args.size() + First != Op.NumInputs) {
    Trouble = "the number of effect operands differs";
    return false;
  }
  for (unsigned I = 0; I < Args.size(); ++I) {
    const auto &Var = Op.Inputs[First + I];
    if (Values.node(Args[I]).Size != Var.Size) {
      Trouble = "the width of an effect operand differs";
      return false;
    }
    if (Var.Size <= 8) {
      const auto Derived = eval(Args[I]), Held = operand(Var);
      if (!Derived || !Held)
        return false;
      if (*Derived != *Held)
        Trouble = "a different scalar operand for an effect";
    } else {
      const auto Derived = wide(Args[I]);
      std::optional<Bytes> Held;
      if (Var.isConst()) {
        // LowIR constants carry one word with zeros in the high bytes.
        Held.emplace(Var.Size);
        llvm::support::endian::write64le(Held->data(), Var.Offset);
      } else
        Held = Emulator.getRegisterBytes(Var.Offset);
      if (!Derived || !Held || Held->size() < Var.Size)
        return false;
      if (llvm::ArrayRef<uint8_t>(*Held).take_front(Var.Size) !=
          llvm::ArrayRef<uint8_t>(*Derived))
        Trouble = "a different vector operand for an effect";
    }
    ++Compared;
    if (!Trouble.empty())
      return false;
  }
  return true;
}

// Reuse the bounded scalar lowering for exact 64-bit MOVS and STOS.
// Check each element in execution order, including overlapping transfers,
// and bind all completion words in the same order as the value graph.
bool BlockCheck::checkTransfer(const LowOp &Op, const ExploredInstruction &Insn,
                               const Statement &S, uint32_t Index,
                               uint64_t &Compared) {
  const auto Shape = analysis::detail::stringTransferShape(Op);
  if (!Shape || !Shape->CompleteState || !S.ChangesMemory)
    return false;
  const auto Count = operand(Op.Inputs[Shape->CountInput]);
  const auto Status = operand(Op.Inputs[4]);
  if (!Count || !Status)
    return false;
  const bool Backward = (*Status >> X86RepDirectionShift) & 1;
  std::vector<LowOp> Code;
  for (const WalkOp &Part : Function.Ops[Insn])
    Code.push_back(Function.Ops.expand(Insn, Part));
  auto Steps = analysis::detail::lowerStringTransfer(
      Op, *Count, Backward, Code, UINT64_MAX, kCheckTransferOperations);
  if (!Steps) {
    llvm::consumeError(Steps.takeError());
    return false;
  }

  const auto Source = operand(Op.Inputs[1]);
  const auto Destination = operand(Op.Inputs[Shape->Fill ? 1 : 2]);
  const auto Fill = operand(Op.Inputs[3]);
  if (!Source || !Destination || !Fill)
    return false;
  const unsigned Width = Shape->ElementBytes;
  uint64_t Delta = 0;
  for (const auto &Step : *Steps) {
    if (Step.Opcode == NdOp::LOAD && !prepareLoad(Step))
      return false;
    if (!Emulator.step(Step) || Emulator.skips().any())
      return false;
    if (Step.Opcode != NdOp::STORE)
      continue;
    const auto Memory = lowMemoryOperands(Step);
    if (!Memory.Complete || Memory.AccessSize != Width)
      return false;
    const uint64_t Address = *Destination + Delta;
    // Earlier elements of this same statement are visible to this read.
    const auto Expected = Shape->Fill
                              ? std::optional<uint64_t>(*Fill & maskOf(Width))
                              : memoryRead(*Source + Delta, Width, S.Order + 1);
    if (!Expected)
      return false;
    if (operand(*Memory.Address) != Address ||
        operand(*Memory.StoredValue) != Expected) {
      Trouble = "a repeated transfer element differs";
      return false;
    }
    Compared += 2;
    recordWrite(Address, Width, *Expected, S.Order);
    Delta = Backward ? Delta - Width : Delta + Width;
  }

  const auto Which = static_cast<Intrinsic>(Op.Inputs[0].Offset);
  const auto Outputs = collectLowIntrinsicOutputBindings(
      Op, llvm::ArrayRef(Code).drop_front(Op.Seq + 1),
      intrinsicOutputCount(Which));
  if (Outputs.size() != intrinsicOutputCount(Which))
    return false;
  for (uint32_t I = 0; I < Outputs.size(); ++I) {
    auto Result = Emulator.getRegisterBytes(Outputs[I].Offset);
    if (!Result || Result->size() < Outputs[I].Size)
      return false;
    Result->resize(Outputs[I].Size);
    Results[{Index, I}] = std::move(*Result);
  }
  return true;
}

void BlockCheck::recordWrite(uint64_t Address, unsigned Width, uint64_t Bits,
                             uint32_t Order) {
  for (unsigned I = 0; I < Width; ++I)
    Written[Address + I].emplace_back(
        Order,
        static_cast<uint8_t>(
            Bits >> (8 * (archLittleEndian(Image.Arch) ? I : Width - 1 - I))));
}

// The strict emulator validated the shape and completed the entire store.
// Derive the active lanes from FAST's operands. Inactive lanes need no
// backing memory and must not shadow a previous write in a later load.
bool BlockCheck::checkMaskedStore(const LowOp &Op, const Statement &S,
                                  unsigned Width, uint64_t &Compared) {
  const auto Args = Body.operands(S);
  if (Args.size() != 3)
    return false;
  const auto Offset = eval(Args[0]);
  const auto Base =
      Offset ? linear(*Offset, Op.MemoryAddressSpace) : std::nullopt;
  const auto Vector = [&](Value V) -> std::optional<Bytes> {
    if (Values.node(V).Size != 8)
      return wide(V);
    const auto Bits = eval(V);
    if (!Bits)
      return std::nullopt;
    Bytes Data(8);
    llvm::support::endian::write64le(Data.data(), *Bits);
    return Data;
  };
  const auto Mask = Vector(Args[1]), Data = Vector(Args[2]);
  if (!Base || !Mask || !Data || Mask->size() != Data->size() ||
      Data->size() % Width)
    return false;
  for (size_t I = 0; I < Data->size(); I += Width) {
    if (!((*Mask)[I + Width - 1] & 0x80))
      continue;
    if (I + Width - 1 > UINT64_MAX - *Base)
      return false;
    uint64_t Bits = 0;
    for (unsigned K = 0; K < Width; ++K)
      Bits |= uint64_t((*Data)[I + K]) << (K * 8);
    if (!checkWriteBack(*Base + I, Width, Bits, Compared))
      return false;
    recordWrite(*Base + I, Width, Bits, S.Order);
  }
  return true;
}

std::string BlockCheck::checkIntrinsic(const LowOp &Op,
                                       const ExploredInstruction &Insn,
                                       const BlockBody &B, size_t &Next,
                                       uint64_t &Compared) {
  if (!Op.NumInputs || !Op.Inputs[0].isConst() || Image.Arch != Arch::X64)
    return "an unsupported intrinsic";
  const auto Which = static_cast<Intrinsic>(Op.Inputs[0].Offset);
  const bool FP = isX86FPStateIntrinsic(Which);
  const bool Hint =
      Which == Intrinsic::Prefetch || Which == Intrinsic::PrefetchT0 ||
      Which == Intrinsic::PrefetchT1 || Which == Intrinsic::PrefetchT2 ||
      Which == Intrinsic::PrefetchNta || Which == Intrinsic::PrefetchW ||
      Which == Intrinsic::PrefetchWT1;
  const bool Pure = Op.Output.Size && !isSideeffectIntrinsic(Which) &&
                    intrinsicOutputCount(Which) <= 1;
  const bool Division = Which == Intrinsic::X86RequireDivPrecondition;
  const bool Transfer = Which == Intrinsic::X86RepMovsState ||
                        Which == Intrinsic::X86RepStosState;
  const bool Control =
      Which == Intrinsic::Ldmxcsr || Which == Intrinsic::Stmxcsr;
  const bool Locked = Which == Intrinsic::X86LockedAnd ||
                      Which == Intrinsic::X86LockedOr ||
                      Which == Intrinsic::X86LockedXor;
  const unsigned StoreWidth = Which == Intrinsic::MaskedStoreB   ? 1
                              : Which == Intrinsic::MaskedStoreW ? 2
                              : Which == Intrinsic::MaskedStoreD ? 4
                              : Which == Intrinsic::MaskedStoreQ ? 8
                                                                 : 0;
  if (!FP && !Hint && !Pure && !Division && !Transfer && !Control && !Locked &&
      !StoreWidth && Which != Intrinsic::RequireAligned)
    return std::string("unsupported intrinsic ") + intrinsicName(Which);
  if (isX86FPStateMemoryIntrinsic(Which)) {
    const auto Shape = x86FPStateLowShape(Op, Image.Arch);
    if (!x86FPStateShapeIsValid(Which, Shape) ||
        !prepareBytes(
            Op.Inputs[1], Op.MemoryAddressSpace,
            x86FPStateMemoryBytes(Which, Op.Output.Size, Shape.Control)))
      return "an unavailable floating-point memory operand";
  }
  // Initialize backing bytes for a masked load. Only the strict emulator
  // selects which elements are read, including masks with no active lane.
  if (Synthetic &&
      (Which == Intrinsic::MaskedLoadB || Which == Intrinsic::MaskedLoadW ||
       Which == Intrinsic::MaskedLoadD || Which == Intrinsic::MaskedLoadQ) &&
      Op.NumInputs == 3 &&
      !prepareBytes(Op.Inputs[1], Op.MemoryAddressSpace, Op.Output.Size))
    return "unavailable backing for a masked load";

  // FAST may express FP state, proven alignment and an instruction that only
  // computes as plain operations: what follows is compared with the
  // emulator's result. An explicit effect must match at the same instruction,
  // including its operands. Its result supplies the graph's opaque result
  // node.
  const auto Statements = Body.statements(B);
  const bool Explicit = Next < Statements.size() &&
                        Statements[Next].Kind == StatementKind::Intrinsic &&
                        Statements[Next].Address == Insn.Address &&
                        Statements[Next].Target == Op.Inputs[0].Offset;
  if (!Explicit && !FP && !Pure && !Division &&
      Which != Intrinsic::RequireAligned)
    return "an intrinsic without a matching statement";
  if (Explicit && !compareOperands(Op, Statements[Next], 1, Compared))
    return "an unavailable intrinsic argument";
  if (Transfer) {
    if (!checkTransfer(Op, Insn, Statements[Next],
                       B.FirstStatement + static_cast<uint32_t>(Next),
                       Compared))
      return "an unavailable repeated transfer";
    ++Next;
    return {};
  }
  std::optional<uint64_t> LockedAddress;
  uint64_t Updated = 0;
  if (Locked) {
    if (!x86SystemStateShapeIsValid(Which,
                                    x86SystemStateLowShape(Op, Image.Arch)) ||
        !prepareBytes(Op.Inputs[1], Op.MemoryAddressSpace, Op.Inputs[2].Size))
      return "an unavailable atomic memory operand";
    const auto Offset = operand(Op.Inputs[1]);
    const auto Data = operand(Op.Inputs[2]);
    if (Offset)
      LockedAddress = linear(*Offset, Op.MemoryAddressSpace);
    if (!LockedAddress || !Data)
      return "an unavailable atomic input";
    const auto Before =
        memoryRead(*LockedAddress, Op.Inputs[2].Size, Statements[Next].Order);
    if (!Before)
      return "an unknown word before an atomic operation";
    Updated = Which == Intrinsic::X86LockedAnd  ? *Before & *Data
              : Which == Intrinsic::X86LockedOr ? *Before | *Data
                                                : *Before ^ *Data;
  }
  if (Control && (Op.NumInputs != 2 ||
                  (Which == Intrinsic::Ldmxcsr &&
                   !prepareBytes(Op.Inputs[1], Op.MemoryAddressSpace, 4))))
    return "an unavailable floating-point control word";
  if (!Emulator.step(Op) || Emulator.skips().any()) {
    // FAST leaves the check of a division out where it passes whatever the
    // registers hold.
    if (Division && !Explicit && operand(Op.Inputs[2]) &&
        (operand(Op.Inputs[1]) ||
         Emulator.getRegisterBytes(Op.Inputs[1].Offset))) {
      Trouble = "a division whose check was left out does not pass it";
      return Trouble;
    }
    return Division
               ? "an unproved division precondition"
               : std::string("the emulator rejects ") + intrinsicName(Which);
  }
  if (StoreWidth &&
      !checkMaskedStore(Op, Statements[Next], StoreWidth, Compared))
    return "an unavailable masked store";
  if (LockedAddress) {
    if (!checkWriteBack(*LockedAddress, Op.Inputs[2].Size, Updated, Compared))
      return "an unavailable atomic write";
    recordWrite(*LockedAddress, Op.Inputs[2].Size, Updated,
                Statements[Next].Order);
  }
  if (Which == Intrinsic::Stmxcsr) {
    const auto Offset = operand(Op.Inputs[1]);
    const auto Address =
        Offset ? linear(*Offset, Op.MemoryAddressSpace) : std::nullopt;
    if (!Address)
      return "an unknown floating-point control address";
    recordWrite(*Address, 4, Emulator.getMXCSR(), Statements[Next].Order);
  }
  // One written as plain operations has a check of its own for the alignment
  // its operand in memory needs, where nothing proves it.
  if (!Explicit && isX86FPStateMemoryIntrinsic(Which) &&
      Next < Statements.size() &&
      Statements[Next].Kind == StatementKind::Intrinsic &&
      Statements[Next].Address == Insn.Address &&
      Statements[Next].Target ==
          static_cast<uint64_t>(Intrinsic::RequireAligned)) {
    const auto Checked = eval(Body.operands(Statements[Next])[0]);
    ++Compared;
    if (Checked != operand(Op.Inputs[1])) {
      Trouble = "a different address checked for its alignment";
      return Trouble;
    }
    ++Next;
  }
  if (Explicit) {
    if (Op.Output.Size) {
      auto Result = Emulator.getRegisterBytes(Op.Output.Offset);
      if (!Result || Result->size() < Op.Output.Size)
        return "an unknown intrinsic result";
      Result->resize(Op.Output.Size);
      Results[{B.FirstStatement + Next, 0}] = std::move(*Result);
    }
    ++Next;
  }
  return {};
}

// Check both halves of the read-modify-write. The graph's result is the
// old word, and a later load must see the new one, in memory order.
bool BlockCheck::checkAtomic(const LowOp &Op, const Statement &S,
                             uint32_t Index, uint64_t &Compared) {
  const auto Memory = lowMemoryOperands(Op);
  const auto Width = Memory.AccessSize;
  if (!Memory.Complete || Width > 8 || Image.Arch != Arch::X64 ||
      !compareOperands(Op, S, 0, Compared) || !prepareLoad(Op))
    return false;
  const auto Offset = operand(*Memory.Address);
  const auto Data = operand(*Memory.StoredValue);
  if (!Offset || !Data)
    return false;
  const auto Address = linear(*Offset, Op.MemoryAddressSpace);
  if (!Address)
    return false;
  const auto Old = memoryRead(*Address, Width, S.Order);
  if (!Old)
    return false;
  uint64_t Updated = *Data;
  bool Store = true;
  if (Op.Opcode == NdOp::ATOMIC_ADD)
    Updated = (*Old + Updated) & maskOf(Width);
  if (Memory.ExpectedValue) {
    const auto Expected = operand(*Memory.ExpectedValue);
    if (!Expected)
      return false;
    Store = *Old == *Expected;
    if (!Store)
      Updated = *Old;
  }
  if (!Emulator.step(Op) || Emulator.skips().any())
    return false;
  if (operand(Op.Output) != Old) {
    Trouble = "the old word of an atomic operation differs";
    return false;
  }
  ++Compared;
  if (!checkWriteBack(*Address, Width, Updated, Compared))
    return false;
  auto &DataOut = Results[{Index, 0}];
  for (unsigned I = 0; I < Width; ++I)
    DataOut.push_back(static_cast<uint8_t>(*Old >> (I * 8)));
  if (Store)
    recordWrite(*Address, Width, Updated, S.Order);
  return true;
}

bool BlockCheck::checkWriteBack(uint64_t Address, uint16_t Width,
                                uint64_t Updated, uint64_t &Compared) {
  LowOp Read;
  Read.Opcode = NdOp::LOAD;
  // The lifter allocates temporaries at multiples of TmpStride.
  static_assert(TmpStride > 1);
  Read.Output = NdVar::tmp(TmpBase + 1, Width);
  Read.addInput(NdVar::cst(Address, 8));
  if (!Emulator.step(Read) || Emulator.skips().any())
    return false;
  if (operand(Read.Output) != Updated) {
    Trouble = "the stored word differs after write-back";
    return false;
  }
  ++Compared;
  return true;
}

std::string BlockCheck::run(uint32_t Id, uint64_t TheSeed, bool &Skip,
                            uint64_t &Compared, State Kind, bool StackSlot) {
  Skip = false;
  UsedGlobal = false;
  Layout = Kind;
  Initialize = Kind != State::Original && Kind != State::Aligned &&
               Kind != State::Compact;
  Compact = (Kind == State::Compact ||
             (Initialize && Kind != State::Wide && Kind != State::WideIndex)) &&
            Image.Segments.back().VA == kCheckCompactBase;
  Trouble.clear();
  Seed = TheSeed;
  Block = Id;
  Memo.clear();
  WideMemo.clear();
  Results.clear();
  Known.clear();
  Uses.clear();
  Written.clear();
  Seeded.clear();
  Emulator.reset();
  Emulator.clearSkips();
  // Even seeds draw register values from writable memory, so that reads
  // and writes through them are ones the emulator carries out.
  Pointers = WritableSpan >= kCheckMinWritableSpan && (Seed & 1) == 0;
  StackBase = Pointers ? (WritableBase + WritableSpan / 2) & ~uint64_t(15)
                       : (mix(Seed ^ 0x5555) & 0x00007FFFFFFFF000ULL) |
                             0x100000000000ULL;
  if (Synthetic) {
    StackBase =
        Compact ? kCheckCompactEnd / 2 : kCheckArenaBase + kCheckArenaSize / 4;
    if (StackSlot)
      StackBase += 8;
  }
  const auto SkipFor = [&](std::string Why) {
    if (!Trouble.empty())
      return Trouble;
    Skip = true;
    return Why;
  };

  const fast::Block &G = Graph.Blocks[Id];
  const BlockBody &B = Body.Blocks[Id];
  for (const CellValue &Fact : Body.known(B)) {
    if (Own.holdsVector(Fact.Cell)) {
      const std::optional<Bytes> Data = wide(Fact.V);
      if (!Data)
        return SkipFor("an entry fact of a vector register is not known");
      for (unsigned I = 0; I < Data->size(); I += 8)
        Known[Fact.Cell + I / 8] =
            llvm::support::endian::read64le(Data->data() + I);
      continue;
    }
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

  bool Views = false;
  // Every register the block's operations name starts with a value.
  for (uint32_t I = G.First; I != G.First + G.Count; ++I) {
    const ExploredInstruction &Insn = Function.Instructions[I];
    for (const WalkOp &Op : Function.Ops[Insn]) {
      auto Seen = [&](const WalkVar &Var) {
        if (!Var.isReg())
          return true;
        uint32_t Cell = 0;
        unsigned Within = 0;
        if (!Registers.locate(Var.Offset, Cell, Within))
          return false;
        if (Within || Var.Size > 8 || Var.Size > Registers.cellBytes(Cell)) {
          if (Image.Arch != Arch::X64 || Registers.cellBytes(Cell) != 8)
            return false;
          if (Within) {
            if (Within + Var.Size > 8)
              return false;
          } else {
            if (Var.Size % 8)
              return false;
            for (unsigned K = 1; K < Var.Size / 8; ++K) {
              if (Registers.cellBytes(Cell + K) != 8 ||
                  Registers.cellOffset(Cell + K) != Var.Offset + K * 8)
                return false;
              Emulator.setRegister(Registers.cellOffset(Cell + K),
                                   Start(Cell + K));
            }
          }
          Views = true;
        }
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
  // Of an argument or a result the register \p Narrow passes, the bytes the
  // block wrote may be all of it.
  auto Compare = [&](Value V, std::optional<uint64_t> Held, const char *What,
                     va_t At, uint32_t Narrow = UINT32_MAX) {
    if (V == NoValue || !Held)
      return;
    const std::optional<uint64_t> Derived = eval(V);
    if (!Derived)
      return;
    ++Compared;
    const unsigned Size = Values.node(V).Size;
    const uint64_t Whole = *Held & maskOf(Size);
    if (*Derived == Whole ||
        (Narrow != UINT32_MAX && isNarrow(Narrow, *Derived, Whole)))
      return;
    uint8_t A[8], B[8];
    llvm::support::endian::write64le(A, *Derived);
    llvm::support::endian::write64le(B, Whole);
    if (!agrees(V, llvm::ArrayRef(A, Size), llvm::ArrayRef(B, Size)) &&
        Trouble.empty())
      Trouble = std::string(What) + " at 0x" + llvm::utohexstr(At) +
                ": the route derives 0x" + llvm::utohexstr(*Derived) +
                ", the emulator holds 0x" + llvm::utohexstr(Whole);
  };
  auto Snapshot = [&](const Statement &S, va_t At) {
    const llvm::ArrayRef<Value> Operands = Body.operands(S);
    for (unsigned K = 0; K < Registers.IntegerArguments.size(); ++K) {
      const uint32_t Cell = Registers.IntegerArguments[K];
      Compare(Operands[K], Emulator.getRegister(Registers.cellOffset(Cell)),
              "an argument register", At, Cell);
    }
  };

  for (uint32_t I = G.First; I != G.First + G.Count; ++I) {
    const ExploredInstruction &Insn = Function.Instructions[I];
    for (const WalkOp &Walked : Function.Ops[Insn]) {
      const LowOp Op = Function.Ops.expand(Insn, Walked);
      noteReads(Op, I);
      if (Views)
        for (unsigned K = 0; K < Op.NumInputs; ++K)
          if (!syncView(Op.Inputs[K], false))
            return SkipFor("an incomplete register input");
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
        if (std::string Reason = checkIntrinsic(Op, Insn, B, Next, Compared);
            !Reason.empty())
          return SkipFor(std::move(Reason));
        break;
      case NdOp::ATOMIC_XCHG:
      case NdOp::ATOMIC_ADD:
      case NdOp::ATOMIC_CMPXCHG: {
        if (Next >= Statements.size() ||
            Statements[Next].Kind != StatementKind::Atomic ||
            Statements[Next].Address != Insn.Address ||
            Statements[Next].Opcode != Op.Opcode ||
            Statements[Next].Size != Op.Output.Size ||
            Statements[Next].Space !=
                static_cast<uint8_t>(Op.MemoryAddressSpace))
          return "a different atomic operation at 0x" +
                 llvm::utohexstr(Insn.Address);
        if (!checkAtomic(Op, Statements[Next], B.FirstStatement + Next,
                         Compared))
          return SkipFor("an unavailable atomic operation");
        ++Next;
        break;
      }
      case NdOp::LOAD:
        if (!Synthetic &&
            Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
          return SkipFor("a segment-relative read");
        if (!prepareLoad(Op) || !Emulator.step(Op))
          return SkipFor("a read the emulator does not carry out");
        break;
      case NdOp::STORE: {
        if (!Synthetic &&
            Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
          return SkipFor("a segment-relative write");
        if (Next >= Statements.size() ||
            Statements[Next].Kind != StatementKind::Store)
          return "the route has no store for the one at 0x" +
                 llvm::utohexstr(Insn.Address);
        const Statement &S = Statements[Next++];
        const auto Memory = lowMemoryOperands(Op);
        if (!Memory.Complete)
          return SkipFor("an incomplete store");
        const NdVar &DataVar = *Memory.StoredValue;
        const auto Offset = operand(*Memory.Address);
        if (!Offset)
          return SkipFor("an unknown store address");
        if (S.Space != static_cast<uint8_t>(Op.MemoryAddressSpace))
          return "a different address space for a store";
        const auto Address = linear(*Offset, Op.MemoryAddressSpace);
        const auto Stored = operand(DataVar);
        Compare(S.A, Offset, "a store's address", Insn.Address);
        Compare(S.B, Stored, "a stored value", Insn.Address);
        if (!Address || uint64_t(DataVar.Size - 1) > UINT64_MAX - *Address)
          return SkipFor("a store outside the address space");
        if (DataVar.Size > 8 && Image.Arch == Arch::X64) {
          auto Data = Emulator.getRegisterBytes(DataVar.Offset);
          const auto Derived = wide(S.B);
          if (!Data || Data->size() < DataVar.Size || !Derived ||
              DataVar.isConst())
            return SkipFor("an incomplete vector store");
          Data->resize(DataVar.Size);
          ++Compared;
          if (!agrees(S.B, *Derived, *Data))
            return "a different vector stored at 0x" +
                   llvm::utohexstr(Insn.Address);
          if (!Emulator.step(Op))
            return SkipFor("a vector write outside writable memory");
          for (unsigned I = 0; I < Data->size(); ++I)
            Written[*Address + I].emplace_back(S.Order, (*Data)[I]);
          break;
        }
        if (!Stored)
          return SkipFor("a store of something the emulator cannot show");
        recordWrite(*Address, DataVar.Size, *Stored, S.Order);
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
        // Through a dispatcher's slot it goes to the address in the register
        // the dispatcher reads.
        const bool Dispatched =
            Op.Opcode != NdOp::CALL && Op.Inputs[0].isConst() &&
            llvm::is_contained(Registers.CallDispatchers, Op.Inputs[0].Offset);
        const NdVar Destination =
            Dispatched
                ? NdVar::reg(Registers.DispatchedAddress,
                             static_cast<uint16_t>(Registers.AddressBytes))
                : Op.Inputs[0];
        if (S.A != NoValue)
          Compare(S.A, operand(Destination), "a computed destination",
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
        Uses.clear();
        // Nor does the block say what a callee takes off the stack: that is
        // what the whole function needs it to be.
        if (const int32_t Taken = Evaluator.takenOffBy(Insn.Address)) {
          const uint64_t Top = Registers.cellOffset(Registers.StackPointer);
          if (const auto Held = Emulator.getRegister(Top))
            Emulator.setRegister(Top, (*Held + static_cast<uint64_t>(Taken)) &
                                          maskOf(Registers.AddressBytes));
        }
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
                  "the result register at a return", Insn.Address,
                  Registers.IntegerResult);
        }
        break;
      case NdOp::NOP:
        break;
      default:
        if (Op.Output.Size > 8 && Image.Arch != Arch::X64)
          return SkipFor("a value wider than eight bytes");
        if (!Emulator.step(Op))
          return SkipFor(std::string("the emulator does not carry out ") +
                         ndOpName(Op.Opcode));
        break;
      }
      if (Views && !syncView(Op.Output, true))
        return SkipFor("an incomplete register result");
      if (Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL)
        noteWrite(Op, I);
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
    // x64 retains written integer and vector cells even if no successor
    // reads them. Only flag writes may have been elided by markUnseen.
    const bool Retained =
        Image.Arch == Arch::X64 && !Registers.TruthValued[Out.Cell];
    if (Registers.cellBytes(Out.Cell) > 8 ||
        (!Retained && !Flow.liveOut(Id, Out.Cell)))
      continue;
    if (Out.Cell < 64 && Registers.TruthValued[Out.Cell] &&
        !((FlagsLiveOut[Id] >> Out.Cell) & 1))
      continue;
    const std::string What = "the register at offset " +
                             std::to_string(Registers.cellOffset(Out.Cell)) +
                             " where the block ends";
    if (Own.holdsVector(Out.Cell)) {
      Bytes Held(Own.cellBytes(Out.Cell));
      bool Whole = true;
      for (unsigned I = 0; I < Held.size() && Whole; I += 8) {
        const auto Part =
            Emulator.getRegister(Registers.cellOffset(Out.Cell + I / 8));
        Whole = Part.has_value();
        if (Whole)
          llvm::support::endian::write64le(Held.data() + I, *Part);
      }
      const std::optional<Bytes> Derived = wide(Out.V);
      if (!Whole || !Derived)
        continue;
      ++Compared;
      if (!agrees(Out.V, *Derived, Held) && Trouble.empty())
        Trouble = What + " at 0x" + llvm::utohexstr(End) +
                  ": the route derives 0x" +
                  llvm::toHex(Bytes(Derived->rbegin(), Derived->rend())) +
                  ", the emulator holds 0x" +
                  llvm::toHex(Bytes(Held.rbegin(), Held.rend()));
      continue;
    }
    Compare(Out.V, Emulator.getRegister(Registers.cellOffset(Out.Cell)),
            What.c_str(), End);
  }
  // A retained flag can be dead at the next block. Compare it when it
  // has a single definition here. With multiple writes the last one may
  // have been elided and the retained value need not be the final flag.
  if (!Compared && !B.StatementCount && Image.Arch == Arch::X64)
    for (const auto &Out : Body.outs(B)) {
      if (!Registers.TruthValued[Out.Cell] ||
          Registers.cellBytes(Out.Cell) != 1)
        continue;
      const auto Offset = Registers.cellOffset(Out.Cell);
      unsigned Writes = 0;
      for (uint32_t I = G.First; I < G.First + G.Count; ++I)
        for (const auto &Op : Function.Ops[Function.Instructions[I]])
          if (Op.Output.isReg() && Offset - Op.Output.Offset < Op.Output.Size)
            ++Writes;
      if (Writes == 1)
        Compare(Out.V, Emulator.getRegister(Offset), "a retained flag", End);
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
  RegisterModel Own = Registers;
  // The route's walk takes one lift for every instruction of the same bytes,
  // and keeps a run of operations on the elements of a vector as one. The
  // emulator steps what the lifter wrote for each, from a walk of its own.
  FunctionExplorer Explorer(Image, Entries, Owners, NoReturn),
      Unfolded(Image, Entries, Owners, NoReturn);
  for (FunctionExplorer *Walk : {&Explorer, &Unfolded}) {
    Walk->setReturnPops(Registers.ReturnPops, Registers.TakesNextAddress,
                        Registers.ReturnsCallAddress, Registers.CallAddressAdds,
                        Registers.CallAddressLink);
    Walk->setResolver(Registers.ResolveTarget, Registers.ModuleRegisterAt,
                      Registers.StackRegisterAt, Registers.ModuleSaveOffset,
                      Registers.ModuleSave != UINT32_MAX
                          ? Registers.cellBytes(Registers.ModuleSave)
                          : 0);
    Walk->setWalk(Registers.ModeByAddress, Registers.GuardsInstructions,
                  Registers.InstructionFollowers, Registers.GuardFlags,
                  Registers.GuardFlagsEnd, Registers.IllegalInstruction);
  }
  Unfolded.liftEach();
  if (Registers.NamesElements)
    Explorer.keepElementRuns();
  if (Registers.Vectors.Count)
    Explorer.setVectorBytes(Registers.Vectors.Stride);
  ExploredFunction Function, AsLifted;
  const ExploredFunction &Stepped =
      Registers.NamesElements ? AsLifted : Function;
  FunctionGraph Graph;
  ValueGraph Values;
  BlockEvaluator Evaluator(Own, Values);
  if (Own.Vectors.Count)
    Evaluator.holdVectorsIn(Own);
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
  BinaryImage Memory;
  const bool HasArena = !ImageOnly && Trials && addTrialMemory(Image, Memory);
  Counts Total;
  uint64_t Evaluated = 0, Refused = 0;
  unsigned Reported = 0;
  for (va_t Entry : Entries) {
    if (!Only.empty() && Entry != Wanted)
      continue;
    Explorer.explore(Entry, Function);
    // Always try the strict walk first. On a failed x64 walk the listing
    // can identify a proven overlap or isolate a diagnostic at the exact
    // instruction boundary. A gap itself can never pass a trial.
    const bool Retry = !Function.Refusal.empty() && Image.Arch == Arch::X64;
    if (Retry) {
      if (ShowOps && !Only.empty())
        llvm::outs() << "strict walk refused: " << Function.Refusal << '\n';
      Explorer.setListing(true);
      Explorer.explore(Entry, Function);
      Explorer.setListing(false);
    }
    if (Registers.NamesElements) {
      Unfolded.setListing(Retry);
      Unfolded.explore(Entry, AsLifted);
      const auto Same = [](const ExploredInstruction &A,
                           const ExploredInstruction &B) {
        return A.Address == B.Address && A.Size == B.Size && A.Gap == B.Gap &&
               A.Leaves == B.Leaves && A.Target == B.Target;
      };
      if (!std::equal(Function.Instructions.begin(),
                      Function.Instructions.end(),
                      AsLifted.Instructions.begin(),
                      AsLifted.Instructions.end(), Same)) {
        ++Total.Mismatches;
        if (Reported++ < MaxReports)
          llvm::outs() << "MISMATCH function 0x" << llvm::utohexstr(Entry)
                       << ": the walk that keeps runs reads other "
                          "instructions\n";
        continue;
      }
    }
    std::string Why = Function.Refusal;
    // What a call comes back to could not be read: the route reads on
    // only where the function's values show the call to stay away, which
    // this check does not follow.
    if (Why.empty() && Function.Unread != InvalidVA)
      Why = Function.UnreadWhy;
    if (ShowOps && !Only.empty()) {
      const auto Operand = [](const WalkVar &Var) {
        return (Var.isConst() ? "cst:0x"
                : Var.isReg() ? "reg:0x"
                              : "tmp:0x") +
               llvm::utohexstr(Var.Offset) + ":" + std::to_string(Var.Size);
      };
      for (const ExploredInstruction &Insn : Stepped.Instructions)
        for (const WalkOp &Op : Stepped.Ops[Insn]) {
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
      Graph.build(Function, {}, /*SplitGaps=*/Retry);
      if (Retry && llvm::none_of(Graph.Order, [&](uint32_t Id) {
            return !Function.Instructions[Graph.Blocks[Id].First].Gap;
          }))
        Why = "no complete block after the failed walk";
      else
        Evaluator.evaluate(Function, Graph, nullptr, Body, Why);
    }
    if (!Why.empty()) {
      ++Refused;
      continue;
    }
    ++Evaluated;
    if (Retry) {
      if (Function.Gaps.empty() && !Function.AssemblyExit)
        ++Total.Recovered;
      else
        ++Total.Partial;
    }
    FunctionFlow Flow(Own, Values);
    Flow.analyze(Graph, Body, nullptr);
    Total.HeldVectors += Own.heldVectors() != 0;
    BlockCheck Check(Image, Registers, Own, Values, Stepped, Graph, Body, Flow,
                     Evaluator);
    std::optional<BlockCheck> Extra;
    for (uint32_t Id : Graph.Order) {
      ++Total.Blocks;
      const auto &G = Graph.Blocks[Id];
      const auto &First = Function.Instructions[G.First];
      if (First.Gap) {
        const char *Reason = !First.Size
                                 ? "a path without a complete instruction"
                             : First.Leaves == Transfer::Stop
                                 ? "an unlifted terminal instruction"
                                 : "an unlifted instruction";
        ++Total.SkipReasons[Reason];
        ++Total.Skipped;
        continue;
      }
      const auto &B = Body.Blocks[Id];
      if (Trials && Image.Arch == Arch::X64 && !B.StatementCount &&
          !B.OutCount) {
        const auto Edge = checkEdge(Stepped, Graph, G);
        if (Edge != EdgeCheck::Other) {
          ++Total.Checked;
          if (Edge == EdgeCheck::Mismatch) {
            ++Total.Mismatches;
            if (Reported++ < MaxReports)
              llvm::outs() << "MISMATCH function 0x" << llvm::utohexstr(Entry)
                           << " block 0x" << llvm::utohexstr(First.Address)
                           << ": an inconsistent successor\n";
          } else if (Edge == EdgeCheck::Direct)
            ++Total.Direct;
          else
            ++Total.Fallthrough;
          continue;
        }
      }
      bool AnyChecked = false, Observed = false;
      std::string Reason;
      using State = BlockCheck::State;
      const auto Attempt = [&](BlockCheck &Runner, uint64_t Seed, State Kind,
                               bool StackSlot = false) {
        bool Skip = false;
        uint64_t Compared = 0;
        const std::string Result =
            Runner.run(Id, Seed, Skip, Compared, Kind, StackSlot);
        if (Skip) {
          // A later state can fault before reaching an unsupported effect
          // seen earlier. Keep the specific reason for the block.
          if (!llvm::StringRef(Reason).starts_with("unsupported intrinsic") &&
              Reason != "no observable values in the supplemental state")
            Reason = Result;
          return true;
        }
        if (Kind != State::Original && !Compared && Result.empty()) {
          Reason = "no observable values in the supplemental state";
          return true;
        }
        Total.Values += Compared;
        AnyChecked = true;
        Observed |= Compared != 0;
        if (!Result.empty()) {
          ++Total.Mismatches;
          if (Reported++ < MaxReports)
            llvm::outs()
                << "MISMATCH function 0x" << llvm::utohexstr(Entry)
                << " block 0x"
                << llvm::utohexstr(
                       Function.Instructions[Graph.Blocks[Id].First].Address)
                << ": " << Result << '\n';
          return false;
        }
        return true;
      };
      const uint64_t Key = Entry ^ (uint64_t(Id) << 24);
      for (unsigned Trial = 0; Trial < Trials; ++Trial)
        if (!Attempt(Check, (mix(Key ^ Trial) & ~uint64_t(1)) | (Trial & 1),
                     State::Original))
          break;
      if (!AnyChecked && HasArena) {
        if (!Extra)
          Extra.emplace(Memory, Registers, Own, Values, Stepped, Graph, Body,
                        Flow, Evaluator, &Image);
        // Try both residues modulo 16 encountered at an x64 call boundary.
        uint64_t Trial = Trials;
        for (State Kind :
             {State::Aligned, State::Compact, State::Initialized, State::Mixed,
              State::Indexed, State::ZeroIndex, State::Nearby, State::Wide,
              State::PackedPointers, State::SparseIndex, State::ByteIndex,
              State::RepeatedByte, State::WideIndex}) {
          // A scaled index need not be another pointer. Vary its position
          // while keeping both sides of the comparison in the same state.
          if ((Kind == State::PackedPointers || Kind == State::RepeatedByte) &&
              Memory.Segments.back().VA != kCheckCompactBase)
            continue;
          unsigned Attempts = kCheckStackResidues;
          if (Kind == State::Indexed || Kind == State::ZeroIndex)
            Attempts = kCheckIndexTrials;
          if (Kind == State::SparseIndex || Kind == State::ByteIndex ||
              Kind == State::WideIndex)
            Attempts = kCheckSparseTrials;
          for (unsigned I = 0; I < Attempts; ++I) {
            Attempt(*Extra, mix(Key ^ ++Trial) & ~uint64_t(1), Kind, I & 1);
            if (AnyChecked)
              break;
          }
          if (Kind == State::Mixed &&
              llvm::StringRef(Reason).starts_with("unsupported intrinsic") &&
              !AnyChecked)
            break;
          if (AnyChecked) {
            ++Total.Supplemental;
            if (Extra->initializedGlobal())
              ++Total.Initialized;
            break;
          }
        }
      }
      if (AnyChecked) {
        ++Total.Checked;
        if (!Observed)
          ++Total.Unobserved;
      } else {
        ++Total.SkipReasons[Reason];
        ++Total.Skipped;
      }
    }
  }
  llvm::outs() << "functions evaluated " << Evaluated << ", refused " << Refused
               << "; blocks " << Total.Blocks << ", checked " << Total.Checked
               << ", skipped " << Total.Skipped << "; values compared "
               << Total.Values << "; mismatching blocks " << Total.Mismatches
               << '\n';
  if (Total.HeldVectors)
    llvm::outs() << "  functions with whole vector registers "
                 << Total.HeldVectors << '\n';
  if (Total.Recovered)
    llvm::outs() << "  recovered complete walks " << Total.Recovered << '\n';
  if (Total.Partial)
    llvm::outs() << "  partial walks with isolated gaps " << Total.Partial
                 << '\n';
  if (Total.Direct)
    llvm::outs() << "  verified direct jumps without data " << Total.Direct
                 << '\n';
  if (Total.Fallthrough)
    llvm::outs() << "  verified nop fallthroughs without data "
                 << Total.Fallthrough << '\n';
  if (Total.Unobserved)
    llvm::outs() << "  completed original trials without a comparison "
                 << Total.Unobserved << '\n';
  if (Total.Supplemental)
    llvm::outs() << "  checked with supplemental memory " << Total.Supplemental
                 << '\n';
  if (Total.Initialized)
    llvm::outs() << "  of which tested with mutable globals "
                 << Total.Initialized << '\n';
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

//===- FastVectors.cpp - Vector registers in one cell ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "FastVectors.h"

#include "FastElements.h"

#include "neverd/fast/Limits.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <array>
#include <numeric>
#include <utility>
#include <vector>

using namespace neverd;
using namespace neverd::fast;

namespace {

/// The least a cell of more than VectorFile::PartBytes holds.
constexpr unsigned kLeastHeld = 2 * VectorFile::PartBytes;

/// Whether \p Opcode reads a number shorter than that as one number. A lift
/// that gives a floating instruction as an intrinsic names its operands.
bool readsNumber(NdOp Opcode) {
  return Opcode == NdOp::INTRINSIC || readsFloat(Opcode);
}

/// Whether \p Op gives the same whatever its operand is: the exclusive or of
/// a register with itself, say, which code clears one with.
bool ignoresOperand(const WalkOp &Op) {
  if (Op.NumInputs != 2 || !(Op.Inputs[0] == Op.Inputs[1]))
    return false;
  if (Op.Elements)
    return elementOperation(Op.Elements).Does == ElementOperation::Equal ||
           elementOperation(Op.Elements).Does == ElementOperation::Compared ||
           elementOperation(Op.Elements).Opcode == NdOp::INT_SUB;
  return Op.Opcode == NdOp::INT_XOR || Op.Opcode == NdOp::INT_SUB;
}

/// Of which registers one instruction reads the low bytes as a number, where
/// it takes them out of the whole register first: one that computes with a
/// single number gives the bytes above it as they were. One that takes out
/// others too computes with every element.
class LowNumbers {
public:
  void see(const WalkOp &Op, const VectorFile &File) {
    if (Several || !Op.NumInputs)
      return;
    if (Op.Opcode == NdOp::SUBBYTES && !Op.Elements && Op.Output.isTemp() &&
        Op.Inputs[0].isReg() && Op.Inputs[0].Size >= kLeastHeld) {
      const uint64_t R = File.indexOf(Op.Inputs[0].Offset);
      if (R < File.Count && Op.Output.Size < kLeastHeld)
        Taken.push_back(
            {Op.Output.Offset, Op.Inputs[1].Offset ? 0 : uint32_t(1) << R});
      return;
    }
    if (Taken.empty() || !readsNumber(Op.Opcode))
      return;
    for (uint8_t K = 0; K < Op.NumInputs; ++K)
      if (Op.Inputs[K].isTemp())
        for (const auto &[Temp, Register] : Taken)
          if (Temp == Op.Inputs[K].Offset) {
            Read |= Register;
            Several |= !Register;
          }
  }

  /// A bit for each.
  uint32_t registers() const { return Several ? 0 : Read; }

private:
  /// The temporaries, each with the register it has the low bytes of, or
  /// none for one of other bytes.
  llvm::SmallVector<std::pair<uint64_t, uint32_t>, 8> Taken;
  uint32_t Read = 0;
  bool Several = false;
};

/// By register, a bit each: what a block reads of what it is entered with,
/// what it writes, and what it returns with as it was entered.
struct BlockUse {
  uint32_t Reads = 0;
  uint32_t Writes = 0;
  uint32_t Returns = 0;
};

/// What the blocks of a function do with the vector registers.
class VectorUses {
public:
  VectorUses(const VectorFile &File, const ExploredFunction &Function,
             const FunctionGraph &Graph)
      : File(File), Graph(Graph), Function(Function),
        Blocks(Graph.Blocks.size()) {
    for (uint32_t Id : Graph.Order)
      read(Graph.Blocks[Id], Blocks[Id]);
  }

  /// The registers the function reads as it was entered with them. What it
  /// may return in one is a number: where it computes none, a register that
  /// nothing has written is none that it hands back.
  uint32_t readAtEntry() const {
    std::vector<uint32_t> In(Blocks.size(), 0);
    for (bool Again = true; Again;) {
      Again = false;
      for (uint32_t Id : llvm::reverse(Graph.Order)) {
        uint32_t Later = 0;
        Graph.forEachSuccessor(Graph.Blocks[Id],
                               [&](uint32_t To) { Later |= In[To]; });
        const BlockUse &Use = Blocks[Id];
        const uint32_t Now =
            Use.Reads | (Floats ? Use.Returns : 0) | (Later & ~Use.Writes);
        Again |= Now != In[Id] && !Graph.Topological;
        In[Id] = Now;
      }
    }
    return Graph.Entry == NoBlock ? ~uint32_t(0) : In[Graph.Entry];
  }

  /// Written whole somewhere; left with a part written; read for a number.
  uint32_t Whole = 0, Parts = 0, Numbers = 0;
  /// By register, the bytes from its start that something reads.
  std::array<uint8_t, fast::limits::kMaxVectorRegisters> Reach{};
  /// By register, those that are given the low bytes it has where a block
  /// starts or a call returns, and zero above them.
  std::array<uint32_t, fast::limits::kMaxVectorRegisters> Copies{};
  /// Control goes to another function, or where only the values say.
  bool Leaves = false, Unknown = false;
  /// Some operation makes a floating number.
  bool Floats = false;

private:
  void read(const Block &B, BlockUse &Use);
  void reaches(uint64_t R, unsigned End) {
    Reach[R] = static_cast<uint8_t>(std::max<unsigned>(Reach[R], End));
  }

  const VectorFile &File;
  const FunctionGraph &Graph;
  const ExploredFunction &Function;
  std::vector<BlockUse> Blocks;
};

void VectorUses::read(const Block &B, BlockUse &Use) {
  const auto Instructions =
      llvm::ArrayRef(Function.Instructions).slice(B.First, B.Count);
  // By register, the one whose low bytes at the start of the block, or as the
  // last call left them, it holds.
  constexpr uint8_t None = UINT8_MAX;
  std::array<uint8_t, fast::limits::kMaxVectorRegisters> Holds;
  std::iota(Holds.begin(), Holds.end(), uint8_t(0));
  const auto Copied = [&](const WalkOp &Op, uint64_t To) {
    if ((Op.Opcode != NdOp::COPY && Op.Opcode != NdOp::INT_ZEXT) ||
        Op.Elements || !Op.Inputs[0].isReg() || Op.Inputs[0].Size != kLeastHeld)
      return None;
    const uint64_t R = File.indexOf(Op.Inputs[0].Offset);
    return R < File.Count && Op.Inputs[0].Offset == File.offsetOf(R) &&
                   Op.Output.Offset == File.offsetOf(To)
               ? Holds[R]
               : None;
  };
  for (const ExploredInstruction &Insn : Instructions) {
    Leaves |= Insn.Calls;
    // The registers the instruction has written a part of, and how much.
    uint32_t Partly = 0;
    std::array<uint8_t, fast::limits::kMaxVectorRegisters> Low;
    LowNumbers Lowest;
    for (const WalkOp &Op : Function.Ops[Insn]) {
      Floats |= producesFloat(Op.Opcode);
      Lowest.see(Op, File);
      const uint64_t To = Op.Output.isReg() && Op.Output.Size
                              ? File.indexOf(Op.Output.Offset)
                              : File.Count;
      const bool Writes = To < File.Count;
      const bool Before = Writes && ((Partly >> To) & 1);
      // What clears a register above its low bytes leaves those as they are
      // and reads none of them: VZEROUPPER, and an instruction that has just
      // written them.
      const unsigned Kept =
          Writes && Op.Output.Size == File.Stride ? Op.keptBytes() : 0;
      const bool Clears = Kept && !Before;
      const bool Reads =
          !Clears && !(Kept && Kept <= Low[To]) && !ignoresOperand(Op);
      for (uint8_t K = 0; K < Op.NumInputs && Reads; ++K) {
        const WalkVar &In = Op.Inputs[K];
        const uint64_t R = In.isReg() ? File.indexOf(In.Offset) : File.Count;
        if (R >= File.Count)
          continue;
        const uint32_t Bit = uint32_t(1) << R;
        const unsigned End = static_cast<unsigned>(
            (In.Offset - File.Begin) % File.Stride + In.Size);
        reaches(R, std::min(End, File.Stride));
        if (In.Size < kLeastHeld && readsNumber(Op.Opcode))
          Numbers |= Bit;
        if (!(Use.Writes & Bit) && !((Partly & Bit) && End <= Low[R]))
          Use.Reads |= Bit;
      }
      if (!Writes)
        continue;
      const uint32_t Bit = uint32_t(1) << To;
      if ((Holds[To] = Copied(Op, To)) != None)
        Copies[Holds[To]] |= Bit;
      if (Op.Output.Offset != File.offsetOf(To)) {
        Parts |= Bit;
      } else if (Op.Output.Size >= File.Stride) {
        Whole |= Bit;
        Partly &= ~Bit;
        Use.Writes |= Clears ? 0 : Bit;
      } else {
        Low[To] = static_cast<uint8_t>(Op.Output.Size);
        Partly |= Bit;
      }
    }
    Parts |= Partly;
    Numbers |= Lowest.registers();
    if (Insn.Calls)
      std::iota(Holds.begin(), Holds.end(), uint8_t(0));
  }
  const ExploredInstruction &Last = Instructions.back();
  switch (Last.Leaves) {
  case Transfer::Return:
    for (uint32_t Left = File.Returned; Left; Left &= Left - 1)
      reaches(llvm::countr_zero(Left), VectorFile::PartBytes);
    Use.Returns = File.Returned & ~Use.Writes;
    return;
  case Transfer::Stop:
    return;
  case Transfer::IndirectJump:
    Unknown |= B.CaseCount == 0;
    break;
  default:
    break;
  }
  Leaves |= Unknown || Last.LeavesFunction ||
            (B.Taken == NoBlock && B.Next == NoBlock && B.CaseCount == 0);
}

} // namespace

VectorView neverd::fast::vectorsHeldBy(const RegisterModel &Registers,
                                       const ExploredFunction &Function,
                                       const FunctionGraph &Graph) {
  const VectorFile &File = Registers.Vectors;
  // An instruction that was skipped may have written a part of any.
  if (!File.Count || !Function.WritesVectors || !Function.Gaps.empty())
    return 0;
  const VectorUses Uses(File, Function, Graph);
  uint32_t Held = Uses.Whole & ~Uses.Parts & ~Uses.Numbers;
  if (Uses.Leaves)
    Held &= ~File.Passed;
  else if (Held & File.Passed)
    Held &= ~(File.Passed & Uses.readAtEntry());
  // One of those is given no more than its first cell: neither is another that
  // takes over all of its low bytes.
  for (uint32_t Given = Held ? File.Passed & ~Held : 0; Given;) {
    const uint32_t Next = Held & Uses.Copies[llvm::countr_zero(Given)];
    Held &= ~Next;
    Given = (Given & (Given - 1)) | Next;
  }
  VectorView View = 0;
  for (; Held; Held &= Held - 1) {
    const unsigned R = llvm::countr_zero(Held);
    // Code the walk has not reached may read all of it.
    const unsigned Reach = Uses.Unknown ? File.Stride : Uses.Reach[R];
    if (Reach && Reach < kLeastHeld)
      continue;
    unsigned Steps = 1;
    while ((VectorFile::PartBytes << Steps) < Reach)
      ++Steps;
    if (Steps > 1 && ((File.Preserved >> R) & 1))
      continue;
    View |= VectorView(Steps) << (2 * R);
  }
  return View;
}

//===- CallArgumentSetup.cpp - What code sets for a call it makes ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/low/CallArgumentSetup.h"

#include "neverd/ir/low/LowMaskedMerges.h"

#include <algorithm>
#include <limits>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace neverd {

namespace {

constexpr size_t kRegisters = CallArgumentSetup::kRegisters;
/// The bytes of a vector register a scalar floating argument fills at most.
constexpr uint16_t kScalarBytes = sizeof(double);

/// The questions still open on a way back from a call, a bit for each
/// register in each.
struct Open {
  /// Whether the integer register holds a value of the function's own.
  uint8_t Held = 0;
  /// Whether the integer register was set for the call.
  uint8_t Set = 0;
  /// Whether the vector register was; Read holds those something behind the
  /// point reads.
  uint8_t Vector = 0;
  uint8_t Read = 0;
  /// Whether the first vector register was set or holds a call's result.
  bool Result = false;

  bool any() const { return Held || Set || Vector || Read || Result; }
};

/// The register of \p Bank, each \p Stride bytes long, that \p V lies in.
std::optional<unsigned> registerOf(llvm::ArrayRef<uint64_t> Bank,
                                   uint64_t Stride, const NdVar &V) {
  if (!V.isReg())
    return std::nullopt;
  for (size_t K = 0; K < Bank.size() && K < kRegisters; ++K)
    if (V.Offset >= Bank[K] && V.Offset - Bank[K] < Stride)
      return static_cast<unsigned>(K);
  return std::nullopt;
}

/// How many low bytes of integer register \p Register the op \p Write, which
/// defines all of it, computes.
uint16_t valueBytes(const LowOp &Write, uint64_t Register) {
  const bool Widens = Write.Opcode == NdOp::INT_ZEXT && Write.NumInputs == 1 &&
                      Write.Inputs[0].isReg() &&
                      Write.Inputs[0].Offset == Register;
  return Widens ? Write.Inputs[0].Size : Write.Output.Size;
}

/// How many bytes of a vector register the op at \p Index of \p Ops gives a
/// scalar: the low part it joins with the old upper one, or what it widens
/// with zeros, itself or ahead of a copy in the same block.  All it writes
/// where it moves a whole vector.
uint16_t scalarBytes(llvm::ArrayRef<LowOp> Ops, size_t Index) {
  const uint16_t Whole = Ops[Index].Output.Size;
  NdVar Value = Ops[Index].Output;
  for (size_t I = Index + 1; I-- > 0;) {
    const LowOp &Op = Ops[I];
    if (Op.Output != Value)
      continue;
    if (Op.Opcode == NdOp::INT_ZEXT && Op.NumInputs == 1)
      return std::min(Whole, Op.Inputs[0].Size);
    if (Op.Opcode == NdOp::CONCAT && Op.NumInputs == 2)
      return std::min(Whole, Op.Inputs[1].Size);
    if (Op.Opcode != NdOp::COPY)
      break;
    Value = Op.Inputs[0];
  }
  return Whole;
}

/// How many low bytes of vector register input \p In the op \p Read uses.
uint16_t bytesRead(const LowOp &Read, unsigned In) {
  const bool TakesLowPart = Read.Opcode == NdOp::SUBBYTES && In == 0 &&
                            Read.NumInputs == 2 && Read.Inputs[1].isConst() &&
                            Read.Inputs[1].Offset == 0;
  return TakesLowPart ? Read.Output.Size : Read.Inputs[In].Size;
}

} // namespace

CallArgumentSetups::CallArgumentSetups(
    llvm::ArrayRef<LowBlock> Blocks, const TargetRegInfo &Registers,
    BinaryFormat Format, std::function<bool(const LowOp &)> ReturnsNoFloat)
    : Blocks(Blocks), Registers(Registers),
      Integers(Registers.integerParamRegs(Format)),
      Vectors(Registers.floatingParamRegs(Format)),
      ReturnsNoFloat(std::move(ReturnsNoFloat)) {}

uint8_t CallArgumentSetups::mergedBytes(const LowBlock &Block, size_t Index) {
  const LowOp &Op = Block.Ops[Index];
  if (Op.Opcode != NdOp::COPY || !Op.Inputs[0].isTemp())
    return 0;
  const auto [At, New] = Merges.try_emplace(&Block);
  if (New) {
    std::set<size_t> Reads;
    findMaskedMerges(Block, At->second, Reads);
  }
  const auto Merge = At->second.find(Index);
  return Merge == At->second.end() ? 0 : Merge->second;
}

CallArgumentSetup CallArgumentSetups::at(const LowBlock &Block, size_t Call) {
  const auto Every = [](llvm::ArrayRef<uint64_t> Bank) {
    return static_cast<uint8_t>((1u << std::min(Bank.size(), kRegisters)) - 1);
  };
  const uint64_t IntegerBytes = Registers.FullRegWidth;
  const uint64_t VectorBytes = Registers.VecRegStride;
  // A floating result is returned where the first floating argument goes.
  const bool ResultFirst =
      !Vectors.empty() && Vectors.front() == Registers.FPReturnReg;
  constexpr uint8_t First = 1;
  // What some way denies, the most any holds of each integer register, and
  // the least any sets of each vector register; the most any reads of the
  // first one, and those some way reads.
  Open Denied;
  std::array<uint16_t, kRegisters> Held{}, Bytes;
  Bytes.fill(std::numeric_limits<uint16_t>::max());
  uint16_t FirstRead = 0;
  uint8_t ReadSince = 0;

  // Follows one block back from op End; what is still open at its start.
  const auto Follow = [&](const LowBlock &B, size_t End, Open Now) {
    for (size_t I = End; I-- > 0 && Now.any();) {
      const LowOp &Op = B.Ops[I];
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
        Denied.Held |= Now.Held;
        Denied.Set |= Now.Set;
        if (ResultFirst && (Now.Read & First)) {
          Bytes[0] = std::min(Bytes[0], FirstRead);
          Now.Read &= ~First;
        }
        Denied.Vector |= Now.Vector | Now.Read;
        Denied.Result |= Now.Result && ReturnsNoFloat && ReturnsNoFloat(Op);
        return Open{};
      }
      if (const auto K = registerOf(Integers, IntegerBytes, Op.Output)) {
        const auto Bit = static_cast<uint8_t>(1u << *K);
        Now.Set &= ~Bit;
        if (Now.Held & Bit) {
          // A narrower write keeps the rest of what the register held, and so
          // does one merged into it (`setae dl`).
          const uint16_t Merged = mergedBytes(B, I);
          const bool Whole =
              !Merged &&
              (Op.Output.Size >= IntegerBytes ||
               Registers.writeZeroExtends(Op.Output.Offset, Op.Output.Size));
          const auto Written = static_cast<uint16_t>(
              Merged ? Merged
                     : Op.Output.Offset - Integers[*K] + Op.Output.Size);
          Held[*K] = std::max(Held[*K],
                              Whole ? valueBytes(Op, Integers[*K]) : Written);
          if (Whole)
            Now.Held &= ~Bit;
        }
      }
      if (const auto K = registerOf(Vectors, VectorBytes, Op.Output);
          K && Op.Output.Offset == Vectors[*K]) {
        const auto Bit = static_cast<uint8_t>(1u << *K);
        const uint16_t Scalar = scalarBytes(B.Ops, I);
        if ((Now.Read & Bit) && Scalar > kScalarBytes)
          Denied.Vector |= Bit;
        else if ((Now.Read | Now.Vector) & Bit)
          Bytes[*K] = std::min(Bytes[*K], Scalar);
        Now.Vector &= ~Bit;
        Now.Read &= ~Bit;
        if (*K == 0)
          Now.Result = false;
      }
      for (unsigned In = 0; In < Op.NumInputs; ++In) {
        if (const auto K = registerOf(Integers, IntegerBytes, Op.Inputs[In]))
          if (const auto Bit = static_cast<uint8_t>(1u << *K); Now.Set & Bit) {
            Denied.Set |= Bit;
            Now.Set &= ~Bit;
          }
        if (const auto K = registerOf(Vectors, VectorBytes, Op.Inputs[In]))
          if (const auto Bit = static_cast<uint8_t>(1u << *K);
              Now.Vector & Bit) {
            Now.Vector &= ~Bit;
            Now.Read |= Bit;
            ReadSince |= Bit;
            if (*K == 0)
              FirstRead = std::max(FirstRead, bytesRead(Op, In));
          }
      }
    }
    return Now;
  };

  std::map<const LowBlock *, Open> Seen;
  std::vector<std::pair<const LowBlock *, Open>> Work;
  // Takes what is open at the start of B to the ends of the blocks before it.
  const auto Leave = [&](const LowBlock &B, const Open &Now) {
    if (!Now.any())
      return;
    const bool Entry = &B == &Blocks.front();
    // The function was entered with what its registers hold there, and none
    // of it was set.  Nothing is known where a handler starts.
    if (Entry || B.Preds.empty() || !B.ExceptionalPreds.empty()) {
      Denied.Set |= Now.Set;
      Denied.Vector |= Now.Vector | Now.Read;
      Denied.Result |= Now.Result;
      if (!Entry || !B.ExceptionalPreds.empty())
        Denied.Held |= Now.Held;
      for (size_t K = 0; K < kRegisters; ++K)
        if ((Now.Held >> K) & 1)
          Held[K] = std::max<uint16_t>(Held[K], IntegerBytes);
    }
    if (IndexOf.empty())
      for (size_t I = 0; I < Blocks.size(); ++I)
        IndexOf.emplace(Blocks[I].Id, I);
    for (const int Id : B.Preds)
      if (const auto At = IndexOf.find(Id); At != IndexOf.end())
        Work.emplace_back(&Blocks[At->second], Now);
  };
  Leave(Block, Follow(Block, std::min(Call, Block.Ops.size()),
                      Open{Every(Integers), Every(Integers), Every(Vectors), 0,
                           ResultFirst}));
  while (!Work.empty()) {
    auto [B, Now] = Work.back();
    Work.pop_back();
    // A way back to a block followed before for the same question, or for one
    // another way has answered with no, tells nothing more.
    Open &Known = Seen[B];
    Now.Held &= ~(Known.Held | Denied.Held);
    Now.Set &= ~(Known.Set | Denied.Set);
    Now.Vector &= ~(Known.Vector | Denied.Vector);
    Now.Read &= ~(Known.Read | Denied.Vector);
    Now.Result &= !Known.Result && !Denied.Result;
    Known.Held |= Now.Held;
    Known.Set |= Now.Set;
    Known.Vector |= Now.Vector;
    Known.Read |= Now.Read;
    Known.Result |= Now.Result;
    Leave(*B, Follow(*B, B->Ops.size(), Now));
  }

  CallArgumentSetup Setup;
  Setup.Held = Every(Integers) & ~Denied.Held;
  Setup.SetForCall = Every(Integers) & ~Denied.Set;
  for (size_t K = 0; K < kRegisters; ++K)
    if ((Setup.Held >> K) & 1)
      Setup.HeldBytes[K] = static_cast<uint8_t>(Held[K]);
  for (size_t K = 0; K < std::min(Vectors.size(), kRegisters); ++K)
    if (!((Denied.Vector >> K) & 1) &&
        Bytes[K] != std::numeric_limits<uint16_t>::max()) {
      Setup.Vectors[K] = static_cast<uint8_t>(
          std::min<uint16_t>(Bytes[K], std::numeric_limits<uint8_t>::max()));
      if (!((ReadSince >> K) & 1))
        Setup.VectorsForCall |= static_cast<uint8_t>(1u << K);
    }
  Setup.FirstVectorMayBeResult = ResultFirst && !Denied.Result;
  return Setup;
}

} // namespace neverd

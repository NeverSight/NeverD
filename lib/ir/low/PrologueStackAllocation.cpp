//===- PrologueStackAllocation.cpp - Exact prologue allocations -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Keeps decoded scalar allocation sizes visible across compiler stack probes.

#include "PrologueStackAllocation.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/LowScalarConstant.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/libc/StackProbeIndex.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"

#include <algorithm>
#include <map>
#include <optional>
#include <utility>

namespace neverd {

namespace {

/// The blocks a prologue that ends at \p End runs through.  A check of an
/// argument may leave the function before its frame is made; the code after
/// the check belongs to the prologue where nothing else enters it.
std::vector<LowBlock *> prologueBlocks(LowFunc &Function, va_t End) {
  std::vector<LowBlock *> Path{&Function.Blocks.front()};
  while (Path.back()->EndAddr < End) {
    const LowBlock &Last = *Path.back();
    const auto Next = std::find_if(
        Function.Blocks.begin(), Function.Blocks.end(),
        [&](const auto &B) { return B.StartAddr == Last.EndAddr; });
    if (Next == Function.Blocks.end() || Next->Preds.size() != 1 ||
        Next->Preds.front() != Last.Id || !Next->ExceptionalPreds.empty() ||
        Next->EndAddr <= Next->StartAddr)
      break;
    Path.push_back(&*Next);
  }
  return Path;
}

/// Whether the prologue goes on in the instruction after this one.
bool prologueRunsOn(const LowInstructionBoundary &Boundary) {
  const auto Is = [&](LowInstructionControlFlag Flag) {
    return hasLowInstructionControlFlag(Boundary.ControlFlags, Flag);
  };
  switch (Boundary.Control) {
  case LowInstructionControl::None:
  case LowInstructionControl::Call:
    return !Is(LowInstructionControlFlag::InstructionGuard);
  case LowInstructionControl::Branch:
    return Is(LowInstructionControlFlag::Conditional) &&
           !Is(LowInstructionControlFlag::Indirect) &&
           !Is(LowInstructionControlFlag::InstructionGuard);
  default:
    return false;
  }
}

} // namespace

std::vector<LowOp>
canonicalizePrologueStackAllocation(const BinaryImage &Image, LowFunc &Function,
                                    const libc::StackProbeIndex *StackProbes) {
  if (Image.Arch != Arch::X64 || Image.abiFormat() != BinaryFormat::COFF ||
      !Function.ExceptionMetadata || Function.Blocks.empty() ||
      Function.Blocks.front().StartAddr != Function.Entry)
    return {};
  const uint64_t Size = Function.ExceptionMetadata->PrologueSize;
  if (!Size || Size > InvalidVA - Function.Entry)
    return {};
  const va_t End = Function.Entry + Size;
  const std::vector<LowBlock *> Path = prologueBlocks(Function, End);
  const TargetRegInfo &TRI = getTargetRegInfo(Image.Arch);
  const NdVar SP = NdVar::reg(TRI.StackPointer, TRI.PointerSize);
  const auto Allocates = [&](const LowOp &Op) {
    return Op.Opcode == NdOp::INT_SUB && Op.Output == SP && Op.NumInputs == 2 &&
           Op.Inputs[0] == SP && Op.Inputs[1].Size == SP.Size &&
           !Op.Inputs[1].isConst();
  };
  // Most prologues allocate a constant already.
  if (std::none_of(Path.begin(), Path.end(), [&](const LowBlock *Block) {
        const auto Found = std::find_if(
            Block->Ops.begin(), Block->Ops.end(),
            [&](const LowOp &Op) { return Op.Addr >= End || Allocates(Op); });
        return Found != Block->Ops.end() && Found->Addr < End;
      }))
    return {};
  for (const LowBlock *Block : Path)
    if (auto Error = validateLowInstructionBoundaries(
            *Block, LowInstructionBoundaryRequirement::Required)) {
      llvm::consumeError(std::move(Error));
      return {};
    }
  std::vector<LowOp> Changed;
  std::map<uint64_t, uint8_t> Registers;
  std::map<uint64_t, std::pair<uint16_t, uint64_t>> Temporaries;
  auto ValueOf = [&](const NdVar &V) -> std::optional<uint64_t> {
    if (!V.Size || V.Size > 8)
      return std::nullopt;
    if (V.isConst()) {
      if (isAddressProvenance(V.Provenance) ||
          (V.Provenance == ConstantAddressProvenance::Unknown &&
           Image.isPotentiallyRelocatableAddress(V.Offset)))
        return std::nullopt;
      return V.Offset & (UINT64_MAX >> ((8 - V.Size) * 8));
    }
    if (V.isTemp()) {
      const auto At = Temporaries.find(V.Offset);
      return At != Temporaries.end() && At->second.first == V.Size
                 ? std::optional<uint64_t>{At->second.second}
                 : std::nullopt;
    }
    if (!V.isReg() || V.Offset > UINT64_MAX - V.Size)
      return std::nullopt;
    uint64_t Bits = 0;
    for (uint16_t I = 0; I < V.Size; ++I) {
      const auto Byte = Registers.find(V.Offset + I);
      if (Byte == Registers.end())
        return std::nullopt;
      Bits |= uint64_t{Byte->second} << (I * 8);
    }
    return Bits;
  };
  // Reads one instruction, and says whether the prologue goes on after it.
  const auto Read = [&](LowBlock &Block,
                        const LowInstructionBoundary &Boundary) {
    if (Boundary.Address >= End || Boundary.Size > End - Boundary.Address ||
        (Boundary.Address != Function.Entry &&
         Function.ModuleAnalysisRoots.count(Boundary.Address)) ||
        !prologueRunsOn(Boundary))
      return false;
    Temporaries.clear();
    for (size_t I = Boundary.FirstOp; I < Boundary.FirstOp + Boundary.OpCount;
         ++I) {
      LowOp &Op = Block.Ops[I];
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
        // This authority also owns stack-probe handling in ABI recovery and
        // LowToMed. A guessed helper name and an ordinary call prove nothing.
        const bool Probe =
            Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Inputs[0].isConst() &&
            libc::stackProbeEffect(Image, Op.Inputs[0].Offset, StackProbes) ==
                libc::StackProbeEffect::Probe;
        if (!Probe)
          Registers.clear();
        else
          std::erase_if(Registers, [](const auto &Byte) {
            return Byte.first >= x86reg::GPRSpaceEnd;
          });
        Temporaries.clear();
        continue;
      }
      if (Op.Opcode == NdOp::INTRINSIC) {
        Registers.clear();
        Temporaries.clear();
      }
      if (Allocates(Op))
        if (const auto Bytes = ValueOf(Op.Inputs[1])) {
          Op.Inputs[1] = NdVar::scalar(*Bytes, SP.Size);
          Changed.push_back(Op);
        }
      const auto Value = lowScalarConstantResult(Op, ValueOf);
      const NdVar &Output = Op.Output;
      if (Output.isTemp()) {
        if (Value)
          Temporaries[Output.Offset] = {Output.Size, *Value};
        else
          Temporaries.erase(Output.Offset);
      } else if (Output.isReg() && Output.Offset <= UINT64_MAX - Output.Size) {
        const unsigned Written =
            TRI.writeZeroExtends(Output.Offset, Output.Size) ? 8 : Output.Size;
        for (unsigned Byte = 0; Byte < Written; ++Byte)
          if (Byte >= Output.Size)
            Registers[Output.Offset + Byte] = 0;
          else if (Value)
            Registers[Output.Offset + Byte] = uint8_t(*Value >> (8 * Byte));
          else
            Registers.erase(Output.Offset + Byte);
      }
    }
    return true;
  };
  for (LowBlock *Block : Path)
    for (const auto &Boundary : Block->InstructionBoundaries)
      if (!Read(*Block, Boundary))
        return Changed;
  return Changed;
}

} // namespace neverd

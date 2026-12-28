//===- FastOperation.h - Operations retained by a FAST walk ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A lifted operation with space for its actual operands. The lifters and
/// the emulator continue to exchange ordinary LowOps.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTOPERATION_H
#define NEVERD_LIB_FAST_FASTOPERATION_H

#include "neverd/Common.h"
#include "neverd/ir/NdOps.h"
#include "neverd/ir/low/LowIR.h"

#include "llvm/ADT/ArrayRef.h"

#include <cassert>
#include <cstdint>

namespace neverd::fast {

/// An operand of a kept operation: an NdVar without the section an address
/// belongs to, which only code that is linked again has to be told.
struct WalkVar {
  uint64_t Offset = 0;
  uint16_t Size = 0;
  VnodeSpace Space = VnodeSpace::CONST;
  ConstantAddressProvenance Provenance = ConstantAddressProvenance::Unknown;

  WalkVar() = default;
  WalkVar(const NdVar &Var)
      : Offset(Var.Offset), Size(Var.Size), Space(Var.Space),
        Provenance(Var.Provenance) {}
  static WalkVar reg(uint64_t Offset, uint16_t Size) {
    return NdVar::reg(Offset, Size);
  }

  bool isConst() const { return Space == VnodeSpace::CONST; }
  bool isReg() const { return Space == VnodeSpace::REG; }
  bool isTemp() const { return Space == VnodeSpace::TEMP; }
  bool isRam() const { return Space == VnodeSpace::RAM; }
  bool operator==(const WalkVar &Other) const = default;

  NdVar expand() const { return {Space, Offset, Size, Provenance}; }
};

/// Most operations are unary or binary. Wider operations keep their
/// remaining inputs in the walk's arena, including their address provenance.
/// The register stack pass can rename a register in either part. An
/// evaluation reads every one of a function, so it takes one cache line:
/// WalkOperations::expand() has its address from the instruction it belongs
/// to and its number from its place there.
struct WalkOp {
  NdOp Opcode;
  NdMemoryOrdering MemoryOrdering;
  NdMemoryAddressSpace MemoryAddressSpace;
  uint8_t NumInputs;
  /// An operand whose value belongs to the instruction occurrence.
  enum class Binding : uint8_t {
    None,
    NextPC,
    Displacement,
    Target,
    Immediate32
  };
  Binding Bind : 3 = Binding::None;
  /// The instruction it belongs to runs in the delay slot of the one the
  /// walk names, ExploredInstruction::SlotAt bytes after it.
  uint8_t InDelaySlot : 1 = false;
  uint8_t ConsumesX87Argument : 1;
  /// Where not zero, it does the same to every element of its operands: the
  /// number says what, and how wide they are (elementCode()).
  uint8_t Elements = 0;
  uint8_t X87ScratchSlots;
  uint8_t X87ImportArguments;
  WalkVar Output;
  struct Operands {
    static constexpr unsigned Inline = 2;
    WalkVar First[Inline];
    WalkVar *More;

    const WalkVar &operator[](unsigned I) const {
      return I < Inline ? First[I] : More[I - Inline];
    }
    WalkVar &operator[](unsigned I) {
      return I < Inline ? First[I] : More[I - Inline];
    }
  } Inputs;

  /// More points to the inputs after the first two, owned by the walk.
  WalkOp(const LowOp &Op, WalkVar *More)
      : Opcode(Op.Opcode), MemoryOrdering(Op.MemoryOrdering),
        MemoryAddressSpace(Op.MemoryAddressSpace), NumInputs(Op.NumInputs),
        ConsumesX87Argument(Op.ConsumesX87Argument),
        X87ScratchSlots(Op.X87ScratchSlots),
        X87ImportArguments(Op.X87ImportArguments), Output(Op.Output),
        Inputs{{Op.Inputs[0], Op.Inputs[1]}, More} {
    assert((NumInputs > Operands::Inline) == (More != nullptr));
  }

  /// The run of operations \p Code, on \p In, that ends where \p Last does.
  WalkOp(const LowOp &Last, uint8_t Code, NdOp Opcode,
         llvm::ArrayRef<WalkVar> In, WalkVar *More)
      : Opcode(Opcode), MemoryOrdering(NdMemoryOrdering::None),
        MemoryAddressSpace(NdMemoryAddressSpace::Default),
        NumInputs(static_cast<uint8_t>(In.size())), ConsumesX87Argument(false),
        Elements(Code), X87ScratchSlots(0), X87ImportArguments(0),
        Output(Last.Output), Inputs{{}, More} {
    for (size_t I = 0; I != In.size(); ++I)
      Inputs[static_cast<unsigned>(I)] = In[I];
  }

  /// How many of the first bytes of its output it leaves as they are: those
  /// of a register it fills with zeros above them, as VZEROUPPER does every
  /// vector register. It neither reads nor writes them. A narrower number
  /// widened so is one, as a compiler writes `movl %edi, %edi`.
  unsigned keptBytes() const {
    return Opcode == NdOp::INT_ZEXT && !Elements && Output.Size > 8 &&
                   Output.isReg() && Inputs[0].isReg() &&
                   Inputs[0].Offset == Output.Offset && Inputs[0].Size >= 8
               ? Inputs[0].Size
               : 0;
  }
  /// The bytes of its output it writes.
  WalkVar written() const {
    WalkVar Var = Output;
    const unsigned Kept = keptBytes();
    Var.Offset += Kept;
    Var.Size = static_cast<uint16_t>(Var.Size - Kept);
    return Var;
  }

  /// The operation as it was lifted, but for its address and number.
  LowOp expand() const {
    assert(!Elements && "a run of operations is no single one");
    LowOp Op;
    Op.Opcode = Opcode;
    Op.MemoryOrdering = MemoryOrdering;
    Op.MemoryAddressSpace = MemoryAddressSpace;
    Op.ConsumesX87Argument = ConsumesX87Argument;
    Op.X87ScratchSlots = X87ScratchSlots;
    Op.X87ImportArguments = X87ImportArguments;
    Op.Output = Output.expand();
    for (uint8_t I = 0; I < NumInputs; ++I)
      Op.addInput(Inputs[I].expand());
    return Op;
  }
};
static_assert(sizeof(void *) != 8 || sizeof(WalkOp) == 64,
              "a kept operation grew past a cache line");

/// Whether two operations the walk keeps for one instruction, which may have
/// another in its delay slot, are of the same one.
inline bool ofOneInstruction(const WalkOp &A, const WalkOp &B) {
  return A.InDelaySlot == B.InDelaySlot;
}

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_FASTOPERATION_H

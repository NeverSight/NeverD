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

#include <cassert>
#include <cstdint>

namespace neverd::fast {

/// Most operations are unary or binary. Wider operations keep their
/// remaining inputs in the walk's arena, including their address provenance.
/// The register stack pass can rename a register in either part.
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
  Binding Bind = Binding::None;
  va_t Addr;
  int Seq;
  bool ConsumesX87Argument;
  uint8_t X87ScratchSlots;
  uint8_t X87ImportArguments;
  NdVar Output;
  struct Operands {
    static constexpr unsigned Inline = 2;
    NdVar First[Inline];
    NdVar *More;

    const NdVar &operator[](unsigned I) const {
      return I < Inline ? First[I] : More[I - Inline];
    }
    NdVar &operator[](unsigned I) {
      return I < Inline ? First[I] : More[I - Inline];
    }
  } Inputs;

  /// More points to the inputs after the first two, owned by the walk.
  WalkOp(const LowOp &Op, NdVar *More)
      : Opcode(Op.Opcode), MemoryOrdering(Op.MemoryOrdering),
        MemoryAddressSpace(Op.MemoryAddressSpace), NumInputs(Op.NumInputs),
        Addr(Op.Addr), Seq(Op.Seq), ConsumesX87Argument(Op.ConsumesX87Argument),
        X87ScratchSlots(Op.X87ScratchSlots),
        X87ImportArguments(Op.X87ImportArguments), Output(Op.Output),
        Inputs{{Op.Inputs[0], Op.Inputs[1]}, More} {
    assert((NumInputs > Operands::Inline) == (More != nullptr));
  }

  /// Reconstruct the original operation for the emulator in neverd-fast-check.
  LowOp expand() const {
    LowOp Op;
    Op.Opcode = Opcode;
    Op.MemoryOrdering = MemoryOrdering;
    Op.MemoryAddressSpace = MemoryAddressSpace;
    Op.Addr = Addr;
    Op.Seq = Seq;
    Op.ConsumesX87Argument = ConsumesX87Argument;
    Op.X87ScratchSlots = X87ScratchSlots;
    Op.X87ImportArguments = X87ImportArguments;
    Op.Output = Output;
    for (uint8_t I = 0; I < NumInputs; ++I)
      Op.addInput(Inputs[I]);
    return Op;
  }
};

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_FASTOPERATION_H

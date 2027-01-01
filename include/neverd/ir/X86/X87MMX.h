//===- X87MMX.h - MMX transfers through the x87 context --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Transfer the physical MMX registers of one instruction to and from an
/// owned x87 context. Instructions name these slots independently of TOP.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_X86_X87MMX_H
#define NEVERD_IR_X86_X87MMX_H

#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/lift/X86/X86Regs.h"

#include "llvm/ADT/STLFunctionalExtras.h"

#include <bitset>
#include <optional>

namespace neverd {

struct X87MMXAccess {
  static constexpr unsigned Slots = x86reg::stRegIndex(x86reg::ST7) + 1;
  static constexpr unsigned Bytes = 8;

  static std::optional<unsigned> slot(const NdVar &V) {
    if (!V.isReg() || V.Offset < x86reg::ST0 || V.Offset > x86reg::ST7 ||
        (V.Offset - x86reg::ST0) % x86reg::FPURegStride || !V.Size ||
        V.Size > Bytes)
      return std::nullopt;
    return x86reg::stRegIndex(V.Offset);
  }

  void observe(const LowOp &Op) {
    if (auto S = slot(Op.Output))
      Writes.set(*S);
    for (unsigned I = 0; I < Op.NumInputs; ++I)
      if (auto S = slot(Op.Inputs[I]))
        Reads.set(*S);
  }

  bool empty() const { return Reads.none() && Writes.none(); }

  using Emitter = llvm::function_ref<LowOp &(Intrinsic, va_t)>;
  using Location = llvm::function_ref<NdVar(unsigned)>;

  /// Check pending x87 exceptions before any memory access. Snapshot
  /// inputs once, including the old value of a read-modify-write slot.
  void before(va_t Address, Emitter Emit, Location Value) const {
    if (empty())
      return;
    auto &Wait = Emit(Intrinsic::X87ContextStep, Address);
    Wait.addInput(NdVar::cst(0x9b, 4));
    Wait.addInput(NdVar::cst(0, 8));
    Wait.addInput(NdVar::cst(0, 8));
    Wait.addInput(NdVar::cst(Address, 8));
    for (unsigned I = 0; I != Slots; ++I)
      if (Reads[I]) {
        auto &Read = Emit(Intrinsic::X87ContextMMXRead, Address);
        Read.addInput(NdVar::cst(I, 4));
        Read.Output = Value(I);
      }
  }

  /// Enter MMX state even for a read-only instruction, but only after
  /// the instruction has completed its potentially faulting accesses.
  void after(va_t Address, Emitter Emit, Location Value) const {
    if (empty())
      return;
    Emit(Intrinsic::X87ContextMMXEnter, Address);
    for (unsigned I = 0; I != Slots; ++I)
      if (Writes[I]) {
        auto &Write = Emit(Intrinsic::X87ContextMMXWrite, Address);
        Write.addInput(NdVar::cst(I, 4));
        Write.addInput(Value(I));
      }
  }

private:
  std::bitset<Slots> Reads, Writes;
};

} // namespace neverd

#endif // NEVERD_IR_X86_X87MMX_H

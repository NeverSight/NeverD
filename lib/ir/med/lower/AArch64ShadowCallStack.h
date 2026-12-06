//===- AArch64ShadowCallStack.h - Source shadow stack recovery --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_MED_LOWER_AARCH64SHADOWCALLSTACK_H
#define NEVERD_LIB_IR_MED_LOWER_AARCH64SHADOWCALLSTACK_H

#include "neverd/ir/intrinsics/AArch64/AArch64ShadowCallStack.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"

namespace neverd::detail {

struct ShadowCallStackAccess {
  const LowOp *First;
  unsigned Count;
  Intrinsic Id;
};

using ShadowCallStackAccesses = llvm::SmallVector<ShadowCallStackAccess, 4>;

inline bool matchesShadowCallStackOp(const LowOp &Op, NdOp Opcode,
                                     const NdVar &Output,
                                     llvm::ArrayRef<NdVar> Inputs) {
  return Op.Opcode == Opcode && Op.Output == Output &&
         Op.MemoryOrdering == NdMemoryOrdering::None &&
         Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
         llvm::ArrayRef(Op.Inputs, Op.NumInputs) == Inputs;
}

inline Intrinsic shadowCallStackAccess(const BinaryImage &Image,
                                       const LowInstructionBoundary &Boundary,
                                       llvm::ArrayRef<LowOp> Ops) {
  if (Boundary.Size != 4 || (Ops.size() != 3 && Ops.size() != 5))
    return Intrinsic::None;
  const auto Cursor = NdVar::reg(a64reg::X18, 8);
  const auto Link = NdVar::reg(a64reg::X30, 8);
  const auto Address = Ops.front().Output;
  if (!Address.isTemp() || Address.Size != 8 ||
      !matchesShadowCallStackOp(Ops[0], NdOp::COPY, Address, {Cursor}))
    return Intrinsic::None;
  const uint8_t *Bytes = Image.readVA(Boundary.Address, Boundary.Size);
  if (!Bytes)
    return Intrinsic::None;
  const auto Id = aarch64ShadowCallStackAccess(readLE<uint32_t>(Bytes));
  if (Id == Intrinsic::A64_ShadowCallStackPush && Ops.size() == 3 &&
      matchesShadowCallStackOp(Ops[1], NdOp::STORE, {}, {Address, Link}) &&
      matchesShadowCallStackOp(Ops[2], NdOp::INT_ADD, Cursor,
                               {Cursor, NdVar::scalar(8, 8)}))
    return Id;
  if (Id == Intrinsic::A64_ShadowCallStackPop && Ops.size() == 5) {
    const auto Restored = Ops[2].Output;
    if (Restored.isTemp() && Restored.Size == 8 && Restored != Address &&
        matchesShadowCallStackOp(Ops[1], NdOp::INT_ADD, Address,
                                 {Address, NdVar::scalar(uint64_t(-8), 8)}) &&
        matchesShadowCallStackOp(Ops[2], NdOp::LOAD, Restored, {Address}) &&
        matchesShadowCallStackOp(Ops[3], NdOp::COPY, Link, {Restored}) &&
        matchesShadowCallStackOp(Ops[4], NdOp::COPY, Cursor, {Address}))
      return Id;
  }
  return Intrinsic::None;
}

inline ShadowCallStackAccesses
shadowCallStackAccesses(const BinaryImage &Image, const LowFunc &Function) {
  ShadowCallStackAccesses Accesses;
  bool Push = false, Pop = false;
  for (const auto &Block : Function.Blocks)
    for (const auto &Boundary : Block.InstructionBoundaries) {
      if (Boundary.OpCount != 3 && Boundary.OpCount != 5)
        continue;
      const auto Ops =
          llvm::ArrayRef(Block.Ops).slice(Boundary.FirstOp, Boundary.OpCount);
      const auto Id = shadowCallStackAccess(Image, Boundary, Ops);
      if (Id != Intrinsic::None) {
        Accesses.push_back({Ops.data(), unsigned(Ops.size()), Id});
        Push |= Id == Intrinsic::A64_ShadowCallStackPush;
        Pop |= Id == Intrinsic::A64_ShadowCallStackPop;
      }
    }
  // A matched pair establishes the convention in a generic image. A Linux
  // kernel can also reach a push-only nonreturning path or a shared epilogue.
  if (Accesses.empty() || (!(Push && Pop) && !Image.AArch64LinuxKernel))
    return {};

  const auto UsesCursor = [](const NdVar &V) {
    return V.isReg() && V.Offset - a64reg::X18 < 8;
  };
  auto Access = Accesses.begin();
  for (const auto &Block : Function.Blocks)
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      const auto &Op = Block.Ops[I];
      if (Access != Accesses.end() && Access->First == &Op) {
        I += Access->Count - 1;
        ++Access;
        continue;
      }
      // Keep ordinary cursor uses and definitions on the register dataflow
      // path when the function uses x18 outside these memory transfers.
      if (UsesCursor(Op.Output) ||
          llvm::any_of(llvm::ArrayRef(Op.Inputs, Op.NumInputs), UsesCursor))
        return {};
    }
  return Accesses;
}

} // namespace neverd::detail

#endif // NEVERD_LIB_IR_MED_LOWER_AARCH64SHADOWCALLSTACK_H

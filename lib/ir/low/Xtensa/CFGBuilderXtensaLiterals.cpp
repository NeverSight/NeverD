//===- CFGBuilderXtensaLiterals.cpp - Xtensa literal pool reads -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Xtensa code has no instruction that holds a full word: L32R reads each
/// address and wide constant from a pool of literals below the code. In an
/// image that runs where it was linked, a literal no relocation writes and
/// no instruction can change is the constant it holds, so the read is
/// lifted as that constant, as an immediate of another machine is.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/loader/ReadOnlyBytes.h"

#include <optional>

namespace neverd {
void CFGBuilder::foldXtensaLiteralRead(const BinaryImage &Img,
                                       InsnRecord &Rec) {
  if (!isXtensa(Img.Arch) || !Img.LoadsAtLinkAddress || Img.IsRelocatable)
    return;
  for (LowOp &Op : Rec.Ops) {
    // Only L32R reads memory at a constant address.
    const LowMemoryOperandView Memory = lowMemoryOperands(Op);
    if (Op.Opcode != NdOp::LOAD || !Memory.Complete || !Memory.Address ||
        !Memory.Address->isConst() || Memory.AccessSize != sizeof(uint32_t))
      continue;
    const va_t Literal = Memory.Address->Offset;
    if (Img.hasRelocationProvenanceAt(Literal))
      continue;
    const std::optional<uint64_t> Value =
        readImmutableBranchScalar(Img, Literal, sizeof(uint32_t));
    if (!Value)
      continue;
    const LowOp Template = Op;
    Op = LowOp();
    Op.Opcode = NdOp::COPY;
    Op.Output = Template.Output;
    Op.addInput(NdVar::cst(*Value, sizeof(uint32_t)));
    Op.Addr = Template.Addr;
    Op.Seq = Template.Seq;
  }
}
} // namespace neverd

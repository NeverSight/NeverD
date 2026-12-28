//===- CFGBuilderARMLiterals.cpp - ARM literals that hold an address ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// ARM code keeps the words it needs in pools beside it and loads them
/// relative to the PC. Where a relocation puts an address into such a word,
/// the load is lifted as that address, as a relocated immediate of another
/// machine is. The word itself holds only the number the address has in the
/// file: nothing would say what it names, nor move it with the image.
///
//===----------------------------------------------------------------------===//

#include "../InstructionConstants.h"

#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/loader/ARM/LiteralPool.h"

#include <optional>

namespace neverd {

void CFGBuilder::foldARMAddressLiterals(const BinaryImage &Img,
                                        InsnRecord &Rec) {
  if (Img.Arch != Arch::ARM ||
      (Img.CodeAddressRelocOperands.empty() &&
       Img.DataAddressRelocOperands.empty() && Img.CodePtrRelocSlots.empty() &&
       Img.DataPtrRelocSlots.empty()))
    return;
  InstructionConstants Known;
  for (LowOp &Op : Rec.Ops) {
    const LowMemoryOperandView Memory = lowMemoryOperands(Op);
    if (Op.Opcode == NdOp::LOAD && Memory.Complete && Memory.Address &&
        Memory.AccessSize == sizeof(uint32_t) &&
        Op.MemoryOrdering == NdMemoryOrdering::None &&
        Op.MemoryAddressSpace == NdMemoryAddressSpace::Default)
      if (const auto Place = Known.of(*Memory.Address))
        if (const auto Literal =
                readARMAddressLiteral(Img, *Place, ExecutableCodeOwners)) {
          LowOp Copy;
          Copy.Opcode = NdOp::COPY;
          Copy.Output = Op.Output;
          Copy.addInput(
              Literal->IsCode
                  ? NdVar::codeAddress(Literal->Word, sizeof(uint32_t),
                                       Literal->OwnerVA)
                  : NdVar::dataAddress(Literal->Word, sizeof(uint32_t),
                                       Literal->OwnerVA));
          Copy.Addr = Op.Addr;
          Copy.Seq = Op.Seq;
          Op = Copy;
          // The address of a place in this function starts a block there.
          if (Literal->IsCode) {
            const va_t Code =
                normalizeCodeAddress(Literal->Word, Img.Arch, Img.Mode);
            DiscoveredCodeRefs.insert(Code);
            DiscoveredCodeRefSources[Code].insert(Rec.Addr);
          }
        }
    Known.note(Op);
  }
}

} // namespace neverd

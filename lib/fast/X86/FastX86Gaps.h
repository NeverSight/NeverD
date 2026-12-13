//===- FastX86Gaps.h - Scalar effects for partial x86 listings -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Register cells to invalidate when a decoded scalar cannot be lifted.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_X86_FASTX86GAPS_H
#define NEVERD_LIB_FAST_X86_FASTX86GAPS_H

#include "neverd/decode/Decoder.h"
#include "neverd/lift/X86/X86Regs.h"

#include "llvm/ADT/SmallVector.h"

#include <cstdint>

namespace neverd::fast {

/// Only data instructions with a known fallthrough and a single explicit
/// integer destination. An empty set means stop. Do not infer fallthrough
/// or the absence of implicit writes from missing disassembler metadata.
inline llvm::SmallVector<uint64_t, 2> x86SkippedWrites(const DecodedInsn &DI) {
  if (!DI.Raw || !DI.Raw->detail)
    return {};
  const cs_x86 &X = DI.Raw->detail->x86;
  if (!X.op_count || X.operands[0].type != X86_OP_REG ||
      X.prefix[0] == X86_PREFIX_LOCK)
    return {};
  const RegInfo Dst = mapCapstoneReg(X.operands[0].reg);
  if ((Dst.Size != 4 && Dst.Size != 8) || Dst.Offset > x86reg::R15 ||
      Dst.Offset == x86reg::RSP)
    return {};
  switch (DI.Id) {
  case X86_INS_ADCX:
    return {Dst.Offset, x86reg::CF};
  case X86_INS_ADOX:
    return {Dst.Offset, x86reg::OF};
  case X86_INS_BSF:
  case X86_INS_BSR:
  case X86_INS_LZCNT:
  case X86_INS_TZCNT:
  case X86_INS_POPCNT:
  case X86_INS_BZHI:
  case X86_INS_ANDN:
  case X86_INS_BEXTR:
    return {Dst.Offset, x86reg::CF, x86reg::PF, x86reg::AF,
            x86reg::ZF, x86reg::SF, x86reg::OF};
  case X86_INS_CRC32:
  case X86_INS_PDEP:
  case X86_INS_PEXT:
  case X86_INS_RORX:
  case X86_INS_SARX:
  case X86_INS_SHLX:
  case X86_INS_SHRX:
    return {Dst.Offset};
  default:
    return {};
  }
}

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_X86_FASTX86GAPS_H

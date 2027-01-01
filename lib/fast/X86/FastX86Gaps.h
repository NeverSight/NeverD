//===- FastX86Gaps.h - Scalar effects for partial x86 listings -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Displaying decoded bytes and invalidating writes in incomplete x86 listings.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_X86_FASTX86GAPS_H
#define NEVERD_LIB_FAST_X86_FASTX86GAPS_H

#include "neverd/decode/Decoder.h"
#include "neverd/lift/X86/X86Regs.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace neverd::fast {

/// A file-only description may quote an applied PE32 address when it
/// occupies exactly one complete immediate or displacement. It confers
/// no ownership of the shared bytes or knowledge of the successor.
inline bool
x86FileAddressMatches(const DecodedInsn &DI,
                      llvm::ArrayRef<RelocatedAddressOperand> Fields) {
  if (Fields.empty())
    return true;
  if (Fields.size() != 1 || !DI.Raw || !DI.Raw->detail)
    return false;
  const auto &Field = Fields.front();
  if (Field.Width != 4 || Field.PCRelativeFromInstructionEnd ||
      Field.TargetVA != Field.EncodedValue || Field.FieldVA <= DI.Addr)
    return false;
  const auto Offset = Field.FieldVA - DI.Addr;
  if (Offset >= DI.Size || DI.Size - Offset < Field.Width)
    return false;
  const auto &Encoding = DI.Raw->detail->x86.encoding;
  if ((Offset != Encoding.imm_offset || Encoding.imm_size != Field.Width) &&
      (Offset != Encoding.disp_offset || Encoding.disp_size != Field.Width))
    return false;
  return llvm::support::endian::read32le(DI.Raw->bytes + Offset) ==
         Field.EncodedValue;
}

/// An opaque instruction keeps the exact encoding, including prefixes.
inline std::string x86AssemblyBytes(llvm::ArrayRef<uint8_t> Bytes) {
  std::string Text = "__asm__(\".byte ";
  for (size_t I = 0; I < Bytes.size(); ++I) {
    if (I)
      Text += ", ";
    Text += "0x" + llvm::utohexstr(Bytes[I]);
  }
  Text += "\");";
  return Text;
}

/// The unprefixed FF /5 reads a far pointer from memory. Capstone can
/// call it either JMP or LJMP. Only the bytes, not a flat target or an
/// ordinary call convention, are available to the listing.
inline bool x64FarMemoryJump(const DecodedInsn &DI) {
  if ((DI.Id != X86_INS_JMP && DI.Id != X86_INS_LJMP) || !DI.Raw ||
      !DI.Raw->detail || DI.Raw->illegal || DI.Size < 2 ||
      DI.Raw->size != DI.Size || DI.Raw->bytes[0] != 0xff)
    return false;
  const cs_x86 &X = DI.Raw->detail->x86;
  return X.encoding.modrm_offset == 1 && X.modrm == DI.Raw->bytes[1] &&
         (X.modrm & 0x38) == 0x28 && (X.modrm & 0xc0) != 0xc0 &&
         X.op_count == 1 && X.operands[0].type == X86_OP_MEM;
}

/// Byte width of an immediate at the very end of a store.
inline unsigned x64StoreImmediateBytes(const DecodedInsn &DI) {
  if (DI.Id != X86_INS_MOV || !DI.Raw || !DI.Raw->detail || DI.Raw->illegal)
    return 0;
  const cs_x86 &X = DI.Raw->detail->x86;
  if (X.op_count != 2 || X.operands[0].type != X86_OP_MEM ||
      X.operands[1].type != X86_OP_IMM || !X.encoding.imm_offset ||
      X.encoding.imm_offset + X.encoding.imm_size != DI.Size)
    return 0;
  return X.encoding.imm_size;
}

/// Whether the other entry starts strictly inside the trailing literal of
/// a decoded store. The address calculation and operation are already fixed.
inline bool x64StoreLiteral(const DecodedInsn &DI, uint64_t Offset) {
  return Offset < DI.Size && DI.Size - Offset < x64StoreImmediateBytes(DI);
}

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

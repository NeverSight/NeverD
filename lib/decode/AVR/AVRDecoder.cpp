//===- AVRDecoder.cpp - AVR instruction decoding --------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Decode an AVR instruction with the table the lifter shares, into the
/// decoder's instruction buffer. A skip instruction keeps the next word after
/// its own bytes, as it passes over an instruction of one or two words.
///
//===----------------------------------------------------------------------===//

#include "neverd/decode/Decoder.h"
#include "neverd/lift/AVR/AVRLifter.h"

#include <cstring>

namespace neverd {

int Decoder::decodeAVROne(const uint8_t *Bytes, size_t Len, va_t Addr,
                          DecodedInsn &Out) {
  const std::optional<avr::Instruction> I =
      avr::decode(llvm::ArrayRef<uint8_t>(Bytes, Len), AVRCore);
  if (!I)
    return 0;
  // A skip at the end of the bytes has no instruction to pass over.
  const unsigned Kept = avr::skips(*I) ? 2 : 0;
  if (Len < size_t(I->Bytes) + Kept)
    return 0;
  cs_detail *DetailBuffer = InsnBuf->detail;
  std::memset(InsnBuf, 0, sizeof(*InsnBuf));
  InsnBuf->detail = DetailBuffer;
  // Capstone keeps 0 for no instruction.
  InsnBuf->id = static_cast<unsigned>(I->Op) + 1;
  InsnBuf->address = Addr;
  InsnBuf->size = I->Bytes;
  std::memcpy(InsnBuf->bytes, Bytes, I->Bytes + Kept);
  if (Text) {
    std::strncpy(InsnBuf->mnemonic, avr::mnemonic(*I),
                 sizeof(InsnBuf->mnemonic) - 1);
    avr::operands(*I, InsnBuf->op_str, sizeof(InsnBuf->op_str));
  }
  Out.Addr = Addr;
  Out.Size = I->Bytes;
  Out.Id = InsnBuf->id;
  Out.Raw = InsnBuf;
  return Out.Size;
}

} // namespace neverd

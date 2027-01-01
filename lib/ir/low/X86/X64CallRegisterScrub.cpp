//===- X64CallRegisterScrub.cpp - SysV exit register clearing -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/low/X86/X64CallRegisterScrub.h"

#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/StringRef.h"

namespace neverd {

std::optional<va_t> x64CallRegisterScrub(const BinaryImage &Image, va_t Ret) {
  return x64CallRegisterScrub(Image, Ret, X64ScrubResult::Cleared);
}

std::optional<va_t> x64CallRegisterScrub(const BinaryImage &Image, va_t Ret,
                                         X64ScrubResult Result) {
  // GCC -fzero-call-used-regs=all. A function returning zero clears
  // EAX *before* FLDZ, not with the other discarded registers. Require
  // the entire sequence, not just a run of XORs.
  constexpr llvm::StringLiteral EAX = "\x31\xc0";
  constexpr llvm::StringLiteral LowGPRs =
      "\x31\xd2\x31\xc9\x31\xf6\x31\xff"; // edx, ecx, esi, edi
  constexpr llvm::StringLiteral HighGPRs =
      "\x45\x31\xc0\x45\x31\xc9\x45\x31\xd2\x45\x31\xdb"; // r8d..r11d
  const bool Clears = Result == X64ScrubResult::Cleared;
  const unsigned Size = 8 * (2 + 2) + (Clears ? EAX.size() : 0) +
                        LowGPRs.size() + HighGPRs.size() + 8 * (4 + 5);
  if (Image.Arch != Arch::X64 || Image.abiFormat() != BinaryFormat::ELF ||
      Ret < Size || !Image.isCodeRange(Ret - Size, Size + 1))
    return std::nullopt;
  const auto *Data = Image.readVA(Ret - Size, Size + 1);
  if (!Data || Data[Size] != 0xc3)
    return std::nullopt;
  llvm::StringRef Bytes(reinterpret_cast<const char *>(Data), Size);
  for (unsigned I = 0; I != 8; ++I)
    if (!Bytes.consume_front("\xd9\xee")) // fldz
      return std::nullopt;
  for (unsigned I = 0; I != 8; ++I)
    if (!Bytes.consume_front("\xdd\xd8")) // fstp st(0)
      return std::nullopt;
  auto ClearXMM = [&](llvm::StringRef Opcode) {
    // PXOR xmmN, xmmN in order. REX.R and REX.B select the high bank.
    for (unsigned I = 0; I != 8; ++I) {
      if (!Bytes.consume_front(Opcode) ||
          static_cast<uint8_t>(Bytes.front()) != 0xc0 + (I << 3) + I)
        return false;
      Bytes = Bytes.drop_front();
    }
    return true;
  };
  if ((Clears && !Bytes.consume_front(EAX)) || !Bytes.consume_front(LowGPRs) ||
      !ClearXMM("\x66\x0f\xef") || !Bytes.consume_front(HighGPRs) ||
      !ClearXMM("\x66\x45\x0f\xef"))
    return std::nullopt;
  return Ret - Size;
}

} // namespace neverd

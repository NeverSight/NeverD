//===- CallOutputWords.h - Indirect AAPCS64 output words -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Distinguish a run of separately addressed frame objects from arguments
/// inferred solely from stores next to the call-time stack pointer.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_MED_ABI_AARCH64_CALLOUTPUTWORDS_H
#define NEVERD_LIB_IR_MED_ABI_AARCH64_CALLOUTPUTWORDS_H

#include "neverd/ir/med/MedIR.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallBitVector.h"

#include <cstddef>
#include <cstdint>
#include <optional>

namespace neverd {

/// The independent integer bank must have room even for an aligned pair.
/// The caller must pass the exact address of *each* candidate word in a
/// separate register. A pointer to the first word alone proves no extent.
inline bool aapcs64OutputWords(
    const BinaryImage *Image, const MedOp &Call,
    llvm::ArrayRef<MedVar> Registers, size_t BankSize, size_t Words,
    int64_t CallSP,
    llvm::function_ref<std::optional<int64_t>(const MedVar &)> OffsetOf) {
  constexpr int64_t Word = sizeof(uint64_t);
  if (Words < 2 || Words > Registers.size() ||
      Registers.size() + 2 > BankSize || CallSP > -int64_t(Words) * Word ||
      !Image || Call.IsTailCall || Call.NumInputs != 1 || Call.SourceCallHint ||
      Call.IntegerCallSignature || Call.CalleeRegisterArgs >= 0 ||
      Call.CalleeStackArgs >= 0 || Call.CalleeVectorArgs > 0 ||
      Call.CalleeVectorSlots || Call.CalleeVariadicFrom >= 0 ||
      Call.CalleeVariadicRegisterFrom >= 0)
    return false;
  // An undecided raw platform also defaults to ELF. Only a validated
  // Linux Image supplies independent evidence for the raw convention.
  if (Image->Format == BinaryFormat::Raw && !Image->AArch64LinuxKernel)
    return false;
  // A Linux Image may be loaded through its PE entry. Only the loader's
  // verified EFI stub interval gives such a call the same layout as vmlinux;
  // neither Windows ARM64 nor a caller-selected raw platform does.
  if (Image->abiFormat() != BinaryFormat::ELF) {
    if (Image->Format != BinaryFormat::COFF || !Image->AArch64LinuxKernel)
      return false;
    const auto [Begin, End] = Image->AArch64LinuxKernel->EFIStubGap;
    if (Call.Addr < Begin || Call.Addr >= End)
      return false;
  }
  llvm::SmallBitVector Addressed(Words);
  for (const MedVar &Arg : Registers) {
    if (Arg.Size != Word || Arg.isConst() || Arg.Kind == MedVar::Unspecified)
      continue;
    if (auto At = OffsetOf(Arg);
        At && *At >= 0 && *At % Word == 0 && size_t(*At / Word) < Words)
      Addressed.set(*At / Word);
  }
  return Addressed.all();
}

} // namespace neverd

#endif // NEVERD_LIB_IR_MED_ABI_AARCH64_CALLOUTPUTWORDS_H

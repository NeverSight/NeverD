//===- AArch64Atomic.cpp - FEAT_LSE instruction admission -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "AArch64Atomic.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/Endian.h"

namespace neverd::emulation {
namespace {
#define NEVERD_AARCH64_FIELD(Name, Value) constexpr unsigned Name = Value;
#include "CheckedAArch64Instructions.def"
#undef NEVERD_AARCH64_FIELD
using a64atomic::Encodings;
using a64atomic::PairFirstWidth;
using a64atomic::PairRegisterAlignment;
} // namespace
bool isAArch64Atomic(uint32_t Word) {
  return llvm::any_of(
      Encodings, [Word](const auto &E) { return (Word & E.Mask) == E.Value; });
}
llvm::Expected<std::optional<AArch64AtomicInstruction>>
decodeAArch64Atomic(const cs_insn &I, const AArch64MachineState &CPU) {
  if (I.size != aarch64::InstructionBytes || !I.detail)
    return llvm::make_error<UnsupportedExecutionError>();
  const uint32_t Word = llvm::support::endian::read32le(I.bytes);
  for (const auto &E : Encodings)
    if ((Word & E.Mask) == E.Value && I.id == E.opcode(Word).Id)
      return decodeAArch64Atomic(Word, CPU);
  return std::nullopt;
}
llvm::Expected<std::optional<AArch64AtomicInstruction>>
decodeAArch64Atomic(uint32_t Word, const AArch64MachineState &CPU) {
  for (const auto &E : Encodings) {
    if ((Word & E.Mask) != E.Value)
      continue;
    const unsigned Source = (Word >> IndexShift) & RegisterMask;
    const unsigned Target = Word & RegisterMask;
    const unsigned Base = (Word >> BaseShift) & RegisterMask;
    if (E.pair() &&
        (Source % PairRegisterAlignment || Target % PairRegisterAlignment))
      return llvm::make_error<UnsupportedExecutionError>();
    return AArch64AtomicInstruction{
        E.Kind,
        (E.pair() ? PairFirstWidth : 1u) << E.sizeIndex(Word),
        E.pair() ? 2u : 1u,
        Source,
        Target,
        Base == aarch64::GPRCount ? CPU.reg(AArch64Register::SP)
                                  : CPU.Registers[Base]};
  }
  return std::nullopt;
}
} // namespace neverd::emulation

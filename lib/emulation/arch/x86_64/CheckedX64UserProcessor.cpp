//===- CheckedX64UserProcessor.cpp - The checked user processor ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The processor instructions a checked user guest executes through the
/// shared ISA layer (X64UserProcessor.def), so every backend answers them
/// alike instead of passing CPUID to the host or its software CPU model.
///
//===----------------------------------------------------------------------===//

#include "CheckedX64Backend.h"
#include "X64UserProcessor.h"

#include <array>
#include <cstring>

namespace neverd::emulation {
X64CPUIDLeaf x64UserProcessorLeaf(uint32_t Leaf) {
  X64CPUIDLeaf R;
  bool Known = false;
#define NEVERD_X64_USER_LEAF(Number, Value)                                    \
  if (Leaf == Number) {                                                        \
    R.EAX = Value;                                                             \
    Known = true;                                                              \
  }
#include "X64UserProcessor.def"
#undef NEVERD_X64_USER_LEAF
  if (!Known)
    return {};
  if (Leaf == 0) {
#define NEVERD_X64_USER_VENDOR(Text)                                           \
  {                                                                            \
    static_assert(sizeof(Text) == 13, "a vendor has twelve bytes");            \
    std::memcpy(&R.EBX, Text, 4);                                              \
    std::memcpy(&R.EDX, Text + 4, 4);                                          \
    std::memcpy(&R.ECX, Text + 8, 4);                                          \
  }
#include "X64UserProcessor.def"
#undef NEVERD_X64_USER_VENDOR
    return R;
  }
#define NEVERD_X64_USER_BASELINE_FEATURE(Number, Register, Bit, Name)          \
  if (Leaf == Number)                                                          \
    R.Register |= uint32_t(1) << Bit;
#define NEVERD_X64_USER_FEATURE(Number, Register, Bit, Name, ...)              \
  NEVERD_X64_USER_BASELINE_FEATURE(Number, Register, Bit, Name)
#include "X64UserProcessor.def"
#undef NEVERD_X64_USER_FEATURE
#undef NEVERD_X64_USER_BASELINE_FEATURE
  return R;
}

namespace {
struct Encoding {
  unsigned OpcodeBytes;
  bool Repeat;
};

std::optional<Encoding> encoding(unsigned Instruction) {
  switch (Instruction) {
#define NEVERD_X64_USER_PROCESSOR_INSTRUCTION(Name, OpcodeBytes, Repeat)       \
  case X86_INS_##Name:                                                         \
    return Encoding{OpcodeBytes, Repeat};
#include "X64UserProcessor.def"
#undef NEVERD_X64_USER_PROCESSOR_INSTRUCTION
  default:
    return std::nullopt;
  }
}
} // namespace

std::optional<llvm::Error>
CheckedX64Backend::executeUserProcessor(const cs_insn &I) {
  const auto Form = encoding(I.id);
  if (!Form)
    return std::nullopt;
  // The decoder omits ignored repeat prefixes from its normalized metadata.
  // With no displacement or immediate, every byte before the opcode is a
  // prefix: admit only the F3 the encoding requires, then at most one REX.
  // Any other prefix changes no admitted form, so it is refused, not ignored.
  if (I.size < Form->OpcodeBytes)
    return llvm::make_error<UnsupportedExecutionError>();
  unsigned Repeats = 0;
  bool Rex = false;
  for (uint8_t Prefix : llvm::ArrayRef(I.bytes, I.size - Form->OpcodeBytes)) {
    if (!Rex && (Prefix & x64::RexPrefixMask) == x64::RexPrefixBase)
      Rex = true;
    else if (!Rex && Prefix == X86_PREFIX_REP)
      ++Repeats;
    else
      return llvm::make_error<UnsupportedExecutionError>();
  }
  if (Repeats != unsigned(Form->Repeat))
    return llvm::make_error<UnsupportedExecutionError>();
  auto Next = CPU;
  if (I.id == X86_INS_CPUID) {
    // The leaf is EAX's low 32 bits; no leaf reads a subleaf from ECX.
    const auto R =
        x64UserProcessorLeaf(static_cast<uint32_t>(CPU.reg(X64Register::AX)));
    Next.reg(X64Register::AX) = R.EAX;
    Next.reg(X64Register::BX) = R.EBX;
    Next.reg(X64Register::CX) = R.ECX;
    Next.reg(X64Register::DX) = R.EDX;
  } else if (I.id == X86_INS_RDTSC) {
    Next.reg(X64Register::AX) = static_cast<uint32_t>(RetiredInstructions);
    Next.reg(X64Register::DX) =
        static_cast<uint32_t>(RetiredInstructions >> 32);
  }
  Next.reg(X64Register::PC) += I.size;
  if (!StopRequested && !FirstFault)
    CPU = Next;
  return llvm::Error::success();
}
} // namespace neverd::emulation

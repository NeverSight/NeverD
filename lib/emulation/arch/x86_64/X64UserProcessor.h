//===- X64UserProcessor.h - The checked user processor's identity -*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The CPUID leaves checked-user-x64-v1 reports, for OS models that publish
/// the same processor elsewhere, such as Linux AT_HWCAP.
///
//===----------------------------------------------------------------------===//
#ifndef NEVERD_EMULATION_ARCH_X86_64_X64USERPROCESSOR_H
#define NEVERD_EMULATION_ARCH_X86_64_X64USERPROCESSOR_H

#include "neverd/emulation/arch/x86_64/X64BranchModel.h"

#include <cstdint>

namespace neverd::emulation {
struct X64CPUIDLeaf {
  uint32_t EAX = 0, EBX = 0, ECX = 0, EDX = 0;
};
/// The leaf X64UserProcessor.def describes; zero for one it does not answer.
/// Leaf 0 names the vendor of the instance's branch model.
X64CPUIDLeaf x64UserProcessorLeaf(uint32_t Leaf, X64BranchModel Model);
/// A leaf other than 0, which no branch model changes.
inline X64CPUIDLeaf x64UserProcessorLeaf(uint32_t Leaf) {
  return Leaf ? x64UserProcessorLeaf(Leaf, X64BranchModel::Intel)
              : X64CPUIDLeaf{};
}

/// The display family, model and stepping of a leaf 1 EAX signature: the
/// extended family adds to family 15, and the extended model extends families
/// 6 and 15.
struct X64ProcessorSignature {
  uint32_t Family, Model, Stepping;
};
inline X64ProcessorSignature x64ProcessorSignature(uint32_t EAX) {
  const uint32_t Base = (EAX >> 8) & 0xf, Model = (EAX >> 4) & 0xf;
  return {Base == 0xf ? Base + ((EAX >> 20) & 0xff) : Base,
          Base == 0x6 || Base == 0xf ? Model | (((EAX >> 16) & 0xf) << 4)
                                     : Model,
          EAX & 0xf};
}
} // namespace neverd::emulation

#endif // NEVERD_EMULATION_ARCH_X86_64_X64USERPROCESSOR_H

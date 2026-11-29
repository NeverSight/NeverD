//===- X64PagedLocked.h - Serialized paged scalar RMW ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Result layout shared with the lifted scalar operation. Original arithmetic
/// LowIR consumes the old word; logical operations publish three flag bytes.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_LIB_ANALYSIS_ARCH_X86_64_X64PAGEDLOCKED_H
#define NEVERD_LIB_ANALYSIS_ARCH_X86_64_X64PAGEDLOCKED_H

#include "neverd/analysis/arch/x86_64/X64PagedSource.h"

#include <bit>
#include <cstdint>

namespace neverd::analysis::detail {
struct X64PagedLockedResult {
  uint64_t Memory, Output;
};

constexpr X64PagedLockedResult x64PagedLockedValue(X64PagedLocked Kind,
                                                   unsigned Bytes, uint64_t Old,
                                                   uint64_t Input,
                                                   uint64_t Replacement) {
  const auto Mask = UINT64_MAX >> (64 - Bytes * 8);
  Input &= Mask;
  using K = X64PagedLocked;
  switch (Kind) {
  case K::Add:
    return {(Old + Input) & Mask, Old};
  case K::Exchange:
    return {Input, Old};
  case K::CompareExchange:
    return {Old == Input ? Replacement & Mask : Old, Old};
  case K::And:
  case K::Or:
  case K::Xor: {
    const auto Value = Kind == K::And  ? Old & Input
                       : Kind == K::Or ? Old | Input
                                       : Old ^ Input;
    const uint32_t PF = !(std::popcount(uint8_t(Value)) & 1);
    return {Value, PF | (uint32_t(Value == 0) << 8) |
                       ((Value >> (8 * Bytes - 1)) << 16)};
  }
  case K::SetBit:
  case K::ResetBit:
  case K::ToggleBit: {
    const auto Bit = uint64_t{1} << (Input & (Bytes * 8 - 1));
    return {Kind == K::SetBit     ? Old | Bit
            : Kind == K::ResetBit ? Old & ~Bit
                                  : Old ^ Bit,
            bool(Old & Bit)};
  }
  }
  llvm_unreachable("unrecognized locked operation");
}
} // namespace neverd::analysis::detail
#endif // NEVERD_LIB_ANALYSIS_ARCH_X86_64_X64PAGEDLOCKED_H

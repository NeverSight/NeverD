//===- X64PagedEntrySystem.h - Offline system instruction forms -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Identify exact register-only forms at source generation and after fetch.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_LIB_ANALYSIS_ARCH_X86_64_X64PAGEDENTRYSYSTEM_H
#define NEVERD_LIB_ANALYSIS_ARCH_X86_64_X64PAGEDENTRYSYSTEM_H

#include "neverd/analysis/arch/x86_64/X64PagedExecution.h"

namespace neverd::analysis::detail {
enum class X64PagedSystemKind {
  None,
  Fence,
  SetAC,
  ClearAC,
  ReadControl,
  WriteControl,
  Timestamp,
  ReadMSR,
  WriteMSR
};
struct X64PagedSystemForm {
  X64PagedSystemKind Kind = X64PagedSystemKind::None;
  unsigned Control = 0;
  unsigned GPR = 0;
};

inline X64PagedSystemForm x64PagedSystemForm(llvm::ArrayRef<uint8_t> B) {
  using K = X64PagedSystemKind;
  if (B.size() == 2 && B[0] == 0x0f) {
    switch (B[1]) {
    case 0x30:
      return {K::WriteMSR};
    case 0x31:
      return {K::Timestamp};
    case 0x32:
      return {K::ReadMSR};
    }
  }
  if (B.size() == 3 && B[0] == 0x0f) {
    if (B[1] == 0xae && B[2] == 0xe8)
      return {K::Fence};
    if (B[1] == 0x01 && B[2] == 0xcb)
      return {K::SetAC};
    if (B[1] == 0x01 && B[2] == 0xca)
      return {K::ClearAC};
  }
  unsigned Extension = 0;
  if (B.size() == 4 && (B[0] & 0xfe) == 0x40) {
    Extension = (B[0] & 1) << 3;
    B = B.drop_front();
  }
  if (B.size() == 3 && B[0] == 0x0f && (B[1] == 0x20 || B[1] == 0x22) &&
      (B[2] & 0xc0) == 0xc0) {
    const unsigned Control = (B[2] >> 3) & 7;
    if (Control == 3 || Control == 4)
      return {B[1] == 0x20 ? K::ReadControl : K::WriteControl, Control,
              (B[2] & 7u) + Extension};
  }
  return {};
}

struct X64PagedSystemResult {
  X64ContinuationExitV1 Exit = X64ContinuationExitV1::Continue;
  std::optional<uint8_t> Fault;
};

/// The caller authenticates bytes, stages registers and controls and owns
/// fault delivery. Only external observations access the chronological cursor.
X64PagedSystemResult
applyX64PagedSystemForm(X64PagedSystemForm Form, uint64_t PC,
                        X64ContinuationStateV6 &Next,
                        translate::X86PagingState &Controls,
                        const translate::X86PagingFeatures &Features,
                        const X64PagedExecutionOptions &Options);
} // namespace neverd::analysis::detail
#endif // NEVERD_LIB_ANALYSIS_ARCH_X86_64_X64PAGEDENTRYSYSTEM_H

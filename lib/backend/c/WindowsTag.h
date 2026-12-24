//===- WindowsTag.h - Windows driver tag literals ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Display documented WDK tags without changing call recovery or the ABI.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_C_WINDOWSTAG_H
#define NEVERD_BACKEND_C_WINDOWSTAG_H

#include "llvm/ADT/StringRef.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace neverd::c_detail {

/// Match a complete public signature, not a "WithTag" suffix. In particular
/// the hidden globals parameter of a raw WDF dispatch is not a public call.
inline std::optional<size_t> windowsTagIndex(llvm::StringRef Name,
                                             size_t Count) {
  struct Routine {
    llvm::StringLiteral Name;
    unsigned Count;
    unsigned Index; // zero-based
  };
  static constexpr Routine Routines[] = {
      // wdm.h and ntifs.h: pool allocations, frees and lookaside lists.
      {"ExAllocatePoolWithTag", 3, 2},
      {"ExAllocatePoolWithQuotaTag", 3, 2},
      {"ExAllocatePoolWithTagPriority", 4, 2},
      {"ExAllocatePool2", 3, 2},
      {"ExAllocatePool3", 5, 2},
      {"ExAllocatePoolZero", 3, 2},
      {"ExAllocatePoolUninitialized", 3, 2},
      {"ExAllocatePoolQuotaZero", 3, 2},
      {"ExAllocatePoolQuotaUninitialized", 3, 2},
      {"ExAllocatePoolPriorityZero", 4, 2},
      {"ExAllocatePoolPriorityUninitialized", 4, 2},
      {"FsRtlAllocatePoolWithTag", 3, 2},
      {"FsRtlAllocatePoolWithQuotaTag", 3, 2},
      {"FsRtlAllocateAePushLock", 2, 1},
      {"_RxAllocatePoolWithTag", 5, 2},
      {"ExFreePoolWithTag", 2, 1},
      {"ExFreePool2", 4, 1},
      {"ExInitializeNPagedLookasideList", 7, 5},
      {"ExInitializePagedLookasideList", 7, 5},
      {"ExInitializeLookasideListEx", 8, 6},
      // Object reference tracing. The Ob macros call the Obf exports.
      {"ObReferenceObjectWithTag", 2, 1},
      {"ObDereferenceObjectWithTag", 2, 1},
      {"ObfReferenceObjectWithTag", 2, 1},
      {"ObfDereferenceObjectWithTag", 2, 1},
      {"ObDereferenceObjectDeferDeleteWithTag", 2, 1},
      {"ObReferenceObjectByHandleWithTag", 7, 4},
      {"ObReferenceObjectByPointerWithTag", 5, 4},
      // Filter manager, NDIS, storage and video ports, and WDF.
      {"FltAllocatePoolAlignedWithTag", 4, 3},
      {"FltFreePoolAlignedWithTag", 3, 2},
      {"NdisAllocateMemoryWithTag", 3, 2},
      {"NdisAllocateMemoryWithTagPriority", 4, 2},
      {"NdisFreeMemoryWithTagPriority", 3, 2},
      {"NdisAllocateGenericObject", 3, 1},
      {"StorPortAllocatePool", 4, 2},
      {"VideoPortAllocatePool", 4, 3},
      {"WdfMemoryCreate", 6, 2},
      {"WdfLookasideListCreate", 6, 4},
  };
  for (const auto &R : Routines)
    if (Count == R.Count && Name == R.Name)
      return R.Index;
  return std::nullopt;
}

/// MSVC-compatible multicharacter literals spell the high byte first,
/// not in the byte order of a little-endian pool dump. Keep spaces.
inline std::string windowsTagLiteral(uint64_t Bits) {
  if (!Bits || Bits > UINT32_MAX)
    return {};
  std::string Text = "'";
  for (int Shift = 24; Shift >= 0; Shift -= 8) {
    const uint8_t C = Bits >> Shift;
    if (!C && Text.size() == 1)
      continue;
    if (C < 0x20 || C > 0x7e)
      return {};
    if (C == '\'' || C == '\\' || C == '?')
      Text += '\\';
    Text += static_cast<char>(C);
  }
  return Text + "'";
}

/// GCC enables -Wmultichar by default. Limit the exception to the code
/// using the WDK spelling; never change a caller's diagnostic settings.
inline constexpr char WindowsTagBegin[] =
    R"(#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmultichar"
#if defined(__clang__)
#pragma clang diagnostic ignored "-Wfour-char-constants"
#endif
#endif
)";
inline constexpr char WindowsTagEnd[] = R"(
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
)";

} // namespace neverd::c_detail

#endif // NEVERD_BACKEND_C_WINDOWSTAG_H

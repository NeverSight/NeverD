//===- AArch64MemoryTagC.h - Memory-tag C projection -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Both C routes use ACLE for LDG/STG and retain the exact operation when
/// neither a single-granule load nor a single-granule store is equivalent.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_C_RENDER_AARCH64_AARCH64MEMORYTAGC_H
#define NEVERD_BACKEND_C_RENDER_AARCH64_AARCH64MEMORYTAGC_H

#include "neverd/backend/c/render/AArch64/AArch64PAuthC.h"
#include "neverd/ir/intrinsics/AArch64/AArch64MemoryTag.h"

#include "llvm/ADT/ArrayRef.h"

#include <stdexcept>
#include <string>

namespace neverd {

inline std::string aarch64MemoryTagC(Intrinsic Id,
                                     llvm::ArrayRef<std::string> Ops) {
  if (Id == Intrinsic::Irg && Ops.empty())
    return "({ uint64_t __mte_tag; __asm__ volatile(\"irg %0, %0\" : "
           "\"=r\"(__mte_tag)); __mte_tag; })";
  if (Ops.size() != (Id == Intrinsic::Ldgm ? 1u : 2u))
    throw std::invalid_argument(aarch64_mte::BadAccess);
  if (Id == Intrinsic::Irg)
    return "((uint64_t)(uintptr_t)__arm_mte_create_random_tag("
           "(void *)(uintptr_t)(" +
           Ops[0] + "), (uint64_t)(" + Ops[1] + ")))";
  if (Id == Intrinsic::Stg)
    return "__arm_mte_set_tag((void *)(uintptr_t)(((uint64_t)(" + Ops[1] +
           ") & 0xf0ffffffffffffffULL) | ((uint64_t)(" + Ops[0] +
           ") & 0x0f00000000000000ULL)))";
  if (Id == Intrinsic::Ldg)
    return "(((uint64_t)(" + Ops[0] +
           ") & 0xf0ffffffffffffffULL) | ((uint64_t)(uintptr_t)"
           "__arm_mte_get_tag((void *)(uintptr_t)(" +
           Ops[1] + ")) & 0x0f00000000000000ULL))";

  const auto *Op = aarch64_mte::operation(Id);
  if (!Op)
    throw std::invalid_argument(aarch64_mte::BadAccess);
  const auto Asm = std::string("__asm__ volatile(\"") +
                   intrinsicAsmMnemonic(Id) + " %0, [%1]\" : ";
  const auto Address = "\"r\"((uint64_t)(" + Ops.back() + ")) : \"memory\")";
  if (!Op->loadsTags())
    return Asm + ": \"r\"((uint64_t)(" + Ops[0] + ")), " + Address;
  const auto Tags = aarch64PAuthTemporary("__mte_tags", {Ops[0]});
  return "({ uint64_t " + Tags + "; " + Asm + "\"=r\"(" + Tags +
         ") : " + Address + "; " + Tags + "; })";
}

} // namespace neverd

#endif // NEVERD_BACKEND_C_RENDER_AARCH64_AARCH64MEMORYTAGC_H

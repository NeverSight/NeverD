//===- AArch64SVEState.h - Local scalable state admission ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Shared MedIR admission for local SVE values. This proves complete local
/// definitions and permitted transport, not a native scalable calling ABI.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_AARCH64_AARCH64SVESTATE_H
#define NEVERD_IR_MED_AARCH64_AARCH64SVESTATE_H

#include "neverd/Common.h"

#include <memory>
#include <optional>
#include <string>

namespace neverd {
struct BinaryImage;
struct LowFunc;
struct MedBlock;
struct MedFunc;

/// Materialize physical register clears observed by a terminal WRFFR.
void recoverAArch64SVERegisterClears(MedFunc &Func, MedBlock &Block,
                                     const LowFunc &Low,
                                     const BinaryImage &Image);

/// Recover a physical register-file return. An isolated, proven upper-vector
/// clear sequence can also return part of a Z register outside a scalar ABI.
std::shared_ptr<const std::string>
recoverAArch64SVEContextRestore(const LowFunc &Low, const BinaryImage &Image,
                                va_t ReturnAddress,
                                std::optional<va_t> IsolatedUpperClears);

inline constexpr char AArch64SVEContextRestoreAttribute[] =
    "neverd.aarch64.sve-context-restore";

/// Null means that no unsupported local scalable state was found. Both source
/// conversion and native LLVM emission must check before consuming MedIR.
const char *validateAArch64SVEState(const MedFunc &Func, Arch Architecture);

} // namespace neverd

#endif // NEVERD_IR_MED_AARCH64_AARCH64SVESTATE_H

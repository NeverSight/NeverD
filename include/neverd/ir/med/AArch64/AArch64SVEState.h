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

#include <cstddef>
#include <memory>
#include <optional>
#include <string>

namespace neverd {
struct BinaryImage;
struct LowFunc;
struct MedBlock;
struct MedFunc;
struct SourceFunctionTypeHint;
enum class AArch64LinuxRoutineABI;

inline constexpr uint32_t kAArch64ContextReturnLR = 0xd65f03c0;

/// Materialize physical register clears observed by a terminal WRFFR.
void recoverAArch64SVERegisterClears(MedFunc &Func, MedBlock &Block,
                                     const LowFunc &Low,
                                     const BinaryImage &Image);

/// Recover a complete physical register bank, a WRFFR tail that clears upper
/// Z bits, or a relocatable leaf with physical Q/Z/P transfers and counts.
std::shared_ptr<const std::string>
recoverAArch64SVEContextRestore(const LowFunc &Low, const BinaryImage &Image,
                                std::optional<va_t> PredicateClearReturn = {},
                                std::optional<va_t> IsolatedUpperClears = {});

/// A Linux context leaf with complete Z or Q and predicate banks. The
/// caller must establish contiguous, complete instruction coverage.
std::shared_ptr<const std::string>
recoverAArch64LinuxSVEBank(const BinaryImage &Image, va_t Entry,
                           size_t InstructionCount);

/// Check the scalar interface of a recognized kernel bank leaf. Physical
/// register effects remain implicit in the assembly body.
std::optional<SourceFunctionTypeHint>
linuxSVEBankSignature(const BinaryImage &Image, va_t Entry,
                      AArch64LinuxRoutineABI ABI);

/// Recover a physical AArch64 context which saves or restores the incoming
/// stack and callee-saved registers, or restores the reserved platform
/// register.
std::shared_ptr<const std::string> recoverAArch64GeneralRegisterContext(
    const LowFunc &Low, const BinaryImage &Image,
    std::optional<AArch64LinuxRoutineABI> EntryABI);

/// Stackless Linux helpers preserve their link in a physical register.
/// Require a proved non-LR return or a complete signed BL-to-next chain.
std::shared_ptr<const std::string>
recoverAArch64StacklessLinkContext(const LowFunc &Low, const BinaryImage &Image,
                                   bool RequireSignedChain = false);

/// A private register-only leaf consumes incoming scratch registers rather
/// than an AAPCS64 return buffer. Never applies to memory or forwarding code.
std::shared_ptr<const std::string>
recoverAArch64RegisterLeaf(const LowFunc &Low, const BinaryImage &Image);

inline constexpr char AArch64SVEContextRestoreAttribute[] =
    "neverd.aarch64.sve-context-restore";

/// Null means that no unsupported local scalable state was found. Both source
/// conversion and native LLVM emission must check before consuming MedIR.
const char *validateAArch64SVEState(const MedFunc &Func, Arch Architecture);

} // namespace neverd

#endif // NEVERD_IR_MED_AARCH64_AARCH64SVESTATE_H

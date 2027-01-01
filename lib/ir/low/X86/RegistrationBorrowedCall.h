//===- RegistrationBorrowedCall.h - PE32 borrowed callback ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Track values passed through a single indirect callback.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_X86_REGISTRATIONBORROWEDCALL_H
#define NEVERD_IR_LOW_X86_REGISTRATIONBORROWEDCALL_H

#include "OutlinedFilterFrame.h"

#include "llvm/ADT/ArrayRef.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <vector>

namespace neverd {
struct BinaryImage;
namespace x86_registration {

/// The site that passed a code address, in argument order at the call.
struct CallbackArgument {
  const LowBlock &Block;
  const LowOp &Store;
  size_t Index;
};

struct BorrowedCallEffects {
  int32_t Replacement;
  std::vector<OutlinedFilterUse> Uses = {};
  std::set<uint64_t> FaultRegisters = {};
};

/// Offsets are in the parent's frame. The caller must check each use
/// against that frame and the lifetime of the original pointer. This
/// proof belongs only to this call and this choice of arguments.
std::optional<BorrowedCallEffects>
checkedBorrowedCall(const BinaryImage &Image, const LowOp &Call,
                    const CallbackArgument &Callback,
                    llvm::ArrayRef<std::optional<int32_t>> Arguments,
                    int32_t Slot, int32_t Initial, size_t &Work);

/// Check one forwarding wrapper and its fixed callback with scalar words
/// only. Both must produce full EDX:EAX results. Return the registers that
/// may still hold a private stack address when an exception is raised.
std::optional<std::set<uint64_t>>
checkedForwardedPair(const BinaryImage &Image, const LowOp &Call,
                     const CallbackArgument &Callback, size_t Count,
                     size_t &Work);

} // namespace x86_registration
} // namespace neverd

#endif // NEVERD_IR_LOW_X86_REGISTRATIONBORROWEDCALL_H

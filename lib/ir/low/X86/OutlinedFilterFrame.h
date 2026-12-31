//===- OutlinedFilterFrame.h - What a filter does with its frame -*- C++ -*-==//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// clang-cl compiles the filter of an x86 `__except` to a function of its own.
/// The runtime calls it with EBP sixteen bytes above the registration record
/// and nothing else that leads to the frame it decides for:
///
///     push ebp
///     mov  ebp, esp                 ; EBP is the filter's own from here on
///     mov  eax, [ebp]               ; what the runtime left there
///     mov  ecx, [eax - 0x14]        ; the exception pointers
///
/// So its accesses to the function's frame say nothing by themselves.  This
/// follows that one value through the filter's registers and its own stack.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_X86_OUTLINEDFILTERFRAME_H
#define NEVERD_IR_LOW_X86_OUTLINEDFILTERFRAME_H

#include "neverd/ir/low/LowIR.h"

#include "llvm/ADT/ArrayRef.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace neverd::x86_registration {

/// One thing a filter does with a word of the function's frame.
struct OutlinedFilterUse {
  enum class Kind : uint8_t {
    Read,
    Write,
    /// The word's address goes where this does not follow it.
    Address,
  };
  Kind What = Kind::Read;
  /// The word's distance from the function's frame pointer.
  int32_t FromFrame = 0;
  /// The instruction that does it.
  va_t Addr = 0;
  /// Memory width for reads and writes. Taking an address has no width.
  uint16_t Size = 0;
  /// For a direct call with a contiguous sequence of parent addresses,
  /// the zero-based slot at the final ESP. The caller must still prove
  /// the bytes that the callee can reach through each address.
  std::optional<unsigned> StackArgument = std::nullopt;
};

/// What the filter whose code is \p Blocks, entered at \p Root, does with the
/// frame, when the runtime enters it with EBP at \p RuntimeFrame from the
/// function's frame pointer. Nothing when following it takes too much work.
/// PrivateLocals requires straight-line filters, identified destinations
/// for every write and a separate proof that calls take no register inputs.
std::optional<std::vector<OutlinedFilterUse>>
outlinedFilterUses(llvm::ArrayRef<const LowBlock *> Blocks,
                   const LowBlock &Root, int64_t RuntimeFrame,
                   bool PrivateLocals = false);

} // namespace neverd::x86_registration

#endif // NEVERD_IR_LOW_X86_OUTLINEDFILTERFRAME_H

//===- PrologueStackAllocation.h - Exact prologue allocations ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Canonicalizes proved constant stack allocations before frame consumers.

#ifndef NEVERD_IR_LOW_PROLOGUESTACKALLOCATION_H
#define NEVERD_IR_LOW_PROLOGUESTACKALLOCATION_H

#include "neverd/ir/low/LowIR.h"

#include <optional>
#include <vector>

namespace neverd {
struct BinaryImage;
namespace libc {
class StackProbeIndex;
}
/// Give an allocation in the prologue whose size the code before it states,
/// as `mov eax, SIZE; call __chkstk; sub rsp, rax` does, that size as its
/// operand.  Returns the operations changed.
std::vector<LowOp> canonicalizePrologueStackAllocation(
    const BinaryImage &, LowFunc &,
    const libc::StackProbeIndex *StackProbes = nullptr);
/// The register proved equal to the stack pointer on the fallthrough
/// of an x86 stack probe loop. This alone does not prove preservation of
/// other registers or that the loop has no side effects.
std::optional<NdVar> stackProbeExitRegister(const LowBlock &, const NdVar &);

/// After an x86 stack clash probe loop, read the stack pointer as the
/// register its exit condition proves equal to it (X86/StackClashProbeLoopX86).
void canonicalizeStackClashProbeLoops(const BinaryImage &, LowFunc &);
} // namespace neverd

#endif // NEVERD_IR_LOW_PROLOGUESTACKALLOCATION_H

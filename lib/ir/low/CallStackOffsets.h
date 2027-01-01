//===- CallStackOffsets.h - Finite incoming stack offsets -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Numeric index covers for the incoming-stack argument summary.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_LOW_CALLSTACKOFFSETS_H
#define NEVERD_LIB_IR_LOW_CALLSTACKOFFSETS_H

#include "neverd/ir/low/CallRegisterBody.h"

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <utility>

namespace neverd {

/// A natural-width REP MOVS or STOS, whose normal completion consumes
/// the entire count. The cursor operands precede CountInput.
struct StackRepTransfer {
  unsigned CountInput;
  unsigned ElementBytes;
};
std::optional<StackRepTransfer> stackRepTransfer(const LowOp &Op);

/// Signed hulls of complete scalar covers for ADD/SUB offsets and REP counts.
/// Empty/missing entries mean unknown. The caller retains stack provenance and
/// checks overflow when composing a range with its entry-relative address.
using CallStackOffsets =
    std::map<std::pair<const LowOp *, unsigned>, std::pair<int64_t, int64_t>>;

/// Query once, lazily, when the ordinary literal-offset proof needs an index.
/// Borrowed operation keys remain valid only while this body is unchanged.
/// \p StackProbes are the x64 routines of \p Function's calls that change no
/// general register: `mov eax, Size; call __chkstk; sub rsp, rax`.
CallStackOffsets finiteCallStackOffsets(CallRegisterBodyView Function,
                                        const std::set<va_t> &StackProbes);

} // namespace neverd

#endif // NEVERD_LIB_IR_LOW_CALLSTACKOFFSETS_H

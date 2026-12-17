//===- MedCallReturnReads.h - Source call-stack observations ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Reject observations of physical call writes absent from a source frame.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_MEDCALLRETURNREADS_H
#define NEVERD_IR_MED_MEDCALLRETURNREADS_H

#include "neverd/Common.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/med/MedIntegerReturnRange.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace neverd {
struct BinaryImage;
struct LowFunc;
struct MedCallReturnRead;
struct MedFunc;
struct TargetRegInfo;

/// Whether the settled source return contract observes any bytes in a
/// physical register view. Primary results, preserved state and explicit
/// multi-register results remain live. On a 64-bit target, merely being an
/// architectural secondary result register does not make it a scalar result.
bool sourceReturnReadsRegister(const MedFunc &Func, const TargetRegInfo &TRI,
                               BinaryFormat Format, uint64_t RegOff,
                               uint16_t Size);

/// Check exact entry-relative loads against reaching physical x86 CALL
/// return slots before source cleanup. An ordinary C call does not write the
/// reconstructed frame. A later explicit store kills only its own bytes;
/// reading any remaining call-written byte requires a machine-state source
/// contract. This check does not certify unresolved addresses or callee
/// effects. FreshSource, when supplied, must be the exact LowIR input of this
/// fresh conversion, before source cleanup. Its checked registration-state
/// flow can locate restored x86 SEH stacks; this is not a reusable MedIR fact.
/// Where that proof is incomplete, the EH3/EH4 frame protocol still places
/// reloads of the saved stack pointer and runtime callback stacks.
/// A byte-authenticated x64 page probe can likewise bound its subsequent
/// same-block allocation after an uninterrupted normal return. These bounds
/// attach only to exact fresh Low-to-Med operation identities.
///
/// With \p Deferred, each such load is recorded there instead of refusing the
/// function: whether its value is observed is known only once call arguments
/// and returns are settled (validateObservedCallReturnReads). Every other
/// refusal remains immediate.
///
/// \p NeedsCalleeFacts, when supplied without \p CallReturns, is set if a
/// CALL's stack position had no local range. Callee return ranges may still
/// bound it, so a load deferred now could be proved once they are known.
/// The work budget of these proofs over \p Func: the shared part, and a share
/// for each operation and PHI their linear passes visit.
size_t sourceCallReturnReadWork(const MedFunc &Func);

bool validateSourceCallReturnReads(
    const MedFunc &Func, const BinaryImage &Image, std::string &Diagnostic,
    size_t WorkLimit = limits::ir::kSourceCallReturnReadWork,
    const LowFunc *FreshSource = nullptr,
    const MedCallReturnRanges *CallReturns = nullptr,
    std::vector<MedCallReturnRead> *Deferred = nullptr,
    bool *NeedsCalleeFacts = nullptr);

/// Refuse a recorded CALL return-slot load (MedFunc::CallReturnReads) whose
/// value the settled function still observes. Copies, byte views and joins
/// only move the value; any other operation, call argument, call clobber or
/// exceptional entry naming it reads it. While a register holds it, so may
/// another variable over that register, a call without settled arguments
/// that takes the register, or a RETURN that reads it. A load no surviving
/// operation performs is unobserved.
/// No pass between the two checks may forward a stored value into such a
/// load, or rewrite it.
///
/// \p CalleeIntegerArity bounds, by entry, the integer argument registers a
/// direct call to a function of this run can pass: its emitted prototype
/// takes no integer parameter at or past that position, which both C routes
/// enforce by passing a defined callee exactly its parameters. A call whose
/// target it does not name may read every argument register.
bool validateObservedCallReturnReads(
    const MedFunc &Func, const BinaryImage &Image, std::string &Diagnostic,
    size_t WorkLimit = limits::ir::kSourceCallReturnReadWork,
    const std::map<va_t, unsigned> *CalleeIntegerArity = nullptr);
/// Retain near-CALL writes observed or replacing a private scalar spill in the
/// reconstructed frame. Existing target loads and call operands keep their
/// ordering and value-versus-storage roles.
/// Only exact entry-relative slots below entry SP are admitted. Planning is
/// transactional: ambiguous stacks, incomplete graphs and unavailable original
/// encodings leave Func unchanged. This does not prove callee memory effects or
/// authorize a physical stack switch. Invoke before source stack cleanup.
bool preserveSourceCallReturnWrites(
    MedFunc &Func, const BinaryImage &Image, std::string &Diagnostic,
    size_t WorkLimit = limits::ir::kSourceCallReturnReadWork,
    const LowFunc *FreshSource = nullptr,
    const MedCallReturnRanges *CallReturns = nullptr,
    std::vector<MedCallReturnRead> *Deferred = nullptr,
    bool *NeedsCalleeFacts = nullptr);

} // namespace neverd

#endif // NEVERD_IR_MED_MEDCALLRETURNREADS_H

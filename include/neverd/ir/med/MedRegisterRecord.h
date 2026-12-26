//===- MedRegisterRecord.h - Records calls return in registers --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Making a call return a record of result registers, shared by the caller's
/// own model of its calls and the passes that settle a callee's record from
/// all of its callers.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_MEDREGISTERRECORD_H
#define NEVERD_IR_MED_MEDREGISTERRECORD_H

#include "neverd/ir/med/MedIR.h"

#include <utility>
#include <vector>

namespace neverd {

struct TargetRegInfo;

/// Identities above every one \p Func names: an unused Id and SSA version.
std::pair<int, int> freshMedIdentities(const MedFunc &Func);

/// Whether \p Fields is a record System V x86-64 returns with an eightbyte in
/// a vector register, whose upper lane no field holds.
bool hasVectorEightbyte(const std::vector<MedReturnReg> &Fields,
                        const TargetRegInfo &TRI);

/// Make \p Call, a call of \p Func, return the register record \p Fields: it
/// writes one flat temp, and the operations returned, to follow it, take
/// each field into its register.  The field in the register the call wrote
/// keeps that write's SSA name, and each view of a field register the call
/// clobbered takes the field's low bytes ahead of the field itself, which
/// stays the last write of its register (a RETURN reads it whole), so every
/// read of a result, in the block, past it or through a PHI, reads the
/// record.
///
/// A wider view keeps what the call left, since no field covers it, but for
/// the vector register of a record with a vector eightbyte
/// (hasVectorEightbyte): every read of such a register is of all its 16
/// bytes, of which a callee sets the field's alone, so the view is the field,
/// zero-extended as a call's scalar float result is.  Where the call wrote a
/// register wider than its field, that name is such a view too.
///
/// \p First receives the first field.
std::vector<MedOp> registerRecordExtracts(
    MedFunc &Func, MedOp &Call, const std::vector<MedReturnReg> &Fields,
    const TargetRegInfo &TRI, int &NextId, int &NextVer, MedVar &First);

/// Define the views registerRecordExtracts left as \p Call's clobbers of the
/// register of one of its integer fields, now that the record is settled for
/// every caller: a field the record has whole, and else the field
/// zero-extended, since nobody reads what the callee leaves above it.  The
/// operations returned follow the call.
std::vector<MedOp> registerRecordViews(MedFunc &Func, const MedOp &Call,
                                       const TargetRegInfo &TRI, int &NextId);

} // namespace neverd

#endif // NEVERD_IR_MED_MEDREGISTERRECORD_H

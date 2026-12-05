//===- MachineOutlinedRoutine.h - Code a compiler outlined ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The routines LLVM's machine outliner synthesizes, which run in their
/// callers' place: what a call to one does.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_MACHINEOUTLINEDROUTINE_H
#define NEVERD_IR_LOW_MACHINEOUTLINEDROUTINE_H

#include "neverd/Common.h"
#include "neverd/ir/low/LowIR.h"

#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/StringRef.h"

#include <optional>
#include <utility>
#include <vector>

namespace neverd {

struct BinaryImage;

/// Whether \p Name is the name LLVM's machine outliner gives a routine it
/// synthesizes: `OUTLINED_FUNCTION_<n>`, `<round>_<n>` after a rerun, with
/// a Mach-O object's reserved `_` in front (LinkerSyntax.def).
bool isMachineOutlinedRoutineName(llvm::StringRef Name);

/// Stated machine-outlined entries and their symbol sizes, in address order.
std::vector<std::pair<va_t, uint64_t>>
machineOutlinedRoutineEntries(const BinaryImage &Img);

/// What a call to a machine-outlined routine does in its caller's place.
/// The outliner moves an instruction sequence several functions repeat into
/// one routine and calls it from where each ran: the routine keeps no frame
/// and no convention, reading and writing the registers, the flags and the
/// stack slots of whichever function called it, so its call stands for the
/// sequence (MachineOutliner.cpp).  Ops is the routine's straight-line body,
/// in order; the transfer that ends it continues as Exit says.
struct MachineOutlinedBody {
  enum class ExitKind : uint8_t {
    /// `ret`: the call falls through to the instruction after it.
    Return,
    /// `b CallTarget`, a call the outliner moved into the routine: the
    /// routine ends in the jump to it, which returns to the caller.
    Call,
    /// `br CallThrough`, a call through a register moved likewise.
    IndirectCall,
  };
  std::vector<LowOp> Ops;
  ExitKind Exit = ExitKind::Return;
  va_t CallTarget = 0;
  NdVar CallThrough;
};

/// The body of the machine-outlined routine at \p Entry, \p Size bytes long
/// where its symbol says (zero where it does not), for a call that runs it in
/// its caller's place.  Only arm64's are taken: its BL leaves the return
/// address in X30 and moves no stack pointer, so the routine's `[sp, #n]` is
/// its caller's.  Nullopt where an instruction does not lift or traps, the
/// body writes X30 or the stack pointer, a transfer other than its last
/// instruction's leaves it or that one is conditional or a call, it runs into
/// code \p StartsFunction says another function starts, its size disagrees,
/// or it runs past kMachineOutlinedRoutineInstructionLimit instructions.
std::optional<MachineOutlinedBody>
machineOutlinedRoutineBody(const BinaryImage &Img, va_t Entry, uint64_t Size,
                           llvm::function_ref<bool(va_t)> StartsFunction);

} // namespace neverd

#endif // NEVERD_IR_LOW_MACHINEOUTLINEDROUTINE_H

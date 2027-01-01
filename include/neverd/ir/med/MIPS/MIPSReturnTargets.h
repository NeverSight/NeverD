//===- MIPSReturnTargets.h - Ordinary source return qualification --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Prove that ordinary source returns retain the captured MIPS entry link.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_MIPS_MIPSRETURNTARGETS_H
#define NEVERD_IR_MED_MIPS_MIPSRETURNTARGETS_H

#include "neverd/Common.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"

#include <cstdint>
#include <map>
#include <set>

namespace neverd {
struct CalleeEntryRegisters;
struct LowFunc;
struct MedFunc;

/// The origin of a pointer returned by a bound call. A translated string
/// may be any input message or a string from the library's catalog. An
/// allocation can fail and a resize can use the original storage. A byte
/// search may designate part of its first argument or return null.
/// A thread storage accessor designates the library's slot itself.
struct MIPSImportedPointer {
  enum Kind { Destination, Message, Allocation, Match, LibraryStorage };
  uint32_t CallSiteId;
  Kind Origin;
};

/// A bound import uses consecutive pointer inputs as fixed-size buffers
/// for the duration of this call. Input zero is the call target. The call
/// retains no buffer address and writes only through WritableInput (zero
/// for a read-only call).
struct MIPSImportedBuffer {
  uint32_t CallSiteId;
  uint8_t FirstInput;
  uint8_t Count;
  uint8_t WritableInput;
  uint16_t Bytes;
  uint16_t Alignment;
};

/// One conversion's physical evidence, before call or frame projection.
/// A second pass may use only completed first-pass bodies. A write
/// boundary and the provenance of a returned word are independent facts.
struct MIPSReturnFrameFacts {
  const std::set<va_t> *ConfinedCallees = nullptr;
  bool WritesBelowEntry = false;
  bool NeedsCallees = false;
  /// A write boundary alone does not bound incoming stack argument reads.
  /// Only a checked leaf may close an otherwise unknown outgoing area.
  const std::set<va_t> *PrivateStackLeaves = nullptr;
  bool UsesOnlyPrivateStack = false;
  va_t NeededStackTarget = InvalidVA;
  /// NonFrame covers literals, integer arguments and bound allocations.
  /// ExternalRead also requires that the caller has not exposed its frame.
  /// Both describe all of v0 and require checking the physical arguments.
  enum class WordOrigin : uint8_t { Unknown, NonFrame, ExternalRead };
  using ResultOrigins = std::map<va_t, WordOrigin>;
  const ResultOrigins *CalleeResults = nullptr;
  WordOrigin ReturnedWord = WordOrigin::Unknown;
  /// Direct target needed for a value that could expose this frame.
  va_t NeededResultTarget = InvalidVA;
  /// Physical register observations from the original direct callees.
  /// They do not describe the size of the outgoing stack area.
  const std::map<va_t, CalleeEntryRegisters> *CalleeRegisters = nullptr;
};

/// Recover the SSA operands of exact private reloads used in PIC call setup
/// only when all intervening calls have a proved, disjoint write extent.
/// Keep each runtime load of a callee from its GOT slot.
void recoverMIPSTransferSpills(
    MedFunc &Function, Arch Target, va_t GP,
    llvm::function_ref<bool(va_t)> IsByteTransferSlot);

/// Every original return must use the exact incoming RA, including its mode
/// tag. Qualify the captured operand, not the register after the delay slot.
/// Accept scalar identity transports and exact private frame spills. Ordinary
/// native ABI calls preserve allocated private spills outside their outgoing
/// area. Fixed descriptors own that extent; unbound calls check every possible
/// argument definition. Frame escapes (even before the save), partial links,
/// unknown SP and opaque effects fail closed. A bound source entry carries
/// its result operands before the captured jump target until this check.
/// Each register in SavedFPRs has a physical eight-byte witness appended
/// after the captured link. Check its private spill and all original returns
/// before removing these temporary proof operands.
/// IsByteTransferSlot identifies fixed imported byte routines with a bounded
/// destination. It does not establish the actual destination or count.
/// IsLocalEntry authenticates an independent classic procedure entry for
/// a direct transfer, or the caller itself for a typed indirect tail through
/// t9 across multiple blocks. Both require the original caller link and stack.
/// ImportedPointers and ImportedBuffers list proven bindings in increasing
/// call site order.
bool hasMIPSSourceReturnTargets(
    const LowFunc &Low, const MedFunc &Function, Arch Target,
    BinaryFormat Format, unsigned SourceResultOperands = 0,
    llvm::ArrayRef<uint32_t> StaticAllocatorCalls = {},
    bool *UsedAllocator = nullptr, bool *PrivateStores = nullptr,
    llvm::ArrayRef<uint64_t> SavedFPRs = {},
    llvm::function_ref<bool(va_t)> IsByteTransferSlot = nullptr,
    MIPSReturnFrameFacts *Frames = nullptr,
    llvm::function_ref<bool(va_t)> IsLocalEntry = nullptr,
    llvm::ArrayRef<MIPSImportedPointer> ImportedPointers = {},
    llvm::ArrayRef<MIPSImportedBuffer> ImportedBuffers = {});

} // namespace neverd

#endif // NEVERD_IR_MED_MIPS_MIPSRETURNTARGETS_H

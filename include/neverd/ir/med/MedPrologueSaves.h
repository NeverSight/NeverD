//===- MedPrologueSaves.h - Callee-save prologue storage -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A prologue saves the callee-saved registers its body uses and the
/// epilogue restores them: storage that keeps the caller's registers, which
/// no source statement reads.  A source view leaves those saves out, as every
/// C function leaves its caller's state alone.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_MEDPROLOGUESAVES_H
#define NEVERD_IR_MED_MEDPROLOGUESAVES_H

#include "neverd/ir/med/MedIR.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <utility>
#include <vector>

namespace neverd {
struct BinaryImage;
struct IntegerArgumentLayout;
struct MedValueReads;

/// A private i386 call can read a restored nonvolatile register after
/// source-stack classification. Retain the store backing that argument.
void retainI386RegisterArgumentSaves(MedFunc &Func);

/// Whether \p V is the value register \p RegOff holds at \p Func's entry:
/// its version zero, or the entry seed that copies it (`COPY RSI.1 = RSI`).
bool isEntryLiveInValue(const MedFunc &Func, const MedVar &V, uint64_t RegOff);

/// A bounded extent in the function's private frame or incoming ABI home
/// storage. This classifies storage, not its initialization or capture state.
bool isSourcePrivateFrameAccess(const MedFunc &Func, Arch Architecture,
                                BinaryFormat Format, int64_t Offset,
                                uint16_t Bytes);

/// Cheap source-proof admission for an entry register forwarded in its own
/// ordinary argument position. This requests the callee's current body; it
/// grants no unused-input or destruction fact. Body discovery, retained LowIR
/// and proof scheduling must admit the same full-width forwarding chains.
bool forwardsSourceEntryRegister(const MedOp &Call,
                                 const IntegerArgumentLayout &Layout);

/// Mark source-mode prologue saves, unobserved scratch spills and
/// return-address reads and neutral return-slot transactions using one frame
/// access analysis. An unread atomic addition of zero wholly within an x86
/// CALL return slot retains its transaction on the compiler-owned slot.
/// Complete fixed integer
/// call operands reading private frame bytes proved never written on any
/// incoming path become explicit unavailable values in source only. General
/// partial-byte observations are separate. The analysis is discarded before
/// returning; operation positions stay stable. An optional current image
/// identifies complete data-object reads disjoint from the private source
/// frame; unknown addresses and external stores still stop the spill proof.
/// Optional Overwritten receives only stores whose old bytes are reset before
/// any read, including source-dead restores; its pointers expire on mutation.
void markSourceStackAccesses(MedFunc &Func, Arch Architecture,
                             BinaryFormat Format,
                             StackEntryKind Entry = StackEntryKind::Call,
                             const BinaryImage *Image = nullptr,
                             std::set<const MedOp *> *Overwritten = nullptr);

/// Revisit scratch spills after source return recovery has settled. Only
/// source-dead secondary integer restores gain permission to cross the byte
/// overwrite proof; explicit results, calls and exceptional observers keep
/// their normal checks. This adds source annotations without changing native
/// operations or certifying destruction of the restored physical register.
void markSettledSourceStackSpills(MedFunc &Func, Arch Architecture,
                                  BinaryFormat Format,
                                  const BinaryImage *Image = nullptr);

/// Positional Win64 register inputs whose only uses are source-proved dead
/// spills and dead identity transports. Every implicit call observation must
/// follow a full overwrite or have a bound unread-register proof. The caller
/// must supply a complete current body with freshly prepared source stores.
/// This does not remove parameter slots or authorize a native ABI rewrite.
std::set<unsigned> unobservedSourceSpillParameters(const MedFunc &Func);

/// Source-only low-prefix demand, by positional Win64 integer parameter.
/// Missing entries retain the whole carrier; zero requires a proved discarded
/// spill or forwarding to another proved unobserved input. Facts are local to
/// one preparation of complete bodies and must never enter native summaries.
using SourceRegisterParameterReads = std::map<unsigned, uint16_t>;
using SourceCalleeParameterReads = std::map<va_t, SourceRegisterParameterReads>;

/// Original control-flow prefixes that destroy an input without leaving a copy
/// in another register or live memory. This is stronger than a may-write mask
/// or an unused source parameter, and is private to the current source proof.
using SourceCalleeParameterOverwrites = std::map<va_t, std::set<unsigned>>;

/// Prove destruction on every original control-flow path, never from dead-code
/// elimination of physical register writes. Each ignored store must occur in
/// freshly prepared Overwritten: no old byte is read before its full reset.
/// The caller supplies the complete original CFG of this body. Cycles before
/// destruction and unresolved or exceptional edges do not prove destruction.
/// A standalone, unaligned GS observer without a frame register may also prove
/// an input directly when its cookie excludes the callee home/private area.
/// That case permits no original spill or other copy of the input at all;
/// the ordinary source-unused-spill proof never supplies its absence.
std::set<unsigned> sourceRegisterInputOverwrites(
    const MedFunc &Func, llvm::ArrayRef<LowBlock> OriginalBlocks,
    const SourceRegisterParameterReads &Reads,
    const SourceCalleeParameterOverwrites &Callees,
    const std::set<const MedOp *> &Overwritten, size_t &Remaining);

/// Unread positional stack inputs over the complete original Win64 CFG.
/// Original loads, including removed ones, observe entry bytes not yet
/// overwritten on that path. Partial stores destroy only their written bytes.
/// Exact SP-relative addresses may pass through physical GPR aliases. Bounded
/// ordinary calls need current native unread evidence for every live alias;
/// Frame escapes, lost access offsets and unknown effects observe every
/// remaining input byte and end that path's query. Completed overwrites can
/// survive an opaque suffix; this grants no fact about the suffix's effects.
/// All original CFG edges and connectivity are checked before this walk.
/// Stack joins agree; stable loops union live bytes and frame-derived taint.
/// A current image admits complete data-object loads whose original exact
/// address survives instruction-local copies and scalar affine offsets. This
/// does not fold loaded values or admit stores or loaded pointer aliases.
std::set<unsigned> unobservedSourceStackParameters(
    const MedFunc &Func, llvm::ArrayRef<LowBlock> OriginalBlocks,
    const std::set<va_t> &DeclaredCallees, size_t &Remaining,
    const BinaryImage *Image = nullptr);
/// The same, where \p Declared tells whether a direct callee is one whose
/// declaration bounds its arguments.
std::set<unsigned> unobservedSourceStackParametersDeclaredBy(
    const MedFunc &Func, llvm::ArrayRef<LowBlock> OriginalBlocks,
    llvm::function_ref<bool(va_t)> Declared, size_t &Remaining,
    const BinaryImage *Image = nullptr);

/// Extend source spill evidence through current direct calls. Identity copies
/// and PHIs retain byte positions; narrow views may read the retained prefix.
/// Opaque implicit readers, changed call bindings and other transports reject
/// a suffix proof. The shared per-function budget also bounds repeated queries.
/// \p Index, where given, is valueReadsOf(Func).
SourceRegisterParameterReads sourceRegisterParameterReads(
    const MedFunc &Func, const SourceCalleeParameterReads &Callees,
    size_t &Remaining, const SourceCalleeParameterOverwrites &Overwrites = {},
    const MedValueReads *Index = nullptr);

/// The readers of each value of a body that every
/// sourceRegisterParameterReads query of it consults: a fact of the body
/// alone, which a caller keeping the body unchanged builds once for all of
/// them.  Null where the body has no source register input to query.
std::shared_ptr<const MedValueReads> valueReadsOf(const MedFunc &Func);
/// What \p Reads holds, as a memo of it counts.
size_t valueReadsBytes(const MedValueReads &Reads);

/// Choose zero for unobserved argument bytes only when the complete retained
/// prefix is an exact scalar constant. Follow COPY/CONCAT/SUBBYTES/ZEXT views
/// without evaluating an unavailable neighbor or removing producer effects.
/// Parameter positions, widths, native operands and signatures stay intact.
void replaceKnownSourceCallArguments(MedFunc &Func,
                                     const SourceCalleeParameterReads &Callees);

/// After call argument recovery, omit private stores only when a complete
/// noncapturing use proof of the frame finds no reads of their surviving
/// bytes on any path. Explicit partial overwrites kill only their bytes. Direct
/// callees contribute their actual bounded pointer reads, including negative
/// displacements, through bounded acyclic scalar-register call chains. Each
/// level proves its implicit GPR inputs and native call home-area bounds.
/// Unrecovered memo bodies require complete bound native operands. Unknown
/// callees, pointer arguments in stack slots, escapes and exceptional observers
/// keep stores. The current body indexes and summaries expire with this
/// invocation.
void markUnobservedBorrowedFrameStores(
    MedFunc &Func, Arch Architecture, BinaryFormat Format,
    const std::map<va_t, const MedFunc *> &Callees);

/// What a call does with the frame addresses it takes. A memory-only
/// borrow can still reach back into a word also passed by value. An
/// unknown use can additionally inspect the low bits of the address.
enum class FrameBorrow : uint8_t {
  None,
  Forward,
  Memory,
  Unknown,
  /// An actual import has an external object's boundary, not a body
  /// proving the direction of its accesses.
  Import
};

/// The executable stub (direct) or address slot (indirect) through which
/// a call borrows frame storage, or zero for no proved import. A listed
/// stub is still an import, not the body that uses the storage.
va_t frameBorrowImport(
    const MedFunc &Func, const BinaryImage &Image, const MedOp &Site,
    llvm::function_ref<const MedOp *(const MedVar &)> Lookup);

/// Classify the borrows before the region pass starts changing the
/// bodies. The summary follows Func.CallInfos, or is empty when there
/// are no candidates.
std::vector<FrameBorrow>
collectFrameBorrows(const MedFunc &Func, const BinaryImage &Image,
                    const std::map<va_t, const MedFunc *> &Callees);

/// With the unit's bodies known, mark each save of a callee-saved register
/// that stayed a store only because a direct call receives the address of its
/// slot, where the body of that callee proves the bytes it reaches through the
/// address and they miss the slot. Clang's frame pointer is the address of the
/// lowest register its prologue pushed, and the body it outlines from a
/// `__finally` takes that pointer and reads the locals below it. A callee
/// whose body lets the address out of constant-displacement loads and stores
/// keeps the save a store, as does any other observer of the slot. Only Win64
/// register operands are judged: each position names its register there.
/// On Win32 a private push of an incoming scratch register can also
/// reserve a local. Omit that store only if each path overwrites its
/// bytes and every intervening call proves it cannot observe them.
void markCalleeSavesNoCalleeReads(
    MedFunc &Func, Arch Architecture, BinaryFormat Format,
    const std::map<va_t, const MedFunc *> &Callees,
    const BinaryImage *Image = nullptr);

/// In a source projection an explicit scalar call already passes its stack
/// arguments. Omit the duplicate stores only when all memory observations
/// (including borrowed byte spans) are known and miss those private words.
void markUnreadStackArgumentStores(MedFunc &Func, const BinaryImage &Image,
                                   const std::set<va_t> &UserPrototypes);

/// In source mode, mark each push nothing reads as a PrologueSave, whose
/// value then counts as no use of the register it holds. A compiler pushes
/// whatever register is at hand to keep the stack aligned at a call with an
/// odd number of stack words. No load, stack variable or escaped address
/// reaches such a word, and each call made while it stands at or above the
/// call's stack pointer reads known stack words, of which it is none
/// (MedOp::ExactArguments, a bound signature or MedOp::CalleeStackArgs).
void markUnreadPushes(MedFunc &Func, Arch Architecture, BinaryFormat Format);

/// Mark spills of unspecified x86 filter registers when their bytes are dead.
void markRegistrationFilterSaves(MedFunc &Func);

/// Whether markUnreadPushes judges the pushes of such code. Elsewhere a pushed
/// word is a scratch slot like any other the frame spills to.
bool judgesUnreadPushes(Arch Architecture, BinaryFormat Format);

/// After call argument recovery, omit each store of a scratch register's
/// undefined incoming value (holdsUndefinedIncomingScratch), as an alignment
/// `push rax` makes one, into the function's own frame below the entry stack
/// pointer, where the function reads none of those bytes back: they held no
/// defined value before the store and hold none after it.  Reading back is
/// decided per byte along every path from the store, the edges an exception
/// takes among them: a store that reuses the slot ends a byte's path, as in
/// a local or spill slot such a push reserves.  A store of the register that
/// returns a routine's result (RAX), which carries nothing into a function
/// that is not variadic, goes also where a call receives an address in its
/// slot first, as for a local a routine fills through its address (`int x;
/// get(&x, a); return x;`): a read then sees what the routine wrote or bytes
/// the program never defined, as the local's would.  Any other store whose
/// bytes the function reads back stays, so that the read fails where it uses
/// the value.  A variadic function's register save area stays, and in a
/// function an exception dispatcher enters only the entry block's stores can
/// go: any other block may hold registers the dispatcher set.  A function that
/// keeps the registers of the code it interrupted (keepsInterruptedRegisters)
/// was not called: its scratch registers hold values, and every store stays.
/// \p Unread names the instructions whose stores nothing reads as such a value,
/// code handed an address in the slot included
/// (PipelineResult::UnreadHomeSpills).
void markUndefinedScratchStores(MedFunc &Func, Arch Architecture,
                                BinaryFormat Format,
                                const std::set<va_t> &Unread = {});

/// The stores of \p Func into its own frame, the words its caller keeps free
/// for its arguments included, whose bytes only loads at known places of it can
/// read back, and those loads: no stack variable, no access at an address in
/// the slot no entry offset places and no code that is handed one finds the
/// bytes. \p Elsewhere lists what other code reads of the frame, such as the
/// callbacks of the function's own exception scopes: ranges of entry offsets,
/// the end exclusive.
std::map<const MedOp *, std::vector<const MedOp *>>
frameStoreReaders(MedFunc &Func, Arch Architecture, BinaryFormat Format,
                  llvm::ArrayRef<std::pair<int64_t, int64_t>> Elsewhere);

/// In source mode, mark each store that keeps a register round a loop as a
/// PrologueSave, and give its reloads the value it stored.  A routine that
/// calls out on the slow path of a loop saves the registers it keeps before
/// the call and reloads them after it.  What it saves the next time round is
/// the register's entry value joined with what the reload brought back, the
/// entry value still, which the prologue rule does not see: that one reads a
/// save of the entry value itself (markSourceStackAccesses).  The bytes are
/// the function's own, no other store writes them, every read of them is such
/// a reload, whose value reaches nothing but the save again, and no call
/// takes one of those values as an argument: a store at a call's stack
/// pointer may pass one.  The save runs before each reload, earlier in its
/// block or in a block every way from the entry to the reload runs: a reload
/// a way reaches without the save may read bytes nothing wrote, and stays
/// with its save.  The registers are those the convention keeps, and
/// those a Go write barrier keeps (goWriteBarrierKeeps): Go 1.21's
/// `gcWriteBarrier` saves ten round `wbBufFlush`.  Run it where call
/// recovery has bound each call's arguments: a call whose arguments nothing
/// bound, to a routine whose pclntab record does not give it no argument
/// word, may take any save.  Unwind data alone enters no block; a function
/// with a personality, whose dispatcher may read what it saved, keeps its
/// saves. In the analysis-only EH3 view, the source registration owns a
/// complete EBX, ESI, EDI group proved private across handler entries.
void markKeptRegisterSpills(MedFunc &Func, Arch Architecture,
                            BinaryFormat Format,
                            const BinaryImage *Image = nullptr);

/// In source mode, mark each store that saves a callee-saved register's entry
/// value into prologue storage as a PrologueSave.  Prologue storage is the
/// function's own frame below the entry stack pointer, or on Win64 the home
/// slots the caller hands it, where a function also keeps each argument it
/// never reads.  A save stays unmarked when anything but an
/// unused restore of the same register reads its bytes, when code that may
/// read them receives their address, or when another store
/// writes them.  A call of the function's own SEH callback hands it the frame
/// base, not the object there. Win32 may reuse the word across the entry block
/// boundary if the other write is before the save or after its unused restore.
/// Operations keep their positions because call records index them.
void markCalleeSavePrologueSaves(MedFunc &Func, Arch Architecture,
                                 BinaryFormat Format,
                                 StackEntryKind Entry = StackEntryKind::Call);

/// In source mode, mark each pointer-width load of the slot at the entry stack
/// pointer as a ReturnAddressRead when the call pushed its return address
/// there and no store in \p Func writes that slot: the value is the function's
/// own return address, which C spells `__builtin_return_address(0)`.
void markReturnAddressReads(MedFunc &Func, Arch Architecture,
                            BinaryFormat Format,
                            StackEntryKind Entry = StackEntryKind::Call);

} // namespace neverd

#endif // NEVERD_IR_MED_MEDPROLOGUESAVES_H

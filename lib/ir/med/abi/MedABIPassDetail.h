//===- MedABIPassDetail.h - Shared ABI-recovery slicing helpers -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Internal data-flow and stack-offset tracing utilities shared between the
/// ABI recovery driver (MedABIPass.cpp), its support routines
/// (MedABIPassSupport.cpp) and the calling-convention steps
/// (MedABIPassWin64.cpp, MedABIPassI386.cpp).  These back the per-call-site
/// register/stack
/// argument scans in recoverCallAbi: resolving an indirect call target to a
/// constant address, mapping an outgoing store to its distance from the call
/// stack pointer, and finding the value reaching an argument register across
/// the CFG.
///
/// This header is an implementation detail of the med/ library and should NOT
/// be included by code outside lib/ir/med/.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_MEDABIPASSDETAIL_H
#define NEVERD_IR_MED_MEDABIPASSDETAIL_H

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/ir/med/MedCallConvention.h"
#include "neverd/ir/med/MedCallTarget.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedStackAlignment.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/STLFunctionalExtras.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace neverd {

struct BinaryImage;
struct RelocationEntry;
class MedDefSiteIndex;
class MedEntryStackOffsets;
class MedStackDeltaCache;
class ValuesLeftByCalls;

/// As resolveMedCallTarget, with a separate argument source if a writable
/// GOT address prevents resolving the call. That source is never a target.
std::optional<MedCallTarget>
resolveABICallTarget(const MedBlock &Block, size_t Before, const MedVar &Value,
                     size_t *WorkRemaining, Arch Architecture,
                     const BinaryImage *Image,
                     std::optional<va_t> *InitialCallback);

/// Local ARM printf wrappers whose register save area feeds a verified
/// UCRT vfprintf call through a local va_list forwarder.
std::set<va_t> armPrintfForwarders(llvm::ArrayRef<MedFunc> Funcs,
                                   const BinaryImage &Image);

/// Whether an operation prevents recovering an earlier ABI value: where it
/// ends a later call's argument setup (endsCallArgumentSetup), as call
/// argument collection in MedToHigh has it too. Memory queries must retain
/// the default; a register-only scan separately observes explicit outputs.
bool isAbiRecoveryBarrier(const MedOp &Op, bool RegistersOnly = false);

/// Recover the sole ECX argument of an exact, source-checked PE32 cookie call.
/// Incidental register values and inferred callee signatures do not extend it.
bool recoverI386RegistrationCookieCall(const MedFunc &Func,
                                       const MedBlock &Block, size_t CallIndex,
                                       const TargetRegInfo &TRI,
                                       MedCallInfo &Info);

/// Physical pre-call SP definitions, using the shared ABI recovery walk.
/// Source clients charge all walks to one budget and prove entry offsets
/// separately. Missing or ambiguous bases provide no stack location.
std::map<const MedOp *, MedVar> sourceCallStackPointers(const MedFunc &Func,
                                                        Arch Architecture,
                                                        size_t &Remaining);
/// Also publishes each block's incoming physical SP under the same fixed
/// point; absent entries have no unique reaching definition.
std::map<const MedOp *, MedVar>
sourceCallStackPointers(const MedFunc &Func, Arch Architecture,
                        size_t &Remaining, std::map<int, MedVar> &BlockEntries);

struct AbiSpillContext {
  const MedFunc &Func;
  const TargetRegInfo &TRI;
  const std::set<va_t> *FrameLocalLeafCallees;
};

//===----------------------------------------------------------------------===//
// Calling-convention steps
//===----------------------------------------------------------------------===//

/// One call's argument recovery in recoverCallAbi, as the steps of its
/// calling convention's AbiCallPolicy see it.
/// The blocks of one function by id, for a pass that adds or removes no
/// blocks while it uses the index; operations and PHIs may change.
class MedBlockIdIndex {
public:
  explicit MedBlockIdIndex(const MedFunc &Func) {
    // Block ids are usually 0..n-1: index those by id directly, and any
    // others in a map.  Walks look a block up at every step.
    const size_t Dense = 2 * Func.Blocks.size() + 1;
    for (const MedBlock &Block : Func.Blocks) {
      const MedBlock *&FirstSlot =
          slot(FirstById, FirstSparse, Block.Id, Dense);
      if (FirstSlot)
        Unique = false;
      else
        FirstSlot = &Block;
      slot(LastById, LastSparse, Block.Id, Dense) = &Block;
    }
  }
  /// Whether no two blocks share an id.
  bool unique() const { return Unique; }
  /// The first block with \p Id, or null.
  const MedBlock *first(int Id) const {
    return find(FirstById, FirstSparse, Id);
  }
  /// The last block with \p Id, or null.
  const MedBlock *last(int Id) const { return find(LastById, LastSparse, Id); }

private:
  static const MedBlock *&slot(std::vector<const MedBlock *> &ById,
                               std::map<int, const MedBlock *> &Sparse, int Id,
                               size_t Dense) {
    if (Id >= 0 && static_cast<size_t>(Id) < Dense) {
      if (static_cast<size_t>(Id) >= ById.size())
        ById.resize(static_cast<size_t>(Id) + 1, nullptr);
      return ById[static_cast<size_t>(Id)];
    }
    return Sparse[Id];
  }
  static const MedBlock *find(const std::vector<const MedBlock *> &ById,
                              const std::map<int, const MedBlock *> &Sparse,
                              int Id) {
    if (Id >= 0 && static_cast<size_t>(Id) < ById.size())
      return ById[static_cast<size_t>(Id)];
    const auto It = Sparse.find(Id);
    return It == Sparse.end() ? nullptr : It->second;
  }
  std::vector<const MedBlock *> FirstById, LastById;
  std::map<int, const MedBlock *> FirstSparse, LastSparse;
  bool Unique = true;
};

struct AbiCallContext {
  const MedFunc &Func;
  const MedBlock &Blk;
  /// The call's index in Blk.Ops.
  int CallIdx = 0;
  const MedCallInfo &CI;
  const TargetRegInfo &TRI;
  Arch TheArch = Arch::Unknown;
  BinaryFormat Format = BinaryFormat::Unknown;
  /// The integer argument registers and stack layout of the call.
  const IntegerArgumentLayout &Layout;
  /// The recovered argument of each position and whether it is known, and
  /// whether the stack-store scan recovered it.
  std::vector<MedVar> &Found;
  std::vector<bool> &FoundMask;
  std::vector<bool> &FromStackScan;
  int MaxArgs = 0;
  /// The offset of a stack address from the stack pointer at the call.
  llvm::function_ref<std::optional<int64_t>(const MedVar &)> CallStackOffset;
  /// Func's blocks by id, when the caller keeps them; null builds them.
  const MedBlockIdIndex *Blocks = nullptr;
  /// A known frame store can kill a slot without supplying an argument.
  llvm::function_ref<bool(const MedVar &)> IsFrameLocal = nullptr;
  /// Func's definitions, for a policy that asks what a register holds.
  MedDefSiteIndex *Definitions = nullptr;
};

/// The common call SP where one path stores a doubleword and others
/// store the corresponding pair of words. The value must be read at the call.
std::optional<MedVar> armJoinedVariadicDoubleword(const AbiCallContext &C);

/// Separate an outgoing area addressed through ECX from a local passed
/// in ECX with an independent EDX input at an untyped Win32 call.
void settleI386StackAddressCall(const AbiCallContext &C, MedCallInfo &Info);

/// An original scalar or an index into CallSetupStackJoins::Nodes. Plans use
/// no SSA identity until a required argument actually consumes them.
using CallSetupStackValue = std::variant<MedVar, size_t>;
struct CallSetupStackJoin {
  int BlockId;
  uint16_t Bytes;
  std::vector<std::pair<int, CallSetupStackValue>> Args;
};
/// A write whose address is available at the call. Its first byte may
/// lie inside a word initialized on each incoming path.
struct CallSetupStackReload {
  MedVar Address;
  uint16_t ByteOffset = 0;
};
struct CallSetupStackJoins {
  std::vector<CallSetupStackJoin> Nodes;
  std::map<int64_t, size_t> Slots;
  std::map<int64_t, CallSetupStackReload> Reloads;
};

/// One complete slot from the closest wide store in the call's own block.
/// MemoryOffset is a byte position in stored memory, not a numeric bit index.
struct CallSetupStackLane {
  MedVar StoredValue;
  uint16_t MemoryOffset;
};

/// Whether \p V may be made from the stack pointer: some value it is computed
/// from is, or this cannot follow them all.  A loaded value, a call's result
/// and an argument are none; where such a one points into the frame, the
/// function keeps the address of what lies there.
bool mayBeMadeFromStackPointer(const MedVar &V, const TargetRegInfo &TRI,
                               MedDefSiteIndex &Definitions);

/// An ordinary, complete write into mapped Win32 data cannot alias a stack
/// argument. Both stack scans need the same address and extent proof.
bool storesWin32DataObject(const BinaryImage &Image, const MedOp &Op);

/// Outgoing scalar stores that agree along every predecessor path
/// to a call. Unknown writes, calls, independent entries and cycles stop the
/// proof. Offsets are relative to the call's SP, using its exact SSA basis.
/// When requested, Joins keeps complete same-width definitions through nested
/// joins. Nodes refer only to earlier nodes, and Slots names the final roots.
/// The caller materializes only the nodes a required argument reaches.
/// SharedWork, when supplied by an enclosing proof, also charges every visited
/// operation and edge to that proof. The per-call limit still applies.
/// Incomplete records memory barriers and bounded walks that could not finish.
/// Missing required inputs then remain unknown, rather than pair-alignment
/// padding. Once a block's own stores cover every slot, nothing before them
/// reaches the call, so the walk stops there.
/// WideSlots receives each slot whose closest store in the call's block is one
/// aligned store of several whole slots, with that store's value and memory
/// offset. A later candidate with the same slot number does not inherit this
/// proof; the caller materializes the certified lane itself.
/// FrameImage is supplied only for an entry-relative Win32 call frame.
/// A proven store into that image cannot overwrite the pushed arguments.
/// ReusedStreamSlot records the two stores to the same call-SP word,
/// including one that the local slot collector may have missed.
/// JoinVariadicWords permits trailing padding on a complete shorter
/// setup of an open local Win64 variadic call.
std::map<int64_t, MedVar> callSetupStackStores(
    const AbiCallContext &C, CallSetupStackJoins *Joins = nullptr,
    size_t *SharedWork = nullptr, bool *Incomplete = nullptr,
    std::map<int64_t, CallSetupStackLane> *WideSlots = nullptr,
    const BinaryImage *FrameImage = nullptr, bool *ReusedStreamSlot = nullptr,
    bool JoinVariadicWords = false);

/// Every reaching path leaves this incoming argument register untouched.
/// Unless \p CallsKeep is false, a call whose callee provably never writes
/// the register leaves it untouched too.
bool incomingArgumentReachesCall(const AbiCallContext &C, int ArgIndex,
                                 bool CallsKeep = true);

namespace safety::detail {
class ExactPhiGraph;
}

/// Verify that at least one ordinary PHI edge supplies the original
/// argument register, with no intervening write or call on any such path.
bool incomingArgumentOnPhiEdge(const MedFunc &Func, const MedBlock &Block,
                               const PhiNode &Phi,
                               const safety::detail::ExactPhiGraph &Graph,
                               size_t &Remaining, size_t BeforeOp = 0);

/// Whether \p Func, on x86-64 System V or Windows, passes the integer
/// arguments it is entered with on to a routine one of them names. It writes
/// no argument register before that indirect call. A Win64 wrapper may
/// pass its result on to a direct callee. The indirect target comes from
/// an argument register or a stack parameter through loads, constant offsets
/// and copies.  sqlite's `sqlite3OsRead` is `mov rax,[rdi]; jmp [rax+0x10]`,
/// and `sqlite3OsDelete` jumps only where the pointer it loads is set; a
/// Windows kernel thunk is `sub rsp,0x38; mov rax,[rsp+0x60]; call rax;
/// add rsp,0x38; ret`, the call through the Control Flow Guard dispatcher.
/// The call-register solve decides which functions these are
/// (argumentForwarders, MedFunc::ForwardsArguments), so that a function
/// passes its parameters on only where its callers pass what they set
/// (forwarderEntryReads); this finds the call in such a function and checks
/// the shape over its SSA form.  Its call passes every argument it takes,
/// which its read summary gives it.  A target read from a fixed address, as
/// an import's stub reads its slot, makes no forwarder, nor does Go code.
bool forwardsIndirectly(const MedFunc &Func, const BinaryImage &Img);

/// The steps of call-ABI recovery that belong to one calling convention,
/// each optional.  A convention defines its policy in its own file
/// (MedABIPassWin64.cpp, MedABIPassI386.cpp) and abiCallPolicy() lists it;
/// recoverCallAbi runs a step at its point when the policy has one.
struct AbiCallPolicy {
  Arch TheArch = Arch::Unknown;
  /// The image format, or Unknown for every format of the architecture.
  BinaryFormat Format = BinaryFormat::Unknown;
  /// For a direct call: recover the first argument when an earlier call in
  /// the block clobbered its register.  \p Arg0FromInBlock says whether the
  /// block wrote it after that call.
  void (*ResolveFirstArgAfterCall)(AbiCallContext &C,
                                   bool &Arg0FromInBlock) = nullptr;
  /// For a virtual call whose object is the first argument: take the result
  /// buffer the convention passes after it.
  void (*TakeVirtualCallResultBuffer)(AbiCallContext &C) = nullptr;
  /// An empty first stack slot below a stored later one is an unused argument
  /// the compiler did not store, not the end of the argument list.
  bool LeadingStackGapIsUnusedArgument = false;
};

/// The call-ABI policy for code of \p A in a \p F image, or null.  An entry
/// for that exact format wins over one for every format.
const AbiCallPolicy *abiCallPolicy(Arch A, BinaryFormat F);

//===----------------------------------------------------------------------===//
// Indirect-target resolution
//===----------------------------------------------------------------------===//

/// Resolve an indirect call target to a constant code address when the call
/// goes through a function pointer that provably holds a known function.
/// Returns the resolved address, or 0 when not provable.
va_t resolveIndirectTargetAddr(const MedBlock &Blk, int FromIdx,
                               const MedVar &V, int Depth,
                               const AbiSpillContext *Context = nullptr);

/// Resolve an indirect-call target (or another value) back to the incoming
/// integer argument register from which it originated.  Follows the same
/// copy/cast and spill/reload chains as resolveIndirectTargetAddr.  nullopt
/// when the provenance is not provable within the call's block.
std::optional<int>
resolveIndirectTargetArgIdx(const MedBlock &Blk, int FromIdx,
                            const TargetRegInfo &TRI, const MedVar &V,
                            const IntegerArgumentLayout &Layout, int Depth = 0);

/// Whether the indirect call at \p CallIdx in \p Blk, through \p Target,
/// loads its target from the address \p Context holds, as Go calls a func
/// value with its closure in the context register.  Both values are traced
/// through the block's copies.
bool callsThroughContext(const MedBlock &Blk, int CallIdx, const MedVar &Target,
                         const MedVar &Context);

/// Whether the indirect call at \p CallIdx in \p Block calls a func value:
/// it loads its target from the address in the closure context register
/// \p Context, as the block last sets that register (callsThroughContext).
/// Where the block sets it nowhere before the call and \p Func is given, the
/// register holds what the one block that leads here left in it, and so on
/// back: `runtime.mcall` moves its fn into DX at its entry and calls through
/// it two blocks later.  A join, a second way in or a call on the way ends
/// the search.
bool callsThroughFuncValue(const MedBlock &Block, size_t CallIdx,
                           uint64_t Context, const MedFunc *Func = nullptr);

/// Whether the indirect call at \p CallIdx in \p Block of \p Func enters Go
/// code by the internal ABI, taking its arguments in Go's registers: a call
/// compiled code of a register-ABI image makes (CallRegisterContract::
/// GoInternal), or one Go assembly makes through a func value
/// (callsThroughFuncValue).
bool goIndirectCallTakesGoRegisters(const BinaryImage &Img, const MedFunc &Func,
                                    const MedBlock &Block, size_t CallIdx);

/// Whether the indirect call at \p CallIdx in \p Block of \p Func enters Go
/// code of an image older than the internal ABI, which takes every argument
/// on the stack and none in a register (goStackArgumentLayout): any call of
/// a function that checks its goroutine's stack, which calls nothing but Go
/// code (MedFunc::ChecksGoStack), and one any other Go routine makes through
/// a func value (callsThroughFuncValue).  Assembly without that check may
/// call another language's code, with the registers it sets.
bool goIndirectCallTakesStackArguments(const BinaryImage &Img,
                                       const MedFunc &Func,
                                       const MedBlock &Block, size_t CallIdx);

/// Whether \p V is what register \p Reg held when \p Func was entered: a
/// parameter, the seed that names the incoming value, or a version of it no
/// operation defines.  The first write of a register that no way reads before
/// it has version zero like the incoming value, and is none.
bool isEntryValueOf(const MedFunc &Func, const MedVar &V, uint64_t Reg,
                    MedDefSiteIndex &Definitions);

/// Whether \p Func set \p V, a value reaching a call, on every way to it.
/// \p V and each value a PHI joins into it, directly or through other joins,
/// is neither the register as \p Func was entered, where no parameter of it
/// arrives, nor what an earlier call left there (\p LeftByCalls).  A compiler
/// sets an argument on every way to its call: a callee that read the register
/// would read nothing on the way that leaves it.
bool setOnEveryWay(const MedFunc &Func, const MedVar &V,
                   const ValuesLeftByCalls &LeftByCalls,
                   MedDefSiteIndex &Definitions);

/// Physical first argument of a vfptr slot `(*(*obj + imm))`, including slot
/// zero without an ADD. Both loads must sit in \p Blk before \p CallIdx, and
/// the object observed by the vfptr load must still occupy the first argument
/// register at the call. A callback table's address alone grants no argument.
/// Propagated temporaries require the same complete physical write on every
/// predecessor path. The function owns the block index and shared work budget.
std::optional<MedVar>
vtableCallObject(const MedFunc &Func, const MedBlock &Blk, int CallIdx,
                 const MedVar &Target, const TargetRegInfo &TRI,
                 const IntegerArgumentLayout &Layout, BinaryFormat Format,
                 const MedBlockIdIndex &Blocks, size_t &WorkRemaining);

//===----------------------------------------------------------------------===//
// Stack-pointer offset tracing
//===----------------------------------------------------------------------===//

/// Where a value is defined: its one operation or PHI anywhere in the
/// function, or Ambiguous when more than one defines it.
/// Whether the code of \p Block before op \p Index loads the stack pointer
/// from memory (`mov rsp, [rbx]`), as a routine that resumes saved state does
/// before it jumps there (RegisterStep::ResumesContext).
bool loadsStackPointerBefore(const MedBlock &Block, size_t Index,
                             const TargetRegInfo &TRI);

struct MedDefSite {
  const MedBlock *Block = nullptr;
  const MedOp *Op = nullptr;
  const PhiNode *Phi = nullptr;
  bool Ambiguous = false;
};

/// The definition site of each value of a function, as a scan of the whole
/// function finds it, indexed on first use. Adding or moving operations or
/// PHIs requires invalidate().
class MedDefSiteIndex {
public:
  explicit MedDefSiteIndex(const MedFunc &Func) : Func(Func) {}
  MedDefSite find(const MedVar &V);
  /// The argument setup walk distinguishes widths and ignores the unused
  /// register field of temporaries. Its first matching PHI can differ from
  /// the unique definition of the unqualified SSA value.
  using ArgumentKey = std::tuple<int, int, int, uint64_t, uint16_t>;
  static ArgumentKey argumentKey(const MedVar &V) {
    return {static_cast<int>(V.Kind), V.Id, V.SSAVer,
            V.Kind == MedVar::Reg ? V.RegOff : 0, V.Size};
  }
  const PhiNode *argumentPhi(const MedVar &V);
  void invalidate() {
    Sites.clear();
    ArgumentPhis.reset();
    StackDeltas.clear();
    EntryOffsets.clear();
    Built = false;
  }

  /// entryStackOffset of \p V, by one proof over the function for as long as
  /// the definitions stay.
  std::optional<int64_t> entryStackOffset(const MedVar &V, Arch Architecture,
                                          BinaryFormat Format,
                                          StackEntryKind Entry) {
    for (const auto &Proof : EntryOffsets)
      if (Proof->provesFor(Architecture, Format, Entry))
        return Proof->offset(V);
    return EntryOffsets
        .emplace_back(std::make_unique<EntryStackOffsetProof>(
            Func, Architecture, Format, Entry))
        ->offset(V);
  }

  /// A stackPtrDelta answer that no depth cap shaped: the offset, and how
  /// many levels below the value its walk went.  A query at a depth where
  /// that walk stays under the cap gets the same answer, so an answer serves
  /// every query for as long as the definitions do.
  struct StackDelta {
    std::optional<int64_t> Delta;
    int Height = 0;
  };
  const StackDelta *stackDelta(const MedVar &V, uint64_t StackPointer) const {
    const auto It = StackDeltas.find({key(V), StackPointer});
    return It == StackDeltas.end() ? nullptr : &It->second;
  }
  void rememberStackDelta(const MedVar &V, uint64_t StackPointer,
                          StackDelta Answer) {
    StackDeltas.try_emplace(StackDeltaKey{key(V), StackPointer}, Answer);
  }

private:
  using Identity = std::tuple<int, int, int, uint64_t>;
  using StackDeltaKey = std::pair<Identity, uint64_t>;
  using PhiMap = llvm::DenseMap<ArgumentKey, const PhiNode *>;
  static Identity key(const MedVar &V) {
    return {static_cast<int>(V.Kind), V.Id, V.SSAVer, V.RegOff};
  }

  const MedFunc &Func;
  llvm::DenseMap<Identity, MedDefSite> Sites;
  std::unique_ptr<PhiMap> ArgumentPhis;
  llvm::DenseMap<StackDeltaKey, StackDelta> StackDeltas;
  std::vector<std::unique_ptr<EntryStackOffsetProof>> EntryOffsets;
  bool Built = false;
};

/// Whether \p V, what a call finds in a vector register, is a scalar: no
/// wider than a double, or one widened with zeros, as AArch64 writes the
/// whole register.  What moves a whole vector may only copy memory.
bool isScalarValue(const MedVar &V, MedDefSiteIndex &Definitions);

/// Offset of \p V relative to the function-entry stack pointer, following the
/// SP definition chain through constant add/sub decrements and width casts.
/// nullopt when \p V does not derive from the SP. \p Defs, when given, must
/// index \p Func. \p EntryOffsets, when given, must index the same unchanged
/// function, target and format for the complete loop-proof fallback.
std::optional<int64_t>
stackPtrDelta(const MedFunc &Func, const TargetRegInfo &TRI, const MedVar &V,
              int Depth = 0, MedDefSiteIndex *Defs = nullptr,
              BinaryFormat Format = BinaryFormat::Unknown,
              MedEntryStackOffsets *EntryOffsets = nullptr);

/// Whether \p V is, or derives from (through copies, width casts and a constant
/// add/sub), a frame register -- the stack OR frame pointer.
bool derivesFromFrameReg(const MedBlock &Blk, const TargetRegInfo &TRI,
                         const MedVar &V, int Depth = 0);

/// Identifies an SSA stack-pointer value (Id, version, register offset).
using SpOffsetKey = std::tuple<int, int, uint64_t>;

/// Records, for each stack-pointer value on the call-site SP's definition
/// chain, its byte offset *above* the call SP (call SP = 0).  Used to place
/// pushed arguments relative to the call SP when the absolute entry-relative
/// delta is unavailable.
void buildCallSpOffsets(const MedFunc &Func, const TargetRegInfo &TRI,
                        const MedVar &V, int64_t Off,
                        std::map<SpOffsetKey, int64_t> &Map, int Depth,
                        MedDefSiteIndex *Defs = nullptr);

/// Offset of store-address \p V above the call SP, resolved against the call
/// SP's offset map.  nullopt when the address is not stack-pointer derived.
std::optional<int64_t> relStackOff(const MedFunc &Func,
                                   const TargetRegInfo &TRI, const MedVar &V,
                                   const std::map<SpOffsetKey, int64_t> &Map,
                                   int Depth, MedDefSiteIndex *Defs = nullptr);

/// Whether \p Address lies below the stack pointer value it is formed from,
/// as a local below a frame pointer that copies an earlier stack pointer
/// ([ebp-8]).  A push stores at the stack pointer it has just defined and an
/// outgoing slot is addressed at or above the current one.
bool addressedBelowItsStackPointer(const MedFunc &Func,
                                   const TargetRegInfo &TRI, MedVar Address,
                                   MedDefSiteIndex *Defs = nullptr);

//===----------------------------------------------------------------------===//
// Argument-register recovery
//===----------------------------------------------------------------------===//

class RelocationSymbolIndex;

class ValuesLeftByCalls;

/// Whether some way into the read of \p V brings in only what an earlier
/// call left in register \p Reg (ValuesLeftByCalls), through the PHIs that
/// join it.  A way that brings in a value no definition here names (an
/// exceptional entry, an ambiguous one) shows nothing.
bool leftOnlyByCallsOnSomeWay(const MedVar &V, uint64_t Reg,
                              const ValuesLeftByCalls &Leftovers,
                              MedDefSiteIndex &DefSites);

/// Name of the callee reached by the branch relocation at \p InsnAddr (for a
/// relocatable object whose direct-call target operand is a placeholder), or an
/// empty string when no such relocation exists.  \p Index, when given, indexes
/// \p Img's relocations. \p Matched receives the record that supplied
/// the name, so a linked image can verify the symbol against the branch.
std::string relocCalleeName(const BinaryImage &Img, va_t InsnAddr,
                            const RelocationSymbolIndex *Index = nullptr,
                            const RelocationEntry **Matched = nullptr);

/// Select the authoritative PHI for integer argument slot \p ArgIdx in
/// \p Block.  A PHI with a value on every function-entry edge wins over an
/// alias that is undef on the first iteration; otherwise the widest register
/// view wins.  Centralizing this rule keeps in-block and cross-block argument
/// recovery independent of PHI insertion order.
const PhiNode *selectAuthoritativeArgPhi(const MedFunc &Func,
                                         const MedBlock &Block,
                                         const TargetRegInfo &TRI, int ArgIdx,
                                         const IntegerArgumentLayout &Layout);

/// The authoritative PHI for integer argument slot \p ArgIdx in \p Block
/// (selectAuthoritativeArgPhi), where it still holds the register at the op
/// \p CallIdx: no op before it in the block writes the register, and none is
/// a call that may change it (callClobbersRegister under \p Format), whose
/// leftover the register holds instead.
const PhiNode *argPhiReachingCall(const MedFunc &Func, const MedBlock &Block,
                                  int CallIdx, const TargetRegInfo &TRI,
                                  int ArgIdx,
                                  const IntegerArgumentLayout &Layout,
                                  BinaryFormat Format);

/// Value reaching argument register \p ArgIdx at the call in block \p BlockId,
/// found by walking the CFG backwards into predecessor blocks (nearest write,
/// then a block PHI, then -- when \p AllowUnknownLiveIn -- an incoming
/// parameter live-in).  \p FromLiveIn, when non-null, is set true if the value
/// came from the live-in fallback.  nullopt when the register is never set on
/// any path to the call.
///
/// A call that may change the register (callClobbersRegister under
/// \p Format) ends a path as a write does, and so does an exception
/// handler's entry, where the unwinder leaves the register unspecified.
/// Where every path ends so, the value is what the calls left there
/// (valueLeftByCall), which no parameter carries.  \p CallIdx, when not
/// negative, is the call's index in its block: the block's operations
/// before it are searched first.
std::optional<MedVar>
findReachingArgReg(const MedFunc &Func, const TargetRegInfo &TRI, Arch TheArch,
                   int BlockId, int ArgIdx, const IntegerArgumentLayout &Layout,
                   bool AllowUnknownLiveIn = false, bool *FromLiveIn = nullptr,
                   bool *FoundDef = nullptr, int CallIdx = -1,
                   BinaryFormat Format = BinaryFormat::Unknown,
                   const MedBlockIdIndex *Blocks = nullptr);

/// Whether \p V, which findReachingArgReg found, is what every way to the call
/// leaves in the register: each way back from the call meets that write or that
/// PHI first, and none a call that may change the register, the function's
/// entry or a block the exception runtime enters.
bool reachesOnEveryWay(const MedFunc &Func, const TargetRegInfo &TRI,
                       Arch TheArch, const MedVar &V, int BlockId, int CallIdx,
                       int ArgIdx, const IntegerArgumentLayout &Layout,
                       BinaryFormat Format, const MedBlockIdIndex &Blocks);

/// Unique predecessor's `if (p)` / `if (!p)` pointer.  After an intervening
/// Win64 thiscall clobbers rcx. The callee this is the guarded table, not
/// live-in parent this.
std::optional<MedVar> uniquePredNonNullGuard(const MedFunc &Func,
                                             const MedBlock &Blk);

} // namespace neverd

#endif // NEVERD_IR_MED_MEDABIPASSDETAIL_H

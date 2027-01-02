//===- X86LinuxCall.h - Linked Linux assembly helpers --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_X86_X86LINUXCALL_H
#define NEVERD_IR_MED_X86_X86LINUXCALL_H

#include "neverd/Common.h"
#include "neverd/ir/IntegerCallArguments.h"
#include "neverd/ir/SourceTypeHint.h"
#include "neverd/loader/X86LinuxPatchSites.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/StringRef.h"

#include <array>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace neverd {
struct BinaryImage;
struct Symbol;
struct MedFunc;
struct MedBlock;
struct MedCallInfo;
struct MedOp;
struct MedVar;
struct LowFunc;
struct LowBlock;
struct X86LinuxCalls;
struct NdVar;

/// Private register inputs to the relocated x86 wakeup routine. The
/// destination remains the actual pointer loaded at run time.
std::optional<FixedIntegerCallArguments>
x86LinuxRestoreTransfer(const BinaryImage &Image, const LowFunc &Func,
                        const LowBlock &Block, size_t Index, size_t &Work);

/// Dispatch register of a verified direct call to an x86 kernel thunk.
std::optional<uint64_t> x86LinuxDispatchRegister(const BinaryImage &Image,
                                                 const MedOp &Call);

/// Recover the stack cursor used by a linked cdecl logger.
void recoverI386LinuxVaList(MedFunc &F, const BinaryImage &Image);

/// Restore a kernel integer-only SysV va_list with its named arguments.
void recoverX64LinuxVaList(MedFunc &F, const BinaryImage &Image);

/// Frame depth on a direct transfer into a separately selected cold part.
/// Measured from EBP on i386 or from the parent's entry RSP on amd64.
std::optional<int64_t> x86LinuxColdFrame(const BinaryImage &Image,
                                         const MedFunc &Func,
                                         const X86LinuxCalls *Calls = nullptr);

/// Record a proved parent guard home before lowering physical stack
/// inputs to parameters. Uses the same linked-call index as frame recovery.
void bindX86LinuxColdGuard(const BinaryImage &Image, MedFunc &Func,
                           const X86LinuxCalls &Calls);

/// Stable C declarations for linked kernel routines whose warning exits
/// need not leave a result. Does not apply to architecture-specific thunks.
std::optional<unsigned> x86LinuxVoidParameters(llvm::StringRef Name,
                                               Arch TheArch);

/// The actual destination of a linked, intact x86 Xen static call.
llvm::StringRef x86LinuxXenTarget(const BinaryImage &Image, const Symbol &S);

/// A selected source bridge forwards unnamed words without a va_list.
bool isX86LinuxXenBridge(const BinaryImage *Image, const MedFunc &Func);

/// Machine operands of an assembly helper, not a C regparm prefix.
struct X86LinuxCall {
  FixedIntegerCallArguments Arguments;
  uint32_t Preserved = 0;
  std::optional<uint64_t> Result;
  enum class Stack : uint8_t { None, Callback, Interrupt, SoftIRQ };
  Stack Transfer = Stack::None;
  uint16_t ResultBytes = 4;
  // putuser.S has two entry points. Only the checked entry uses BX.
  enum class Store : uint8_t { None, Checked, Unchecked };
  Store UserStore = Store::None;
  // Bind even a nonvoid definition when the reads alone cannot
  // describe its inputs (weak hooks and stack-passed records).
  bool BindDefinition = false;
  // EDX:EAX is one argument, not two independent scalar inputs.
  bool I386FirstArgumentPair = false;
};

/// One immutable inventory per unchanged image. Only the small set of
/// matched helper targets and authenticated paravirt sites is indexed.
struct X86LinuxCalls {
  llvm::DenseMap<va_t, X86LinuxCall> Direct;
  llvm::DenseSet<va_t> Pairs;
  va_t GetUser64 = InvalidVA;
  va_t GetUser64NoCheck = InvalidVA;
  std::optional<va_t> XenTrampoline;
  std::optional<va_t> HyperVPage;
  std::optional<X86LinuxCall>
  hyperVPageCall(const BinaryImage &Image, const LowFunc &Func,
                 const LowBlock &Block, size_t Index, const NdVar &Target,
                 std::optional<va_t> Slot, size_t &Work) const;
  std::optional<va_t> EfiCall;
  std::optional<va_t> EfiThunk;
  bool foldEfiSelectorSpill(MedFunc &Func) const;
  std::optional<X86LinuxCall> efiRuntimeCall(const BinaryImage &Image,
                                             const LowFunc &Func,
                                             const LowBlock &Block,
                                             size_t Index, size_t &Work) const;
  std::optional<va_t> ExceptionSave;
  std::optional<va_t> ExceptionReturn;
  // idtentry_body and the Xen pop/pop/jump shim have no return PC.
  struct ExceptionFrame {
    va_t Site;
    va_t Target;
    // IP and CS, optionally preceded by a hardware error code. The INT3
    // stack gap copies the entire five-word hardware frame instead.
    unsigned Words;
    bool Tail;
  };
  llvm::DenseMap<va_t, ExceptionFrame> ExceptionFrames;
  const ExceptionFrame *exceptionTransfer(va_t Entry, const MedOp &Op) const;
  llvm::DenseSet<va_t> TaskPrinters;
  std::optional<X86LinuxCall> siteCall(Arch TheArch, const MedFunc &Caller,
                                       const MedBlock &Block, const MedOp &Call,
                                       std::optional<uint64_t> XenSelector,
                                       bool Source) const;
  /// A selector carried through a preserved register can become an
  /// exact integer only after SSA copy and constant propagation.
  void refineXenArguments(MedFunc &Func, const BinaryImage *Image) const;
  /// An i386 Xen call may also overwrite the usual callee-saved BX, SI, DI.
  bool i386XenCall(const MedOp &Op) const;
  /// A forwarding wrapper and its mutable, typed dispatch slot must
  /// agree. Do not bind the routine stored there at link time.
  const FixedIntegerCallArguments *
  forwardedSlotArguments(const BinaryImage &Image, va_t Wrapper,
                         va_t Slot) const;
  struct Paravirt {
    va_t Slot;
    va_t Native;
    enum class Contract {
      CalleeSaveVoid,
      Flags,
      PageWord,
      VoidPair,
      VcpuPreempted,
      SpinUnlock,
      Void,
      VoidWord,
      ReadCR2
    };
    Contract ABI;

    bool returnsVoid() const {
      return ABI == Contract::CalleeSaveVoid || ABI == Contract::SpinUnlock ||
             ABI == Contract::Void || ABI == Contract::VoidWord ||
             ABI == Contract::VoidPair;
    }

    llvm::ArrayRef<uint64_t> argumentRegisters(Arch A) const;

    // PVOP_VCALL uses the ordinary caller-saved set. A native initializer
    // that happens to preserve more registers is not a slot-wide guarantee.
    bool calleeSave() const {
      return ABI == Contract::CalleeSaveVoid || ABI == Contract::Flags ||
             ABI == Contract::PageWord || ABI == Contract::VcpuPreempted ||
             ABI == Contract::SpinUnlock || ABI == Contract::ReadCR2;
    }
  };
  llvm::DenseMap<va_t, Paravirt> ParavirtSites;
  llvm::DenseMap<va_t, FixedIntegerCallArguments> WideSlots;
  struct Member {
    va_t Pointer;
    va_t Table;
    uint32_t Offset;
  };
  std::optional<Member> WideMember;
  // The linked initializer proves the ABI at each offset, not the
  // identity of the method selected at runtime.
  va_t ApicPointer = InvalidVA;
  llvm::DenseMap<uint32_t, X86LinuxCall> ApicMethods;
  // i386 scheduler signatures by member offset, only where the linked
  // implementations agree. This does not bind a runtime target.
  llvm::DenseMap<uint32_t, unsigned> SchedulerMethods;
  // A linked function-pointer variable, not the current value of its link.
  va_t Fib6FlushSlot = InvalidVA;
  /// A forwarded receiver and doubleword must reach the full regparm
  /// bank. Return only the two field offsets, never a resolved method.
  std::optional<std::array<uint32_t, 2>>
  i386ForwardedMethod(const BinaryImage &Image, const LowFunc &Func, va_t Begin,
                      va_t ReturnPC, uint64_t Target,
                      const std::array<uint64_t, 3> &Inputs) const;
  // A caller-specific member proof can apply to both CALL *reg and a
  // retpoline even in kernels without an APIC method table.
  static bool i386MemberCaller(llvm::StringRef Owner);
  // x86_platform.is_untracked_pat_range has two u64 inputs on i386.
  struct PlatformMethod {
    va_t Slot;
    va_t Initializer;
  };
  std::optional<PlatformMethod> PatRange;

  /// The target stays indirect. A proven path from a typed parameter or
  /// a linked operations table supplies the register signature.
  struct CallbackIndex;
  std::shared_ptr<CallbackIndex> Callbacks;
  /// Width of one parameter of a unique linked scalar definition. The
  /// caller supplies the independently established total including stack.
  uint8_t fixedParameterBytes(const BinaryImage &Image, va_t Entry,
                              unsigned Index, unsigned Total) const;
  /// Checked source-only word result for a linked scalar definition.
  std::optional<SourceFunctionTypeHint> wordResult(const BinaryImage &Image,
                                                   const LowFunc &Body,
                                                   const MedFunc &Func) const;
  // A cached slot can admit a site check. The slot alone never proves
  // the physical arguments or result of the indirect call.
  bool isI386EventPredicateSlot(va_t Slot) const;
  std::optional<X86LinuxCall> slotCallback(const BinaryImage &Image,
                                           va_t Slot) const;
  // Only the address pair is indexed eagerly. The two BTF prototypes
  // are checked on demand, with the same index as indirect calls.
  llvm::DenseMap<va_t, va_t> ParavirtWrappers;
  std::optional<X86LinuxCall> paravirtWrapper(const BinaryImage &Image,
                                              va_t Entry) const;
  // Local to one walk of one immutable LowFunc. Bits certify only that
  // a complete block passes that register through unchanged.
  using UnchangedGPRs = llvm::DenseMap<const LowBlock *, uint32_t>;
  std::optional<X86LinuxCall>
  callback(const BinaryImage &Image, const LowFunc &Func, const LowBlock &Block,
           size_t Index, const NdVar &Target, size_t &Work,
           UnchangedGPRs &Unchanged,
           llvm::function_ref<bool(va_t)> MayBindSlot = nullptr) const;

  /// An indirect call keeps its actual target. Only the carrier contract
  /// belongs to the storage from which the pointer was loaded.
  const FixedIntegerCallArguments *
  wideSlotCall(const BinaryImage &Image, const LowFunc &Func,
               const LowBlock &Block, size_t Index, std::optional<va_t> Slot,
               size_t &Work) const;

  // i386 only. A nonzero linked template and its dynamic offsets are
  // different objects. Retain only unambiguous, half-open template ranges.
  va_t PerCpuOffsetTable = InvalidVA;
  std::vector<std::pair<va_t, va_t>> PerCpuObjects;
  // FS:[this_cpu_off] supplies the current CPU's delta, not a flat pointer.
  va_t ThisCpuOffset = InvalidVA;
};

std::shared_ptr<const X86LinuxCalls> x86LinuxCalls(const BinaryImage &Image);

/// The bound putuser.S definition, including its inner entry. The result
/// is a status word, independent of the width of the incoming accumulator.
bool isX86LinuxBoundUserStore(const MedFunc &Func, Arch TheArch);

/// A single word in ECX is expressible as a one-parameter fastcall,
/// not the first register of the kernel's regparm(3) convention.
bool i386LinuxECXArgument(const FixedIntegerCallArguments &Arguments);
bool i386LinuxECXArgument(const BinaryImage *Image, const MedOp &Op,
                          size_t Count);

/// Width encoded by an exact getuser.S or putuser.S entry name, or zero.
uint16_t x86LinuxUserAccessBytes(llvm::StringRef Name, bool Store);

/// A bound assembly helper which cannot use a C register prefix. The
/// resolved callee and its register contract must still agree.
llvm::StringRef x86LinuxRegisterHelperName(const BinaryImage *Image,
                                           const MedOp &Op, size_t Count,
                                           llvm::StringRef Name);

/// Register prefix for a fixed i386 Linux call projected as words.
/// Only needed when the stack starts before the third register is used.
/// Without a fixed signature, a direct forwarder needs the actual call
/// layout as proof; its own entry prefix does not describe the callee.
std::optional<uint8_t> i386LinuxWordRegparm(const BinaryImage *Image,
                                            const MedOp &Op, size_t Count,
                                            const MedCallInfo *Info = nullptr);

/// A checked linked declaration. This excludes thunks with a separate ABI.
bool isX86LinuxNullaryHelper(const BinaryImage &Image, va_t Target,
                             bool ReturnsWord);

/// An exact linked void helper, including when the selected module has
/// no call-argument pass for the omitted body.
bool isX86LinuxBoundVoidHelper(const BinaryImage &Image, const MedOp &Op);

/// The register widths of a verified void contract own its C declaration.
TypeRef x86LinuxVoidType(const FixedIntegerCallArguments &Signature);

/// Direct-only x86 Linux source projections can keep the exact operands
/// in the operation without a separate MedCallInfo.
void bindX86LinuxDirectOperands(const BinaryImage &Image,
                                llvm::MutableArrayRef<MedFunc> Functions);

/// Publish proved pointer arguments and void results after final ABI recovery.
void bindX86LinuxCallContracts(const BinaryImage &Image,
                               llvm::ArrayRef<LowFunc> LowFunctions,
                               llvm::MutableArrayRef<MedFunc> Functions);

/// Bind only the machine inputs of a proved Linux exchange. Unknown protocols
/// retain every implicit input. The original native effect stays in the IR.
void bindX86LinuxExchanges(const BinaryImage &Image, MedFunc &Func);

/// Rebind a retained register immediate when the unchanged word reaches
/// a call operand, word return, word store or flat REP memory address.
/// An indexed ADD needs a direct pointer read of that exact definition.
/// Run after SSA, before copy propagation can merge a literal with the
/// same bits.
void bindX86LinuxCalledAddresses(const BinaryImage &Image, const LowFunc &Low,
                                 MedFunc &Func);

/// Keep a read cursor's bias on its index, not on the numeric address
/// of the preceding object. Run after SSA and dead flag elimination.
void bindI386LinuxReadCursors(const BinaryImage &Image, const LowFunc &Low,
                              MedFunc &Func, llvm::function_ref<int()> NewId);

/// Revisit a literal transfer when i386 regparm recovery supplied the
/// operands after lowering. The calls have already passed the argument
/// order check; insertion keeps their operation indices current.
void bindI386LinuxLiteralSlices(
    const BinaryImage &Image, const LowFunc &Low, MedFunc &Func,
    llvm::ArrayRef<std::pair<MedBlock *, MedCallInfo *>> Calls);

/// Keep a passed one-past operand in its array when this direct call's
/// original fields and its callee's forward walk identify the same range.
void bindX86LinuxCursorArguments(
    const BinaryImage &Image, const LowBlock &Low, MedOp &Op, MedCallInfo *Call,
    llvm::MutableArrayRef<MedVar> Args,
    llvm::function_ref<const MedFunc *(va_t)> Body);

/// A local i386 regparm call can acquire its argument operands only after
/// SSA propagation. Bind data and callback addresses from the retained
/// field of the actual defining move collected by ABI recovery.
void bindI386LinuxAddressArgument(const BinaryImage &Image, va_t Entry,
                                  const MedOp &Setup, MedVar &Argument);

/// Retain an otherwise unread field access before the call result replaces
/// its destination. Run before copy propagation and the first SSA pruning.
void preserveX86LinuxDiscardedReads(MedFunc &Func, Arch TheArch);

/// An observable field store publishes the frame link established by
/// this function, not the address of a local copy of the saved BP.
bool publishesX86LinuxFrame(const BinaryImage &Image, const MedFunc &Func,
                            const MedOp &Store);

/// Preserve stored text addresses, bit-update widths, repeated guard reads,
/// post-write readbacks and linked
/// warning checks whose predicates can fold away during source emission.
void preserveX86LinuxObservations(MedFunc &Func, const BinaryImage &Image);

/// After binding actual call operands, the unread high bytes of a
/// byte or word merge no longer require the previous whole register.
void foldX86LinuxUnreadMerges(MedFunc &Func, Arch TheArch);

} // namespace neverd

#endif

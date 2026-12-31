//===- CallRegisterEffects.h - Callee GPR write summaries ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Which general-purpose registers a direct callee may write.
///
/// The ABI lets a callee clobber every volatile register, but a linker with
/// whole-program register allocation (MSVC /LTCG, for example) relies on the
/// callee's actual body: a caller keeps a value in RDX across a call to a
/// helper that never touches RDX.  Treating that call as an ABI clobber loses
/// the value.  This summary is the one place that answers "may the call
/// change this register", from the lifted callee bodies and their callees.
///
/// A summary exists only when the whole call tree is known: every reached
/// instruction lifted, every indirect branch resolved, and every callee is a
/// lifted function with its own summary.  Anything else keeps the ABI answer.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_CALLREGISTEREFFECTS_H
#define NEVERD_IR_LOW_CALLREGISTEREFFECTS_H

#include "neverd/Common.h"
#include "neverd/ir/IntegerCallArguments.h"
#include "neverd/ir/low/CallRegisterBody.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"

#include <array>
#include <compare>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace neverd {

namespace libc {
class NoReturnTargetIndex;
class StackProbeIndex;
} // namespace libc

struct BinaryImage;
struct IntegerArgumentLayout;

/// A straight-line Win64 wrapper's integer register transfers at its only
/// call. This does not say which registers the callee consumes, or change
/// either signature. Bytes is the preserved low prefix, zero for no proof.
struct Win64ArgumentTransfer {
  struct Input {
    uint8_t Index = 0;
    uint8_t Bytes = 0;
  };
  va_t Target = InvalidVA;
  std::array<Input, 4> Arguments{};
  bool ThroughSlot = false;
};

/// Bit I names the GPR whose 8-byte slot starts at register offset 8 * I.
/// On x86-64 that is RAX (bit 0) through R15 (bit 15). On AArch64 the same
/// bits name X0 through X15; X16 through X30 and SP are not in this mask, so
/// a summary never claims to preserve them. A write to any byte of a slot
/// sets the whole family. Bits 16 through 23 name the x86-64 vector argument
/// registers XMM0 through XMM7.
using GPRFamilyMask = uint32_t;

/// Bit I names the word of the incoming stack arguments I words from the
/// first, and the last bit that word and all after it (stackArgumentWords).
using StackWordMask = uint64_t;

/// The family of XMM0, the first of the eight vector argument registers.
constexpr unsigned kX64VectorFamilyBase = 16;
constexpr unsigned kX64VectorArgumentFamilies = 8;
/// A System V aggregate returns in the first two vector registers.
constexpr unsigned kX64VectorReturnFamilies = 2;
/// The bytes of a vector family a summary tracks.
constexpr uint8_t kX64VectorFamilyBytes = 16;

/// In a may-write mask, a write to the x86-64 floating-point return register
/// (any view of XMM0, which is its family).  A callee that leaves RAX alone
/// may still return a value there.
constexpr GPRFamilyMask kFPReturnWriteBit = GPRFamilyMask(1)
                                            << kX64VectorFamilyBase;

/// In a may-write mask beside kFPReturnWriteBit, behind the families: the
/// routine may return a number there.  One that copies memory through the
/// register, or writes it on some ways only, returns none (NumberResult).
constexpr GPRFamilyMask kNumberResultBit = kFPReturnWriteBit
                                           << kX64VectorArgumentFamilies;

/// The mask of the first \p Count vector argument families.
constexpr GPRFamilyMask vectorArgumentFamilies(unsigned Count) {
  return ((GPRFamilyMask(1) << Count) - 1) << kX64VectorFamilyBase;
}

/// Per family, how many low bytes of the register are read (0 = none, 1 for
/// CL, 2 for CX or CH, 4 for ECX, 8 for RCX; up to 16 for an XMM register).
using GPRReadWidths =
    std::array<uint8_t, kX64VectorFamilyBase + kX64VectorArgumentFamilies>;

/// Extra full-width scalar words left on every ordinary return, ordered by
/// register byte offset. ABI result registers and address identities stay out.
using GPRExitConstants = std::vector<std::pair<uint64_t, uint64_t>>;

/// The GPR family of a register slice, or nullopt when \p RegOff is not one
/// of the slots this summary tracks: x86-64 RAX through R15, AArch64 X0
/// through X15, or i386 EAX through EDI.
std::optional<unsigned> gprFamilyOf(Arch A, uint64_t RegOff);

/// The family of a register slice, a GPR or a vector argument register, and
/// the slice's byte offset in its register.
std::optional<std::pair<unsigned, unsigned>> registerFamilyOf(Arch A,
                                                              uint64_t RegOff);

/// Whether a call keeps the \p Size bytes at \p RegOff when its direct
/// callee provably never writes the families in \p Preserved (a may-write
/// mask's complement, MedOp::CallPreservedGPRs).  A general register's family
/// covers the whole register; a vector family covers its low sixteen bytes,
/// all a summary tracks.
bool callPreservesRegisterBytes(Arch A, uint32_t Preserved, uint64_t RegOff,
                                uint16_t Size);

/// Bytes of a frame slot that still hold an argument register where a call
/// hands their neighbourhood's address to a routine.
struct AddressedSlotRead {
  /// The routine, or InvalidVA for code out of sight.
  va_t Callee = InvalidVA;
  /// The integer argument that holds the address.
  uint8_t Position = 0;
  /// The bytes, relative to that address.
  int64_t Begin = 0, End = 0;
  /// The address is another object's, no va_list: the bytes are read only
  /// where the routine surely steps over to them.
  bool Beside = false;
  bool operator==(const AddressedSlotRead &) const = default;
};

/// A push of an argument register into a private slot, e.g. for alignment.
/// If the body has no use for its value, only calls that can see the slot
/// or a register reloaded from it can require the incoming argument.
struct StackSlotArgumentRead {
  uint8_t Family = 0;
  uint8_t Width = 0;
  struct Observer {
    /// Keyed as CallRegisterSummaries::EntryStackArgs, or InvalidVA if
    /// nothing bounds the call's reads.
    va_t Callee;
    /// The slot's positional index at the call, unless Restored is set.
    int Position;
    /// A direct tail call receives the value in this register family.
    std::optional<uint8_t> Restored = std::nullopt;

    auto operator<=>(const Observer &) const = default;
  };
  std::vector<Observer> Observers;
  /// A spill to the register's own home slot instead (x64HomeSpills): the
  /// routines this function hands an address of the caller's argument area,
  /// any of which may read what is left of the register there.  The pipeline
  /// drops each it proves reads none (X64ArgumentReads).
  std::vector<AddressedSlotRead> Readers;
  /// The address of that spill's instruction.
  va_t Spill = InvalidVA;
  /// A local of the function had part of the slot wherever the slot's address
  /// went out.
  bool Local = false;
  /// Such a register holds no argument: some call enters the function with
  /// nothing there but what an earlier call left (settleX64HomeSpills).  What
  /// Readers may see of it is no caller's, but this proves no bytes unread.
  bool Unset = false;
};

/// One straight-line step of a function, for register liveness.
struct RegisterStep {
  GPRReadWidths Reads{};
  /// Families this step fully redefines (a 32- or 64-bit write).
  GPRFamilyMask Kills = 0;
  /// Low bytes of a family this step writes without redefining the rest (1
  /// for DL, 2 for DX). A later read no wider than that is satisfied here.
  GPRReadWidths LowWrites{};
  /// An x64 transfer or update whose low byte depends only on a byte
  /// already written on every path. Reads still records the
  /// instruction's full source access for physical observation proofs.
  struct ByteTransfer {
    uint8_t Source;
    uint8_t Output;
  };
  std::optional<ByteTransfer> LocalByte;
  /// A direct call or branch into another function's entry.
  va_t Callee = InvalidVA;
  /// \p Callee is entered by a tail call (a branch into its entry or a
  /// rewritten tail jump), so it receives this function's registers.
  bool TailCallee = false;
  /// The constant the call's own setup loads into AL, the count of vector
  /// registers a System V caller passes a variadic callee
  /// (lowByteConstantAtCall), or -1 where it loads none.  A callee whose
  /// register save area holds the vector registers
  /// (LocalRegisterEffect::SavesVectorArguments) reads the low double of
  /// each of that many as an argument.
  int8_t VectorCount = -1;
  /// Some way into this direct call leaves in AL a value no compiler knew
  /// (LowByteConstantsAtCalls::holdsRunTimeValue): a System V call of a
  /// variadic routine loads its vector count there, so the callee takes a
  /// fixed number of arguments.
  bool RunTimeVectorCount = false;
  /// Control leaves for code that no summary describes: an import tail
  /// call or an indirect tail jump.
  bool UnknownTailCall = false;
  /// That jump follows a load of the stack pointer from memory in its block
  /// (`mov rsp, [rbx]; ...; jmp rcx`): it resumes state saved elsewhere, on
  /// that state's stack, and reads no register as this function was entered
  /// with it.
  bool ResumesContext = false;
  /// A copy of a vector register into another: the source is read as wide as
  /// the output is live.  A scalar operation that takes the rest of its result
  /// from another register (`vaddsd xmm2, xmm1, xmm0` keeps the upper half of
  /// XMM1) copies all but the low bytes, which it computes: it reads nothing
  /// of that register where only those are live.
  struct RegisterCopy {
    uint8_t Output = 0;
    uint8_t Source = 0;
    /// The low bytes of the output the step computes, 0 where it copies them.
    uint8_t Computed = 0;
  };
  std::optional<RegisterCopy> VectorCopy;
  /// An indirect or import call that returns.
  bool UnknownCall = false;
  /// A bitwise operation on a whole vector register: the family written and
  /// the one or two (the same twice) read.  Each byte of the result takes the
  /// bytes at its own place alone, so an operand is read as wide as the result
  /// is, and whole where nothing says how wide that is: unless the function
  /// wrote the operand's low lane itself, which makes the value that scalar
  /// (`cvtsi2sd xmm0, rsi; xorpd xmm0, [mask]` flips a sign, and the lanes
  /// the conversion kept are nobody's argument).
  struct VectorBitwise {
    uint8_t Output = 0;
    uint8_t Left = 0;
    uint8_t Right = 0;
  };
  std::optional<VectorBitwise> Bitwise;
  /// The address an import call or tail call names: an executable stub, or
  /// the slot the loader binds.  An import whose prototype fixes its entry
  /// reads (solveCallRegisterEffects) reads exactly those.
  va_t ImportCallee = InvalidVA;
  /// The routine whose entry reads give an indirect call its arguments: the
  /// one the function-pointer variable it goes through starts at
  /// (PointerVariableCallee), keyed as that routine's summary is (the
  /// variable's own address for another module's routine, whose prototype
  /// fixes the reads).  Unlike ImportCallee, nothing else about the call
  /// follows from it.
  va_t ArgumentsFrom = InvalidVA;
  /// Nothing after this step executes (a call that does not return).
  bool Exits = false;
  /// A call whose arguments a contract at this site fixes (a printf-family
  /// call with a constant format, FormattedCall): it reads exactly these and
  /// may change every volatile register, and a tail call passes nothing else
  /// on.  No summarized function is called.
  std::optional<GPRReadWidths> FixedArguments;
  bool FixedTailCall = false;
  /// CPUID leaf zero consumes no source subleaf argument. Reads still records
  /// the physical ECX input for original machine-state observation proofs.
  bool CpuidIgnoresSubleaf = false;
  /// A read of an argument register this step makes only where a call may
  /// read the frame slot it pushes the register to: its index in
  /// LocalRegisterEffect::SlotReads, or -1.  Reads leaves it out.
  int32_t SlotRead = -1;
};

struct RegisterBlock {
  std::vector<RegisterStep> Steps;
  std::vector<size_t> Succs;
};

/// What the floating-point return register holds where a body returns.
struct NumberResult {
  /// No way leaves a whole vector there that it loaded from memory.
  bool Possible = false;
  /// Some way leaves what the function was entered with.
  bool Entered = false;
  /// The direct callees whose result some way hands on.
  std::set<va_t> From;
};

/// Direct call targets of \p F (including rewritten tail calls), and whether
/// \p F has an effect this summary cannot describe.
struct LocalRegisterEffect {
  GPRFamilyMask Writes = 0;
  NumberResult Number;
  /// Integer argument families read only after a full write on every feasible
  /// path in a bounded scalar leaf. This refines ABI liveness, while the
  /// original steps retain their physical register reads and writes.
  GPRFamilyMask WrittenBeforeArgumentReads = 0;
  /// Original GPR writes before ABI/identity simplifications. Untracked
  /// families and the x64 stack pointer are always set. This separate fact
  /// supplies scalar observations without assuming an external call's ABI.
  GPRFamilyMask BodyWrites = ~GPRFamilyMask{0};
  /// No original-body proof unless localRegisterEffect establishes one.
  /// Opaque operations, contract-only calls and exceptional entries forbid it.
  bool BodyUnknown = true;
  /// Destinations for which liveness must also track implicit observations
  /// on return and at calls (RegisterStep::LocalByte).
  GPRFamilyMask ByteTransferTargets = 0;
  GPRExitConstants ExitConstants;
  /// Complete, bounded straight-line scalar/CPUID body with an ordinary RET.
  /// Source call recovery may expand it after checking the caller's physical
  /// return-slot observations. This is not a general cached body for lifting.
  std::shared_ptr<const std::vector<LowOp>> RegisterLeaf;
  std::set<va_t> Callees;
  /// Direct targets of calls that never return, routines of the image: proved
  /// ones, the code the user states never returns, and those the name list
  /// knows with no C library prototype in an image without Go (Rust's
  /// std::panicking::resume_unwind) or in Go's register ABI.  Their writes
  /// reach no caller, so they stay out of Callees, but their summaries still
  /// give those calls their parameters.
  std::set<va_t> NoReturnCallees;
  /// Some effect escapes the may-write summary (an unknown call, an
  /// incomplete lift).
  bool Unknown = false;
  /// A call with fixed arguments (RegisterStep::FixedArguments) may change
  /// every volatile register.
  bool CallsFixedContract = false;
  /// The families a call this function makes may change where no summary
  /// bounds the callee, when that is not the solve's convention set: Go code
  /// keeps only the stack and frame pointers across a call (isGoCode).
  std::optional<GPRFamilyMask> CallClobbers;
  /// The register arguments a Go function's stack-growth path spills
  /// (goMorestackSpills): exactly the ones it uses, which the solve takes as
  /// its entry reads, as it takes a prototype's, in place of what its calls
  /// appear to forward.
  std::optional<GPRReadWidths> GoArgumentReads;
  /// The registers a Go routine takes as its complete operands, in its own
  /// order: those a stub passes on as a stack-ABI routine's arguments
  /// (goRegisterStubArguments, whose reads GoArgumentReads holds), or a
  /// storing write barrier's (goWriteBarrierArguments).  Its callers bind
  /// exactly these, as a prototype's operands.
  std::optional<FixedIntegerCallArguments> GoFixedArguments;
  /// The body itself is not fully known, so neither summary exists.
  bool Incomplete = false;
  /// Control leaves for code no summary describes (an indirect tail call)
  /// while this function's argument registers may still be the caller's;
  /// which of them that code reads is unknown.  An import tail call leaves
  /// this to the solver, which knows the prototypes (RegisterStep::
  /// ImportCallee).
  bool UnknownEntryReads = false;
  /// The body leaves for code no summary describes only by resuming saved
  /// state (RegisterStep::ResumesContext): what it writes is unknown, what
  /// it reads at its entry is not.
  bool OnlyResumesContext = false;
  /// The function passes the integer arguments it is entered with on to
  /// a routine one of them names. It writes no argument register before the
  /// indirect tail jump or call. Its target comes from an argument
  /// register or a stack argument through loads, constant offsets and copies
  /// (sqlite's `sqlite3OsRead`, `mov rax,[rdi]; jmp [rax+0x10]`; a Win64
  /// thunk's `sub rsp,38h; mov rax,[rsp+60h]; call rax; add rsp,38h; ret`).
  /// The return sequence may adjust the x64 integer result by a constant.
  /// On Win64 it may also store EAX or RAX directly to writable image data.
  /// An add or subtract can use a same-width word read from image data.
  /// A test of that result can skip an update before the common return.
  /// A Win64 direct call may take the full result in RCX before the return.
  /// What that routine reads its callers show (forwarderEntryReads).
  bool ForwardsArguments = false;
  /// As ForwardsArguments, where the one call is a direct call the function
  /// returns from and the result register holds a pointer from an
  /// argument by then.  The function forwards where that callee dispatches
  /// to the routine the register names, as a Control Flow Guard dispatcher
  /// does, which the solve knows and this body does not.
  va_t ForwardsThrough = InvalidVA;
  /// Independent entries, exceptional edges or malformed successors are not
  /// represented by the ordinary register-flow graph. They forbid an absence
  /// of observations proof without changing the argument-inference contract.
  bool UnknownObservers = false;
  /// Liveness skeleton; block 0 is the entry.
  std::vector<RegisterBlock> Blocks;
  /// Positional arguments implied by the incoming stack-argument slots the
  /// body reads (0 when it reads none). Meaningful only without
  /// UnknownStackReads.
  int StackArgs = 0;
  /// Those a read at one known offset from the entry's stack pointer
  /// implies (0 when there is none): the slot holds an argument of the
  /// function whatever else the body reads, so this stands with
  /// UnknownStackReads too, where StackArgs also counts a slot some address
  /// of a range may reach.
  int ExactStackArgs = 0;
  /// The words of the incoming stack arguments the body may read.
  /// Meaningful only without UnknownStackReads.
  StackWordMask StackWordsRead = 0;
  /// The body may read incoming stack arguments that this summary cannot
  /// bound: the stack pointer is lost, a pointer into the incoming arguments
  /// escapes, or control leaves for code no summary describes.
  bool UnknownStackReads = false;
  /// Callees entered by a tail call at the entry stack pointer, imports by
  /// the stub or slot they are reached through; they read this function's
  /// incoming stack arguments as their own.
  std::set<va_t> StackTailCallees;
  /// First integer register saved for variadic arguments, else -1. Win64
  /// hands a pointer to the first home slot on as the va_list. System V
  /// saves the registers in a separate area and tests AL before saving the
  /// vectors. The spills alone do not say how many arguments a call passes.
  int VariadicFrom = -1;
  /// A System V variadic function whose prologue tests AL and, where it is
  /// not zero, saves the vector argument registers to its register save
  /// area (findRegisterSaveAreaSpills).  Those spills are not argument reads
  /// either: va_arg reads the floating arguments a caller passes there, the
  /// first AL of them, each promoted to double.  A call that loads AL with a
  /// constant passes that many (RegisterStep::VectorCount).
  bool SavesVectorArguments = false;
  /// The pushes of argument registers whose reads depend on what calls read
  /// of the stack (RegisterStep::SlotRead).
  std::vector<StackSlotArgumentRead> SlotReads;
  /// The instructions that spill an argument register to its home slot where
  /// nothing reads a byte of it before other values take the slot.
  std::vector<va_t> UnreadHomeSpills;
};

/// Summarize \p F.  A call into a function \p NoReturnTargets names as
/// never returning (a flagged call, or a tail call the LowIR contract keeps
/// unflagged) ends its path: nothing it writes reaches a caller.
/// A call whose instruction address \p FixedCallReads names reads exactly
/// those bytes (RegisterStep::FixedArguments).  A call through a
/// function-pointer variable whose address \p ArgumentSources names reads
/// what the routine it names reads (RegisterStep::ArgumentsFrom).  \p
/// StackProbes answers which calls enter a stack probe, when given.
LocalRegisterEffect localRegisterEffect(
    const BinaryImage &Img, const LowFunc &F,
    const libc::NoReturnTargetIndex *NoReturnTargets = nullptr,
    const std::map<va_t, GPRReadWidths> *FixedCallReads = nullptr,
    const std::map<va_t, va_t> *ArgumentSources = nullptr,
    const libc::StackProbeIndex *StackProbes = nullptr);

LocalRegisterEffect localRegisterEffect(
    const BinaryImage &Img, CallRegisterBodyView F,
    const libc::NoReturnTargetIndex *NoReturnTargets = nullptr,
    const std::map<va_t, GPRReadWidths> *FixedCallReads = nullptr,
    const std::map<va_t, va_t> *ArgumentSources = nullptr,
    const libc::StackProbeIndex *StackProbes = nullptr);

/// Join each run of \p Effect's steps that only read and write registers
/// (no callee, no import, no exit, no fixed arguments, no vector copy) into
/// one step with the same effect on the bytes live before it.
/// localRegisterEffect returns summaries so joined: solving them gives what
/// solving the instruction-by-instruction steps gives, over fewer steps.
void joinPlainSteps(LocalRegisterEffect &Effect);

struct CallRegisterSummaries {
  /// Families a call may change, for functions whose whole call tree is
  /// known, and whether it may return a number (kNumberResultBit).
  std::map<va_t, GPRFamilyMask> MayWrite;
  /// GPR writes over complete original bodies and their complete callees.
  /// No ABI-only preservation, vector, stack-pointer or save/restore proof.
  std::map<va_t, GPRFamilyMask> BodyMayWrite;
  /// Constants established locally on every return of a bounded call-free
  /// body. Unknown paths, exceptional roots and addresses supply no fact.
  std::map<va_t, GPRExitConstants> ExitConstants;
  /// Bytes of each family read before being written on some path from
  /// entry, including through callees.  A pass-through argument counts; a
  /// register a nested call merely receives does not.  The vector registers
  /// a call's AL counts for a callee that saves them
  /// (LocalRegisterEffect::SavesVectorArguments) are read as doubles.
  std::map<va_t, GPRReadWidths> EntryReads;
  /// Non-result/control GPR families whose incoming values no path can observe.
  /// Preserved-register exit transport still needs the caller's ABI check.
  /// Unlike argument inference, this proof treats opaque calls as reading every
  /// register and
  /// never uses a nested call's may-write mask as a definite overwrite.
  /// provesUnread() reads a mask: the bit of a vector family covers the first
  /// four bytes, and one after all families the next four.
  std::map<va_t, GPRFamilyMask> Unread;
  /// Positional arguments implied by the incoming stack slots a function
  /// reads, including through tail calls (0 when none), for functions whose
  /// stack reads are bounded, and for the imports whose counts are fixed.
  std::map<va_t, int> EntryStackArgs;
  /// Register position of the first variadic argument of each variadic
  /// function (LocalRegisterEffect::VariadicFrom).  Its callers pass the
  /// variadic arguments they set, and its definition takes the registers it
  /// spills.
  std::map<va_t, int> VariadicFrom;
};

/// Whether \p Unread, a mask of CallRegisterSummaries::Unread, covers the first
/// \p Bytes of \p Family's register: any of a general register, and of a
/// vector one those of a float or a double.
constexpr bool provesUnread(GPRFamilyMask Unread, unsigned Family,
                            unsigned Bytes) {
  GPRFamilyMask Needed = GPRFamilyMask(1) << Family;
  if (Family >= kX64VectorFamilyBase) {
    if (Bytes > sizeof(double))
      return false;
    if (Bytes > sizeof(float))
      Needed |= Needed << kX64VectorArgumentFamilies;
  }
  return (Unread & Needed) == Needed;
}

/// What debug information or the user states of the registers a call of a
/// function uses: the bytes each parameter takes of its register and the
/// result of the ones it comes back in.
struct StatedCallRegisters {
  GPRReadWidths Parameters{};
  GPRReadWidths Results{};
  /// How many arguments the function takes before the variable ones
  /// (LocalRegisterEffect::VariadicFrom, which this decides over), else -1.
  int VariadicFrom = -1;
  /// The registers that hold a variable argument where a caller passes one,
  /// which none of the function's reads asks for.
  GPRFamilyMask Variable = 0;
};

/// Solve may-write and entry-read GPR sets over \p Funcs (entry -> local
/// effect).  A callee missing from \p Funcs, or reaching an unknown effect,
/// has no may-write summary.  An unknown call is taken to clobber
/// \p VolatileFamilies.  A function that tail-calls code no summary
/// describes (an import, an indirect target, or a function without an
/// entry-read summary) has no entry-read summary either.
///
/// A call to one of \p DispatchThunks (an indirect-call dispatcher such as
/// MSVC's `_guard_dispatch_icall`, which jumps to RAX with the caller's
/// argument registers) is an indirect call whose target is unknown: it
/// clobbers \p VolatileFamilies and does not make the caller read its own
/// incoming argument registers.  The call site's arguments are the registers
/// the caller itself set.  A function in \p FixedEntryReads (a documented
/// prototype) reads exactly those bytes.  So does an import whose stub or
/// bound slot it lists: a call to the import passes them, and a tail call
/// into it forwards exactly them, while a tail call into any other import
/// leaves the caller's entry reads unknown.  Likewise an import whose stub
/// or slot \p FixedEntryStackArgs lists reads that many stack arguments, and
/// a tail call into it forwards them; a tail call into another import
/// leaves the caller's stack reads unbounded.  An import \p VariadicImports
/// lists is variadic: it reads as many stack arguments as its caller
/// passes, whatever count its fixed parameters give.
CallRegisterSummaries solveCallRegisterEffects(
    const std::map<va_t, LocalRegisterEffect> &Funcs,
    GPRFamilyMask VolatileFamilies, GPRFamilyMask ArgumentFamilies,
    const std::set<va_t> &DispatchThunks = {},
    const std::map<va_t, GPRReadWidths> &FixedEntryReads = {},
    const std::map<va_t, int> &FixedEntryStackArgs = {},
    const std::set<va_t> &VariadicImports = {});

/// Each function's local effect, by entry, where another owner keeps it (as
/// a cache of callee effects does).
using LocalRegisterEffectRefs = std::map<va_t, const LocalRegisterEffect *>;

/// The functions of \p Funcs that forward their arguments
/// (LocalRegisterEffect::ForwardsArguments, or ForwardsThrough one of
/// \p DispatchThunks) and whose body is whole: the one decision call
/// recovery follows when it passes a function's parameters through its call
/// (forwardsIndirectly) and its callers follow when they pass what they set
/// (forwarderEntryReads).
std::set<va_t> argumentForwarders(const LocalRegisterEffectRefs &Funcs,
                                  const std::set<va_t> &DispatchThunks = {});

/// What each of \p Funcs' argumentForwarders reads at entry, as the calls of
/// \p Funcs show it: the integer argument registers \p ArgumentRegisters
/// names, in order, up to the most leading ones any call sets on every way
/// into it.  A register holding the value the caller was entered with counts
/// as set where the caller reads that value itself, as its parameter.  Where
/// some call shows the routine of fixed arity
/// (RegisterStep::RunTimeVectorCount), the first register some way into any
/// of its calls leaves holding only what an earlier call left there (one of
/// \p VolatileFamilies, which a call clobbers) ends them: calls of a
/// variadic routine pass different registers.  With \p PositionalSlots each
/// argument has a position, so a stack argument lies behind every register:
/// a caller that reads one of its own (LocalRegisterEffect::ExactStackArgs)
/// holds each register it was entered with as a parameter, and a forwarder
/// that reads one takes them all. On Win64 a fixed, full-word parameter in
/// the caller's declaration also witnesses its incoming value. No such
/// evidence survives a clobber. A forwarder no call of \p Funcs reaches is
/// left out.
std::map<va_t, GPRReadWidths> forwarderEntryReads(
    const LocalRegisterEffectRefs &Funcs, Arch TheArch,
    llvm::ArrayRef<uint64_t> ArgumentRegisters, GPRFamilyMask VolatileFamilies,
    const std::set<va_t> &DispatchThunks = {}, bool PositionalSlots = false,
    const std::map<va_t, GPRReadWidths> &FixedEntryReads = {},
    const std::map<va_t, StatedCallRegisters> &Stated = {});

/// Prove unobserved incoming register families from the same register-flow
/// bodies (CallRegisterSummaries::Unread). Opaque effects, partial writes and
/// exhausted work retain the input. Argument counts and pointer-variable
/// initializer hints cannot establish this fact. What reaches the return of a
/// function of \p Stated in a register its result is not in is unobserved.
std::map<va_t, GPRFamilyMask> proveUnreadCallRegisters(
    const LocalRegisterEffectRefs &Funcs,
    const std::map<va_t, StatedCallRegisters> &Stated = {});

/// The stack arguments, as \p Layout places them, that hold a byte from
/// \p First to \p Last.  Both are offsets from the stack pointer the function
/// is entered with.
StackWordMask stackArgumentWords(const IntegerArgumentLayout &Layout,
                                 int64_t First, int64_t Last);

/// The stack arguments that neither the function at \p Entry nor code it
/// leaves for with its caller's arguments reads; none where \p Funcs cannot
/// say.  \p HandlerReads gives those the exception handlers of a function may
/// read.
StackWordMask
unreadStackWords(const LocalRegisterEffectRefs &Funcs, va_t Entry,
                 llvm::function_ref<StackWordMask(va_t)> HandlerReads);

/// Calls of \p F that hand back no pair a loop could carry in the two result
/// registers of \p A. A carried pair goes on to a further call and is used in
/// the end. Results nobody reads are common, and one that is handed on or
/// returned without a move is not to be told from them by itself. So it is no
/// pair where every path completely overwrites the low word before any read;
/// where every path overwrites one of the two before a return can hand both
/// on; or where every path does so before a further call can take both. Any
/// read of the high word speaks against the last two. \p TakesHigh tells
/// whether a call takes the high word as an argument, if that is known.
std::set<va_t> unreadPairResultSites(
    Arch A, const LowFunc &F,
    llvm::function_ref<std::optional<bool>(const LowOp &)> TakesHigh = nullptr);

/// The functions that \p F calls directly with the high word of a pair result
/// as its own caller left it: some path from the entry reaches the call without
/// a write of that register or another call.
std::set<va_t> callsHandedHighWord(Arch A, const LowFunc &F);

/// Incoming x0-x7 never observed by a complete AAPCS64 void function.
/// The caller must establish the void result independently of this proof.
/// Optional direct-call input masks restrict observations, never writes.
/// Only an independently established callee body in Callees can also prove
/// an unconditional overwrite. Its observations take precedence over a mask.
GPRFamilyMask unreadAArch64VoidArguments(
    const BinaryImage &Image, const LowFunc &Body,
    const std::map<va_t, GPRFamilyMask> *FixedInputs = nullptr,
    LocalRegisterEffectRefs Callees = {});

/// Solve the same observation proof for a group of known void functions.
/// Keep only their register effects: omitted LowFuncs can be short-lived.
class AArch64VoidArgumentProof {
  std::map<va_t, LocalRegisterEffect> Effects;

public:
  const LocalRegisterEffect *add(const BinaryImage &Image, const LowFunc &Body);
  bool empty() const { return Effects.empty(); }
  std::map<va_t, GPRFamilyMask>
  unread(const std::map<va_t, GPRFamilyMask> &FixedInputs) const;
};

/// Prove argument registers unread across direct calls with independently
/// established input masks. Include implicit X0/X1 result reads at exits.
/// Unknown calls observe all live registers. A fixed mask does not clobber.
GPRFamilyMask
unreadAArch64Arguments(const BinaryImage &Image, const LowFunc &Body,
                       const std::map<va_t, GPRFamilyMask> &FixedInputs);

/// As above, over effects \p Funcs points at.  \p Stated holds what is stated
/// of functions with a body, each of which takes its parameters whatever that
/// body reads.  Their calls pass them by the same statement, but a compiler
/// that saw the body leaves out the setup of one it never reads
/// (CallRegisterSummaries::Unread): a caller that sets no such argument is not
/// taken to read a parameter of its own for it.
CallRegisterSummaries solveCallRegisterEffects(
    const LocalRegisterEffectRefs &Funcs, GPRFamilyMask VolatileFamilies,
    GPRFamilyMask ArgumentFamilies, const std::set<va_t> &DispatchThunks = {},
    const std::map<va_t, GPRReadWidths> &FixedEntryReads = {},
    const std::map<va_t, int> &FixedEntryStackArgs = {},
    const std::set<va_t> &VariadicImports = {},
    const std::map<va_t, StatedCallRegisters> &Stated = {});

} // namespace neverd

#endif // NEVERD_IR_LOW_CALLREGISTEREFFECTS_H

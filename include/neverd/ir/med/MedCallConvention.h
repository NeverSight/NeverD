//===- MedCallConvention.h - Per-convention call argument rules -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The facts of each calling convention that call-argument recovery relies
/// on: how a direct callee's entry-read summary, an indirect-call dispatcher
/// or the setup writes before an indirect call become register arguments,
/// and where the arguments a call passes live.  Each convention is one table
/// entry defined in its own file (MedCallConventionWin64.cpp,
/// MedCallConventionSysV.cpp, ...); generic recovery asks only for the entry
/// that matches the target and tests the facts it needs, so supporting
/// another convention adds a file and a registry line.
///
/// The argument registers themselves are TargetRegInfo::integerParamRegs()
/// of the convention's format.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_MEDCALLCONVENTION_H
#define NEVERD_IR_MED_MEDCALLCONVENTION_H

#include "neverd/Common.h"
#include "neverd/ir/IntegerCallArguments.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/med/MedIR.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringRef.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>

namespace neverd {

struct CallArgumentConvention {
  Arch TheArch = Arch::Unknown;
  /// The image format, or Unknown for every format of the architecture.
  BinaryFormat Format = BinaryFormat::Unknown;
  /// A call to a summarized direct callee passes the argument registers the
  /// callee reads at entry (LowToMed publishes them as the CALL's inputs).
  bool RegisterArgumentsFromCalleeSummary = false;
  /// So does it the vector argument registers the callee reads: each
  /// floating argument takes the next vector register after the integer
  /// ones, or with PositionalArgumentSlots its own slot's vector register.
  bool VectorArgumentsFromCalleeSummary = false;
  /// An import whose libc prototype is fixed reads exactly its argument
  /// registers, and with StackArgumentSummary its stack arguments, so its
  /// stub and the slot the loader binds have that summary, and an indirect
  /// call through the slot passes them as a call to the stub does.
  bool ImportArgumentsFromPrototype = false;
  /// The callee's entry-read summary is not its parameter list, so the call
  /// passes no summarized arguments (a System V variadic prologue spills
  /// every argument register to its save area).  Null when every summary is.
  bool (*SummaryListsNoParameters)(const GPRReadWidths &Reads) = nullptr;
  /// The register whose low byte a call to a variadic function loads with
  /// the number of vector registers it passes, at most (System V x86-64's
  /// AL).  Unset where the convention passes no such count.
  std::optional<uint64_t> VariadicVectorCountRegister;
  /// A call to an indirect-call dispatcher (Control Flow Guard) calls the
  /// function in this register with the argument registers set on every path
  /// to the call.  Empty when the convention has no such dispatcher.
  std::optional<uint64_t> DispatcherTargetRegister;
  /// A variadic callee's summary names the position of its first variadic
  /// argument (Win64 home-slot spills), and the call also passes the argument
  /// registers set on every path from there.
  bool VariadicFromSummary = false;
  /// A variadic C library import reads its fixed parameters in their
  /// argument registers, and the variadic arguments a call passes follow
  /// them there: its summary is its fixed parameters, and a call also passes
  /// the argument registers set on every path after them (`openat(dirfd,
  /// path, flags, mode)`).  Where variadic arguments go on the stack, the
  /// fixed ones alone say nothing about them.
  bool VariadicImportArgumentsInRegisters = false;
  /// The incoming stack-argument summary counts this convention's positions.
  bool StackArgumentSummary = false;
  /// An integer register that carries no argument and that a call need not
  /// preserve holds no defined value at entry (RAX beyond a variadic
  /// callee's AL, R10, R11), so a store of that incoming value before a call
  /// passes nothing: an alignment `push rax` is no stack argument.
  bool UndefinedIncomingScratchRegisters = false;
  /// An indirect call whose own block sets no argument register takes the
  /// consecutive setup writes of the block before it, as IDA does.
  bool IndirectCallsTakePrecedingSetup = false;
  /// Every argument takes the next position whatever its class: register
  /// position K is the Kth integer or the Kth vector argument register, and
  /// the stack positions follow all the register ones.
  bool PositionalArgumentSlots = false;
  /// The vector register families, from XMM0, that a call may pass or
  /// clobber (CallRegisterEffects.h tracks kX64VectorArgumentFamilies of
  /// them); zero where every tracked family may.  Win64 preserves XMM6 and
  /// up, so a callee reads those only to save them: such a read is no
  /// argument.
  unsigned VolatileVectorFamilies = 0;
  /// The caller reserves its outgoing argument area once, with a home slot
  /// for each register position.  A stack argument is a store at a fixed
  /// offset from the stack pointer anywhere before the call, also at a fixed
  /// offset from the entry stack pointer, and the callee may read every slot
  /// below the last one passed.
  bool ReservedOutgoingArea = false;
  /// Only a directly called function of the image takes register arguments
  /// (the compiler's regparm convention for internal functions).  An
  /// imported or indirectly called function takes every argument on the
  /// stack, so a parameter register live at such a call is scratch.
  bool RegparmOnlyForInternalCalls = false;
  /// Whether an import of \p Img may still take register arguments where
  /// RegparmOnlyForInternalCalls holds (a Windows __fastcall routine takes
  /// ECX and EDX).  Null where none may: a parameter register live at a call
  /// to an import is then scratch, whatever the import's signature.
  bool (*ImportsMayTakeRegisterArguments)(const BinaryImage &Img) = nullptr;
  /// The first stack argument directly follows the last register argument
  /// the call uses, rather than every register position.
  bool StackArgumentsFollowUsedRegisters = false;
  /// Every variadic argument is passed on the stack, right after the fixed
  /// arguments, even while argument registers remain.
  bool VariadicArgumentsOnStack = false;
  /// A 64-bit argument takes an even-odd register pair or an 8-byte aligned
  /// stack slot, so the 4-byte lane before it can be unused padding.
  bool PairAlignedWideArguments = false;
  /// A variadic function takes every argument, fixed or variadic, on the
  /// stack: it has no register save area, and its named parameters are all
  /// stack parameters.
  bool StackOnlyVariadicCallees = false;
  /// A function's register parameters are the argument registers whose
  /// incoming bytes it reads: those its entry-read summary lists when it has
  /// one, since every caller passes exactly those, else those whose incoming
  /// value reaches a use (a call to a summarized callee reads its arguments).
  bool ParametersFromIncomingReads = false;
  /// An inferred integer parameter retains its whole register carrier. Reading
  /// only low bytes does not prove the caller supplies the extension required
  /// by a narrow source parameter. Declared source types are handled
  /// separately.
  bool IntegerParametersUseFullRegisters = false;
  /// Register arguments fill the argument registers in order with no gap
  /// (regparm), so a live register after an unread one is not an argument.
  bool RegisterArgumentsFillInOrder = false;
  /// Another order of integer argument registers, beside the format's, an
  /// image's internal functions may take their arguments in: GCC gives a
  /// local i386 function regparm (EAX, EDX, ECX), where Clang gives it
  /// fastcall (ECX, EDX).  A function that reads at entry a register of this
  /// order alone takes its arguments in this order, and its callers pass
  /// them so.
  llvm::ArrayRef<uint64_t> AlternateRegisterOrder;
  /// Whether an external routine of \p Img takes its floating-point
  /// arguments in the integer argument registers, as the base AAPCS (ARM
  /// softfp) passes them, rather than in the floating-point registers the
  /// image's own functions may use.  Null where it never does.
  bool (*ExternalFloatsInCoreRegisters)(const BinaryImage &Img) = nullptr;
  /// The argument count a platform prototype gives a named function (the
  /// WDK's, for Windows kernel routines), or nullopt.
  std::optional<size_t> (*PrototypeArgCount)(llvm::StringRef Name) = nullptr;
  /// The complete integer operands such a platform prototype gives a named
  /// function, each with the width it declares, its stack operands included;
  /// nullopt where no complete contract is available.  The operands bind
  /// before SSA, as a parsed declaration's do (importPrototypeArguments).
  std::optional<FixedIntegerCallArguments> (*PrototypeIntegerArguments)(
      llvm::StringRef Name) = nullptr;
  /// No callee summary gives a call its arguments: the HighIR route
  /// recovers them, and the parameters a forwarder passes straight through,
  /// from the setup each caller writes before its calls, as the LLVM route
  /// does for every convention (recoverModuleCallAbi).
  bool ArgumentsFromCallSetup = false;
  /// A function-pointer value spilled to the caller's frame is still there
  /// after a call to a leaf function whose writes all stay below its own
  /// entry stack pointer, so an indirect call's target can be followed
  /// through that spill (findFrameLocalLeafCallees).
  bool TargetSpillsSurviveLeafCalls = false;
  /// A printf-family call whose format is a constant string passes the
  /// arguments its conversions name, in source order and in the carriers
  /// of this convention (FormattedCall). Win64 binds integer and pointer
  /// values only, using its shared positional slots.
  bool FormattedCallArguments = false;
  /// A call returns one register value at most (a scalar, a larger record
  /// through caller-owned memory): a volatile register read after a call is
  /// no second word of its result (modelCallStructReturn), unless a routine
  /// of the module writes it on every return (recoverSingleRegisterPairs).
  bool SingleRegisterReturns = false;
  /// Whether an indirect call to a function of \p Prototype passes and
  /// returns each value as a call through a pointer to that C type does: the
  /// declaration names the platform's C convention, and the convention
  /// carries its result and each parameter as one scalar.  \p Prototype's
  /// return and parameters are the call's carriers, with no hidden result.
  /// Null where an indirect call keeps an unprototyped callee.
  bool (*ScalarPrototypeCall)(const NdType &Prototype) = nullptr;
  /// The caller pushes its stack arguments one by one, so the call that
  /// computes one of them can stand between two pushes.  What was pushed
  /// before it outlives it, but for the words it takes itself
  /// (PushedCallWords).
  bool ArgumentsPushed = false;
};

/// The calling convention MedIR records for code of \p A in a \p F image, or
/// nullopt where it leaves the function's convention as detected later
/// (i386 cdecl).
std::optional<CallingConv> callingConventionOf(Arch A, BinaryFormat F);

/// The convention of code for \p A in a \p F image, or nullptr when NeverD
/// has no entry for it.  An entry for that exact format wins over one for
/// every format of the architecture.
const CallArgumentConvention *callArgumentConvention(Arch A, BinaryFormat F);

/// A variadic register save area with an independent vector count. Its
/// entry reads omit spills, so they cannot bound the call's arguments.
/// A convention with home slots instead keeps its existing fixed prefix.
inline bool
hasVariadicRegisterSaveArea(const CallArgumentConvention &Convention,
                            const std::map<va_t, int> *VariadicFrom,
                            va_t Entry) {
  return Convention.VariadicVectorCountRegister && VariadicFrom &&
         VariadicFrom->count(Entry);
}

/// Whether the call-graph summary \p Reads of a function lists no parameters
/// under \p Convention (CallArgumentConvention::SummaryListsNoParameters).
/// A summary of Go code that takes its arguments in Go's registers
/// (usesGoRegisterArguments, \p GoRegisterArguments) always lists them: Go
/// has no C variadic functions, and a one-byte RAX read is a `bool` argument,
/// not a variadic prologue's vector count.
bool summaryListsNoParameters(const CallArgumentConvention &Convention,
                              const GPRReadWidths &Reads,
                              bool GoRegisterArguments);

/// Whether a recovered parameter covers every incoming byte of \p V.
/// An internal convention can pass an argument in a normally saved register;
/// forwarding that value on the stack is not merely saving it for restoration.
inline bool isIncomingRegisterParameter(const MedFunc *Func, const MedVar &V) {
  if (!Func || V.Kind != MedVar::Reg || V.SSAVer != 0 || !V.Size)
    return false;
  for (const MedVar &P : Func->Params)
    if (P.RegOff != kNoParamReg && P.RegOff <= V.RegOff && P.Size >= V.Size &&
        V.RegOff - P.RegOff <= static_cast<uint64_t>(P.Size - V.Size))
      return true;
  return false;
}

/// Whether \p V, stored to the stack, is a prologue's save of a register's
/// incoming value: that of a register the convention of a \p Format image
/// has a callee keep, such as RSI, RDI and XMM6-XMM15 on Windows x64
/// (`movaps [rsp+20h], xmm6`), or the return address the link register holds
/// (`push {r11, lr}`, `stp x29, x30`).  A recovered parameter passed on in
/// such a register remains an argument, and so does a value \p Func puts
/// there: MedSSA numbers a register's first write zero where no value enters
/// in it, as in a function that never returns and saves nothing.
bool isIncomingRegisterSave(const TargetRegInfo &TRI, BinaryFormat Format,
                            const MedVar &V, const MedFunc *Func = nullptr);

/// The incoming value of a scratch register that carries no argument is
/// undefined where the convention says so: storing it, as an alignment
/// `push rax` does, passes nothing and defines no byte (call-argument
/// recovery and HighIR dead-store elimination apply the same rule).  Only a
/// general-purpose register qualifies; vector argument registers keep their
/// values.  The incoming value is version 0 of the register, which no
/// renaming made a local: HighIR's renamed locals are version 0 as well.
/// The version alone does not make it one: MedSSA numbers a register's first
/// write zero where no value enters in it, which may be a call's result
/// (holdsUndefinedIncomingScratch).
inline bool isUndefinedIncomingScratch(const TargetRegInfo &TRI, Arch TheArch,
                                       const CallArgumentConvention *Convention,
                                       llvm::ArrayRef<uint64_t> ArgRegs,
                                       const MedVar &V) {
  if (!Convention || !Convention->UndefinedIncomingScratchRegisters ||
      V.Kind != MedVar::Reg || V.SSAVer != 0 || V.RenameTag >= 0 ||
      TRI.isStackPointer(V.RegOff) || TRI.isCalleeSaveReg(V.RegOff) ||
      TRI.isLinkRegister(V.RegOff) || TRI.isPlatformRegister(V.RegOff))
    return false;
  const std::optional<unsigned> Family = gprFamilyOf(TheArch, V.RegOff);
  return Family && llvm::none_of(ArgRegs, [&](uint64_t Reg) {
           return gprFamilyOf(TheArch, Reg) == Family;
         });
}

/// Whether \p V, a value \p Func stores before one of its calls, is only a
/// scratch register's undefined incoming value (isUndefinedIncomingScratch
/// under the convention of \p TheArch code in a \p Format image): no
/// operation, join or call clobber of \p Func defines it, as MedSSA numbers a
/// register's first write zero where no value enters in it, and \p Func takes
/// no parameter in that register.  The stack slot it fills, as an alignment
/// `push rax` fills one, passes the call nothing.
bool holdsUndefinedIncomingScratch(const MedFunc &Func, Arch TheArch,
                                   BinaryFormat Format, const MedVar &V);

} // namespace neverd

#endif // NEVERD_IR_MED_MEDCALLCONVENTION_H

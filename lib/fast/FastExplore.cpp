//===- FastExplore.cpp - Function exploration for the fast route ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The fast route's walk over one function's instructions.
///
//===----------------------------------------------------------------------===//

#include "FastExplore.h"

#include "FastKeys.h"
#include "FastOperation.h"
#include "FastRegisters.h"
#include "PowerPC/FastPowerPCLinkage.h"
#include "X86/FastX86Gaps.h"

#include "neverd/decode/InstructionRelocations.h"
#include "neverd/fast/Limits.h"
#include "neverd/ir/NdOps.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/ARMInterworking.h"
#include "neverd/ir/low/InternalNoReturn.h"
#include "neverd/ir/low/LowNoReturn.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/libc/NoReturnLoadedTarget.h"
#include "neverd/lift/ARM/ARMRegs.h"
#include "neverd/lift/X86/X86HypercallEncoding.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/HybridTransfer.h"
#include "neverd/loader/COFF/X64UnwindFrame.h"
#include "neverd/loader/DirectBranch.h"
#include "neverd/loader/ExceptionEntryPoints.h"
#include "neverd/loader/ExecutableCodeOwnerIndex.h"
#include "neverd/loader/LanguageEHRegistration.h"
#include "neverd/loader/ReadOnlyBytes.h"
#include "neverd/loader/X86LinuxPatchSites.h"
#include "neverd/support/ProloguePatterns.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <memory>
#include <span>
#include <tuple>
#include <type_traits>

using namespace neverd;
using namespace neverd::fast;

namespace {

std::string hex(va_t Address) { return "0x" + llvm::utohexstr(Address); }

/// A second entry in a store's literal can itself start a store. Check
/// exactly one instruction on each path. Their trailing literal must occupy
/// the same bytes and both paths must rejoin before the next boundary.
/// Keep the current instruction's borrowed decoder storage intact.
bool sharedStoreEnd(const BinaryImage &Image, const uint8_t *Code, va_t Cur,
                    va_t Alternate, va_t Next, va_t End, size_t &ChecksLeft,
                    size_t *Budget) {
  if (!ChecksLeft || (Budget && !*Budget) || Next >= End ||
      Image.IsRelocatable || Image.HybridMachine ||
      !Image.HybridCodeRanges.empty())
    return false;
  --ChecksLeft;
  Decoder Check;
  if (!Check.init(Image) || !Check.hasUniformX86Mode())
    return false;
  auto Read = [&](va_t At, va_t &Fallthrough) -> unsigned {
    if (Budget) {
      if (!*Budget)
        return 0;
      --*Budget;
    }
    DecodedInsn DI;
    const int Size = Check.decodeOne(Code + (At - Cur),
                                     static_cast<size_t>(End - At), At, DI);
    if (Size <= 0 || static_cast<va_t>(Size) >= End - At)
      return 0;
    Fallthrough = At + Size;
    return x64StoreImmediateBytes(DI);
  };
  va_t Join = 0, Other = 0;
  const unsigned Width = Read(Next, Join);
  if (!Width || Read(Alternate, Other) != Width || Other != Join)
    return false;
  // Only two consecutive x86 instructions are covered here.
  const auto Extent = static_cast<uint32_t>(Join - Cur);
  return !Image.hasUnappliedCodeRelocation(Cur, Extent) &&
         readImmutableCodeBytes(Image, Cur, Extent).has_value();
}

/// Quote the decoder's view of the file without emitting executable bytes.
/// An instruction can have a known extent even when its path ends here.
std::string fileInstruction(const DecodedInsn &DI, const std::string &Why) {
  std::string Text = "// File decodes as ";
  Text += DI.Raw->mnemonic;
  if (*DI.Raw->op_str) {
    Text += " ";
    Text += DI.Raw->op_str;
  }
  return Text + ". Incomplete path, " + Why + ".";
}

/// For each state of the flags at [\p FlagBegin, \p FlagEnd) of the
/// register file, no more than four of them, whether \p Condition holds
/// once \p Guard has run: bit K is the answer where flag F is bit F of K.
/// Nothing where the operations compute it from anything but the flags.
std::optional<uint16_t> flagTable(llvm::ArrayRef<LowOp> Guard,
                                  const NdVar &Condition, uint64_t FlagBegin,
                                  uint64_t FlagEnd) {
  const uint64_t Flags = FlagEnd - FlagBegin;
  if (Flags == 0 || Flags > 4)
    return std::nullopt;
  uint16_t Table = 0;
  llvm::SmallVector<std::pair<uint64_t, bool>, 8> Temps;
  for (unsigned State = 0; State < (1u << Flags); ++State) {
    Temps.clear();
    bool Known = true;
    const auto Read = [&](const NdVar &Var) {
      if (Var.isConst())
        return Var.Offset != 0;
      if (Var.isReg() && Var.Size == 1 && Var.Offset >= FlagBegin &&
          Var.Offset < FlagEnd)
        return ((State >> (Var.Offset - FlagBegin)) & 1) != 0;
      if (Var.isTemp())
        for (const auto &[Offset, Value] : llvm::reverse(Temps))
          if (Offset == Var.Offset)
            return Value;
      Known = false;
      return false;
    };
    for (const LowOp &Op : Guard) {
      // What is no truth value the condition does not read; if it does,
      // the read finds nothing.
      if (!Op.Output.isTemp() || Op.Output.Size != 1)
        continue;
      bool Value = false;
      switch (Op.Opcode) {
      case NdOp::COPY:
        Value = Read(Op.Inputs[0]);
        break;
      case NdOp::BOOL_NOT:
        Value = !Read(Op.Inputs[0]);
        break;
      case NdOp::BOOL_AND:
        Value = Read(Op.Inputs[0]) & Read(Op.Inputs[1]);
        break;
      case NdOp::BOOL_OR:
        Value = Read(Op.Inputs[0]) | Read(Op.Inputs[1]);
        break;
      case NdOp::BOOL_XOR:
      case NdOp::INT_NOTEQUAL:
        Value = Read(Op.Inputs[0]) != Read(Op.Inputs[1]);
        break;
      case NdOp::INT_EQUAL:
        Value = Read(Op.Inputs[0]) == Read(Op.Inputs[1]);
        break;
      default:
        continue;
      }
      if (!Known)
        return std::nullopt;
      Temps.emplace_back(Op.Output.Offset, Value);
    }
    const bool Holds = Read(Condition);
    if (!Known)
      return std::nullopt;
    Table |= uint16_t(Holds) << State;
  }
  return Table;
}

/// What \p Condition holds once \p Guard has run, where that does not
/// depend on any register or on memory: an instruction whose condition is
/// written with constants, as a call that always links is, has one answer.
std::optional<bool> fixedCondition(llvm::ArrayRef<LowOp> Guard,
                                   const NdVar &Condition) {
  llvm::SmallVector<std::pair<uint64_t, uint64_t>, 8> Temps;
  const auto Read = [&](const NdVar &Var) -> std::optional<uint64_t> {
    const uint64_t Mask =
        Var.Size >= 8 ? ~uint64_t(0) : (uint64_t(1) << (Var.Size * 8)) - 1;
    if (Var.isConst())
      return Var.Offset & Mask;
    if (Var.isTemp())
      for (const auto &[Offset, Value] : llvm::reverse(Temps))
        if (Offset == Var.Offset)
          return Value & Mask;
    return std::nullopt;
  };
  const auto Signed = [](uint64_t Value, unsigned Size) {
    const unsigned Shift = 64 - 8 * std::min(Size, 8u);
    return static_cast<int64_t>(Value << Shift) >> Shift;
  };
  for (const LowOp &Op : Guard) {
    if (!Op.Output.isTemp())
      continue;
    // What it computes, where every operand is known; otherwise the value
    // an earlier operation gave the same place is no longer there.
    std::optional<uint64_t> Value;
    const std::optional<uint64_t> A =
        Op.NumInputs >= 1 ? Read(Op.Inputs[0]) : std::nullopt;
    const std::optional<uint64_t> B =
        Op.NumInputs >= 2 ? Read(Op.Inputs[1]) : std::nullopt;
    const unsigned Size = Op.NumInputs >= 1 ? Op.Inputs[0].Size : 0;
    switch (Op.Opcode) {
    case NdOp::COPY:
      Value = A;
      break;
    case NdOp::BOOL_NOT:
      if (A)
        Value = !*A;
      break;
    case NdOp::BOOL_AND:
      if (A && B)
        Value = *A && *B;
      break;
    case NdOp::BOOL_OR:
      if (A && B)
        Value = *A || *B;
      break;
    case NdOp::BOOL_XOR:
    case NdOp::INT_NOTEQUAL:
      if (A && B)
        Value = *A != *B;
      break;
    case NdOp::INT_EQUAL:
      if (A && B)
        Value = *A == *B;
      break;
    case NdOp::INT_LESS:
      if (A && B)
        Value = *A < *B;
      break;
    case NdOp::INT_LESSEQUAL:
      if (A && B)
        Value = *A <= *B;
      break;
    case NdOp::INT_SLESS:
      if (A && B)
        Value = Signed(*A, Size) < Signed(*B, Size);
      break;
    case NdOp::INT_SLESSEQUAL:
      if (A && B)
        Value = Signed(*A, Size) <= Signed(*B, Size);
      break;
    default:
      break;
    }
    llvm::erase_if(Temps, [&](const auto &Known) {
      return Known.first == Op.Output.Offset;
    });
    if (Value)
      Temps.emplace_back(Op.Output.Offset, *Value);
  }
  if (const std::optional<uint64_t> Holds = Read(Condition);
      Holds && !Condition.isConst())
    return *Holds != 0;
  return std::nullopt;
}

} // namespace

FunctionExplorer::FunctionExplorer(const BinaryImage &Image,
                                   llvm::ArrayRef<va_t> SortedEntries,
                                   const ExecutableCodeOwnerIndex &Owners,
                                   const libc::NoReturnTargetIndex &NoReturn)
    : Image(Image), Entries(SortedEntries), Owners(Owners), NoReturn(NoReturn),
      Ready(initDecoder()) {}

bool FunctionExplorer::initDecoder() {
  // The route keeps a floating register in one cell of eight bytes, as FR=1
  // has it, and reads FPXX code so, which means the same under either mode.
  Dec.setMIPSFPXXAsFR1(true);
  // The register model of an early MIPS processor checks what depends on its
  // timing (RegisterModel::SettleGraph).
  Dec.readsWholeFunctions();
  return Dec.init(Image);
}

bool FunctionExplorer::startsAnotherFunction(va_t Address) {
  if (Address == Current)
    return false;
  // x64 code of a hybrid image that jumps into its ARM64EC code goes on in
  // a function of the image's other view, as an x64 thunk does.
  if (coff_loader::entersARM64EC(Image, Address))
    return true;
  if ((Address > Current && Address < NextEntry) ||
      !std::binary_search(Entries.begin(), Entries.end(), Address))
    return !ImportStubs.empty() && Address >= ImportStubs.front() &&
           Address <= ImportStubs.back() &&
           std::binary_search(ImportStubs.begin(), ImportStubs.end(), Address);
  return separateEntry(Address);
}

bool FunctionExplorer::separateEntry(va_t Address) {
  if (Address == Current ||
      std::binary_search(CurrentExceptionEntries->begin(),
                         CurrentExceptionEntries->end(), Address))
    return false;
  const auto [Owned, New] = OwnedParts.try_emplace(Address, false);
  if (New)
    Owned->second =
        isExplicitlyOwnedFunctionFragment(Image, Current, Address, &Owners);
  return !Owned->second;
}

va_t FunctionExplorer::boundaryFrom(const va_t *Next) {
  for (; Next != Entries.end(); ++Next)
    if (separateEntry(*Next))
      return *Next;
  return InvalidVA;
}

bool FunctionExplorer::enterCode(va_t Address) {
  if (Address >= CodeBegin && Address < CodeEnd)
    return true;
  CodeBegin = CodeEnd = 0;
  if (!Image.hasExecutableCodeOwnerAt(Address, &Owners))
    return false;
  const Segment *Seg = Image.getSegmentFor(Address);
  if (!Seg || Address - Seg->VA >= Seg->Data.size())
    return false;
  CodeBytes = Seg->Data.data();
  CodeBase = Seg->VA;
  CodeLimit = Seg->VA + Seg->Data.size();
  CodeBegin = Address;
  CodeEnd = Address + 1;
  // The section or section-less segment that holds a code address is code
  // throughout, but for the data islands a Mach-O image declares inside it;
  // an address that is code for another reason speaks only for itself.
  if (Image.MachODataInCode.empty() && Image.isCodeAddress(Address))
    if (const std::optional<va_t> End = Image.mappedObjectOwnerEnd(Address);
        End && *End > Address)
      CodeEnd = *End;
  return true;
}

bool FunctionExplorer::neverReturnsFrom(va_t Target, bool BoundModuleImport) {
  if (!isAddressKey(Target))
    return false;
  // The import may be noreturn only under a particular binding. Until the
  // evaluator proves it at this call, the walk must keep the fallthrough.
  if (!BoundModuleImport && descriptorImportTOC(Image, Target))
    return false;
  if (NoReturnReads)
    NoReturnReads->insert(Target);
  const auto FromImage = [&] { return neverReturnsByImage(Target); };
  if (SharedReturns) {
    const auto It = SharedReturns->Index.find(Target);
    if (It != SharedReturns->Index.end()) {
      if (AlsoNeverReturn && AlsoNeverReturn->contains(Target))
        return true;
      // No other data is published with the answer. Concurrent first
      // queries compute the same result from the immutable image.
      auto &Slot = SharedReturns->Answers[It->second];
      const auto Known = Slot.load(std::memory_order_relaxed);
      if (Known != ReturnCache::Unknown)
        return Known == ReturnCache::Never;
      const bool Never = FromImage();
      Slot.store(Never ? ReturnCache::Never : ReturnCache::Unproved,
                 std::memory_order_relaxed);
      return Never;
    }
  }
  const auto [Answer, New] = NoReturnTargets.try_emplace(Target, false);
  if (New)
    Answer->second =
        FromImage() || (AlsoNeverReturn && AlsoNeverReturn->contains(Target));
  return Answer->second;
}

bool FunctionExplorer::neverReturnsByImage(va_t Target) {
  bool Never = NoReturn.contains(Image, Target);
  // A stub paired with its slot by its jump calls what the slot holds:
  // the routine the slot's name binds it to, whichever module defines it.
  if (!Never && StubSlots)
    if (const auto Slot = StubSlots->find(Target); Slot != StubSlots->end())
      Never = (NeverReturningStubs && NeverReturningStubs->count(Target)) ||
              neverReturnsThrough(Slot->second);
  return Never;
}

bool FunctionExplorer::fillerAt(va_t Address,
                                std::optional<InstructionMode> Mode,
                                bool UpToKnown) {
  const Segment *Seg = Image.getSegmentFor(Address);
  if (!Seg || Address < Seg->VA || Address - Seg->VA >= Seg->Data.size())
    return true;
  const uint8_t *Bytes = Seg->Data.data() + (Address - Seg->VA);
  const size_t Available = Seg->Data.size() - (Address - Seg->VA);
  const size_t Window = std::min<size_t>(
      Available, neverd::limits::kMaxAlignmentPaddingBytes + 1);
  // GCC and Clang align the next function with no-ops where MSVC pads with
  // traps, and a linker fills the rest of a section with zeros; the same
  // no-ops before code of this function run on into it. Up to another
  // function, the end of the code, a trap, bytes the image says are no code
  // or as many zeros as a word, which no compiler writes as instructions,
  // they are filler. Bytes the architecture promises to trap on are what a
  // compiler puts after a call it knows does not come back.
  size_t Skipped = 0, Zeros = 0;
  while (Skipped < Window) {
    const va_t At = Address + Skipped;
    if ((UpToKnown && Skipped != 0 &&
         (startsAnotherFunction(At) || seen(At))) ||
        isTrapPaddingByte(Image.Arch, Bytes[Skipped]) ||
        !Image.instructionModeAt(At, Mode))
      return true;
    size_t Length =
        alignmentNopLength(Image.Arch, Bytes + Skipped, Window - Skipped,
                           Mode.value_or(InstructionMode::Default));
    if (Length == 0) {
      if (Bytes[Skipped] != 0)
        return false;
      if (++Zeros == sizeof(uint32_t))
        return true;
      Length = 1;
    }
    Skipped += Length;
    if (Skipped == Available)
      return true;
  }
  return false;
}

bool FunctionExplorer::inLiteral(va_t At) const {
  return llvm::any_of(Literals, [&](const std::pair<va_t, va_t> &Read) {
    return Read.first <= At && At < Read.second;
  });
}

bool FunctionExplorer::literalAt(va_t Cur, InstructionMode Mode) const {
  if (Literals.empty())
    return false;
  if (inLiteral(Cur))
    return true;
  const va_t Word = llvm::alignTo(Cur, 4);
  if (Word == Cur || !inLiteral(Word) || Cur < CodeBase || Word > CodeLimit)
    return false;
  // Zero bytes, or the instruction a toolchain aligns with.
  const llvm::ArrayRef<uint8_t> Gap(CodeBytes + (Cur - CodeBase),
                                    static_cast<size_t>(Word - Cur));
  return llvm::all_of(Gap, [](uint8_t Byte) { return Byte == 0; }) ||
         alignmentNopLength(Image.Arch, Gap.data(), Gap.size(), Mode) ==
             Gap.size();
}

bool FunctionExplorer::followInferredEnds(ExploredFunction &Function) {
  // A call that only a finding of this route says never returns, where the
  // compiler went on to code after it: no path of the function comes to
  // that code, now that its computed jumps are known, no other function
  // starts there, and it is neither filler nor data the function reads.
  // The compiler took the call to return, as the source has it, and the
  // code is the source's own; the call goes on to it.
  bool Followed = false;
  if (!FollowsInferredEnds || !Function.Refusal.empty())
    InferredEnds.clear();
  std::unique_ptr<InternalNoReturnIndex> GBAProofs;
  for (const InferredEnd &End : InferredEnds) {
    // Linux can place the alternate instructions for earlier sites
    // immediately after the call. They execute at those sites and are
    // not evidence that this call has a continuation.
    if (seen(End.Next) || startsAnotherFunction(End.Next) ||
        (Image.AArch64LinuxKernel &&
         Image.AArch64LinuxKernel->isReplacementStorage(End.Next)) ||
        !enterCode(End.Next) ||
        literalAt(End.Next, End.Mode.value_or(InstructionMode::Default)) ||
        fillerAt(End.Next, End.Mode, /*UpToKnown=*/true))
      continue;
    const uint32_t Index = Function.indexOf(End.Call);
    if (Index == UINT32_MAX)
      continue;
    ExploredInstruction &Call = Function.Instructions[Index];
    if (!Call.Calls || !Call.CallNeverReturns ||
        neverReturnsByImage(Call.Target))
      continue;
    // Cartridge code can leave instructions after a call to a BIOS reset
    // wrapper. Keep that path closed when the shared CFG prover establishes
    // that no path through the callee can return to those instructions.
    if (Image.ARMGameBoyAdvance) {
      if (!GBAProofs)
        GBAProofs = std::make_unique<InternalNoReturnIndex>(
            Image, &Image.ARMVeneerTargets, &NoReturn, nullptr, &Owners);
      if (GBAProofs->neverReturns(Call.Target, 0))
        continue;
    }
    Call.CallNeverReturns = false;
    Function.FollowedCalls.push_back(End.Call);
    Pending.push_back({End.Next, End.Mode});
    Followed = true;
  }
  InferredEnds.clear();
  if (Followed)
    walk(Function);
  return Followed;
}

bool FunctionExplorer::neverReturnsThrough(va_t Slot) {
  if (!isAddressKey(Slot))
    return false;
  const auto [Answer, New] = NoReturnSlots.try_emplace(Slot, false);
  if (New)
    Answer->second = libc::isNoReturnLoadedTarget(Image, Slot, &NoReturn);
  return Answer->second;
}

namespace {

/// Whether only calls raise into the landing pads of a function whose
/// personality routine is \p Personality: its compilers make no other
/// instruction a place an exception starts.
bool raisesFromCallsOnly(ExceptionPersonality Personality) {
  switch (Personality) {
  case ExceptionPersonality::GxxPersonalityV0:
  case ExceptionPersonality::GxxPersonalitySEH0:
  case ExceptionPersonality::GxxPersonalitySJ0:
  case ExceptionPersonality::GccPersonalityV0:
  case ExceptionPersonality::GccPersonalitySEH0:
  case ExceptionPersonality::GccPersonalitySJ0:
  case ExceptionPersonality::ObjCPersonalityV0:
  case ExceptionPersonality::GnuObjCPersonalityV0:
  case ExceptionPersonality::GnuObjCPersonalitySEH0:
  case ExceptionPersonality::GnuObjCPersonalitySJ0:
  case ExceptionPersonality::GNUstepObjCPersonalityV0:
  case ExceptionPersonality::GNUstepObjCXXPersonalityV0:
  case ExceptionPersonality::RustEhPersonality:
    return true;
  default:
    return false;
  }
}

} // namespace

void FunctionExplorer::begin(const ExploredFunction &Function) {
  // The walk before this one stopped among instructions the decoder was
  // still reading in the light of an earlier one: it starts afresh.
  if (Following != 0) {
    Dec.reset();
    Ready = initDecoder();
    Following = 0;
  }
  Seen.clear();
  SeenWords.clear();
  Pending.clear();
  JumpModes.clear();
  OwnedParts.clear();
  InferredEnds.clear();
  Literals.clear();
  Current = Function.Entry;
  CurrentExceptionEntries = &Function.ExceptionEntries;
  // The decoder's state that runs from one instruction to the next starts
  // over with each function, so a function lifts the same whichever was
  // read before it. Named for its first user; it does nothing for other
  // targets.
  Dec.resetX86FpuState();
  StackTop = static_cast<uint8_t>(Dec.getX86FpuTop() & 7);
}

void FunctionExplorer::resume(const ExploredFunction &Function,
                              llvm::ArrayRef<InferredEnd> Ends) {
  begin(Function);
  bound(std::upper_bound(Entries.begin(), Entries.end(), Current));
  InferredEnds.assign(Ends.begin(), Ends.end());
  // The jump splitLeavingJump() made of the rest of an instruction starts
  // where no path came.
  InstructionMode Before;
  va_t Rest = InvalidVA;
  for (const ExploredInstruction &Insn : Function.Instructions) {
    if (Insn.Address != Rest)
      visit(Insn.Address, InstructionMode::Default, Before);
    Rest = Insn.GuardsNext ? Insn.Address + Insn.Size : InvalidVA;
  }
}

void FunctionExplorer::explore(va_t Entry, ExploredFunction &Function) {
  Function.clear();
  Function.Entry = Entry;
  begin(Function);
  if (!Ready) {
    Function.Refusal = "no decoder for the image";
    return;
  }

  // The tables' handlers are reached by unwinding, which no instruction of
  // the function names.
  const auto *After = std::upper_bound(Entries.begin(), Entries.end(), Entry);
  const ExceptionFunction *Unwind;
  if (!UnwindRecords.empty() && After != Entries.begin() && After[-1] == Entry)
    Unwind = UnwindRecords[After - Entries.begin() - 1];
  else {
    Unwind = Image.ExceptionMetadata.findFunctionEntry(Entry);
    if (!Unwind || Unwind->Kind != RuntimeFunctionKind::Primary)
      Unwind = Image.ExceptionMetadata.findFunction(Entry);
  }
  // A 32-bit SEH registration is the frame of the function it starts, not
  // of another function of the list that lies among its code.
  if (Unwind && Unwind->Registration && Unwind->CodeRange.Begin != Entry &&
      Unwind->FunctionEntry != Entry)
    Unwind = nullptr;
  if (Unwind) {
    Function.EntersBelowErrorCode =
        Unwind->CodeRange.Begin == Entry && x64EntersBelowAnErrorCode(*Unwind);
    // A 32-bit SEH scope's filter and its __finally body lie among the
    // function's code but are routines the runtime, and for a __finally the
    // function itself, calls and that return to it: no path of the
    // function's goes through them. An __except body takes the function's
    // own paths on once unwinding has put back its stack pointer.
    llvm::SmallVector<va_t, 4> Routines;
    if (Unwind->Registration)
      for (const RegistrationScopeRecord &Scope :
           Unwind->Registration->Scopes) {
        if (Scope.FilterVA)
          Routines.push_back(Scope.FilterVA);
        if (Scope.IsFinally)
          Routines.push_back(Scope.HandlerVA);
        else if (Scope.HandlerVA)
          Function.FrameEntries.push_back(Scope.HandlerVA);
      }
    llvm::sort(Function.FrameEntries);
    visitExceptionEntryPoints(*Unwind, [&](va_t Address, ExceptionEntryKind) {
      if (!llvm::is_contained(Routines, Address))
        Function.ExceptionEntries.push_back(Address);
    });
    llvm::sort(Function.ExceptionEntries);
    Function.ExceptionEntries.erase(
        std::unique(Function.ExceptionEntries.begin(),
                    Function.ExceptionEntries.end()),
        Function.ExceptionEntries.end());
    // The landing pads of an Itanium table of call sites, with the code each
    // serves. Rust's on such a table are its pads; those on MSVC tables are
    // funclets the runtime calls with the frame they clean up, which no
    // landing pad's registers describe.
    const auto Land = [&](const ExceptionAddressRange &Range, va_t Pad) {
      if (Pad != 0 && Unwind->ownsCode(Pad) && Range.Begin < Range.End)
        Function.LandingRanges.push_back({Range.Begin, Range.End, Pad});
    };
    if (Unwind->Itanium && Unwind->Itanium->IsCallSiteAddressForm)
      for (const ItaniumCallSite &Site : Unwind->Itanium->CallSites)
        Land(Site.GuardedRange, Site.LandingPadVA);
    const auto Key = [](const ExploredFunction::LandingRange &R) {
      return std::make_tuple(R.Pad, R.Begin, R.End);
    };
    llvm::sort(Function.LandingRanges,
               [&](const auto &L, const auto &R) { return Key(L) < Key(R); });
    Function.LandingRanges.erase(std::unique(Function.LandingRanges.begin(),
                                             Function.LandingRanges.end(),
                                             [&](const auto &L, const auto &R) {
                                               return Key(L) == Key(R);
                                             }),
                                 Function.LandingRanges.end());
    for (const ExploredFunction::LandingRange &Range : Function.LandingRanges)
      Function.GuardedCode.push_back({Range.Begin, Range.End});
    llvm::sort(Function.GuardedCode);
    std::vector<std::pair<va_t, va_t>> Joined;
    for (const std::pair<va_t, va_t> &Range : Function.GuardedCode)
      if (!Joined.empty() && Range.first <= Joined.back().second)
        Joined.back().second = std::max(Joined.back().second, Range.second);
      else
        Joined.push_back(Range);
    Function.GuardedCode = std::move(Joined);
    // What the unwinder takes off the stack entering a pad from each call.
    // Without the frame's description, only a record that cannot describe
    // pushed arguments, on a target whose calls are not passed them pushed,
    // says that it takes nothing off.
    if (!Function.LandingRanges.empty() && Unwind->Dwarf) {
      const DwarfFDE &Frame = *Unwind->Dwarf;
      Function.PushedArgumentBytesKnown =
          Frame.ParseStatus == ExceptionParseStatus::Complete;
      for (const CFIInstruction &Rule : Frame.Instructions)
        if (Rule.Kind == CFIOpKind::GnuArgsSize)
          Function.PushedArgumentBytes.push_back(
              {Frame.InitialLocation + Rule.CodeOffset,
               static_cast<uint64_t>(Rule.Offset)});
    } else if (!Function.LandingRanges.empty()) {
      Function.PushedArgumentBytesKnown =
          Unwind->Encoding != ExceptionEncoding::DwarfFDE &&
          Image.Arch != Arch::X86;
    }
    Function.LandingFromCallsOnly = raisesFromCallsOnly(Unwind->Personality);
    for (va_t Address : llvm::reverse(Function.ExceptionEntries))
      Pending.push_back({Address, std::nullopt});
  }
  bound(After);
  Pending.push_back({Entry, std::nullopt});
  walk(Function);
}

bool FunctionExplorer::seen(va_t Address) const {
  const uint64_t Offset = Address - Current;
  if (Address >= Current && Offset / 64 < SeenWords.size())
    return (SeenWords[Offset / 64] >> (Offset % 64)) & 1;
  return Seen.count(Address);
}

bool FunctionExplorer::visit(va_t Address, InstructionMode Mode,
                             InstructionMode &Before) {
  const uint64_t Offset = Address - Current;
  // Extend a dense walk one word at a time. Once any distant start
  // is in the address map, keep the boundary fixed so the bitmap
  // cannot hide that start on a later visit.
  if (!ModeByAddress && Address >= Current &&
      (Offset < limits::kWalkBitmapBytes || Offset / 64 < SeenWords.size() ||
       (Offset / 64 == SeenWords.size() && Seen.empty()))) {
    const size_t Word = Offset / 64;
    const uint64_t Bit = uint64_t{1} << (Offset % 64);
    if (Word >= SeenWords.size())
      SeenWords.resize(Word + 1);
    Before = Mode;
    const bool First = !(SeenWords[Word] & Bit);
    SeenWords[Word] |= Bit;
    return First;
  }
  const auto [Previous, First] = Seen.try_emplace(Address, Mode);
  Before = Previous->second;
  return First;
}

std::optional<InstructionMode>
FunctionExplorer::modeAt(const WalkTarget &Target) const {
  const auto Jump = JumpModes.find(Target.From);
  if (Jump == JumpModes.end())
    return std::nullopt;
  const auto [Mode, Decides] = Jump->second;
  const bool ByLowBit = Decides == LowInstructionTargetMode::FromTargetBit0;
  llvm::Expected<LowControlTarget> To = canonicalizeLowControlTarget(
      Target.Address | va_t(ByLowBit && Target.LowBit), Mode, Decides,
      getTargetRegInfo(Image.Arch).addressRegisterBytes());
  if (To)
    return To->Mode;
  // The walk says what is wrong with such an address.
  llvm::consumeError(To.takeError());
  return std::nullopt;
}

va_t FunctionExplorer::passesOnTo(const WalkTarget &Target) {
  constexpr size_t Bytes = 4;
  const std::optional<InstructionMode> Mode = modeAt(Target);
  const uint8_t *Code = Mode ? Image.readVA(Target.Address, Bytes) : nullptr;
  if (!Code)
    return Target.Address;
  DirectBranchForms Forms;
  Forms.Jumps = true;
  const std::optional<DirectBranch> Jump =
      decodeDirectBranch(Image.Arch, *Mode, Code, Bytes, Target.Address, Forms);
  const std::optional<va_t> To = Jump ? Jump->target() : std::nullopt;
  return To && Image.isCodeRange(*To, 1) && !startsAnotherFunction(*To)
             ? *To
             : Target.Address;
}

void FunctionExplorer::extend(ExploredFunction &Function,
                              llvm::ArrayRef<WalkTarget> Targets) {
  if (!Function.Refusal.empty())
    return;
  for (const WalkTarget &To : Targets) {
    const va_t Target = To.Address;
    if (startsAnotherFunction(Target)) {
      Function.clearInstructions();
      Pending.clear();
      Function.Refusal = "a jump table names " + hex(Target) +
                         ", where another function starts";
      return;
    }
    // The walk refuses code that two paths reach in different modes.
    const std::optional<InstructionMode> Mode = modeAt(To);
    if (!isAddressKey(Target) || !seen(Target) ||
        (Mode && Seen.lookup(Target) != *Mode))
      Pending.push_back({Target, Mode});
  }
  if (!Pending.empty())
    walk(Function);
}

void FunctionExplorer::splitLeavingJump(ExploredFunction &Function,
                                        size_t At) const {
  ExploredInstruction Over = Function.Instructions[At];
  if (Over.Leaves != Transfer::ConditionalJump || !Over.LeavesFunction ||
      Over.GuardsNext || Over.FallsIntoEntry || Over.Size < 2 ||
      seen(Over.Address + 1))
    return;
  llvm::SmallVector<LowOp, 8> Ops;
  uint64_t FreeTemp = 0;
  for (const WalkOp &Op : Function.Ops[Over]) {
    Ops.push_back(Function.Ops.expand(Over, Op));
    if (const NdVar &Made = Ops.back().Output; Made.isTemp())
      FreeTemp = std::max(FreeTemp, Made.Offset + Made.Size);
  }
  if (Ops.empty() || Ops.back().Opcode != NdOp::COND_BR ||
      Ops.back().NumInputs != 2 || !Ops.back().Inputs[0].isConst())
    return;
  const LowOp Jump = Ops.pop_back_val();
  LowOp Fails;
  Fails.Opcode = NdOp::BOOL_NOT;
  Fails.Addr = Jump.Addr;
  Fails.Seq = Jump.Seq;
  Fails.Output = NdVar::tmp(FreeTemp, Jump.Inputs[1].Size);
  Fails.addInput(Jump.Inputs[1]);
  LowOp Past = Jump;
  Past.Inputs[0].Offset = Over.Address + Over.Size;
  Past.Inputs[1] = Fails.Output;
  Ops.append({Fails, Past});
  LowOp Leave;
  Leave.Opcode = NdOp::BRANCH;
  Leave.Addr = Jump.Addr;
  Leave.Seq = Jump.Seq;
  Leave.addInput(Jump.Inputs[0]);

  ExploredInstruction Rest = Over;
  Rest.Address = Over.Address + 1;
  Rest.Size = static_cast<uint16_t>(Over.Size - 1);
  Rest.SlotAt = 0;
  Rest.Leaves = Transfer::Jump;
  Rest.Intrinsic = false;
  Rest.Template = 0;
  Rest.First = 0;
  Rest.Count = 1;
  Function.Ops.append(Rest, Leave);
  Over.Size = 1;
  Over.Target = Past.Inputs[0].Offset;
  Over.LeavesFunction = false;
  Over.GuardsNext = true;
  Over.Template = 0;
  Over.First = 0;
  Over.Count = static_cast<uint32_t>(Ops.size());
  Function.Ops.append(Over, Ops);
  Function.Instructions[At] = Over;
  Function.Instructions.push_back(Rest);
}

WalkVar *WalkOperations::extraInputs(const LowOp &Op) {
  constexpr unsigned Inline = WalkOp::Operands::Inline;
  if (Op.NumInputs <= Inline)
    return nullptr;
  // Resetting the walk releases all extra operands without destructors.
  static_assert(std::is_trivially_destructible_v<WalkVar>);
  const size_t Count = Op.NumInputs - Inline;
  WalkVar *More = Extra.Allocate<WalkVar>(Count);
  std::uninitialized_copy_n(Op.Inputs + Inline, Count, More);
  return More;
}

std::vector<WalkOp> &WalkOperations::start(ExploredInstruction &Insn,
                                           size_t Count) {
  if (Chunks.empty())
    Chunks.emplace_back();
  // The count is known now. Keep the whole instruction together, even
  // when a single vector instruction needs a chunk of its own.
  const auto &Previous = Chunks[Current].Ops;
  if (!Previous.empty() &&
      Previous.size() + Count >
          std::max(limits::kWalkChunkOperations, Previous.capacity())) {
    const size_t Base = storedSize();
    if (++Current == Chunks.size())
      Chunks.emplace_back();
    Chunk &Next = Chunks[Current];
    Next.Base = Base;
    Next.Ops.clear();
    Next.Ops.reserve(std::max(limits::kWalkChunkOperations, Count));
  }
  auto &Stored = Chunks[Current].Ops;
  Insn.Chunk = Current;
  Insn.First = static_cast<uint32_t>(Stored.size());
  return Stored;
}

void WalkOperations::append(ExploredInstruction &Insn,
                            llvm::ArrayRef<LowOp> Lifted) {
  const auto Part = Lifted.slice(Insn.First, Insn.Count);
  auto &Stored = start(Insn, Part.size());
  for (const LowOp &Op : Part)
    Stored.emplace_back(Op, extraInputs(Op));
  if (Insn.SlotAt)
    for (auto [Op, Kept] : llvm::zip_equal(
             Part, llvm::MutableArrayRef(Stored).take_back(Part.size())))
      Kept.InDelaySlot = Op.Addr == Insn.Address + Insn.SlotAt;
}

void WalkOperations::appendRuns(ExploredInstruction &Insn,
                                llvm::ArrayRef<LowOp> Lifted,
                                ElementRuns &Runs) {
  const auto Part = Lifted.slice(Insn.First, Insn.Count);
  const llvm::ArrayRef<ElementRuns::Kept> Keeps =
      Insn.SlotAt ? llvm::ArrayRef<ElementRuns::Kept>() : Runs.find(Part);
  if (Keeps.empty())
    return append(Insn, Lifted);
  Insn.Count = static_cast<uint32_t>(Keeps.size());
  auto &Stored = start(Insn, Keeps.size());
  for (const ElementRuns::Kept &Keep : Keeps) {
    const LowOp &Op = Part[Keep.At];
    if (!Keep.Elements) {
      Stored.emplace_back(Op, extraInputs(Op));
      continue;
    }
    constexpr unsigned Inline = WalkOp::Operands::Inline;
    WalkVar *More = Keep.NumInputs > Inline
                        ? Extra.Allocate<WalkVar>(Keep.NumInputs - Inline)
                        : nullptr;
    Stored.emplace_back(Op, Keep.Elements, elementOpcode(Keep.Elements),
                        llvm::ArrayRef(Keep.Inputs).take_front(Keep.NumInputs),
                        More);
  }
}

bool WalkOperations::fuse(llvm::MutableArrayRef<ExploredInstruction> Run,
                          llvm::ArrayRef<LowOp> Ops) {
  if (Run.empty())
    return false;
  const ExploredInstruction &Head = Run.front();
  size_t Room = 0;
  for (const ExploredInstruction &Insn : Run) {
    if (Insn.Template || Insn.Chunk != Head.Chunk ||
        Insn.First != Head.First + Room)
      return false;
    Room += Insn.Count;
  }
  if (Ops.size() > Room || Head.Chunk >= Chunks.size() ||
      Head.First + Room > Chunks[Head.Chunk].Ops.size())
    return false;
  std::vector<WalkOp> &Stored = Chunks[Head.Chunk].Ops;
  for (size_t K = 0; K < Ops.size(); ++K)
    Stored[Head.First + K] = WalkOp(Ops[K], extraInputs(Ops[K]));
  Run.front().Count = static_cast<uint32_t>(Ops.size());
  for (ExploredInstruction &Insn : Run.drop_front())
    Insn.Count = 0;
  return true;
}

void WalkOperations::appendTemplate(ExploredInstruction &Insn,
                                    llvm::ArrayRef<WalkOp> Ops) {
  Insn.Count = static_cast<uint32_t>(Ops.size());
  auto &Stored = start(Insn, Ops.size());
  Stored.insert(Stored.end(), Ops.begin(), Ops.end());
  for (WalkOp &Op : llvm::MutableArrayRef(Stored).take_back(Ops.size()))
    if (Op.Inputs.More) {
      const size_t Count = Op.NumInputs - WalkOp::Operands::Inline;
      WalkVar *Inputs = Extra.Allocate<WalkVar>(Count);
      std::uninitialized_copy_n(Op.Inputs.More, Count, Inputs);
      Op.Inputs.More = Inputs;
    }
}

WalkOperations::Lying WalkOperations::lying() const {
  Lying As{SharedSize, 0, static_cast<uint32_t>(chunksInUse().size())};
  for (const Chunk &Part : chunksInUse())
    for (const WalkOp &Op : Part.Ops)
      if (Op.Inputs.More)
        As.Extra += Op.NumInputs - WalkOp::Operands::Inline;
  return As;
}

void WalkOperations::pack(packing::Packer &To) const {
  llvm::SmallVector<uint32_t, 16> Counts;
  for (const Chunk &Part : chunksInUse())
    Counts.push_back(static_cast<uint32_t>(Part.Ops.size()));
  To.add(std::span<const uint32_t>(Counts.data(), Counts.size()));
  std::vector<WalkVar> Inputs;
  for (const Chunk &Part : chunksInUse()) {
    To.add(std::span<const WalkOp>(Part.Ops));
    for (const WalkOp &Op : Part.Ops)
      if (Op.Inputs.More)
        Inputs.insert(Inputs.end(), Op.Inputs.More,
                      Op.Inputs.More + Op.NumInputs - WalkOp::Operands::Inline);
  }
  To.add(std::span<const WalkVar>(Inputs));
}

void WalkOperations::unpack(const Lying &As, packing::Unpacker &From,
                            const LiftTemplates::Table &Table) {
  clear();
  Templates = Table;
  SharedSize = As.Shared;
  if (As.Chunks == 0)
    return;
  const std::span<const uint32_t> Counts = From.next<uint32_t>(As.Chunks);
  const llvm::SmallVector<uint32_t, 16> Sizes(Counts.begin(), Counts.end());
  Chunks.resize(As.Chunks);
  Current = As.Chunks - 1;
  size_t Base = 0;
  for (size_t I = 0; I < Sizes.size(); ++I) {
    const std::span<const WalkOp> Ops = From.next<WalkOp>(Sizes[I]);
    Chunks[I].Base = Base;
    Chunks[I].Ops.assign(Ops.begin(), Ops.end());
    Base += Ops.size();
  }
  if (As.Extra == 0)
    return;
  const WalkVar *Inputs = From.next<WalkVar>(As.Extra).data();
  for (Chunk &Part : Chunks)
    for (WalkOp &Op : Part.Ops)
      if (Op.Inputs.More) {
        const size_t Count = Op.NumInputs - WalkOp::Operands::Inline;
        Op.Inputs.More = Extra.Allocate<WalkVar>(Count);
        std::uninitialized_copy_n(Inputs, Count, Op.Inputs.More);
        Inputs += Count;
      }
}

void ExploredFunction::orderInstructions(size_t Span) {
  Starts.clear();
  const auto ByAddress = [](const ExploredInstruction &A,
                            const ExploredInstruction &B) {
    return A.Address < B.Address;
  };
  if (std::is_sorted(Instructions.begin(), Instructions.end(), ByAddress))
    return;

  // Limit the auxiliary index to the storage of the instructions it
  // orders. Sparse walks and paths outside the bitmap use comparison sort.
  const size_t RecordBytes = Instructions.size() * sizeof(ExploredInstruction);
  if (Span && Span <= RecordBytes / sizeof(uint32_t)) {
    Starts.assign(Span, UINT32_MAX);
    for (uint32_t I = 0; I < Instructions.size(); ++I) {
      const va_t Offset = Instructions[I].Address - Entry;
      if (Offset >= Span || Starts[Offset] != UINT32_MAX) {
        Starts.clear();
        break;
      }
      Starts[Offset] = I;
    }
  }
  if (Starts.empty()) {
    std::sort(Instructions.begin(), Instructions.end(), ByAddress);
    return;
  }

  // Place each instruction at its final index. Only the displaced
  // instruction can need a new index later in the sweep.
  uint32_t Next = 0;
  for (uint32_t &I : Starts) {
    if (I == UINT32_MAX)
      continue;
    if (I != Next) {
      Starts[Instructions[Next].Address - Entry] = I;
      std::swap(Instructions[Next], Instructions[I]);
      I = Next;
    }
    ++Next;
  }
}

uint32_t ExploredFunction::indexOf(va_t Address) const {
  if (!Starts.empty()) {
    const va_t Offset = Address - Entry;
    return Offset < Starts.size() ? Starts[Offset] : UINT32_MAX;
  }
  const auto It = std::lower_bound(
      Instructions.begin(), Instructions.end(), Address,
      [](const ExploredInstruction &I, va_t A) { return I.Address < A; });
  if (It == Instructions.end() || It->Address != Address)
    return UINT32_MAX;
  return static_cast<uint32_t>(It - Instructions.begin());
}

bool FunctionExplorer::stopsBeforeStackUse(va_t Address) const {
  return !StackStops.empty() && llvm::is_contained(StackStops, Address);
}

uint64_t FunctionExplorer::cellsWritten(llvm::ArrayRef<WalkOp> Ops) const {
  uint64_t Cells = 0;
  if (Registers)
    for (const WalkOp &Op : Ops)
      if (Op.Output.isReg() && Op.Output.Size && Op.Opcode != NdOp::CALL &&
          Op.Opcode != NdOp::INDIR_CALL) {
        const WalkVar To = Op.written();
        uint32_t First = UINT32_MAX;
        Cells |= Registers->cellsWritten(To.Offset, To.Size, First);
      }
  return Cells;
}

void FunctionExplorer::walk(ExploredFunction &Function) {
  const va_t Entry = Function.Entry;
  std::vector<ExploredInstruction> &Instructions = Function.Instructions;
  auto Refuse = [&](std::string Why) {
    Function.clearInstructions();
    Pending.clear();
    Function.Refusal = std::move(Why);
  };
  const auto RefuseBudget = [&] {
    Refuse("the foreground FAST instruction budget was reached");
  };

  const auto NeedsProgram = [&](const ExploredInstruction &Insn) {
    return Request == ViewRead::Independent && !Listing &&
           Insn.preventsIndependentRead();
  };
  const auto RefuseProgram = [&] {
    Refuse("the transfer needs a whole-program FAST reading");
  };

  // Whether a conditional jump of the walk leads to another function.
  bool LeavesUnderCondition = false;
  size_t StoreChecksLeft = limits::kMaxStoreEntryChecks;
  const auto FollowTarget = [&](ExploredInstruction &Part,
                                std::optional<InstructionMode> Mode) {
    if (startsAnotherFunction(Part.Target)) {
      Part.LeavesFunction = true;
      LeavesUnderCondition |= Part.Leaves == Transfer::ConditionalJump;
    } else {
      Pending.push_back({Part.Target, Mode});
    }
  };
  const auto IsEndingSite = [&](va_t Site) {
    return std::binary_search(EndingCalls.begin(), EndingCalls.end(), Site);
  };
  const auto DirectCall = [&](ExploredInstruction &Part, va_t Target) {
    Part.Calls = true;
    Part.Target = Target;
    Part.CallNeverReturns =
        neverReturnsFrom(Target) || IsEndingSite(Part.Address);
    // Kept, the code after a call only a finding says never returns is
    // looked at once the function's other paths are known.
    if (Part.CallNeverReturns && AlsoNeverReturn &&
        AlsoNeverReturn->contains(Target) && !IsEndingSite(Part.Address) &&
        InferredEnds.size() < limits::kMaxInferredEnds)
      InferredEnds.push_back(
          {Part.Address, Part.Address + Part.Size, Dec.currentMode()});
  };

  const bool Arm64 = KernelTemplates.enabled();
  if (ReusesLifts && !Arm64 && !Templates.enabled())
    Templates.enable(Image, InstructionBudget);
  const LiftTemplates &Active =
      Arm64 ? static_cast<const LiftTemplates &>(KernelTemplates)
            : static_cast<const LiftTemplates &>(Templates);
  const auto NoteWrites = [&](const LiftTemplates::Entry &Lift) {
    Function.Writes |= LiftTemplates::notesWrites(Lift)
                           ? Active.writes(Lift)
                           : cellsWritten(Active.ops(Lift));
  };
  const bool Share = Function.Ops.bind(Active.published());
  InstructionRelocationCursor Fields(Image);
  const bool HasAddressOperands = Fields.hasAnyAddressField();
  const auto Unrelocated = [&](va_t At, unsigned Size) {
    return !HasAddressOperands || !Fields.hasAddressField(At, Size);
  };
  // The words ARM code reads by an offset from the program counter are
  // data it keeps among its instructions, past where a routine returns or
  // calls what never does: no instruction of the function is read there.
  while (!Pending.empty()) {
    auto [Cur, Incoming] = Pending.pop_back_val();
    const size_t PendingAtStart = Pending.size();
    // Only an independently reached path can leave the entry's range.
    // Unwind entries and explicitly owned fragments belong to this frame.
    const bool Shared =
        Listing && Image.Arch == Arch::X86 &&
        Image.Format == BinaryFormat::COFF &&
        (!InstructionBudget || Request == ViewRead::Preview) &&
        !inEntryRange(Cur) && Function.ExceptionEntries.empty() &&
        !isExplicitlyOwnedFunctionFragment(Image, Entry, Cur, &Owners);
    ReachedSharedCode |= Shared;
    Run.Open = false;
    // The first start of another function above this path's start: reaching
    // it by falling through leaves the function.
    va_t Boundary = Cur >= Entry && Cur < EntryBoundary
                        ? EntryBoundary
                        : boundaryFrom(std::upper_bound(Entries.begin(),
                                                        Entries.end(), Cur));
    // Whether the instruction before this one is a call that, as far as
    // the walk knows, comes back here.
    bool AfterCall = false;
    // A diagnostic at an unknown boundary owns no bytes. In particular
    // it must not consume a byte of a separately reached instruction.
    const auto EndPath = [&](std::string Why) {
      if (!Listing || Cur == Entry || Following || GuardsInstructions)
        return false;
      ExploredInstruction Stop;
      Stop.Address = Cur;
      Stop.StackIn = Stop.StackOut = StackTop;
      Stop.Gap = true;
      Stop.Leaves = Transfer::Stop;
      Function.Gaps[Cur].Reason = std::move(Why);
      ++Function.MissingInstructions;
      Function.Ops.append(Stop, {});
      Instructions.push_back(Stop);
      return true;
    };
    // What such a call comes back to cannot be read: the path stops, and
    // the reason is kept for whoever reads the function's values.
    const auto LeaveUnread = [&](std::string Why) {
      if (Function.Unread == InvalidVA) {
        Function.Unread = Cur;
        Function.UnreadWhy = std::move(Why);
      }
      ExploredInstruction Stop;
      Stop.Address = Cur;
      Stop.Size = 1;
      Function.Ops.append(Stop, {});
      Stop.Leaves = Transfer::Stop;
      Instructions.push_back(Stop);
    };
    while (true) {
      if (Cur == Boundary) {
        // The path fell into the next function, which is a tail call the
        // last instruction's record keeps.
        if (!Instructions.empty() &&
            Instructions.back().Address + Instructions.back().Size == Cur)
          Instructions.back().FallsIntoEntry = true;
        break;
      }
      // What follows a call is a word the function reads as data, at once
      // or past the filler that aligns it, or filler up to what is no code
      // of the function: the call is one that does not come back, for a
      // compiler puts its data after such a call and nothing between, and
      // pads the code after it out to the next function.
      if (AfterCall && !Instructions.empty()) {
        // An entry after the no-ops may be one the image lists in the
        // function, as a walk takes its epilogue for one: the path runs
        // into it.
        if (literalAt(Cur, Dec.currentMode()) ||
            (FollowsInferredEnds &&
             fillerAt(Cur, Dec.currentMode(), /*UpToKnown=*/false))) {
          Instructions.back().CallNeverReturns = true;
          break;
        }
      }
      // No image maps code at an address the walk's own map keeps for
      // itself, which it could not tell from one it has seen.
      if (!isAddressKey(Cur))
        return Refuse("the path reaches " + hex(Cur) + ", which is not code");
      if (ModeByAddress && !Dec.selectMode(Image, Cur, Incoming))
        return Refuse("the instruction mode at " + hex(Cur) +
                      (Incoming
                           ? " conflicts with the incoming path or code mapping"
                           : " is not known"));
      if (InstructionMode Before; !visit(Cur, Dec.currentMode(), Before)) {
        if (ModeByAddress && Before != Dec.currentMode())
          return Refuse("paths reach " + hex(Cur) +
                        " in different instruction modes");
        break;
      }
      if (InstructionBudget) {
        if (!*InstructionBudget)
          return RefuseBudget();
        --*InstructionBudget;
      }
      if (Instructions.size() >= limits::kMaxFunctionInstructions)
        return Refuse("more than " +
                      std::to_string(limits::kMaxFunctionInstructions) +
                      " instructions");
      if (!enterCode(Cur)) {
        // A hybrid image's code for another processor is code, but not of
        // the processor the image is read as: the other view reads it.
        std::string Why =
            "the path reaches " + hex(Cur) +
            (!Image.foreignHybridCodeAt(Cur) ? ", which is not code"
             : Image.Arch == Arch::X64
                 ? ", which is AArch64 code of a hybrid image, which its x64 "
                   "view does not read"
                 : ", which is x64 code of a hybrid image, which its AArch64 "
                   "view does not read; its x64 view (hybrid_view x64) does");
        if (EndPath(Why))
          break;
        // A call through a register at the end of the code may be one that
        // does not come back, which the function's values show.
        if (AfterCall) {
          LeaveUnread(std::move(Why));
          break;
        }
        return Refuse(std::move(Why));
      }
      if (stopsBeforeStackUse(Cur) &&
          EndPath("unproved stack state at " + hex(Cur))) {
        Function.Gaps.find(Cur)->second.StackBoundary = true;
        break;
      }
      if (StopAtSharedCode && Shared &&
          EndPath("shared continuation at " + hex(Cur)))
        break;
      // The decoder reads the instructions after some in their light, in
      // the order it is given them.
      if (Following != 0 && Cur != FollowedAt)
        return Refuse("the walk leaves the instructions that the one before " +
                      hex(FollowedAt) + " governs");
      const uint8_t *BytesHere = CodeBytes + (Cur - CodeBase);
      LiftTemplates::Control Control;
      const va_t Available = std::min({CodeLimit, CodeEnd, Boundary}) - Cur;
      const bool AlignedWord = Arm64 && Available >= 4 && !(Cur & 3);
      uint64_t Word = 0;
      if (Templates.enabled())
        Control = Templates.control(BytesHere, Available, Cur);
      else if (AlignedWord) {
        Word = llvm::support::endian::read32le(BytesHere);
        Control = KernelTemplates.control(Word, Cur);
      }
      if (Control.Slot) {
        // A direct call to a PC thunk or a jump to a Linux return thunk
        // needs a site-specific lift even if the opcode has a template.
        uint64_t Register = 0;
        if (Control.ready() &&
            !(Image.X86LinuxSites && BytesHere[0] == 0xe9 &&
              Control.Target == Image.X86LinuxSites->ReturnThunk) &&
            !(ReturnsCallAddress &&
              Active.ops(*Control.Slot).back().Opcode == NdOp::CALL &&
              ReturnsCallAddress(Image, Control.Target, Register)) &&
            (Active.ops(*Control.Slot).back().Opcode == NdOp::RETURN ||
             isAddressKey(Control.Target)) &&
            !Image.hasUnappliedCodeRelocation(Cur, Control.Size) &&
            Unrelocated(Cur, Control.Size)) {
          auto &Insn = Instructions.emplace_back();
          Insn.Address = Cur;
          Insn.Size = Control.Size;
          Insn.StackIn = Insn.StackOut = StackTop;
          const auto Ops = Active.ops(*Control.Slot);
          const NdOp Opcode = Ops.back().Opcode;
          NoteWrites(*Control.Slot);
          // ADR/ADRP copy an address into a register. Keep the operand
          // provenance and leave the instruction's branch target unset.
          if (Opcode == NdOp::COPY || !Share ||
              !Function.Ops.use(Insn, *Control.Slot, 0)) {
            Function.Ops.appendTemplate(Insn, Ops);
            if (Opcode != NdOp::RETURN) {
              auto Bound = Function.Ops.edit(Insn);
              if (Bound.front().Bind == WalkOp::Binding::NextPC) {
                Bound.front().Inputs[0].Offset = Cur + Insn.Size;
                Bound.front().Bind = WalkOp::Binding::None;
              }
              WalkOp &Last = Bound.back();
              Last.Inputs[0].Offset = Control.Target;
              Last.Bind = WalkOp::Binding::None;
            }
          }
          if (Opcode == NdOp::RETURN) {
            Insn.Leaves = Transfer::Return;
            break;
          }
          if (Opcode == NdOp::CALL) {
            DirectCall(Insn, Control.Target);
            if (NeedsProgram(Insn))
              return RefuseProgram();
            if (Insn.CallNeverReturns)
              break;
          } else if (Opcode != NdOp::COPY) {
            Insn.Target = Control.Target;
            Insn.Leaves = Opcode == NdOp::BRANCH ? Transfer::Jump
                                                 : Transfer::ConditionalJump;
            FollowTarget(Insn, std::nullopt);
            if (NeedsProgram(Insn))
              return RefuseProgram();
            if (Insn.Leaves == Transfer::Jump)
              break;
          }
          AfterCall = Insn.Calls;
          Cur += Insn.Size;
          continue;
        }
      }
      LiftTemplates::Entry *Vacant = nullptr;
      if ((Templates.enabled() && Available) ||
          (AlignedWord && !Control.Slot)) {
        if (!Arm64)
          Word = X64Templates::word(BytesHere, Available);
        int64_t Delta = 0;
        const auto *Slot =
            Arm64 ? KernelTemplates.lookup(Word, Delta, Vacant)
                  : Templates.lookup(Word, BytesHere, Available, Delta, Vacant);
        // In a fixed x86 image a different displacement can name an
        // object even without a relocation. An arm64 base register's
        // scaled offset is always a scalar in an unrelocated lift.
        if (Slot && !Image.hasUnappliedCodeRelocation(Cur, Slot->Size) &&
            Unrelocated(Cur, Slot->Size) &&
            (Arm64 || !Image.LoadsAtLinkAddress || !Slot->Field.Bytes ||
             Slot->Field.Relative ||
             Active.ops(*Slot)[Slot->Field.Operation].Inputs[1].Offset ==
                 static_cast<uint64_t>(Delta))) {
          auto &Insn = Instructions.emplace_back();
          Insn.Address = Cur;
          Insn.Size = Slot->Size;
          Insn.StackIn = Insn.StackOut = StackTop;
          if (!Share || !Function.Ops.use(Insn, *Slot, Delta)) {
            Function.Ops.appendTemplate(Insn, Active.ops(*Slot));
            if (Slot->Field.Bytes)
              Slot->rebind(Function.Ops.edit(Insn), Cur + Insn.Size, Delta);
          }
          NoteWrites(*Slot);
          Function.Floating |= Slot->Floating;
          Function.Intrinsics |= Slot->Intrinsic;
          Function.WritesVectors |= Slot->WritesVector;
          Insn.Intrinsic = Slot->Intrinsic;
          Insn.Calls = Slot->CallsIndirectly;
          if (NeedsProgram(Insn))
            return RefuseProgram();
          if (Insn.Calls && IsEndingSite(Cur)) {
            Insn.CallNeverReturns = true;
            break;
          }
          AfterCall = Insn.Calls;
          Cur += Insn.Size;
          continue;
        }
      }
      DecodedExecutionUnit Unit;
      const int Size = Dec.decodeUnitForLift(
          CodeBytes + (Cur - CodeBase), static_cast<size_t>(CodeLimit - Cur),
          Cur, Unit);
      const DecodedInsn &DI = Unit.Head;
      if (Size <= 0) {
        // Bytes the architecture promises to trap on: the path stops.
        if (const unsigned Trap =
                IllegalInstruction
                    ? IllegalInstruction(CodeBytes + (Cur - CodeBase),
                                         static_cast<size_t>(CodeLimit - Cur))
                    : 0) {
          ExploredInstruction Stop;
          Stop.Address = Cur;
          Stop.Size = static_cast<uint16_t>(Trap);
          Function.Ops.append(Stop, {});
          Stop.Leaves = Transfer::Stop;
          Instructions.push_back(Stop);
          break;
        }
        if (EndPath("no instruction decodes at " + hex(Cur)))
          break;
        if (AfterCall) {
          LeaveUnread("no instruction decodes at " + hex(Cur));
          break;
        }
        return Refuse("no instruction decodes at " + hex(Cur));
      }
      const va_t Next = Cur + static_cast<va_t>(Size);
      if (Following != 0)
        --Following;
      if (InstructionFollowers)
        if (const unsigned Governed = InstructionFollowers(
                Dec.currentMode(), CodeBytes + (Cur - CodeBase),
                static_cast<unsigned>(Size)))
          Following = Governed;
      FollowedAt = Next;
      if (Next < Cur)
        return Refuse("the instruction at " + hex(Cur) +
                      " runs past the address space");
      if (Next > CodeEnd &&
          !Image.hasExecutableCodeOwnerRange(Cur, static_cast<uint64_t>(Size)))
        return Refuse("the instruction at " + hex(Cur) +
                      " runs past the end of its code");
      // An instruction whose bytes reach past the next function's start runs
      // into that function unless the walk does not go on after it, as
      // after a jump or a return (checked once it is classified): MSVC ends
      // a function with a tail jump through the import table, rex.W jmp
      // [rip+X], whose last six bytes are listed as a thunk of their own.
      // One that runs under a condition, under another instruction or in a
      // delay slot is not read so: a part of it may go on past the start.
      const bool Straddles =
          Boundary != InvalidVA && Cur < Boundary && Next > Boundary;
      if (Straddles &&
          (GuardsInstructions || Unit.HasDelaySlot || Following != 0))
        return Refuse("the instruction at " + hex(Cur) +
                      " runs into the function at " + hex(Boundary));
      // A relocation the loader left unapplied was to fill a field of this
      // instruction: its bytes are still the assembler's placeholder.
      if (Image.hasUnappliedCodeRelocation(Cur, Size))
        return Refuse("the instruction at " + hex(Cur) +
                      " contains an unresolved relocation");
      if (DI.UD0Tail.Size)
        return Refuse("the instruction at " + hex(Cur) +
                      " has bytes this route does not read");

      ExploredInstruction Insn;
      Insn.Address = Cur;
      Insn.Size = static_cast<uint16_t>(Size);
      Insn.SlotAt = Unit.HasDelaySlot ? Unit.Head.Size : 0;
      std::vector<LowOp> &Ops = Lifted;
      Ops.clear();
      const InstructionRelocations Relocations = Fields.read(DI);
      // If even the first instruction crosses a listed start, there is
      // no prefix to keep. Show just its file disassembly. Neither the
      // lifted effects nor a successor can be attributed to this entry.
      const auto DescribeCrossing = [&](const std::string &Why) {
        if (!Listing || Cur != Entry || Image.Arch != Arch::X86 ||
            Image.Format != BinaryFormat::COFF || !Instructions.empty() ||
            !DI.Raw || DI.Raw->illegal || !*DI.Raw->mnemonic ||
            DI.Raw->size != DI.Size || DI.Size != Size ||
            !Relocations.Scalars.empty() ||
            !x86FileAddressMatches(DI, Relocations.Addresses) ||
            !isFileBackedCodeImageRange(Image, Cur, DI.Size))
          return false;
        ExploredInstruction Stop;
        Stop.Address = Cur;
        Stop.Size = DI.Size;
        Stop.StackIn = Stop.StackOut = Insn.StackIn;
        Stop.Gap = true;
        Stop.Leaves = Transfer::Stop;
        Function.RuntimeNotes[Cur] = fileInstruction(DI, Why);
        Function.Gaps[Cur].Reason = Why;
        Function.Ops.append(Stop, {});
        Instructions.push_back(Stop);
        return true;
      };
      try {
        Insn.StackIn = StackTop;
        Dec.liftUnitToLow(Unit, Ops, Relocations.Addresses,
                          Relocations.Scalars);
        if (Image.Arch == Arch::ARM && Image.Format == BinaryFormat::Raw)
          refineARMExchange(Image, Entry, Cur, Ops);
        if (UnfollowedBegin != UnfollowedEnd)
          StackTop = static_cast<uint8_t>(Dec.getX86FpuTop() & 7);
        Insn.StackOut = StackTop;
      } catch (const UnliftedInstruction &Failure) {
        StackTop = static_cast<uint8_t>(Dec.getX86FpuTop() & 7);
        // A hypercall opcode names no ABI. Keep the lifting refusal, but
        // show the complete instruction pair of a leaf stub when the
        // fallthrough is an immutable near return in the same function.
        if (Image.Arch == Arch::X64 && Cur == Entry && Next < Boundary &&
            Next < CodeEnd && Function.ExceptionEntries.empty() &&
            (!InstructionBudget || *InstructionBudget)) {
          const auto Bytes = readImmutableCodeBytes(Image, Cur, Size + 1);
          if (Bytes && Bytes->back() == 0xc3) {
            const auto Encoding =
                x86HypercallEncoding(llvm::ArrayRef(*Bytes).drop_back());
            if (Encoding) {
              if (InstructionBudget)
                --*InstructionBudget;
              Function.Assembly = ExploredFunction::AssemblyLeaf{
                  *Encoding == X86HypercallKind::Vmcall ? "vmcall" : "vmmcall",
                  Next};
            }
          }
        }
        if (Listing && !Function.Assembly && !Straddles && !Unit.HasDelaySlot &&
            !Following && !GuardsInstructions && Insn.StackIn == StackTop &&
            Failure.getAddr() == Cur) {
          if (Image.Arch == Arch::X64 && Relocations.Addresses.empty() &&
              Relocations.Scalars.empty() && x64FarMemoryJump(DI)) {
            // Preserve the original bytes and the terminal edge. A far
            // pointer includes a selector the image cannot resolve.
            std::string &Text = Function.RuntimeNotes[Cur];
            Text = x86AssemblyBytes({BytesHere, DI.Size});
            Text += " // far jump at " + hex(Cur) +
                    ", not lifted. Runtime selector and offset, not followed.";
            Function.AssemblyExit = true;
            Insn.Gap = true;
            Insn.Leaves = Transfer::Stop;
            Function.Ops.append(Insn, {});
            Instructions.push_back(Insn);
            break;
          }
          ExploredFunction::Gap Gap;
          Gap.Reason = Failure.what();
          if ((Image.Arch == Arch::X64 || Image.Arch == Arch::X86) &&
              !Dec.isFunctionTerminator(DI) && Relocations.Addresses.empty() &&
              Relocations.Scalars.empty())
            Gap.Writes = x86SkippedWrites(DI);
          // A decoded first instruction can stand alone in a listing.
          // The decoder establishes its extent, not what follows it.
          // Never emit a truncated, illegal or unresolved encoding.
          if (Cur == Entry && Gap.Writes.empty() && Image.Arch == Arch::X86 &&
              Image.Format == BinaryFormat::COFF && DI.Raw &&
              !DI.Raw->illegal && DI.Raw->size == DI.Size && DI.Size == Size &&
              Relocations.Addresses.empty() && Relocations.Scalars.empty()) {
            if (const auto Bytes =
                    readImmutableCodeBytes(Image, Cur, DI.Size)) {
              Function.RuntimeNotes[Cur] = x86AssemblyBytes(*Bytes) +
                                           " // Incomplete path, " +
                                           Gap.Reason + ".";
            } else if (*DI.Raw->mnemonic &&
                       isFileBackedCodeImageRange(Image, Cur, DI.Size)) {
              // A decoded file instruction can be shown as disassembly.
              // Do not copy mutable bytes into assembly or infer an exit.
              Function.RuntimeNotes[Cur] = fileInstruction(DI, Gap.Reason);
            }
          }
          // The lifter may have emitted a prefix before failing. No part
          // of those scratch operations belongs to the listing.
          if (!Gap.Writes.empty() || Cur != Entry ||
              Function.RuntimeNotes.contains(Cur)) {
            Insn.Gap = true;
            Insn.StackOut = StackTop;
            if (Gap.Writes.empty())
              Insn.Leaves = Transfer::Stop;
            Function.Gaps.try_emplace(Cur, std::move(Gap));
            Function.Ops.append(Insn, {});
            Instructions.push_back(Insn);
            if (Insn.Leaves == Transfer::Stop)
              break;
            AfterCall = false;
            Cur = Next;
            continue;
          }
        }
        // An unlifted instruction can also straddle a listed entry.
        // As with a lifted crossing, the prefix owns none of its bytes.
        if (Straddles && Image.Arch == Arch::X86 &&
            Image.Format == BinaryFormat::COFF && Failure.getAddr() == Cur &&
            Insn.StackIn == StackTop) {
          const auto Why = std::string(Failure.what()) +
                           " runs into the function at " + hex(Boundary);
          if (DescribeCrossing(Why))
            break;
          if (EndPath(Why)) {
            Function.Gaps.find(Cur)->second.CrossesEntry = true;
            break;
          }
        }
        if (AfterCall && Following == 0) {
          LeaveUnread(Failure.what());
          break;
        }
        if (Image.Arch == Arch::X86 && Image.Format == BinaryFormat::COFF &&
            llvm::any_of(Relocations.Addresses,
                         [&](const RelocatedAddressOperand &Field) {
                           return Field.FieldVA >= Cur &&
                                  Field.FieldVA < Next &&
                                  Field.Width > Next - Field.FieldVA;
                         }))
          return Refuse(std::string(Failure.what()) +
                        ", relocation extends past the decoded instruction");
        return Refuse(Failure.what());
      }
      // A Linux return thunk pops the caller's PC without writing a
      // result. Preserve the caller's accumulator exactly as a RET does.
      if (Image.X86LinuxSites && Ops.size() == Insn.First + 1) {
        auto &Op = Ops.back();
        if (Op.Opcode == NdOp::BRANCH && Op.NumInputs == 1 &&
            Op.Inputs[0].isConst() &&
            Image.X86LinuxSites->isReturnThunkJump(Image, Cur, Size,
                                                   Op.Inputs[0].Offset)) {
          const auto &TRI = getTargetRegInfo(Image.Arch);
          Op.Opcode = NdOp::RETURN;
          Op.Inputs[0] = NdVar::reg(TRI.IntReturnReg, TRI.PointerSize);
        }
      }
      // A call or a jump through a slot that always holds one of the
      // image's own functions goes to that function.
      if (!Image.ConstantCodeSlots.empty())
        for (uint32_t I = Insn.First; I != Ops.size(); ++I) {
          LowOp &Op = Ops[I];
          if ((Op.Opcode != NdOp::INDIR_CALL && Op.Opcode != NdOp::INDIR_BR) ||
              Op.NumInputs < 1 || !Op.Inputs[0].isConst())
            continue;
          const auto Slot = Image.ConstantCodeSlots.find(Op.Inputs[0].Offset);
          if (Slot == Image.ConstantCodeSlots.end())
            continue;
          Op.Opcode = Op.Opcode == NdOp::INDIR_CALL ? NdOp::CALL : NdOp::BRANCH;
          Op.Inputs[0] = NdVar::cst(Slot->second, Op.Inputs[0].Size);
        }
      // The address of the next instruction, taken by this one, is an
      // address of the image, which the lifter wrote as a number.
      if (TakesNextAddress && TakesNextAddress(CodeBytes + (Cur - CodeBase),
                                               static_cast<unsigned>(Size)))
        for (uint32_t I = Insn.First; I != Ops.size(); ++I)
          for (uint8_t K = 0; K < Ops[I].NumInputs; ++K)
            if (NdVar &Read = Ops[I].Inputs[K];
                Read.isConst() && Read.Offset == Next)
              Read = NdVar::codeAddress(Next, Read.Size);
      // A call of code that only gives back the address it was called
      // from is the register written with the address of the next
      // instruction, or that address added to it, and no call.
      if (ReturnsCallAddress)
        for (uint32_t I = Insn.First; I != Ops.size(); ++I) {
          LowOp &Op = Ops[I];
          uint64_t Register = 0;
          if (Op.Opcode != NdOp::CALL || Op.NumInputs < 1 ||
              !Op.Inputs[0].isConst() ||
              !ReturnsCallAddress(Image, Op.Inputs[0].Offset, Register))
            continue;
          const uint16_t Bytes = Op.Inputs[0].Size;
          Op = LowOp();
          Op.Output = NdVar::reg(Register, Bytes);
          if (CallAddressAdds) {
            Op.Opcode = NdOp::INT_ADD;
            Op.addInput(NdVar::reg(Register, Bytes));
            Op.addInput(NdVar::reg(LinkRegister, Bytes));
          } else {
            Op.Opcode = NdOp::COPY;
            Op.addInput(NdVar::codeAddress(Next, Bytes));
          }
          Op.Addr = Cur;
        }
      // A direct call or jump goes where the machine's linkage says.
      if (ResolveTarget)
        for (uint32_t I = Insn.First; I != Ops.size(); ++I) {
          const bool Call = Ops[I].Opcode == NdOp::CALL;
          const bool Conditional = Ops[I].Opcode == NdOp::COND_BR;
          if ((!Call && !Conditional && Ops[I].Opcode != NdOp::BRANCH) ||
              Ops[I].NumInputs < 1 || !Ops[I].Inputs[0].isConst())
            continue;
          const va_t Named = Ops[I].Inputs[0].Offset;
          // The jump over the rest of an instruction that runs under a
          // condition names no place of the image's linkage.
          if (Conditional && Named == Next)
            continue;
          bool Saves = false, Keeps = false;
          const va_t Goes = ResolveTarget(Image, Named, Saves, Keeps);
          // A jump to the function's own second way in stays in the
          // function, past the instructions its first way in starts
          // with; and linkage code that stores on the way to where a jump
          // under a condition goes is read where it stands, since it
          // stores only where the jump is taken.
          if (!Call &&
              ((Goes == Entry && Named != Entry) || (Conditional && Saves)))
            continue;
          Ops[I].Inputs[0] = NdVar::cst(Goes, Ops[I].Inputs[0].Size);
          Insn.KeepsModule |= Keeps && Call;
          if (!Saves || ModuleBytes == 0)
            continue;
          // The linkage code on the way stores the module register in the
          // slot the convention keeps for it: written out before the
          // transfer, with a temporary no instruction's own lifting has.
          constexpr uint64_t SlotAddress = UINT64_C(0x7FFFFF00);
          LowOp Address, Store;
          Address.Opcode = NdOp::INT_ADD;
          Address.Output = NdVar::tmp(SlotAddress, ModuleBytes);
          Address.addInput(NdVar::reg(StackRegisterAt, ModuleBytes));
          Address.addInput(
              NdVar::cst(static_cast<uint64_t>(ModuleSaveOffset), ModuleBytes));
          Address.Addr = Cur;
          Store.Opcode = NdOp::STORE;
          Store.addInput(Address.Output);
          Store.addInput(NdVar::reg(ModuleRegisterAt, ModuleBytes));
          Store.Addr = Cur;
          Ops.insert(Ops.begin() + I, {Address, Store});
          I += 2;
        }
      Insn.Count = static_cast<uint32_t>(Ops.size()) - Insn.First;

      // How control leaves a run of operations, from the operations.
      bool Refused = false;
      bool Floating = false;
      bool WritesVector = false;
      const auto Classify = [&](ExploredInstruction &Part, bool Whole) {
        for (uint32_t I = Part.First, E = Part.First + Part.Count; I != E;
             ++I) {
          const LowOp &Op = Ops[I];
          const bool Direct = Op.NumInputs >= 1 && Op.Inputs[0].isConst();
          // A transfer to, or through a slot at, an address that the
          // route's maps of addresses keep for themselves goes where no
          // image maps code or data.
          if (Direct &&
              (Op.Opcode == NdOp::BRANCH || Op.Opcode == NdOp::COND_BR ||
               Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
               Op.Opcode == NdOp::INDIR_BR) &&
              !isAddressKey(Op.Inputs[0].Offset)) {
            Refuse("the transfer at " + hex(Part.Address) + " names " +
                   hex(Op.Inputs[0].Offset) +
                   ", which is not an address of the image");
            Refused = true;
            return;
          }
          if (!Part.NamesUnfollowed && UnfollowedBegin != UnfollowedEnd) {
            const auto Unfollowed = [&](const NdVar &Var) {
              return Var.isReg() && Var.Offset >= UnfollowedBegin &&
                     Var.Offset < UnfollowedEnd;
            };
            Part.NamesUnfollowed = Unfollowed(Op.Output);
            for (uint8_t Input = 0; Input < Op.NumInputs; ++Input)
              Part.NamesUnfollowed |= Unfollowed(Op.Inputs[Input]);
          }
          // A value of ten bytes is x87's, a floating value however it is
          // moved.
          if (Op.Output.Size == 10)
            Floating = true;
          if (Op.Output.Size == VectorBytes && Op.Output.isReg())
            WritesVector = true;
          switch (Op.Opcode) {
          case NdOp::BRANCH:
            Part.Leaves = Transfer::Jump;
            if (Direct)
              Part.Target = Op.Inputs[0].Offset;
            else
              Part.Leaves = Transfer::IndirectJump;
            break;
          case NdOp::COND_BR:
            Part.Leaves = Transfer::ConditionalJump;
            if (Direct) {
              Part.Target = Op.Inputs[0].Offset;
            } else {
              Refuse("the conditional jump at " + hex(Cur) +
                     " has a computed target");
              Refused = true;
              return;
            }
            break;
          case NdOp::INDIR_BR:
            Part.Leaves = Transfer::IndirectJump;
            break;
          case NdOp::CALL:
            if (Direct)
              DirectCall(Part, Op.Inputs[0].Offset);
            else
              Part.Calls = true;
            break;
          case NdOp::INDIR_CALL:
            Part.Calls = true;
            // A call through a constant slot names the slot, not the
            // callee. One through a register the walk cannot follow;
            // whoever reads the function's values says where it does not
            // come back.
            if (Direct)
              Part.CallNeverReturns = neverReturnsThrough(Op.Inputs[0].Offset);
            else
              Part.CallNeverReturns = IsEndingSite(Part.Address);
            break;
          case NdOp::FLOAT_ADD:
          case NdOp::FLOAT_SUB:
          case NdOp::FLOAT_MULT:
          case NdOp::FLOAT_DIV:
          case NdOp::FLOAT_NEG:
          case NdOp::FLOAT_ABS:
          case NdOp::FLOAT_SQRT:
          case NdOp::FLOAT_EQUAL:
          case NdOp::FLOAT_NOTEQUAL:
          case NdOp::FLOAT_LESS:
          case NdOp::FLOAT_LESSEQUAL:
          case NdOp::FLOAT_ISNAN:
          case NdOp::FLOAT_INT2FLOAT:
          case NdOp::FLOAT_UINT2FLOAT:
          case NdOp::FLOAT_FLOAT2INT:
          case NdOp::FLOAT_FLOAT2UINT:
          case NdOp::FLOAT_FLOAT2FLOAT:
          case NdOp::FLOAT_TRUNC:
          case NdOp::FLOAT_CEIL:
          case NdOp::FLOAT_FLOOR:
          case NdOp::FLOAT_ROUND:
          case NdOp::FLOAT_ROUNDEVEN:
          case NdOp::FLOAT_FMA:
          case NdOp::FLOAT_MIN:
          case NdOp::FLOAT_MAX:
          case NdOp::FLOAT_MINNUM:
          case NdOp::FLOAT_MAXNUM:
            Floating = true;
            break;
          // A bitwise operation of a vector register, as x86's ANDPD and
          // XORPD clear or flip the sign of a floating value with.
          case NdOp::INT_AND:
          case NdOp::INT_OR:
          case NdOp::INT_XOR:
            if (Op.Output.Size > 8)
              Floating = true;
            break;
          case NdOp::INTRINSIC:
            Function.Intrinsics = true;
            Part.Intrinsic = 1;
            if ((Image.Arch == Arch::SPU || Image.ARMGameBoyAdvance) &&
                isArchitecturalNoReturn(Op))
              Part.Leaves = Transfer::Stop;
            break;
          case NdOp::RETURN:
            Part.Leaves = Transfer::Return;
            if (ReturnPops)
              Part.Pops = static_cast<uint16_t>(ReturnPops(
                  CodeBytes + (Cur - CodeBase), static_cast<unsigned>(Size)));
            break;
          default:
            break;
          }
        }
        if (Part.NamesUnfollowed) {
          if (Whole && Image.Arch == Arch::X64 && !Part.Calls &&
              Part.Leaves == Transfer::None && Part.First == 0 &&
              Part.Count == Ops.size() && Part.StackIn == Part.StackOut &&
              bindMMXContext(Image, Part.Address, Ops)) {
            // The pending-exception check carries this occurrence's PC.
            Vacant = nullptr;
            Part.NamesUnfollowed = false;
            Function.Intrinsics = true;
            Part.Intrinsic = true;
            Part.Count = static_cast<uint32_t>(Ops.size());
          } else
            Function.UsesUnfollowed = true;
        }
        Function.Floating |= Floating;
        Function.WritesVectors |= WritesVector && VectorBytes;
        if (Whole && Part.Leaves == Transfer::None && !Part.Calls &&
            Dec.isFunctionTerminator(DI)) {
          // BUG and WARN use the same instruction. Only the exact warning
          // site can resume, and only with a complete successor before the
          // next entry. Never cache that decision by instruction word.
          const auto *Kernel = Image.AArch64LinuxKernel.get();
          const bool Warning =
              Kernel && Image.Arch == Arch::AArch64 && Size == 4 &&
              Available >= 8 && Dec.isResumableTrap(DI) &&
              llvm::support::endian::read32le(BytesHere) ==
                  kAArch64LinuxBugWord &&
              Kernel->isWarningAt(Cur, Image) &&
              !Kernel->isReplacementStorage(Next) && Image.isCodeAddress(Next);
          if (!Warning)
            Part.Leaves = Transfer::Stop;
        }
      };
      // Where the walk goes on from it; false when it does not run on.
      const auto Follow = [&](ExploredInstruction &Part) {
        switch (Part.Leaves) {
        case Transfer::None:
          return !Part.CallNeverReturns;
        case Transfer::ConditionalJump:
        case Transfer::Jump: {
          std::optional<InstructionMode> Mode;
          if (ModeByAddress) {
            const auto Contract =
                Part.GuardsNext ? LowInstructionTargetMode::Preserve
                                : Dec.controlTargetMode(DI, Dec.currentMode());
            auto Target = canonicalizeLowControlTarget(
                Part.Target, Dec.currentMode(), Contract,
                getTargetRegInfo(Image.Arch).addressRegisterBytes());
            if (!Target) {
              Refuse(llvm::toString(Target.takeError()));
              Refused = true;
              return false;
            }
            Part.Target = Target->Address;
            Mode = Target->Mode;
          }
          FollowTarget(Part, Mode);
          return Part.Leaves == Transfer::ConditionalJump;
        }
        case Transfer::IndirectJump:
          if (ModeByAddress)
            JumpModes.try_emplace(Part.Address, Dec.currentMode(),
                                  Dec.controlTargetMode(DI, Dec.currentMode()));
          return false;
        case Transfer::Return:
        case Transfer::Stop:
          return false;
        }
        return false;
      };

      // An instruction that runs only where a condition holds is lifted as
      // a jump over the rest of its own operations where it does not.
      if (GuardsInstructions) {
        uint32_t End = Insn.First + Insn.Count;
        uint32_t Guard = End;
        for (uint32_t I = Insn.First; I + 1 < End; ++I)
          if (Ops[I].Opcode == NdOp::COND_BR && Ops[I].NumInputs == 2 &&
              Ops[I].Inputs[0].isConst() && Ops[I].Inputs[0].Offset == Next) {
            Guard = I;
            break;
          }
        // A jump over the rest that is never taken, as the lifter writes
        // a call that links whatever its condition, is no jump; one that
        // is always taken leaves nothing of the rest to run.
        if (Guard != End)
          if (const std::optional<bool> Skips =
                  fixedCondition(llvm::ArrayRef<LowOp>(Ops).slice(
                                     Insn.First, Guard - Insn.First),
                                 Ops[Guard].Inputs[1])) {
            if (*Skips)
              for (uint32_t I = Guard; I != End; ++I)
                Ops[I] = LowOp();
            else
              Ops[Guard] = LowOp();
            Guard = End;
          }
        // The same of a jump the instruction ends with: one whose
        // condition is written with constants always goes, or never.
        if (Guard == End && Insn.Count != 0 &&
            Ops[End - 1].Opcode == NdOp::COND_BR && Ops[End - 1].NumInputs == 2)
          if (const std::optional<bool> Goes = fixedCondition(
                  llvm::ArrayRef<LowOp>(Ops).slice(Insn.First, Insn.Count - 1),
                  Ops[End - 1].Inputs[1])) {
            const NdVar Destination = Ops[End - 1].Inputs[0];
            Ops[End - 1] = LowOp();
            if (*Goes) {
              Ops[End - 1].Opcode = NdOp::BRANCH;
              Ops[End - 1].addInput(Destination);
            }
          }
        // Instructions right after one another under one condition, or
        // under its opposite, with the flags as they were, need one test:
        // each runs where the first runs or where it does not. A part of
        // such a run leads to the next part that runs with it, and past
        // the run where none does.
        const uint16_t AllStates =
            static_cast<uint16_t>((1u << (1u << (FlagEnd - FlagBegin))) - 1);
        const auto WritesFlags = [&](const LowOp &Op) {
          return Op.Output.isReg() && Op.Output.Offset < FlagEnd &&
                 Op.Output.Offset + Op.Output.Size > FlagBegin;
        };
        const auto LeadTo = [&](size_t Part, va_t To) {
          ExploredInstruction &From = Instructions[Part];
          const NdVar Destination = NdVar::cst(
              To, getTargetRegInfo(Image.Arch).addressRegisterBytes());
          if (From.GuardsNext) {
            From.Target = To;
            Function.Ops.edit(From).back().Inputs[0] = Destination;
          } else {
            // What calls, or leaves on its own, leads nowhere else.
            if (From.Calls || (From.Leaves != Transfer::None && !From.Threaded))
              return;
            // The operation kept to spare after what the part does.
            LowOp Last;
            From.Threaded = From.Address + From.Size != To;
            if (From.Threaded) {
              Last.Opcode = NdOp::BRANCH;
              Last.addInput(Destination);
            }
            Function.Ops.replaceLast(From, Last);
            From.Leaves = From.Threaded ? Transfer::Jump : Transfer::None;
            From.Target = From.Threaded ? To : InvalidVA;
            if (!From.Threaded)
              return;
          }
          From.LeavesFunction = startsAnotherFunction(To);
          if (!From.LeavesFunction)
            Pending.push_back({To, Dec.currentMode()});
        };
        // The instruction joins the run: with \p Same it runs where the
        // first of the run does, without it where that one is jumped over;
        // \p Changes says that nothing may join after it.
        const auto Join = [&](bool Same, bool Changes) {
          Ops.emplace_back();
          ++Insn.Count;
          Insn.Joined = true;
          const size_t With =
              Run.Last[Same] != NoPart ? Run.Last[Same] : Run.Guard;
          const size_t Other =
              Run.Last[!Same] != NoPart ? Run.Last[!Same] : Run.Guard;
          LeadTo(With, Cur);
          LeadTo(Other, Next);
          Run.Last[Same] = Instructions.size();
          Run.End = Next;
          Run.Open = !Changes;
        };
        if (Guard != End && Guard + 2 == End &&
            Ops[Guard + 1].Opcode == NdOp::BRANCH &&
            Ops[Guard + 1].NumInputs >= 1 &&
            Ops[Guard + 1].Inputs[0].isConst() && Guard != Insn.First &&
            Ops[Guard - 1].Opcode == NdOp::BOOL_NOT &&
            Ops[Guard - 1].Output == Ops[Guard].Inputs[1]) {
          // A jump under a condition: over the jump where the condition
          // fails is to the jump's destination where it holds.
          Ops[Guard].Inputs[0] = Ops[Guard + 1].Inputs[0];
          Ops[Guard].Inputs[1] = Ops[Guard - 1].Inputs[0];
          Ops.pop_back();
          --Insn.Count;
          Run.Open = false;
        } else if (Guard != End) {
          // Anything else under a condition is two parts: the jump over
          // it, one byte long, and the rest, which is what runs. Nothing
          // the rest reads may come from before the jump but registers.
          if (Image.Arch == Arch::SPU)
            holdSPUGuardedTarget(llvm::MutableArrayRef<LowOp>(Ops).slice(
                Insn.First, Insn.Count));
          llvm::SmallVector<NdVar, 8> Written;
          bool Changes = false;
          // A value the rest reads that was made before the jump, as the
          // address a return under a condition goes to, is made again in
          // the rest, by the operations that made it, where no register
          // they read changes in between.
          llvm::SmallVector<uint32_t, 4> Again;
          const auto MadeBefore = [&](const NdVar &Var) {
            llvm::SmallVector<NdVar, 4> Wanted{Var};
            for (uint32_t I = Guard; I-- != Insn.First && !Wanted.empty();) {
              const LowOp &Op = Ops[I];
              const auto *Found = llvm::find_if(Wanted, [&](const NdVar &W) {
                return Op.Output.isTemp() && W.Offset == Op.Output.Offset;
              });
              if (Found == Wanted.end())
                continue;
              Wanted.erase(Found);
              if (Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::INTRINSIC ||
                  Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
                return false;
              for (uint8_t Input = 0; Input < Op.NumInputs; ++Input) {
                const NdVar &Read = Op.Inputs[Input];
                if (Read.isTemp())
                  Wanted.push_back(Read);
                // A register it reads must still hold that at the jump.
                if (Read.isReg())
                  for (uint32_t Later = I + 1; Later <= Guard; ++Later)
                    if (Ops[Later].Output.isReg() &&
                        Ops[Later].Output.Offset < Read.Offset + Read.Size &&
                        Read.Offset <
                            Ops[Later].Output.Offset + Ops[Later].Output.Size)
                      return false;
              }
              if (!llvm::is_contained(Again, I))
                Again.push_back(I);
            }
            return Wanted.empty();
          };
          for (uint32_t I = Guard + 1; I != End; ++I) {
            const LowOp &Op = Ops[I];
            for (uint8_t Input = 0; Input < Op.NumInputs; ++Input)
              if (Op.Inputs[Input].isTemp() &&
                  llvm::none_of(Written, [&](const NdVar &Var) {
                    return Var.Offset == Op.Inputs[Input].Offset;
                  })) {
                if (!MadeBefore(Op.Inputs[Input]))
                  return Refuse("the instruction at " + hex(Cur) +
                                " runs under a condition that shares a "
                                "value with what it does");
                Written.push_back(Op.Inputs[Input]);
              }
            if (Op.Output.isTemp())
              Written.push_back(Op.Output);
            // What the conditions after it read is no longer what this
            // one read.
            Changes |= Op.Opcode == NdOp::CALL ||
                       Op.Opcode == NdOp::INDIR_CALL || WritesFlags(Op);
          }
          if (!Again.empty()) {
            llvm::sort(Again);
            llvm::SmallVector<LowOp, 4> Copies;
            for (uint32_t I : Again)
              Copies.push_back(Ops[I]);
            Ops.insert(Ops.begin() + Guard + 1, Copies.begin(), Copies.end());
            End += static_cast<uint32_t>(Copies.size());
            Insn.Count += static_cast<uint32_t>(Copies.size());
          }
          // Where the jump over it is taken, by the state of the flags.
          const std::optional<uint16_t> Skips =
              flagTable(llvm::ArrayRef<LowOp>(Ops).slice(
                            Insn.First + 1, Guard - Insn.First - 1),
                        Ops[Guard].Inputs[1], FlagBegin, FlagEnd);
          if (Run.Open && Skips && Cur == Run.End &&
              (*Skips == Run.Skips || *Skips == (AllStates & ~Run.Skips))) {
            // Its own test goes: everything after the operation that sets
            // the program counter, up to the jump.
            for (uint32_t I = Insn.First + 1; I <= Guard; ++I)
              Ops[I] = LowOp();
            Join(*Skips == Run.Skips, Changes);
          } else {
            ExploredInstruction Rest = Insn;
            Insn.Size = 1;
            Insn.Count = Guard + 1 - Insn.First;
            Insn.Leaves = Transfer::ConditionalJump;
            Insn.Target = Next;
            Insn.GuardsNext = true;
            Follow(Insn);
            if (Refused)
              return;
            Run.Guard = Instructions.size();
            Function.Ops.append(Insn, Ops);
            Function.Writes |= cellsWritten(Function.Ops[Insn]);
            Instructions.push_back(Insn);
            Rest.Address = Cur + 1;
            Rest.Size = static_cast<uint16_t>(Size - 1);
            Rest.First = Guard + 1;
            Ops.emplace_back();
            Rest.Count = End + 1 - Rest.First;
            Insn = Rest;
            Run.Open = Skips && !Changes;
            Run.Skips = Skips ? *Skips : 0;
            Run.Last[1] = Instructions.size();
            Run.Last[0] = NoPart;
            Run.End = Next;
          }
        } else if (Run.Open && Cur == Run.End) {
          // An instruction that changes registers only where a condition
          // holds, by choosing between the new value and the old one, does
          // nothing where it does not hold: it joins a run as one with a
          // test of its own does.
          bool Chooses = true, Changes = false;
          const NdVar *Chooser = nullptr;
          for (uint32_t I = Insn.First + 1; I != End && Chooses; ++I) {
            const LowOp &Op = Ops[I];
            if (Op.Opcode == NdOp::NOP)
              continue;
            if (Op.Opcode != NdOp::SELECT) {
              Chooses = Op.Output.isTemp() && Op.Opcode != NdOp::LOAD &&
                        Op.Opcode != NdOp::INTRINSIC;
              continue;
            }
            Chooses = Op.Output.isReg() && Op.NumInputs == 3 &&
                      Op.Inputs[2] == Op.Output &&
                      (!Chooser || *Chooser == Op.Inputs[0]);
            Chooser = &Op.Inputs[0];
            Changes |= WritesFlags(Op);
          }
          const std::optional<uint16_t> Runs =
              Chooses && Chooser
                  ? flagTable(llvm::ArrayRef<LowOp>(Ops).slice(Insn.First + 1,
                                                               Insn.Count - 1),
                              *Chooser, FlagBegin, FlagEnd)
                  : std::nullopt;
          if (Runs && ((AllStates & ~*Runs) == Run.Skips || *Runs == Run.Skips))
            Join(*Runs != Run.Skips, Changes);
          else if (Chooses && !Chooser)
            // It changes no register and no memory, as the instruction
            // that only says which ones after it are conditional: it runs
            // on either side to no effect.
            Join(/*Same=*/true, /*Changes=*/false);
          else
            Run.Open = false;
        } else {
          Run.Open = false;
        }
      }

      Classify(Insn, /*Whole=*/true);
      if (Refused)
        return;
      // An x64 entry may start in the literal of a store. Only show
      // both streams if a conditional branch already reaches beyond the
      // store or both streams provably rejoin at the next store's end.
      if (Straddles && Listing && Image.Format == BinaryFormat::COFF &&
          Image.Arch == Arch::X64 && Insn.Leaves == Transfer::None &&
          !Insn.Calls && x64StoreLiteral(DI, Boundary - Cur)) {
        const auto After =
            std::upper_bound(Entries.begin(), Entries.end(), Boundary);
        const va_t Limit = After == Entries.end() ? InvalidVA : *After;
        const bool BranchJoins =
            !Function.OverlappingEntry && Pending.size() > PendingAtStart &&
            Pending.back().Address >= Next &&
            Pending.back().Address < std::min(CodeEnd, Limit);
        if (BranchJoins ||
            (Relocations.Addresses.empty() && Relocations.Scalars.empty() &&
             sharedStoreEnd(Image, BytesHere, Cur, Boundary, Next,
                            std::min({CodeEnd, CodeLimit, Limit}),
                            StoreChecksLeft, InstructionBudget))) {
          Function.OverlappingEntry = true;
          Boundary = boundaryFrom(After);
        }
      }
      if (Straddles && Next > Boundary &&
          (Insn.Leaves == Transfer::ConditionalJump ||
           (Insn.Leaves == Transfer::None && !Insn.CallNeverReturns))) {
        std::string Why = "the instruction at " + hex(Cur) +
                          " runs into the function at " + hex(Boundary);
        if (DescribeCrossing(Why) || EndPath(Why))
          break;
        return Refuse(std::move(Why));
      }
      const bool Continues = Follow(Insn);
      if (Refused)
        return;
      // No later evaluation can make this an independent page. Keep the
      // final check as well for fall-throughs and instructions added in runs.
      if (NeedsProgram(Insn))
        return RefuseProgram();
      // An operation written in place of a lifted one has no address, and
      // belongs to this instruction alone.
      const auto AsLifted = [&, Lifted = llvm::ArrayRef<LowOp>(Ops).slice(
                                    Insn.First, Insn.Count)] {
        return llvm::all_of(
            Lifted, [&](const LowOp &Op) { return Op.Addr == DI.Addr; });
      };
      if (KeepsRuns)
        Function.Ops.appendRuns(Insn, Ops, Runs);
      else
        Function.Ops.append(Insn, Ops);
      const uint64_t Writes = cellsWritten(Function.Ops[Insn]);
      Function.Writes |= Writes;
      if (Control.Slot && !Insn.Intrinsic && Relocations.Addresses.empty() &&
          Relocations.Scalars.empty() && Unrelocated(Cur, Insn.Size) &&
          AsLifted()) {
        if (Arm64)
          KernelTemplates.rememberControl(Control, DI, Function.Ops[Insn],
                                          Writes);
        else
          Templates.rememberControl(Control, DI, Function.Ops[Insn], Writes);
      }
      if (Vacant && Insn.Size <= Available && Insn.Leaves == Transfer::None &&
          Relocations.Addresses.empty() && Relocations.Scalars.empty() &&
          Unrelocated(Cur, Insn.Size) && AsLifted()) {
        if (!Arm64)
          Templates.remember(*Vacant, Word, BytesHere, DI, Function.Ops[Insn],
                             Floating, Insn.Calls, Insn.Intrinsic, WritesVector,
                             Writes);
        else if (!Floating && !Insn.Calls && !Insn.Intrinsic && !WritesVector)
          KernelTemplates.remember(*Vacant, Word, DI, Function.Ops[Insn],
                                   Writes);
      }
      Instructions.push_back(Insn);
      if (!Continues)
        break;
      AfterCall = Insn.Calls;
      if (Image.Arch == Arch::ARM && DI.Raw && DI.Raw->detail)
        if (const auto Read = armLiteralRange(*DI.Raw, Dec.currentMode(),
                                              Image.ARMGameBoyAdvance);
            Read && Literals.size() < limits::kMaxFunctionLiterals)
          Literals.push_back(*Read);
      Incoming = Dec.currentMode();
      Cur = Next;
    }
  }
  // A page cannot be published with no work left, even if the last
  // instruction ended a path. Stop before ordering and evaluating it.
  // Ordinary walks using a counter can still spend the last instruction.
  if (Request != ViewRead::None && InstructionBudget && !*InstructionBudget)
    return RefuseBudget();
  if (LeavesUnderCondition)
    for (size_t I = 0, Count = Instructions.size(); I != Count; ++I)
      splitLeavingJump(Function, I);
  Function.orderInstructions(Seen.empty() ? SeenWords.size() * 64 : 0);
  for (size_t I = 1; I < Instructions.size(); ++I) {
    const auto &A = Instructions[I - 1];
    const auto &B = Instructions[I];
    const va_t End = A.Address + A.Size;
    if (End <= B.Address)
      continue;
    // The listing can follow separately reached x86 streams. Every
    // fallthrough must land on a recorded start, including when several
    // instructions on one path lie inside a single instruction on another.
    // A zero-length stop at an interior target owns no bytes. This also
    // holds when the retry stopped before a call with unproved cleanup.
    // Keep its diagnostic on that edge without splitting the other path.
    // For an interior target in another function, prefer stopping at the
    // shared boundary over absorbing the other function's instruction stream.
    if (Listing && Image.Arch == Arch::X86 &&
        Image.Format == BinaryFormat::COFF && A.Size &&
        (B.Size || (B.Gap && B.Leaves == Transfer::Stop &&
                    (InteriorStackStops || !stopsBeforeStackUse(B.Address)) &&
                    inEntryRange(B.Address))) &&
        (!A.fallsThrough() || Function.indexOf(End) != UINT32_MAX) &&
        (!B.fallsThrough() ||
         Function.indexOf(B.Address + B.Size) != UINT32_MAX)) {
      Function.OverlappingStreams = true;
      continue;
    }
    // An x64 branch may enter immediately after a REX prefix. Both
    // instructions must have decoded and lifted independently and must
    // fall through to the very same instruction, not into each other.
    if (Image.Arch == Arch::X64 && B.Address == A.Address + 1 &&
        End == B.Address + B.Size && I + 1 < Instructions.size() &&
        Instructions[I + 1].Address == End && !A.Calls && !B.Calls &&
        !A.FallsIntoEntry && !B.FallsIntoEntry && !A.Gap && !B.Gap &&
        A.Leaves == Transfer::None && B.Leaves == Transfer::None) {
      const auto Bytes = readImmutableCodeBytes(Image, A.Address, A.Size);
      if (Bytes && (Bytes->front() & 0xf0) == 0x40)
        continue;
    }
    return Refuse("the instructions at " + hex(A.Address) + " and " +
                  hex(B.Address) + " overlap");
  }
}

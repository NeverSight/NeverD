//===- MedABIPassI386.cpp - i386 call-ABI recovery steps ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The i386 policy of recoverCallAbi.  cdecl passes every argument on the
/// stack, and clang constant-propagates an argument the callee never reads
/// into it without storing the argument's slot (a variadic `vfn(3, &G..)`
/// whose count is folded into the callee never stores arg0).  The real stack
/// arguments then start at slot 1 with slot 0 empty, and a strict first-gap
/// cutoff would drop them all.  An ordinary call, and a forwarder whose
/// first slot is always present, keeps the strict cutoff.
///
//===----------------------------------------------------------------------===//

#include "../MedABIPassDetail.h"

#include "neverd/Limits.h"
#include "neverd/ir/low/RegistrationABI.h"
#include "neverd/ir/med/MedCallingConvDetail.h"
#include "neverd/ir/med/X86/I386Onexit.h"
#include "neverd/ir/med/X86/X86RegistrationCall.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/COFF/RuntimeProviders.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/Endian.h"

#include <algorithm>

namespace neverd {

namespace {

/// A callee pop can leave just the alignment adjustment for the caller.
/// Require the caller's own additions (including POP) to restore the entire
/// frame from the exact ESP used at the call.
bool releasesI386Frame(const AbiCallContext &C, const MedVar &SP) {
  const auto &Ops = C.Blk.Ops;
  if (Ops.back().Opcode != NdOp::RETURN)
    return false;
  // Only the last indirect call in a block can scan the epilogue backwards.
  const auto Tail = llvm::ArrayRef(Ops).drop_front(C.CallIdx + 1).drop_back();
  for (const auto &Op : Tail)
    if (Op.Opcode == NdOp::INDIR_CALL ||
        (Op.Opcode != NdOp::CALL && isAbiRecoveryBarrier(Op)))
      return false;
  auto Left = static_cast<uint64_t>(C.Func.FrameSize);
  std::optional<MedVar> Need;
  for (const auto &Op : llvm::reverse(Tail)) {
    const bool WritesSP =
        Op.Output.Kind == MedVar::Reg && Op.Output.RegOff == C.TRI.StackPointer;
    if (!WritesSP && (!Need || Op.Output != *Need))
      continue;
    if (Op.Dead || Op.Output.Size != SP.Size || (Need && Op.Output != *Need) ||
        !Op.NumInputs || Op.Inputs[0].Size != SP.Size)
      return false;
    const auto &From = Op.Inputs[0];
    if (Op.Opcode == NdOp::INT_ADD && Op.NumInputs == 2 &&
        (From.Kind == MedVar::Temp ||
         (From.Kind == MedVar::Reg && From.RegOff == C.TRI.StackPointer)) &&
        Op.Inputs[1].isConst() && Op.Inputs[1].ConstVal <= Left)
      Left -= Op.Inputs[1].ConstVal;
    else if (Op.Opcode != NdOp::COPY || Op.NumInputs != 1 ||
             From.Kind != MedVar::Temp)
      return false;
    Need = From;
  }
  return !Left && Need == SP;
}

} // namespace

void settleI386StackAddressCall(const AbiCallContext &C, MedCallInfo &Info) {
  const int64_t Word = C.TRI.PointerSize;
  const auto &Ops = C.Blk.Ops;
  const auto &Call = Ops[C.CallIdx];
  if (C.Func.SkippedSSA || !C.Func.CompleteLiftCoverage ||
      !C.Blk.ExceptionalSuccs.empty() || Call.DoesNotReturn ||
      C.Func.FrameSize < 2 * Word || Call.Dead || Call.IsTailCall ||
      Call.Opcode != NdOp::INDIR_CALL || Call.NumInputs != 1 ||
      Call.CalleeRegisterArgs >= 0 || Call.SourceCallHint ||
      Call.ExactArguments || Info.TargetAddr || Info.SourceCallHint ||
      Info.SourceCalleeType || Info.ArgumentsInCalleeRegisterOrder ||
      Info.ArgumentsFromPrototype || Info.StackArgumentsCounted ||
      Info.VarArgFixedCount >= 0 || Info.IntegerRegisterArgCount != 0 ||
      Info.FloatingRegisterArgCount != 0 || Info.Args.size() != 2 ||
      !Info.ArgReadBytes.empty() || Info.StackArgumentSlotBytes != Word ||
      Info.StackArgumentOffsets.size() != 2 ||
      Info.StackArgumentOffsets[0] != 0 || Info.StackArgumentOffsets[1] != Word)
    return;

  // Look through only the operations constructing the two store addresses.
  // In reverse order the words must be at ESP and ESP + sizeof(word).
  const int Begin = std::max(0, C.CallIdx - limits::kCallArgStoreScanWindow);
  int I = C.CallIdx;
  int SecondStore = -1;
  size_t K = 0;
  for (; I > Begin; --I) {
    const auto &Op = Ops[I - 1];
    if (Op.Dead || Op.Addr == InvalidVA)
      return;
    if (Op.Output.Kind == MedVar::Reg && Op.Output.Size)
      break;
    if (Op.Opcode == NdOp::STORE) {
      if (K == Info.Args.size() || Op.NumInputs != 2 ||
          Op.MemoryOrdering != NdMemoryOrdering::None ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          C.CallStackOffset(Op.Inputs[0]) != Info.StackArgumentOffsets[K] ||
          Op.Inputs[1].Size != Word || Info.Args[K].Size != Word ||
          Op.Inputs[1] != Info.Args[K])
        return;
      if (K == 1)
        SecondStore = I - 1;
      ++K;
    } else if (Op.Output.Kind != MedVar::Temp ||
               (Op.Opcode != NdOp::INT_ZEXT && Op.Opcode != NdOp::INT_ADD &&
                Op.Opcode != NdOp::COPY))
      return;
  }
  if (I == Begin || K != Info.Args.size())
    return;
  const auto &Base = Ops[--I];
  if (Base.Opcode != NdOp::COPY || Base.NumInputs != 1 ||
      Base.Output.RegOff != x86reg::RCX || Base.Output.Size != Word)
    return;
  const auto &SP = Base.Inputs[0];
  if (SP.Kind != MedVar::Reg || SP.RegOff != C.TRI.StackPointer ||
      SP.Size != Word || C.CallStackOffset(SP) != 0 ||
      !releasesI386Frame(C, SP))
    return;

  // EDX forwarded into the second word is scratch. A fresh load into EDX
  // used nowhere in the setup is an independent register input. In that
  // case the words initialize the object the call receives through ECX.
  while (I > Begin) {
    const auto &Def = Ops[--I];
    if (Def.Dead || Def.Addr == InvalidVA || isAbiRecoveryBarrier(Def) ||
        Def.Opcode == NdOp::STORE)
      return;
    if (Def.Output.Kind != MedVar::Reg || !Def.Output.Size)
      continue;
    if (Def.Output.RegOff != x86reg::RDX || Def.Output.Size != Word ||
        Def.Opcode != NdOp::COPY || Def.NumInputs != 1 ||
        Def.Inputs[0].Size != Word)
      return;
    const MedVar &Value = Def.Inputs[0];
    if (Value.Kind != MedVar::Temp && Value.Kind != MedVar::Param &&
        Value.Kind != MedVar::Reg)
      return;
    // In particular, EDX can hold the target or the base of a target
    // load. An equal store alone does not establish argument order.
    const bool Forwarded = Info.Args[1] == Value;
    for (int J = I + 1; J <= C.CallIdx; ++J)
      for (unsigned N = 0; N < Ops[J].NumInputs; ++N)
        if (!(Forwarded && J == SecondStore && N == 1) &&
            (Ops[J].Inputs[N] == Value || Ops[J].Inputs[N] == Def.Output))
          return;
    if (Forwarded) {
      Info.StackAddressSetup = true;
      return;
    }
    if (Value.Kind != MedVar::Temp || I == Begin)
      return;
    const auto &Load = Ops[I - 1];
    if (Load.Dead || Load.Opcode != NdOp::LOAD || Load.NumInputs != 1 ||
        Load.Addr != Def.Addr || Load.Output != Value ||
        Load.Output.Size != Word ||
        Load.MemoryOrdering != NdMemoryOrdering::None ||
        Load.MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return;
    Info.Args = {SP, Value};
    Info.StackArgumentOffsets.clear();
    Info.IntegerRegisterArgCount = 2;
    Info.StackAddressSetup = true;
    return;
  }
}

bool recoverI386RegistrationCookieCall(const MedFunc &Func,
                                       const MedBlock &Block, size_t CallIndex,
                                       const TargetRegInfo &TRI,
                                       MedCallInfo &Info) {
  if (!Func.ExceptionMetadata || !Func.RegistrationStates || Func.SkippedSSA ||
      CallIndex >= Block.Ops.size())
    return false;
  const auto &EH = *Func.ExceptionMetadata;
  const auto &States = *Func.RegistrationStates;
  const auto &Call = Block.Ops[CallIndex];
  const bool CxxCookies =
      EH.Encoding == ExceptionEncoding::X86CxxFuncInfo && EH.Cxx &&
      EH.Personality == ExceptionPersonality::CxxFrameHandler3 &&
      !States.CxxCookieConditions.empty() &&
      States.CxxCookieConditions.size() <= 2 && States.SecurityCookieVA &&
      States.SecurityCookieVA <= UINT32_MAX - 3;
  if (!EH.Registration || EH.ParseStatus != ExceptionParseStatus::Complete ||
      (EH.Encoding != ExceptionEncoding::X86ScopeTableEH4 && !CxxCookies) ||
      Func.Entry != EH.CodeRange.Begin || !States.SecurityCookiesComplete ||
      States.CookieChecks.size() > limits::kMaxRegistrationEHRecords ||
      !States.CookieCheckVA || States.CookieCheckVA > UINT32_MAX || Call.Dead ||
      Call.Opcode != NdOp::CALL || Call.NumInputs != 1 ||
      !Call.Inputs[0].isConst() || Call.Inputs[0].Size != 4 ||
      Call.Inputs[0].ConstVal != States.CookieCheckVA || Call.OriginSeq < 0 ||
      Call.ExactArguments || Call.SourceCallHint || Call.DoesNotReturn)
    return false;
  const RegistrationCookieCheck *Check = nullptr;
  for (const auto &Candidate : States.CookieChecks)
    if (Candidate.Address == Call.Addr && Candidate.OpSeq == Call.OriginSeq) {
      if (Check)
        return false;
      Check = &Candidate;
    }
  if (!Check || Call.Addr < Block.StartAddr || Check->EndAddress <= Call.Addr ||
      Check->EndAddress > Block.EndAddr ||
      !EH.ownsCode({Call.Addr, Check->EndAddress}))
    return false;
  size_t Work = 0;
  bool Found = false;
  for (const auto &CurrentBlock : Func.Blocks)
    for (const auto &Current : CurrentBlock.Ops) {
      if (++Work > limits::kMaxRegistrationEHStateWork)
        return false;
      if (Current.Addr != Call.Addr || Current.OriginSeq != Call.OriginSeq)
        continue;
      if (Found || &Current != &Call || &CurrentBlock != &Block)
        return false;
      Found = true;
    }
  if (!Found)
    return false;

  // The LowIR receipt proves the checker and its decoded cookie input. Use
  // current SSA definitions for that input; EDX, XMM values and private stack
  // spills are not additional arguments of the compiler's cookie protocol.
  static constexpr uint64_t CookieRegisters[] = {x86reg::RCX};
  auto Layout = TRI.integerArgumentLayout(BinaryFormat::COFF);
  Layout.Registers = CookieRegisters;
  std::optional<MedVar> Argument;
  for (size_t I = CallIndex; I != 0; --I) {
    const auto &Op = Block.Ops[I - 1];
    if (isAbiRecoveryBarrier(Op, /*RegistersOnly=*/true))
      break;
    if (Op.Output.Kind == MedVar::Reg && Op.Output.RegOff == x86reg::RCX &&
        Op.Output.Size == 4) {
      Argument = argRegSourceValueInBlock(Block, I - 1, TRI, Layout);
      break;
    }
  }
  if (!Argument)
    Argument =
        findReachingArgReg(Func, TRI, Arch::X86, Block.Id, 0, Layout,
                           /*AllowUnknownLiveIn=*/false, nullptr, nullptr,
                           static_cast<int>(CallIndex), BinaryFormat::COFF);
  if (!Argument || Argument->Size != 4 || Argument->Kind == MedVar::Unspecified)
    return false;
  Info.Args = {*Argument};
  Info.IntegerRegisterArgCount = 1;
  Info.FloatingRegisterArgCount = 0;
  Info.ArgumentsInCalleeRegisterOrder = true;
  Info.StackArgumentSlotBytes = 4;
  return true;
}

std::optional<RegistrationCookieCallABI>
registrationCookieCallABI(const BinaryImage &Image, const MedFunc &Func,
                          const MedBlock &Block, size_t CallIndex) {
  MedCallInfo Info;
  if (Image.Arch != Arch::X86 || Image.Format != BinaryFormat::COFF ||
      Image.Bits != Bitness::Bits32 ||
      Func.Blocks.size() > limits::kMaxRegistrationEHRecords ||
      !recoverI386RegistrationCookieCall(Func, Block, CallIndex,
                                         getTargetRegInfo(Arch::X86), Info))
    return std::nullopt;
  const auto &Call = Block.Ops[CallIndex];
  const auto &States = *Func.RegistrationStates;
  const auto *Check = States.cookieCheck(Call.Addr, Call.OriginSeq);
  const auto Success = coff_loader::getCheckedX86CookieCheckSuccessPath(
      Image, States.CookieCheckVA);
  if (!Check || Call.Addr > UINT32_MAX - 5 ||
      Check->EndAddress != Call.Addr + 5 || !Success ||
      Success->SecurityCookieVA != States.SecurityCookieVA ||
      !hasCheckedX86RegistrationDirectCallBytes(Image, Call.Addr,
                                                States.CookieCheckVA))
    return std::nullopt;
  return RegistrationCookieCallABI{Info.Args.front(), States.CookieCheckVA,
                                   Success->SecurityCookieVA};
}

namespace {

// This Win32 CRT initializer falls through INT3 into a filter wrapper
// when execution resumes. The wrapper consumes two more stack words
// and may read the saved ESI. They are not inputs to either normal exit.
// Check every instruction on those paths, including the leaf called to
// query startup state and both calls through the UCRT table import.
bool checkedOnexitCode(const BinaryImage &Image, va_t Start, unsigned Size) {
  return Start >= Image.Base && Start <= UINT32_MAX - Size &&
         Image.isCodeRange(Start, Size) && !Image.hasBytePatchIn(Start, Size) &&
         !Image.functionHasBytePatch(Start);
}

bool onexitImport(const BinaryImage &Image, va_t Target, llvm::StringRef Name,
                  bool (*Provider)(llvm::StringRef)) {
  if (!checkedOnexitCode(Image, Target, 6))
    return false;
  const auto *Jump = Image.readVA(Target, 6);
  if (!Jump || Jump[0] != 0xff || Jump[1] != 0x25)
    return false;
  const auto Slot = llvm::support::endian::read32le(Jump + 2);
  const auto *I = Image.findImportAt(Slot);
  return I && I->IATAddr == Slot && !I->IsDelayImport && I->Name == Name &&
         Provider(I->Module) && Image.isValidImportStorageSlot(Slot, Name) &&
         !Image.ConflictingImportStorageSlots.count(Slot) &&
         !Image.hasBytePatchIn(Slot, sizeof(uint32_t));
}

bool checkedOnexitInitializer(const BinaryImage &Image, va_t Entry) {
  // End just after the breakpoint. Nothing below assumes it is terminal.
  constexpr unsigned Size = 135;
  const auto *Code = Image.readVA(Entry, Size);
  if (!Code || Code[0] != 0x55 || !checkedOnexitCode(Image, Entry, Size))
    return false;
  const auto Match = [&](unsigned Off, llvm::ArrayRef<uint8_t> Bytes) {
    return llvm::ArrayRef(Code + Off, Bytes.size()) == Bytes;
  };
  const auto Word = [&](unsigned Off) {
    return llvm::support::endian::read32le(Code + Off);
  };
  const auto Target = [&](unsigned Call) {
    return Entry + Call + 5 + static_cast<int32_t>(Word(Call + 1));
  };
  if (!Match(0, {0x55, 0x8b, 0xec, 0x80, 0x3d}) ||
      !Match(9, {0,    0x74, 4,    0xb0, 1,    0x5d, 0xc3, 0x56, 0x8b, 0x75, 8,
                 0x85, 0xf6, 0x74, 5,    0x83, 0xfe, 1,    0x75, 0x62, 0xe8}) ||
      !Match(34, {0x85, 0xc0, 0x74, 0x26, 0x85, 0xf6, 0x75, 0x22, 0x68}) ||
      Code[47] != 0xe8 || !Match(52, {0x59, 0x85, 0xc0, 0x75, 15, 0x68}) ||
      Code[62] != 0xe8 ||
      !Match(67, {0x59, 0x85, 0xc0, 0x74, 0x2b, 0x32, 0xc0, 0xeb, 0x30, 0x83,
                  0xc9, 0xff}) ||
      !Match(115, {0xc6, 5}) ||
      !Match(121, {1, 0xb0, 1, 0x5e, 0x5d, 0xc3, 0x6a, 5, 0xe8}) ||
      Code[134] != 0xcc)
    return false;
  const auto Data = [&](va_t Addr, unsigned Bytes) {
    const auto *Seg = Image.getSegmentFor(Addr);
    return Addr >= Image.Base && Addr <= UINT32_MAX - Bytes && Seg &&
           Seg->isWritable() && !Seg->isExecutable() &&
           Seg == Image.getSegmentFor(Addr + Bytes - 1) &&
           !Image.hasBytePatchIn(Addr, Bytes);
  };
  const va_t Flag = Word(5), Table = Word(43);
  if (!Data(Flag, 1) || !Data(Table, 24) || Word(117) != Flag ||
      Word(58) != Table + 12 || (Flag >= Table && Flag < Table + 24))
    return false;
  for (unsigned I = 0; I != 6; ++I)
    if (!Match(79 + 6 * I, {0x89, 0x0d}) || Word(81 + 6 * I) != Table + 4 * I)
      return false;
  const auto Leaf = Target(29);
  if (!checkedOnexitCode(Image, Leaf, 12))
    return false;
  const auto *Query = Image.readVA(Leaf, 12);
  if (!Query || llvm::support::endian::read32le(Query) != 0x0539c033 ||
      llvm::support::endian::read32le(Query + 8) != 0xc3c0950f)
    return false;
  const va_t State = llvm::support::endian::read32le(Query + 4);
  return Data(State, 4) && (State + 4 <= Flag || State > Flag) &&
         (State + 4 <= Table || State >= Table + 24) &&
         Target(47) == Target(62) &&
         onexitImport(Image, Target(47), "_initialize_onexit_table",
                      coff_loader::isUCRTRuntimeProvider);
}

// In the source view only, the C ABI preserves ESI on normal returns.
// Keep its stack value on the sole edge where it can have another use.
// Do not remove the stack adjustment, change the ABI or drop the edge.
bool projectOnexitSave(MedFunc &F, const BinaryImage &Image) {
  if (F.Params.size() != 3 || F.Blocks.size() != 16 || F.SkippedSSA ||
      !F.CompleteLiftCoverage || !F.UnsafeIndirectBranchAddresses.empty() ||
      F.ExceptionMetadata || F.RegistrationStates || F.AnalystStackFrame ||
      F.EntryKind != StackEntryKind::Call || F.CalleePopBytes ||
      F.Blocks.front().StartAddr != F.Entry ||
      !F.Blocks.front().Preds.empty() ||
      !checkedOnexitInitializer(Image, F.Entry))
    return false;
  for (const auto &P : F.Params)
    if (P.Kind != MedVar::Param || P.Size != 4 || P.RegOff != kNoParamReg)
      return false;
  MedBlock *Save = nullptr, *Compare = nullptr, *Failure = nullptr;
  for (auto &B : F.Blocks) {
    if (B.Role != MedBlockRole::Machine || !B.ExceptionalPreds.empty() ||
        !B.ExceptionalSuccs.empty() ||
        (&B != &F.Blocks.front() && B.Preds.empty()))
      return false;
    if (B.StartAddr == F.Entry + 16)
      Save = &B;
    if (B.StartAddr == F.Entry + 24)
      Compare = &B;
    if (B.StartAddr == F.Entry + 127)
      Failure = &B;
  }
  if (!Save || !Compare || !Failure || Save->EndAddr != Compare->StartAddr ||
      Compare->EndAddr != F.Entry + 29 || Save->Ops.size() < 2 ||
      Save->Preds.size() != 1 || Save->Preds.front() != F.Blocks.front().Id ||
      Compare->Preds.size() != 1 || Compare->Preds.front() != Save->Id ||
      Failure->Preds.size() != 1 || Failure->Preds.front() != Compare->Id ||
      !llvm::is_contained(Save->Succs, Compare->Id) ||
      !llvm::is_contained(Compare->Succs, Failure->Id))
    return false;
  const auto &Reserve = Save->Ops.front();
  auto &Store = Save->Ops[1];
  if (Reserve.Opcode != NdOp::INT_SUB || Reserve.NumInputs != 2 ||
      Reserve.Addr != Save->StartAddr || Reserve.Output.Kind != MedVar::Reg ||
      Reserve.Output.RegOff != x86reg::RSP || !Reserve.Inputs[1].isConst() ||
      Reserve.Inputs[1].ConstVal != 4 || Store.Opcode != NdOp::STORE ||
      Store.Addr != Reserve.Addr || Store.Dead || Store.PrologueSave ||
      Store.NumInputs != 2 || Store.Inputs[0] != Reserve.Output ||
      Store.Inputs[1].Kind != MedVar::Reg || Store.Inputs[1].Size != 4 ||
      Store.Inputs[1].RegOff != x86reg::RSI || Store.Inputs[1].SSAVer ||
      Store.MemoryOrdering != NdMemoryOrdering::None ||
      Store.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return false;
  // Keep the push's original source location on the conditional copy.
  Failure->Ops.insert(Failure->Ops.begin(), Store);
  Store.PrologueSave = true;
  for (auto &Call : F.CallInfos)
    if (Call.BlockId == Failure->Id)
      ++Call.OpIdx;
  return true;
}

// The only intervening write between PUSH 1 and CALL goes through the
// UCRT's __p__commode accessor to the CRT-owned word.
bool callsOnexitWithOne(const BinaryImage &Image, const MedFunc &F,
                        const MedCallInfo &Call) {
  if (Call.IsIndirect || Call.SourceCallHint || Call.ArgumentsFromPrototype ||
      Call.Args.size() != 3 || !Call.Args[0].isConst() ||
      Call.Args[0].ConstVal != 1 || Call.Args[0].Size != 4 ||
      Call.Args[1].Kind != MedVar::Unspecified || Call.Args[1].Size != 4 ||
      Call.Args[2].Kind != MedVar::Unspecified || Call.Args[2].Size != 4 ||
      Call.OpIdx < 0 || F.Blocks.empty() ||
      Call.BlockId != F.Blocks.front().Id || !F.Blocks.front().Preds.empty() ||
      !F.Blocks.front().ExceptionalPreds.empty() ||
      static_cast<size_t>(Call.OpIdx) >= F.Blocks.front().Ops.size())
    return false;
  const auto &Op = F.Blocks.front().Ops[Call.OpIdx];
  if (Op.Dead || Op.Opcode != NdOp::CALL || Op.NumInputs != 1 ||
      !Op.Inputs[0].isConst() || Op.Inputs[0].ConstVal != Call.TargetAddr ||
      Op.ExactArguments || Op.SourceCallHint || Op.Addr < 9 ||
      Op.Addr - 9 < F.Blocks.front().StartAddr ||
      !checkedOnexitCode(Image, Op.Addr - 9, 14))
    return false;
  const auto *B = Image.readVA(Op.Addr - 9, 14);
  if (!B || B[0] != 0xe8 || B[5] != 0x6a || B[6] != 1 || B[7] != 0x89 ||
      B[8] != 0x30 || B[9] != 0xe8)
    return false;
  const auto Relative = [&](unsigned Index) {
    return static_cast<int32_t>(llvm::support::endian::read32le(B + Index));
  };
  if (Op.Addr + 5 + Relative(10) != Call.TargetAddr)
    return false;
  // An E8 byte inside another instruction's displacement is not a call.
  // Require the actual preceding call on this single-entry path, with
  // the same target as the bytes leading into PUSH and MOV.
  const va_t Accessor = Op.Addr - 4 + Relative(1);
  for (int I = Call.OpIdx; I > 0; --I) {
    const auto &Prev = F.Blocks.front().Ops[I - 1];
    if (Prev.Addr < Op.Addr - 9)
      return false;
    if (Prev.Opcode != NdOp::CALL && Prev.Opcode != NdOp::INDIR_CALL)
      continue;
    return !Prev.Dead && Prev.Addr == Op.Addr - 9 &&
           Prev.Opcode == NdOp::CALL && Prev.NumInputs == 1 &&
           Prev.Inputs[0].isConst() && Prev.Inputs[0].ConstVal == Accessor &&
           !Prev.DoesNotReturn && !Prev.SourceCallHint &&
           onexitImport(Image, Accessor, "__p__commode",
                        coff_loader::isUCRTStdioProvider);
  }
  return false;
}

} // namespace

std::optional<I386Onexit> readI386Onexit(const BinaryImage &Image, va_t Entry) {
  constexpr unsigned Size = 187;
  if (Image.Arch != Arch::X86 || Image.Format != BinaryFormat::COFF ||
      Image.Bits != Bitness::Bits32 || Image.IsRelocatable || !Image.Base ||
      !checkedOnexitInitializer(Image, Entry) ||
      !checkedOnexitCode(Image, Entry, Size))
    return std::nullopt;
  const auto *Code = Image.readVA(Entry, Size);
  if (!Code)
    return std::nullopt;
  const auto Word = [&](unsigned At) {
    return llvm::support::endian::read32le(Code + At);
  };
  const auto Target = [&](unsigned At) {
    return Entry + At + 5 + static_cast<int32_t>(Word(At + 1));
  };
  // The new EBP is four words below the original return PC. In particular
  // [ebp + 8] is the *incoming* ESI, not the argument now in ESI.
  const auto Match = [&](unsigned Off, llvm::ArrayRef<uint8_t> Bytes) {
    return llvm::ArrayRef(Code + Off, Bytes.size()) == Bytes;
  };
  if (!Match(135, {0x55, 0x8b, 0xec, 0xe8}) || Target(138) != Target(29) ||
      !Match(143, {0x85, 0xc0, 0x75, 0x19, 0x83, 0x7d, 0x0c, 1,
                   0x75, 0x13, 0xff, 0x75, 0x10, 0x8b, 0x4d, 0x14,
                   0x50, 0xff, 0x75, 8,    0xff, 0x15}) ||
      !Image.hasRuntimeCallablePointerSlotAt(
          Word(165), RuntimeCallablePointerSlotKind::GuardCFCheck) ||
      Image.hasBytePatchIn(Word(165), sizeof(uint32_t)) ||
      !Match(169,
             {0xff, 0x55, 0x14, 0xff, 0x75, 0x1c, 0xff, 0x75, 0x18, 0xe8}) ||
      !onexitImport(Image, Target(178), "_seh_filter_dll",
                    coff_loader::isUCRTRuntimeProvider) ||
      !Match(183, {0x59, 0x59, 0x5d, 0xc3}))
    return std::nullopt;
  return I386Onexit{Entry + Size, Word(5), Word(43), Target(29), Target(129)};
}

void med_calling_conv_detail::settleI386OnexitInputs(
    const BinaryImage &Image, std::vector<MedFunc> &Funcs) {
  if (Image.Arch != Arch::X86 || Image.Format != BinaryFormat::COFF ||
      Image.Bits != Bitness::Bits32 || Image.IsRelocatable || !Image.Base)
    return;
  std::set<va_t> Initializers;
  for (auto &F : Funcs)
    if (projectOnexitSave(F, Image))
      Initializers.insert(F.Entry);
  if (Initializers.empty())
    return;
  for (auto &F : Funcs)
    if (F.CompleteLiftCoverage && !F.SkippedSSA && !F.AnalystStackFrame &&
        F.UnsafeIndirectBranchAddresses.empty() && !F.ExceptionMetadata &&
        !Image.functionHasBytePatch(F.Entry))
      for (auto &Call : F.CallInfos)
        if (Initializers.count(Call.TargetAddr) &&
            callsOnexitWithOne(Image, F, Call))
          Call.Args[1] = Call.Args[2] =
              MedVar::makeConst(0, 4, ConstantAddressProvenance::Scalar);
}

extern const AbiCallPolicy I386AbiCallPolicy;
const AbiCallPolicy I386AbiCallPolicy = {
    .TheArch = Arch::X86,
    .LeadingStackGapIsUnusedArgument = true,
};

} // namespace neverd

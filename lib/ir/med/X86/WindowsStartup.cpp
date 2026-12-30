//===- WindowsStartup.cpp - Windows CRT startup inputs --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Bind the register that feeds exit if the startup error reporter returns.
/// Do not assume the initializer succeeds or the reporter terminates.
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/X86/WindowsStartup.h"

#include "neverd/ir/med/MedCallingConvDetail.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/RuntimeProviders.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Endian.h"

#include <cstdint>

namespace neverd {
namespace {

bool startupExit(const BinaryImage &Image, va_t Thunk, bool Wide) {
  const auto *Jump = Image.readVA(Thunk, 6);
  if (!Jump || Jump[0] != 0xff || Jump[1] != 0x25 ||
      !Image.isCodeRange(Thunk, 6) || Image.hasBytePatchIn(Thunk, 6) ||
      Image.functionHasBytePatch(Thunk))
    return false;
  const auto D = llvm::support::endian::read32le(Jump + 2);
  const va_t Slot = Wide ? Thunk + 6 + static_cast<int32_t>(D) : D;
  const auto *Import = Image.findImportAt(Slot);
  return Import && !Import->IsDelayImport && Import->IATAddr == Slot &&
         Import->Name == "exit" &&
         coff_loader::isUCRTRuntimeProvider(Import->Module) &&
         Image.isValidImportStorageSlot(Slot, "exit") &&
         !Image.ConflictingImportStorageSlots.count(Slot) &&
         !Image.hasBytePatchIn(Slot, Wide ? 8 : 4);
}

// Match the two error edges and their shared consumer. The intervening
// success path stays in SSA. Its writes to EBX or ESI still take precedence.
bool hasStartupExit(const BinaryImage &Image, const MedFunc &Func, bool Wide,
                    WindowsStartup &Plan) {
  const auto &EH = *Func.ExceptionMetadata;
  const auto Entry = Func.Entry;
  if (EH.CodeRange.Begin != Entry || EH.CodeRange.End <= Entry ||
      EH.ParseStatus != ExceptionParseStatus::Complete ||
      (Wide ? EH.Encoding != ExceptionEncoding::X64UnwindV1 ||
                  EH.Personality != ExceptionPersonality::CSpecificHandler
            : EH.Encoding != ExceptionEncoding::X86ScopeTableEH4 ||
                  EH.Personality != ExceptionPersonality::ExceptHandler4 ||
                  !EH.Registration || !Func.RegistrationStates))
    return false;
  const auto Size = EH.CodeRange.End - Entry;
  if (Size < 64 || Size > UINT32_MAX || !Image.isCodeRange(Entry, Size) ||
      Image.functionHasBytePatch(Entry) || Image.hasBytePatchIn(Entry, Size))
    return false;
  const auto *Bytes = Image.readVA(Entry, Size);
  if (!Bytes)
    return false;
  auto Match = [&](va_t P, llvm::ArrayRef<uint8_t> Seq) {
    return P <= Size && Seq.size() <= Size - P &&
           llvm::ArrayRef(Bytes + P, Seq.size()) == Seq;
  };
  auto Word = [&](va_t P) {
    return llvm::support::endian::read32le(Bytes + P);
  };
  auto Rel = [&](va_t P) -> va_t {
    return P + 4 + static_cast<int32_t>(Word(P));
  };
  va_t State = 0, Exit = 0;
  if (Wide) {
    // mov bl, al leaves bits 8..31 of the incoming EBX untouched.
    if (!Match(0,
               {0x48, 0x89, 0x5c, 0x24, 8,    0x48, 0x89, 0x74, 0x24, 16,  0x57,
                0x48, 0x83, 0xec, 0x30, 0xb9, 1,    0,    0,    0,    0xe8}) ||
        !Match(25, {0x84, 0xc0, 0x0f, 0x84}) ||
        !Match(33, {0x40, 0x32, 0xf6, 0x40, 0x88, 0x74, 0x24, 0x20, 0xe8}) ||
        !Match(46, {0x8a, 0xd8, 0x8b, 0x0d}) ||
        !Match(54, {0x83, 0xf9, 1, 0x0f, 0x84}))
      return false;
    const auto Fail = Rel(29);
    if (Fail < 63 || Fail > Size - 28 || Rel(59) != Fail + 11 ||
        !Match(Fail, {0xb9, 7, 0, 0, 0, 0xe8}) ||
        !Match(Fail + 10, {0x90, 0xb9, 7, 0, 0, 0, 0xe8}) ||
        Rel(Fail + 6) != Rel(Fail + 17) ||
        !Match(Fail + 21, {0x8b, 0xcb, 0xe8}))
      return false;
    Plan.Report = Entry + Fail + 11;
    Plan.Exit = Entry + Fail + 21;
    if (!EH.SEH || EH.SEH->Scopes.size() != 2)
      return false;
    const auto &Main = EH.SEH->Scopes.front();
    const auto &Tail = EH.SEH->Scopes.back();
    if (Main.Kind != SEHScopeKind::Filter || Tail.Kind != Main.Kind ||
        Main.ParseStatus != ExceptionParseStatus::Complete ||
        Tail.ParseStatus != ExceptionParseStatus::Complete ||
        Main.GuardedRange.Begin != Entry + 41 ||
        Main.GuardedRange.End > Entry + Fail ||
        Main.GuardedRange.End <= Main.GuardedRange.Begin ||
        Tail.GuardedRange.Begin != Plan.Report ||
        Tail.GuardedRange.End != Plan.Exit + 8 || !Main.FilterOrFinallyVA ||
        !Main.HandlerVA || Main.FilterOrFinallyVA != Tail.FilterOrFinallyVA ||
        Main.HandlerVA != Tail.HandlerVA ||
        Main.ContinuationVA != Tail.ContinuationVA)
      return false;
    State = Entry + Rel(50);
    Exit = Entry + Rel(Fail + 24);
  } else {
    // The EH4 variants set the try level with MOV or AND. Neither writes
    // ESI before the common report(7) followed by push esi and call exit.
    if (!Match(0, {0x6a, 0x14, 0x68}) || Bytes[7] != 0xe8 ||
        !Match(12, {0x6a, 1, 0xe8}) ||
        !Match(19, {0x59, 0x84, 0xc0, 0x0f, 0x84}) ||
        !Match(28, {0x32, 0xdb, 0x88, 0x5d, 0xe7}))
      return false;
    const bool Mov = Match(33, {0xc7, 0x45, 0xfc, 0, 0, 0, 0, 0xe8});
    if (!Mov && !Match(33, {0x83, 0x65, 0xfc, 0, 0xe8}))
      return false;
    const unsigned Lock = Mov ? 40 : 37;
    const auto Fail = Rel(24);
    if (!Match(Lock + 5, {0x88, 0x45, 0xdc, 0xa1}) ||
        !Match(Lock + 13, {0x33, 0xc9, 0x41, 0x3b, 0xc1, 0x0f, 0x84}) ||
        Fail < Lock + 24 || Fail > Size - 13 || Rel(Lock + 20) != Fail ||
        !Match(Fail, {0x6a, 7, 0xe8}) || !Match(Fail + 7, {0x56, 0xe8}))
      return false;
    const auto &Scopes = EH.Registration->Scopes;
    if (Scopes.size() != 1 || Scopes.front().EnclosingLevel != -2 ||
        !Scopes.front().FilterVA || !Scopes.front().HandlerVA ||
        Scopes.front().IsFinally || EH.Registration->ScopeTableVA != Word(3))
      return false;
    Plan.Lock = Entry + Lock;
    Plan.Report = Entry + Fail;
    Plan.Exit = Entry + Fail + 7;
    State = Word(Lock + 9);
    Exit = Entry + Rel(Fail + 9);
  }
  const auto *Segment = Image.getSegmentFor(State);
  return Segment && Segment->isWritable() && !Segment->isExecutable() &&
         Image.getSegmentFor(State + 3) == Segment &&
         !Image.hasBytePatchIn(State, 4) && startupExit(Image, Exit, Wide);
}
} // namespace

bool WindowsStartup::readsCallee(const BinaryImage &Image, va_t Call,
                                 va_t Target) const {
  if (Inputs.empty() || !Lock || Call < Lock || Call > Report + 2 ||
      !Image.isFunctionEntryCandidateAt(Target) || Image.findImportAt(Target) ||
      Image.isImportStubAt(Target) || !Image.hasExecutableCodeOwnerAt(Target) ||
      Image.functionHasBytePatch(Target))
    return false;
  const auto *Op = Image.readVA(Call, 5);
  if (!Op || Op[0] != 0xe8 ||
      static_cast<uint32_t>(Call + 5 +
                            llvm::support::endian::read32le(Op + 1)) != Target)
    return false;
  if (Call == Lock || Call == Report + 2)
    return true;
  const auto *Code = Image.readVA(Call - 4, 13);
  if (!Code || Call + 9 > Exit)
    return false;
  auto Match = [&](unsigned Start, llvm::ArrayRef<uint8_t> Pattern) {
    return llvm::ArrayRef(Code + Start, Pattern.size()) == Pattern;
  };
  // Release the lock, read a TLS slot or uninitialize the CRT. Do not
  // derive a parameter contract for the application entry from its caller.
  return (Match(1, {0xff, 0x75, 0xdc}) && Match(9, {0x59, 0xe8})) ||
         (Match(0, {0x6a, 0, 0x6a, 1}) && Match(9, {0x59, 0x59})) ||
         (Match(9, {0x8b, 0xf0}) &&
          (Match(11, {0x33, 0xff}) || Match(11, {0x39, 0x3e})));
}

WindowsStartup windowsStartup(const BinaryImage &Image, const MedFunc &Func) {
  WindowsStartup Plan;
  const bool Wide = Image.Arch == Arch::X64;
  if (Image.Format != BinaryFormat::COFF ||
      (!Wide && Image.Arch != Arch::X86) || Image.IsRelocatable ||
      !Image.Base || !Func.ExceptionMetadata || !Func.Params.empty() ||
      Func.SourceTypeHint || Func.AnalystStackFrame || Func.CalleePopBytes ||
      Func.SkippedSSA || !Func.CompleteLiftCoverage || Func.Blocks.empty() ||
      Func.EntryKind != StackEntryKind::Call ||
      !Func.Blocks.front().isFunctionEntry(Func.Entry) ||
      !Func.Blocks.front().Preds.empty() ||
      !Func.Blocks.front().ExceptionalPreds.empty() ||
      !hasStartupExit(Image, Func, Wide, Plan))
    return {};
  const auto Reg = Wide ? x86reg::RBX : x86reg::RSI;
  for (const auto &Op : Func.Blocks.front().Ops) {
    if (Op.Opcode != NdOp::COPY)
      break;
    const auto &V = Op.Output;
    if (med_calling_conv_detail::isEntryLiveInCopy(Op, Reg) && V.SSAVer == 0 &&
        Op.Inputs[0].RegOff == Reg && Op.Inputs[0].Size == V.Size &&
        (V.Size == 4 || (Wide && V.Size == 8)))
      Plan.Inputs.push_back(V);
  }
  return Plan;
}
void settleWindowsStartupCalls(const BinaryImage &Image, MedFunc &F,
                               const std::set<va_t> &InUnit) {
  if (Image.Arch != Arch::X86 || !F.ExceptionMetadata)
    return;
  const auto Plan = windowsStartup(Image, F);
  if (Plan.Inputs.empty())
    return;
  for (auto &Call : F.CallInfos) {
    if (Call.IsIndirect || InUnit.count(Call.TargetAddr) ||
        Call.SourceCallHint || Call.SourceCalleeType ||
        Call.ArgumentsFromPrototype || Call.OpIdx < 1 || Call.BlockId < 0 ||
        static_cast<size_t>(Call.BlockId) >= F.Blocks.size())
      continue;
    const auto &B = F.Blocks[Call.BlockId];
    if (B.Id != Call.BlockId || static_cast<size_t>(Call.OpIdx) >= B.Ops.size())
      continue;
    const auto &Op = B.Ops[Call.OpIdx];
    if (Op.Opcode != NdOp::CALL || Op.Dead || Op.NumInputs != 1 ||
        !Op.Inputs[0].isConst() || Op.Inputs[0].ConstVal != Call.TargetAddr ||
        Op.SourceCallHint || Op.ExactArguments || Op.Addr < Plan.Lock + 4 ||
        Op.Addr + 9 > Plan.Report)
      continue;
    const auto *Code = Image.readVA(Op.Addr - 4, 13);
    if (!Code || Code[4] != 0xe8 ||
        static_cast<uint32_t>(Op.Addr + 5 +
                              llvm::support::endian::read32le(Code + 5)) !=
            Call.TargetAddr)
      continue;
    auto Store = [&](unsigned Back, unsigned Distance) -> const MedVar * {
      if (static_cast<unsigned>(Call.OpIdx) < Back)
        return nullptr;
      const auto &S = B.Ops[Call.OpIdx - Back];
      if (S.Dead || S.Opcode != NdOp::STORE || S.Addr != Op.Addr - Distance ||
          S.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          S.MemoryOrdering != NdMemoryOrdering::None || S.NumInputs != 2 ||
          S.Inputs[0].Kind != MedVar::Reg || S.Inputs[0].Size != 4 ||
          S.Inputs[0].RegOff != x86reg::RSP || S.Inputs[1].Size != 4)
        return nullptr;
      return &S.Inputs[1];
    };
    // PUSH ESI passes the non-writable-image check its TLS slot. POP ECX
    // consumes the slot on return, so it is not a second argument.
    if (Call.Args.empty() && Code[3] == 0x56 && Code[9] == 0x59 &&
        Code[10] == 0x84 && Code[11] == 0xc0 && Code[12] == 0x74) {
      if (const auto *Slot = Store(1, 1)) {
        Call.Args = {*Slot};
        Call.ArgumentsFromPrototype = true;
      }
    }
    // An omitted entry can have no observed parameter reads or only
    // a spurious ECX input. The CRT still passes envp, argv and argc.
    if ((Call.Args.empty() ||
         (Call.Args.size() == 1 && Call.Args[0].Kind == MedVar::Reg &&
          Call.Args[0].RegOff == x86reg::RCX)) &&
        llvm::support::endian::read32le(Code) == 0x30ff5657 &&
        Code[9] == 0x83 && Code[10] == 0xc4 && Code[11] == 12) {
      const auto *Count = Store(1, 2);
      const auto *Args = Store(5, 3);
      const auto *Env = Store(7, 4);
      if (Count && Args && Env) {
        Call.Args = {*Count, *Args, *Env};
        Call.ArgumentsFromPrototype = true;
      }
    }
  }
}
} // namespace neverd

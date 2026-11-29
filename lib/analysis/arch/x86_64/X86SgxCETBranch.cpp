//===- X86SgxCETBranch.cpp - x64 user CET control transfers --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Near CALL, JMP and RET over the bound user shadow stack and IBT tracker.
//===----------------------------------------------------------------------===//

#include "X64SegmentEncoding.h"
#include "X86ModeState.h"
#include "X86SgxExecution.h"

#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"

namespace neverd::analysis::detail {
using namespace translate;
namespace le = llvm::support::endian;
namespace {
struct IndirectTransfer : X64SegmentMemoryOperand {
  bool Call = false, NoTrack = false;
  std::optional<unsigned> Register;
};

std::optional<IndirectTransfer>
indirectTransfer(llvm::ArrayRef<uint8_t> Bytes) {
  X64SegmentPrefixes Prefix;
  IndirectTransfer F;
  size_t P = 0;
  if (!x64SegmentPrefixes(Bytes, P, Prefix, nullptr, &F.NoTrack) ||
      Prefix.Operand16 || P + 2 > Bytes.size() || Bytes[P++] != 0xff)
    return {};
  const uint8_t ModRM = Bytes[P++];
  const unsigned Extension = (ModRM >> 3) & 7;
  if (Extension != 2 && Extension != 4)
    return {};
  F.Call = Extension == 2;
  F.Segment = Prefix.Segment;
  F.AddressBytes = Prefix.AddressBytes;
  F.NoTrack &= !F.Segment;
  if (ModRM >= 0xc0) {
    if (P != Bytes.size())
      return {};
    F.Register = (ModRM & 7) + (Prefix.Rex & 1 ? 8 : 0);
  } else if (!x64SegmentMemoryOperand(Bytes, P, ModRM, Prefix.Rex, F))
    return {};
  return F;
}
} // namespace

bool X86SgxExecution::isCETIndirectBranch(llvm::ArrayRef<uint8_t> Bytes) {
  return indirectTransfer(Bytes).has_value();
}

llvm::Expected<X86ModeExecutionResult>
X86SgxExecution::cetBranch(X86ModeState &S, X86PagedMemory &M,
                           llvm::ArrayRef<uint8_t> Bytes, RegisterOp Op,
                           X86SgxInstructionProgress &Progress,
                           X86ModeExecutionResult Out) {
  auto &R = modeRegisters(S);
  auto &EPC = *M.sgxMemory();
  auto &CET = *EPC.CET;
  const auto CPL = modeCPL(S, M.controls());
  auto &Config = CPL == 3 ? CET.UserCET : EPC.SystemCET.SupervisorCET;
  const uint64_t Next = R.PC + Bytes.size();
  const bool Ret = Op == RegisterOp::NearReturn,
             Relative = Op == RegisterOp::RelativeCall;
  const auto Indirect =
      Op == RegisterOp::IndirectBranch ? indirectTransfer(Bytes) : std::nullopt;
  const bool Push = Relative || (Indirect && Indirect->Call);
  const int64_t Disp = Relative ? int32_t(le::read32le(Bytes.data() + 1)) : 0;
  const bool Shadow =
      (Config & X86SgxCETState::Shadow) && (!Relative || Disp != 0);
  const bool Track = Indirect && (Config & X86SgxCETState::IBT) &&
                     !(Config & X86SgxCETState::Suppress) &&
                     !(Indirect->NoTrack && (Config & X86SgxCETState::NoTrack));
  uint64_t Target = Next + Disp;
  auto Access = [&](uint64_t Addr, bool SS, bool Write) {
    X86LinearAccess A{
        Addr, Write ? MemoryAccessKind::Write : MemoryAccessKind::Read, CPL};
    A.Stack = !SS;
    A.ShadowStack = SS;
    return A;
  };
  auto Complete = [&](const X86MemoryAccessResult &A) {
    return recordAccess(Out, A);
  };
  // Alignment-check versus page-fault priority and debug watchpoints need the
  // corresponding processor profile on non-default stack accesses.
  if (CPL == 3 && (Ret || Push) && (R.GPR[4] & 7) &&
      (M.controls().CR0 & (1u << 18)) && (R.RFlags & (1u << 18)))
    return llvm::createStringError(
        "unaligned CET stack access requires alignment priority");
  if ((Ret || Push) && Shadow && (CET.SSP & 7))
    return llvm::createStringError(
        "unaligned x64 shadow stack requires its processor access profile");
  if (S.Debug && (S.Debug->DR7 & 0xff))
    return llvm::createStringError(
        "CET stack accesses require their data-breakpoint execution profile");
  if (Indirect && Indirect->Register)
    Target = R.GPR[*Indirect->Register];
  if (Ret || (Indirect && !Indirect->Register)) {
    auto Operand = Access(R.GPR[4], false, false);
    if (!Ret) {
      const auto &F = *Indirect;
      uint64_t Offset = F.Displacement + (F.Relative ? Next : 0);
      if (F.Base)
        Offset += R.GPR[*F.Base];
      if (F.Index)
        Offset += R.GPR[*F.Index] * F.Scale;
      if (F.AddressBytes == 4)
        Offset = uint32_t(Offset);
      Operand.Address = Offset + (F.Segment == 1   ? R.FSBase
                                  : F.Segment == 2 ? R.GSBase
                                                   : 0);
      Operand.Stack = !F.Segment && (F.Base == 4 || F.Base == 5);
      if (CPL == 3 && (Operand.Address & 7) &&
          (M.controls().CR0 & (1u << 18)) && (R.RFlags & (1u << 18)))
        return llvm::createStringError(
            "unaligned indirect CET target requires alignment priority");
    }
    std::array<uint8_t, 8> Value{};
    if (Progress.Request.empty()) {
      auto Load = M.load(Operand, Value);
      if (!Load)
        return Load.takeError();
      if (!Complete(*Load))
        return Out;
      Progress.Request.assign(Value.begin(), Value.end());
    }
    Target = le::read64le(Progress.Request.data());
    if (Ret && Shadow) {
      auto Load = M.load(Access(CET.SSP, true, false), Value);
      if (!Load)
        return Load.takeError();
      if (!Complete(*Load))
        return Out;
      if (le::read64le(Value.data()) != Target) {
        Out.Exception = X86MemoryException{
            21, uint32_t(1 | (EPC.active() ? 0x8000 : 0)), {}};
        return Out;
      }
    }
  }
  if (!llvm::isIntN(M.controls().CR4 & 0x1000 ? 57 : 48, int64_t(Target))) {
    Out.Exception = X86MemoryException{13, 0, {}};
    return Out;
  }
  if (Push) {
    std::array<uint8_t, 8> Value;
    le::write64le(Value.data(), Next);
    auto Normal = M.prepareStore(Access(R.GPR[4] - 8, false, true), 8);
    if (!Normal)
      return Normal.takeError();
    if (!Complete(*Normal))
      return Out;
    if (Shadow) {
      auto Protected = M.prepareStore(Access(CET.SSP - 8, true, true), 8);
      if (!Protected)
        return Protected.takeError();
      if (!Complete(*Protected))
        return Out;
      M.commitStore(*Normal, Value);
      M.commitStore(*Protected, Value);
      CET.SSP -= 8;
    } else
      M.commitStore(*Normal, Value);
    R.GPR[4] -= 8;
  } else if (Ret) {
    R.GPR[4] += 8 + (Bytes.size() == 3 ? le::read16le(Bytes.data() + 1) : 0);
    if (Shadow)
      CET.SSP += 8;
  }
  if (Track)
    Config |= X86SgxCETState::Tracker;
  R.PC = Target;
  R.RFlags &= ~uint64_t{0x10000};
  Out.InstructionCompleted = true;
  if (x86InstructionDebugStep(R.RFlags & 0x100, S.Debug ? S.Debug->DebugCTL : 0,
                              true)) {
    x86PublishInstructionDebug(*S.Debug, true);
    Out.Exception = X86MemoryException{1, 0, {}};
  }
  return Out;
}
} // namespace neverd::analysis::detail

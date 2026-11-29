//===- X86SgxShadowStack.cpp - x64 user shadow stack operations ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Restore and link shadow stacks, advance SSP, and write explicit values
/// through the checked linear memory and EPCM owners.
//===----------------------------------------------------------------------===//

#include "X86ModeState.h"
#include "X86SgxExecution.h"

#include "neverd/decode/Decoder.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/support/X86/X86Addressing.h"

#include "llvm/Support/Endian.h"

namespace neverd::analysis::detail {
using namespace translate;
namespace le = llvm::support::endian;
namespace {
llvm::Expected<uint64_t> regValue(const X64ContinuationStateV1 &R,
                                  x86_reg Reg) {
  auto Info = mapCapstoneReg(Reg);
  if (Info.Offset > x86reg::R15 || !Info.Size ||
      Info.Offset % x86reg::GeneralRegStride)
    return llvm::createStringError(
        "shadow stack operand requires its extended GPR bank");
  return R.GPR[Info.Offset / x86reg::GeneralRegStride];
}

llvm::Expected<uint64_t> address(const X64ContinuationStateV1 &R,
                                 const cs_x86 &X, const x86_op_mem &M,
                                 unsigned Length) {
  uint64_t Value = M.disp;
  if (M.base == X86_REG_RIP || M.base == X86_REG_EIP)
    Value += R.PC + Length;
  else if (M.base != X86_REG_INVALID) {
    auto Base = regValue(R, M.base);
    if (!Base)
      return Base.takeError();
    Value += *Base;
  }
  if (!isNoSibIndex(M.index, X.addr_size)) {
    auto Index = regValue(R, M.index);
    if (!Index)
      return Index.takeError();
    Value += *Index * M.scale;
  }
  if (X.addr_size == 4)
    Value = uint32_t(Value);
  if (M.segment == X86_REG_FS)
    Value += R.FSBase;
  if (M.segment == X86_REG_GS)
    Value += R.GSBase;
  return Value;
}
} // namespace

bool X86SgxExecution::recordAccess(X86ModeExecutionResult &Out,
                                   const X86MemoryAccessResult &A) {
  Out.SelfModifications.insert(Out.SelfModifications.end(),
                               A.SelfModifications.begin(),
                               A.SelfModifications.end());
  Out.Exception = A.Exception;
  Out.BackingFault = A.BackingFault;
  if (A.BackingFault)
    Out.Status = X86LegacyExecutionStatus::BackingFault;
  return A.Status == X86PageWalkStatus::Completed;
}

llvm::Expected<X86ModeExecutionResult> X86SgxExecution::shadowData(
    X86ModeState &S, X86PagedMemory &M, llvm::ArrayRef<uint8_t> Bytes,
    X86SgxInstructionProgress &Progress, X86ModeExecutionResult Out) {
  auto &R = modeRegisters(S);
  auto &EPC = *M.sgxMemory();
  auto &CET = *EPC.CET;
  const auto CPL = modeCPL(S, M.controls());
  const auto Config = EPC.cetControl(CPL);
  Decoder D;
  DecodedInsn I{};
  if (!D.init(Arch::X64) ||
      D.decodeOne(Bytes.data(), Bytes.size(), R.PC, I) <= 0 ||
      I.Size != Bytes.size())
    return llvm::createStringError("invalid original shadow stack instruction");
  const cs_x86 &X = I.Raw->detail->x86;
  const bool UserWrite = I.Id == X86_INS_WRUSSD || I.Id == X86_INS_WRUSSQ;
  const bool Write =
      I.Id == X86_INS_WRSSD || I.Id == X86_INS_WRSSQ || UserWrite;
  const bool Claim = I.Id == X86_INS_SETSSBSY,
             Release = I.Id == X86_INS_CLRSSBSY;
  const bool Advance = I.Id == X86_INS_INCSSPD || I.Id == X86_INS_INCSSPQ;
  const bool Restore = I.Id == X86_INS_RSTORSSP;
  const unsigned Width =
      I.Id == X86_INS_WRSSD || I.Id == X86_INS_WRUSSD || I.Id == X86_INS_INCSSPD
          ? 4
          : 8;
  auto Fault = [&](uint8_t Vector, uint32_t Error = 0) {
    Out.Exception = X86MemoryException{Vector, Error, {}};
    return Out;
  };
  const auto Required = Claim || Release ? EPC.SystemCET.SupervisorCET : Config;
  if (!EPC.Features.ShadowStack || !(M.controls().CR4 & (1u << 23)) ||
      (!UserWrite && !(Required & X86SgxCETState::Shadow)) ||
      (Write && !UserWrite && !(Config & 2)))
    return Fault(6);
  if ((Claim || Release || UserWrite) && CPL != 0)
    return Fault(13);
  if (S.Debug && (S.Debug->DR7 & 0xff))
    return llvm::createStringError(
        "shadow stack data accesses require their processor debug profile");
  auto Access = [CPL](uint64_t Address, MemoryAccessKind Kind) {
    X86LinearAccess A{Address, Kind, CPL};
    A.ShadowStack = true;
    return A;
  };
  std::array<uint8_t, 8> Value{};
  uint64_t Addr = Claim ? EPC.SystemCET.PrivilegeSSP[0] : CET.SSP;
  if (Restore || Write || Claim || Release) {
    bool Stack = false;
    if (!Claim) {
      if (!X.op_count || X.operands[0].type != X86_OP_MEM)
        return Fault(6);
      const auto &Mem = X.operands[0].mem;
      auto EA = address(R, X, Mem, I.Size);
      if (!EA)
        return EA.takeError();
      Addr = *EA;
      Stack = isStackDefaultBase(Mem.base) && Mem.segment != X86_REG_FS &&
              Mem.segment != X86_REG_GS;
    }
    if (Addr & (Width - 1))
      return Fault(13);
    auto Operand = Access(Addr, MemoryAccessKind::Write);
    Operand.Stack = Stack;
    if (UserWrite)
      Operand.CPL = 3;
    auto Dest = M.prepareStore(Operand, Width);
    if (!Dest)
      return Dest.takeError();
    if (!recordAccess(Out, *Dest))
      return Out;
    if (Claim || Release) {
      uint64_t Observed = 0;
      auto Update = M.updateSupervisorShadowToken(*Dest, Claim, Observed);
      if (!Update)
        return Update.takeError();
      if (!recordAccess(Out, *Update))
        return Out;
      const bool Match = Observed == (Addr | uint64_t(Release));
      if (Claim && !Match)
        return Fault(21, 5);
      CET.SSP = Claim ? Addr : 0;
      if (Release)
        R.RFlags = (R.RFlags & ~uint64_t{0x8d5}) | uint64_t(!Match);
    } else if (Write) {
      if (X.op_count != 2 || X.operands[1].type != X86_OP_REG)
        return Fault(6);
      auto Reg = regValue(R, X.operands[1].reg);
      if (!Reg)
        return Reg.takeError();
      le::write64le(Value.data(), *Reg);
      M.commitStore(*Dest, llvm::ArrayRef(Value).take_front(Width));
    } else {
      auto Load = M.loadPreparedStore(*Dest, Value);
      if (!Load)
        return Load.takeError();
      if (!recordAccess(Out, *Load))
        return Out;
      const uint64_t Token = le::read64le(Value.data());
      if ((Token & 3) != 1 ||
          (((Token & ~uint64_t{1}) - 8) & ~uint64_t{7}) != Addr) {
        M.commitStore(*Dest, Value);
        return Fault(21, 4 | (EPC.active() ? 0x8000 : 0));
      }
      le::write64le(Value.data(), CET.SSP | 3);
      M.commitStore(*Dest, Value);
      CET.SSP = Addr;
      R.RFlags = (R.RFlags & ~uint64_t{0x8d5}) | ((Token >> 2) & 1);
    }
  } else {
    if (!Advance && (Addr & 7))
      return Fault(13);
    if (Progress.Request.empty()) {
      auto Load = M.load(Access(Addr, MemoryAccessKind::Read),
                         llvm::MutableArrayRef(Value).take_front(Width));
      if (!Load)
        return Load.takeError();
      if (!recordAccess(Out, *Load))
        return Out;
      Progress.Request.assign(Value.begin(), Value.end());
    }
    if (Advance) {
      if (X.op_count != 1 || X.operands[0].type != X86_OP_REG)
        return Fault(6);
      auto Count = regValue(R, X.operands[0].reg);
      if (!Count)
        return Count.takeError();
      const auto Range = uint8_t(*Count);
      if (Range) {
        auto Load =
            M.load(Access(Addr + Width * (Range - 1), MemoryAccessKind::Read),
                   llvm::MutableArrayRef(Value).take_front(Width));
        if (!Load)
          return Load.takeError();
        if (!recordAccess(Out, *Load))
          return Out;
      }
      CET.SSP += Width * Range;
    } else {
      const uint64_t Token = le::read64le(Progress.Request.data());
      if ((R.RFlags & 1) || !(Token & 2))
        return Fault(13);
      const auto Old = Token & ~uint64_t{3};
      auto Pad = M.prepareStore(Access(Old - 4, MemoryAccessKind::Write), 4);
      if (!Pad)
        return Pad.takeError();
      if (!recordAccess(Out, *Pad))
        return Out;
      auto Dest = M.prepareStore(
          Access((Old & ~uint64_t{7}) - 8, MemoryAccessKind::Write), 8);
      if (!Dest)
        return Dest.takeError();
      if (!recordAccess(Out, *Dest))
        return Out;
      const std::array<uint8_t, 4> Zero{};
      M.commitStore(*Pad, Zero);
      le::write64le(Value.data(), Old | 1);
      M.commitStore(*Dest, Value);
      CET.SSP += 8;
    }
  }
  retireEnclaveLeaf(S, I.Size, Out);
  return Out;
}
} // namespace neverd::analysis::detail

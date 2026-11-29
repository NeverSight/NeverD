//===- X86SgxCET.cpp - CET on enclave transitions -------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Select the CET SSA slot independently of the GPR/XSAVE frame. Entry caches
/// its verified physical address for AEX, even if subsequent paging changes.
//===----------------------------------------------------------------------===//

#include "X64CETEncoding.h"
#include "X64EncluEncoding.h"
#include "X86ModeState.h"
#include "X86SgxExecution.h"

#include "neverd/decode/Decoder.h"

#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"

namespace neverd::analysis::detail {
using namespace translate;
namespace le = llvm::support::endian;

namespace {
bool debugBreak(llvm::ArrayRef<uint8_t> Bytes) {
  return Bytes.size() == 1 && (Bytes[0] == 0xcc || Bytes[0] == 0xf1);
}
} // namespace

bool X86SgxExecution::missingEndBranch(const X86ModeState &S,
                                       const X86PagedMemory &M,
                                       llvm::ArrayRef<uint8_t> Bytes) {
  const auto &EPC = *M.sgxMemory();
  constexpr auto Waiting = X86SgxCETState::IBT | X86SgxCETState::Tracker;
  const auto CPL = modeCPL(S, M.controls());
  if (!(M.controls().CR4 & (1u << 23)) || !EPC.CET ||
      (EPC.cetControl(CPL) & Waiting) != Waiting || x64EndBranch(Bytes))
    return false;
  // Intel SDM 1, 18.3.5; inside an opt-out enclave the violation comes first.
  if (debugBreak(Bytes) && !EPC.suppressesEnclaveDebug())
    return false;
  // ENCLU's entry checks leave the outside tracker waiting if ERESUME faults.
  return !(CPL == 3 && uint32_t(modeRegisters(S).GPR[0]) == 3 &&
           EPC.enabled() && !(M.controls().CR0 & 8) &&
           !(S.SMM && S.SMM->Active) &&
           x64EncluEncoding(Bytes) == X64EncluForm::Transfer);
}

llvm::Expected<bool> X86SgxExecution::checkIndirectTarget(
    X86ModeState &S, X86PagedMemory &M, llvm::ArrayRef<uint8_t> Bytes,
    bool Fetched, X86ModeExecutionResult &Out, X86EventKind &FaultKind) {
  if (!Fetched) {
    auto Ready = fetchX86SystemInstruction(S, M, Bytes, {}, Out, FaultKind);
    if (!Ready || !*Ready)
      return Ready;
  }
  auto &EPC = *M.sgxMemory();
  const auto CPL = modeCPL(S, M.controls());
  auto &Config = CPL == 3 ? EPC.CET->UserCET : EPC.SystemCET.SupervisorCET;
  if (Config & X86SgxCETState::Legacy) {
    // Intel SDM 1, 18.3.6. The bitmap is indexed relative to the ELRANGE
    // inside the enclave and by the low 48/57 linear-address bits outside.
    const uint64_t Offset =
        modeRegisters(S).PC - (EPC.active() ? EPC.active()->Base : 0);
    const unsigned Bits = (M.controls().CR4 & 0x1000) ? 57 : 48;
    const uint64_t Address =
        (Config & ~uint64_t{4095}) +
        ((Offset & llvm::maskTrailingOnes<uint64_t>(Bits)) >> 15);
    uint8_t Bitmap = 0;
    auto Read = M.load({Address, MemoryAccessKind::Read, CPL},
                       llvm::MutableArrayRef(&Bitmap, 1));
    if (!Read)
      return Read.takeError();
    if (!recordAccess(Out, *Read))
      return false;
    if (Bitmap & (1u << ((Offset >> 12) & 7))) {
      Config &= ~X86SgxCETState::Tracker;
      if (!(Config & X86SgxCETState::SuppressDisable))
        Config |= X86SgxCETState::Suppress;
      return true;
    }
  }
  Out.Exception =
      X86MemoryException{21, uint32_t(3 | (EPC.active() ? 0x8000 : 0)), {}};
  return false;
}

bool X86SgxExecution::permitsOrdinaryCET(llvm::ArrayRef<uint8_t> Bytes,
                                         uint64_t PC, const X86SgxMemory &EPC,
                                         uint8_t CPL) {
  const auto Config = EPC.cetControl(CPL);
  if (x64EndBranch(Bytes))
    return true;
  if (!(Config & (X86SgxCETState::Shadow | X86SgxCETState::IBT)))
    return true;
  if ((Config & X86SgxCETState::IBT) && (Config & X86SgxCETState::Tracker))
    return !EPC.active() && debugBreak(Bytes);
  Decoder D;
  DecodedInsn Insn{};
  if (!D.init(Arch::X64) ||
      D.decodeOne(Bytes.data(), Bytes.size(), PC, Insn) <= 0 ||
      Insn.Size != Bytes.size())
    return false;
  switch (Insn.Id) {
  case X86_INS_INT:
  case X86_INS_INT3:
  case X86_INS_INT1:
  case X86_INS_IRET:
  case X86_INS_IRETD:
  case X86_INS_IRETQ:
  case X86_INS_RETF:
  case X86_INS_RETFQ:
  case X86_INS_SYSRETQ:
    return !EPC.active();
  case X86_INS_NOP:
  case X86_INS_MOV:
  case X86_INS_MOVABS:
  case X86_INS_MOVSX:
  case X86_INS_MOVSXD:
  case X86_INS_MOVZX:
  case X86_INS_LEA:
  case X86_INS_ADD:
  case X86_INS_SUB:
  case X86_INS_ADC:
  case X86_INS_SBB:
  case X86_INS_CMP:
  case X86_INS_TEST:
  case X86_INS_AND:
  case X86_INS_OR:
  case X86_INS_XOR:
  case X86_INS_INC:
  case X86_INS_DEC:
  case X86_INS_NEG:
  case X86_INS_NOT:
  case X86_INS_SHL:
  case X86_INS_SHR:
  case X86_INS_SAR:
  case X86_INS_PUSH:
  case X86_INS_POP:
    return true;
  default:
    // Direct jumps and conditional branches do not arm IBT or push an SSP.
    const auto &Detail = *Insn.Raw->detail;
    return llvm::is_contained(
               llvm::ArrayRef(Detail.groups, Detail.groups_count),
               X86_GRP_JUMP) &&
           Detail.x86.op_count == 1 &&
           Detail.x86.operands[0].type == X86_OP_IMM;
  }
}

std::optional<X86SgxExecution::RegisterOp>
X86SgxExecution::registerOperation(llvm::ArrayRef<uint8_t> Bytes,
                                   const X86PagedMemory &M, uint8_t CPL) {
  const auto &EPC = *M.sgxMemory();
  const bool Bound = EPC.cet().has_value();
  const bool CET = M.controls().CR4 & (uint64_t{1} << 23);
  if (Bound && x64EndBranch(Bytes))
    return RegisterOp::EndBranch;
  if (CPL == 3 && Bound && CET && EPC.hasRunningThread() && debugBreak(Bytes))
    return RegisterOp::EnclaveDebugBreak;
  if (Bound && llvm::is_contained(Bytes, uint8_t{0x0f}) &&
      (llvm::is_contained(Bytes, uint8_t{0xf3}) ||
       llvm::is_contained(Bytes, uint8_t{0xf6}) ||
       llvm::is_contained(Bytes, uint8_t{0xf5}))) {
    Decoder D;
    DecodedInsn I{};
    if (D.init(Arch::X64) &&
        D.decodeOne(Bytes.data(), Bytes.size(), 0, I) > 0 &&
        I.Size == Bytes.size())
      switch (I.Id) {
      case X86_INS_INCSSPD:
      case X86_INS_INCSSPQ:
      case X86_INS_RSTORSSP:
      case X86_INS_SAVEPREVSSP:
      case X86_INS_WRSSD:
      case X86_INS_WRSSQ:
      case X86_INS_WRUSSD:
      case X86_INS_WRUSSQ:
      case X86_INS_CLRSSBSY:
      case X86_INS_SETSSBSY:
        return RegisterOp::ShadowData;
      }
  }
  if (Bound && CET &&
      (EPC.cetControl(CPL) & (X86SgxCETState::Shadow | X86SgxCETState::IBT))) {
    if (Bytes.size() == 5 && Bytes.front() == 0xe8)
      return RegisterOp::RelativeCall;
    if ((Bytes.size() == 1 && Bytes.front() == 0xc3) ||
        (Bytes.size() == 3 && Bytes.front() == 0xc2))
      return RegisterOp::NearReturn;
    if (isCETIndirectBranch(Bytes))
      return RegisterOp::IndirectBranch;
  }
  if (Bound && EPC.Features.ShadowStack &&
      (Bytes.size() == 4 || Bytes.size() == 5) && Bytes[0] == 0xf3) {
    const bool Rex = Bytes.size() == 5;
    const auto Tail = Bytes.take_back(3);
    if ((!Rex || (Bytes[1] & 0xf0) == 0x40) && Tail[0] == 0x0f &&
        Tail[1] == 0x1e && (Tail[2] & 0xf8) == 0xc8)
      return Rex && (Bytes[1] & 8) ? RegisterOp::ReadSSP64
                                   : RegisterOp::ReadSSP32;
  }
  if (Bytes.size() == 3 && Bytes[0] == 0x0f && Bytes[1] == 1) {
    if (Bytes[2] == 0xee)
      return RegisterOp::ReadPKRU;
    if (Bytes[2] == 0xef)
      return RegisterOp::WritePKRU;
  }
  return std::nullopt;
}

llvm::Expected<X86ModeExecutionResult> X86SgxExecution::executeRegister(
    X86ModeState &S, X86PagedMemory &M, llvm::ArrayRef<uint8_t> Bytes,
    RegisterOp Op, X86EventKind &Kind, X86SgxInstructionProgress &Progress,
    bool Fetched) {
  X86ModeExecutionResult Out;
  auto &EPC = *M.sgxMemory();
  auto &R = modeRegisters(S);
  const auto CPL = modeCPL(S, M.controls());
  if ((R.RFlags & 0x100) && !S.Debug)
    return llvm::createStringError(
        "single-stepping a CET or PKRU operation requires the debug bank");
  if (!Fetched) {
    auto Ready = fetchX86SystemInstruction(S, M, Bytes, {}, Out, Kind);
    if (!Ready)
      return Ready.takeError();
    if (!*Ready)
      return Out;
  }
  switch (Op) {
  case RegisterOp::ShadowData:
    return shadowData(S, M, Bytes, Progress, std::move(Out));
  case RegisterOp::RelativeCall:
  case RegisterOp::IndirectBranch:
  case RegisterOp::NearReturn:
    return cetBranch(S, M, Bytes, Op, Progress, std::move(Out));
  case RegisterOp::EnclaveDebugBreak:
    Out.Exception = X86MemoryException{uint8_t(EPC.suppressesEnclaveDebug() ? 6
                                               : Bytes[0] == 0xcc ? 3
                                                                  : 1),
                                       0,
                                       {}};
    return Out;
  case RegisterOp::EndBranch:
    completeEndBranch(M, CPL);
    break;
  case RegisterOp::ReadSSP32:
  case RegisterOp::ReadSSP64:
    if ((M.controls().CR4 & (1u << 23)) &&
        (EPC.cetControl(CPL) & X86SgxCETState::Shadow)) {
      const unsigned Reg =
          (Bytes.back() & 7) + (Bytes.size() == 5 && (Bytes[1] & 1) ? 8 : 0);
      R.GPR[Reg] =
          Op == RegisterOp::ReadSSP64 ? EPC.CET->SSP : uint32_t(EPC.CET->SSP);
    }
    break;
  case RegisterOp::ReadPKRU:
  case RegisterOp::WritePKRU: {
    if (!(M.controls().CR4 & (1u << 22))) {
      Out.Exception = X86MemoryException{6, 0, {}};
      return Out;
    }
    if (uint32_t(R.GPR[1]) ||
        (Op == RegisterOp::WritePKRU && uint32_t(R.GPR[2]))) {
      Out.Exception = X86MemoryException{13, 0, {}};
      return Out;
    }
    if (Op == RegisterOp::ReadPKRU) {
      R.GPR[0] = M.controls().PKRU;
      R.GPR[2] = 0;
    } else {
      auto C = M.controls();
      C.PKRU = uint32_t(R.GPR[0]);
      llvm::cantFail(M.bindControls(C));
    }
    break;
  }
  }
  retireEnclaveLeaf(S, Bytes.size(), Out);
  return Out;
}

std::optional<uint64_t> X86SgxExecution::readCETMSR(const X86PagedMemory &M,
                                                    uint32_t Index) {
  const auto &E = *M.sgxMemory();
  if (Index == UserCETMSR)
    return E.CET->UserCET;
  if (Index == SupervisorCETMSR)
    return E.SystemCET.SupervisorCET;
  if (!E.Features.ShadowStack)
    return std::nullopt;
  if (Index >= FirstSSPMSR && Index < InterruptTableMSR)
    return E.SystemCET.PrivilegeSSP[Index - FirstSSPMSR];
  if (Index == InterruptTableMSR && M.features().LongMode)
    return E.SystemCET.InterruptSSPTable;
  return std::nullopt;
}

bool X86SgxExecution::writeCETMSR(X86PagedMemory &M, uint32_t Index,
                                  uint64_t Value) {
  if (!readCETMSR(M, Index) ||
      (M.features().LongMode
           ? !llvm::isIntN(M.features().LA57 ? 57 : 48, int64_t(Value))
           : Value > UINT32_MAX))
    return false;
  auto &E = *M.sgxMemory();
  auto User = *E.CET;
  auto System = E.SystemCET;
  if (Index == UserCETMSR)
    User.UserCET = Value;
  else if (Index == SupervisorCETMSR)
    System.SupervisorCET = Value;
  else if (Index == InterruptTableMSR)
    System.InterruptSSPTable = Value;
  else
    System.PrivilegeSSP[Index - FirstSSPMSR] = Value;
  if (auto Error = E.bindCET(User, System)) {
    llvm::consumeError(std::move(Error));
    return false;
  }
  return true;
}

void X86SgxExecution::fastSystemCET(X86PagedMemory &M, uint8_t OldCPL,
                                    bool Enter) {
  if (!(M.controls().CR4 & (1u << 23)))
    return;
  auto &E = *M.sgxMemory();
  auto &User = *E.CET;
  auto &System = E.SystemCET;
  if (Enter) {
    if (E.cetControl(OldCPL) & X86SgxCETState::Shadow)
      System.PrivilegeSSP[3] = M.controls().EFER & 0x400
                                   ? uint64_t(llvm::SignExtend64(
                                         User.SSP, M.features().LA57 ? 57 : 48))
                                   : uint32_t(User.SSP);
    if (System.SupervisorCET & X86SgxCETState::Shadow)
      User.SSP = 0;
    if (System.SupervisorCET & X86SgxCETState::IBT)
      System.SupervisorCET =
          (System.SupervisorCET & ~X86SgxCETState::Suppress) |
          X86SgxCETState::Tracker;
  } else if (User.UserCET & X86SgxCETState::Shadow)
    User.SSP = System.PrivilegeSSP[3];
}

void X86SgxExecution::completeEndBranch(X86PagedMemory &M, uint8_t CPL) {
  if (!(M.controls().CR4 & (1u << 23)) || !M.sgxMemory() ||
      !M.sgxMemory()->cet())
    return;
  auto &EPC = *M.sgxMemory();
  auto &Config = CPL == 3 ? EPC.CET->UserCET : EPC.SystemCET.SupervisorCET;
  if (Config & X86SgxCETState::IBT)
    Config &= ~(X86SgxCETState::Tracker | X86SgxCETState::Suppress);
}

llvm::Expected<bool> X86SgxExecution::prepareCET(
    X86PagedMemory &M, const X86SgxEnclave &Enclave, const X86SgxPage &TCS,
    uint32_t Frame, bool Restore, X86SgxFrameProgress &Progress,
    X86SgxCETState &Incoming, X86ModeExecutionResult &Out) {
  auto &EPC = *M.sgxMemory();
  const auto &F = EPC.Features;
  if (!F.cetMask())
    return true;
  if (!EPC.CET || (F.ShadowStack && !M.features().CETShadowStack) ||
      (F.IndirectBranchTracking && !M.features().CETIndirectBranch))
    return llvm::createStringError(
        "enclave CET requires its matching processor and user CET bank");
  const auto &Root = EPC.Package->Pages.at(Enclave.SECS).Bytes;
  const uint64_t Config = Root[32], Bitmap = le::read64le(Root.data() + 24);
  auto GP = [&] {
    Out.Exception = X86MemoryException{13, 0, {}};
    return false;
  };
  if ((Config & ~F.cetMask()) ||
      (Bitmap && (!F.IndirectBranchTracking || (Bitmap & 4095))) ||
      ((Config || Bitmap) &&
       (!(le::read64le(Root.data() + 48) & X86SgxFeatures::CET) ||
        !(M.controls().CR4 & (1u << 23)))))
    return GP();
  if (!(Config & (X86SgxCETState::Shadow | X86SgxCETState::IBT)))
    return true;
  Incoming.UserCET = Config;
  if ((Config & (X86SgxCETState::IBT | X86SgxCETState::Legacy)) ==
      (X86SgxCETState::IBT | X86SgxCETState::Legacy))
    Incoming.UserCET += Enclave.Base + Bitmap;
  constexpr unsigned SlotSize = 16;
  const uint64_t Offset = le::read64le(TCS.Bytes.data() + 72);
  if ((Offset & (SlotSize - 1)) || Offset > Enclave.Size - SlotSize ||
      Frame > (Enclave.Size - SlotSize - Offset) / SlotSize)
    return GP();
  const uint64_t Address = Enclave.Base + Offset + uint64_t(Frame) * SlotSize;
  const uint64_t Page = llvm::alignDown(Address, uint64_t(X86SgxPage::Size));
  if (!Progress.CETSaveAddress) {
    uint64_t Physical;
    auto Ready =
        walkOperand(M, {Page, MemoryAccessKind::Write, 3}, Out, Physical);
    if (!Ready || !*Ready)
      return Ready;
    auto I = EPC.Package->Pages.find(Physical);
    if (I == EPC.Package->Pages.end() || !I->second.Valid ||
        I->second.Pending || I->second.Blocked || I->second.Modified ||
        I->second.OwnerSECS != Enclave.SECS || I->second.Linear != Page ||
        I->second.Type != X86SgxPageType::ShadowRest ||
        I->second.Permissions !=
            (MemoryPermission::Read | MemoryPermission::Write)) {
      Out.Exception = x86PageFault(0x8001, M.controls(),
                                   {Page, MemoryAccessKind::Write, 3});
      return false;
    }
    Progress.CETSaveAddress = Physical + (Address - Page);
  }
  const uint64_t PA = *Progress.CETSaveAddress;
  const auto *Slot =
      EPC.Package->Pages.at(llvm::alignDown(PA, uint64_t(X86SgxPage::Size)))
          .Bytes.data() +
      (PA % X86SgxPage::Size);
  if (Restore) {
    const uint64_t SSP = le::read64le(Slot), Tracking = le::read64le(Slot + 8);
    if (!llvm::isIntN(M.controls().CR4 & 0x1000 ? 57 : 48, int64_t(SSP)) ||
        (SSP & 3) || Tracking > 2 || (!F.ShadowStack && SSP) ||
        (!F.IndirectBranchTracking && Tracking))
      return GP();
    Incoming.SSP = SSP;
    Incoming.UserCET |= (Tracking & 1 ? X86SgxCETState::Suppress : 0) |
                        (Tracking & 2 ? X86SgxCETState::Tracker : 0);
  } else if (Config & X86SgxCETState::Shadow)
    Incoming.SSP = le::read64le(TCS.Bytes.data() + 80);
  return true;
}

void X86SgxExecution::leaveCET(X86SgxMemory &EPC, uint64_t CR4, bool AEX) {
  const auto &T = *EPC.Running;
  if (!T.OutsideCET)
    return;
  const auto Inside = *EPC.CET;
  const bool Enabled = CR4 & (uint64_t{1} << 23);
  if (Enabled && T.CETSaveAddress) {
    const auto PA = *T.CETSaveAddress;
    auto *Slot =
        EPC.Package->Pages.at(llvm::alignDown(PA, uint64_t(X86SgxPage::Size)))
            .Bytes.data() +
        (PA % X86SgxPage::Size);
    if (Inside.UserCET & X86SgxCETState::Shadow) {
      le::write64le(EPC.Package->Pages.at(T.TCS).Bytes.data() + 80, Inside.SSP);
      if (AEX)
        le::write64le(Slot, Inside.SSP);
    }
    if (AEX && (Inside.UserCET & X86SgxCETState::IBT))
      le::write64le(Slot + 8,
                    ((Inside.UserCET & X86SgxCETState::Suppress) ? 1 : 0) |
                        ((Inside.UserCET & X86SgxCETState::Tracker) ? 2 : 0));
  }
  EPC.CET = T.OutsideCET;
  if (Enabled && (EPC.CET->UserCET & X86SgxCETState::IBT)) {
    EPC.CET->UserCET &= ~X86SgxCETState::Suppress;
    EPC.CET->UserCET |= X86SgxCETState::Tracker;
  }
}
} // namespace neverd::analysis::detail

//===- AArch64LinuxAlternative.cpp - arm64 Linux alternative edges --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/low/AArch64LinuxAlternative.h"

#include "neverd/ir/intrinsics/AArch64/AArch64LinuxCFI.h"
#include "neverd/ir/intrinsics/AArch64/AArch64LinuxFault.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/lift/LiftCommon.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/BranchEncoding.h"

#include <algorithm>
#include <iterator>

namespace neverd {

llvm::ArrayRef<AArch64LinuxAlternative>
aarch64LinuxAlternativesFrom(const BinaryImage &Image, va_t Address) {
  if (!Image.AArch64LinuxKernel)
    return {};
  const auto Alts = llvm::ArrayRef(Image.AArch64LinuxKernel->Alternatives);
  if (Alts.empty())
    return {};
  const auto It =
      std::lower_bound(Alts.begin(), Alts.end(), Address,
                       [](const auto &Alt, va_t VA) { return Alt.Site < VA; });
  return llvm::ArrayRef(It, Alts.end());
}

bool aarch64LinuxAlternativeIsCurrent(const BinaryImage &Image,
                                      const AArch64LinuxAlternative &Alt) {
  if (Image.BytePatchRanges.empty())
    return true;
  const auto &Kernel = *Image.AArch64LinuxKernel;
  const auto [Callback, Extent] = Kernel.NopCallback;
  const auto Size = Extent && Alt.Replacement == Callback ? Extent : Alt.Size;
  return !Image.hasBytePatchIn(Alt.Site, Alt.Size) &&
         !Image.hasBytePatchIn(Alt.Replacement, Size) &&
         !Image.hasBytePatchIn(Kernel.TableStart, Kernel.TableSize);
}

bool liftLinuxCFIBreak(const BinaryImage &Image, va_t Site,
                       std::vector<LowOp> &Ops) {
  if (Ops.size() != 1 || Ops.front().Opcode != NdOp::INTRINSIC)
    return false;
  auto &Op = Ops.front();
  if (Op.NumInputs != 2 || Op.Output.Size ||
      Op.Inputs[0] != NdVar::cst(unsigned(Intrinsic::Brk), 2) ||
      !Op.Inputs[1].isConst())
    return false;
  const auto Guard = aarch64_linux::cfiBreak(Op.Inputs[1].Offset);
  if (!Guard || Site < 8 || !Image.AArch64LinuxKernel ||
      !Image.hasExecutableCodeOwnerRange(Site - 8, 16) ||
      Image.AArch64LinuxKernel->mayPatchInstructions(Image, Site - 8, Site + 8))
    return false;

  // The immediate alone cannot distinguish this handler from an ordinary
  // fatal breakpoint. Require CMP Wscratch,Wtype; B.EQ over this BRK and
  // BR/BLR through the same register the handler reads from pt_regs.
  const auto *Code = Image.readVA(Site - 8, 16);
  if (!Code)
    return false;
  const auto Compare = readLE<uint32_t>(Code);
  const auto Scratch = (Compare >> 5) & 31;
  const auto Transfer = readLE<uint32_t>(Code + 12);
  if ((Compare & ~(31u << 5)) != (0x6B00001Fu | (Guard->type() << 16)) ||
      Scratch == 31 || Scratch == Guard->type() || Scratch == Guard->target() ||
      readLE<uint32_t>(Code + 4) != 0x54000040 ||
      readLE<uint32_t>(Code + 8) !=
          (0xD4200000u | (unsigned(Guard->Code) << 5)) ||
      (Transfer & ~(1u << 21)) != (0xD61F0000u | (Guard->target() << 5)))
    return false;

  Op.Inputs[0] = NdVar::cst(unsigned(Intrinsic::A64_LinuxCFIBreak), 2);
  Op.addInput(NdVar::reg(a64reg::X0 + 8 * Guard->target(), 8));
  Op.addInput(NdVar::reg(a64reg::X0 + 8 * Guard->type(), 8));
  return true;
}

bool isLinuxCFIBreak(const LowOp &Op) {
  if (Op.Opcode != NdOp::INTRINSIC || Op.NumInputs != 4 || Op.Output.Size ||
      Op.Inputs[0] != NdVar::cst(unsigned(Intrinsic::A64_LinuxCFIBreak), 2) ||
      !Op.Inputs[1].isConst() || Op.Inputs[1].Size != 2)
    return false;
  const auto Guard = aarch64_linux::cfiBreak(Op.Inputs[1].Offset);
  return Guard &&
         Op.Inputs[2] == NdVar::reg(a64reg::X0 + 8 * Guard->target(), 8) &&
         Op.Inputs[3] == NdVar::reg(a64reg::X0 + 8 * Guard->type(), 8);
}

void liftLinuxPhysvirtOffset(va_t Site, std::vector<LowOp> &Ops) {
  if (Ops.size() != 1 || Ops.front().Opcode != NdOp::COPY ||
      !Ops.front().Output.isReg() || Ops.front().Output.Size != 8)
    return;
  const auto Offset = Ops.front().Output;
  Ops.clear();
  LiftStateBase Lift(Site, 4, Ops);
  Lift.emitIntrinsic(Intrinsic::A64_LinuxAlternativeApplied, Offset,
                     {NdVar::scalar(kAArch64LinuxAlwaysCallback, 4)});
}

void liftLinuxHypVAUpdate(const BinaryImage &Image, va_t Site,
                          std::vector<LowOp> &Ops) {
  if (Ops.size() != 1 || Ops.front().Opcode != NdOp::INT_AND)
    return;
  auto &Op = Ops.front();
  if (!Op.Output.isReg() || Op.Output.Size != 8 || Op.NumInputs != 2 ||
      Op.Inputs[0] != Op.Output || !Op.Inputs[1].isConst() ||
      Op.Inputs[1].Offset != 1)
    return;
  const auto Cap = Image.AArch64LinuxKernel->hypVAUpdateCapability(Image, Site);
  if (!Cap)
    return;
  // Do not let the unpatched AND #1 prove an index bound during discovery.
  // The other four real instructions retain their register effects. At full
  // width ROR #1; ADD #0; ADD #0; ROR #63 is an identity on the result.
  Op.Opcode = NdOp::INTRINSIC;
  Op.Inputs[0] =
      NdVar::cst(unsigned(Intrinsic::A64_LinuxAlternativeApplied), 2);
  Op.Inputs[1] = Op.Output;
  Op.addInput(NdVar::scalar(*Cap, 4));
}

void verifyLinuxDataCallbacks(LowBlock &Block,
                              llvm::function_ref<bool(va_t)> IsRoot) {
  const auto Boundaries = llvm::ArrayRef(Block.InstructionBoundaries);
  for (size_t I = 0; I < Boundaries.size(); ++I) {
    const auto &First = Boundaries[I];
    if (First.OpCount != 1)
      continue;
    auto &Op = Block.Ops[First.FirstOp];
    if (Op.Opcode != NdOp::INTRINSIC ||
        (Op.NumInputs != 2 && Op.NumInputs != 3) || Op.Output.Size != 8 ||
        !Op.Inputs[0].isConst() ||
        Op.Inputs[0].Offset != unsigned(Intrinsic::A64_LinuxAlternativeApplied))
      continue;
    // Only the three NOPs after a physical-offset MOVZ can have no ops.
    unsigned N = 1;
    for (; N < 5 && I + N < Boundaries.size(); ++N) {
      const auto &Next = Boundaries[I + N];
      if (Next.Address != First.Address + N * 4 || Next.Size != 4 ||
          (!Next.OpCount && (Op.NumInputs == 3 || N == 4)) ||
          IsRoot(Next.Address))
        break;
    }
    if (N == 5)
      continue;
    // A separately reachable suffix cannot be replayed by one expression.
    // Keep MOVZ #0 or AND #1 and every later instruction in that case.
    if (Op.NumInputs == 2) {
      Op.Opcode = NdOp::COPY;
      Op.Inputs[0] = NdVar::scalar(0, 8);
      Op.Inputs[1] = {};
      Op.NumInputs = 1;
      continue;
    }
    Op.Opcode = NdOp::INT_AND;
    Op.Inputs[0] = Op.Output;
    Op.Inputs[1] = NdVar::scalar(1, 8);
    Op.Inputs[2] = {};
    Op.NumInputs = 2;
  }
}

void liftLinuxAlternative(const AArch64LinuxAlternative &Alt,
                          std::vector<LowOp> &Ops) {
  const bool Direct = Alt.DirectTarget != InvalidVA;
  const auto Target = Direct                ? Alt.DirectTarget
                      : Alt.ReplacementNops ? Alt.continuation()
                                            : Alt.Replacement;
  if (Direct || std::all_of(Ops.begin(), Ops.end(), [](const LowOp &Op) {
        return Op.Opcode == NdOp::NOP;
      }))
    Ops.clear();
  std::vector<LowOp> Guard;
  Guard.reserve(3 + Ops.size());
  LiftStateBase Lift(Alt.Site, 4, Guard);
  const NdVar Applied = Lift.makeTemp(4);
  Lift.emitIntrinsic(Intrinsic::A64_LinuxAlternativeApplied, Applied,
                     {NdVar::scalar(Alt.Capability, 2)});
  const NdVar Take = Lift.makeTemp(1);
  Lift.emit(Direct && !Alt.BranchWhenApplied ? NdOp::INT_EQUAL
                                             : NdOp::INT_NOTEQUAL,
            Take, {Applied, NdVar::scalar(0, 4)});
  Lift.emit(NdOp::COND_BR, {}, {NdVar::cst(Target, 8), Take});
  // The guard is synthetic. The original operations keep their sequence
  // numbers for typed calls and source mappings.
  if (!Ops.empty())
    for (auto &Op : Guard)
      Op.Seq = -1;
  Guard.insert(Guard.end(), std::make_move_iterator(Ops.begin()),
               std::make_move_iterator(Ops.end()));
  Ops = std::move(Guard);
}

llvm::ArrayRef<AArch64LinuxJumpLabel>
aarch64LinuxJumpLabelsFrom(const BinaryImage &Image, va_t Address) {
  if (!Image.AArch64LinuxKernel)
    return {};
  const auto Labels = llvm::ArrayRef(Image.AArch64LinuxKernel->JumpLabels);
  const auto It =
      std::lower_bound(Labels.begin(), Labels.end(), Address,
                       [](const auto &L, va_t VA) { return L.Site < VA; });
  return llvm::ArrayRef(It, Labels.end());
}

bool aarch64LinuxJumpLabelIsCurrent(const BinaryImage &Image,
                                    const AArch64LinuxJumpLabel &Label) {
  return Image.BytePatchRanges.empty() ||
         (!Image.hasBytePatchIn(Label.Site, 4) &&
          !Image.hasBytePatchIn(Label.Record, 16));
}

void liftLinuxJumpLabel(const AArch64LinuxJumpLabel &Label,
                        std::vector<LowOp> &Ops) {
  Ops.clear();
  LiftStateBase Lift(Label.Site, 4, Ops);
  const NdVar Selected = Lift.makeTemp(4);
  Lift.emitIntrinsic(Intrinsic::A64_LinuxAlternativeApplied, Selected,
                     {NdVar::dataAddress(Label.KeyAndFlags, 8),
                      NdVar::scalar(Label.InitiallyTaken, 1)});
  const NdVar Take = Lift.makeTemp(1);
  Lift.emit(NdOp::INT_NOTEQUAL, Take, {Selected, NdVar::scalar(0, 4)});
  Lift.emit(NdOp::COND_BR, {}, {NdVar::cst(Label.Target, 8), Take});
}

// Before typed tables, get_user/put_user used a physically separate
// "mov wErr, #-EFAULT; [mov xData, #0]; b next" sequence. Require the
// exact data destination and return PC, not just a nearby branch.
namespace {
using aarch64_linux::Effect;
using aarch64_linux::Instruction;
using aarch64_linux::LegacyZeroPad;

// Resume is always the continuation in the original owner, not the
// address of the table or an out-of-line fragment.
struct AccessFixup {
  va_t Resume;
  unsigned Type;
  unsigned Error = 31;
  unsigned ErrorSource = 31;
  unsigned Scratch = 31;
};

std::optional<AccessFixup> legacyFixup(const BinaryImage &Image,
                                       const AArch64LinuxExceptionSite &Site,
                                       const Instruction &Op, unsigned Base,
                                       unsigned Data) {
  const auto [Begin, End] = Image.AArch64LinuxKernel->FixupText;
  const va_t At = Site.Fixup;
  if (At < Begin || At >= End || End - At < 8)
    return std::nullopt;
  const auto *First = Image.readVA(At, 4);
  if (!First)
    return std::nullopt;
  const auto Word = readLE<uint32_t>(First);
  const bool Load = Op.Action == Effect::Load;
  const bool Pad =
      Op.Code == 0xf9400000 && (Word & ~31u) == (0x927df000u | Base << 5);
  const unsigned Bytes = Pad ? 24 : Load ? 12 : 8;
  if (End - At < Bytes || Image.hasBytePatchIn(At, Bytes))
    return std::nullopt;
  const auto *Code = Image.readVA(At, Bytes);
  if (!Code)
    return std::nullopt;
  const auto get = [&](unsigned I) { return readLE<uint32_t>(Code + 4 * I); };
  const auto Back = get(Bytes / 4 - 1);
  if (!branch::A64Branch.matches(Back))
    return std::nullopt;
  const auto Resume = branch::a64BranchTarget(Back, At + Bytes - 4);
  if (!Resume || *Resume <= Site.PC)
    return std::nullopt;
  const auto Reg = Word & 31;
  if (Pad) {
    // load_unaligned_zeropad: align down, load once from the first
    // page, and discard the leading bytes using the original address.
    if (Reg == 31 || Reg == Base || Reg == Data || Base == Data ||
        get(1) != (0xf9400000u | Reg << 5 | Data) ||
        get(2) != (0x92400800u | Base << 5 | Reg) ||
        get(3) != (0xd37df000u | Reg << 5 | Reg) ||
        get(4) != (0x9ac02400u | Reg << 16 | Data << 5 | Data) ||
        *Resume != Site.PC + 4)
      return std::nullopt;
    return AccessFixup{*Resume, LegacyZeroPad, 31, 31, Reg};
  }
  if (Load && (Reg == Data || get(1) != (0xd2800000u | Data)))
    return std::nullopt;
  if ((Word & ~31u) == 0x128001a0)
    return AccessFixup{*Resume, 0, Reg};
  // Futex macros can copy the error from a supplied W register.
  if ((Op.Action == Effect::LoadExclusive ||
       Op.Action == Effect::StoreExclusive) &&
      (Word & 0xffe0ffe0) == 0x2a0003e0 && ((Word >> 16) & 31) != 31)
    return AccessFixup{*Resume, 0, Reg, (Word >> 16) & 31};
  return std::nullopt;
}

std::optional<AccessFixup> typedFixup(const AArch64LinuxExceptionSite &Site,
                                      const Instruction &Op, unsigned Base,
                                      unsigned Data) {
  if (!aarch64_linux::Access::get(Op.Code, Site.Type))
    return std::nullopt;
  AccessFixup Fix{Site.Fixup, Site.Type};
  if (Site.Type == 4 || Site.Type == 5) {
    // The type number changed when UACCESS_CPY was inserted. Only an
    // LDR X with both register fields and the next PC can use this form.
    if (Site.Fixup != Site.PC + 4 || Site.Data != (Base << 5 | Data))
      return std::nullopt;
    return Fix;
  }
  Fix.Error = Site.Data & 31;
  const unsigned Zero = Site.Data >> 5;
  // An asm-goto load must retain the incoming destination on failure.
  // A plain get_user instead clears it in the kernel's pt_regs.
  if (Op.Action == Effect::Load) {
    if (Site.Fixup == Site.PC + 4 ? Zero != Data || Fix.Error == Data
                                  : Site.Data != 0x3ff)
      return std::nullopt;
  } else if (Zero != 31)
    return std::nullopt;
  return Fix;
}

bool hasAccess(llvm::ArrayRef<LowOp> Ops, Effect Action) {
  return llvm::any_of(Ops, [Action](const LowOp &O) {
    if (Action == Effect::Load || Action == Effect::Store)
      return O.Opcode == (Action == Effect::Load ? NdOp::LOAD : NdOp::STORE);
    if (O.Opcode != NdOp::INTRINSIC || !O.NumInputs || !O.Inputs[0].isConst())
      return false;
    const auto Id = static_cast<Intrinsic>(O.Inputs[0].Offset);
    switch (Action) {
    case Effect::Cache:
      return Id == Intrinsic::Dc || Id == Intrinsic::Ic;
    case Effect::GCS:
      return Id == Intrinsic::A64_Gcssttr;
    case Effect::LoadExclusive:
      return Id == Intrinsic::A64_Ldxr;
    case Effect::StoreExclusive:
      return Id == Intrinsic::A64_Stxr || Id == Intrinsic::A64_Stlxr;
    default:
      return false;
    }
  });
}

void liftUserAccess(const BinaryImage &Image,
                    const AArch64LinuxExceptionSite &Site,
                    llvm::function_ref<bool(va_t)> OwnsContinuation,
                    std::vector<LowOp> &Ops) {
  if (Image.hasBytePatchIn(Site.Record, Site.size()) ||
      Image.hasBytePatchIn(Site.PC, 4))
    return;
  const auto Word = readLE<uint32_t>(Image.readVA(Site.PC, 4));
  const auto *Op = aarch64_linux::faultInstruction(Word);
  // An exception record cannot turn a rejected instruction into a load.
  if (!Op || !hasAccess(Ops, Op->Action))
    return;
  const unsigned Data = Word & 31;
  const unsigned Base = Op->Action == Effect::Cache ? Data : (Word >> 5) & 31;
  const bool ExclusiveStore = Op->Action == Effect::StoreExclusive;
  const unsigned Dest = ExclusiveStore ? (Word >> 16) & 31 : Data;
  if (Data == 31 || Base == 31 || Dest == 31 ||
      (ExclusiveStore && (Dest == Data || Dest == Base)))
    return;
  const auto Fix = Site.Format == AArch64LinuxExceptionSite::Typed
                       ? typedFixup(Site, *Op, Base, Data)
                       : legacyFixup(Image, Site, *Op, Base, Data);
  if (!Fix || !OwnsContinuation(Fix->Resume))
    return;
  const bool Branch = Fix->Resume != Site.PC + 4;
  if (!Branch && (Op->Action == Effect::LoadExclusive || ExclusiveStore))
    return;
  const auto reg = [](unsigned R) { return NdVar::reg(a64reg::X0 + 8 * R, 8); };
  const NdVar Address = reg(Base);
  const auto Code = NdVar::scalar(Op->Code, 4);
  const auto Handler = NdVar::scalar(Fix->Type, 2);
  const bool Pair = Op->writesRegister();
  Ops.clear();
  LiftStateBase Lift(Site.PC, 4, Ops);
  const auto Fault = Lift.makeTemp(4);
  const auto Result = Pair ? Lift.makeTemp(16) : Fault;
  const auto Kind =
      Pair ? Intrinsic::A64_LinuxFaultLoad : Intrinsic::A64_LinuxFaultStore;
  if (Op->takesValue()) {
    const auto Order = !ExclusiveStore       ? NdMemoryOrdering::None
                       : (Word & (1u << 15)) ? NdMemoryOrdering::Release
                                             : NdMemoryOrdering::Relaxed;
    Lift.emitIntrinsic(Kind, Result, {Code, Handler, Address, reg(Data)},
                       Order);
  } else
    Lift.emitIntrinsic(Kind, Result, {Code, Handler, Address},
                       Op->Action == Effect::LoadExclusive
                           ? NdMemoryOrdering::Relaxed
                           : NdMemoryOrdering::None);
  if (Pair)
    Lift.emit(NdOp::SUBBYTES, Fault, {Result, NdVar::scalar(8, 4)});
  // Futex loops can use the same W register for STLXR's status and
  // -EFAULT. In that case both exits define the destination. Make it
  // one definition before the branch, including its W/X projections.
  const bool SharedResult = Pair && Dest == Fix->Error;
  if (Fix->Error != 31 || Fix->Scratch != 31 || Branch) {
    const auto Take = Lift.makeTemp(1);
    Lift.emit(NdOp::INT_NOTEQUAL, Take, {Fault, NdVar::scalar(0, 4)});
    if (Fix->Error != 31) {
      const auto Status = reg(Fix->Error);
      // Legacy MOV Wn clears the high half. A typed exception writes
      // the signed error to the entire X register through pt_regs.
      auto Error = NdVar::scalar(Fix->Type ? uint64_t(-14) : uint32_t(-14), 8);
      if (Fix->ErrorSource != 31) {
        Error = Lift.makeTemp(8);
        Lift.emit(NdOp::INT_ZEXT, Error,
                  {NdVar::reg(reg(Fix->ErrorSource).Offset, 4)});
      }
      auto Success = Status;
      if (SharedResult) {
        Success = Lift.makeTemp(8);
        Lift.emit(NdOp::SUBBYTES, Success, {Result, NdVar::scalar(0, 4)});
      }
      Lift.emit(NdOp::SELECT, Status, {Take, Error, Success});
    } else if (Fix->Scratch != 31) {
      const auto Offset = Lift.makeTemp(8), Bits = Lift.makeTemp(8);
      Lift.emit(NdOp::INT_AND, Offset, {Address, NdVar::scalar(7, 8)});
      Lift.emit(NdOp::INT_LEFT, Bits, {Offset, NdVar::scalar(3, 4)});
      const auto Temp = reg(Fix->Scratch);
      Lift.emit(NdOp::SELECT, Temp, {Take, Bits, Temp});
    }
    if (Branch)
      Lift.emit(NdOp::COND_BR, {}, {NdVar::cst(Fix->Resume, 8), Take});
  }
  // A fault branch skips this writeback. Keep it inside the instruction
  // guard, not on both outgoing edges.
  if (Pair && !SharedResult)
    Lift.emit(NdOp::SUBBYTES, reg(Dest), {Result, NdVar::scalar(0, 4)});
}

} // namespace

void liftLinuxFault(const BinaryImage &Image,
                    const AArch64LinuxExceptionSite &Site,
                    llvm::function_ref<bool(va_t)> OwnsContinuation,
                    std::vector<LowOp> &Ops) {
  if (Site.Format != AArch64LinuxExceptionSite::KVM)
    return liftUserAccess(Image, Site, OwnsContinuation, Ops);
  if (!Site.isKVMTranslation(Image) || Ops.size() != 1)
    return;
  const auto &Sys = Ops.front();
  // A SYS alias not yet named by the decoder can still have the exact
  // translation field. Do not replace an unsupported or unrelated lift.
  if (Sys.Opcode != NdOp::INTRINSIC || Sys.NumInputs != 3 ||
      !Sys.Inputs[0].isConst() || !Sys.Inputs[1].isConst() ||
      (Sys.Inputs[0].Offset != unsigned(Intrinsic::At) &&
       Sys.Inputs[0].Offset != unsigned(Intrinsic::Dc)) ||
      Sys.Inputs[2].Size != 8 ||
      !aarch64_linux::translation(Sys.Inputs[1].Offset))
    return;
  const auto Field = Sys.Inputs[1], Address = Sys.Inputs[2];
  Ops.clear();
  LiftStateBase Lift(Site.PC, 4, Ops);
  const NdVar Fault = Lift.makeTemp(4), Take = Lift.makeTemp(1);
  Lift.emitIntrinsic(Intrinsic::A64_LinuxKVMAT, Fault, {Field, Address});
  Lift.emit(NdOp::INT_NOTEQUAL, Take, {Fault, NdVar::scalar(0, 4)});
  Lift.emit(NdOp::COND_BR, {}, {NdVar::cst(Site.Fixup, 8), Take});
}

void bindLinuxAlternativeInstruction(const AArch64LinuxAlternative &Alt,
                                     va_t Storage, std::vector<LowOp> &Ops) {
  for (auto &Op : Ops) {
    Op.Addr = Storage;
    if ((Op.Opcode != NdOp::BRANCH && Op.Opcode != NdOp::COND_BR &&
         Op.Opcode != NdOp::CALL) ||
        !Op.NumInputs || !Op.Inputs[0].isConst())
      continue;
    auto &Target = Op.Inputs[0].Offset;
    if (Target - Alt.Site < Alt.Size)
      Target = Alt.Replacement + (Target - Alt.Site);
  }
}

void liftLinuxAlternativeBranch(const BinaryImage &Image, va_t Site,
                                std::vector<LowOp> &Ops) {
  const auto Alts = aarch64LinuxAlternativesFrom(Image, Site);
  if (!Alts.empty() && Alts.front().Site == Site &&
      Alts.front().DirectTarget != InvalidVA &&
      aarch64LinuxAlternativeIsCurrent(Image, Alts.front())) {
    liftLinuxAlternative(Alts.front(), Ops);
    return;
  }
  const auto Labels = aarch64LinuxJumpLabelsFrom(Image, Site);
  if (!Labels.empty() && Labels.front().Site == Site &&
      aarch64LinuxJumpLabelIsCurrent(Image, Labels.front()))
    liftLinuxJumpLabel(Labels.front(), Ops);
}

} // namespace neverd

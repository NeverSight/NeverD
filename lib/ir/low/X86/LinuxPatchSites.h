//===- LinuxPatchSites.h - Linux x86 linked CFG effects ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_LOW_X86_LINUXPATCHSITES_H
#define NEVERD_LIB_IR_LOW_X86_LINUXPATCHSITES_H

#include "neverd/ir/X86/LinuxXstate.h"
#include "neverd/ir/low/LowInstructionOperations.h"
#include "neverd/ir/low/X86/X86LinuxBug.h"
#include "neverd/lift/LiftCommon.h"
#include "neverd/lift/X86/X86Lifter.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/X86LinuxPatchSites.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"

#include <algorithm>

namespace neverd {

inline bool x86LinuxColdBranch(const BinaryImage &Image, va_t Entry,
                               va_t Source, va_t Target) {
  if (!Image.X86LinuxSites)
    return false;
  const auto &Parts = Image.X86LinuxSites->ColdParts;
  const auto It = Parts.find(Target);
  if (It == Parts.end() || It->second.Parent != Entry)
    return false;
  // A hot branch may enter the middle of the partition. A later branch
  // within that partition back to its first instruction still owns the
  // same frame. Do not extend that proof to another cold function.
  const auto &Part = It->second;
  const bool FromParent = Source >= Entry && Source - Entry < Part.ParentSize;
  const bool FromPart = Source >= Target && Source - Target < Part.Size;
  return (FromParent || FromPart) &&
         !Image.hasBytePatchIn(Entry, Part.ParentSize) &&
         !Image.hasBytePatchIn(Target, Part.Size);
}

inline llvm::ArrayRef<X86LinuxJumpLabel>
x86LinuxJumpLabelsFrom(const BinaryImage &Image, va_t Start) {
  if (!Image.X86LinuxSites)
    return {};
  const auto Labels = llvm::ArrayRef(Image.X86LinuxSites->Jumps);
  const auto It =
      std::lower_bound(Labels.begin(), Labels.end(), Start,
                       [](const auto &L, va_t VA) { return L.Site < VA; });
  return llvm::ArrayRef(It, Labels.end());
}

// The installed JMP and NOP are two states of the same branch. Keep the
// selector observable even when both successors are the very same address.
inline void liftX86LinuxJumpLabel(const BinaryImage &Image,
                                  llvm::ArrayRef<X86LinuxJumpLabel> &Labels,
                                  va_t Site, unsigned Size,
                                  std::vector<LowOp> &Ops) {
  while (!Labels.empty() && Labels.front().Site < Site)
    Labels = Labels.drop_front();
  if (Labels.empty() || Labels.front().Site != Site)
    return;
  const auto &L = Labels.front();
  const auto Width = Image.getPointerSize();
  if (Size != L.Size || Image.hasBytePatchIn(Site, Size) ||
      Image.hasBytePatchIn(L.Record, 8 + Width))
    return;
  Ops.clear();
  LiftStateBase Lift(Site, Size, Ops);
  const auto Value = Lift.makeTemp(4);
  Lift.emitIntrinsic(Intrinsic::X86LinuxJumpLabel, Value,
                     {NdVar::dataAddress(L.KeyAndFlags, Width),
                      NdVar::scalar(Size, 1), NdVar::scalar(L.Taken, 1)});
  if (L.Target == Site + Size) {
    // A linked JMP +0 is still a decoder terminator. Spell the common
    // successor explicitly rather than losing it (or adding two PHI edges).
    Lift.emit(NdOp::BRANCH, {}, {NdVar::cst(L.Target, Width)});
    return;
  }
  const auto Take = Lift.makeTemp(1);
  Lift.emit(NdOp::INT_NOTEQUAL, Take, {Value, NdVar::scalar(0, 4)});
  Lift.emit(NdOp::COND_BR, {}, {NdVar::cst(L.Target, Width), Take});
}

inline const X86LinuxRegisterFixup *
x86LinuxRegisterFixupAt(const BinaryImage &Image, va_t Site, unsigned Size) {
  const auto &Fixups = Image.X86LinuxSites->RegisterFixups;
  const auto It =
      std::lower_bound(Fixups.begin(), Fixups.end(), Site,
                       [](const auto &F, va_t VA) { return F.Site < VA; });
  if (It == Fixups.end() || It->Site != Site ||
      Image.hasBytePatchIn(Site, Size) || Image.hasBytePatchIn(It->Record, 12))
    return nullptr;
  return &*It;
}

// XSTATE and some ENCLS wrappers clear the status on success. A fault
// skips exactly this XOR and supplies an error or trap number. Do
// not turn unrelated exception handlers or arbitrary register writes into
// a branch. Keep the XOR in its own execution unit, including its EFLAGS.
inline bool x86LinuxClearsStatus(const BinaryImage &Image, va_t Begin,
                                 const X86LinuxRegisterFixup &F) {
  const unsigned Size = F.Register < 8 ? 2 : 3;
  if (F.Fixup != Begin + Size ||
      (F.Handler == X86LinuxRegisterFixup::Kind::Immediate && !F.Value) ||
      Image.hasBytePatchIn(Begin, Size))
    return false;
  const auto *P = Image.readVA(Begin, Size);
  if (!P || (Size == 3 && *P++ != 0x45))
    return false;
  return (P[0] == 0x31 || P[0] == 0x33) && P[1] == 0xc0 + (F.Register & 7) * 9;
}

inline void liftX86LinuxEnclsFixup(const BinaryImage &Image, va_t Site,
                                   unsigned Size, std::vector<LowOp> &Ops) {
  const auto *F = x86LinuxRegisterFixupAt(Image, Site, Size);
  const auto Next = Site + Size;
  if (!F || F->Handler != X86LinuxRegisterFixup::Kind::Sgx ||
      (F->Fixup != Next && !x86LinuxClearsStatus(Image, Next, *F)))
    return;
  // Never turn a rejected encoding or an overlapping patch into ENCLS.
  if (!llvm::any_of(Ops, [](const LowOp &Op) {
        return Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
               Op.Inputs[0].isConst() &&
               Op.Inputs[0].Offset == unsigned(Intrinsic::X86Encls);
      }))
    return;
  Ops.clear();
  LiftStateBase Lift(Site, Size, Ops);
  liftX86LinuxEncls(Lift, Image.getPointerSize(),
                    F->Fixup == Next ? InvalidVA : F->Fixup);
}

inline void liftX86LinuxXstateFixup(const BinaryImage &Image, va_t Site,
                                    unsigned Size, std::vector<LowOp> &Ops) {
  if (Ops.empty() || Ops.back().Opcode != NdOp::INTRINSIC ||
      !Ops.back().NumInputs || !Ops.back().Inputs[0].isConst() ||
      Ops.back().MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return;
  auto &Op = Ops.back();
  const auto Id = static_cast<Intrinsic>(Op.Inputs[0].Offset);
  if (Id == Intrinsic::None)
    return;
  const auto *Contract = llvm::find_if(x86_linux::StateOps, [&](const auto &S) {
    return S.base(Image.Arch) == Id;
  });
  if (Contract == std::end(x86_linux::StateOps))
    return;
  const auto *It = x86LinuxRegisterFixupAt(Image, Site, Size);
  if (!It || It->Handler == X86LinuxRegisterFixup::Kind::Sgx)
    return;
  const bool Trap = It->Handler == X86LinuxRegisterFixup::Kind::TrapNumber;
  const auto *End = std::end(x86_linux::StateOps);
  Contract = std::find_if(Contract, End, [&](const auto &S) {
    return S.base(Image.Arch) == Id && S.Trap == Trap;
  });
  if (Contract == End)
    return;
  const va_t Next = Site + Size;
  // user_insn(fnsave; fwait) skips FWAIT on a fault. The status read
  // before FNSAVE need not have been zero: use a separate predicate.
  const bool Wait = Id == Intrinsic::X87Fnsave && It->Fixup == Next + 1;
  if (Wait) {
    const auto *P = Image.readVA(Next, 1);
    if (!P || *P != 0x9b || !Image.isCodeAddress(Next) ||
        Image.hasBytePatchIn(Next, 1))
      return;
  } else if (Contract->Mask ? !x86LinuxClearsStatus(Image, Next, *It)
                            : It->Fixup != Next)
    return;
  const unsigned Width = Image.getPointerSize();
  const NdVar Status = NdVar::reg(x86reg::generalReg(It->Register), Width);
  LiftStateBase Lift(Site, Size, Ops);
  Lift.Seq = Ops.size();
  Lift.TmpId = Ops.size();
  const auto Result = Wait ? Lift.makeTemp(Width) : Status;
  Op.Output = Result;
  Op.Inputs[0].Offset = unsigned(Contract->Id);
  // Legacy forms retain the incoming status on success, unless a
  // separate result is needed to decide whether to skip FWAIT.
  if (!Contract->Mask)
    Op.addInput(Wait ? NdVar::scalar(0, Width) : Status);
  if (!Contract->Trap)
    Op.addInput(NdVar::scalar(static_cast<uint16_t>(It->Value), 2));
  if (!Contract->Mask && !Wait)
    return;
  const auto Fault = Lift.makeTemp(1);
  Lift.emit(NdOp::INT_NOTEQUAL, Fault, {Result, NdVar::scalar(0, Width)});
  if (Wait)
    Lift.emit(NdOp::SELECT, Status, {Fault, Result, Status});
  Lift.emit(NdOp::COND_BR, {}, {NdVar::cst(It->Fixup, Width), Fault});
}

inline bool liftX86LinuxWarning(const BinaryImage &Image, va_t Site,
                                unsigned Size, std::vector<LowOp> &Ops) {
  if (!isX86Ud2(Ops, Size))
    return false;
  const auto *It = x86LinuxBugAt(Image, Site, Image.X86LinuxSites->Warnings);
  if (!It)
    return false;
  Ops.clear();
  LiftStateBase Lift(Site, Size, Ops);
  const auto Flags = NdVar::scalar(It->Flags, 2);
  if (It->File == InvalidVA)
    Lift.emitIntrinsic(Intrinsic::X86LinuxWarn, {}, {Flags});
  else
    Lift.emitIntrinsic(Intrinsic::X86LinuxWarn, {},
                       {NdVar::dataAddress(It->File, Image.getPointerSize()),
                        NdVar::scalar(It->Line, 2), Flags});
  return true;
}

} // namespace neverd

#endif // NEVERD_LIB_IR_LOW_X86_LINUXPATCHSITES_H

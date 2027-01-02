//===- HighCIntrinsicRender.cpp - High IR intrinsic rendering -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Arch-dispatching entry points for HighIR intrinsic rendering.
/// Architecture-specific implementations live in
/// HighCIntrinsicRenderX86.cpp and HighCIntrinsicRenderARM.cpp.
///
//===----------------------------------------------------------------------===//

#include "neverd/backend/c/render/HighC/HighCIntrinsicRender.h"

#include "../MIPS/MIPSScalar.h"

#include "neverd/backend/GoRegisterRead.h"
#include "neverd/backend/c/render/CTypeFormat.h"
#include "neverd/ir/high/M68K/FieldByte.h"
#include "neverd/ir/intrinsics/AArch64/AArch64AddressMemory.h"
#include "neverd/ir/intrinsics/AArch64/AArch64ExceptionReturn.h"
#include "neverd/ir/intrinsics/AArch64/AArch64PAuthLoad.h"
#include "neverd/ir/intrinsics/AArch64/AArch64SVEVector.h"
#include "neverd/ir/intrinsics/AArch64/AArch64WritebackMemory.h"
#include "neverd/ir/intrinsics/M68K/IntegerTrap.h"
#include "neverd/ir/intrinsics/X86/X86Unsupported.h"

#include "llvm/Support/ErrorHandling.h"

#include <stdexcept>
#include <string>

namespace neverd {

namespace {
/// An alignment precondition (RequireAligned): the access faults, here a
/// trap, when its address is not a multiple of the alignment and, given a
/// third operand, that predicate holds.  An address relative to FS or GS
/// needs the segment's base, which C does not have.
std::string renderAlignmentPrecondition(
    const HighExpr &Call, std::function<std::string(const HighExpr &)> ExprFn) {
  const size_t Count = Call.Operands.size();
  const HighExpr *Address = Count > 0 ? Call.Operands[0].get() : nullptr;
  const HighExpr *Alignment = Count > 1 ? Call.Operands[1].get() : nullptr;
  const HighExpr *Active = Count > 2 ? Call.Operands[2].get() : nullptr;
  if ((Count != 2 && Count != 3) || !Address || !Alignment ||
      Alignment->Kind != ExprKind::Const || (Count == 3 && !Active))
    llvm::report_fatal_error("invalid alignment precondition intrinsic");
  if (Call.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    llvm::report_fatal_error("segmented alignment precondition requires an "
                             "architectural FS/GS base");
  const uint64_t Bytes = Alignment->ConstVal;
  if (Bytes == 0 || (Bytes & (Bytes - 1)) != 0)
    llvm::report_fatal_error("alignment precondition is not a power of two");
  // An 8-byte integer masks alike signed or not; a pointer, or anything
  // narrower, converts first.  An operator binding looser than `&` keeps its
  // parentheses.
  std::string Value = ExprFn(*Address);
  // So does an address the text spells as a pointer: a string literal, or
  // an object's `&`.
  if (!Address->Type || Address->Type->Kind != NdTypeKind::Int ||
      Address->Type->Size != 8 || isStringLiteralText(Value) ||
      llvm::StringRef(Value).starts_with("&"))
    Value = "(uint64_t)(" + Value + ")";
  else if (Address->Kind != ExprKind::Var && Address->Kind != ExprKind::Const &&
           Address->Kind != ExprKind::Cast)
    Value = "(" + Value + ")";
  std::string Condition =
      "(" + Value + " & " + std::to_string(Bytes - 1) + ") != 0";
  if (Active)
    Condition = "(" + ExprFn(*Active) + ") && " + Condition;
  return "if (" + Condition + ")\n    __builtin_trap();\n";
}

} // namespace

std::string renderMemoryIntrinsicStatement(
    Arch TheArch, const HighExpr &Call, const HighExpr *PrimaryDst,
    std::function<std::string(const HighExpr &)> ExprFn,
    std::function<std::string(const MedVar &)> VarFn, IsAliveFn IsAlive,
    SameWidthUnsignedFn SameWidthUnsigned, bool MsvcIntrinsics,
    DisjointMemoryFn Disjoint, llvm::StringRef DivideError,
    const std::map<unsigned, std::string> *SignedChecks) {
  if (Call.IntrinsicId == Intrinsic::M68KStoreFieldByte) {
    if (PrimaryDst || !m68k::validFieldByte(Call, TheArch))
      throw std::invalid_argument(m68k::MalformedFieldByte);
    return "if ((uint8_t)(" + ExprFn(*Call.Operands[1]) +
           "))\n    *(uint8_t *)(uintptr_t)(" + ExprFn(*Call.Operands[0]) +
           ") = (uint8_t)(" + ExprFn(*Call.Operands[2]) + ");\n";
  }
  if (Call.Kind == ExprKind::Call && m68k::isIntegerTrap(Call.IntrinsicId)) {
    const HighExpr *P =
        Call.Operands.size() == 1 ? Call.Operands.front().get() : nullptr;
    if (!P || !P->Type || P->Type->Kind != NdTypeKind::Int || PrimaryDst ||
        !Call.IntrinsicOutputs.empty() ||
        !m68k::validTrap(
            TheArch, Call.IntrinsicId, Call.Type ? Call.Type->Size : 0,
            P->Type->Size,
            Call.MemoryOrdering == NdMemoryOrdering::None &&
                Call.MemoryAddressSpace == NdMemoryAddressSpace::Default,
            P->Kind == ExprKind::Const ? std::optional<uint64_t>(P->ConstVal)
                                       : std::nullopt))
      throw std::invalid_argument(m68k::MalformedTrap);
    if (P->Kind == ExprKind::Const && P->ConstVal)
      return "__builtin_trap();\n";
    return "if ((uint8_t)(" + ExprFn(*P) + "))\n    __builtin_trap();\n";
  }
  if (Call.Kind == ExprKind::Call &&
      Call.IntrinsicId == Intrinsic::RequireAligned)
    return renderAlignmentPrecondition(Call, std::move(ExprFn));
  if (Call.Kind == ExprKind::Call &&
      Call.IntrinsicId == Intrinsic::MIPSTrapIf) {
    if (PrimaryDst || !Call.IntrinsicOutputs.empty() ||
        !mipsScalarHighShapeIsValid(Call, TheArch))
      throw std::invalid_argument(mips::kMalformedScalar);
    const auto &Predicate = *Call.Operands.front();
    if (Predicate.Kind == ExprKind::Const &&
        isUnconditionalTrapIntrinsic(Call.IntrinsicId, Predicate.ConstVal))
      return "__builtin_trap();\n";
    std::string Condition = ExprFn(Predicate);
    if (!yieldsTruthValue(Predicate.Op))
      Condition = "(uint8_t)(" + Condition + ")";
    return "if (" + Condition + ")\n    __builtin_trap();\n";
  }
  return renderX86SegmentedIntrinsicStatement(
      TheArch, Call, PrimaryDst, std::move(ExprFn), std::move(VarFn),
      std::move(IsAlive), std::move(SameWidthUnsigned), MsvcIntrinsics,
      std::move(Disjoint), DivideError, SignedChecks);
}

std::string MultiOutputRender::operator()(
    Arch TheArch, Intrinsic IID, const std::vector<MedVar> &Outputs,
    const std::vector<ExprPtr> &Operands,
    std::function<std::string(const HighExpr &)> ExprFn,
    std::function<std::string(const MedVar &)> VarFn, IsAliveFn IsAlive) const {
  if (IID == Intrinsic::Eret)
    throw std::invalid_argument(kAArch64ExceptionReturnMalformed);
  if (isAArch64WritebackMemoryIntrinsic(IID) && TheArch != Arch::AArch64)
    throw std::invalid_argument(kWritebackMalformed);
  if (const char *Reason = x86NonlocalControlTransferReason(IID))
    throw std::invalid_argument(Reason);
  if (isRawAnalysisIntrinsicId(static_cast<uint64_t>(IID)) ||
      IID == Intrinsic::ArchitecturalValueV1)
    throw std::invalid_argument(
        "raw environment requirement has no C runtime contract");
  if (TheArch == Arch::ARM || TheArch == Arch::AArch64)
    return renderARMMultiOutput(IID, Outputs, Operands, ExprFn, VarFn, IsAlive);
  return renderX86MultiOutput(IID, Outputs, Operands, ExprFn, VarFn, IsAlive,
                              GnuToolchain);
}

std::string renderIntrinsicCall(Intrinsic Id, Arch TheArch,
                                const std::vector<std::string> &Ops,
                                uint16_t ResultBytes, bool &HasCIntrinsics,
                                bool GnuToolchain,
                                llvm::ArrayRef<uint16_t> OperandBytes) {
  if ((Id == Intrinsic::A64_Wfet || Id == Intrinsic::A64_Wfit) &&
      TheArch != Arch::AArch64)
    throw std::invalid_argument("timed wait requires AArch64");
  if (((Id == Intrinsic::Brk && !Ops.empty()) ||
       Id == Intrinsic::A64_LinuxCFIBreak) &&
      TheArch != Arch::AArch64)
    throw std::invalid_argument("BRK requires AArch64");
  if (Id == Intrinsic::Eret &&
      (TheArch != Arch::AArch64 ||
       !aarch64ExceptionReturnShapeIsValid(Id, Ops.size() + 1, ResultBytes)))
    throw std::invalid_argument(kAArch64ExceptionReturnMalformed);
  if ((Id == Intrinsic::A64_Wrffr || Id == Intrinsic::A64_Rdffr ||
       Id == Intrinsic::A64_Setffr) &&
      TheArch != Arch::AArch64)
    throw std::invalid_argument("FFR transfers require AArch64");
  if (const char *Reason = x86NonlocalControlTransferReason(Id))
    throw std::invalid_argument(Reason);
  if (isRawAnalysisIntrinsicId(static_cast<uint64_t>(Id)) ||
      Id == Intrinsic::ArchitecturalValueV1)
    throw std::invalid_argument(
        "raw environment requirement has no C runtime contract");
  if ((Id == Intrinsic::A64_SveScalarCount ||
       Id == Intrinsic::A64_SveVectorCount) &&
      TheArch != Arch::AArch64)
    throw std::invalid_argument("SVE count instructions require AArch64");
  if (aarch64_sve::vectorOperation(Id) && TheArch != Arch::AArch64)
    throw std::invalid_argument(aarch64_sve::kMalformedVector);
  if (isAArch64AddressMemoryIntrinsic(Id) && TheArch != Arch::AArch64)
    throw std::invalid_argument(kAddressMemoryMalformed);
  if (isAArch64WritebackMemoryIntrinsic(Id) && TheArch != Arch::AArch64)
    throw std::invalid_argument(kWritebackMalformed);
  if (isAArch64PAuthLoadIntrinsic(Id) && TheArch != Arch::AArch64)
    throw std::invalid_argument(kPAuthLoadMalformed);
  // The goroutine Go's internal ABI keeps in a register of its own, which C
  // reads from that register, as the runtime's getg() does.
  if (Id == Intrinsic::GoCurrentGoroutine) {
    const auto Read = goRegisterRead(Id, TheArch);
    if (!Ops.empty() || !Read)
      throw std::invalid_argument("Go goroutine read of a malformed shape");
    return goRegisterReadC(*Read);
  }
  // The closure context Go's internal ABI passes a func value in a register
  // of its own, which translated C keeps in the support library's goroutine
  // state: a closure reads it at its entry, and a caller hands it over just
  // before the call (resources/c-support/neverd_go.h).
  if (Id == Intrinsic::GoClosureContext) {
    if (!Ops.empty() || ResultBytes != 8)
      throw std::invalid_argument("Go closure context of a malformed shape");
    return std::string("(uint64_t)(uintptr_t)") + intrinsicCName(Id) + "()";
  }
  if (Id == Intrinsic::GoSetClosureContext) {
    if (Ops.size() != 1)
      throw std::invalid_argument(
          "Go closure context handed over in a malformed shape");
    return std::string(intrinsicCName(Id)) + "((void *)(uintptr_t)(" + Ops[0] +
           "))";
  }
  // A Darwin thread-local variable's address, which the thunk of the
  // descriptor the operand addresses returns; the unit defines the helper
  // that calls it (DarwinThreadLocalCalls.h).
  if (Id == Intrinsic::DarwinThreadLocalAddress) {
    if (Ops.size() != 1 || ResultBytes != 8 ||
        (TheArch != Arch::X64 && TheArch != Arch::AArch64))
      throw std::invalid_argument(
          "Darwin thread-local address of a malformed shape");
    return std::string(intrinsicCName(Id)) + "(" + Ops[0] + ")";
  }
  std::string Result;
  if (TheArch == Arch::ARM || TheArch == Arch::AArch64) {
    if (TheArch == Arch::AArch64 && GnuToolchain)
      if (std::string Half = renderA64FixedHalfConversion(Id, Ops);
          !Half.empty()) {
        HasCIntrinsics = true;
        return Half;
      }
    Result = renderARMIntrinsicCall(Id, Ops, ResultBytes, HasCIntrinsics,
                                    OperandBytes);
    if (Result.empty() && aarch64_sve::vectorOperation(Id))
      throw std::invalid_argument(aarch64_sve::kMalformedVector);
    if (Result.empty())
      Result = renderNeonVectorIntrinsic(Id, Ops, OperandBytes, ResultBytes,
                                         HasCIntrinsics);
    if (!Result.empty())
      return Result;
  } else {
    Result = renderX86IntrinsicCall(Id, Ops, HasCIntrinsics, GnuToolchain);
    if (!Result.empty())
      return Result;
  }

  const char *CName = intrinsicCName(Id);
  if (TheArch == Arch::X86 || TheArch == Arch::X64)
    if (const char *Sized = x86SizedIntrinsicCName(Id, ResultBytes))
      CName = Sized;
  if (CName) {
    std::string CallStr = std::string(CName) + "(";
    for (size_t I = 0; I < Ops.size(); ++I) {
      if (I > 0)
        CallStr += ", ";
      CallStr += Ops[I];
    }
    CallStr += ")";
    return CallStr;
  }

  const char *AsmMn = intrinsicAsmMnemonic(Id);
  if (AsmMn) {
    if (TheArch == Arch::X64 || TheArch == Arch::X86) {
      if (GnuToolchain)
        if (std::string Operand =
                renderX86SystemRegisterOperand(Id, Ops, ResultBytes);
            !Operand.empty())
          return Operand;
      return renderX86AsmStatement(AsmMn, Ops);
    }
    return renderARMAsmStatement(AsmMn, Ops);
  }

  return {};
}

} // namespace neverd

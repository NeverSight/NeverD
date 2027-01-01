//===- MedOpToExpr.cpp - MedOp to HighExpr expression tree mapping --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Maps each MedOp (NdOp opcode) to a HighExpr expression tree node.
/// This is the core of the MedIR → HighIR expression lowering.
///
//===----------------------------------------------------------------------===//

#include "HighEntryStackOffsets.h"

#include "neverd/ir/FloatConversion.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/ir/high/X86/X86RegistrationFrame.h"
#include "neverd/ir/intrinsics/AArch64/AArch64WritebackMemory.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/SEHLocalUnwindProtocol.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/ir/med/X86/X64GuestEntry.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/MathExtras.h"

namespace neverd {

ExprPtr MedToHighConverter::sourcePointerOperand(const MedOp &Op,
                                                 ExprPtr Value) const {
  if (!SourcePointerResolver || !Value || Value->Kind != ExprKind::Var)
    return Value;
  TypeRef Pointer = SourcePointerResolver(Op, Value->Var);
  if (!Pointer || !Value->Type || Value->Type->Size != Pointer->Size ||
      (Value->Type->Kind != NdTypeKind::Int &&
       Value->Type->Kind != NdTypeKind::Ptr))
    return Value;
  auto Typed = std::make_shared<HighExpr>(*Value);
  Typed->SourcePointerType = std::move(Pointer);
  return Typed;
}

ExprPtr MedToHighConverter::medOpToExpr(const MedOp &Op) {
  ExprPtr Result = medOpToExprImpl(Op);
  if (SourcePointerResolver && Result) {
    if (Result->Kind == ExprKind::Var)
      Result = sourcePointerOperand(Op, std::move(Result));
    else if ((Result->Kind == ExprKind::BinOp && Result->Op == Op.Opcode &&
              (Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB)) ||
             (Result->Kind == ExprKind::Load && Op.Opcode == NdOp::LOAD)) {
      // Definitions may be shared with earlier/later uses of a register.
      // Clone the root as well as each annotated leaf before changing it.
      ExprPtr Typed;
      for (size_t I = 0; I < Result->Operands.size(); ++I) {
        auto Operand = sourcePointerOperand(Op, Result->Operands[I]);
        if (Operand == Result->Operands[I])
          continue;
        if (!Typed)
          Typed = std::make_shared<HighExpr>(*Result);
        Typed->Operands[I] = std::move(Operand);
      }
      if (Typed)
        Result = std::move(Typed);
    }
  }
  if (ExpressionObserver && Result && Op.Addr != InvalidVA && Op.OriginSeq >= 0)
    ExpressionObserver(Op, Result);
  return Result;
}

ExprPtr MedToHighConverter::medOpToExprImpl(const MedOp &Op) {
  if (TargetArch == Arch::AArch64 && Image && CurMed)
    if (auto Address = darwinVariadicStackAddress(darwinVariadicStackDefinition(
            Op, getTargetRegInfo(TargetArch), Image->abiFormat(),
            CurMed->EntryKind)))
      return Address;
  if (ExprPtr Dynamic = dynamicStackExpr(Op))
    return Dynamic;
  if (const auto Displacement = i386GotDisplacement(Op))
    return i386GotRelativeAddress(Op, *Displacement);
  if (ExprPtr Rooted = i386PcRootedValue(Op))
    return Rooted;
  if (ExprPtr Member = packedRecordMember(Op))
    return Member;
  const auto NumericInput = [&](const MedVar &V) -> ExprPtr {
    if (Image && CurMed && x86StackFlagCandidate(Op, V) &&
        x86LinuxStackAdjustmentFlags(*Image, *CurMed, Op, V.Size)) {
      indexMedDefinitions();
      if (auto Offset = EntryStackOffsets->offset(V)) {
        auto SP = std::make_shared<HighExpr>();
        SP->Kind = ExprKind::IncomingStack;
        SP->Type = NdType::makeInt(V.Size, false);
        if (!*Offset)
          return SP;
        auto Value = HighExpr::makeBinop(
            NdOp::INT_ADD, SP,
            HighExpr::makeConst(*Offset, V.Size,
                                ConstantAddressProvenance::Scalar));
        Value->Type = SP->Type;
        return Value;
      }
    }
    return medvarToExpr(V);
  };
  if (Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
      Op.Inputs[1].isConst() &&
      (SourceRecordValues.count(varKey(Op.Inputs[0])) ||
       SourcePhiSlices.count(varKey(Op.Inputs[0]))))
    return sourceBitSlice(NumericInput(Op.Inputs[0]), Op.Inputs[1].ConstVal,
                          Op.Output.Size);
  if (Op.Opcode == NdOp::FLOAT_FMA) {
    if (Op.NumInputs != 3 ||
        (Op.Output.Size != 2 && Op.Output.Size != 4 && Op.Output.Size != 8))
      return HighExpr::makeUndef(Op.Output.Size);
    auto Value = std::make_shared<HighExpr>();
    Value->Kind = ExprKind::BinOp;
    Value->Op = Op.Opcode;
    Value->Type = NdType::makeFloat(Op.Output.Size);
    for (unsigned I = 0; I < 3; ++I) {
      if (Op.Inputs[I].Size != Op.Output.Size)
        return HighExpr::makeUndef(Op.Output.Size);
      Value->Operands.push_back(sourceFloatValue(Op.Inputs[I], Op.Output.Size));
    }
    // Keep the single-rounding operation intact; its machine result is a
    // scalar bit pattern just like the other explicit floating operations.
    return HighExpr::makeBitCast(Value, NdType::makeInt(Op.Output.Size, false));
  }
  // HighC carries machine register values as integer bit patterns, so a
  // floating-point operation reinterprets its operands as float and its result
  // back as bits.  A numeric C conversion here would change the value.
  {
    auto FloatBits = [&](ExprPtr Value) {
      Value->Type = NdType::makeFloat(Op.Output.Size);
      return HighExpr::makeBitCast(Value,
                                   NdType::makeInt(Op.Output.Size, false));
    };
    // C computes in _Float16 (C23, on Arm and x86), float, double, and the
    // x87 80-bit extended format its `long double` names on x86; a value of
    // another width has no C float.
    auto CFloatBytes = [](uint16_t Bytes) {
      return Bytes == 2 || Bytes == 4 || Bytes == 8 || Bytes == 10;
    };
    switch (Op.Opcode) {
    case NdOp::FLOAT_ADD:
    case NdOp::FLOAT_SUB:
    case NdOp::FLOAT_MULT:
    case NdOp::FLOAT_DIV:
    case NdOp::FLOAT_MIN:
    case NdOp::FLOAT_MAX:
    case NdOp::FLOAT_MINNUM:
    case NdOp::FLOAT_MAXNUM:
    case NdOp::FLOAT_EQUAL:
    case NdOp::FLOAT_NOTEQUAL:
    case NdOp::FLOAT_LESS:
    case NdOp::FLOAT_LESSEQUAL: {
      if (Op.NumInputs != 2 || !CFloatBytes(Op.Inputs[0].Size) ||
          Op.Inputs[0].Size != Op.Inputs[1].Size)
        return HighExpr::makeUndef(Op.Output.Size);
      auto Value = HighExpr::makeBinop(
          Op.Opcode, sourceFloatValue(Op.Inputs[0], Op.Inputs[0].Size),
          sourceFloatValue(Op.Inputs[1], Op.Inputs[1].Size));
      const bool Comparison =
          Op.Opcode == NdOp::FLOAT_EQUAL || Op.Opcode == NdOp::FLOAT_NOTEQUAL ||
          Op.Opcode == NdOp::FLOAT_LESS || Op.Opcode == NdOp::FLOAT_LESSEQUAL;
      if (Comparison) {
        Value->Type = NdType::makeInt(Op.Output.Size, false);
        return Value;
      }
      return FloatBits(Value);
    }
    case NdOp::FLOAT_INT2FLOAT:
    case NdOp::FLOAT_UINT2FLOAT: {
      if (Op.NumInputs != 1 || !CFloatBytes(Op.Output.Size))
        return HighExpr::makeUndef(Op.Output.Size);
      auto Integer = std::make_shared<HighExpr>();
      Integer->Kind = ExprKind::Cast;
      Integer->Type = Integer->CastTo = NdType::makeInt(
          Op.Inputs[0].Size, Op.Opcode == NdOp::FLOAT_INT2FLOAT);
      Integer->Operands.push_back(medvarToExpr(Op.Inputs[0]));
      return FloatBits(HighExpr::makeUnary(Op.Opcode, Integer));
    }
    case NdOp::FLOAT_NEG:
    case NdOp::FLOAT_ABS:
    case NdOp::FLOAT_SQRT:
    case NdOp::FLOAT_CEIL:
    case NdOp::FLOAT_FLOOR:
    case NdOp::FLOAT_ROUND:
    case NdOp::FLOAT_ROUNDEVEN:
    case NdOp::FLOAT_ISNAN:
    case NdOp::FLOAT_FLOAT2INT:
    case NdOp::FLOAT_FLOAT2UINT:
    case NdOp::FLOAT_TRUNC:
    case NdOp::FLOAT_FLOAT2FLOAT: {
      const bool IntegerResult = Op.Opcode == NdOp::FLOAT_ISNAN ||
                                 Op.Opcode == NdOp::FLOAT_FLOAT2INT ||
                                 Op.Opcode == NdOp::FLOAT_FLOAT2UINT ||
                                 Op.Opcode == NdOp::FLOAT_TRUNC;
      if (Op.NumInputs != 1 || !CFloatBytes(Op.Inputs[0].Size) ||
          (!IntegerResult && !CFloatBytes(Op.Output.Size)))
        return HighExpr::makeUndef(Op.Output.Size);
      auto Input = sourceFloatValue(Op.Inputs[0], Op.Inputs[0].Size);
      if (Op.Opcode == NdOp::FLOAT_FLOAT2FLOAT &&
          Op.Inputs[0].Size > Op.Output.Size &&
          !isX87PrecisionConversion(TargetArch, Op.Inputs[0].Size,
                                    Op.Output.Size) &&
          Input->Kind == ExprKind::UnaryOp &&
          Input->Op == NdOp::FLOAT_FLOAT2FLOAT && Input->Operands.size() == 1 &&
          Input->Operands[0]->Type &&
          Input->Operands[0]->Type->Kind == NdTypeKind::Float &&
          Input->Operands[0]->Type->Size == Op.Output.Size)
        return HighExpr::makeBitCast(Input->Operands[0],
                                     NdType::makeInt(Op.Output.Size, false));
      auto Value = HighExpr::makeUnary(Op.Opcode, Input);
      if (IntegerResult) {
        Value->Type = NdType::makeInt(Op.Output.Size,
                                      Op.Opcode != NdOp::FLOAT_FLOAT2UINT &&
                                          Op.Opcode != NdOp::FLOAT_ISNAN);
        return Value;
      }
      return FloatBits(Value);
    }
    case NdOp::SUBBYTES:
      if (CurMed && CurMed->SourceTypeHint &&
          CurMed->SourceTypeHint->HasExplicitABI && Op.NumInputs == 2 &&
          Op.Inputs[1].isConst())
        return sourceBitSlice(NumericInput(Op.Inputs[0]), Op.Inputs[1].ConstVal,
                              Op.Output.Size);
      break;
    default:
      break;
    }
  }
  switch (Op.Opcode) {
  case NdOp::COPY:
    if (Op.RegistrationRoot != MedOp::RegistrationRootKind::None)
      return CurMed ? lowerX86RegistrationRoot(*CurMed, Op)
                    : HighExpr::makeUndef(Op.Output.Size);
    if (Op.NumInputs >= 1) {
      // A compact immediate can define a wider register (e.g. ORR Xd,
      // XZR, #imm). Once the COPY is inlined, the literal supplies the
      // width of subsequent bit operations and stores. Zero-extend its
      // input bits here, just as setVar does for the LLVM destination.
      const auto &Input = Op.Inputs[0];
      if (Input.isConst() && Input.Size && Input.Size < Op.Output.Size &&
          Op.Output.Size <= sizeof(Input.ConstVal))
        return HighExpr::makeConst(
            Input.ConstVal & llvm::maskTrailingOnes<uint64_t>(Input.Size * 8u),
            Op.Output.Size, Input.Provenance, Input.AddressOwnerVA);
      auto Value = medvarToExpr(Op.Inputs[0]);
      // COPY writes only the destination's bytes. Keep its truncation in
      // the expression before inlining or copy propagation removes the
      // assignment (for example, KMOVW from a 32-bit general register).
      if (Op.Output.Size && Op.Output.Size < Op.Inputs[0].Size)
        return sourceBitSlice(Value, 0, Op.Output.Size);
      return Value;
    }
    break;

  case NdOp::INT_ADD:
  case NdOp::INT_SUB:
  case NdOp::INT_MULT:
  case NdOp::INT_DIV:
  case NdOp::INT_SDIV:
  case NdOp::INT_REM:
  case NdOp::INT_SREM:
  case NdOp::INT_AND:
  case NdOp::INT_OR:
  case NdOp::INT_XOR:
  case NdOp::INT_LEFT:
  case NdOp::INT_RIGHT:
  case NdOp::INT_ASHR:
  case NdOp::INT_EQUAL:
  case NdOp::INT_NOTEQUAL:
  case NdOp::INT_LESS:
  case NdOp::INT_SLESS:
  case NdOp::INT_LESSEQUAL:
  case NdOp::INT_SLESSEQUAL:
  case NdOp::BOOL_AND:
  case NdOp::BOOL_OR:
  case NdOp::BOOL_XOR:
  case NdOp::FLOAT_ADD:
  case NdOp::FLOAT_SUB:
  case NdOp::FLOAT_MULT:
  case NdOp::FLOAT_DIV:
  case NdOp::FLOAT_MIN:
  case NdOp::FLOAT_MAX:
  case NdOp::FLOAT_MINNUM:
  case NdOp::FLOAT_MAXNUM:
  case NdOp::FLOAT_EQUAL:
  case NdOp::FLOAT_NOTEQUAL:
  case NdOp::FLOAT_LESS:
  case NdOp::FLOAT_LESSEQUAL:
    if (Op.NumInputs >= 2) {
      if ((Op.Opcode == NdOp::INT_AND || Op.Opcode == NdOp::INT_OR) &&
          Op.Inputs[0] == Op.Inputs[1])
        return medvarToExpr(Op.Inputs[0]);
      if ((Op.Opcode == NdOp::INT_LESS || Op.Opcode == NdOp::INT_LESSEQUAL) &&
          Image && CurMed)
        if (auto Side = x86LinuxEntryStackBound(*Image, *CurMed, Op)) {
          auto SP = std::make_shared<HighExpr>();
          SP->Kind = ExprKind::IncomingStack;
          SP->Type = NdType::makeInt(Op.Inputs[*Side].Size, false);
          auto Arg = medvarToExpr(Op.Inputs[1 - *Side]);
          return *Side ? HighExpr::makeBinop(Op.Opcode, Arg, SP)
                       : HighExpr::makeBinop(Op.Opcode, SP, Arg);
        }
      ExprPtr Left = NumericInput(Op.Inputs[0]);
      ExprPtr Right = NumericInput(Op.Inputs[1]);
      // `setcc al` after `xor eax, eax` merges its byte into a register
      // proven zero. Like `x | x`, the merge is its other operand, which then
      // carries this occurrence: a later fold would discard it.
      if (Op.Opcode == NdOp::INT_OR || Op.Opcode == NdOp::INT_XOR) {
        auto Zero = [](const ExprPtr &E) {
          return E && E->Kind == ExprKind::Const && E->Operands.empty() &&
                 E->ConstVal == 0 &&
                 (E->ConstProvenance == ConstantAddressProvenance::Unknown ||
                  E->ConstProvenance == ConstantAddressProvenance::Scalar);
        };
        if (Zero(Left) && Right && Op.Inputs[1].Size == Op.Output.Size)
          return Right;
        if (Zero(Right) && Left && Op.Inputs[0].Size == Op.Output.Size)
          return Left;
      }
      return HighExpr::makeBinop(Op.Opcode, std::move(Left), std::move(Right));
    }
    break;

  case NdOp::INT_NOT:
  case NdOp::INT_NEGATE:
  case NdOp::INT_NEG2:
  case NdOp::BOOL_NOT:
  case NdOp::FLOAT_NEG:
  case NdOp::FLOAT_ABS:
  case NdOp::FLOAT_SQRT:
  case NdOp::FLOAT_CEIL:
  case NdOp::FLOAT_FLOOR:
  case NdOp::FLOAT_ROUND:
  case NdOp::FLOAT_ROUNDEVEN:
  case NdOp::FLOAT_ISNAN:
  case NdOp::FLOAT_INT2FLOAT:
  case NdOp::FLOAT_UINT2FLOAT:
  case NdOp::FLOAT_FLOAT2INT:
  case NdOp::FLOAT_FLOAT2UINT:
  case NdOp::FLOAT_TRUNC:
  case NdOp::FLOAT_FLOAT2FLOAT:
  case NdOp::LZCOUNT:
  case NdOp::POPCOUNT:
  case NdOp::CAST:
    if (Op.NumInputs >= 1)
      return HighExpr::makeUnary(Op.Opcode, medvarToExpr(Op.Inputs[0]));
    break;

  case NdOp::INT_ZEXT:
  case NdOp::INT_SEXT: {
    if (Op.NumInputs >= 1) {
      auto Expr = HighExpr::makeUnary(Op.Opcode, medvarToExpr(Op.Inputs[0]));
      Expr->Type = NdType::makeInt(Op.Output.Size);
      return Expr;
    }
    break;
  }

  case NdOp::LOAD: {
    if (TargetArch == Arch::X86 && Image && CurMed)
      if (auto Offset = i386LinuxEntryStackRead(*Image, *CurMed, Op)) {
        auto Base = std::make_shared<HighExpr>();
        Base->Kind = ExprKind::IncomingStack;
        Base->Type = NdType::makeInt(4, false);
        auto Address = HighExpr::makeBinop(
            NdOp::INT_ADD, std::move(Base),
            HighExpr::makeConst(*Offset, 4, ConstantAddressProvenance::Scalar));
        Address->Type = NdType::makeInt(4, false);
        return HighExpr::makeLoad(std::move(Address),
                                  NdType::makeInt(4, false));
      }
    // The return address the call pushed, which the function never
    // overwrites: C names it, where the frame has no slot for it.
    if (Op.ReturnAddressRead) {
      auto Call = HighExpr::makeCall(
          "__builtin_return_address", 0,
          {HighExpr::makeConst(0, 4, ConstantAddressProvenance::Scalar)});
      Call->Type = NdType::makePtr(NdType::makeVoid());
      auto Value = std::make_shared<HighExpr>();
      Value->Kind = ExprKind::Cast;
      Value->Type = Value->CastTo = NdType::makeInt(Op.Output.Size, false);
      Value->Operands.push_back(std::move(Call));
      return Value;
    }
    if (Op.NumInputs >= 1) {
      auto Address = memoryAddressExpr(Op.Inputs[0]);
      if (Image && Address && Address->Kind == ExprKind::Const &&
          Op.MemoryOrdering == NdMemoryOrdering::None &&
          Op.MemoryAddressSpace == NdMemoryAddressSpace::Default)
        if (auto Value = Image->readImmutableARMLiteral(Address->ConstVal,
                                                        Op.Output.Size)) {
          auto Constant = HighExpr::makeConst(
              *Value, Op.Output.Size, ConstantAddressProvenance::Scalar);
          Constant->Type = NdType::makeInt(Op.Output.Size);
          return Constant;
        }
      auto Load = HighExpr::makeLoad(std::move(Address),
                                     NdType::makeInt(Op.Output.Size),
                                     Op.MemoryOrdering, Op.MemoryAddressSpace);
      Load->SourceObservedLoad = Op.SourceObserved;
      return Load;
    }
    break;
  }

  case NdOp::ATOMIC_XCHG:
  case NdOp::ATOMIC_ADD:
    if (Op.NumInputs >= 2) {
      auto Expr =
          HighExpr::makeBinop(Op.Opcode, memoryAddressExpr(Op.Inputs[0], false),
                              medvarToExpr(Op.Inputs[1]));
      Expr->Type = NdType::makeInt(Op.Output.Size, false);
      Expr->MemoryOrdering = Op.MemoryOrdering;
      Expr->MemoryAddressSpace = Op.MemoryAddressSpace;
      Expr->SourceReturnSlotOffset = Op.SourceReturnSlotOffset;
      return Expr;
    }
    break;

  case NdOp::ATOMIC_CMPXCHG:
    if (Op.NumInputs >= 3) {
      auto Expr =
          HighExpr::makeBinop(Op.Opcode, memoryAddressExpr(Op.Inputs[0], false),
                              medvarToExpr(Op.Inputs[1]));
      Expr->Operands.push_back(medvarToExpr(Op.Inputs[2]));
      Expr->Type = NdType::makeInt(Op.Output.Size, false);
      Expr->MemoryOrdering = Op.MemoryOrdering;
      Expr->MemoryAddressSpace = Op.MemoryAddressSpace;
      return Expr;
    }
    break;

  case NdOp::SELECT:
    if (Op.NumInputs >= 3) {
      auto Expr = std::make_shared<HighExpr>();
      Expr->Kind = ExprKind::BinOp;
      Expr->Op = NdOp::SELECT;
      Expr->Operands.push_back(medvarToExpr(Op.Inputs[0]));
      // A choice between the two values its test compares as floats, as
      // x86's MINSD and MAXSD make it, is a float: it reads its arms as
      // floats, and carries its result as a floating operation's bits.
      if (const MedOp *Test = uniqueMedDefinition(Op.Inputs[0]);
          Test && Test->NumInputs == 2 &&
          (Test->Opcode == NdOp::FLOAT_LESS ||
           Test->Opcode == NdOp::FLOAT_LESSEQUAL ||
           Test->Opcode == NdOp::FLOAT_EQUAL ||
           Test->Opcode == NdOp::FLOAT_NOTEQUAL) &&
          ((Test->Inputs[0] == Op.Inputs[1] &&
            Test->Inputs[1] == Op.Inputs[2]) ||
           (Test->Inputs[0] == Op.Inputs[2] &&
            Test->Inputs[1] == Op.Inputs[1])) &&
          (Op.Output.Size == 4 || Op.Output.Size == 8) &&
          Op.Inputs[1].Size == Op.Output.Size &&
          Op.Inputs[2].Size == Op.Output.Size) {
        Expr->Operands.push_back(
            sourceFloatValue(Op.Inputs[1], Op.Inputs[1].Size));
        Expr->Operands.push_back(
            sourceFloatValue(Op.Inputs[2], Op.Inputs[2].Size));
        Expr->Type = NdType::makeFloat(Op.Output.Size);
        return HighExpr::makeBitCast(Expr,
                                     NdType::makeInt(Op.Output.Size, false));
      }
      Expr->Operands.push_back(medvarToExpr(Op.Inputs[1]));
      Expr->Operands.push_back(medvarToExpr(Op.Inputs[2]));
      Expr->Type = NdType::makeInt(Op.Output.Size);
      return Expr;
    }
    break;

  case NdOp::SUBBYTES:
    if (Op.NumInputs >= 2) {
      auto Expr = std::make_shared<HighExpr>();
      Expr->Kind = ExprKind::BinOp;
      Expr->Op = NdOp::SUBBYTES;
      Expr->Operands.push_back(NumericInput(Op.Inputs[0]));
      Expr->Operands.push_back(medvarToExpr(Op.Inputs[1]));
      Expr->Type = NdType::makeInt(Op.Output.Size);
      return Expr;
    }
    if (Op.NumInputs >= 1)
      return medvarToExpr(Op.Inputs[0]);
    break;

  case NdOp::CONCAT:
    if (Op.NumInputs >= 2) {
      auto Expr = std::make_shared<HighExpr>();
      Expr->Kind = ExprKind::BinOp;
      Expr->Op = NdOp::CONCAT;
      Expr->Operands.push_back(medvarToExpr(Op.Inputs[0]));
      Expr->Operands.push_back(medvarToExpr(Op.Inputs[1]));
      // CONCAT is a bit-pattern operation.  Keeping the widened temporary
      // unsigned avoids undefined signed left-shift in emitted High-C when
      // the high half has its sign bit set.
      Expr->Type = NdType::makeInt(Op.Output.Size, false);
      return Expr;
    }
    break;

  case NdOp::INT_CARRY:
  case NdOp::INT_SOVF:
  case NdOp::INT_SBOR:
    if (Op.NumInputs >= 2)
      return HighExpr::makeBinop(Op.Opcode, NumericInput(Op.Inputs[0]),
                                 NumericInput(Op.Inputs[1]));
    break;

  case NdOp::CALL:
  case NdOp::INDIR_CALL: {
    va_t CallTarget = 0;
    if (Op.NumInputs >= 1 && Op.Inputs[0].isConst())
      CallTarget = Op.Inputs[0].ConstVal;
    auto Call =
        HighExpr::makeCall(calleeDisplayName(CallTarget), CallTarget, {});
    Call->CallSiteAddr = Op.Addr;
    Call->IsTailCall = Op.IsTailCall;
    Call->IsLocalUnwind =
        Image && CallTarget && isLowSEHLocalUnwindCallee(*Image, CallTarget);
    if (Op.Output.Size)
      Call->Type = sourceCallResultType(Op);
    return Call;
  }

  case NdOp::INTRINSIC: {
    auto IID = intrinsicId(Op);
    std::vector<ExprPtr> Args;
    for (uint8_t I = 1; I < Op.NumInputs; ++I)
      Args.push_back(medvarToExpr(Op.Inputs[I]));
    auto Expr = HighExpr::makeCall(intrinsicName(IID), 0, std::move(Args));
    Expr->IntrinsicId = IID;
    Expr->MemoryOrdering = Op.MemoryOrdering;
    Expr->MemoryAddressSpace = Op.MemoryAddressSpace;
    if (Op.Output.Size > 0)
      Expr->Type = NdType::makeInt(Op.Output.Size, false);
    else if (isAArch64WritebackAuxiliaryLoad(IID))
      Expr->Type = NdType::makeVoid();
    return Expr;
  }

  default:
    break;
  }
  // An unimplemented or malformed operation has no known result. Propagate
  // that fact to source validation instead of manufacturing a numeric zero.
  return HighExpr::makeUndef(Op.Output.Size);
}

} // namespace neverd

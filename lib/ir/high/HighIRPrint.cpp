//===- HighIRPrint.cpp - HighIR expression and statement printing ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// String representation for HighExpr and HighStmt nodes.  Separated from
/// the conversion logic in MedToHigh.cpp to keep the display layer thin
/// and independent.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/high/HighIRPrint.h"

#include "HighKernelSite.h"

#include "neverd/Limits.h"
#include "neverd/ir/DeclaredType.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/high/HighIR.h"
#include "neverd/ir/med/X86/Win64CallStackInput.h"

#include "llvm/ADT/StringExtras.h"

namespace neverd {

namespace {
#define HIGH_STACK_TEXT(Name, Text) constexpr char Name[] = Text;
#include "neverd/ir/high/HighStack.def"
} // namespace

//===----------------------------------------------------------------------===//
// HighExpr::str
//===----------------------------------------------------------------------===//

static const char *binopSymbol(NdOp Op) {
  switch (Op) {
  case NdOp::INT_ADD:
    return "+";
  case NdOp::INT_SUB:
    return "-";
  case NdOp::INT_MULT:
    return "*";
  case NdOp::INT_DIV:
  case NdOp::INT_SDIV:
    return "/";
  case NdOp::INT_REM:
  case NdOp::INT_SREM:
    return "%";
  case NdOp::INT_AND:
    return "&";
  case NdOp::INT_OR:
    return "|";
  case NdOp::INT_XOR:
    return "^";
  case NdOp::INT_LEFT:
    return "<<";
  case NdOp::INT_RIGHT:
  case NdOp::INT_ASHR:
    return ">>";
  case NdOp::INT_EQUAL:
    return "==";
  case NdOp::INT_NOTEQUAL:
    return "!=";
  case NdOp::INT_LESS:
  case NdOp::INT_SLESS:
    return "<";
  case NdOp::INT_LESSEQUAL:
  case NdOp::INT_SLESSEQUAL:
    return "<=";
  case NdOp::BOOL_AND:
    return "&&";
  case NdOp::BOOL_OR:
    return "||";
  case NdOp::BOOL_XOR:
    return "^^";
  default:
    return "?Op?";
  }
}

const char *memoryAddressSpaceQualifier(NdMemoryAddressSpace AddressSpace) {
  switch (AddressSpace) {
  case NdMemoryAddressSpace::Default:
    return "";
  case NdMemoryAddressSpace::X86FS:
    return "fs:";
  case NdMemoryAddressSpace::X86GS:
    return "gs:";
  }
  return "unknown-as:";
}

std::string HighExpr::str() const {
  switch (Kind) {
  case ExprKind::Var:
    return Var.display();
  case ExprKind::Const: {
    if (ConstVal <= limits::kDecimalConstThreshold)
      return std::to_string(ConstVal);
    if (ConstVal == 0xFFFFFFFF || ConstVal == 0xFFFFFFFFFFFFFFFFULL)
      return "-1";
    int64_t SV = static_cast<int64_t>(ConstVal);
    if (SV < 0 && SV >= -static_cast<int64_t>(limits::kDecimalConstThreshold))
      return "-" + std::to_string(static_cast<uint64_t>(-SV));
    int32_t SV32 = static_cast<int32_t>(ConstVal & 0xFFFFFFFF);
    if (ConstVal <= 0xFFFFFFFF && SV32 < 0 &&
        SV32 >= -static_cast<int32_t>(limits::kDecimalConstThreshold))
      return "-" + std::to_string(-SV32);
    return "0x" + llvm::utohexstr(ConstVal);
  }
  case ExprKind::Undef:
    if (auto Input = Win64CallStackInput::from(Var))
      return "win64_call_stack_u64(0x" + llvm::utohexstr(Input->Site) + ", " +
             std::to_string(Input->Offset) + ")";
    return "undef";
  case ExprKind::IncomingStack:
    return kIncomingStack;
  case ExprKind::EntryRegister:
    return "entry_register(0x" + llvm::utohexstr(EntryFunctionVA) + ", 0x" +
           llvm::utohexstr(EntryVA) + ", " + Var.display() + ")";
  case ExprKind::BinOp:
    if (Op == NdOp::SUBBYTES && Operands.size() == 2 && Type && Type->Size &&
        Operands[0] && Operands[1])
      return "subbytes(" + Operands[0]->str() + ", " + Operands[1]->str() +
             ", " + std::to_string(Type->Size) + ")";
    if (Op == NdOp::FLOAT_FMA && Operands.size() == 3)
      return "fma(" + Operands[0]->str() + ", " + Operands[1]->str() + ", " +
             Operands[2]->str() + ")";
    if (Op == NdOp::SELECT && Operands.size() == 3)
      return "(" + Operands[0]->str() + " ? " + Operands[1]->str() + " : " +
             Operands[2]->str() + ")";
    if (Operands.size() == 2)
      return "(" + Operands[0]->str() + " " + binopSymbol(Op) + " " +
             Operands[1]->str() + ")";
    return "?binop?";
  case ExprKind::UnaryOp:
    if (!Operands.empty()) {
      if (Op == NdOp::INT_NOT || Op == NdOp::INT_NEGATE)
        return "~" + Operands[0]->str();
      if (Op == NdOp::INT_NEG2)
        return "-" + Operands[0]->str();
      if (Op == NdOp::BOOL_NOT)
        return "!" + Operands[0]->str();
      if (Op == NdOp::INT_ZEXT || Op == NdOp::INT_SEXT)
        return "(" + (Type ? Type->str() : "?") + ")" + Operands[0]->str();
    }
    return "?unary?";
  case ExprKind::Load:
    if (!Operands.empty())
      return std::string(memoryAddressSpaceQualifier(MemoryAddressSpace)) +
             "*" + Operands[0]->str();
    return std::string(memoryAddressSpaceQualifier(MemoryAddressSpace)) + "*?";
  case ExprKind::Call: {
    std::string S;
    if (IsIndirectCall && IndirectTarget)
      S = "(*" + IndirectTarget->str() + ")";
    else
      S = CallTarget.empty()
              ? (kAutoFuncPrefix + llvm::utohexstr(CallAddr)).str()
              : CallTarget;
    S += "(";
    for (size_t I = 0; I < Operands.size(); ++I) {
      if (I > 0)
        S += ", ";
      S += Operands[I]->str();
    }
    S += ")";
    if (!IntrinsicOutputs.empty()) {
      S += " -> (";
      for (size_t I = 0; I < IntrinsicOutputs.size(); ++I) {
        if (I)
          S += ", ";
        S += IntrinsicOutputs[I].display();
      }
      S += ")";
    }
    return S;
  }
  case ExprKind::Cast:
    if (!Operands.empty() && CastTo)
      return "(" + CastTo->str() + ")" + Operands[0]->str();
    return "?cast?";
  case ExprKind::Record: {
    std::string Result = "record{";
    for (const auto &Field : Operands)
      Result += (Field ? Field->str() : "?") + ",";
    return Result + "}";
  }
  case ExprKind::Field:
    return Operands.size() == 1
               ? Operands[0]->str() + ".field_" + std::to_string(ConstVal)
               : "?field?";
  case ExprKind::BitCast:
    if (Operands.size() == 1 && Type)
      return "bitcast<" + Type->str() + ">(" + Operands[0]->str() + ")";
    return "?bitcast?";
  default:
    return "?";
  }
}

//===----------------------------------------------------------------------===//
// HighExpr::structuralEq
//===----------------------------------------------------------------------===//

bool HighExpr::structuralEq(const HighExpr &Other) const {
  if (Kind != Other.Kind)
    return false;
  // Equal operands can still produce different values at different widths,
  // notably when sign extension feeds a condition that may be merged.
  if (static_cast<bool>(Type) != static_cast<bool>(Other.Type) ||
      (Type && Type->Size != Other.Type->Size))
    return false;
  if (Op != Other.Op)
    return false;
  if (MemoryOrdering != Other.MemoryOrdering ||
      (this != &Other && (SourceObservedLoad || Other.SourceObservedLoad)))
    return false;
  if (MemoryAddressSpace != Other.MemoryAddressSpace)
    return false;
  if (SourceReturnSlotOffset != Other.SourceReturnSlotOffset ||
      AArch64DispatchBytes != Other.AArch64DispatchBytes)
    return false;
  if ((Kind == ExprKind::Record || Kind == ExprKind::Field ||
       (Type && Type->Kind == NdTypeKind::Struct)) &&
      !equalSourceTypes(Type, Other.Type))
    return false;
  switch (Kind) {
  case ExprKind::Field:
    if (ConstVal != Other.ConstVal)
      return false;
    break;
  case ExprKind::Var:
    return Var == Other.Var &&
           (!(SourcePointerType || Other.SourcePointerType) ||
            sameDeclaredType(SourcePointerType, Other.SourcePointerType));
  case ExprKind::EntryRegister:
    return EntryFunctionVA == Other.EntryFunctionVA &&
           EntryVA == Other.EntryVA && Var.TheArch == Other.Var.TheArch &&
           Var.RegOff == Other.Var.RegOff && Var.Size == Other.Var.Size;
  case ExprKind::Const:
    return ConstVal == Other.ConstVal &&
           ConstProvenance == Other.ConstProvenance &&
           AddressOwnerVA == Other.AddressOwnerVA;
  case ExprKind::Undef:
    return Var == Other.Var && Win64CallStackInput::from(Var) ==
                                   Win64CallStackInput::from(Other.Var);
  case ExprKind::IncomingStack:
    return true;
  case ExprKind::Call:
    // Matching operands do not make two independently patched sites or
    // two WARN_ONCE state bits interchangeable in an if/else suffix.
    if (this != &Other && isLinkedKernelSite(IntrinsicId))
      return false;
    if (CallTarget != Other.CallTarget || CallAddr != Other.CallAddr ||
        SourceCallHint != Other.SourceCallHint ||
        ((SourceCalleeType || Other.SourceCalleeType) &&
         !equalSourceTypes(SourceCalleeType, Other.SourceCalleeType)) ||
        DenseIntegerStackArguments != Other.DenseIntegerStackArguments ||
        Win64WordPairCall != Other.Win64WordPairCall ||
        I386ECXArgument != Other.I386ECXArgument ||
        X86LinuxRegisterHelper != Other.X86LinuxRegisterHelper ||
        I386Regparm != Other.I386Regparm ||
        VariadicVectorCount != Other.VariadicVectorCount ||
        ((FloatingCallSignature || Other.FloatingCallSignature) &&
         (!FloatingCallSignature || !Other.FloatingCallSignature ||
          *FloatingCallSignature != *Other.FloatingCallSignature)) ||
        IsIndirectCall != Other.IsIndirectCall ||
        IndirectParamIdx != Other.IndirectParamIdx ||
        IntrinsicId != Other.IntrinsicId ||
        IntrinsicOutputs != Other.IntrinsicOutputs ||
        DoesNotReturn != Other.DoesNotReturn)
      return false;
    break;
  case ExprKind::Cast:
    if ((CastTo == nullptr) != (Other.CastTo == nullptr))
      return false;
    if (CastTo && Other.CastTo && CastTo->str() != Other.CastTo->str())
      return false;
    break;
  case ExprKind::BitCast:
    if (!Type || !Other.Type || Type->str() != Other.Type->str() ||
        Operands.size() != 1 || Other.Operands.size() != 1 || !Operands[0] ||
        !Other.Operands[0] || !Operands[0]->Type || !Other.Operands[0]->Type ||
        Operands[0]->Type->str() != Other.Operands[0]->Type->str())
      return false;
    break;
  default:
    break;
  }
  if (Operands.size() != Other.Operands.size())
    return false;
  for (size_t I = 0; I < Operands.size(); ++I) {
    if (!Operands[I] || !Other.Operands[I]) {
      if (Operands[I] != Other.Operands[I])
        return false;
      continue;
    }
    if (!Operands[I]->structuralEq(*Other.Operands[I]))
      return false;
  }
  if (static_cast<bool>(IndirectTarget) !=
      static_cast<bool>(Other.IndirectTarget))
    return false;
  if (IndirectTarget && !IndirectTarget->structuralEq(*Other.IndirectTarget))
    return false;
  return true;
}

//===----------------------------------------------------------------------===//
// HighStmt::str
//===----------------------------------------------------------------------===//

std::string HighStmt::str(int Indent) const {
  std::string Text;
  printHighStatementRows(
      *this, Indent,
      [&](llvm::StringRef Row, const HighStmt *) { Text += Row.str(); });
  if (!Text.empty())
    Text.pop_back();
  return Text;
}

} // namespace neverd

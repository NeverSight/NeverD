//===- HighCExprWriter.cpp - HighIR expression rendering --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// General expression rendering for the HighIR C emitter.  Binary operator
/// rendering and precedence handling live in HighCExprBinOp.cpp.
///
//===----------------------------------------------------------------------===//

#include "../../AArch64LinuxAddress.h"
#include "../../ELFLinkNames.h"
#include "../../RelocatedCodePointer.h"
#include "../CDisplayFieldPath.h"
#include "../CDisplayFrameRecord.h"
#include "../CExceptionSupport.h"
#include "../CFrameMemory.h"
#include "../CLogicalCondition.h"
#include "../CMemberCall.h"
#include "../COFFArmTrap.h"
#include "../COFFSEHTransfer.h"
#include "../CRecordCall.h"
#include "../CVaList.h"
#include "../CVariableName.h"
#include "../HeaderPrototype.h"
#include "../LibraryPrototype.h"
#include "../ReadOnlyImageScalar.h"
#include "../UnalignedMemory.h"
#include "../VariadicImportStub.h"
#include "../WindowsPrintf.h"
#include "../render/MIPS/MIPSScalar.h"
#include "../render/X86/I386Regparm.h"
#include "../render/X86/Win64CallStackInput.h"
#include "../render/X86/X64CallRCX.h"
#include "../render/X86/X86APXAtomic.h"
#include "../render/X86/X86AmxState.h"
#include "../render/X86/X86Bound.h"
#include "../render/X86/X86BoundedLeaf.h"
#include "../render/X86/X86CompressExpand.h"
#include "../render/X86/X86FourSource.h"
#include "../render/X86/X86Hle.h"
#include "../render/X86/X86RepState.h"
#include "../render/X86/X86Sgx.h"
#include "../render/X86/X86SystemState.h"
#include "../render/X86/X86UD0.h"
#include "../render/X86/X86Virtualization.h"
#include "../render/X86/X87NativeState.h"
#include "HighCWriter.h"
#include "X86/HighCWindowsStartup.h"

#include "neverd/ArchSupport.h"
#include "neverd/DataAccessWidths.h"
#include "neverd/Limits.h"
#include "neverd/backend/IntegerMemorySource.h"
#include "neverd/backend/Limits.h"
#include "neverd/backend/MIPS/MIPSInstructionModeSource.h"
#include "neverd/backend/PowerPC/PowerPCFixedPointSource.h"
#include "neverd/backend/PowerPC/PowerPCFloatingSource.h"
#include "neverd/backend/PowerPC/PowerPCVMXBuiltin.h"
#include "neverd/backend/PowerPC/PowerPCVMXSource.h"
#include "neverd/backend/RISCV/RISCVCounterSource.h"
#include "neverd/backend/RISCV/RISCVFloatingSource.h"
#include "neverd/backend/c/render/AArch64/AArch64AddressMemoryC.h"
#include "neverd/backend/c/render/AArch64/AArch64PAuthC.h"
#include "neverd/backend/c/render/AArch64/AArch64PAuthLoadC.h"
#include "neverd/backend/c/render/AArch64/AArch64PointerC.h"
#include "neverd/backend/c/render/AArch64/AArch64ResultStorageC.h"
#include "neverd/backend/c/render/AArch64/AArch64WritebackMemoryC.h"
#include "neverd/backend/c/render/X86/X86LinuxSitesC.h"
#include "neverd/backend/c/render/X86/X87GuardedValueRender.h"
#include "neverd/debug/UserPrototype.h"
#include "neverd/ir/DeclaredType.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/SourceParameterPlacement.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/X86/X87Context.h"
#include "neverd/ir/high/HighExprEvaluation.h"
#include "neverd/ir/high/HighIntegerProjection.h"
#include "neverd/ir/high/HighSwiftErrorProjection.h"
#include "neverd/ir/high/ItaniumHandlers.h"
#include "neverd/ir/high/M68K/FieldByte.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/ir/high/X86/X86ShadowStackShape.h"
#include "neverd/ir/high/X86/X87ConstantShape.h"
#include "neverd/ir/high/X86/X87GuardedValueShape.h"
#include "neverd/ir/high/X86/X87ValueShape.h"
#include "neverd/ir/intrinsics/ARM/ARM7Memory.h"
#include "neverd/ir/intrinsics/ARM/GameBoyAdvanceBIOS.h"
#include "neverd/ir/intrinsics/IntrinsicInstructionText.h"
#include "neverd/ir/intrinsics/M68K/Memory.h"
#include "neverd/ir/intrinsics/M68K/TestAndSet.h"
#include "neverd/ir/intrinsics/PowerPC/PowerPCVMX.h"
#include "neverd/ir/intrinsics/SPU/Effects.h"
#include "neverd/ir/intrinsics/X86/X64Syscall.h"
#include "neverd/ir/intrinsics/X86/X86DescriptorState.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/med/MedCallConvention.h"
#include "neverd/ir/med/MedSyscallConvention.h"
#include "neverd/ir/med/ReadUnknownArgument.h"
#include "neverd/ir/med/X86/X64GuestEntry.h"
#include "neverd/libc/LibCFloatingArguments.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/libc/LibCRecordArguments.h"
#include "neverd/libc/LibCResult.h"
#include "neverd/libc/LibCVariadicArguments.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/CodePointerSources.h"
#include "neverd/loader/DataSymbolBinding.h"
#include "neverd/loader/ELF/LinkedGlobalPointer.h"
#include "neverd/loader/ELF/MIPSCodeMode.h"
#include "neverd/loader/ELF/PerCpuTemplate.h"
#include "neverd/loader/RelocationProvenance.h"
#include "neverd/loader/StringLiteralSymbols.h"
#include "neverd/loader/SymbolDecoration.h"
#include "neverd/loader/SymbolSpelling.h"
#include "neverd/loader/X86LinuxPatchSites.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/IntegerLiterals.h"

#include "llvm/ADT/APInt.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/SaveAndRestore.h"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <iterator>
#include <limits>
#include <optional>
#include <stdexcept>
#include <unordered_map>

namespace neverd {

namespace {
/// Whether printed C \p Text is an integer literal alone: `0x2B8`, `4096`,
/// `0x10ULL`.
bool isIntegerLiteralText(llvm::StringRef Text) {
  Text = Text.trim().rtrim("uUlL");
  const bool Hex = Text.consume_front("0x") || Text.consume_front("0X");
  return !Text.empty() && llvm::all_of(Text, [Hex](char C) {
    return Hex ? llvm::isHexDigit(C) : llvm::isDigit(C);
  });
}

/// Whether printed C \p Text joins operands with a binary or conditional
/// operator outside every parenthesis and bracket.  The printer spaces each
/// such operator, and no unary one.
bool hasTopLevelBinaryOperator(llvm::StringRef Text) {
  static constexpr llvm::StringLiteral Operators[] = {
      "&& ", "|| ", "== ", "!= ", "<= ", ">= ", "<< ", ">> ", "< ", "> ",
      "+ ",  "- ",  "* ",  "/ ",  "% ",  "& ",  "| ",  "^ ",  "? ", ": "};
  int Depth = 0;
  for (size_t I = 0; I < Text.size(); ++I) {
    const char C = Text[I];
    if (C == '(' || C == '[' || C == '{')
      ++Depth;
    else if (C == ')' || C == ']' || C == '}')
      --Depth;
    else if (C == ' ' && Depth == 0)
      for (llvm::StringLiteral Operator : Operators)
        if (Text.substr(I + 1).starts_with(Operator))
          return true;
  }
  return false;
}

TypeRef debugParameterCarrier(TypeRef Type, Arch Architecture,
                              BinaryFormat Format) {
  // An indirect source parameter needs only a record declaration. Decide
  // its physical carrier before requiring a complete by-value C layout.
  if (isMsvcClassValueReturn(Type, Architecture, Format))
    return NdType::makePtr(Type);
  if (!Type || !hasCValueLayout(Type))
    return NdType::makeInt(pointerBytes(Architecture), false);
  return Type;
}

/// A load through an access pointer, `(*(_QWORD *)p)`, without its
/// parentheses where no unary or postfix operator applies to it: the
/// dereference is itself a unary expression.
std::string bareLoad(std::string Text, int ParentPrec) {
  constexpr int UnaryOperand = 99;
  return ParentPrec < UnaryOperand && llvm::StringRef(Text).starts_with("(*(")
             ? c_memory::unparenthesized(Text)
             : Text;
}

/// Whether C may compute an operation of float type \p Ty in a wider type
/// until a cast or an assignment rounds it (CFloatTypes.def).
bool computesWider(const TypeRef &Ty) {
  if (!Ty || Ty->Kind != NdTypeKind::Float)
    return false;
#define NEVERD_C_FLOAT_TYPE(Bytes, Spelling, FusedMultiplyAdd, ComputesWider)  \
  if (Ty->Size == Bytes)                                                       \
    return ComputesWider;
#include "neverd/backend/c/render/CFloatTypes.def"
  return false;
}

/// Whether \p E prints as a C arithmetic operator on floats, whose result
/// may keep excess precision into an enclosing one.
bool isFloatArithmetic(const HighExpr &E) {
  if (E.Kind == ExprKind::UnaryOp)
    return E.Op == NdOp::FLOAT_NEG;
  if (E.Kind != ExprKind::BinOp)
    return false;
  switch (E.Op) {
  case NdOp::FLOAT_ADD:
  case NdOp::FLOAT_SUB:
  case NdOp::FLOAT_MULT:
  case NdOp::FLOAT_DIV:
    return true;
  default:
    return false;
  }
}
} // namespace

std::string frameStorageAddress(int64_t Displacement) {
  if (Displacement == 0)
    return "frame_base";
  const uint64_t Magnitude =
      Displacement < 0 ? uint64_t{0} - static_cast<uint64_t>(Displacement)
                       : static_cast<uint64_t>(Displacement);
  return "(frame_base " + std::string(Displacement < 0 ? "- " : "+ ") +
         std::to_string(Magnitude) + ")";
}

std::string HighCWriter::debugVariableCName(llvm::StringRef Name) {
  return cVariableName(Name);
}

std::optional<VariableSym> HighCWriter::debugLocalAt(const HighFunc &Function,
                                                     int64_t Disp) const {
  auto *Debug = functionDebugContext(Function);
  if (!Debug)
    return std::nullopt;
  auto Var = Debug->resolveFrameVariable(Function.Entry, Disp);
  if (!Var || Var->IsParam)
    return std::nullopt;
  return Var;
}

std::string HighCWriter::debugNameForDisplacement(const HighFunc &Function,
                                                  int64_t Disp) const {
  const auto Var = debugLocalAt(Function, Disp);
  if (!Var || Var->Name.empty())
    return {};
  const std::string Called = debugVariableCName(Var->Name);
  // The home of a hidden parameter is no object beside it.
  if (incomingHomeParamName(Disp) == Called)
    return {};
  return nameApartFrom(Called, [&](llvm::StringRef Name) {
    return (isWriterVariableName(Name) && Name != frameSlotName(Disp)) ||
           isReservedParamDisplayName(Name) ||
           fileScopeNames(Function).contains(Name);
  });
}

TypeRef HighCWriter::debugTypeForDisplacement(const HighFunc &Function,
                                              int64_t Disp) const {
  const auto Var = debugLocalAt(Function, Disp);
  if (!Var || !Var->Type)
    return {};
  TypeRef Type = Var->Type;
  functionDebugContext(Function)->completeType(Type);
  // A local whose type C cannot spell keeps the type its accesses give it,
  // as a parameter keeps its machine type.
  return hasCValueLayout(Type) ? Type : TypeRef();
}

TypeRef HighCWriter::statedVariableType(const MedVar &V) const {
  if (!Opts.VariableTypes || Opts.VariableTypes->Locals.empty() ||
      !CurrentFunc || V.Kind == MedVar::Param)
    return nullptr;
  const auto Id = highSourceVariableId(V);
  const TypeRef Type =
      Opts.VariableTypes->local(CurrentFunc->Entry, Id, V.Size);
  if (Type)
    if (const auto Class = SourceLocalClasses.find({CurrentFunc->Entry, Id});
        Class != SourceLocalClasses.end())
      if (Class->second != (Type->Kind == NdTypeKind::Float ? 1u : 2u))
        throw std::runtime_error(
            "source variable type changes floating-point bit interpretation");
  return Type;
}

TypeRef HighCWriter::statedVariableTypeNamed(const std::string &Name) const {
  const auto It = StatedLocalTypes.find(Name);
  return It == StatedLocalTypes.end() ? nullptr : It->second;
}

std::string HighCWriter::varName(const MedVar &V) const {
  // What a thunk's call reads in place of an operand is no local.
  if (!SubstitutedVarNames.empty() && V.Kind == MedVar::Temp)
    if (auto It = SubstitutedVarNames.find(V.Id);
        It != SubstitutedVarNames.end())
      return It->second;
  const std::string Name = rawVarName(V);
  if (CurrentFunc && !Name.empty() && V.Kind != MedVar::Const &&
      V.Kind != MedVar::Unspecified && V.Size) {
    const TypeRef Stated = statedVariableType(V);
    if (Stated)
      StatedLocalTypes[Name] = Stated;
    if (Opts.SourceMap && !sourceBodyOrigin(*CurrentFunc)) {
      // Recording the value again under the name its entry holds changes
      // nothing, unless the width differs from the entry's and the entry is
      // not yet ambiguous.
      SourceVariable *&Recorded = RecordedSourceVariables[{
          CurrentFunc->Entry, V.RenameTag, static_cast<int>(V.Kind),
          V.Kind == MedVar::Stack ? V.StackOff : 0, V.Id, V.SSAVer}];
      if (!Recorded || Recorded->Name != Name ||
          (!Recorded->Ambiguous && Recorded->Bytes != V.Size)) {
        SourceVariable Variable;
        Variable.Function = CurrentFunc->Entry;
        Variable.Id = highSourceVariableId(V);
        Variable.Name = Name;
        Variable.Bytes = V.Size;
        Variable.Parameter = V.Kind == MedVar::Param;
        if (V.Kind == MedVar::Stack)
          Variable.StackOffset = V.StackOff;
        auto Key = std::make_pair(Variable.Function, Variable.Id);
        recordSourceVariable(Opts.SourceMap->Variables, std::move(Variable));
        Recorded = &Opts.SourceMap->Variables.find(Key)->second;
      }
    }
  }
  return Name;
}

const HeldValueNumbers &HighCWriter::valueNumbers() const {
  if (!CurrentFunc)
    return FileScopeNumbers;
  const HighFunc &Func = *CurrentFunc;
  if (ValueNumbersOf == &Func && ValueNumbersEntry == Func.Entry)
    return ValueNumbers;
  ValueNumbersOf = &Func;
  ValueNumbersEntry = Func.Entry;
  ValueNumbers = FileScopeNumbers;
  for (const HighParam &Param : Func.Params)
    ValueNumbers.hold(Param.Name);
  if (const auto &Declared = resolvedFunction(Func))
    for (const auto &[Name, Type] : Declared->Params)
      ValueNumbers.hold(Name);
  if (const DebugContext *Debug = functionDebugContext(Func))
    Debug->forEachVariableName(Func.Entry, [&](llvm::StringRef Name) {
      ValueNumbers.hold(debugVariableCName(Name));
    });
  if (Opts.FrameVariables)
    for (const auto &[Offset, Variable] : *Opts.FrameVariables)
      ValueNumbers.hold(Variable.Name);
  return ValueNumbers;
}

std::string HighCWriter::rawVarName(const MedVar &V) const {
  if (!SubstitutedVarNames.empty() && V.Kind == MedVar::Temp)
    if (auto It = SubstitutedVarNames.find(V.Id);
        It != SubstitutedVarNames.end())
      return It->second;
  if (CurrentFunc &&
      isSyntheticEntryStackPointer(V, *CurrentFunc, Opts.TheArch))
    return "frame_base";
  // Local identities are read repeatedly while settling uses. Format the
  // prefix, identifier and optional SSA version without temporary strings.
  const auto LocalName = [](char Prefix, int Id, int Version = 0) {
    constexpr size_t Digits = std::numeric_limits<int>::digits10 + 2;
    char Buffer[1 + Digits + 1 + Digits];
    Buffer[0] = Prefix;
    char *End = std::to_chars(Buffer + 1, std::end(Buffer), Id).ptr;
    if (Version) {
      *End++ = '_';
      End = std::to_chars(End, std::end(Buffer), Version).ptr;
    }
    return std::string(Buffer, End);
  };
  if (V.RenameTag >= 0) {
    if (auto It = RecordViewNames.find(V.RenameTag);
        It != RecordViewNames.end())
      return It->second;
    return LocalName('v', valueNumbers().variable(V.RenameTag));
  }
  switch (V.Kind) {
  case MedVar::Stack:
    // After frame-slot collection, use the displacement's resolved name.
    if (auto It = FrameSlots.find(V.StackOff); It != FrameSlots.end())
      return It->second.Name;
    if (Dbg && CurrentFunc)
      if (std::string Name = debugNameForDisplacement(*CurrentFunc, V.StackOff);
          !Name.empty())
        return Name;
    return frameSlotName(V.StackOff);
  case MedVar::Param:
    // The debug signature names the parameter by where it arrives.
    if (Dbg && CurrentFunc && V.Id >= 0 && !CurrentFunc->SourceTypeHint)
      if (std::string Name =
              debugParamName(*CurrentFunc, static_cast<size_t>(V.Id));
          !Name.empty())
        return Name;
    if (auto It = ParamDisplayNames.find(V.Id); It != ParamDisplayNames.end())
      return It->second;
    if (CurrentFunc && V.Id >= 0 &&
        static_cast<size_t>(V.Id) < CurrentFunc->Params.size() &&
        !CurrentFunc->Params[static_cast<size_t>(V.Id)].Name.empty())
      return CurrentFunc->Params[static_cast<size_t>(V.Id)].Name;
    return "arg" + std::to_string(V.Id);
  case MedVar::RetVal:
    return "retval";
  case MedVar::EHException:
    return "eh_exception";
  case MedVar::EHSelector:
    return "eh_selector";
  case MedVar::SEHExceptionCode:
    // <excpt.h> defines exception_code as an alias of _exception_code.
    // A local with that spelling would shadow GetExceptionCode's intrinsic.
    return V.SSAVer <= 1 ? std::string("seh_exception_code")
                         : "seh_exception_code_" + std::to_string(V.SSAVer);
  case MedVar::Temp:
    if (auto I = LoopIndexNames.find({V.Id, V.SSAVer});
        I != LoopIndexNames.end())
      return I->second;
    return LocalName('t', valueNumbers().temporary(V.Id), V.SSAVer);
  default:
    if (V.Id < 0)
      return "v_" + std::to_string(static_cast<unsigned>(-V.Id)) + "_" +
             std::to_string(V.SSAVer);
    return "v" + std::to_string(valueNumbers().variable(V.Id)) + "_" +
           std::to_string(V.SSAVer);
  }
}

namespace {
/// \p Text as the operand of a cast: in parentheses unless it is a unary
/// expression already, with no operator outside parentheses and quotes.
std::string castOperand(const std::string &Text) {
  int Depth = 0;
  bool Quoted = false;
  for (size_t I = 0; I < Text.size(); ++I) {
    const char Ch = Text[I];
    if (Quoted) {
      if (Ch == '\\')
        ++I;
      else if (Ch == '"')
        Quoted = false;
    } else if (Ch == '"') {
      Quoted = true;
    } else if (Ch == '(' || Ch == '[') {
      ++Depth;
    } else if (Ch == ')' || Ch == ']') {
      --Depth;
    } else if (Ch == ' ' && Depth == 0) {
      return "(" + Text + ")";
    }
  }
  return Text;
}

/// \p Text, an integer, as the operand of a conversion to a pointer: through
/// uintptr_t, which an address already converted to an integer is.
std::string uintptrOperand(const std::string &Text) {
  return c_memory::integerConversion(Text) ? Text
                                           : "(uintptr_t)" + castOperand(Text);
}

/// Whether \p Text is a postfix expression whose last step reads a member:
/// `p->next`, `(*(T *)&slot).opaque`, and not a cast of one
/// (`(uint32_t)s.len`) or an operation on it.
bool readsMemberLast(llvm::StringRef Text) {
  // A record path can end in one or more constant array indices. The
  // selected element's type is known separately by printedPointerSource.
  while (Text.consume_back("]")) {
    const size_t Open = Text.rfind('[');
    if (Open == llvm::StringRef::npos)
      return false;
    const llvm::StringRef Index = Text.drop_front(Open + 1);
    if (Index.empty() || !llvm::all_of(Index, llvm::isDigit))
      return false;
    Text = Text.take_front(Open);
  }
  size_t End = Text.size();
  while (End && (llvm::isAlnum(Text[End - 1]) || Text[End - 1] == '_'))
    --End;
  if (End == Text.size() || End == 0 ||
      !(Text[End - 1] == '.' || Text.take_front(End).ends_with("->")))
    return false;
  int Depth = 0;
  for (size_t I = 0; I < End; ++I) {
    const char C = Text[I];
    if (C == '"' || C == '\'')
      return false;
    if (C == '(' || C == '[') {
      ++Depth;
    } else if (C == ')' || C == ']') {
      // A parenthesis the text opens with closes on an operand, which a
      // member step follows, not on a cast's type.
      if (--Depth == 0 && Text.front() == '(' && C == ')' &&
          !Text.drop_front(I + 1).starts_with(".") &&
          !Text.drop_front(I + 1).starts_with("->") &&
          !Text.drop_front(I + 1).starts_with("["))
        return false;
    } else if (Depth == 0 && C == ' ') {
      return false;
    }
  }
  return Depth == 0;
}
} // namespace

std::string HighCWriter::constStr(uint64_t Val, TypeRef Type) {
  // A narrow bit pattern is negative only in a signed integer type.
  // Wider masks must retain their zero upper bytes.
  if (Type && Type->Kind == NdTypeKind::Int && Type->Size && Type->Size < 8) {
    const unsigned Bits = Type->Size * 8;
    const uint64_t Mask = (UINT64_C(1) << Bits) - 1;
    Val &= Mask;
    if (Type->IsSigned && (Val & (UINT64_C(1) << (Bits - 1)))) {
      Val |= ~Mask;
      // A sign-extended hex word is unsigned in C and changes value when
      // implicitly narrowed. The signed value itself fits the declared type.
      return std::to_string(static_cast<int64_t>(Val));
    }
  }
  if (Val == 0)
    return "0";
  // A number reads as the disassembly shows it, in hexadecimal, unless its
  // decimal digits are its natural reading (naturalLiteralRadix). Either
  // spelling of a value an int holds is an int.
  if (Val <= uint64_t(std::numeric_limits<int32_t>::max()) &&
      naturalLiteralRadix(Val) == LiteralRadix::Decimal)
    return std::to_string(Val);
  // A constant of a type wider than eight bytes is its value zero-extended:
  // a negative literal would convert to that type sign-extended.
  if (Type && Type->Kind == NdTypeKind::Int && Type->Size > 8)
    return "0x" + llvm::utohexstr(Val);

  if (Val == 0xFFFFFFFFFFFFFFFFULL)
    return "-1";

  int64_t SV = static_cast<int64_t>(Val);
  if (SV < 0 && SV >= -static_cast<int64_t>(limits::kDecimalConstThreshold))
    return std::to_string(SV);

  return "0x" + llvm::utohexstr(Val);
}

llvm::StringRef HighCWriter::plainText(llvm::StringRef Text,
                                       std::string &Storage) const {
  return SourceRecorder ? SourceRecorder->plain(Text, Storage) : Text;
}

std::string HighCWriter::castOperandText(std::string Text) const {
  if (!SourceRecorder)
    return c_memory::castOperand(Text);
  std::string Storage;
  const llvm::StringRef Plain = plainText(Text, Storage);
  // Parentheses the ordinary text needs enclose its delimiters too.
  if (c_memory::castOperand(Plain) == Plain)
    return Text;
  return "(" + Text + ")";
}

bool HighCWriter::sameDeclaredLocal(const HighExpr &Value,
                                    const std::string &Text,
                                    const TypeRef &Type) const {
  if ((Value.Kind != ExprKind::Var && Value.Kind != ExprKind::Phi) || !Type)
    return false;
  std::string Storage;
  const auto It = DeclaredCTypes.find(plainText(Text, Storage).str());
  return It != DeclaredCTypes.end() && It->second &&
         typeToC(It->second) == typeToC(Type);
}

std::optional<std::string>
HighCWriter::implicitPointerConversion(const HighExpr &Value,
                                       const TypeRef &To) {
  const auto PointerSize = getTargetRegInfo(Opts.TheArch).PointerSize;
  if (!To || To->Kind != NdTypeKind::Ptr || To->Size != PointerSize)
    return std::nullopt;
  const auto Carrier = [&](const TypeRef &T) {
    return T && T->Size == PointerSize &&
           (T->Kind == NdTypeKind::Int || T->Kind == NdTypeKind::Ptr);
  };
  const auto SamePointer = [&](const TypeRef &T) {
    return Carrier(T) && T->Kind == NdTypeKind::Ptr && T->Pointee &&
           To->Pointee &&
           typeToC(NdType::makePtr(T->Pointee)) ==
               typeToC(NdType::makePtr(To->Pointee));
  };
  const HighExpr *Current = &Value;
  for (unsigned Depth = 0; Depth != limits::kMaxIntegerViewUnwrapDepth;
       ++Depth) {
    if (!Carrier(Current->Type) || Current->IndirectTarget ||
        Current->SourceCallHint || Current->IntrinsicId != Intrinsic::None ||
        !Current->IntrinsicOutputs.empty() ||
        Current->MemoryOrdering != NdMemoryOrdering::None ||
        Current->MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return std::nullopt;
    if (Current->Kind == ExprKind::Var && Current->Operands.empty() &&
        Current->Var.Size == PointerSize) {
      const std::string Name = varName(Current->Var);
      TypeRef Declared = declaredParamType(Current->Var);
      if (!Declared)
        if (const auto It = DeclaredCTypes.find(Name);
            It != DeclaredCTypes.end())
          Declared = It->second;
      if (!SamePointer(Declared) || copyForwardName(Name) != Name ||
          ValueForward.count(Name))
        return std::nullopt;
      return SourceRecorder && CurrentFunc
                 ? SourceRecorder->expression(CurrentFunc->Entry, *Current,
                                              Name)
                 : Name;
    }
    if (Current->Kind == ExprKind::Load && Current->Operands.size() == 1 &&
        Current->Operands[0]) {
      const auto Slot = constAddress(*Current->Operands[0]);
      if (!Slot)
        return std::nullopt;
      const auto Type = ImportDataSlotTypes.find(*Slot);
      const auto Name = ImportDataSlotNames.find(*Slot);
      if (Type == ImportDataSlotTypes.end() ||
          Name == ImportDataSlotNames.end() || !SamePointer(Type->second))
        return std::nullopt;
      // This is the original load at its original evaluation point. Never
      // substitute a later read of the mutable import for a captured local.
      return SourceRecorder && CurrentFunc
                 ? SourceRecorder->expression(CurrentFunc->Entry, *Current,
                                              Name->second)
                 : Name->second;
    }
    if ((Current->Kind != ExprKind::Cast &&
         Current->Kind != ExprKind::BitCast) ||
        Current->Operands.size() != 1 || !Current->Operands[0] ||
        !Carrier(Current->Operands[0]->Type) ||
        (Current->Kind == ExprKind::Cast &&
         (!Carrier(Current->CastTo) ||
          Current->Type->Kind != Current->CastTo->Kind ||
          Current->Type->IsSigned != Current->CastTo->IsSigned ||
          (Current->Type->Kind == NdTypeKind::Ptr &&
           !SamePointer(Current->CastTo)))))
      return std::nullopt;
    // An explicit conversion to a different pointer type is a source typing
    // boundary even when it preserves the address bits.
    if (Current->Type->Kind == NdTypeKind::Ptr && !SamePointer(Current->Type))
      return std::nullopt;
    Current = Current->Operands[0].get();
  }
  return std::nullopt;
}

bool HighCWriter::declaredLocalInteger(const HighExpr &E, uint16_t Width,
                                       bool Signed) {
  if (E.Kind != ExprKind::Var && E.Kind != ExprKind::Phi)
    return false;
  std::string Storage;
  const auto It = DeclaredCTypes.find(plainText(exprStr(E), Storage).str());
  return It != DeclaredCTypes.end() && It->second &&
         It->second->Kind == NdTypeKind::Int && !It->second->IsEnum &&
         It->second->IsSigned == Signed && It->second->Size == Width;
}

namespace {
/// Whether \p T is C's boolean type: a value converts to it by whether it is
/// zero, not by its low byte.
bool isBooleanType(const TypeRef &T) {
  return isSourceBooleanType(T) || (T && T->Kind == NdTypeKind::Int &&
                                    T->Size == 1 && T->SourceName == "bool");
}

/// A one- to eight-byte integer that typeToC prints as an exact-width type.
bool isPlainInteger(const TypeRef &T) {
  return T && T->Kind == NdTypeKind::Int && !T->IsEnum &&
         (T->Size == 1 || T->Size == 2 || T->Size == 4 || T->Size == 8);
}

/// A pointer to C's plain `char`, as debug information names it: to text.
bool isCharPointer(const TypeRef &T) {
  return T && T->Kind == NdTypeKind::Ptr && T->Pointee &&
         T->Pointee->Kind == NdTypeKind::Int && T->Pointee->Size == 1 &&
         T->Pointee->SourceName == "char";
}

/// A float or a double, which a member of its own type holds unconverted.
bool isPlainFloat(const TypeRef &T) {
  return T && T->Kind == NdTypeKind::Float && (T->Size == 4 || T->Size == 8);
}

/// A read of frame storage without the parentheses that enclose it where no
/// unary or postfix operator applies to it: a member, a view of one, or a
/// conversion of one.
std::string bareFrameRead(std::string Text, int ParentPrec) {
  constexpr int UnaryOperand = 99;
  return ParentPrec < UnaryOperand ? c_memory::unparenthesized(Text) : Text;
}

} // anonymous namespace

void HighCWriter::collectFrameRecordMembers(const HighFunc &Func,
                                            int64_t FrameBaseOffset,
                                            uint64_t StorageSize,
                                            const FrameRegions &Regions) {
  FrameRecordMembers.clear();
  auto ProjectedSlotRead =
      [&](const HighExpr &E) -> std::optional<std::pair<int64_t, TypeRef>> {
    // Keep the Var printer's precedence over projected frame storage.
    if (!ProjectFrameAliasesIntoStorage ||
        (E.Kind != ExprKind::Var && E.Kind != ExprKind::Phi))
      return std::nullopt;
    const std::string RawName = varName(E.Var);
    const std::string Name = copyForwardName(RawName);
    if (ReachingCatchFields.count(Name) || ReachingCatchPtrs.count(Name) ||
        isRegistrationEstablisherFrame(E.Var) || FrameAliases.count(RawName) ||
        (CurrentFunc &&
         isSyntheticEntryStackPointer(E.Var, *CurrentFunc, Opts.TheArch)) ||
        E.Var.Kind == MedVar::Param || isEmittedParamName(Name) ||
        isCxxCatchObjectName(Name))
      return std::nullopt;
    const auto *Entry = frameStorageSlotNamed(Name);
    if (!Entry)
      return std::nullopt;
    const auto &[Disp, Slot] = *Entry;
    return std::pair{Disp, Slot.Type ? Slot.Type : E.Type};
  };
  const bool Wide = getTargetRegInfo(Opts.TheArch).PointerSize == 8;
  auto ScalarWidth = [&](uint64_t Size) {
    return Size == 1 || Size == 2 || Size == 4 || Size == 8 ||
           (Wide && Size == 16);
  };
  // Every access at a displacement, and every displacement whose address
  // the function takes.
  struct Access {
    TypeRef Type;
    uint64_t Size = 1;
    /// An access of a type a member can hold.
    bool Scalar = false;
    /// A scalar access, unordered and of the default address space, that a
    /// member or a view of one prints.
    bool Plain = false;
    bool Read = false;
  };
  std::map<int64_t, std::vector<Access>> Accesses;
  std::set<int64_t> Addresses;
  // How often the function takes each address, and the record pointers the
  // calls it passes one to store there (outParameterRecordPointer), null
  // for another parameter.
  std::map<int64_t, unsigned> AddressUses;
  std::map<int64_t, std::vector<TypeRef>> OutPointers;
  // Each address the function only reads as a number, each it only keeps the
  // lowest bits of, and each whose alignment an access that needs it was
  // proved to have.
  std::vector<int64_t> Numbers, LowBits, AlignedAddresses;
  // The alignment that keeps what a mask or a tag says of an address.
  std::map<int64_t, uint64_t> Told;
  // The bytes a call fills or copies by a count it is passed as a constant.
  std::vector<std::pair<int64_t, int64_t>> Transfers;
  // Whether a run-time value moves an address.
  bool Indexed = false;
  // A prologue leaves copies of the stack pointer in registers that nothing
  // reads. The address in such a copy prints nowhere: neither the statement
  // being read prints nor another that reads its variable.
  const HighStmt *Reading = nullptr;
  std::optional<std::set<std::string>> Read;
  const auto StatementPrints = [&](const HighStmt &Statement) {
    const auto OnlyDefines = [&](const HighStmt &S) {
      return S.Kind == StmtKind::Assign && S.Dst && isNamedValueExpr(*S.Dst) &&
             stmtHiddenFromC(S);
    };
    if (!OnlyDefines(Statement))
      return true;
    if (!Read)
      Read = namesRead(Func, definitionsByName(Func),
                       [&](const HighStmt &S) { return !OnlyDefines(S); });
    return Read->count(varName(Statement.Dst->Var)) != 0;
  };
  const auto Prints = [&] { return StatementPrints(*Reading); };
  // A va_start forwarder's va_list, register save area and overflow homes
  // are C's va_start's: recognizeVaStartForwarder proved nothing else uses
  // them, and no member holds them.
  const HighFunc::VaStartForwarder *Va = currentVaStart();
  const auto VaStartArea = [&](int64_t Disp) {
    return Va &&
           ((Disp >= Va->VaList &&
             Disp < Va->VaList + HighFunc::VaStartForwarder::VaListBytes) ||
            (Disp >= Va->SaveArea &&
             Disp < Va->SaveArea + HighFunc::VaStartForwarder::SaveAreaBytes) ||
            Disp >= 0);
  };
  auto NoteAccess = [&](int64_t Disp, const TypeRef &Type, bool Plain,
                        bool Read) {
    const uint64_t Size = Type && Type->Size ? Type->Size : 1;
    const TypeRef Carrier = frameRecordCarrier(Type);
    Accesses[Disp].push_back({Carrier ? Carrier : Type, Size,
                              Carrier != nullptr, Plain && Carrier, Read});
  };
  std::function<void(const HighExpr &)> Value;
  auto Address = [&](const HighExpr &Addr, const TypeRef &Type,
                     NdMemoryOrdering Ordering, NdMemoryAddressSpace Space,
                     bool Read) {
    if (Space == NdMemoryAddressSpace::Default)
      if (const auto Disp = certifiedFrameStorageDisplacement(Addr)) {
        NoteAccess(*Disp, Type, Ordering == NdMemoryOrdering::None, Read);
        return;
      }
    Value(Addr);
  };
  Value = [&](const HighExpr &E) {
    if (E.Kind == ExprKind::Load && !E.Operands.empty() && E.Operands[0]) {
      Address(*E.Operands[0], E.Type, E.MemoryOrdering, E.MemoryAddressSpace,
              /*Read=*/true);
      return;
    }
    // A filter value writes as a store statement does (HighEHClause::
    // FilterValue).
    if (E.Kind == ExprKind::Store && E.Operands.size() == 2 && E.Operands[0] &&
        E.Operands[1]) {
      Address(*E.Operands[0], E.Operands[1]->Type, E.MemoryOrdering,
              E.MemoryAddressSpace, /*Read=*/false);
      Value(*E.Operands[1]);
      return;
    }
    // A check the frame's layout answers prints nothing.
    if (E.Kind == ExprKind::Call && frameStorageAlignmentHolds(E)) {
      AlignedAddresses.push_back(
          *certifiedFrameStorageDisplacement(*E.Operands[0]));
      return;
    }
    if (E.Kind == ExprKind::Call) {
      const ExprPtr Count = E.Operands.empty() ? nullptr : E.Operands.back();
      const unsigned Counted =
          Count && Count->Kind == ExprKind::Const &&
                  Count->ConstVal <= StorageSize
              ? byteCountedPointers(E.CallTarget, E.Operands.size())
              : 0;
      for (size_t I = 0; I < E.Operands.size(); ++I)
        if (const HighExpr *Operand = E.Operands[I].get()) {
          const HighExpr *Inner = unwrapIntegerView(Operand);
          if (const auto Disp = certifiedFrameStorageDisplacement(
                  Inner ? *Inner : *Operand)) {
            OutPointers[*Disp].push_back(outParameterRecordPointer(E, I));
            if (I < Counted)
              Transfers.push_back(
                  {*Disp, *Disp + static_cast<int64_t>(Count->ConstVal)});
          }
        }
    }
    if (const auto Read = ProjectedSlotRead(E)) {
      NoteAccess(Read->first, Read->second, true, /*Read=*/true);
      return;
    }
    // The address a frame alias holds prints at each use (exprStr).
    if ((E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi) &&
        ProjectFrameAliasesIntoStorage)
      if (const auto Alias = FrameAliases.find(varName(E.Var));
          Alias != FrameAliases.end()) {
        if (!VaStartArea(Alias->second) && Prints()) {
          Addresses.insert(Alias->second);
          ++AddressUses[Alias->second];
        }
        return;
      }
    if (E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi ||
        E.Kind == ExprKind::BinOp)
      if (const auto Disp = certifiedFrameStorageDisplacement(E)) {
        if (!VaStartArea(*Disp) && Prints()) {
          Addresses.insert(*Disp);
          ++AddressUses[*Disp];
        }
        return;
      }
    // A locked update is an access of the bytes its address names.
    if (E.Kind == ExprKind::BinOp && !E.Operands.empty() && E.Operands[0] &&
        (E.Op == NdOp::ATOMIC_ADD || E.Op == NdOp::ATOMIC_XCHG ||
         E.Op == NdOp::ATOMIC_CMPXCHG)) {
      if (!E.SourceReturnSlotOffset)
        Address(*E.Operands[0], E.Type, E.MemoryOrdering, E.MemoryAddressSpace,
                /*Read=*/true);
      for (const ExprPtr &Operand : llvm::drop_begin(E.Operands))
        if (Operand)
          Value(*Operand);
      return;
    }
    const auto FrameOperand = [&](size_t I) {
      return I < E.Operands.size() && E.Operands[I]
                 ? certifiedFrameStorageDisplacement(*E.Operands[I])
                 : std::nullopt;
    };
    if (E.Kind == ExprKind::BinOp) {
      // The constant a mask or a tag is.
      std::optional<uint64_t> Bits;
      if ((E.Op == NdOp::INT_AND || E.Op == NdOp::INT_OR) && E.Type &&
          E.Type->Size && E.Type->Size <= sizeof(uint64_t))
        for (const ExprPtr &Operand : E.Operands)
          if (const HighExpr *Literal =
                  Operand ? unwrapIntegerView(Operand.get()) : nullptr;
              !Bits && Literal && Literal->Kind == ExprKind::Const)
            Bits = Literal->ConstVal;
      const auto Tells = [&](int64_t Disp, uint64_t Low) {
        uint64_t &Alignment = Told[Disp];
        Alignment = std::max(Alignment, frameBitsAlignment(Low));
      };
      // The bits a mask without the highest keeps of an address are a number.
      const bool Masks = E.Op == NdOp::INT_AND && Bits &&
                         !(*Bits >> (8 * E.Type->Size - 1) & 1);
      if (readsFrameNumber(E.Op) || Masks) {
        for (size_t I = 0; I < E.Operands.size(); ++I)
          if (const auto Disp = FrameOperand(I)) {
            if (!Prints())
              continue;
            (Masks ? LowBits : Numbers).push_back(*Disp);
            if (Masks)
              Tells(*Disp, *Bits);
          } else if (E.Operands[I]) {
            Value(*E.Operands[I]);
          }
        return;
      }
      // A tag goes into bits the stack's alignment leaves clear. The distance
      // of two addresses is a number as well, of both.
      const auto Tagged = FrameOperand(0) ? FrameOperand(0) : FrameOperand(1);
      if (E.Op == NdOp::INT_OR && Bits && Tagged &&
          *Bits < kSyntheticStackAlignment &&
          !(static_cast<uint64_t>(FrameBaseOffset + *Tagged) & *Bits)) {
        if (Prints())
          Tells(*Tagged, *Bits);
      } else {
        const bool Moves =
            ((E.Op == NdOp::INT_ADD || E.Op == NdOp::INT_AND ||
              E.Op == NdOp::INT_OR) &&
             Tagged) ||
            (E.Op == NdOp::INT_SUB && FrameOperand(0) && !FrameOperand(1));
        Indexed |= Moves && Prints();
      }
    }
    E.forEachChildExpr([&](const ExprPtr &Child) {
      if (Child)
        Value(*Child);
    });
  };
  walkStmts(Func.Body, [&](const HighStmt &S) {
    // va_start's own stores leave no member: C's va_start does them.
    if (vaStartStatement(S))
      return;
    Reading = &S;
    // A frame alias's own assignments print nothing: each use prints the
    // address it holds. Every other statement counts, a dead one too, whose
    // value can print where it is forwarded.
    if (S.Kind == StmtKind::Assign && S.Dst &&
        (S.Dst->Kind == ExprKind::Var || S.Dst->Kind == ExprKind::Phi) &&
        ProjectFrameAliasesIntoStorage &&
        FrameAliases.count(varName(S.Dst->Var)) &&
        !AmbiguousFrameAliases.count(varName(S.Dst->Var)))
      return;
    if (S.Kind == StmtKind::Store && S.StoreAddr && S.StoreVal)
      Address(*S.StoreAddr, S.StoreVal->Type, S.MemoryOrdering,
              S.MemoryAddressSpace, /*Read=*/false);
    else if (S.StoreAddr)
      Value(*S.StoreAddr);
    // An assignment to memory writes its destination.
    if (S.Dst && S.Dst->Kind == ExprKind::Load && !S.Dst->Operands.empty() &&
        S.Dst->Operands[0])
      Address(*S.Dst->Operands[0], S.Dst->Type, S.Dst->MemoryOrdering,
              S.Dst->MemoryAddressSpace, /*Read=*/false);
    else if (S.Dst)
      Value(*S.Dst);
    for (const ExprPtr *E :
         {&S.Val, &S.Cond, &S.RetVal, &S.StoreVal, &S.CallExpr, &S.SwitchExpr})
      if (*E)
        Value(**E);
    for (const HighEHClause &Clause : S.EHClauses)
      if (Clause.FilterValue)
        Value(*Clause.FilterValue);
  });
  // The storage may leave out what lies between the regions where nothing
  // here reaches past one. A run-time index may start outside its object.
  std::vector<FrameRegion> Runs =
      Regions ? Regions->Regions : std::vector<FrameRegion>{};
  if (Indexed && Runs.size() > 1 && !Regions->Indexed) {
    // The merged storage must preserve every borrowed address's residue.
    FrameRegion &Whole = Runs.front();
    Whole.End = Runs.back().End;
    for (const FrameRegion &Run : llvm::drop_begin(Runs))
      Whole.BorrowAlignment =
          std::max(Whole.BorrowAlignment, Run.BorrowAlignment);
    Runs.resize(1);
  }
  const auto RunHolding = [&](int64_t Begin, int64_t End) {
    return llvm::find_if(Runs, [&](const FrameRegion &Run) {
      return Run.Begin <= Begin && End <= Run.End;
    });
  };
  // The first address past a run belongs to it where none begins there.
  const auto RunOfAddress = [&](int64_t Disp) {
    const auto Run = RunHolding(Disp, Disp + 1);
    return Run != Runs.end() ? Run
                             : llvm::find_if(Runs, [&](const FrameRegion &Run) {
                                 return Run.End == Disp;
                               });
  };
  const bool Splits =
      Regions &&
      llvm::all_of(Accesses,
                   [&](const auto &Entry) {
                     return llvm::all_of(Entry.second, [&](const Access &A) {
                       return RunHolding(Entry.first,
                                         Entry.first +
                                             static_cast<int64_t>(A.Size)) !=
                              Runs.end();
                     });
                   }) &&
      llvm::all_of(
          Addresses,
          [&](int64_t Disp) { return RunOfAddress(Disp) != Runs.end(); }) &&
      llvm::all_of(Transfers,
                   [&](const auto &Bytes) {
                     return RunHolding(Bytes.first, Bytes.second) != Runs.end();
                   }) &&
      frameAddressesKeepTheirRuns(Func, Runs, Regions->Indexed,
                                  StatementPrints);
  if (!Splits)
    for (const std::vector<int64_t> *Kept :
         {&Numbers, &LowBits, &AlignedAddresses})
      for (const int64_t Disp : *Kept)
        if (!VaStartArea(Disp)) {
          Addresses.insert(Disp);
          ++AddressUses[Disp];
        }
  // An array or a record of the debug information is no integer member: its
  // accesses are views of its bytes, under its name.
  std::set<int64_t> Starts;
  for (const auto &Entry : Accesses)
    Starts.insert(Entry.first);
  for (const auto &Entry : FrameSlotNamesBeforeStorage)
    Starts.insert(Entry.first);
  std::map<int64_t, TypeRef> DebugTypes;
  std::vector<std::pair<int64_t, int64_t>> RawObjects;
  for (int64_t Start : Starts)
    if (TypeRef DebugTy = debugTypeForDisplacement(Func, Start)) {
      if (DebugTy->accessClass() == NdAccessClass::Unknown)
        RawObjects.push_back(
            {Start, Start + std::max<int64_t>(DebugTy->Size, 1)});
      DebugTypes[Start] = std::move(DebugTy);
    }
  auto Raw = [&](int64_t Begin, int64_t End) {
    return llvm::any_of(RawObjects, [&](const auto &Object) {
      return Object.first < End && Begin < Object.second;
    });
  };
  // The storage spans [Low, High) in displacements.
  const int64_t Low = -FrameBaseOffset;
  const int64_t High = Low + static_cast<int64_t>(StorageSize);
  std::set<std::string> Names;
  auto Claim = [&](int64_t Disp, TypeRef Type, uint64_t Size) {
    std::string Name;
    if (const auto Slot = FrameSlotNamesBeforeStorage.find(Disp);
        Slot != FrameSlotNamesBeforeStorage.end())
      Name = Slot->second;
    else if (DebugTypes.count(Disp))
      Name = debugNameForDisplacement(Func, Disp);
    if (Name.empty() || Names.count(Name))
      Name = frameSlotName(Disp);
    if (!Names.insert(Name).second)
      return;
    FrameRecordMembers[Disp] = {Name, std::move(Type), Size};
  };
  // Whether a member of \p Record's own type can stand at \p Disp.
  const auto HoldsRecord = [&](int64_t Disp, const TypeRef &Record,
                               int64_t End) {
    return isCDisplayFrameRecord(Record) &&
           Record->Size <= static_cast<uint64_t>(End - Disp) &&
           definesRecord(Record) &&
           (FrameBaseOffset + Disp) % cDisplayFrameRecordAlignment(Record) == 0;
  };
  for (const auto &[Begin, End] : RawObjects) {
    const TypeRef &Type = DebugTypes[Begin];
    if (Begin < Low || End > High || !Type->Size ||
        (Splits && RunHolding(Begin, End) == Runs.end()) ||
        (!FrameRecordMembers.empty() &&
         Begin < FrameRecordMembers.rbegin()->first +
                     static_cast<int64_t>(
                         FrameRecordMembers.rbegin()->second.Size)))
      continue;
    Claim(Begin, HoldsRecord(Begin, Type, End) ? Type : nullptr, Type->Size);
  }
  // Members from the accesses, in address order. A scalar member holds the
  // widest accesses where they start and cover the others, which view its
  // bytes; accesses that straddle each other share one byte array.
  for (auto It = Accesses.begin(); It != Accesses.end();) {
    const int64_t Disp = It->first;
    int64_t End = Disp;
    const auto Group = It;
    auto Next = It;
    for (; Next != Accesses.end() && Next->first < std::max(End, Disp + 1);
         ++Next)
      for (const Access &A : Next->second)
        End = std::max(End, Next->first + static_cast<int64_t>(A.Size));
    const std::vector<Access> &AtStart = It->second;
    It = Next;
    if (Disp < Low || End > High || Raw(Disp, End))
      continue;
    TypeRef Type;
    const uint64_t Size = static_cast<uint64_t>(End - Disp);
    std::vector<const Access *> Widest;
    for (const Access &A : AtStart)
      if (A.Size == Size)
        Widest.push_back(&A);
    const bool Aligned =
        ScalarWidth(Size) &&
        (FrameBaseOffset + Disp) % static_cast<int64_t>(Size) == 0;
    if (!Widest.empty() && Aligned &&
        llvm::all_of(Widest, [](const Access *A) { return A->Scalar; })) {
      // Of the kind the widest plain accesses agree on. A write converts its
      // value to the member's type as C does, and a read of the other
      // signedness converts the member, so the reads choose the signedness.
      // An ordered access keeps its own path to the bytes an integer names.
      std::vector<TypeRef> Plain, PlainReads;
      for (const Access *A : Widest)
        if (A->Plain) {
          Plain.push_back(A->Type);
          if (A->Read)
            PlainReads.push_back(A->Type);
        }
      const std::vector<TypeRef> &Choosing =
          PlainReads.empty() ? Plain : PlainReads;
      Type = Choosing.empty() ? NdType::makeInt(Size, /*S=*/false)
                              : Choosing.front();
      const bool OneKind = llvm::all_of(
          Plain, [&](const TypeRef &T) { return T->Kind == Type->Kind; });
      if (!OneKind || !llvm::all_of(Choosing, [&](const TypeRef &T) {
            return T->IsSigned == Type->IsSigned;
          }))
        Type = NdType::makeInt(Size,
                               /*S=*/OneKind && Type->Kind == NdTypeKind::Int &&
                                   llvm::all_of(Choosing, [](const TypeRef &T) {
                                     return T->IsSigned;
                                   }));
    }
    // The rest of a scalar the function reads a part of is its own.
    if (const auto Debug = DebugTypes.find(Disp);
        Debug != DebugTypes.end() && Debug->second->Size != Size) {
      const uint64_t Whole = Debug->second->Size;
      const int64_t Past = Disp + static_cast<int64_t>(Whole);
      Type = nullptr;
      if (Whole > Size && ScalarWidth(Whole) && Past <= High &&
          (Next == Accesses.end() || Next->first >= Past) && !Raw(Disp, Past) &&
          (!Splits || RunHolding(Disp, Past) != Runs.end()) &&
          (FrameBaseOffset + Disp) % static_cast<int64_t>(Whole) == 0) {
        Claim(Disp, NdType::makeInt(static_cast<uint16_t>(Whole), /*S=*/false),
              Whole);
        continue;
      }
    }
    // A slot whose address goes only to calls that store a record's pointer
    // there, as getaddrinfo's `struct addrinfo **res` does, and which the
    // function itself only reads whole, holds that pointer: `addrinfo *`.
    // A slot reused for anything else keeps its integer.
    if (const auto Out = OutPointers.find(Disp);
        Out != OutPointers.end() && Wide && Size == 8 && Type &&
        Type->Kind == NdTypeKind::Int && std::next(Group) == Next &&
        !DebugTypes.count(Disp) && AddressUses[Disp] == Out->second.size() &&
        !(Opts.FrameVariables && Opts.FrameVariables->count(Disp)) &&
        llvm::all_of(
            AtStart,
            [](const Access &A) { return A.Size == 8 && A.Plain && A.Read; }) &&
        llvm::all_of(Out->second, [&](const TypeRef &Pointer) {
          return Pointer && spellsRecordPointer(Pointer) &&
                 Pointer->Pointee->SourceName ==
                     Out->second.front()->Pointee->SourceName;
        })) {
      Type = Out->second.front();
      if (!definesRecord(Type->Pointee))
        wantRecord(Type->Pointee);
    }
    Claim(Disp, std::move(Type), Size);
  }
  // A frame address the function takes outside every member names a byte
  // array that runs to the next member, access or address.
  std::set<int64_t> Bounds;
  for (const auto &Entry : Accesses)
    Bounds.insert(Entry.first);
  for (int64_t Disp : Addresses)
    Bounds.insert(Disp);
  for (const auto &Entry : FrameRecordMembers)
    Bounds.insert(Entry.first);
  for (int64_t Disp : Addresses) {
    const auto Run = RunHolding(Disp, Disp + 1);
    if (Splits ? Run == Runs.end() : (Disp == 0 || Disp < Low || Disp >= High))
      continue;
    if (frameRecordMemberHolding(Disp, 1) || Raw(Disp, Disp + 1))
      continue;
    const auto Following = Bounds.upper_bound(Disp);
    const int64_t Limit = Splits ? Run->End : High;
    const int64_t End =
        Following == Bounds.end() ? Limit : std::min(Limit, *Following);
    if (End <= Disp || Raw(Disp, End))
      continue;
    if (const auto Debug = DebugTypes.find(Disp); Debug != DebugTypes.end()) {
      const uint64_t Whole = Debug->second->Size;
      if (Whole && Whole <= static_cast<uint64_t>(End - Disp))
        Claim(Disp,
              ScalarWidth(Whole) &&
                      (FrameBaseOffset + Disp) % static_cast<int64_t>(Whole) ==
                          0
                  ? NdType::makeInt(static_cast<uint16_t>(Whole), /*S=*/false)
                  : nullptr,
              Whole);
      continue;
    }
    TypeRef Record;
    if (const auto Slot = FrameStorageSlots.find(Disp);
        Slot != FrameStorageSlots.end()) {
      Record =
          (Slot->second.CallType ? Slot->second.CallType : Slot->second.Type);
      if (!HoldsRecord(Disp, Record, End))
        Record.reset();
    }
    // This changes only the declaration of the exact same bytes. A call's
    // pointee type grants no escape, lifetime or dead-store permission.
    const uint64_t Bytes = Record ? Record->Size : End - Disp;
    Claim(Disp, std::move(Record), Bytes);
  }
  // The rest of what a call fills or copies belongs to an object as well.
  for (const auto &[Begin, End] : Transfers)
    for (int64_t Disp = std::max(Begin, Low), Last = std::min(End, High);
         Disp < Last;) {
      if (const auto *Held = frameRecordMemberHolding(Disp, 1)) {
        Disp = Held->first + static_cast<int64_t>(Held->second.Size);
        continue;
      }
      const auto Following = FrameRecordMembers.upper_bound(Disp);
      const int64_t Rest = Following == FrameRecordMembers.end()
                               ? Last
                               : std::min(Last, Following->first);
      if (Splits && RunHolding(Disp, Rest) == Runs.end())
        break;
      Claim(Disp, nullptr, static_cast<uint64_t>(Rest - Disp));
      Disp = Rest;
    }
  if (!Splits)
    return;
  // An address leads to its object's end, unless all it is for is what a call
  // fills or copies.
  for (const int64_t Disp : Addresses) {
    const auto Counted = llvm::count_if(
        Transfers, [&](const auto &Bytes) { return Bytes.first == Disp; });
    if (AddressUses[Disp] != static_cast<unsigned>(Counted))
      FrameReachedBytes.add(Disp, RunOfAddress(Disp)->End);
  }
  // A mask or an index can lead to an address as aligned as the stack from
  // one that is not.
  std::vector<bool> Handed(Runs.size(), Regions->ReturnsAgain),
      FullyAligned(Runs.size(),
                   Indexed || Regions->Indexed || Regions->ByNumber);
  const auto IsFullyAligned = [&](int64_t Disp) {
    return (FrameBaseOffset + Disp) %
               static_cast<int64_t>(kSyntheticStackAlignment) ==
           0;
  };
  for (const int64_t Disp : Addresses) {
    const size_t Run = RunOfAddress(Disp) - Runs.begin();
    Handed[Run] = true;
    if (IsFullyAligned(Disp))
      FullyAligned[Run] = true;
  }
  // A number that leads to memory is the address its byte has here.
  if (Regions->ByNumber)
    for (const int64_t Disp : Numbers)
      if (const auto Run = RunOfAddress(Disp); Run != Runs.end()) {
        Handed[Run - Runs.begin()] = true;
        FrameReachedBytes.add(Disp, Run->End);
      }
  for (const int64_t Disp : AlignedAddresses)
    if (const auto Run = RunOfAddress(Disp); Run != Runs.end())
      FullyAligned[Run - Runs.begin()] = true;
  for (const auto &[Disp, List] : Accesses)
    for (const Access &A : List) {
      const size_t Run =
          RunHolding(Disp, Disp + static_cast<int64_t>(A.Size)) - Runs.begin();
      // Bytes no member holds are read by their place in the storage.
      if (!frameRecordMemberHolding(Disp, A.Size)) {
        Handed[Run] = true;
        FrameReadBytes.add(Disp, Disp + static_cast<int64_t>(A.Size));
      }
      if (A.Size >= kSyntheticStackAlignment && IsFullyAligned(Disp))
        FullyAligned[Run] = true;
    }
  // The type of a member can ask for as much, whichever of its bytes the
  // accesses take: an x87 number is read by its ten bytes.
  for (const auto &[Disp, Member] : FrameRecordMembers)
    if (Member.Type && Member.Size >= kSyntheticStackAlignment &&
        IsFullyAligned(Disp))
      if (const auto Run = RunHolding(Disp, Disp + 1); Run != Runs.end())
        FullyAligned[Run - Runs.begin()] = true;
  std::vector<uint64_t> Alignments;
  for (size_t Run = 0; Run < Runs.size(); ++Run)
    Alignments.push_back(Handed[Run]
                             ? frameRegionAlignment(Runs[Run], FrameBaseOffset,
                                                    FullyAligned[Run])
                             : 0);
  // The stack's alignment tells the lowest bits of an address, whatever the
  // size of its object.
  for (const auto &[Disp, Alignment] : Told)
    if (const auto At = RunOfAddress(Disp); At != Runs.end()) {
      const size_t Run = At - Runs.begin();
      Alignments[Run] =
          std::max({Alignments[Run], Alignment,
                    frameRegionAlignment(Runs[Run], FrameBaseOffset,
                                         FullyAligned[Run])});
    }
  splitFrameStorage(Runs, Alignments, FrameBaseOffset,
                    !Numbers.empty() || !LowBits.empty());
}

const std::pair<const int64_t, HighCWriter::FrameRecordMember> *
HighCWriter::frameRecordMemberHolding(int64_t Disp, uint64_t Size) const {
  auto It = FrameRecordMembers.upper_bound(Disp);
  if (It == FrameRecordMembers.begin())
    return nullptr;
  --It;
  if (Disp + static_cast<int64_t>(std::max<uint64_t>(Size, 1)) >
      It->first + static_cast<int64_t>(It->second.Size))
    return nullptr;
  return &*It;
}

bool HighCWriter::frameRecordScalar(const TypeRef &T) const {
  return isPlainInteger(T) || isPlainFloat(T) || frameRecordWideInteger(T);
}

bool HighCWriter::frameRecordWideInteger(const TypeRef &T) const {
  // A 16-byte integer is a C scalar on the 64-bit targets that have one.
  return T && T->Kind == NdTypeKind::Int && !T->IsEnum && T->Size == 16 &&
         getTargetRegInfo(Opts.TheArch).PointerSize == 8;
}

bool HighCWriter::frameRecordInteger(const TypeRef &T) const {
  return isPlainInteger(T) || frameRecordWideInteger(T);
}

std::optional<std::string>
HighCWriter::frameRecordLvalue(int64_t Disp, const TypeRef &Ty) const {
  if (!frameRecordScalar(Ty))
    return std::nullopt;
  const auto *Held = frameRecordMemberHolding(Disp, Ty->Size);
  if (!Held)
    return std::nullopt;
  const FrameRecordMember &Member = Held->second;
  // The member itself where its type holds the value unconverted.
  if (Held->first == Disp && Member.Type && Member.Size == Ty->Size &&
      ((frameRecordInteger(Member.Type) && frameRecordInteger(Ty)) ||
       (isPlainFloat(Member.Type) && isPlainFloat(Ty))))
    return frameMemberName(Member);
  // Otherwise a view of its bytes, spelled as every other scalar access is:
  // the same bytes at the same address on either byte order.
  if (!UnalignedTypesWritten)
    return std::nullopt;
  const std::string Alias =
      c_memory::alias(memoryTypeName(Ty), Opts.ScalarPointers);
  if (Alias.empty())
    return std::nullopt;
  return "*(" + Alias + " *)" + frameRecordPointer(Disp);
}

const HighCWriter::FrameRecordMember *
HighCWriter::statedFrameRecordMember(const HighExpr &Addr,
                                     uint16_t AccessSize) const {
  const auto Disp = certifiedFrameStorageDisplacement(Addr);
  if (!Disp)
    return nullptr;
  const auto It = FrameRecordMembers.find(*Disp);
  if (It == FrameRecordMembers.end() || !It->second.Type ||
      It->second.Type->Kind != NdTypeKind::Ptr ||
      (AccessSize && AccessSize != It->second.Size))
    return nullptr;
  return &It->second;
}

TypeRef HighCWriter::outParameterRecordPointer(const HighExpr &Call,
                                               size_t Index) const {
  // `T **`, a pointer to a named record's pointer, which the callee stores.
  auto FromFS = [&](const FunctionSym &FS) -> TypeRef {
    const TypeRef Parameter = (expectedDebugCallArgType(FS, Index, &Call));
    if (!Parameter || Parameter->Kind != NdTypeKind::Ptr)
      return nullptr;
    const TypeRef Pointer = Parameter->Pointee;
    if (!Pointer || Pointer->Kind != NdTypeKind::Ptr || !Pointer->Pointee ||
        Pointer->Pointee->Kind != NdTypeKind::Struct ||
        Pointer->Pointee->IsEnum || Pointer->Pointee->SourceName.empty())
      return nullptr;
    return Pointer;
  };
  if (auto FS = debugFunctionCalled(Call))
    if (TypeRef Pointer = FromFS(*FS))
      return Pointer;
  if (auto FS = debugCallee(Call))
    if (TypeRef Pointer = FromFS(*FS))
      return Pointer;
  if (const auto It = DebugExternSigs.find(callIdentifier(Call));
      It != DebugExternSigs.end())
    return FromFS(It->second);
  return nullptr;
}

std::string HighCWriter::frameRecordPointer(int64_t Disp) const {
  const auto *Held = frameRecordMemberHolding(Disp, 1);
  const auto Offset =
      IndirectFrameRecord ? std::nullopt : frameStorageOffset(Disp);
  const auto InStorage = [&] {
    return "((uint8_t *)&" + kFrameStorageName.str() + " + " +
           std::to_string(*Offset) + ")";
  };
  if (!Held)
    // A storage that leaves bytes out keeps no distance from the entry stack
    // pointer: a byte of it has its place there.
    return CompactStorage && Offset ? InStorage() : frameStorageAddress(Disp);
  // The transfer belongs to the enclosing record, not its first scalar.
  // Taking the address of that subobject would advertise a short buffer.
  if (Offset)
    if (const auto It = FrameStorageSlots.find(Disp);
        It != FrameStorageSlots.end() &&
        It->second.BorrowedBytes > Held->second.Size)
      return InStorage();
  const std::string Name = frameMemberName(Held->second);
  const int64_t Within = Disp - Held->first;
  if (!Within)
    return "&" + Name;
  if (!Held->second.Type)
    return "&" + Name + "[" + std::to_string(Within) + "]";
  return "((uint8_t *)&" + Name + " + " + std::to_string(Within) + ")";
}

std::string HighCWriter::frameRecordAddress(int64_t Disp) const {
  const std::string Pointer = frameRecordPointer(Disp);
  if (!llvm::StringRef(Pointer).starts_with("&") &&
      !llvm::StringRef(Pointer).starts_with("((uint8_t *)&"))
    return Pointer;
  return "(uintptr_t)" + Pointer;
}

std::string HighCWriter::frameStorageView(int64_t Disp, const TypeRef &Ty,
                                          int64_t RegionBytes) const {
  // A byte region the member is exactly.
  if (RegionBytes > 0) {
    if (const auto Member = FrameRecordMembers.find(Disp);
        Member != FrameRecordMembers.end() && !Member->second.Type &&
        Member->second.Size == static_cast<uint64_t>(RegionBytes))
      return frameMemberName(Member->second);
    return "(*(uint8_t (*)[" + std::to_string(RegionBytes) + "])" +
           frameRecordPointer(Disp) + ")";
  }
  // The record the member is.
  if (Ty && Ty->Kind == NdTypeKind::Struct && !Ty->SourceName.empty())
    if (const auto Member = FrameRecordMembers.find(Disp);
        Member != FrameRecordMembers.end() && Member->second.Type &&
        Member->second.Type->Kind == NdTypeKind::Struct &&
        Member->second.Type->SourceName == Ty->SourceName)
      return frameMemberName(Member->second);
  // A scalar the member holds with its own type, or a view of the bytes of
  // that type. A member of the other signedness is no lvalue of this one.
  if (auto Text = frameRecordLvalue(Disp, Ty)) {
    if (llvm::StringRef(*Text).starts_with("*("))
      return "(" + *Text + ")";
    if (frameRecordMemberHolding(Disp, Ty->Size)->second.Type->IsSigned ==
        Ty->IsSigned)
      return *Text;
  }
  return "(*(" + declarationToC(Ty, "*") + ")" + frameRecordPointer(Disp) + ")";
}

std::string HighCWriter::frameAddressText(const HighExpr &E, int64_t Disp) {
  // A va_start forwarder's va_list is C's own: its address is the list.
  if (const HighFunc::VaStartForwarder *Va = currentVaStart();
      Va && Disp == Va->VaList)
    return typedText(E, "(uintptr_t)" + VaListName, sizeof(uint64_t),
                     /*Signed=*/false);
  // The rebuilt storage has the host's pointer width, which a 64-bit
  // target's source is compiled with: a frame address is a uint64_t already.
  std::string Text = frameRecordAddress(Disp);
  if (getTargetRegInfo(Opts.TheArch).PointerSize == sizeof(uint64_t))
    return typedText(E, std::move(Text), sizeof(uint64_t), /*Signed=*/false);
  return Text;
}

std::optional<std::string> HighCWriter::frameRecordBytes(const HighExpr &Addr,
                                                         uint64_t Size) const {
  if (FrameRecordMembers.empty())
    return std::nullopt;
  const auto Disp = certifiedFrameStorageDisplacement(Addr);
  if (!Disp || !frameRecordMemberHolding(*Disp, Size))
    return std::nullopt;
  return frameRecordPointer(*Disp);
}

TypeRef HighCWriter::frameRecordCarrier(const TypeRef &Ty) const {
  if (frameRecordScalar(Ty))
    return Ty;
  // A pointer of the host's width is the bits of an unsigned integer of that
  // width, which a 64-bit target's pointers have.
  if (Ty && Ty->Kind == NdTypeKind::Ptr && Ty->Size == sizeof(uint64_t) &&
      getTargetRegInfo(Opts.TheArch).PointerSize == sizeof(uint64_t))
    return NdType::makeInt(sizeof(uint64_t), /*S=*/false);
  return nullptr;
}

std::string HighCWriter::frameRecordStored(const TypeRef &Ty,
                                           std::string Value) const {
  if (!Ty || Ty->Kind != NdTypeKind::Ptr || c_memory::integerConversion(Value))
    return Value;
  return "(uintptr_t)" + c_memory::castOperand(Value);
}

std::optional<std::string>
HighCWriter::frameRecordRead(int64_t Disp, const TypeRef &Ty) const {
  const TypeRef Carrier = frameRecordCarrier(Ty);
  if (!Carrier)
    return std::nullopt;
  auto Text = frameRecordRvalue(Disp, Carrier);
  if (!Text || Carrier == Ty)
    return Text;
  // The pointer the member's bits are.
  const bool Postfix = llvm::all_of(
      *Text, [](char C) { return llvm::isAlnum(C) || C == '_' || C == '.'; });
  return "(" + typeToC(Ty) + ")" +
         (Postfix ? *Text : c_memory::castOperand(*Text));
}

std::optional<std::string>
HighCWriter::frameRecordMember(const HighExpr &Addr, const TypeRef &Ty) const {
  if (FrameRecordMembers.empty())
    return std::nullopt;
  const auto Disp = certifiedFrameStorageDisplacement(Addr);
  const TypeRef Carrier = frameRecordCarrier(Ty);
  if (!Disp || !Carrier)
    return std::nullopt;
  return frameRecordLvalue(*Disp, Carrier);
}

std::optional<std::string>
HighCWriter::frameRecordMemberValue(const HighExpr &Addr,
                                    const TypeRef &Ty) const {
  if (FrameRecordMembers.empty())
    return std::nullopt;
  const auto Disp = certifiedFrameStorageDisplacement(Addr);
  if (!Disp)
    return std::nullopt;
  return frameRecordRead(*Disp, Ty);
}

std::optional<std::string>
HighCWriter::frameRecordRvalue(int64_t Disp, const TypeRef &Ty) const {
  auto Text = frameRecordLvalue(Disp, Ty);
  if (!Text)
    return std::nullopt;
  // A view reads as a parenthesized access does, `(*(uint32_t *)p)`.
  if (llvm::StringRef(*Text).starts_with("*("))
    return "(" + *Text + ")";
  // A read of the whole member converts it to the signedness the read has.
  const TypeRef &Type = frameRecordMemberHolding(Disp, Ty->Size)->second.Type;
  if (frameRecordInteger(Type) && Type->IsSigned != Ty->IsSigned)
    return "((" + typeToC(Ty) + ")" + *Text + ")";
  return Text;
}

bool printsIntegerArithmetic(const HighExpr &E) {
  if (E.Kind == ExprKind::UnaryOp)
    return E.Op == NdOp::INT_NEGATE || E.Op == NdOp::INT_NOT;
  if (E.Kind != ExprKind::BinOp)
    return false;
  switch (E.Op) {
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
    return true;
  default:
    return false;
  }
}

bool printsTruthValue(const HighExpr &E) {
  if (E.Kind == ExprKind::UnaryOp)
    return E.Op == NdOp::BOOL_NOT;
  if (E.Kind != ExprKind::BinOp)
    return false;
  switch (E.Op) {
  case NdOp::INT_EQUAL:
  case NdOp::INT_NOTEQUAL:
  case NdOp::INT_LESS:
  case NdOp::INT_LESSEQUAL:
  case NdOp::INT_SLESS:
  case NdOp::INT_SLESSEQUAL:
  case NdOp::BOOL_AND:
  case NdOp::BOOL_OR:
  case NdOp::INT_CARRY:
  case NdOp::INT_SOVF:
  case NdOp::INT_SBOR:
    return true;
  default:
    return false;
  }
}

std::optional<std::pair<uint16_t, bool>>
HighCWriter::printedIntegerType(const HighExpr &E) const {
  const auto It = PrintedIntegerTypes.find(&E);
  if (It == PrintedIntegerTypes.end())
    return std::nullopt;
  return It->second;
}

std::string HighCWriter::typedText(const HighExpr &E, std::string Text,
                                   uint16_t Width, bool Signed) {
  if (Width == 1 || Width == 2 || Width == 4 || Width == 8)
    PrintedIntegerTypes[&E] = {Width, Signed};
  return Text;
}

// In a single ELF function the integer registers may also carry
// floating values. Keep scalar views usable without the unit's
// fallback definition of __builtin_bit_cast in GNU C.
static bool localScalarViews(const HighCWriter &W) {
  return W.CurrentFunc && !W.Opts.WholeProgram &&
         W.Opts.Format == BinaryFormat::ELF &&
         (W.Opts.TheArch == Arch::ARM || W.Opts.TheArch == Arch::X64);
}

std::string HighCWriter::signedCarrierResult(const HighExpr &E,
                                             std::string Value, int ValuePrec,
                                             uint16_t Size) {
  // Arithmetic already wrapped in the unsigned carrier, including the
  // truncation after promotion for narrow operands. Conversion to the
  // exact signed width preserves those bits on two's complement targets.
  // This also holds for 128 bits, outside the printed-value analysis
  // below, which handles at most 64.
  const bool Word =
      E.Type && E.Type->Size == Size && E.Type->IsSigned &&
      (isPlainInteger(E.Type) ||
       (Size == 16 && E.Type->Kind == NdTypeKind::Int && !E.Type->IsEnum));
  std::string Text =
      Word ? "(" + typeToC(E.Type) + ")(" + Value + ")"
           : "__builtin_bit_cast(" + typeToC(E.Type) + ", " + Value + ")";
  UnsignedCarrierTexts[&E] = {std::move(Value), ValuePrec};
  if (!isPlainInteger(E.Type))
    return Text;
  return typedText(E, std::move(Text), Size, true);
}

std::optional<std::string>
HighCWriter::unsignedCarrierText(const HighExpr &E, int ParentPrec) const {
  const auto It = UnsignedCarrierTexts.find(&E);
  if (It == UnsignedCarrierTexts.end())
    return std::nullopt;
  const auto &[Text, Prec] = It->second;
  return Prec <= ParentPrec ? "(" + Text + ")" : Text;
}

const HighExpr &HighCWriter::lowBytesSource(const HighExpr &E,
                                            uint16_t Width) const {
  const HighExpr *Cur = &E;
  for (unsigned Peel = 0; Peel < limits::kMaxIntegerViewUnwrapDepth; ++Peel) {
    if (const HighExpr *Read = forwardedRead(*Cur);
        Read && isPlainInteger(Read->Type) && isPlainInteger(Cur->Type) &&
        Read->Type->Size == Cur->Type->Size && Read->Type->Size >= Width) {
      Cur = Read;
      continue;
    }
    const bool Extension =
        Cur->Kind == ExprKind::UnaryOp &&
        (Cur->Op == NdOp::INT_ZEXT || Cur->Op == NdOp::INT_SEXT);
    const bool LowPart = Cur->Kind == ExprKind::BinOp &&
                         Cur->Op == NdOp::SUBBYTES &&
                         Cur->Operands.size() == 2 && Cur->Operands[1] &&
                         Cur->Operands[1]->Kind == ExprKind::Const &&
                         Cur->Operands[1]->ConstVal == 0;
    if ((Cur->Kind != ExprKind::Cast && Cur->Kind != ExprKind::BitCast &&
         !Extension && !LowPart) ||
        Cur->Operands.empty() || !Cur->Operands[0] || typedCallResult(Cur))
      break;
    const HighExpr &Source = *Cur->Operands[0];
    const TypeRef &To =
        Cur->Kind == ExprKind::Cast && Cur->CastTo ? Cur->CastTo : Cur->Type;
    // A conversion to at least Width bytes keeps the low Width bytes of its
    // source; an extension supplies the bytes above its source itself.
    if (!isPlainInteger(To) || !isPlainInteger(Source.Type) ||
        To->Size < Width || Source.Type->Size < Width ||
        Source.Kind == ExprKind::Call)
      break;
    Cur = &Source;
  }
  return *Cur;
}

ExprPtr HighCWriter::integerCallCapture(const ExprPtr &Value,
                                        const TypeRef &To) const {
  if (!isPlainInteger(To) || !isPlainInteger(Value->Type) ||
      (To->Size == Value->Type->Size && To->IsSigned == Value->Type->IsSigned))
    return {};
  const HighExpr *Call = peelIntegerViewOps(Value.get());
  if (Call->Kind != ExprKind::Call)
    return {};
  auto Cast = std::make_shared<HighExpr>();
  Cast->Kind = ExprKind::Cast;
  Cast->Type = Cast->CastTo = To;
  Cast->Operands.push_back(Value);
  return Cast;
}

bool HighCWriter::integerText(const HighExpr &E, llvm::StringRef Text) const {
  if (printedIntegerType(E))
    return true;
  std::string Storage;
  Text = plainText(Text, Storage);
  if (E.Kind == ExprKind::Const) {
    llvm::StringRef Digits = Text;
    Digits.consume_front("-");
    const bool Hex = Digits.consume_front("0x");
    return !Digits.empty() && llvm::all_of(Digits, [Hex](char C) {
      return Hex ? llvm::isHexDigit(C) : llvm::isDigit(C);
    });
  }
  // The integer aliases of a memory access.
  if (E.Kind == ExprKind::Load)
    return c_memory::integerAccess(Text);
  return false;
}

std::string HighCWriter::integerReadText(const HighExpr &E, unsigned Bytes,
                                         int ParentPrec) {
  if (!ReadingDeferredPayload && !DeferredPartialWidths.empty() && Bytes &&
      E.Type && E.Type->Kind == NdTypeKind::Int &&
      (E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi)) {
    const std::string Raw = varName(E.Var);
    const std::string Name = copyForwardName(Raw);
    if (DeferredPartialWidths.count(Name))
      return unknownVarUse(E, Name, Raw, Bytes);
  }
  std::string Text = exprStr(E, ParentPrec);
  // A machine word can name a field's address in C. Select its low
  // bytes from the address as an integer, including in an implicit
  // conversion to a narrower result.
  const uint16_t PointerBytes = pointerBytes(Opts.TheArch);
  if (Bytes && Bytes < PointerBytes) {
    std::string Storage;
    const llvm::StringRef Plain = plainText(Text, Storage);
    if (Plain.starts_with("&") ||
        (readsMemberLast(Plain) && printsPointer(E, Text)))
      return typedText(E, "(uintptr_t)" + castOperandText(std::move(Text)),
                       PointerBytes, false);
  }
  return Text;
}

std::string HighCWriter::booleanText(const HighExpr &E, int ParentPrec) {
  const uint16_t Bytes =
      E.Type && (isPlainInteger(E.Type) || E.Type->Kind == NdTypeKind::Ptr)
          ? E.Type->Size
          : 0;
  if (Bytes <= 1)
    return exprStr(E, ParentPrec);
  ExprPtr Value = std::make_shared<HighExpr>(E);
  if (Bytes <= sizeof(uint64_t) && isPlainInteger(E.Type))
    Value = projectHighIntegerBits(Value, 0xFF);
  if (!valueFitsInBytes(*Value, 1)) {
    std::string Text = exprStr(*Value, ParentPrec);
    // A call, or the local that took its result, is a boolean of C already.
    if (const auto Printed = printedIntegerType(*Value);
        Printed && Printed->first == 1)
      return Text;
    if (const auto *Result = declaredResultText(*Value);
        Result && Result->second->Size == 1)
      return Result->first;
    Value = HighExpr::makeBinop(NdOp::SUBBYTES, Value,
                                HighExpr::makeConst(0, E.Type->Size));
    Value->Type = NdType::makeInt(1, false);
  }
  return exprStr(*Value, ParentPrec);
}

std::string HighCWriter::integerView(const HighExpr &E, const TypeRef &To,
                                     int ParentPrec) {
  const uint16_t Width = To->Size;
  const bool Signed = To->IsSigned;
  if (isBooleanType(To))
    return "(" + typeToC(To) + ")" +
           castOperandText(booleanText(E, ParentPrec));
  if (isPlainInteger(E.Type) && Width && Width < E.Type->Size && Width < 8) {
    auto Original = std::make_shared<HighExpr>(E);
    auto Projected =
        projectHighIntegerBits(Original, (uint64_t{1} << (Width * 8)) - 1);
    if (Projected != Original)
      return integerView(*Projected, To, ParentPrec);
  }
  const HighExpr *Source = &lowBytesSource(E, Width);
  std::string Text = integerReadText(*Source, Width, ParentPrec);
  if (Source != &E && !integerText(*Source, Text)) {
    Source = &E;
    Text = exprStr(E, ParentPrec);
  }
  if (const auto Printed = printedIntegerType(*Source);
      Printed && Printed->first == Width && Printed->second == Signed)
    return Text;
  if (const auto Wider = WiderMemberTexts.find(Source);
      Wider != WiderMemberTexts.end() && Width <= Source->Type->Size)
    return "(" + typeToC(To) + ")" + castOperandText(Wider->second);
  if (const auto *Result = declaredResultText(*Source);
      Result && Width <= Result->second->Size) {
    if (Width == Result->second->Size && Signed == Result->second->IsSigned)
      return Result->first;
    return "(" + typeToC(To) + ")" + Result->first;
  }
  // The unsigned carrier under a signed result has the same low bytes.
  if (Source->Type && Width <= Source->Type->Size)
    if (auto Carrier = unsignedCarrierText(*Source, ParentPrec)) {
      if (!Signed && Width == Source->Type->Size)
        return *Carrier;
      return "(" + typeToC(To) + ")" + castOperandText(std::move(*Carrier));
    }
  // A recovered local can be declared as a pointer even when its low
  // bytes are read as an integer. Narrow the address, not the C pointer.
  if (Width < pointerBytes(Opts.TheArch) && isBarePointerName(*Source, Text))
    return throughAddressInteger(To, Text);
  return "(" + typeToC(To) + ")" + castOperandText(std::move(Text));
}

const std::pair<std::string, TypeRef> *
HighCWriter::declaredResultText(const HighExpr &E) const {
  const HighExpr *Cur = &E;
  for (unsigned Depth = 0; Depth < limits::kMaxIntegerViewUnwrapDepth;
       ++Depth) {
    if (Cur->Kind != ExprKind::Var && Cur->Kind != ExprKind::Phi) {
      const auto Known = DeclaredResultTexts.find(Cur);
      return Known == DeclaredResultTexts.end() ? nullptr : &Known->second;
    }
    const auto Shown = ValueForward.find(copyForwardName(varName(Cur->Var)));
    if (Shown == ValueForward.end() || !Shown->second)
      return nullptr;
    Cur = Shown->second;
  }
  return nullptr;
}

std::optional<std::string>
HighCWriter::implicitIntegerConversion(const HighExpr &E, const TypeRef &To) {
  if (!isPlainInteger(To))
    return std::nullopt;
  if (isBooleanType(To))
    return booleanText(E);
  const uint16_t Width = To->Size;
  if (isPlainInteger(E.Type) && Width && Width < E.Type->Size && Width < 8) {
    auto Original = std::make_shared<HighExpr>(E);
    auto Projected =
        projectHighIntegerBits(Original, (uint64_t{1} << (Width * 8)) - 1);
    if (Projected != Original)
      return integerView(*Projected, To, 0);
  }
  const HighExpr &Source = lowBytesSource(E, Width);
  // A literal is spelled as the value it converts to.
  if (Source.Kind == ExprKind::Const && isPlainInteger(Source.Type)) {
    std::string Storage;
    if (plainText(exprStr(Source), Storage) !=
        constStr(Source.ConstVal, Source.Type))
      return std::nullopt;
    const unsigned Bits = Source.Type->Size * 8;
    uint64_t Value = Source.ConstVal;
    if (Bits < 64) {
      const uint64_t Mask = (uint64_t{1} << Bits) - 1;
      Value &= Mask;
      if (Source.Type->IsSigned && (Value >> (Bits - 1)))
        Value |= ~Mask;
    }
    return constStr(Value, To);
  }
  // Converting a narrower integer to To is its zero or sign extension.
  if (Source.Kind == ExprKind::UnaryOp &&
      (Source.Op == NdOp::INT_ZEXT || Source.Op == NdOp::INT_SEXT) &&
      !typedCallResult(&Source) && isPlainInteger(Source.Type) &&
      Source.Type->Size >= Width && !Source.Operands.empty() &&
      Source.Operands[0] && Source.Operands[0]->Kind != ExprKind::Const &&
      isPlainInteger(Source.Operands[0]->Type) &&
      Source.Operands[0]->Type->Size < Width)
    return integerView(*Source.Operands[0],
                       NdType::makeInt(Source.Operands[0]->Type->Size,
                                       Source.Op == NdOp::INT_SEXT),
                       0);
  std::string Text = integerReadText(Source, Width, 0);
  if (!integerText(Source, Text))
    return std::nullopt;
  // A conditional move can select a full register before a byte store.
  // Express the destination conversion on the selected value.
  if (Source.Kind == ExprKind::BinOp && Source.Op == NdOp::SELECT &&
      isPlainInteger(Source.Type) && Width <= Source.Type->Size &&
      (Width < Source.Type->Size || To->IsSigned != Source.Type->IsSigned))
    return "(" + typeToC(To) + ")" + castOperandText(std::move(Text));
  if (const auto *Result = declaredResultText(Source);
      Result && Width <= Result->second->Size)
    return Result->first;
  // C's conversion reads the carrier under a signed result just the same,
  // unless it widens.
  if (Source.Type && Width <= Source.Type->Size)
    if (auto Carrier = unsignedCarrierText(Source, 0))
      return *Carrier;
  return Text;
}

std::string HighCWriter::observedObjectText(const TypeRef &Type,
                                            const HighExpr &Address,
                                            bool Write) {
  const std::string Name = typeToC(Type);
  const std::string Qualifiers = Write ? "volatile" : "const volatile";
  auto Text = memoryAddress(Address);
  if (Opts.EmitComments && Opts.Image && Type &&
      Address.Kind == ExprKind::Const)
    if (const auto Reg =
            Opts.Image->deviceRegisterName(Address.ConstVal, Type->Size);
        !Reg.empty())
      Text += " /* " + Reg.str() + " */";
  if (Type && c_memory::assumesAlignment(Type->Size))
    return c_memory::packedObject(Name, Qualifiers,
                                  "(uintptr_t)(" + Text + ")");
  // Before a pointer type the qualifiers would be those of its pointee.
  const bool Pointer = Type && Type->Kind == NdTypeKind::Ptr;
  return "*(" + (Pointer ? Name + " " + Qualifiers : Qualifiers + " " + Name) +
         " *)(uintptr_t)(" + Text + ")";
}

std::string HighCWriter::storedValueText(const HighExpr &Value,
                                         const TypeRef &To,
                                         NdMemoryOrdering Ordering) {
  // An integer slot takes a string's address as the integer it is.
  const bool Literal = Value.Kind == ExprKind::Const && To &&
                       To->Kind == NdTypeKind::Int &&
                       LiteralAddressOperands.insert(&Value).second;
  const auto Unmark = llvm::make_scope_exit([&] {
    if (Literal)
      LiteralAddressOperands.erase(&Value);
  });
  // A plain store converts the value to the memory's type like an
  // assignment does: an integer slot takes a pointer as the address it is.
  if (Ordering == NdMemoryOrdering::None && To && To->Kind == NdTypeKind::Int &&
      !To->IsEnum) {
    if (printedPointerType(Value))
      return "(" + typeToC(To) + ")(uintptr_t)(" + exprStr(Value) + ")";
    // A local the output declares a pointer, printed by its name, as one a
    // typed member's load assigns: i386's outgoing argument slots hold it.
    if (const HighExpr *Inner = peelIntegerViewOps(&Value);
        Inner && (Inner->Kind == ExprKind::Var || Inner->Kind == ExprKind::Phi))
      if (const std::string Text = exprStr(Value);
          isBarePointerName(*Inner, Text))
        return "(" + typeToC(To) + ")(uintptr_t)(" + Text + ")";
    // Or a value forwarded from a typed record's pointer member or from a
    // pointer object (`*(uint32_t *)slot = funcs->opaque`), printed only
    // then: printing has effects, such as the temporaries a copy takes.
    if (printedPointerSource(Value))
      if (const std::string Text = exprStr(Value); printsPointer(Value, Text))
        return "(" + typeToC(To) + ")(uintptr_t)(" + Text + ")";
    // Or the address of a typed record's member (`&s->bl_tree[18]`).
    if (const HighExpr *Inner = peelIntegerViewOps(&Value);
        Inner && Inner->Kind == ExprKind::BinOp &&
        (typedMemberAddress(*Inner) ||
         declaredElement(*Inner, /*AccessSize=*/0, NdAccessClass::Unknown)))
      return "(" + typeToC(To) + ")(uintptr_t)(" + exprStr(Value) + ")";
    // Or that address behind the name of a local that stands for it, or an
    // element of an array of pointers.
    if (const HighExpr *Shown = forwardedExpr(&Value);
        Shown && Shown->Type &&
        Shown->Type->Size == pointerBytes(Opts.TheArch) &&
        (Shown->Kind == ExprKind::Load || Shown->Kind == ExprKind::BinOp))
      if (const std::string Text = exprStr(Value);
          Shown->Kind == ExprKind::Load
              ? printsPointerElement(Value, Text)
              : llvm::StringRef(Text).starts_with("&"))
        return "(" + typeToC(To) + ")(uintptr_t)(" + Text + ")";
  }
  if (Ordering == NdMemoryOrdering::None && Value.Type &&
      Value.Type->Kind == NdTypeKind::Int)
    if (auto Converted = implicitIntegerConversion(Value, To))
      return *Converted;
  return exprStr(Value);
}

std::string HighCWriter::renderUnaryOp(const HighExpr &E, int ParentPrec) {
  if (E.Operands.empty())
    return "/* bad unary */";
  // An integer operator, `~` or a negation, takes a string's address as the
  // integer it is.
  const HighExpr *Only = E.Operands[0].get();
  const bool Literal = Only && Only->Kind == ExprKind::Const && E.Type &&
                       E.Type->Kind == NdTypeKind::Int && !E.Type->IsEnum &&
                       LiteralAddressOperands.insert(Only).second;
  const auto Unmark = llvm::make_scope_exit([&] {
    if (Literal)
      LiteralAddressOperands.erase(Only);
  });
  // So does `~` an operand that prints as a pointer, an object the unit
  // declares one: C complements no pointer (IntegerViewOperands).
  const bool IntegerView =
      Only && (E.Op == NdOp::INT_NOT || E.Op == NdOp::INT_NEGATE) &&
      IntegerViewOperands.insert(Only).second;
  const auto UnmarkView = llvm::make_scope_exit([&] {
    if (IntegerView)
      IntegerViewOperands.erase(Only);
  });

  switch (E.Op) {
  case NdOp::INT_NOT:
  case NdOp::INT_NEGATE:
    // C promotes byte/word complements to int. Keep the machine result width
    // even when it is subsequently widened or substituted for a stored value.
    if (E.Type && E.Type->Kind == NdTypeKind::Int &&
        (E.Type->Size == 1 || E.Type->Size == 2))
      return "((" + typeToC(E.Type) + ")(~" + exprStr(*E.Operands[0], 99) +
             "))";
    // Past eight bytes C complements an operand in its own narrower type;
    // the machine complements every byte of the result.
    if (E.Type && E.Type->Kind == NdTypeKind::Int && E.Type->Size > 8)
      return "~(" + typeToC(E.Type) + ")" + exprStr(*E.Operands[0], 99);
    return "~" + exprStr(*E.Operands[0], 99);
  case NdOp::INT_NEG2: {
    // Reuse the integer subtraction rule for -x, including signed-minimum
    // wrapping and narrow promotions. Concatenating '-' with a negative
    // constant would also accidentally spell C's decrement token.
    auto Negation = HighExpr::makeBinop(
        NdOp::INT_SUB, HighExpr::makeConst(0, E.Type ? E.Type->Size : 8),
        E.Operands[0]);
    Negation->Type = E.Type;
    return renderBinOp(*Negation, ParentPrec);
  }
  case NdOp::BOOL_NOT: {
    const HighExpr *Inner = truthTestedValue(E.Operands[0].get());
    auto IsZero = [&](const ExprPtr &Op) {
      const HighExpr *Cur = unwrapIntegerView(Op.get());
      return Cur && Cur->Kind == ExprKind::Const && Cur->ConstVal == 0;
    };
    // `Sz` is the width the test reads, whatever the variable it views: a
    // 64-bit `test rax, rax` is not `(int32_t)rax > 0`.
    auto PrintGtZero = [&](const ExprPtr &X, uint16_t Sz) {
      const HighExpr *Print = comparisonOperand(*X);
      // What the text certainly prints as decides over the IR's type: a call
      // has its declared type, not the carrier's, and a declared local can read
      // in the other signedness.
      TypeRef Printed = Print->Type;
      const HighExpr *Call = typedCallResult(Print);
      if (Call) {
        TypeRef Ret = knownCallReturnType(*Call);
        if (!Ret)
          Ret = Call->Type;
        if (Ret && Ret->Kind == NdTypeKind::Int && Ret->Size == Sz)
          Print = Call;
        Printed = Ret;
      }
      bool SignedAtWidth = Printed && Printed->Kind == NdTypeKind::Int &&
                           Printed->Size == Sz && Printed->IsSigned;
      std::string LHS;
      if (!Call || SignedAtWidth)
        LHS = exprStr(*Print, 7);
      if (!Call) {
        if (const auto Certain = printedIntegerType(*Print))
          SignedAtWidth = Certain->first == Sz && Certain->second;
        else if (const auto *Shown = forwardedExpr(Print);
                 Shown && (Shown->Kind == ExprKind::Var ||
                           Shown->Kind == ExprKind::Phi)) {
          // An integer view of a pointer parameter prints as uintptr_t.
          // Its unsigned comparison would admit negative error pointers.
          if (const TypeRef T = declaredParamType(Shown->Var))
            SignedAtWidth =
                T->Kind == NdTypeKind::Int && T->Size == Sz && T->IsSigned;
        }
      }
      if (!SignedAtWidth)
        LHS = "(" + typeToC(NdType::makeInt(Sz, true)) + ")" +
              exprStr(*Print, 99);
      std::string Result = LHS + " > 0";
      if (ParentPrec >= 7)
        Result = "(" + Result + ")";
      return Result;
    };
    if (Inner && Inner->Kind == ExprKind::BinOp &&
        Inner->Op == NdOp::INT_SLESSEQUAL && Inner->Operands.size() == 2 &&
        IsZero(Inner->Operands[1]) && Inner->Operands[0])
      if (const uint16_t Bytes =
              zeroTestBytes(*Inner->Operands[0], *Inner->Operands[1]))
        return PrintGtZero(Inner->Operands[0], Bytes);
    if (Inner)
      return invertedTruthValue(*Inner, E, ParentPrec);
    return "!" + exprStr(*E.Operands[0], 99);
  }
  case NdOp::INT_ZEXT: {
    if (const HighExpr *Call = typedCallResult(&E)) {
      TypeRef Printed =
          Call->SourceCallHint ? Call->Type : knownCallReturnType(*Call);
      if (!Printed)
        Printed = Call->Type;
      if (Printed && Printed->Kind == NdTypeKind::Int && !Printed->IsSigned &&
          !E.Operands.empty() && E.Operands[0] && E.Operands[0]->Type &&
          Printed->Size == E.Operands[0]->Type->Size)
        return exprStr(*Call, ParentPrec);
    }
    auto &Inner = *E.Operands[0];
    // A literal printed negative would convert by sign extension; it takes
    // the unsigned view below instead.
    if (Inner.Kind == ExprKind::Const) {
      std::string Literal = exprStr(Inner, ParentPrec);
      if (!llvm::StringRef(Literal).ltrim('(').starts_with("-"))
        return Literal;
    }
    if (Inner.Type && E.Type && Inner.Type->Size == E.Type->Size)
      return exprStr(Inner, ParentPrec);
    if (isPlainInteger(E.Type) && printsTruthValue(Inner))
      return typedText(E, "(" + typeToC(E.Type) + ")" + exprStr(Inner, 99),
                       E.Type->Size, E.Type->IsSigned);
    // Zero extension converts the source's unsigned view.
    if (isPlainInteger(Inner.Type) && isPlainInteger(E.Type))
      return typedText(
          E,
          "(" + typeToC(E.Type) + ")" +
              integerView(Inner, NdType::makeInt(Inner.Type->Size, false), 99),
          E.Type->Size, E.Type->IsSigned);
    if (Inner.Type)
      return "(" + typeToC(E.Type) + ")(" +
             typeToC(NdType::makeInt(Inner.Type->Size, false)) + ")" +
             exprStr(Inner, 99);
    return "(" + typeToC(E.Type) + ")" + exprStr(Inner, 99);
  }
  case NdOp::INT_SEXT: {
    if (const HighExpr *Call = typedCallResult(&E)) {
      TypeRef Printed =
          Call->SourceCallHint ? Call->Type : knownCallReturnType(*Call);
      if (!Printed)
        Printed = Call->Type;
      if (Printed && Printed->Kind == NdTypeKind::Int && Printed->IsSigned &&
          !E.Operands.empty() && E.Operands[0] && E.Operands[0]->Type &&
          Printed->Size == E.Operands[0]->Type->Size)
        return exprStr(*Call, ParentPrec);
    }
    auto &Inner = *E.Operands[0];
    if (Inner.Type && E.Type && Inner.Type->Size == E.Type->Size)
      return exprStr(Inner, ParentPrec);
    if (isPlainInteger(E.Type) && printsTruthValue(Inner))
      return typedText(E, "(" + typeToC(E.Type) + ")" + exprStr(Inner, 99),
                       E.Type->Size, E.Type->IsSigned);
    // Sign extension converts the source's signed view.
    if (isPlainInteger(Inner.Type) && isPlainInteger(E.Type))
      return typedText(
          E,
          "(" + typeToC(E.Type) + ")" +
              integerView(Inner, NdType::makeInt(Inner.Type->Size, true), 99),
          E.Type->Size, E.Type->IsSigned);
    return "(" + typeToC(E.Type) + ")(" +
           (Inner.Type ? typeToC(NdType::makeInt(Inner.Type->Size, true))
                       : "int32_t") +
           ")" + exprStr(Inner, 99);
  }
  case NdOp::FLOAT_TRUNC:
  case NdOp::FLOAT_FLOAT2INT:
  case NdOp::FLOAT_FLOAT2UINT: {
    const auto Shape = floatToIntegerConversion(E);
    if (!Shape)
      throw std::runtime_error("missing HighC float conversion shape");
    auto It = FloatToIntegerHelpers.find(Shape->key());
    if (It == FloatToIntegerHelpers.end())
      throw std::runtime_error("HighC float conversion was not collected");
    std::string Call = It->second + "(" + exprStr(*E.Operands[0]) + ")";
    // The helper already returned the exact unsigned carrier.
    if (E.Type->IsSigned && isPlainInteger(E.Type) && localScalarViews(*this))
      return "(" + typeToC(E.Type) + ")" + Call;
    return E.Type->IsSigned
               ? "__builtin_bit_cast(" + typeToC(E.Type) + ", " + Call + ")"
               : Call;
  }
  case NdOp::POPCOUNT:
  case NdOp::LZCOUNT: {
    // The machine counts in the operand's own width; C's builtins count in
    // unsigned int or unsigned long long.  The operand converts to that
    // type through its unsigned view, so no sign extension adds ones, and
    // a narrower operand's extra leading zeros are taken off.
    const HighExpr &Operand = *E.Operands[0];
    const uint16_t Bytes = countedBytes(Operand, Opts.TheArch);
    const unsigned Bits = countedBits(Bytes);
    const unsigned Width = Bytes * 8u;
    if (!Bits)
      throw std::runtime_error("HighC cannot count the bits of a " +
                               std::to_string(Width) + "-bit value");
    const std::string Value =
        integerView(Operand, NdType::makeInt(Bytes, false), 0);
    std::string Text;
    if (E.Op == NdOp::POPCOUNT)
      Text = (Bits == 32 ? "__builtin_popcount(" : "__builtin_popcountll(") +
             Value + ")";
    else {
      const auto Helper = LeadingZeroHelpers.find(Bits);
      if (Helper == LeadingZeroHelpers.end() || Helper->second.empty())
        throw std::runtime_error("HighC leading-zero count was not collected");
      Text = Helper->second + "(" + Value + ")";
      if (Width < Bits)
        Text = "(" + Text + " - " + std::to_string(Bits - Width) + ")";
    }
    return typedText(E, std::move(Text), sizeof(int32_t), true);
  }
  case NdOp::FLOAT_NEG:
    return "-" + floatOperandStr(*E.Operands[0], 99);
  case NdOp::FLOAT_ABS:
  case NdOp::FLOAT_SQRT:
  case NdOp::FLOAT_CEIL:
  case NdOp::FLOAT_FLOOR:
  case NdOp::FLOAT_ROUND:
  case NdOp::FLOAT_ROUNDEVEN: {
    // A `long double` computes through the `l` builtins; the x87 rounds and
    // takes roots with its own instructions, which no C library need link.
    const bool Extended = isX87Value(*E.Operands[0]);
    if (const auto Helper = x87HelperFor(E))
      return useX87Helper(*Helper) + "(" + exprStr(*E.Operands[0]) + ")";
    // Ties go to even whatever the rounding mode, as x87's FRNDINT, which
    // rounds as its control word says, does not.
    const bool Single = E.Operands[0]->Type &&
                        E.Operands[0]->Type->Kind == NdTypeKind::Float &&
                        E.Operands[0]->Type->Size == 4;
    if (E.Op == NdOp::FLOAT_ROUNDEVEN && !Extended && E.Operands[0]->Type)
      if (const auto It = RoundEvenHelpers.find(E.Operands[0]->Type->Size * 8);
          It != RoundEvenHelpers.end())
        return It->second + "(" + exprStr(*E.Operands[0]) + ")";
    const char *Name = E.Op == NdOp::FLOAT_ABS     ? "__builtin_fabs"
                       : E.Op == NdOp::FLOAT_SQRT  ? "__builtin_sqrt"
                       : E.Op == NdOp::FLOAT_CEIL  ? "__builtin_ceil"
                       : E.Op == NdOp::FLOAT_FLOOR ? "__builtin_floor"
                       : E.Op == NdOp::FLOAT_ROUND ? "__builtin_round"
                                                   : "__builtin_nearbyint";
    // A float's own: the double's would take the expression around it to
    // double, rounding its result once more.
    return std::string(Name) +
           (Extended ? "l("
            : Single ? "f("
                     : "(") +
           exprStr(*E.Operands[0]) + ")";
  }
  case NdOp::FLOAT_ISNAN:
    return "__builtin_isnan(" + exprStr(*E.Operands[0]) + ")";
  case NdOp::FLOAT_INT2FLOAT:
  case NdOp::FLOAT_UINT2FLOAT: {
    // The conversion reads its operand as a signed or an unsigned integer of
    // its width, whatever C type the operand's text has: `(float)(x ^ 9)` of
    // an unsigned x converts an unsigned value.
    const HighExpr &Source = *E.Operands[0];
    if (isPlainInteger(Source.Type)) {
      const bool Signed = E.Op == NdOp::FLOAT_INT2FLOAT;
      const uint16_t Width = Source.Type->Size;
      return "(" + typeToC(E.Type) + ")" +
             (declaredLocalInteger(Source, Width, Signed)
                  ? exprStr(Source, 99)
                  : castOperandText(integerView(
                        Source, NdType::makeInt(Width, Signed), 99)));
    }
    return "(" + typeToC(E.Type) + ")" + exprStr(Source, 99);
  }
  case NdOp::FLOAT_FLOAT2FLOAT:
    if (const auto Helper = x87HelperFor(E))
      return useX87Helper(*Helper) + "(" + exprStr(*E.Operands[0]) + ")";
    if (const auto Literal = widenedConstantText(E))
      return *Literal;
    return "(" + typeToC(E.Type) + ")" + exprStr(*E.Operands[0], 99);
  default:
    return "/* unary " + std::to_string(static_cast<int>(E.Op)) + " */ " +
           exprStr(*E.Operands[0]);
  }
}

bool HighCWriter::isX87Value(const HighExpr &E) {
  return E.Type && E.Type->Kind == NdTypeKind::Float && E.Type->Size == 10;
}

std::optional<X87CHelper> HighCWriter::x87HelperFor(const HighExpr &E) const {
  if (E.Kind == ExprKind::UnaryOp && E.Op == NdOp::FLOAT_FLOAT2FLOAT &&
      E.Type && E.Operands.size() == 1 && E.Operands[0] && E.Operands[0]->Type)
    return x87PrecisionConversionHelper(Opts.TheArch, E.Operands[0]->Type->Size,
                                        E.Type->Size);
  // The control word the function reads before setting it is the unit's.
  if (E.Kind == ExprKind::Var && E.Var.SSAVer == 0 &&
      isX87ControlWord(Opts.TheArch, E.Var))
    return X87CHelper::ControlWord;
  if (E.Kind == ExprKind::UnaryOp &&
      (E.Op == NdOp::FLOAT_ROUNDEVEN || E.Op == NdOp::FLOAT_SQRT) &&
      !E.Operands.empty() && E.Operands[0] && isX87Value(*E.Operands[0]))
    return E.Op == NdOp::FLOAT_SQRT ? X87CHelper::Fsqrt : X87CHelper::Frndint;
  if (E.Kind != ExprKind::Call)
    return std::nullopt;
  if (x87ValueInfo(E.IntrinsicId) &&
      !x87ValueShapeIsValid(x87ValueHighShape(E, Opts.TheArch)))
    llvm::report_fatal_error("invalid HighC x87 scalar value/status contract");
  if (E.IntrinsicId == Intrinsic::X87Fprem ||
      E.IntrinsicId == Intrinsic::X87Fprem1)
    return X87CHelper::Fprem;
  if (E.IntrinsicId == Intrinsic::X87ReadStatus ||
      isX87GuardedValueIntrinsic(E.IntrinsicId))
    return X87CHelper::Status;
  return x87ValueHelper(E.IntrinsicId);
}

std::string HighCWriter::useX87Helper(X87CHelper Helper) const {
  if (!X87Helpers.count(Helper))
    throw std::runtime_error("HighC x87 helper was not collected");
  return x87CHelperName(Helper);
}

/// A callee whose name renders to the identifier of a different function
/// defined in this unit gets its own identifier: bound to that definition,
/// the call would run the wrong code (`SMKM_STORE_MGR<...>::SmPageRead` and
/// `SmPageRead` are both `SmPageRead`).
std::string HighCWriter::callIdentifier(const HighExpr &E) const {
  // Of the call, an answer reads only its address, its target and whether
  // it is indirect (resolvedCallTarget, importSlotIdentifier), and its
  // argument count. A call with no address or to an intrinsic takes the
  // name of its target as it is.
  if (!CallIdentifiers || !E.CallAddr || E.CallAddr == InvalidVA ||
      E.IntrinsicId != Intrinsic::None)
    return computeCallIdentifier(E);
  auto &Answers = (*CallIdentifiers)[E.CallAddr];
  for (const CallIdentifierAnswer &Each : Answers)
    if (Each.Indirect == E.IsIndirectCall &&
        Each.Arguments == E.Operands.size() && Each.Target == E.CallTarget)
      return Each.Identifier;
  std::string Identifier = computeCallIdentifier(E);
  Answers.push_back(
      {E.IsIndirectCall, E.Operands.size(), E.CallTarget, Identifier});
  return Identifier;
}

std::string HighCWriter::computeCallIdentifier(const HighExpr &E) const {
  std::string Name = functionIdentifier(resolvedCallTarget(E));
  if (!E.CallAddr || E.CallAddr == InvalidVA ||
      E.IntrinsicId != Intrinsic::None)
    return Name;
  auto It = DefinedFunctionsByIdentifier.find(Name);
  if (It == DefinedFunctionsByIdentifier.end() || !It->second ||
      !It->second->Entry)
    return Name;
  if (It->second->Entry == E.CallAddr) {
    // A variadic import's stub (`fprintf: jmp [__imp_fprintf]`) has no C
    // signature that passes `...` on, so its definition takes none of the
    // call's arguments; the call goes through the slot it jumps through.
    if (isVariadicImportStub(*It->second))
      if (std::string Slot = importSlotIdentifier(E); !Slot.empty()) {
        auto Declared = ExternalFunctionIdentifiers.find(Slot);
        return Declared == ExternalFunctionIdentifiers.end() ? Slot
                                                             : Declared->second;
      }
    // The routine takes the call's arguments as its header declares them;
    // a call the stub's recovered signature gave fewer stays the stub's.
    if (std::string Routine = headerRoutineOfStub(*It->second);
        !Routine.empty()) {
      const size_t Arguments = E.Operands.size();
      const libc::LibCVariant Variant = Opts.libcVariant();
      if (Dbg)
        if (const auto Prototype = Dbg->resolvePrototype(Routine))
          if (const auto Layout = libc::recordCallArguments(
                  *Prototype, Opts.TheArch, Opts.Format, Variant))
            return Arguments == Layout->Positions ? Routine : Name;
      if (const unsigned Fixed = libc::varArgFixedCount(Routine, Variant))
        return Arguments >= Fixed ? Routine : Name;
      if (const auto Arity = libc::libcArity(
              Routine, Variant, getTargetRegInfo(Opts.TheArch).PointerSize);
          Arity &&
          Arguments == static_cast<size_t>(Arity->IntArgs + Arity->FpArgs))
        return Routine;
    }
    return Name;
  }
  // A thunk named like the import it jumps to (`calloc: jmp [__imp_calloc]`)
  // calls through the import's slot, as IDA prints it, by the identifier its
  // declaration holds.
  if (std::string Slot = importSlotIdentifier(E); !Slot.empty()) {
    auto Declared = ExternalFunctionIdentifiers.find(Slot);
    return Declared == ExternalFunctionIdentifiers.end() ? Slot
                                                         : Declared->second;
  }
  // The function this unit defines at the address, under the identifier its
  // definition took: a second static `helper` is `helper_2`.
  if (auto At = DefinedFunctionsByAddress.find(E.CallAddr);
      At != DefinedFunctionsByAddress.end() && At->second &&
      !isVariadicImportStub(*At->second))
    return functionIdentifier(*At->second);
  return Name + "_" + llvm::utohexstr(E.CallAddr);
}

std::string HighCWriter::headerRoutineOfStub(const HighFunc &Func) const {
  // A stub of a name of its own, as a MinGW `fputs_thunk: jmp [__imp_fputs]`
  // is, is called by that name.
  if (!Opts.Image || !Func.Entry || !HeaderRoutineCopies.count(&Func))
    return {};
  const Import *Imp = Opts.Image->findImportStubAt(Func.Entry);
  if (!Imp || Imp->Name.empty())
    return {};
  const std::string Routine =
      cNameOfSymbol(symbolOfImportName(Imp->Name, Opts.Format, Opts.TheArch),
                    Opts.Format, Opts.TheArch)
          .str();
  const auto Identifier = FunctionIdentifiers.find(&Func);
  // A routine the user declares is called as the user declares it.  The
  // stub copies the routine by the same rule that made it step aside from
  // the routine's name: a C library's routine, or one a C library's headers
  // declare at the stub (glibc's `__isoc23_sscanf`) whose name C can call
  // as it is.  Darwin's `fdopendir$INODE64` is spelled another way.
  if (!(copiesHeaderRoutine(Routine, Opts.Format) ||
        (libraryDeclaresDefinition(Func) &&
         canonicalizeCProjectionIdentifier(Routine) == Routine)) ||
      userDeclaresCallee(Routine) || Identifier == FunctionIdentifiers.end() ||
      Identifier->second == Routine)
    return {};
  return Routine;
}

bool HighCWriter::libraryDeclaresDefinition(const HighFunc &Func) const {
  if (!Dbg || !Func.Entry)
    return false;
  const std::optional<FunctionSym> Declared = debugFunction(Func);
  return Declared && Declared->PrototypeFromCLibrary;
}

bool HighCWriter::isVariadicImportStub(const HighFunc &Func) const {
  return Opts.Image &&
         !c_stub::variadicImportOfStub(*Opts.Image, Func.Entry).empty();
}

const HighFunc *
HighCWriter::variadicOwnRoutineOfStub(const HighFunc &Func) const {
  if (!Opts.Image || !Func.Entry)
    return nullptr;
  const Import *Imp = Opts.Image->findImportStubAt(Func.Entry);
  const std::optional<va_t> Routine =
      Imp ? ownRoutineOfImport(*Opts.Image, *Imp) : std::nullopt;
  if (!Routine || *Routine == Func.Entry)
    return nullptr;
  const auto It = DefinedFunctionsByAddress.find(*Routine);
  return It != DefinedFunctionsByAddress.end() && It->second &&
                 It->second->IsVariadic
             ? It->second
             : nullptr;
}

const HighFunc *HighCWriter::calledDefinition(const HighExpr &E) const {
  if (E.IntrinsicId != Intrinsic::None)
    return nullptr;
  auto It = DefinedFuncs.find(E.CallTarget);
  const HighFunc *ByName =
      E.CallTarget.empty() || It == DefinedFuncs.end() ? nullptr : It->second;
  if (!ByName && (E.IsIndirectCall || !E.CallAddr || E.CallAddr == InvalidVA ||
                  !DefinedFunctionsByAddress.count(E.CallAddr)))
    return nullptr;
  const std::string Identifier = callIdentifier(E);
  if (ByName && functionIdentifier(*ByName) == Identifier)
    return ByName;
  // A direct call may still have an automatic name or none when the image
  // names its definition. As with two static functions of one name, use
  // the definition only when both the printed identifier and entry agree.
  const auto Named = DefinedFunctionsByIdentifier.find(Identifier);
  return Named != DefinedFunctionsByIdentifier.end() && Named->second &&
                 Named->second->Entry && Named->second->Entry == E.CallAddr
             ? Named->second
             : nullptr;
}

bool HighCWriter::vaStartUnknownOperand(const HighExpr *Op) const {
  for (unsigned Depth = 0;
       Op && Depth <
                 ::neverd::limits::backend::
                     kHighCExprWriterHighCWriterVaStartUnknownOperandDepthLimit;
       ++Depth) {
    if (isUnknownCallOperand(Op))
      return true;
    const bool LowBytes = Op->Kind == ExprKind::BinOp &&
                          Op->Op == NdOp::SUBBYTES &&
                          Op->Operands.size() == 2 && Op->Operands[1] &&
                          Op->Operands[1]->Kind == ExprKind::Const &&
                          Op->Operands[1]->ConstVal == 0;
    if (!LowBytes &&
        !((Op->Kind == ExprKind::Cast || Op->Kind == ExprKind::BitCast ||
           (Op->Kind == ExprKind::UnaryOp && Op->Op == NdOp::INT_ZEXT)) &&
          Op->Operands.size() == 1))
      return false;
    Op = Op->Operands[0].get();
  }
  return false;
}

std::vector<size_t>
HighCWriter::vaStartCallOperands(const HighExpr &E, const HighFunc &Callee,
                                 const HighFunc::VaStartForwarder &Va,
                                 bool Printed) const {
  const size_t Count = std::min(E.Operands.size(), Callee.Params.size());
  const auto &TRI = getTargetRegInfo(Opts.TheArch);
  std::vector<size_t> Named, Integers, Vectors, Stack;
  for (size_t I = 0; I < Count; ++I) {
    const uint64_t Register = Callee.Params[I].RegOff;
    if (I < Va.NamedParams)
      Named.push_back(I);
    else if (Register == kNoParamReg)
      Stack.push_back(I);
    else if (TRI.isFPArgReg(Register, Opts.Format))
      Vectors.push_back(I);
    else
      Integers.push_back(I);
  }
  std::vector<size_t> Indices = std::move(Named);
  if (!Printed) {
    llvm::append_range(Indices, Integers);
    llvm::append_range(Indices, Vectors);
    llvm::append_range(Indices, Stack);
    return Indices;
  }
  // A register the call never set past the last it set carries no argument.
  const auto Trim = [&](std::vector<size_t> &Kind) {
    while (!Kind.empty() &&
           vaStartUnknownOperand(E.Operands[Kind.back()].get()))
      Kind.pop_back();
  };
  const size_t IntegerSlots = Integers.size(), VectorSlots = Vectors.size();
  // Nor does one past the count the call loads (AL): call recovery keeps
  // its place, zero, only for a callee whose parameters take each in turn.
  if (E.VariadicVectorCount >= 0 &&
      Vectors.size() > static_cast<size_t>(E.VariadicVectorCount))
    Vectors.resize(static_cast<size_t>(E.VariadicVectorCount));
  Trim(Integers);
  Trim(Vectors);
  // A scalar argument goes on the stack only once its kind's registers are
  // all taken, the integer ones perhaps by the named parameters: what lies
  // at the stack pointer otherwise is the caller's own.
  const bool IntegersTaken = Integers.size() == IntegerSlots;
  const bool VectorsTaken = VectorSlots && Vectors.size() == VectorSlots;
  if (!IntegersTaken && !VectorsTaken)
    Stack.clear();
  Trim(Stack);
  llvm::append_range(Indices, Integers);
  llvm::append_range(Indices, Vectors);
  llvm::append_range(Indices, Stack);
  return Indices;
}

std::vector<size_t> HighCWriter::printedCallOperands(const HighExpr &E) const {
  const HighFunc *Defined = calledDefinition(E);
  if (!Defined || Defined->SourceTypeHint ||
      ParamIndicesInProgress.count(Defined))
    return {};
  if (const HighFunc::VaStartForwarder *Va = vaStartForwarder(*Defined))
    return vaStartCallOperands(E, *Defined, *Va, /*Printed=*/false);
  // A call passes the declared parameters the definition prints after its
  // HighIR ones (unreadDeclaredParams) in the slots that follow theirs.
  if (Defined->UsesNativeVariadicStack &&
      E.Operands.size() >= Defined->Params.size()) {
    auto Indices = emittedParamIndices(*Defined);
    for (size_t I = Defined->Params.size(); I < E.Operands.size(); ++I)
      Indices.push_back(I);
    return Indices;
  }
  const size_t Unread = unreadDeclaredParams(*Defined).size();
  if (Unread && E.Operands.size() == Defined->Params.size() + Unread) {
    std::vector<size_t> Indices = emittedParamIndices(*Defined);
    for (size_t K = 0; K < Unread; ++K)
      Indices.push_back(Defined->Params.size() + K);
    return Indices;
  }
  if (E.Operands.size() != Defined->Params.size())
    return {};
  return emittedParamIndices(*Defined);
}

std::string HighCWriter::importSlotIdentifier(const HighExpr &E) const {
  if (!Opts.Image || !E.CallAddr)
    return {};
  auto [Known, Fresh] = ImportSlotIdentifierAt.try_emplace(E.CallAddr);
  if (!Fresh)
    return Known->second;
  std::string &Answer = Known->second;
  // The call goes through an import's slot, or to a stub that jumps through
  // it, which the linker names on formats that name slots.
  const Import *Imp = Opts.Image->findImportAt(E.CallAddr);
  const llvm::StringRef Prefix = importSlotPrefix(Opts.Format);
  if (!Imp || !Imp->IATAddr || Imp->Name.empty() || Prefix.empty())
    return {};
  // The image's own symbol for the slot names it as the program linked it:
  // MinGW binds msvcrt's `__getmainargs` to `__imp____msvcrt_getmainargs`,
  // and its `__imp____getmainargs` points to its own wrapper.  Otherwise the
  // slot is the prefix and the import's symbol, `__imp_calloc` or
  // `__imp___initterm` on 32-bit Windows, unless that names another object.
  // C spells it without the format's underscore.
  // The index the emitter prepared holds the symbols these scans find.
  std::string SlotSymbol;
  if (SharedNameIndex) {
    if (const auto At = SharedNameIndex->ImportSlotSymbols.find(Imp->IATAddr);
        At != SharedNameIndex->ImportSlotSymbols.end())
      for (const Symbol *Sym : At->second)
        if (llvm::StringRef(Sym->Name).starts_with(Prefix)) {
          SlotSymbol = Sym->Name;
          break;
        }
  } else {
    for (const Symbol &Sym : Opts.Image->Symbols)
      if (Sym.Addr == Imp->IATAddr &&
          llvm::StringRef(Sym.Name).starts_with(Prefix)) {
        SlotSymbol = Sym.Name;
        break;
      }
  }
  std::string Link;
  if (SlotSymbol.empty()) {
    SlotSymbol =
        (Prefix + symbolOfImportName(Imp->Name, Opts.Format, Opts.TheArch))
            .str();
    if (auto Bytes = c_library::win32ImportBytes(*Opts.Image, *Imp, Dbg))
      Link = SlotSymbol + "@" + std::to_string(*Bytes);
    // Another object can own either the plain name or the decorated
    // symbol that this declaration would actually link against.
    auto Taken = [&](const std::string &Name) {
      const Symbol *Other = nullptr;
      if (!SharedNameIndex)
        Other = Opts.Image->findSymbol(Name);
      else if (const auto Named = SharedNameIndex->ImportSlotNamed.find(Name);
               Named != SharedNameIndex->ImportSlotNamed.end())
        Other = Named->second;
      return Other && Other->Addr != Imp->IATAddr;
    };
    if (Taken(SlotSymbol) || (!Link.empty() && Taken(Link)))
      return {};
  } else if (stdcallArgumentBytes(SlotSymbol, Opts.Format, Opts.TheArch))
    Link = SlotSymbol;
  std::string Identifier =
      cNameOfSymbol(SlotSymbol, Opts.Format, Opts.TheArch).str();
  for (char &Ch : Identifier)
    if (!isCProjectionIdentifierByte(static_cast<unsigned char>(Ch)))
      Ch = '_';
  if (Opts.TheArch == Arch::X86 && Opts.Format == BinaryFormat::COFF) {
    const auto [At, Added] = StdcallSlotSymbols.try_emplace(Identifier, Link);
    if (!Added && At->second != Link)
      At->second.clear();
  }
  Answer = Identifier;
  return Identifier;
}

std::string HighCWriter::importDataSlotIdentifier(va_t Addr) const {
  if (!Opts.Image)
    return {};
  const Import *Imp = Opts.Image->findImportAt(Addr);
  if (!Imp || Imp->IATAddr != Addr)
    return {};
  HighExpr Slot;
  Slot.CallAddr = Addr;
  return importSlotIdentifier(Slot);
}

std::optional<va_t> HighCWriter::importDataSlotRead(const HighExpr &Address,
                                                    uint16_t Size) const {
  if (!Opts.Image || Size == 0)
    return std::nullopt;
  std::optional<va_t> Slot = constAddress(Address);
  if (!Slot) {
    const HighExpr *Pointer = unwrapIntegerView(&Address);
    if (Pointer && Pointer->Kind == ExprKind::Load &&
        Pointer->MemoryOrdering == NdMemoryOrdering::None &&
        Pointer->MemoryAddressSpace == NdMemoryAddressSpace::Default &&
        Pointer->Operands.size() == 1 && Pointer->Operands[0])
      if (const auto Holder = constAddress(*Pointer->Operands[0]))
        Slot = foldReadonlyScalar(*Holder, Size);
  }
  if (Slot)
    requireBoundImportMemory(*Slot, Size);
  if (Size != Opts.Image->getPointerSize() || !Slot ||
      importDataSlotIdentifier(*Slot).empty())
    return std::nullopt;
  return Slot;
}

void HighCWriter::requireBoundImportMemory(va_t Address, uint64_t Size) const {
  if (!Size || (!hasCompressedMIPSCode(Opts.Image->Mode)))
    return;
  // ELF imports have no C slot-name prefix. Reading even one byte of the
  // runtime slot can observe its encoding tag, absent from the file bytes.
  const auto &Slots = Opts.Image->ImportStorageSlots;
  const auto Next = Slots.lower_bound(Address);
  if ((Next != Slots.end() && Next->first - Address < Size) ||
      (Next != Slots.begin() &&
       Address - std::prev(Next)->first < Opts.Image->getPointerSize()))
    mips::requireNumericCodePointerSource(Opts.Image, InvalidVA);
}

const Symbol *HighCWriter::imageSymbolAt(va_t Addr) const {
  return SharedNameIndex ? SharedNameIndex->symbolAt(Addr)
                         : Opts.Image->findSymbolAt(Addr);
}

const std::string &HighCWriter::imageFunctionNameAt(va_t Addr) const {
  auto [It, Inserted] = ListedFunctionNames.try_emplace(Addr);
  if (Inserted)
    It->second = SharedNameIndex
                     ? SharedNameIndex->functionNameAt(*Opts.Image, Addr)
                     : Opts.Image->getFunctionNameAt(Addr);
  return It->second;
}

std::string HighCWriter::resolvedCallTarget(const HighExpr &E) const {
  auto &Resolved = ResolvedCallTargets[E.CallAddr];
  for (const ResolvedCallTarget &Each : Resolved)
    if (Each.Indirect == E.IsIndirectCall && Each.Target == E.CallTarget)
      return Each.Name;
  std::string Name = resolveCallTarget(E);
  if (Opts.Image && E.CallAddr && !E.IsIndirectCall &&
      E.IntrinsicId == Intrinsic::None &&
      !DefinedFunctionsByAddress.count(E.CallAddr))
    qualifyELFLinkName(ELFLinkOwners, *Opts.Image, E.CallAddr, Name);
  Resolved.push_back({E.IsIndirectCall, E.CallTarget, Name});
  return Name;
}

std::string HighCWriter::resolveCallTarget(const HighExpr &E) const {
  std::string Name = E.CallTarget;
  if (Name.empty() && E.CallAddr)
    Name = (kAutoFuncPrefix + llvm::utohexstr(E.CallAddr)).str();
  // Every name here is a symbol, but an import entry may name its function
  // by the C name (SymbolDecorations.def): spell that as the symbol it links
  // as, or the format's underscore would come off a C name (`_initterm`).
  auto Spelled = [&](std::string Symbol) {
    if (Opts.Image && E.CallAddr && Symbol == E.CallTarget)
      if (const Import *Imp = Opts.Image->findImportAt(E.CallAddr);
          Imp && Imp->Name == Symbol)
        return symbolOfImportName(Symbol, Opts.Format, Opts.TheArch);
    return Symbol;
  };
  auto imageFunctionName = [&](llvm::StringRef DebugName = {}) -> std::string {
    if (!Opts.Image || !E.CallAddr)
      return {};
    if (!Name.empty() && !isSynthesizedFuncName(Name) && Name != DebugName)
      return {};
    const std::string &FromImage = imageFunctionNameAt(E.CallAddr);
    if (FromImage.empty() || isSynthesizedFuncName(FromImage))
      return {};
    return FromImage;
  };
  if (!Dbg) {
    if (std::string FromImage = imageFunctionName(); !FromImage.empty())
      return FromImage;
    return Spelled(Name);
  }
  std::string DebugName;
  const bool OrdinalName = llvm::StringRef(Name).starts_with(kOrdinalPrefix);
  // jmp [IAT] / cleanup thunks keep the call-site VA, not the import slot.
  // resolveFunction(site) then names the enclosing pdata function. Look the
  // ordinal up on the image first.
  if (OrdinalName && Opts.Image) {
    va_t Slot = 0;
    if (E.CallAddr) {
      if (const Import *Imp = Opts.Image->findImportAt(E.CallAddr);
          Imp && Imp->IATAddr)
        Slot = Imp->IATAddr;
    }
    if (!Slot) {
      for (const Import &Imp : Opts.Image->Imports) {
        if (Imp.Name == Name && Imp.IATAddr) {
          Slot = Imp.IATAddr;
          break;
        }
      }
    }
    if (Slot) {
      if (auto Data = Dbg->resolveDataObject(Slot); Data && !Data->Name.empty())
        DebugName = Data->Name;
      else if (auto FS = Dbg->resolveFunction(Slot); FS && !FS->Name.empty())
        DebugName = FS->Name;
    }
  }
  if (DebugName.empty() && E.CallAddr) {
    if (auto FS = debugFunctionCalled(E); FS && !FS->Name.empty())
      DebugName = FS->Name;
    else if (auto Data = Dbg->resolveDataObject(E.CallAddr);
             Data && !Data->Name.empty())
      DebugName = Data->Name;
  }
  if (DebugName.empty()) {
    if (std::string FromImage = imageFunctionName(); !FromImage.empty())
      return FromImage;
    return Spelled(Name);
  }
  // DW_AT_name can be only a method's short name. A complete C++ symbol at
  // the exact address retains its class and overload, a Rust symbol its path
  // and hash (`cleanup` is `std::panicking::catch_unwind::cleanup`), and
  // either is the name a call links by. Do not replace a C routine's debug
  // name by an implementation-only veneer name, or overwrite an explicitly
  // renamed call.
  if (std::string FromImage = imageFunctionName(DebugName);
      !FromImage.empty() &&
      (!cxxSourceName(FromImage).empty() ||
       symbolScheme(FromImage) == SymbolScheme::RustLegacy ||
       symbolScheme(FromImage) == SymbolScheme::RustV0))
    return FromImage;
  // The debug information names static functions of several modules alike
  // (`helper`), and the image lists each by its own name (`helper_0`): a view
  // that defines none of them calls the one it is listed as.
  auto Listed = [&](std::string Symbol) {
    return Opts.Image && E.CallAddr
               ? Opts.Image->functionListName(E.CallAddr, Symbol)
               : Symbol;
  };
  if (Name.empty() || llvm::StringRef(Name).starts_with(kAutoFuncPrefix) ||
      OrdinalName || llvm::StringRef(Name).starts_with("__imp_") ||
      llvm::StringRef(Name).starts_with("_imp_"))
    return Listed(std::move(DebugName));
  return Listed(Spelled(Name));
}

bool HighCWriter::imageReconstructedStackMemory(const HighExpr &E) const {
  if (!Opts.Image || Opts.TheArch != Arch::AArch64 || E.Kind != ExprKind::Call)
    return false;
  if (isAArch64AddressMemoryIntrinsic(E.IntrinsicId) &&
      aarch64AddressMemoryHighShapeIsValid(E))
    return aarch64AddressMemoryInstruction(
               E.Operands[kAddressMemoryWordOperand]->ConstVal)
        ->stackBase();
  if (isAArch64WritebackMemoryIntrinsic(E.IntrinsicId) &&
      aarch64WritebackMemoryHighShapeIsValid(E))
    return aarch64WritebackMemoryInstruction(
               E.Operands[kWritebackWordOperand]->ConstVal)
        ->stackBase();
  return false;
}

std::string HighCWriter::reconstructedStackMemoryText(const HighExpr &E) const {
  const std::string Text =
      "(__builtin_trap(), 0 " +
      failClosedComment(kAddressMemorySPUnsupported, EmittingAddr) + ")";
  if (!E.Type || !E.Type->Size)
    return Text;
  if (E.Type->Kind == NdTypeKind::Ptr)
    return "(" + typeToC(E.Type) + ")(uintptr_t)" + Text;
  if (E.Type->Kind == NdTypeKind::Int && E.Type->Size != sizeof(int))
    return "(" + typeToC(E.Type) + ")" + Text;
  return Text;
}

std::string HighCWriter::reconstructedStackMemoryStatement(const HighExpr &E) {
  if (!imageReconstructedStackMemory(E) || E.IntrinsicOutputs.empty())
    return {};
  const std::string Value = reconstructedStackMemoryText(E);
  std::string Text;
  for (const MedVar &Output : E.IntrinsicOutputs) {
    const std::string Name = varName(Output);
    if (Analysis.DeadVars.count(Name))
      continue;
    Text += Name + " = " + Value + ";\n";
  }
  if (Text.empty())
    Text = Value + ";\n";
  return Text;
}

// Apple can pack narrower stack arguments; the bridge only handles
// full words past X7. It never moves SIMD or split arguments on the stack.
static bool resultScalarWord(const TypeRef &Type, size_t Index) {
  return Type && Type->Size && Type->Size <= 8 &&
         (Type->Kind == NdTypeKind::Int || Type->Kind == NdTypeKind::Ptr) &&
         (Index < kAArch64CallWithResultIntegerArguments || Type->Size == 8);
}

std::optional<unsigned>
HighCWriter::aarch64ResultEntryRegister(const HighFunc &Func,
                                        bool &Refused) const {
  Refused = false;
  // Executable C alone states the native entry; pseudocode keeps the
  // function as its C takes the storage.
  const TargetRegInfo &TRI = getTargetRegInfo(Opts.TheArch);
  const uint64_t Storage = TRI.indirectResultReg();
  if (Opts.TheArch != Arch::AArch64 || Opts.StructuredExceptionSyntax ||
      !EmitFunctionWrapper || !Storage || Func.Params.empty() ||
      Func.Params.back().RegOff != Storage || Func.AArch64SVEContextRestore)
    return std::nullopt;
  // Go's R8 is its ninth integer argument, no result storage.
  if (Opts.Image && isGoCode(*Opts.Image, Func.Entry))
    return std::nullopt;
  const std::vector<size_t> Indices = emittedParamIndices(Func);
  if (Indices.empty() || Indices.back() + 1 != Func.Params.size() ||
      Func.IsVariadic || Func.UsesNativeVariadicStack) {
    Refused = true;
    return std::nullopt;
  }
  // The integer registers C passes the parameters before it in, as the
  // definition declares them: a vector or floating parameter takes none, a
  // scalar one each, a 16-byte integer an even pair (AAPCS64's NGRN rounded
  // up). A record, which C may pass in a pair or in memory, leaves the
  // register unknown.
  unsigned Integers = 0;
  bool StackWords = Opts.Format != BinaryFormat::COFF;
  for (size_t I = 0; I + 1 < Indices.size(); ++I) {
    const TypeRef Type = emittedParamType(Func, Indices[I]);
    StackWords &= resultScalarWord(Type, I);
    if (Type && (Type->Kind == NdTypeKind::Float ||
                 (Type->Kind == NdTypeKind::Vector && Type->Size <= 16)))
      continue;
    if (Type && Type->Kind == NdTypeKind::Int && Type->Size == 16) {
      Integers = (Integers + 1) / 2 * 2 + 2;
      continue;
    }
    if (Type &&
        (Type->Size > 8 || Type->Kind == NdTypeKind::Struct ||
         Type->Kind == NdTypeKind::Array || Type->Kind == NdTypeKind::Vector)) {
      Refused = true;
      return std::nullopt;
    }
    ++Integers;
  }
  if (Integers >= TRI.IntParamRegs.size() && !StackWords) {
    Refused = true;
    return std::nullopt;
  }
  return Integers;
}

bool HighCWriter::callsAArch64ResultBody(const HighExpr &E,
                                         bool CalleeIsTarget) const {
  if (E.IntrinsicId != Intrinsic::None || CalleeIsTarget)
    return false;
  const HighFunc *Defined = calledDefinition(E);
  bool Refused = false;
  return Defined && aarch64ResultEntryRegister(*Defined, Refused);
}

std::optional<std::string>
HighCWriter::renderAArch64ResultCall(const HighExpr &E) {
  const auto Refuse = [](llvm::StringRef Why) {
    throw std::invalid_argument(
        ("AArch64 result storage in X8 has no C form: " + Why).str());
  };
  // The callee as the call prints it: a name, or the target it computes.
  const std::string Name = callIdentifier(E);
  const bool CalleeIsTarget =
      E.IsIndirectCall && (Name.empty() || Name == "indirect" ||
                           Name == "indirect_call" || E.IndirectParamIdx >= 0 ||
                           (E.IndirectTarget && E.IndirectTarget->IntrinsicId ==
                                                    Intrinsic::A64_AuthBranch));
  // The body of a function of this unit takes the storage as its last
  // parameter, as the call passes it.
  if (callsAArch64ResultBody(E, CalleeIsTarget))
    return std::nullopt;
  // A record the callee's declaration returns, which C passes the storage
  // for itself (libc::recordCallArguments).
  const auto CalleeInfo = CalleeIsTarget ? std::nullopt : debugCallee(E);
  if (const auto &Callee = CalleeInfo;
      Callee && sourceRecordCallee(Name, *Callee, calledDefinition(E)))
    if (const auto Record = libc::recordCallArguments(
            *Callee, Opts.TheArch, Opts.Format, Opts.libcVariant());
        Record && Record->ResultPointer)
      return std::nullopt;
  if (E.Operands.empty() || !E.Operands.back())
    Refuse("a call passes none");
  std::string Callee = Name;
  if (CalleeIsTarget) {
    if (!E.IndirectTarget ||
        E.IndirectTarget->IntrinsicId == Intrinsic::A64_AuthBranch)
      Refuse("a call that passes it has no plain target");
    const TypeRef ReturnType = callResultType(E);
    Callee =
        indirectCalleeStr(*E.IndirectTarget, ReturnType ? ReturnType : E.Type,
                          indirectCallFunctionType(E), E.I386Regparm);
    if (wrapsRawAArch64Calls())
      Callee = aarch64PAuthRawCalleeC(Callee);
  }
  // The arguments beside the storage, each in its register's C type.
  std::vector<std::string> Types, Arguments;
  unsigned Integers = 0, Vectors = 0;
  bool StackWords =
      Opts.Format != BinaryFormat::COFF && !E.IsIndirectCall &&
      !(CalleeInfo && CalleeInfo->IsVariadic) &&
      !(E.SourceCalleeType && E.SourceCalleeType->FunctionVariadic);
  for (size_t I = 0; I + 1 < E.Operands.size(); ++I) {
    if (!E.Operands[I])
      Refuse("a call that passes it lost an argument");
    const TypeRef &Type = E.Operands[I]->Type;
    StackWords &= resultScalarWord(Type, I);
    std::string C;
    if (Type && Type->Kind == NdTypeKind::Float &&
        (Type->Size == 4 || Type->Size == 8)) {
      C = Type->Size == 4 ? "float" : "double";
      ++Vectors;
    } else if (Type && Type->Kind == NdTypeKind::Int && Type->Size == 16) {
      // An even pair, which moving every argument two registers down keeps
      // even.
      C = typeToC(Type);
      Integers = (Integers + 1) / 2 * 2 + 2;
    } else if (!Type || (Type->Size <= 8 && Type->Kind != NdTypeKind::Float &&
                         Type->Kind != NdTypeKind::Struct &&
                         Type->Kind != NdTypeKind::Array &&
                         Type->Kind != NdTypeKind::Vector)) {
      C = "uint64_t";
      ++Integers;
    } else {
      Refuse("a call that passes it passes a record, a vector or a wide "
             "value beside it");
    }
    Types.push_back(C);
    Arguments.push_back("(" + C + ")(" + exprStr(*E.Operands[I]) + ")");
  }
  if ((Integers > kAArch64CallWithResultIntegerArguments && !StackWords) ||
      Vectors > getTargetRegInfo(Opts.TheArch).FPParamRegs.size())
    Refuse("a call that passes it passes beside it more arguments than "
           "registers hold");
  // What the call yields, as the expression's type: never a record, which C
  // would return in storage of its own.
  if (E.Type && (E.Type->Kind == NdTypeKind::Struct ||
                 E.Type->Kind == NdTypeKind::Array || E.Type->Size > 16))
    Refuse("a call that passes it yields a record");
  const std::string Return =
      E.Type && E.Type->Kind != NdTypeKind::Void ? typeToC(E.Type) : "void";
  noteAArch64ABISupport(Opts);
  return aarch64ResultCallC(Return, Callee,
                            "(uintptr_t)(" + exprStr(*E.Operands.back()) + ")",
                            Types, Arguments, Integers);
}

c_detail::WindowsPrintfCall HighCWriter::printfArguments(const HighExpr &E,
                                                         llvm::StringRef Name,
                                                         size_t Printed) const {
  return c_detail::windowsPrintfCall(
      Opts.Image, E.SourceCalleeType ? llvm::StringRef() : Name, Printed,
      [&](size_t Index) -> c_detail::PrintfOperand {
        if (Index >= E.Operands.size() || !E.Operands[Index])
          return {};
        const auto &Arg = *E.Operands[Index];
        if (!Arg.Type ||
            (Arg.Type->Kind != NdTypeKind::Int &&
             Arg.Type->Kind != NdTypeKind::Ptr) ||
            isUnknownCallOperand(&Arg))
          return {};
        std::optional<va_t> Immediate;
        const auto *Value = unwrapIntegerView(&Arg);
        if (Value && Value->Kind == ExprKind::Const &&
            Value->ConstProvenance !=
                ConstantAddressProvenance::AddressFragment &&
            (!Value->ConstVal ||
             Value->ConstProvenance != ConstantAddressProvenance::Scalar))
          Immediate = constAddress(Arg);
        const bool Address = Value && Value->Kind == ExprKind::Const &&
                             isAddressProvenance(Value->ConstProvenance);
        return {Arg.Type->Size, Arg.Type->Kind == NdTypeKind::Ptr, Immediate,
                Address};
      });
}

/// Win32 can pass a saved EDX:EAX result as two argument words.
/// Compare the temporary and its SSA version, never the printed text.
/// In particular, two calls or two loads are separate evaluations.
static const HighExpr *printfPairResult(const HighExpr &Low,
                                        const HighExpr &High) {
  const auto Part = [](const HighExpr &Word, unsigned At) -> const HighExpr * {
    if (Word.Kind != ExprKind::BinOp || Word.Op != NdOp::SUBBYTES ||
        Word.Operands.size() != 2 || !Word.Operands[0] || !Word.Operands[1] ||
        Word.Operands[1]->Kind != ExprKind::Const ||
        Word.Operands[1]->ConstVal != At)
      return nullptr;
    const auto &Value = *Word.Operands[0];
    if (Value.Kind != ExprKind::Var || Value.Var.Kind != MedVar::Temp ||
        Value.Var.Size != sizeof(uint64_t) || !isPlainInteger(Value.Type) ||
        Value.Type->Size != sizeof(uint64_t) || !Value.Type->SourceName.empty())
      return nullptr;
    return &Value;
  };
  const auto *First = Part(Low, 0);
  const auto *Second = Part(High, sizeof(uint32_t));
  if (!First || !Second || First->Var != Second->Var ||
      First->Var.RenameTag != Second->Var.RenameTag ||
      First->Var.TheArch != Second->Var.TheArch)
    return nullptr;
  return First;
}

// The register extension above a promoted int is not part of its value.
static const HighExpr *
printfValue(const HighExpr *Op, const libc::WindowsPrintfArgument &Expected) {
  if (Expected.Bytes == 4 && Op->Operands.size() == 1 &&
      (Op->Kind == ExprKind::Cast ||
       (Op->Kind == ExprKind::UnaryOp &&
        (Op->Op == NdOp::INT_ZEXT || Op->Op == NdOp::INT_SEXT)))) {
    const auto *Inner = Op->Operands.front().get();
    if (Inner && isPlainInteger(Inner->Type) && Inner->Type->Size == 4)
      return Inner;
  }
  return Op;
}

static TypeRef printfIntegerView(const HighExpr &Value,
                                 const libc::WindowsPrintfArgument &Expected) {
  if (isPlainInteger(Value.Type) && Value.Type->SourceName.empty())
    if (auto Signed = c_detail::printfIntegerSign(Expected, Value.Type->Size))
      return NdType::makeInt(Value.Type->Size, *Signed);
  return nullptr;
}

void HighCWriter::collectPrintfLoadTypes(const HighFunc &Func,
                                         const HighExprSet &Calls) {
  if (!Opts.Image || Opts.Format != BinaryFormat::COFF ||
      Opts.TheArch != Arch::X64)
    return;
  // Exclude the argument *edge*, not its expression: a second use of a
  // shared extension or variable must still veto the change of declaration.
  llvm::SmallPtrSet<const ExprPtr *, 8> Arguments;
  for (const auto *Call : Calls) {
    if (Call->IsIndirectCall || Call->IntrinsicId != Intrinsic::None)
      continue;
    const auto Name = callIdentifier(*Call);
    if (!libc::windowsPrintfRoutine(Name) || calledDefinition(*Call) ||
        userDeclaresCallee(Name))
      continue;
    auto Printf = printfArguments(*Call, Name, debugCallArgLimit(*Call));
    for (const auto &Expected : Printf.Tail) {
      const auto &Arg = Call->Operands[Expected.Operand];
      const auto *Value = printfValue(Arg.get(), Expected);
      if (Value->Kind != ExprKind::Var || Value->Var.Kind != MedVar::Temp)
        continue;
      const auto Local = varName(Value->Var);
      if (ValueForward.count(Local) || CopyForward.count(Local) ||
          AddressTakenNames.count(Local) || JoinPhiNames.count(Local))
        continue;
      if (auto View = printfIntegerView(*Value, Expected);
          View && PrintfLoads.emplace(Local, PrintfLoad{View}).second)
        Arguments.insert(&Arg);
    }
  }
  if (PrintfLoads.empty())
    return;

  HighExprSet Seen;
  auto CheckUse = [&](const ExprPtr &Root) {
    llvm::SmallVector<const HighExpr *, 16> Pending{Root.get()};
    while (!Pending.empty() && !PrintfLoads.empty()) {
      const HighExpr *E = Pending.pop_back_val();
      if (!Seen.insert(E).second)
        continue;
      if (isNamedValueExpr(*E))
        PrintfLoads.erase(varName(E->Var));
      for (const auto &Output : E->IntrinsicOutputs)
        PrintfLoads.erase(varName(Output));
      E->forEachChildExpr([&](const ExprPtr &Child) {
        if (!Arguments.count(&Child))
          Pending.push_back(Child.get());
      });
    }
  };
  walkStmts(Func.Body, [&](const HighStmt &S) {
    forEachRhsExprAndFilter(S, CheckUse);
    if (!S.Dst || PrintfLoads.empty())
      return;
    if (S.Kind != StmtKind::Assign || S.Dst->Kind != ExprKind::Var ||
        S.Dst->Var.Kind != MedVar::Temp) {
      CheckUse(S.Dst);
      return;
    }
    const auto It = PrintfLoads.find(varName(S.Dst->Var));
    if (It == PrintfLoads.end())
      return;
    auto &Local = It->second;
    if (Local.Destination || !S.Val || S.Val->Kind != ExprKind::Load ||
        !isPlainInteger(S.Val->Type) || !S.Val->Type->SourceName.empty() ||
        S.Val->Type->Size != Local.View->Size ||
        S.Val->MemoryOrdering != NdMemoryOrdering::None ||
        S.Val->MemoryAddressSpace != NdMemoryAddressSpace::Default) {
      PrintfLoads.erase(It);
      return;
    }
    Local.Destination = S.Dst.get();
  });
  std::erase_if(PrintfLoads,
                [](const auto &It) { return !It.second.Destination; });
}

// Accept a single forward, not a function that also consumes or transforms
// its parameters. The result may still be in the ABI return register.
const HighFunc *
HighCWriter::wrapperTransfer(const HighFunc &Func,
                             c_detail::ArgumentTransfer &Step,
                             c_detail::ParameterDomains &Seed) const {
  if (Func.IsVariadic || Func.SourceTypeHint || Func.Body.empty() ||
      Func.Body.size() > 2 || Func.Params.empty())
    return nullptr;
  const auto &First = Func.Body.front();
  const HighExpr *Call = nullptr;
  if (First.Kind == StmtKind::Call)
    Call = First.CallExpr.get();
  else if (First.Kind == StmtKind::Return && Func.Body.size() == 1)
    Call = First.RetVal.get();
  else if (First.Kind == StmtKind::Assign && First.Dst &&
           First.Dst->Kind == ExprKind::Var &&
           (First.Dst->Var.Kind == MedVar::Temp ||
            First.Dst->Var.Kind == MedVar::Reg ||
            First.Dst->Var.Kind == MedVar::RetVal))
    Call = First.Val.get();
  if (Func.Body.size() == 2) {
    const auto &Last = Func.Body.back();
    if (Last.Kind != StmtKind::Return ||
        (Last.RetVal && (!First.Dst || Last.RetVal->Kind != ExprKind::Var ||
                         varKey(Last.RetVal->Var) != varKey(First.Dst->Var))))
      return nullptr;
  }
  if (!Call || Call->Kind != ExprKind::Call || Call->IsIndirectCall ||
      Call->SourceCalleeType || Call->SourceCallHint ||
      Call->IntrinsicId != Intrinsic::None || Call->IndirectResultArgument ||
      Call->Win64WordPairCall || Call->Operands.empty())
    return nullptr;
  Step.Parameters = Func.Params.size();
  for (const auto &Arg : Call->Operands) {
    const auto *V = Arg.get();
    if (!V)
      return nullptr;
    if (V->Kind == ExprKind::Const ||
        (V->Kind == ExprKind::Var && V->Var.Kind == MedVar::Param && V->Type &&
         V->Type->Kind == NdTypeKind::Ptr)) {
      Step.Inputs.emplace_back();
      continue;
    }
    // A widening does not turn a 32-bit carrier into a 64-bit flags word.
    unsigned Width = 8;
    while (V && V->Operands.size() == 1 && isPlainInteger(V->Type) &&
           (V->Kind == ExprKind::Cast || V->Kind == ExprKind::BitCast ||
            (V->Kind == ExprKind::UnaryOp && V->Op == NdOp::INT_ZEXT))) {
      Width = std::min<unsigned>(Width, V->Type->Size);
      V = V->Operands.front().get();
    }
    if (!V || V->Kind != ExprKind::Var || V->Var.Kind != MedVar::Param ||
        static_cast<unsigned>(V->Var.Id) >= Step.Parameters ||
        !isPlainInteger(V->Type))
      return nullptr;
    const auto Index = static_cast<unsigned>(V->Var.Id);
    const auto &Type = Func.Params[Index].Type;
    if (!isPlainInteger(Type) || Type->Size != V->Type->Size)
      return nullptr;
    Step.Inputs.push_back({Index, std::min<unsigned>(Width, Type->Size)});
  }
  const auto Name = callIdentifier(*Call);
  if (userDeclaresCallee(Name))
    return nullptr;
  const auto Debug = debugCallee(*Call);
  if (Debug && isUserFunctionDeclaration(*Debug))
    return nullptr;
  if (const auto *Next = calledDefinition(*Call))
    return Next->Entry == Call->CallAddr &&
                   Next->Params.size() == Call->Operands.size()
               ? Next
               : nullptr;
  if (debugCallArgLimit(*Call) == Call->Operands.size())
    Step.seed(Name, Debug ? &*Debug : nullptr, Seed);
  return nullptr;
}

// Plan these before writing the first function: the prelude needs the exact
// constants, and parallel function writers must not discover new definitions.
void HighCWriter::collectWindowsArguments(
    const HighExpr &Call, c_detail::CallWrappers<HighFunc> &Wrappers) {
  if (Call.Operands.empty())
    return;
  const auto Name = callIdentifier(Call);
  const auto Count = Call.Operands.size();
  c_detail::CallRoles Roles;
  const auto *Defined = calledDefinition(Call);
  if (Defined) {
    if (Defined->Entry != Call.CallAddr || Defined->Params.size() != Count ||
        Call.SourceCallHint || Call.Win64WordPairCall ||
        Call.IndirectResultArgument)
      return;
    Roles.Forwarded = Wrappers.Definitions.resolve(
        Defined, [&](const HighFunc *Func, auto &Step, auto &Seed) {
          return wrapperTransfer(*Func, Step, Seed);
        });
  } else {
    Roles = c_detail::externalArguments(
        Name, Call.SourceCallHint ? 0 : Call.CallAddr, Count, Wrappers.Omitted,
        Opts, Opts.Image, Dbg);
  }
  if (Roles.empty() || userDeclaresCallee(Name))
    return;
  const auto Callee = debugCallee(Call);
  if (Callee && isUserFunctionDeclaration(*Callee))
    return;
  for (unsigned I = 0; I < Count; ++I) {
    const auto &Arg = Call.Operands[I];
    if (!Roles.named(I) || !Arg)
      continue;
    const TypeRef Parameter =
        Callee ? expectedDebugCallArgType(*Callee, I, &Call) : nullptr;
    if (Parameter && Parameter->IsEnum && Dbg)
      Dbg->completeType(Parameter);
    if (Arg->Kind != ExprKind::Const) {
      if (auto Domain = Roles.domain(I, Parameter))
        WindowsArgumentDomains.try_emplace(std::make_pair(&Call, I), Domain);
      continue;
    }
    if (!isPlainInteger(Arg->Type) ||
        (Arg->ConstProvenance != ConstantAddressProvenance::Unknown &&
         Arg->ConstProvenance != ConstantAddressProvenance::Scalar))
      continue;
    auto Text = WindowsConstants.argument(Roles, I, Arg->ConstVal,
                                          Arg->Type->Size, Parameter);
    // A single-function view may expose only an open integer prototype.
    // Preserve the call's original 64-bit argument on that path.
    if (!Text.empty() && !Defined && !Parameter && !Roles.Forwarded.empty() &&
        Arg->Type->Size == 8 && Roles.Forwarded[I].width() == 4)
      Text = "(uint64_t)" + castOperand(Text);
    if (!Text.empty())
      CallArgumentTexts.try_emplace(std::make_pair(&Call, I), std::move(Text));
  }
}

std::string HighCWriter::renderCallExpr(const HighExpr &E) {
  if (E.IntrinsicId == Intrinsic::X86LinuxVaStart && E.Operands.empty()) {
    if (Opts.TheArch != Arch::X86 || !CurrentFunc ||
        !CurrentFunc->UsesNativeVariadicStack || VaStartLastNamed.empty())
      throw std::invalid_argument("invalid private Linux va_list");
    const auto Name = memoryTemporary("__builtin_va_list", "args");
    return "(__builtin_va_start(" + Name + ", " + VaStartLastNamed +
           "), (uintptr_t)&" + Name + ")";
  }
  if (E.IntrinsicId == Intrinsic::X86LinuxVaStart ||
      E.IntrinsicId == Intrinsic::X86LinuxVaEnd) {
    if ((Opts.TheArch != Arch::X64 && Opts.TheArch != Arch::X86) ||
        !CurrentFunc || !CurrentFunc->UsesNativeVariadicStack ||
        VaStartLastNamed.empty() || E.Operands.size() != 1 || !E.Operands[0])
      throw std::invalid_argument("invalid Linux va_list lifetime");
    return x86_linux::vaListC(
        exprStr(*E.Operands[0]),
        E.IntrinsicId == Intrinsic::X86LinuxVaStart ? VaStartLastNamed : "");
  }
  if (const auto Setjmp = MsvcSetjmps.find(&E); Setjmp != MsvcSetjmps.end())
    return msvcSetjmpText(E, Setjmp->second);
  // A call that may unwind into a landing pad prints only in its thunk.
  if (!ItaniumCallSites.empty() && !RenderingItaniumThunk && E.CallSiteAddr &&
      !ItaniumCallOutsideBridge && ItaniumCallSites.count(E.CallSiteAddr))
    ItaniumCallOutsideBridge = E.CallSiteAddr;
  // A pad's resumption of the unwind, where the unwinder resumes from the
  // frame it entered the pad in (ARM's EHABI), goes through the support
  // library, which makes it from a frame laid out as neverd_eh_invoke's.
  if (ItaniumResumesThroughSupport && !E.IsIndirectCall &&
      E.IntrinsicId == Intrinsic::None)
    if (const char *Routine = cExceptionResumeRoutine(Opts.TheArch, Opts.Format,
                                                      callIdentifier(E))) {
      if (llvm::StringRef(Routine) == "neverd_eh_end_cleanup")
        return std::string(Routine) + "()";
      if (E.Operands.size() != 1 || !E.Operands.front())
        throw std::invalid_argument(
            "C++ exception flow has no C form: a resumption at 0x" +
            llvm::utohexstr(E.CallAddr) + " passes no exception");
      return std::string(Routine) + "((void *)(uintptr_t)(" +
             exprStr(*E.Operands.front()) + "))";
    }
  if (E.Win64WordPairCall && !calledDefinition(E)) {
    if (Opts.TheArch == Arch::AArch64 && Opts.Format == BinaryFormat::COFF &&
        E.Operands.size() == 1 && E.Operands.front())
      return callIdentifier(E) + "((uint64_t)(" + exprStr(*E.Operands[0]) +
             "))";
    if (Opts.TheArch != Arch::X64 || Opts.Format != BinaryFormat::COFF ||
        E.Operands.size() != 1 || !E.Operands.front())
      throw std::runtime_error("invalid Win64 register-pair call signature");
    return "((unsigned __int128 (__attribute__((swiftcall)) *)(uint64_t))(void "
           "*)" +
           callIdentifier(E) + ")((uint64_t)(" + exprStr(*E.Operands[0]) + "))";
  }
  // A call that hands its callee result storage in X8 as native code does,
  // unless the source states the call (renderSourceCallExpr).
  if (E.IndirectResultArgument && E.IntrinsicId == Intrinsic::None &&
      !E.SourceCallHint && Opts.TheArch == Arch::AArch64 &&
      !Opts.StructuredExceptionSyntax && EmitFunctionWrapper)
    if (std::optional<std::string> Text = renderAArch64ResultCall(E))
      return *Text;
  if (!E.IsIndirectCall && E.CallTarget == "__builtin_alloca" &&
      E.Operands.size() == 1 && !StackAllocationSizeHelper.empty())
    return "__builtin_alloca(" + StackAllocationSizeHelper + "(" +
           exprStr(*E.Operands[0]) + "))";
  if (E.IntrinsicId == Intrinsic::Ud0 && Opts.TheArch == Arch::X64)
    return renderX86UD0Expression(E);
  if (E.IntrinsicId == Intrinsic::X86FourSourceMemory)
    return renderX86FourSourceExpression(
        Opts.TheArch, E, x86NativeMemoryArguments(E), typeToC(E.Type));
  if (isX86CompactMemory(E.IntrinsicId))
    return renderX86CompactExpression(
        Opts.TheArch, E, x86NativeMemoryArguments(E), typeToC(E.Type));
  if (isX86AtomicIntrinsic(E.IntrinsicId))
    return renderX86APXAtomicExpression(Opts.TheArch, E,
                                        x86NativeMemoryArguments(E));
  if (isPortableX87Intrinsic(E.IntrinsicId))
    return renderPortableX87Call(E);
  if (x87ValueInfo(E.IntrinsicId) &&
      !x87ValueShapeIsValid(x87ValueHighShape(E, Opts.TheArch)))
    llvm::report_fatal_error("invalid HighC x87 scalar value/status contract");
  if (E.IntrinsicId == Intrinsic::X86AMXState) {
    std::vector<std::string> Arguments;
    for (const auto &V : E.Operands) {
      if (!V)
        llvm::report_fatal_error("missing AMX operand");
      Arguments.push_back(intrinsicOperandStr(*V));
    }
    return renderX86AmxExpression(Opts.TheArch, E, Arguments, typeToC(E.Type));
  }
  if (isX86RepStateIntrinsic(E.IntrinsicId)) {
    auto Text = renderX86RepExpression(
        Opts.TheArch, E, typeToC(E.Type),
        [this](const HighExpr &V) {
          const HighExpr &Printed = intrinsicOperandExpr(V);
          auto Value = exprStr(Printed);
          // Both REP implementations consume unsigned register bits. Avoid
          // materializing a signed view, but preserve any widening conversion.
          if (Printed.Type && V.Type && Printed.Type->Size == V.Type->Size)
            if (auto Bits = unsignedCarrierText(Printed, 0))
              return *Bits;
          return Value;
        },
        [this](const MedVar &V) { return varName(V); },
        [this](const MedVar &V) {
          return !Analysis.DeadVars.count(varName(V));
        });
    return &E == StatementCall ? "(void)" + Text : Text;
  }
  if (E.IntrinsicId == Intrinsic::X64CallRCX)
    return renderX64CallRCXExpression(
        Opts.TheArch, E, &E != StatementCall,
        [this](const HighExpr &V) { return intrinsicOperandStr(V); },
        [this](const MedVar &V) { return varName(V); },
        [this](const MedVar &V) {
          return !Analysis.DeadVars.count(varName(V));
        });
  if (E.IntrinsicId == Intrinsic::Bound) {
    const auto P = x86BoundHighPlan(Opts.TheArch, E);
    return renderX86Bound(P, intrinsicOperandStr(*E.Operands[0]),
                          intrinsicOperandStr(*E.Operands[1]));
  }
  if (isX86BoundedLeafPending(E.IntrinsicId))
    throw std::invalid_argument(X86BoundedLeafUnproven);
  if (isX86BoundedLeafIntrinsic(E.IntrinsicId))
    return renderX86BoundedLeafExpression(
        Opts.TheArch, E,
        [this](const HighExpr &V) { return intrinsicOperandStr(V); },
        [this](const MedVar &V) { return varName(V); },
        [this](const MedVar &V) {
          return !Analysis.DeadVars.count(varName(V));
        });
  if (isX86SgxIntrinsic(E.IntrinsicId))
    return renderX86SgxExpression(
        Opts.TheArch, E,
        [this](const HighExpr &V) { return intrinsicOperandStr(V); },
        [this](const MedVar &V) { return varName(V); },
        [this](const MedVar &V) {
          return !Analysis.DeadVars.count(varName(V));
        });
  if (isX87ContextIntrinsic(E.IntrinsicId))
    return renderX87ContextCall(E);
  // In an Itanium handler the exception the runtime took is the catch's
  // parameter: its address, or for a caught pointer its value.  Both are the
  // `void *` the call returns.
  if (ItaniumCatchParameter && E.Operands.empty() &&
      isItaniumRuntimeCall(E, "__cxa_begin_catch"))
    return (ItaniumCatchParameter->second ? "" : "&") +
           ItaniumCatchParameter->first;
  if (isX87GuardedValueIntrinsic(E.IntrinsicId)) {
    if (!x87GuardedValueShapeIsValid(x87GuardedValueHighShape(E, Opts.TheArch)))
      llvm::report_fatal_error(
          "invalid HighC guarded x87 value/control contract");
    const auto Source = MemoryIdentifiers.allocate("x87_value_source");
    const auto Result = MemoryIdentifiers.allocate("x87_value_result");
    const auto Control = MemoryIdentifiers.allocate("x87_value_control");
    const auto Status = MemoryIdentifiers.allocate("x87_value_status");
    // The assembly samples status into a local of this expression and C hands
    // it to the thread-local owner, as the scalar helpers do. The address of
    // a thread-local object as an assembly operand would be formed from the
    // thread pointer even where the compiler can remove every other use of
    // the sample.
    return "({ unsigned _BitInt(80) " + Source + " = " +
           exprStr(*E.Operands[0]) + "; unsigned _BitInt(" +
           std::to_string(x87GuardedValueBytes(E.IntrinsicId) * 8) + ") " +
           Result + " = 0; uint16_t " + Control + " = " +
           exprStr(*E.Operands[1]) + "; uint16_t " + Status + " = 0; " +
           renderX87GuardedValueAsm(
               E.IntrinsicId,
               {"&" + Result, "&" + Source, "&" + Control, "&" + Status}) +
           "; neverd_x87_sampled_status = " + Status +
           "; neverd_x87_status_pending = 1; " + Result + "; })";
  }
  if (isX87ConstantControlIntrinsic(E.IntrinsicId)) {
    if (!x87ConstantControlShapeIsValid(
            E.IntrinsicId, x87ConstantControlHighShape(E, Opts.TheArch)))
      llvm::report_fatal_error("invalid HighC x87 constant/control contract");
    const std::string Word = MemoryIdentifiers.allocate("x87_control");
    if (E.IntrinsicId == Intrinsic::X87ReadControl)
      return "({ uint16_t " + Word + ";" +
             renderX87ControlAccess(false, "&" + Word) + Word + "; })";
    const unsigned Index = E.IntrinsicId == Intrinsic::X87LoadConstant ? 1 : 0;
    const std::string Init = "({ uint16_t " + Word + " = (uint16_t)(" +
                             exprStr(*E.Operands[Index]) + "); ";
    if (E.IntrinsicId == Intrinsic::X87WriteControl)
      return Init + renderX87ControlAccess(true, "&" + Word) + "})";
    const std::string Value = MemoryIdentifiers.allocate("x87_constant");
    // A discarded constant still loads the control word and pops the x87
    // stack. FSTPT needs ten writable bytes, not a C integer in this case.
    const bool Discard = StatementCall == &E;
    const std::string Storage =
        Discard ? "unsigned char " + Value + "[10]; "
                : "unsigned _BitInt(80) " + Value + " = 0; ";
    return Init + Storage + "__asm__ volatile(\"fldcw (%1)\\n\\t" +
           X87ConstantMnemonics[E.Operands[0]->ConstVal] +
           "\\n\\tfstpt (%0)\" :: \"r\"(&" + Value + "), \"r\"(&" + Word +
           ") : \"st\", \"memory\"); " + (Discard ? "" : Value + "; ") + "})";
  }
  if (E.IntrinsicId == Intrinsic::CetRdSsp) {
    const auto Shape = x86ShadowStackReadHighShape(E, Opts.TheArch);
    if (!x86ShadowStackReadShapeIsValid(Shape))
      llvm::report_fatal_error("invalid HighC shadow stack read contract");
    const std::string Temp = MemoryIdentifiers.allocate("nd_ssp_value");
    const std::string Type =
        "uint" + std::to_string(Shape.OutputSize * 8) + "_t";
    const std::string Op = Shape.ReadWidth == 8    ? "rdsspq %0"
                           : Shape.OutputSize == 8 ? "rdsspd %k0"
                                                   : "rdsspd %0";
    const std::string Result =
        E.Type->Kind == NdTypeKind::Ptr
            ? "(" + typeToC(E.Type) + ")(uintptr_t)" + Temp
            : Temp;
    // A helper CALL would change SSP. The tied full-width local preserves the
    // old high half when RDSSPD is a NOP, and evaluates the input exactly once.
    return "({ " + Type + " " + Temp + " = (" + Type + ")(" +
           exprStr(*E.Operands[0]) + "); __asm__ volatile(\"" + Op +
           "\" : \"+r\"(" + Temp + ") :: \"memory\"); " + Result + "; })";
  }
  if (isX86SystemStateIntrinsic(E.IntrinsicId) ||
      E.IntrinsicId == Intrinsic::X86MsrAccess) {
    std::vector<std::string> Arguments;
    for (unsigned I = 0; I < E.Operands.size(); ++I) {
      const auto &Operand = E.Operands[I];
      Arguments.push_back(
          !Operand ? ""
          : isX86SystemStatePhysicalAddressArgument(E.IntrinsicId, I)
              ? addrStr(*Operand, 0, false)
              : exprStr(*Operand));
    }
    return renderX86SystemStateExpression(Opts.TheArch, E, Arguments,
                                          Opts.Format == BinaryFormat::COFF,
                                          HasCIntrinsics);
  }
  if (E.SourceCallHint)
    return renderSourceCallExpr(E);
  if (E.MemoryAddressSpace != NdMemoryAddressSpace::Default &&
      !isX86DescriptorStateIntrinsic(E.IntrinsicId) &&
      !isX86FPStateMemoryIntrinsic(E.IntrinsicId) &&
      x86VirtualizationContract(E.IntrinsicId).MemoryArgument < 0)
    llvm::report_fatal_error(
        "HighC cannot safely render a segmented-memory intrinsic");
  std::string Name = resolvedCallTarget(E);

  if (E.IntrinsicId != Intrinsic::None) {
    if (auto Form = ppc::vmxBinaryForm(E.IntrinsicId)) {
      if (!isPowerPC(Opts.TheArch) || E.Operands.size() != 2)
        throw std::runtime_error("invalid PowerPC VMX binary operation");
      static const std::string Bytes = typeToC(ppc::byteVectorType());
      // Status-writing instructions take whole vector registers at every lane
      // width.
      if (const auto *Native = ppc::vmxStatusAssembly(E.IntrinsicId))
        return Native->source(Bytes, exprStr(*E.Operands[0]),
                              exprStr(*E.Operands[1]), &E != StatementCall);
      auto Binary = [&](const std::string &Lanes) {
        auto Render = [&](const char *Prefix, const char *Separator) {
          return std::string(Prefix) + "__builtin_bit_cast(" + Lanes + ", " +
                 exprStr(*E.Operands[0]) + ")" + Separator +
                 "__builtin_bit_cast(" + Lanes + ", " +
                 exprStr(*E.Operands[1]) + "))";
        };
        switch (Form->Operation) {
        case ppc::VMXOperation::UAddSat:
        case ppc::VMXOperation::USubSat:
          llvm_unreachable("status assembly handled above");
        case ppc::VMXOperation::Add:
          return Render("(", " + ");
        case ppc::VMXOperation::Sub:
          return Render("(", " - ");
        case ppc::VMXOperation::SMin:
        case ppc::VMXOperation::UMin:
          return Render("__builtin_elementwise_min(", ", ");
        case ppc::VMXOperation::SMax:
        case ppc::VMXOperation::UMax:
          return Render("__builtin_elementwise_max(", ", ");
        case ppc::VMXOperation::And:
          return Render("(", " & ");
        case ppc::VMXOperation::AndComplement:
          return Render("(", " & ~");
        case ppc::VMXOperation::Or:
          return Render("(", " | ");
        case ppc::VMXOperation::Xor:
          return Render("(", " ^ ");
        case ppc::VMXOperation::Nor:
          return Render("~(", " | ");
        case ppc::VMXOperation::AddCarry:
        case ppc::VMXOperation::SubCarry:
        case ppc::VMXOperation::UAvg:
        case ppc::VMXOperation::SAvg:
          return Render(ppc::vmxBuiltin(E.IntrinsicId).CallPrefix, ", ");
        }
        llvm_unreachable("unknown VMX binary operation");
      };
      const bool Signed = Form->Operation == ppc::VMXOperation::SMin ||
                          Form->Operation == ppc::VMXOperation::SMax ||
                          Form->Operation == ppc::VMXOperation::SAvg;
      if (Form->LaneBytes == 1 && !Signed)
        return Binary(Bytes);
      return "__builtin_bit_cast(" + Bytes + ", " +
             Binary(typeToC(ppc::vmxVectorType(Form->LaneBytes, Signed))) + ")";
    }
    if (const char *Mnemonic = ppc::doubleMnemonic(E.IntrinsicId)) {
      if ((Opts.TheArch != Arch::PPC32 && Opts.TheArch != Arch::PPC32LE) ||
          E.Operands.size() != 2)
        throw std::runtime_error("invalid PowerPC scalar FP operands");
      const auto Operand = [&](unsigned I) {
        const auto &V = *E.Operands[I];
        const auto Text = exprStr(V);
        if (V.Type && V.Type->Kind == NdTypeKind::Float && V.Type->Size == 8)
          return Text;
        return "__builtin_bit_cast(double, (uint64_t)(" + Text + "))";
      };
      const auto Value = ppc::doubleSource(Mnemonic, Operand(0), Operand(1));
      return E.Type && E.Type->Kind == NdTypeKind::Float
                 ? Value
                 : "__builtin_bit_cast(uint64_t, " + Value + ")";
    }
    if (E.IntrinsicId == Intrinsic::RISCVFloating ||
        E.IntrinsicId == Intrinsic::RISCVFPControl) {
      const unsigned XLen = getTargetRegInfo(Opts.TheArch).PointerSize;
      if (!isRISCV(Opts.TheArch) || E.Operands.empty() ||
          E.Operands.front()->Kind != ExprKind::Const)
        throw std::runtime_error("invalid RISC-V FP selector");
      auto Asm = riscv::fpAssembly(E.IntrinsicId, E.Operands.front()->ConstVal,
                                   XLen, '%');
      if (!Asm || E.Operands.size() != 1 + Asm->Count)
        throw std::runtime_error("invalid RISC-V FP operands");
      std::vector<std::string> Args;
      for (unsigned I = 0; I < Asm->Count; ++I) {
        const auto &V = *E.Operands[1 + I];
        std::string Arg = exprStr(V);
        if (riscv::fpRegister(Asm->Inputs[I]) &&
            (!V.Type || V.Type->Kind != NdTypeKind::Float))
          Arg = "__builtin_bit_cast(" +
                std::string(riscv::fpNativeC(Asm->Inputs[I], XLen)) + ", (" +
                riscv::fpIntegerC(riscv::fpBytes(Asm->Inputs[I], XLen)) + ")(" +
                Arg + "))";
        Args.push_back(std::move(Arg));
      }
      std::string Result = riscv::fpSource(*Asm, Args, XLen);
      if (riscv::fpRegister(Asm->Result) &&
          (!E.Type || E.Type->Kind != NdTypeKind::Float))
        return "__builtin_bit_cast(" +
               std::string(
                   riscv::fpIntegerC(riscv::fpBytes(Asm->Result, XLen))) +
               ", " + Result + ")";
      return Result;
    }
    if (const auto *Asm = riscv::machineCounterAssembly(E.IntrinsicId)) {
      if (E.Operands.size() == 2 && E.Operands[0] && E.Operands[1] &&
          E.Operands[1]->Kind == ExprKind::Const)
        if (const auto *Counter =
                riscv::machineCounter(E.Operands[1]->ConstVal, Opts.TheArch))
          return Asm->source(*Counter, exprStr(*E.Operands[0]),
                             &E != StatementCall);
      throw std::runtime_error("invalid RISC-V machine counter update");
    }
    if (riscv::isMISAUpdate(E.IntrinsicId)) {
      if (!isRISCV(Opts.TheArch) || E.Operands.size() != 2 || !E.Operands[0] ||
          !E.Operands[1] || E.Operands[1]->Kind != ExprKind::Const ||
          !riscv::validMISAOffset(E.Operands[1]->ConstVal))
        throw std::runtime_error("invalid RISC-V misa update");
      return riscv::misaAssembly(E.IntrinsicId)
          ->source(E.Operands[1]->ConstVal, exprStr(*E.Operands[0]),
                   &E != StatementCall);
    }
    if (riscv::isMachineCSRRead(E.IntrinsicId)) {
      if (E.Operands.size() == 1 && E.Operands[0] &&
          E.Operands[0]->Kind == ExprKind::Const)
        if (const auto *CSR = riscv::machineCSR(E.Operands[0]->ConstVal,
                                                Opts.TheArch, E.IntrinsicId))
          return riscv::csrSource(CSR->Name, &E != StatementCall, "__nd_csr");
      throw std::runtime_error("invalid RISC-V machine CSR read");
    }
    if (E.IntrinsicId == Intrinsic::RISCVHPMRead) {
      if (E.Operands.size() == 1 && E.Operands[0] &&
          E.Operands[0]->Kind == ExprKind::Const)
        if (auto Read =
                riscv::hpmCounter(E.Operands[0]->ConstVal, Opts.TheArch))
          return riscv::hpmSource(*Read, &E != StatementCall);
      throw std::runtime_error("invalid RISC-V HPM counter read");
    }
    if (const auto *Read = riscv::counterRead(E.IntrinsicId)) {
      if (!Read->admits(Opts.TheArch) || !E.Operands.empty())
        throw std::runtime_error("invalid RISC-V counter read");
      return riscv::counterSource(*Read);
    }
    if (const auto D = ppc::fixedPoint(E.IntrinsicId)) {
      if (!D->admits(Opts.TheArch) || E.Operands.size() != 2 ||
          E.IntrinsicOutputs.size() != unsigned(D->Record))
        throw std::runtime_error("invalid PowerPC fixed-point operation");
      std::string Condition;
      if (D->Record) {
        Condition = varName(E.IntrinsicOutputs.front());
        if (Analysis.DeadVars.count(Condition))
          Condition.clear();
      }
      return ppc::fixedPointSource(*D, exprStr(*E.Operands[0]),
                                   exprStr(*E.Operands[1]), Condition);
    }
    if (const auto Effect = spu::effect(E.IntrinsicId)) {
      if (Opts.TheArch != Arch::SPU || !E.IntrinsicOutputs.empty() ||
          E.Operands.size() != Effect->wordInputs() + Effect->Quadwords ||
          (E.Type ? E.Type->Size : 0) != Effect->ResultBytes ||
          (Effect->takesWord() && !E.Operands[0]) ||
          (Effect->Selector &&
           (E.Operands[0]->Kind != ExprKind::Const ||
            !Effect->acceptsSelector(E.Operands[0]->ConstVal))) ||
          (E.IntrinsicId == Intrinsic::SPUCallIndirect &&
           E.Operands[0]->Kind == ExprKind::Const &&
           !spu::validPC(E.Operands[0]->ConstVal)))
        throw std::runtime_error("invalid SPU instruction effect");
      for (unsigned I = Effect->Selector; I < Effect->wordInputs(); ++I) {
        const auto &Data = E.Operands[I];
        if (!Data || !Data->Type || Data->Type->Size != spu::kWordBytes)
          throw std::runtime_error("invalid SPU word input");
      }
      for (unsigned I = 0; I < Effect->Quadwords; ++I) {
        const auto &Data = E.Operands[Effect->wordInputs() + I];
        if (!Data || !Data->Type || Data->Type->Size != spu::kQuadwordBytes)
          throw std::runtime_error("invalid SPU quadword input");
      }
    }
    if (integer_memory::owns(E.IntrinsicId)) {
      if (E.Operands.empty() || E.Operands.front()->Kind != ExprKind::Const)
        throw std::runtime_error("missing native integer memory selector");
      const uint64_t Key = E.Operands.front()->ConstVal;
      auto F = integer_memory::form(Opts.TheArch, E.IntrinsicId, Key);
      if (!F || E.Operands.size() != 1 + F->inputs())
        throw std::runtime_error("invalid native integer memory instruction");
      llvm::SmallVector<std::string, 2> Args;
      for (size_t I = 1; I < E.Operands.size(); ++I)
        Args.push_back(exprStr(*E.Operands[I]));
      return integer_memory::source(Opts.TheArch, *F, Key, Args);
    }
    if (mips::isScalarIntrinsic(E.IntrinsicId))
      return renderMIPSScalar(
          E, Opts.TheArch, MIPSScalarHelpers.at(mipsScalarHelperKey(E)),
          E.Operands.empty() ? std::nullopt : constAddress(*E.Operands[0]),
          [this, &E](const HighExpr &V, unsigned Index) {
            return Index == 0 && mips::mergeMemory(E.IntrinsicId)
                       ? addrStr(V, 0, true)
                       : exprStr(V);
          });
    if (const auto Bits = x86SaturatingLaneBits(E)) {
      const auto Helper = SaturatingLaneHelpers.find({E.IntrinsicId, *Bits});
      if (Helper == SaturatingLaneHelpers.end())
        llvm::report_fatal_error("uncollected x86 saturating lane helper");
      return renderX86SaturatingLane(
          E, Helper->second,
          [this](const HighExpr &Expr) { return exprStr(Expr); });
    }
    auto Typed = renderX86TypedIntrinsicCall(
        Opts.TheArch, E, [this](const HighExpr &Expr) { return exprStr(Expr); },
        HasCIntrinsics, Opts.Format != BinaryFormat::COFF,
        [this](Intrinsic Id, unsigned Bytes) {
          const auto It = X86FPStateHelpers.find({Id, Bytes});
          if (It == X86FPStateHelpers.end())
            llvm::report_fatal_error("uncollected x86 FP state helper");
          return It->second;
        });
    if (!Typed.empty())
      return Typed;
    // ud2 and int3 are Microsoft's __ud2 and __debugbreak only where the
    // unit includes <intrin.h>.
    if (const char *Builtin = x86GnuTrapBuiltin(E.IntrinsicId, Opts.Format))
      return std::string(Builtin) + "()";

    if (E.IntrinsicId == Intrinsic::Brk && !E.Operands.empty()) {
      const auto *Code = unwrapIntegerView(E.Operands.front().get());
      if (Opts.TheArch != Arch::AArch64 || E.Operands.size() != 1 || !Code ||
          Code->Kind != ExprKind::Const)
        throw std::invalid_argument("AArch64 BRK requires an imm16");
      return arm64BreakAtEntryC(
          Opts.Image, CurrentFunc ? CurrentFunc->Entry : 0, Code->ConstVal,
          E.DoesNotReturn ||
              isUnconditionalTrapIntrinsic(Intrinsic::Brk, Code->ConstVal));
    }

    // A trap or a breakpoint whose code the intrinsic keeps spells as its
    // builtin, which takes no code: the statement prints the instruction
    // beside it.  One with no C name runs as the instruction itself.
    // FFR transfers need the ARM renderer's physical-register clobbers.
    if (const std::string Instruction = intrinsicInstruction(E);
        !Instruction.empty() && E.IntrinsicId != Intrinsic::A64_Wrffr &&
        E.IntrinsicId != Intrinsic::A64_Rdffr) {
      const HighExpr *Operand = unwrapIntegerView(E.Operands[0].get());
      const std::optional<uint64_t> Code =
          Operand && Operand->Kind == ExprKind::Const
              ? std::optional<uint64_t>(Operand->ConstVal)
              : std::nullopt;
      const char *CName = intrinsicCName(E.IntrinsicId, Code);
      if (Opts.TheArch == Arch::AArch64 &&
          E.IntrinsicId == Intrinsic::Udf_A64 && Code == kAArch64LegacyBugWord)
        return aarch64LegacyBugC();
      if (CName && (isUnconditionalTrapIntrinsic(E.IntrinsicId, Code) ||
                    llvm::StringRef(CName) == "__builtin_debugtrap"))
        return std::string(CName) + "()";
      if (!CName) {
        if (Opts.TheArch == Arch::X86 || Opts.TheArch == Arch::X64)
          return "__asm { " + Instruction + " }";
        std::string Asm =
            "__asm__ volatile(\"" + Instruction + "\" ::: \"memory\")";
        // The C compiler cannot infer the terminal edge from inline asm.
        if (E.IntrinsicId == Intrinsic::ArmUdf && E.DoesNotReturn) {
          if (auto Failure = arm32CookieFailureC(
                  Opts.Image, CurrentFunc ? CurrentFunc->Entry : 0,
                  Instruction))
            Asm = *Failure;
          return "({ " + Asm + "; __builtin_unreachable(); })";
        }
        return Asm;
      }
    }

    if (isAArch64AddressMemoryIntrinsic(E.IntrinsicId) &&
        (Opts.TheArch != Arch::AArch64 ||
         !aarch64AddressMemoryHighShapeIsValid(E)))
      throw std::invalid_argument(kAddressMemoryMalformed);
    if (isAArch64WritebackMemoryIntrinsic(E.IntrinsicId) &&
        (Opts.TheArch != Arch::AArch64 ||
         !aarch64WritebackMemoryHighShapeIsValid(E)))
      throw std::invalid_argument(kWritebackMalformed);
    if (isAArch64PAuthLoadIntrinsic(E.IntrinsicId) &&
        (Opts.TheArch != Arch::AArch64 || !aarch64PAuthLoadHighShapeIsValid(E)))
      throw std::invalid_argument(kPAuthLoadMalformed);
    if (imageReconstructedStackMemory(E))
      return reconstructedStackMemoryText(E);

    std::optional<unsigned> LinuxSyscallArgs;
    if (E.IntrinsicId == Intrinsic::X64Syscall && E.Operands.size() == 5 &&
        E.Operands[0]) {
      const HighExpr *Number = unwrapIntegerView(E.Operands[0].get());
      if (Number && Number->Kind == ExprKind::Const)
        LinuxSyscallArgs = linuxX64SyscallArgumentCount(Number->ConstVal);
    }
    // A modeled supervisor call passes the number, then one operand per
    // argument register; a verified syscall reads only its own arguments.
    size_t FirstUnreadOperand = E.Operands.size();
    const SyscallConvention *Syscall = modeledSyscallConvention(E.IntrinsicId);
    if (Syscall && !E.Operands.empty() && E.Operands[0])
      if (const HighExpr *Number = unwrapIntegerView(E.Operands[0].get());
          Number && Number->Kind == ExprKind::Const)
        if (const auto Count =
                linuxSyscallArgumentCount(Syscall->TheArch, Number->ConstVal))
          FirstUnreadOperand = 1 + *Count;
    // An unconsumed register read is not part of the syscall's behavior. The
    // helper has a fixed six-register signature, so fill those positions with
    // zero only when the omitted expression cannot fault or have side effects.
    auto CanOmit = [&](auto &&Self, const HighExpr *Op,
                       unsigned Depth) -> bool {
      if (!Op || Depth > limits::kMaxIntegerViewUnwrapDepth)
        return false;
      Op = forwardedExpr(Op);
      if (!Op)
        return false;
      switch (Op->Kind) {
      case ExprKind::Load:
      case ExprKind::Store:
      case ExprKind::Call:
        return false;
      default:
        break;
      }
      for (const auto &Child : Op->Operands)
        if (Child && !Self(Self, Child.get(), Depth + 1))
          return false;
      return true;
    };
    std::vector<std::string> OpStrs;
    std::vector<uint16_t> OpBytes;
    for (size_t I = 0; I < E.Operands.size(); ++I) {
      const auto &Op = E.Operands[I];
      if (!Op)
        continue;
      OpBytes.push_back(Op->Type ? Op->Type->Size : 0);
      if ((isAArch64AddressMemoryIntrinsic(E.IntrinsicId) ||
           isAArch64WritebackMemoryIntrinsic(E.IntrinsicId)) &&
          I == kAddressMemoryBaseOperand)
        if (const auto It = OriginalMemoryBases.find({CurrentFunc, &E});
            It != OriginalMemoryBases.end()) {
          OpStrs.push_back(It->second);
          continue;
        }
      if (((LinuxSyscallArgs && !x64SyscallOperandRead(I, *LinuxSyscallArgs)) ||
           I >= FirstUnreadOperand) &&
          CanOmit(CanOmit, Op.get(), 0)) {
        OpStrs.push_back("0");
        continue;
      }
      if (std::string Entry = provedEntryOperandText(E, I, *Op);
          !Entry.empty()) {
        OpStrs.push_back(std::move(Entry));
        continue;
      }
      std::string Text = exprStr(*Op);
      if (Syscall)
        Text = assignedText(
            NdType::makeInt(getTargetRegInfo(Syscall->TheArch).PointerSize,
                            false),
            *Op, std::move(Text));
      OpStrs.push_back(std::move(Text));
    }

    using I = Intrinsic;
    if (E.IntrinsicId == I::A64_GetFPSR || E.IntrinsicId == I::A64_SetFPSR)
      OpStrs.insert(OpStrs.begin(), "\"FPSR\"");
    if (E.IntrinsicId == I::A64_GetFPCR || E.IntrinsicId == I::A64_SetFPCR)
      OpStrs.insert(OpStrs.begin(), "\"FPCR\"");

    bool IsFixedIntToFP = E.IntrinsicId == I::A64_ScvtfFixed ||
                          E.IntrinsicId == I::A64_UcvtfFixed;
    bool IsFixedFPToInt = E.IntrinsicId == I::A64_FcvtzsFixed ||
                          E.IntrinsicId == I::A64_FcvtzuFixed;
    if ((IsFixedIntToFP || IsFixedFPToInt) && OpStrs.size() == 2) {
      uint16_t GPRBytes = 0;
      if (IsFixedIntToFP && !E.Operands.empty() && E.Operands[0] &&
          E.Operands[0]->Type)
        GPRBytes = E.Operands[0]->Type->Size;
      else if (IsFixedFPToInt && E.Type)
        GPRBytes = E.Type->Size;

      if (GPRBytes == 4 || GPRBytes == 8)
        OpStrs.push_back(GPRBytes == 8 ? "1" : "0");
    }

    // Operands added for the intrinsic's spelling have no width.
    if (OpBytes.size() != OpStrs.size())
      OpBytes.clear();
    if (E.IntrinsicId == Intrinsic::M68KLoadFieldByte) {
      if (!m68k::validFieldByte(E, Opts.TheArch) || OpStrs.size() != 2)
        throw std::invalid_argument(m68k::MalformedFieldByte);
      return "((uint8_t)((" + OpStrs[1] + ") ? *(const uint8_t *)(uintptr_t)(" +
             OpStrs[0] + ") : 0))";
    }
    if (E.IntrinsicId == Intrinsic::M68KTestAndSet) {
      if (Opts.TheArch != Arch::M68K || E.Operands.size() != 3 ||
          OpStrs.size() != 3 || !E.Type || !E.Operands[0] || !E.Operands[1] ||
          !E.Operands[2] || E.Operands[0]->Kind != ExprKind::Const ||
          E.Operands[2]->Kind != ExprKind::Const || !E.Operands[1]->Type ||
          isAddressProvenance(E.Operands[0]->ConstProvenance) ||
          isAddressProvenance(E.Operands[2]->ConstProvenance) ||
          (E.Operands[1]->Kind == ExprKind::Const &&
           !m68k::validConstantAddress(
               E.Operands[1]->ConstVal,
               E.Operands[1]->ConstProvenance ==
                   ConstantAddressProvenance::AddressFragment)) ||
          !m68k::testAndSetShape(
              E.Type->Size, E.Operands[1]->Type->Size, E.Operands[0]->ConstVal,
              E.Operands[2]->ConstVal, E.MemoryOrdering, E.MemoryAddressSpace))
        throw std::invalid_argument(m68k::MalformedTestAndSet);
      return "__atomic_fetch_or((uint8_t *)(uintptr_t)(" + OpStrs[1] + "), " +
             std::to_string(m68k::kTestAndSetMask) + ", __ATOMIC_SEQ_CST)";
    }
    if (E.IntrinsicId == Intrinsic::X86HleState)
      return renderX86HleExpression(Opts.TheArch, E, OpStrs);
    if (isX86VirtualizationIntrinsic(E.IntrinsicId))
      return renderX86VirtualizationExpression(Opts.TheArch, E, OpStrs);
    std::string Rendered;
    if (isAArch64AddressMemoryIntrinsic(E.IntrinsicId)) {
      // A helper's C arguments have no evaluation order. Keep the original
      // sequenced expression when an input can read memory, call or fault.
      const bool PlainInputs = llvm::all_of(E.Operands, [&](const ExprPtr &Op) {
        const HighExpr *Value = forwardedExpr(Op.get());
        while (Value && Value->Kind == ExprKind::Cast &&
               Value->Operands.size() == 1)
          Value = forwardedExpr(Value->Operands.front().get());
        return Value &&
               (Value->Kind == ExprKind::Const || Value->Kind == ExprKind::Var);
      });
      if (PlainInputs) {
        const auto Instruction = *aarch64AddressMemoryInstruction(
            E.Operands[kAddressMemoryWordOperand]->ConstVal);
        const auto Helper =
            AArch64MemoryHelpers.find(Instruction.scratchWord());
        if (Helper != AArch64MemoryHelpers.end()) {
          Rendered = aarch64AddressMemoryC(
              Instruction, OpStrs[kAddressMemoryBaseOperand],
              OpStrs[kAddressMemoryIndexOperand],
              Instruction.isLoad() ? llvm::StringRef{}
                                   : OpStrs[kAddressMemoryDataOperand],
              Helper->second);
          if (Instruction.isLoad() && E.Type &&
              E.Type->Size < kAddressMemoryPointerBytes)
            Rendered = llvm::formatv(kAddressLoadCDataCast,
                                     E.Type->Size * CHAR_BIT, Rendered)
                           .str();
        }
      }
    }
    if (E.IntrinsicId == Intrinsic::ArmGBAUnspecified)
      throw std::runtime_error(gba::kUnspecifiedResult);
    if (E.IntrinsicId == Intrinsic::ArmGBASqrt) {
      if (Opts.TheArch != Arch::ARM || GBASqrtHelper.empty() ||
          OpStrs.size() != 1 || OpBytes.size() != 1 ||
          OpBytes[0] != sizeof(uint32_t) ||
          (E.Type && E.Type->Size && E.Type->Size != sizeof(uint32_t)))
        throw std::invalid_argument("invalid GBA BIOS square root");
      return GBASqrtHelper + "(" + OpStrs.front() + ")";
    }
    if (gba::isDivision(E.IntrinsicId)) {
      if (Opts.TheArch != Arch::ARM || GBADivisionHelper.empty() ||
          OpStrs.size() != 2 || OpBytes.size() != 2 ||
          OpBytes[0] != sizeof(uint32_t) || OpBytes[1] != sizeof(uint32_t) ||
          (E.Type && E.Type->Size && E.Type->Size != sizeof(uint32_t)))
        throw std::invalid_argument("invalid GBA BIOS division");
      return GBADivisionHelper + "(" + OpStrs[gba::numerator(E.IntrinsicId)] +
             ", " + OpStrs[gba::denominator(E.IntrinsicId)] + ")";
    }
    if (Rendered.empty())
      Rendered = renderIntrinsicCall(
          E.IntrinsicId, Opts.TheArch, OpStrs, E.Type ? E.Type->Size : 0,
          HasCIntrinsics, Opts.Format != BinaryFormat::COFF, OpBytes);
    if (!Rendered.empty() && E.IntrinsicId == Intrinsic::Arm7Ldrsh &&
        Opts.EmitComments && Opts.Image && E.Operands.size() == 1 &&
        E.Operands.front()->Kind == ExprKind::Const) {
      const auto At = E.Operands.front()->ConstVal;
      const auto Reg =
          Opts.Image->deviceRegisterName(At, arm7SignedHalfwordBytes(At));
      if (!Reg.empty())
        Rendered += " /* " + Reg.str() + " */";
    }
    if (!Rendered.empty() && isAArch64AddressMemoryIntrinsic(E.IntrinsicId) &&
        E.Type && E.Type->Kind == NdTypeKind::Ptr)
      return llvm::formatv(kAddressLoadCPointerCast, typeToC(E.Type), Rendered)
          .str();
    if (!Rendered.empty())
      return Rendered;
  }

  // The identifier the declarations use: a callee named like a different
  // definition takes its own, and does not run that definition.
  if (E.IntrinsicId == Intrinsic::None)
    Name = callIdentifier(E);
  const TypeRef IndirectPrototype = indirectCallFunctionType(E);
  const libc::LibCPrototype *Prototype =
      IndirectPrototype ? nullptr : calleePrototype(E);
  // A call through a parameter is named after it, but the parameter is only
  // callable in C when it is typed as a function pointer.
  bool CalleeIsTarget = false;
  if (E.IsIndirectCall && E.IndirectTarget &&
      (Name.empty() || Name == "indirect" || Name == "indirect_call" ||
       E.IndirectParamIdx >= 0 ||
       E.IndirectTarget->IntrinsicId == Intrinsic::A64_AuthBranch)) {
    CalleeIsTarget = true;
    const TypeRef ReturnType = callResultType(E);
    Name =
        indirectCalleeStr(*E.IndirectTarget, ReturnType ? ReturnType : E.Type,
                          IndirectPrototype, E.I386Regparm, Prototype);
    if (wrapsRawAArch64Calls() &&
        E.IndirectTarget->IntrinsicId != Intrinsic::A64_AuthBranch)
      Name = aarch64PAuthRawCalleeC(Name);
    if (Opts.EmitComments)
      if (const auto Found = VirtualCallees.find(&E);
          Found != VirtualCallees.end())
        Name = "(/* virtual " + functionIdentifier(Found->second.Symbol) +
               " [slot +0x" + llvm::utohexstr(Found->second.SlotOffset) +
               "] */ " + Name + ")";
  }

  // A callee defined in this file has a prototype: convert between pointer
  // and integer arguments the way the machine passed them, in the register.
  const HighFunc *Defined = calledDefinition(E);
  // A va_start forwarder takes what each call passes past its named
  // parameters, as the type the register or slot carries it in.
  const HighFunc::VaStartForwarder *VaCallee =
      Defined ? vaStartForwarder(*Defined) : nullptr;
  // Its printed signature also fixes how many arguments the call passes: a
  // value past its parameters is not read by it, and a parameter the call
  // site did not determine is an unknown value.
  const std::vector<size_t> VaCallOperands =
      VaCallee ? vaStartCallOperands(E, *Defined, *VaCallee, /*Printed=*/true)
               : std::vector<size_t>();
  const std::vector<size_t> DefinedIndices =
      VaCallee ? VaCallOperands : printedCallOperands(E);
  const size_t ArgCount =
      (VaCallee ||
       (Defined && Defined->UsesNativeVariadicStack && !DefinedIndices.empty()))
          ? DefinedIndices.size()
      : Defined && !Defined->SourceTypeHint ? emittedParamCount(*Defined)
                                            : E.Operands.size();
  if (!RegistrationCaptures.empty() && !Defined && !CalleeIsTarget &&
      ArgCount == E.Operands.size()) {
    if (Name == "_setjmp3" && RegistrationCaptures.count(&E))
      Name = ArgCount == 5 ? "__neverd_eh4_setjmp" : "__neverd_eh3_setjmp";
    else if (Name == "_longjmpex" && ArgCount == 2 && !E.IsIndirectCall) {
      if (c_stub::isRegistrationImportThunk(*Opts.Image, E.CallAddr, Name))
        Name = "__neverd_eh_resume_jump";
    }
  }
  // A function of this unit that takes AArch64 result storage in X8 is
  // called at its body; its symbol names its native entry.
  std::string S = (callsAArch64ResultBody(E, CalleeIsTarget)
                       ? kAArch64IndirectResultBodyPrefix + Name
                       : Name) +
                  "(";
  const auto Callee = debugCallee(E);
  if (Callee && !Defined)
    if (const auto Signature = libc::floatingCallArguments(
            *Callee, Opts.TheArch, Opts.Format, Dbg,
            Opts.Image && isMIPS(Opts.TheArch) && E.CallAddr
                ? Opts.Image->instructionModeAt(E.CallAddr)
                      .value_or(InstructionMode::Default)
                : InstructionMode::Default);
        Signature &&
        (Opts.TheArch == Arch::X86 || !Signature->Scalars.empty() ||
         Signature->ReturnElements) &&
        (!E.FloatingCallSignature || *E.FloatingCallSignature != *Signature))
      throw std::runtime_error("A mixed header call lost its checked ABI");
  // A routine known only by its argument counts: the call collects its
  // integer arguments first, while a libm helper such as ldexp declares its
  // floating ones first. A checked floating signature already carries source
  // order; applying this compatibility permutation again exchanges arguments.
  const std::optional<libc::LibCArity> Arity =
      !Prototype && !Defined && !E.FloatingCallSignature &&
              E.IntrinsicId == Intrinsic::None
          ? libc::libcArityForSymbol(Name, Opts.libcVariant(),
                                     getTargetRegInfo(Opts.TheArch).PointerSize)
          : std::nullopt;
  const size_t ArityIntegers = Arity ? std::max(0, Arity->IntArgs) : 0;
  const size_t ArityFloats = Arity ? std::max(0, Arity->FpArgs) : 0;
  auto OperandIndex = [&](size_t I) {
    if (I < DefinedIndices.size())
      return DefinedIndices[I];
    if (!Arity || !Arity->FpFirst || I >= ArityIntegers + ArityFloats)
      return I;
    return I < ArityFloats ? ArityIntegers + I : I - ArityFloats;
  };
  const llvm::StringRef HeaderCallee = headerDeclaredCallee(E);
  const llvm::StringRef LibraryCallee =
      !HeaderCallee.empty() ? HeaderCallee
      : !Defined && Callee && Callee->PrototypeFromCLibrary &&
              Name == Callee->Name && includesHeaderOf(Name)
          ? llvm::StringRef(Name)
          : llvm::StringRef();
  const auto VaListParameter =
      LibraryCallee.empty()
          ? std::nullopt
          : libc::vaListParameter(LibraryCallee, Opts.libcVariant());
  // Whether the argument at \p I passes to an object pointer of the routine
  // the header declares: one the unit declares no other way (HeaderCallee),
  // or a C library routine the type library declares, called by its own
  // name where the unit includes its header, at a parameter it makes a
  // pointer too, including the pointer member of a checked mixed signature.
  auto ObjectPointerAt = [&](size_t I) {
    const unsigned Index = static_cast<unsigned>(I);
    if (!HeaderCallee.empty())
      return libc::isObjectPointerParameter(HeaderCallee, Index,
                                            Opts.libcVariant());
    return Callee && Callee->PrototypeFromCLibrary && Name == Callee->Name &&
           includesHeaderOf(Name) && I < Callee->Params.size() &&
           Callee->Params[I].second &&
           Callee->Params[I].second->Kind == NdTypeKind::Ptr &&
           libc::isObjectPointerParameter(Name, Index, Opts.libcVariant());
  };
  // Whether the argument at \p I passes to a narrow string: a parameter of
  // plain char pointers of a C library routine's prototype, called by its
  // own name, or one the call model reads as such of a routine its header
  // alone declares.
  auto NarrowStringAt = [&](size_t I) {
    if (!HeaderCallee.empty())
      return libc::isCStringParameter(HeaderCallee.str(),
                                      static_cast<unsigned>(I));
    if (!Callee || !Callee->PrototypeFromCLibrary || Name != Callee->Name ||
        I >= Callee->Params.size())
      return false;
    return isCharPointer(Callee->Params[I].second);
  };
  // Whether \p Value is a narrow string of one character that zeros follow,
  // which reads as a wide one as well (`"x"` as `u"x"`), and the argument at
  // \p I passes to a parameter that debug information points to characters.
  auto OneCharacterAt = [&](size_t I, const HighExpr &Value) {
    if (Callee && !Callee->takesParamsInOrder())
      return false;
    if (!isCharPointer(Defined ? emittedParamTypeAt(*Defined, I)
                       : Callee && I < Callee->Params.size()
                           ? Callee->Params[I].second
                           : nullptr))
      return false;
    const auto Text = stringLiteral(Value.ConstVal);
    const unsigned Unit = Text ? stringLiteralUnit(*Text) : 0;
    const uint8_t *Bytes =
        Unit > 1 ? Opts.Image->readVA(Value.ConstVal, 2 * Unit) : nullptr;
    return Bytes && Bytes[0] &&
           std::all_of(Bytes + 1, Bytes + 2 * Unit,
                       [](uint8_t Byte) { return Byte == 0; });
  };
  // A fixed ELF may pass an absolute address as an ordinary integer.
  // Only a declared read of those bytes can change its spelling, and
  // only at this argument. Other uses of the same value remain numeric.
  const auto FixedText = [&](const HighExpr &Arg,
                             size_t I) -> std::optional<std::string> {
    if (!Opts.Image || !Opts.Image->isELF() ||
        !Opts.Image->numbersAreAddresses() || LibraryCallee.empty() ||
        Defined || E.IsIndirectCall)
      return std::nullopt;
    const auto *Value = unwrapIntegerView(&Arg);
    if (!Value || Value->Kind != ExprKind::Const ||
        Value->ConstProvenance != ConstantAddressProvenance::Scalar ||
        !Value->Type || Value->Type->Size != Opts.Image->getPointerSize() ||
        constAddress(Arg) != Value->ConstVal || !ObjectPointerAt(I))
      return std::nullopt;
    const va_t Addr = Value->ConstVal;
    if (!isImageDataAddress(Addr) || imageBackingAddress(Addr) ||
        ImageObjects.count(Addr))
      return std::nullopt;
    if (NarrowStringAt(I) &&
        libc::isCStringParameter(LibraryCallee.str(), static_cast<unsigned>(I)))
      return imageStringLiteral(Opts.Image, Addr, /*AllowEmpty=*/true,
                                /*Narrow=*/true, SharedRelocations);
    // fwrite reads size * count bytes. A terminator in the middle is
    // ordinary data, so a shorter literal cannot replace the buffer.
    if (I ||
        (LibraryCallee != "fwrite" && LibraryCallee != "fwrite_unlocked") ||
        E.Operands.size() != 4 || !E.Operands[1] || !E.Operands[2])
      return std::nullopt;
    const auto Size = constAddress(*E.Operands[1]);
    const auto Count = constAddress(*E.Operands[2]);
    if (!Size || !Count || !*Size || !*Count)
      return std::nullopt;
    const auto Text = imageCString(Opts.Image, Addr, SharedRelocations);
    if (Text && Text->UnitBytes == 1 && *Size <= Text->Bytes / *Count &&
        Opts.Image->readOnlyAfterRelocations(Addr, Text->Bytes))
      return Text->Literal;
    return std::nullopt;
  };
  const MsvcCallee *Msvc = msvcMember(Name);
  // A call through a typed member that points to a function passes the
  // parameters its type declares (debugCallArgLimit), as their types.
  const TypeRef SlotFunction =
      !Defined && !Callee && E.IsIndirectCall && E.IndirectTarget
          ? typedSlotFunction(*E.IndirectTarget)
          : nullptr;
  // A callee printed in this file fixes the count by its signature; otherwise
  // debug info and MSVC member knowledge may trim ABI-only extra operands.
  size_t PrintedArgs =
      Defined && !Defined->SourceTypeHint ? ArgCount : debugCallArgLimit(E);
  // So does a known external function's declaration.
  const auto Declared = plainDeclarationArity(E);
  if (Declared)
    PrintedArgs = std::max(PrintedArgs, *Declared);
  const bool SourceRecord =
      Callee && sourceRecordCallee(Name, *Callee, Defined);
  const auto RecordCall =
      SourceRecord ? libc::recordCallArguments(*Callee, Opts.TheArch,
                                               Opts.Format, Opts.libcVariant())
                   : std::nullopt;
  if (SourceRecord &&
      (Callee->PrototypeFromHeader || Callee->PrototypeFromCLibrary) &&
      !RecordCall && libc::hasRecordCallParameters(*Callee, Opts.libcVariant()))
    throw std::runtime_error("The header's record call ABI is unsupported");
  if (RecordCall)
    PrintedArgs = RecordCall->Parameters.size();
  // Whether the code of \p Callee, a definition this unit prints, reads its
  // parameter \p Index anywhere, or may hand it to a callee no operation
  // names.
  const auto ReadsParameter = [&](const HighFunc &Callee, size_t Index) {
    bool Reads = false;
    const HighStmt *Save =
        variadicIntegerRegisterSave(Callee, Opts.TheArch, Index);
    HighExprSet Seen;
    walkStmts(Callee.Body, [&](const HighStmt &Stmt) {
      if (&Stmt == Save)
        return;
      forEachExprAndFilter(Stmt, [&](const ExprPtr &Root) {
        std::vector<const HighExpr *> Pending{Root.get()};
        while (!Reads && !Pending.empty()) {
          const HighExpr *Value = Pending.back();
          Pending.pop_back();
          if (!Value || !Seen.insert(Value).second)
            continue;
          // A call through a pointer passes on whatever the argument
          // registers hold, the ones its recovered list leaves out too.
          Reads =
              (Value->Kind == ExprKind::Call && Value->IsIndirectCall) ||
              ((Value->Kind == ExprKind::Var || Value->Kind == ExprKind::Phi) &&
               Value->Var.Kind == MedVar::Param &&
               Value->Var.Id == static_cast<int>(Index));
          Value->forEachChildExpr(
              [&](const ExprPtr &Child) { Pending.push_back(Child.get()); });
        }
      });
    });
    return Reads;
  };
  // Whether \p Param arrives in a register that also returns an integer: a
  // callee that leaves it alone hands the argument back as part of a
  // result its caller may read (an ARM32 callee returning R1 as passed).
  const auto CarriesAResult = [&](const HighParam &Param) {
    if (Param.RegOff == kNoParamReg)
      return false;
    const auto &TRI = getTargetRegInfo(Opts.TheArch);
    const uint16_t Size =
        Param.Type && Param.Type->Size ? Param.Type->Size : TRI.PointerSize;
    const uint64_t Wide = TRI.findWideReg(Param.RegOff, Size).first;
    return llvm::any_of(TRI.IntReturnRegs, [&](uint64_t Register) {
      return TRI.findWideReg(Register, TRI.PointerSize).first == Wide;
    });
  };
  // An argument that is only available on some paths: where its text starts
  // and the flag that says so.
  size_t DeferredBegin = 0;
  std::string DeferredFlag;
  const auto CloseDeferred = [&] {
    if (DeferredFlag.empty())
      return;
    S = S.substr(0, DeferredBegin) + "(" + DeferredFlag + " ? (" +
        S.substr(DeferredBegin) + ") : 0)";
    DeferredFlag.clear();
  };
  llvm::StringRef External;
  if (Opts.Format == BinaryFormat::COFF && !Defined && !E.IsIndirectCall &&
      !userDeclaresCallee(Name))
    External = Name;
  // The supported CRT calls have an integer prefix in source order.
  const auto Printf = RecordCall || (Arity && Arity->FpFirst)
                          ? c_detail::WindowsPrintfCall{PrintedArgs}
                          : printfArguments(E, External, PrintedArgs);
  PrintedArgs = Printf.Printed;
  const bool HasArgumentText = !CallArgumentTexts.empty() &&
                               (Defined || !External.empty()) &&
                               PrintedArgs == E.Operands.size();
  // The scalar signature the call is bound to, where that declares the callee.
  std::optional<FloatingCallTypes> Bound;
  if (!Defined && !Prototype && HeaderCallee.empty() &&
      (!Callee || !positionalDebugSignature(*Callee, &E)))
    if (Bound = boundCallTypes(E); !boundCallDeclares(Name, Bound))
      Bound.reset();
  // The string an argument points to reads beside it, before the comma.
  std::string Note;
  for (size_t I = 0; I < PrintedArgs; ++I) {
    CloseDeferred();
    S += Note;
    Note.clear();
    if (I > 0)
      S += ", ";
    if (RecordCall &&
        (libc::isRecordCallParameter(*Callee, I, Opts.libcVariant()) ||
         RecordCall->Parameters[I].Pieces.size() > 1)) {
      const TypeRef &Type = Callee->Params[I].second;
      const std::string Spelling =
          libc::isRecordCallParameter(*Callee, I, Opts.libcVariant())
              ? c_detail::recordCallType(Type, Opts)
              : typeToC(Type);
      S += c_detail::recordCallArgument(
          Spelling, RecordCall->Parameters[I], Opts.TheArch,
          [&](const IntegerCallArgumentPiece &Piece) {
            const unsigned Index = Piece.Argument;
            if (Index >= E.Operands.size() || !E.Operands[Index])
              throw std::runtime_error("A record call argument is incomplete");
            if (Piece.CarrierBytes &&
                (!E.Operands[Index]->Type ||
                 E.Operands[Index]->Type->Size < Piece.CarrierBytes))
              throw std::runtime_error(
                  "A record call argument lost its physical word");
            return exprStr(*E.Operands[Index]);
          });
      continue;
    }
    ExprPtr Missing;
    const size_t Source = RecordCall
                              ? RecordCall->Parameters[I].Pieces[0].Argument
                              : OperandIndex(I);
    const HighExpr *Op =
        Source < E.Operands.size() ? E.Operands[Source].get() : nullptr;
    if (!Op) {
      // Keep absent required operands on the same failure and type-conversion
      // path as explicit unknowns, including pointer parameters. A
      // destructor's synthetic prototype declares a `this` a call passes no
      // value for where its callee reads none, as one with nothing to
      // destroy: the call's arguments are those its callee reads, and such a
      // parameter takes zero.
      Missing = !Defined && msvcMember(Name) ? HighExpr::makeConst(0, 8)
                                             : HighExpr::makeUndef(8);
      Op = Missing.get();
    }
    // A variadic callee saves an argument register the call never set, and
    // va_arg reads no more arguments than a caller passes: no defined run
    // observes it, and it passes as zero, unless its literal format reads it
    // after all (ReadUnknownArgument).  So does a declared parameter the
    // callee's code never reads (unreadDeclaredParams), and any parameter
    // its converted code never names: bash's own glob_pattern_p takes the
    // quote flag of glibc's declaration and never reads it.
    if (Defined && isUnknownCallOperand(Op) &&
        !ReadUnknownArgument::is(Op->Var) &&
        (Defined->IsVariadic || I >= emittedParamIndices(*Defined).size() ||
         (!RecordCall && Defined->ConversionFailure.empty() &&
          !Defined->AnalysisOnly && Source < Defined->Params.size() &&
          !isMeaningfulEntryRegister(Op) &&
          !CarriesAResult(Defined->Params[Source]) &&
          !ReadsParameter(*Defined, Source)))) {
      Missing = HighExpr::makeConst(
          0, Op->Type && Op->Type->Size ? Op->Type->Size : 8);
      Op = Missing.get();
    }
    // A register only some paths to the call set is known on those alone
    // (`v_known ? v : unknown`).  Where the callee's code never reads the
    // parameter, nothing observes the others: it passes the value where it
    // has one, and zero as an unread parameter does where it has none.
    // Saving an unnamed argument alone has the same rule as an unset
    // variadic register above. Other reads, including indirect calls, count.
    llvm::SaveAndRestore<bool> Unobserved(ReadingDeferredPayload,
                                          ReadingDeferredPayload);
    if (const HighExpr *Value = peelIntegerViewOps(Op);
        Defined && !RecordCall && Defined->ConversionFailure.empty() &&
        !Defined->AnalysisOnly && Source < Defined->Params.size() && Value &&
        (Value->Kind == ExprKind::Var || Value->Kind == ExprKind::Phi))
      if (const auto Flag =
              DeferredUnknownFlags.find(copyForwardName(varName(Value->Var)));
          Flag != DeferredUnknownFlags.end() && !ReadingDeferredPayload &&
          !ReadsParameter(*Defined, Source)) {
        DeferredBegin = S.size();
        DeferredFlag = deferredReadTest(Flag->first);
        ReadingDeferredPayload = true;
      }
    // <excpt.h>'s GetExceptionInformation() points to its own
    // EXCEPTION_POINTERS, which the callee may take as a record of the unit's
    // own: the pointer converts through void *.
    if (Op->Kind == ExprKind::Call && !Op->IsIndirectCall &&
        Op->CallTarget == "GetExceptionInformation") {
      const TypeRef Parameter = Defined ? emittedParamTypeAt(*Defined, I)
                                : Callee && I < Callee->Params.size()
                                    ? Callee->Params[I].second
                                    : nullptr;
      if (Parameter && Parameter->Kind == NdTypeKind::Ptr &&
          Parameter->Pointee &&
          Parameter->Pointee->Kind == NdTypeKind::Struct) {
        S += "(void *)GetExceptionInformation()";
        continue;
      }
    }
    if (HasArgumentText && Source == I) {
      if (auto It = CallArgumentTexts.find({&E, static_cast<unsigned>(I)});
          It != CallArgumentTexts.end()) {
        Note.clear();
        S += SourceRecorder && CurrentFunc
                 ? SourceRecorder->expression(CurrentFunc->Entry, *Op,
                                              It->second)
                 : It->second;
        continue;
      }
    }
    // At a proved CRT format operand only the bytes through NUL are
    // read. The same address can also escape, including via %p in this
    // call. Keep the complete object at those other uses.
    if (Source == I && I + 1 == Printf.Fixed && NarrowStringAt(I))
      if (auto Addr = constAddress(*Op))
        if (auto Text = imageStringLiteral(
                Opts.Image, *Addr, /*AllowEmpty=*/false,
                /*Narrow=*/true, SharedRelocations, &SymbolSizes)) {
          S += SourceRecorder && CurrentFunc
                   ? SourceRecorder->expression(CurrentFunc->Entry, *Op, *Text)
                   : *Text;
          continue;
        }
    // A Go string passes its address and then its length, and has no
    // terminator: the length the call passes beside the address ends the
    // text the note reads, which would otherwise run on into the next
    // string of the image's string data.
    std::optional<uint64_t> Count;
    if (!RecordCall && I + 1 < PrintedArgs && Opts.Image &&
        Opts.Image->ExceptionMetadata.GoModule)
      if (const size_t Next = OperandIndex(I + 1);
          Next < E.Operands.size() && E.Operands[Next])
        if (const HighExpr *Length = unwrapIntegerView(E.Operands[Next].get());
            Length && Length->Kind == ExprKind::Const &&
            (Length->ConstProvenance == ConstantAddressProvenance::Scalar ||
             Length->ConstProvenance == ConstantAddressProvenance::Unknown))
          Count = Length->ConstVal;
    Note = stringArgumentNote(*Op, External, I, Count);
    if (const auto *Expected = Printf.argument(I)) {
      if (Expected->Split) {
        const auto &Upper = *E.Operands[++I];
        if (const auto *Result = printfPairResult(*Op, Upper);
            Result && !SubstitutedVarNames.count(Result->Var.Id) &&
            !isUnknownCallOperand(Result) &&
            !ValueForward.count(copyForwardName(varName(Result->Var)))) {
          S += c_detail::printfArgument(*Expected, exprStr(*Result), false);
          continue;
        }
        const auto Low = exprStr(*Op);
        S += c_detail::printfWordPair(*Expected, Low, exprStr(Upper));
        continue;
      }
      const auto *Value = printfValue(Op, *Expected);
      MemoryLoadDestination Read;
      if (Value->Kind == ExprKind::Load)
        Read.IntegerView = printfIntegerView(*Value, *Expected);
      const auto Text = exprStr(*Value, 0, &Read);
      // Unlike the register type, this also accounts for the declaration of
      // an existing local, or the expression forwarded in its place.
      if (auto Printed = printedIntegerType(*Value);
          Printed && c_detail::printfIntegerSign(*Expected, Printed->first) ==
                         Printed->second) {
        S += c_detail::printfTypedArgument(*Expected, Text);
        continue;
      }
      S += c_detail::printfArgument(*Expected, Text,
                                    printsPointer(*Value, Text));
      continue;
    }
    if (const auto Text = FixedText(*Op, I)) {
      S += *Text;
      continue;
    }
    // A string its parameter reads narrow prints as a narrow literal.
    const HighExpr *NarrowLiteral = nullptr;
    if (const HighExpr *Value = unwrapIntegerView(Op);
        Value && Value->Kind == ExprKind::Const &&
        (NarrowStringAt(I) || OneCharacterAt(I, *Value)) &&
        NarrowStringOperands.insert(Value).second)
      NarrowLiteral = Value;
    const auto Unmark = llvm::make_scope_exit([&] {
      if (NarrowLiteral)
        NarrowStringOperands.erase(NarrowLiteral);
    });
    // A va_start forwarder passing its own va_list on passes C's.
    if (const HighFunc::VaStartForwarder *Va = currentVaStart();
        Va && E.CallSiteAddr &&
        Va->Passes.count({E.CallSiteAddr, static_cast<unsigned>(Source)})) {
      const TypeRef Expected =
          Defined && (!VaCallee || I < VaCallee->NamedParams)
              ? emittedParamTypeAt(*Defined, I)
              : nullptr;
      // System V x86-64's va_list is an array of its one record, whose
      // decayed pointer the machine passes: a parameter the unit declares
      // an object pointer of another type takes it converted.  The type
      // library renders a va_list parameter `char *` (the PLT stub of
      // __isoc23_vfscanf takes one), which a va_list type there would spare.
      const bool OtherPointer = Expected && Expected->Kind == NdTypeKind::Ptr &&
                                Expected->Pointee &&
                                Expected->Pointee->Kind != NdTypeKind::Void &&
                                Expected->Pointee->Kind != NdTypeKind::Func;
      S += Expected && Expected->Kind == NdTypeKind::Int
               ? "(" + typeToC(Expected) + ")(uintptr_t)" + VaListName
           : OtherPointer ? "(" + declaredAs(Expected, "") + ")" + VaListName
                          : VaListName;
      continue;
    }
    // A recovered machine word does not have the C header's va_list type.
    // Keep an actual va_start forwarder above in its existing C form.
    if (VaListParameter && I == *VaListParameter && Op->Type &&
        (Op->Type->Kind == NdTypeKind::Int ||
         Op->Type->Kind == NdTypeKind::Ptr)) {
      S += c_detail::vaListArgument(Opts.TheArch, Opts.Format, exprStr(*Op),
                                    MemoryIdentifiers.allocate("va_argument"));
      continue;
    }
    if (VaCallee && I >= VaCallee->NamedParams &&
        Source < Defined->Params.size() && Defined->Params[Source].Type) {
      const TypeRef &Carrier = Defined->Params[Source].Type;
      // A register the call left unset between ones it set passes nothing
      // the callee reads: zero, of the type the register carries.
      if (vaStartUnknownOperand(Op)) {
        S += Carrier->Kind == NdTypeKind::Float ? "0.0" : "0";
        continue;
      }
      // A vector register passes its low double as one.  An integer
      // register or a stack slot passes the machine word printed below: no
      // parameter type converts a variadic argument, so its text must have
      // the word's width already.
      if (Carrier->Kind == NdTypeKind::Float) {
        S += exprStrAsTypedArg(*Op, Carrier);
        continue;
      }
    }
    if (const HighExpr *Imm = unwrapIntegerView(Op)) {
      if ((Imm->Kind == ExprKind::Var || Imm->Kind == ExprKind::Phi)) {
        const std::string Fwd = copyForwardName(varName(Imm->Var));
        if (auto It = ValueForward.find(Fwd);
            It != ValueForward.end() && It->second &&
            It->second->Kind == ExprKind::Const)
          Imm = It->second;
      }
      if (Imm->Kind == ExprKind::Const) {
        if (TypeRef EnumTy = enumTypeForCallArg(E, I, Imm->ConstVal)) {
          if (auto Name = enumeratorDisplay(EnumTy, Imm->ConstVal)) {
            S += *Name;
            continue;
          }
        }
      }
    }
    if (Callee) {
      // A callee this file defines takes what its prototype declares.  A
      // record or a typedef the header declaring the callee defines, which
      // the unit does not name (bionic's long time_t, where the unit's
      // exact widths say int32_t), is reached through void *, which
      // converts to it.
      const TypeRef Declared =
          !Defined && Callee->takesParamsInOrder() && I < Callee->Params.size()
              ? Callee->Params[I].second
              : nullptr;
      const bool Array = Declared && Declared->Kind == NdTypeKind::Array;
      TypeRef Expected =
          Defined ? emittedParamTypeAt(*Defined, I)
          : IndirectPrototype && I < IndirectPrototype->ParamTypes.size()
              ? IndirectPrototype->ParamTypes[I]
              : expectedDebugCallArgType(*Callee, I, &E);
      // An array parameter is the pointer to its element that C passes.
      if (!Expected && Array)
        Expected = NdType::makePtr(Declared->ElemType);
      // A record the header passes by value which the call model says takes
      // an object pointer is a transparent union of pointers (glibc's
      // __CONST_SOCKADDR_ARG under _GNU_SOURCE): it takes one as void *, as
      // it takes no integer and no pointer to another record.  An import the
      // unit declares under another identifier takes its own declaration's.
      const bool PointerUnion =
          Declared && Declared->Kind == NdTypeKind::Struct &&
          !Declared->IsEnum && Callee->PrototypeFromCLibrary &&
          Name == Callee->Name && headerTypeOfCallee(E, Declared) &&
          libc::isObjectPointerParameter(Callee->Name, static_cast<unsigned>(I),
                                         Opts.libcVariant());
      if (PointerUnion)
        Expected = NdType::makePtr();
      // Any other record the header passes by value, which the machine
      // carries in the integer register its bytes fill (<arpa/inet.h>'s
      // inet_ntoa takes a struct in_addr), takes that integer's bits.  The
      // record is spelled as the unit declares it: by its typedef, or by its
      // tag where the definitions say whether it is a union.
      if (Declared && Declared->Kind == NdTypeKind::Struct &&
          !Declared->IsEnum && !PointerUnion && Callee->PrototypeFromCLibrary &&
          Name == Callee->Name && headerTypeOfCallee(E, Declared) &&
          llvm::is_contained(std::initializer_list<uint64_t>{1, 2, 4, 8},
                             Declared->Size) &&
          Declared->Size <= pointerBytes(Opts.TheArch) && Op->Type &&
          Op->Type->Kind == NdTypeKind::Int &&
          Op->Type->Size >= Declared->Size) {
        const std::string Record = cNamedTypeSpelling(Declared->SourceName);
        const auto Tag = RecordDefinitions.Tags.find(Record);
        const std::string Spelled =
            RecordTypedefs.count(Record) ? Record
            : Tag != RecordDefinitions.Tags.end()
                ? std::string(Tag->second ? "union " : "struct ") + Record
                : std::string();
        if (!Spelled.empty()) {
          S += "__builtin_bit_cast(" + Spelled + ", (" +
               typeToC(NdType::makeInt(static_cast<uint16_t>(Declared->Size),
                                       false)) +
               ")(" + exprStr(*Op) + "))";
          continue;
        }
      }
      if (Expected) {
        // The pointer to a typedef, or the array a parameter declares
        // (jmp_buf), converts explicitly, as no pointer of the unit's own
        // types does.
        const bool Typedef =
            Array || (Expected->Kind == NdTypeKind::Ptr && Expected->Pointee &&
                      Expected->Pointee->Kind == NdTypeKind::Int &&
                      !Expected->Pointee->TypedefName.empty());
        const bool Header =
            !Defined && headerTypeOfCallee(E, Array ? Declared : Expected);
        const TypeRef HeaderPointer = Header ? Expected : nullptr;
        if (Header)
          Expected = Expected->Kind == NdTypeKind::Ptr || Array
                         ? NdType::makePtr()
                         : nullptr;
        if (Expected) {
          // A function this unit defines declares the parameter by the
          // typedef the local types define (nftw's __nftw_func_t), which an
          // argument converts to as well: its type's structure, whose
          // pointers the unit spells void *, would not match.
          std::optional<std::string> Spelled =
              Defined && Expected->Kind != NdTypeKind::Array
                  ? declaredTypedef(Expected)
                  : std::nullopt;
          // A direct call converts to the declaration the unit gives its
          // callee under the identifier it calls (portableExternDeclaration);
          // a call through a pointer has none of its own, and converts to
          // its callee's portable declaration.
          const llvm::StringRef Declared = CalleeIsTarget
                                               ? llvm::StringRef(Callee->Name)
                                               : llvm::StringRef(Name);
          if (!Defined &&
              (CalleeIsTarget ||
               !portableExternDeclaration(*Callee, Declared).empty()))
            if (const auto Portable = c_library::portableScalarParameterType(
                    *Callee, Declared, I);
                !Portable.empty())
              Spelled = Portable.str();
          // A selected source declaration can spell an integer pointee as
          // long while the machine carrier and local fields use int32_t.
          // Equal widths do not make those C pointer types compatible. The
          // admitted portable declaration owns its qualifiers and spelling;
          // an object pointer converts through void * to that exact type.
          const bool PortablePointer =
              !Defined && Expected->Kind == NdTypeKind::Ptr &&
              Expected->Pointee && Expected->Pointee->Kind == NdTypeKind::Int &&
              llvm::StringRef(Expected->Pointee->SourceName)
                  .starts_with("__typeof__(__builtin_choose_expr(") &&
              !portableExternDeclaration(*Callee, Name).empty();
          // Those declarations convert as they say; any other the unit
          // declares takes an object pointer of another type by a cast to
          // its parameter's.
          const bool OwnConversion =
              (Header && Typedef) || PointerUnion || PortablePointer;
          std::string Text = exprStrAsTypedArg(*Op, Expected, Spelled,
                                               /*Declared=*/!OwnConversion);
          if (OwnConversion && Text != "0" &&
              !llvm::StringRef(Text).starts_with("(void*)"))
            Text =
                "(void*)" +
                std::string(printsAsInteger(*Op, Text) ? "(uintptr_t)" : "") +
                castOperand(Text);
          else if (HeaderPointer && !OwnConversion)
            Text = headerRecordArgument(*Op, std::move(Text), HeaderPointer);
          // A C library routine the header declares, called by its own name,
          // takes a function-pointer argument converted to the type the
          // header gives the parameter, as a header callee's does below: the
          // type library's function type keeps no const (qsort's `int
          // (*)(const void *, const void *)`).  An import the unit declares
          // under another identifier takes its own declaration's type.
          if (const std::optional<std::string_view> Function =
                  !Defined && Callee->PrototypeFromCLibrary &&
                          Name == Callee->Name && libc::headerFor(Name) &&
                          Expected->Kind == NdTypeKind::Ptr &&
                          Expected->Pointee &&
                          Expected->Pointee->Kind == NdTypeKind::Func
                      ? libc::functionPointerParameter(
                            Name, static_cast<unsigned>(I), Opts.libcVariant())
                      : std::nullopt) {
            const HighExpr *Value = unwrapIntegerView(Op);
            if (!Value)
              Value = Op;
            if (Value->Kind != ExprKind::Const || Value->ConstVal != 0) {
              const std::string Raw = exprStr(*Value);
              Text = "(" + std::string(*Function) + ")" +
                     (printsAsInteger(*Value, Raw) ? "(uintptr_t)" : "") +
                     castOperand(Raw);
            }
          }
          S += Text;
          continue;
        }
      }
    }
    // Non-positional debug information cannot declare this flat call. The
    // recovered scalar prototype used by writeForwardDecls owns its argument
    // conversions even when the original source signature is also known.
    if (!Defined && E.SourceCalleeType &&
        I < E.SourceCalleeType->ParamTypes.size() &&
        (!Callee || !positionalDebugSignature(*Callee, &E))) {
      S += exprStrAsTypedArg(*Op, E.SourceCalleeType->ParamTypes[I]);
      continue;
    }
    if (SlotFunction && I < SlotFunction->ParamTypes.size() &&
        SlotFunction->ParamTypes[I]) {
      S += exprStrAsTypedArg(*Op, SlotFunction->ParamTypes[I]);
      continue;
    }
    if (Bound) {
      S += exprStrAsTypedArg(*Op, Bound->Parameters[I]);
      continue;
    }
    // A special member the unit defines takes the parameters its
    // definition declares, not the synthetic prototype's `this` record,
    // which nothing then declares.
    if (Msvc && !Defined) {
      // The assignment prototype declares both the receiver and the
      // source as pointers to the same class. Convert even a byte pointer
      // to the declared object type, as for a debug prototype.
      const bool Object = msvcTypesCallArgAsPointer(*Msvc, I);
      if (const TypeRef Expected =
              Object ? msvcSyntheticThis(msvcMemberStem(Name), *Msvc)
                     : msvcExpectedCallArgType(*Msvc, I)) {
        S += exprStrAsTypedArg(*Op, Expected, std::nullopt,
                               /*Declared=*/Object);
        continue;
      }
    }
    if (const HighExpr *SlotAddr = unwrapIntegerView(Op)) {
      if (auto Slot = namedFrameSlot(*SlotAddr)) {
        S += "&" + *Slot;
        continue;
      }
      if (SlotAddr->Kind == ExprKind::Addr) {
        S += exprStr(*SlotAddr);
        continue;
      }
    }
    // Untyped call immediates keep the ABI widening in HighIR
    // (`(int64_t)(uint32_t)1`). Print the constant; sanitizer wrapping
    // stays on returns, not on these call-site immediates. A ValueForwarded
    // readonly load (`t = *0x...`) still prints as that immediate.
    auto Immediate = [&](auto &&Self, const HighExpr &Arg,
                         unsigned Depth) -> const HighExpr * {
      if (Depth > limits::kMaxIntegerViewUnwrapDepth)
        return nullptr;
      const HighExpr *Inner = unwrapIntegerView(&Arg);
      if (!Inner)
        return nullptr;
      if (Inner->Kind == ExprKind::Const)
        return Inner;
      if (Inner->Kind == ExprKind::Var || Inner->Kind == ExprKind::Phi) {
        const std::string Name = copyForwardName(varName(Inner->Var));
        if (auto Fwd = ValueForward.find(Name);
            Fwd != ValueForward.end() && Fwd->second)
          return Self(Self, *Fwd->second, Depth + 1);
      }
      if (Inner->Kind == ExprKind::Load && !Inner->Operands.empty() &&
          Inner->Operands[0]) {
        if (auto VA = constAddress(*Inner->Operands[0])) {
          const uint16_t Size = Inner->Type ? Inner->Type->Size : 0;
          if (foldReadonlyScalar(*VA, Size))
            return Inner;
        }
      }
      return nullptr;
    };
    const HighExpr *Imm = Immediate(Immediate, *Op, 0);
    // A string object or a function passes as the pointer it is in C where
    // the parameter takes one.
    const HighExpr *PointerArgument = nullptr;
    if (const auto Object = stringObjectArgument(*Op)) {
      const ImageObject &String = *Object->second;
      const ImageCString &Text =
          String.String ? *String.String : *String.PointsTo;
      if (takesPointerArgument(E, I, Text.UnitBytes == 1) &&
          PointerArgumentOperands.insert(Object->first).second)
        PointerArgument = Object->first;
    } else if (const HighExpr *Function = functionAddressArgument(*Op);
               Function && takesPointerArgument(E, I, false) &&
               PointerArgumentOperands.insert(Function).second) {
      PointerArgument = Function;
    }
    // A floating parameter of the callee's prototype takes the bits.
    TypeRef FloatParam = Defined ? emittedParamTypeAt(*Defined, I) : nullptr;
    if (!FloatParam && Prototype && I < Prototype->ParamCount) {
      if (Prototype->Params[I] == "double")
        FloatParam = NdType::makeFloat(sizeof(double));
      else if (Prototype->Params[I] == "float")
        FloatParam = NdType::makeFloat(sizeof(float));
    }
    // A routine known by its argument counts takes its floating arguments
    // after its integer ones, as the call collects them.
    if (!FloatParam && Arity && Source >= ArityIntegers &&
        Source < ArityIntegers + ArityFloats)
      FloatParam =
          NdType::makeFloat(Arity->FpIsFloat ? sizeof(float) : sizeof(double));
    // A floating argument no parameter types, such as a double a formatted
    // call passes past its format (MedOp::ExactFloatInputs), passes as its
    // own value: bits it reads from read-only data print as that constant
    // (`2.5`).  The integer immediate the bits make would travel in an
    // integer register.
    if (!FloatParam && Op->Type && Op->Type->Kind == NdTypeKind::Float)
      FloatParam = Op->Type;
    if (FloatParam && FloatParam->Kind == NdTypeKind::Float) {
      if (PointerArgument)
        PointerArgumentOperands.erase(PointerArgument);
      S += exprStrAsTypedArg(*Op, FloatParam);
      continue;
    }
    // A separate store of the outgoing word can require the image's
    // original array. Its format use still reads exactly the literal.
    const auto Format = I == 0 && Source == 0 && !RecordCall &&
                                !E.Operands.empty() && Op == E.Operands[0].get()
                            ? localPrintFormat(E)
                            : std::nullopt;
    if (Format)
      Note.clear();
    std::string Arg = Format ? *Format : exprStr(Imm ? *Imm : *Op);
    if (PointerArgument)
      PointerArgumentOperands.erase(PointerArgument);
    // A signed result of at least an int's width passes the same register
    // bits as its unsigned carrier, unless a prototype widens it.
    const TypeRef DefinedParam =
        Defined ? emittedParamTypeAt(*Defined, I) : nullptr;
    const bool OpenInteger = !PointerArgument && !DefinedParam &&
                             (!Prototype || I >= Prototype->ParamCount) &&
                             Op->Type && Op->Type->Kind == NdTypeKind::Int;
    // No prototype converts this argument to the machine word the IR carries.
    // A bare -1 is an int; default argument promotions cannot make it a
    // 64-bit all-ones value. Keep the complete expression, including any
    // narrowing or zero/sign extension, before selecting its wide C carrier.
    // Small non-negative literals need the same carrier: an int stack
    // argument need not initialize the upper bytes a word-sized callee reads.
    // Strings and addresses already pass as pointers and keep their spelling.
    if (Imm && OpenInteger && Op->Type->Size > 4) {
      // An image constant may already print as a pointer or uintptr_t,
      // whose width is the machine word's. Preserve that representation.
      const bool PointerCarrier =
          Op->Type->Size == pointerBytes(Opts.TheArch) &&
          (printsAsPointer(Arg) ||
           llvm::StringRef(Arg).starts_with("(uintptr_t)") ||
           printsPointer(*Imm, Arg));
      if (!PointerCarrier)
        Arg = "(" + typeToC(Op->Type) + ")" + castOperand(exprStr(*Op));
    }
    // A pointer parameter of a definition in this unit takes the address
    // bits, just like a typed external call. A narrower signed argument
    // must still widen before the conversion to uintptr_t below.
    if (!Imm && !PointerArgument && Op->Type && Op->Type->Size >= 4 &&
        (!DefinedParam ||
         (DefinedParam->Kind == NdTypeKind::Int &&
          DefinedParam->Size <= Op->Type->Size) ||
         (DefinedParam->Kind == NdTypeKind::Ptr &&
          Op->Type->Size == pointerBytes(Opts.TheArch))))
      if (auto Carrier = unsignedCarrierText(*Op, 0))
        Arg = *Carrier;
    // Forwarding a stack argument can remove the assignment that narrowed
    // it. A wider C name would pass the whole word, moving later arguments
    // on ABIs that pack the stack. Restore the read before C promotes it.
    if (!Imm && OpenInteger && isPlainInteger(Op->Type))
      if (auto Printed = printedIntegerType(*Op);
          Printed && Printed->first > Op->Type->Size)
        Arg = "(" + typeToC(Op->Type) + ")" + castOperand(Arg);
    // An integer narrower than a pointer widens before it converts to one, as
    // does the int an unknown value prints as.
    const bool WidensToPointer =
        !PointerArgument && Op->Type &&
        ((Op->Type->Kind == NdTypeKind::Int &&
          Op->Type->Size < pointerBytes(Opts.TheArch)) ||
         isUnknownCallOperand(Op));
    // A routine with a known prototype takes its pointer parameters through
    // casts of the values the machine passed; C converts its integer
    // parameters itself.
    if (Prototype && I < Prototype->ParamCount) {
      const std::string Param = prototypeType(Prototype->Params[I]);
      const HighExpr *Value = unwrapIntegerView(Op);
      const bool Null =
          Value && Value->Kind == ExprKind::Const && Value->ConstVal == 0;
      const bool Converts =
          !Arg.empty() && Arg.front() == '"' && libc::takesStringLiteral(Param);
      if (libc::isPointerType(Param)) {
        // An address its integer view carries passes as the pointer it is.
        llvm::StringRef Address(Arg);
        if (Address.consume_front("(uintptr_t)") && Address.starts_with("&") &&
            castOperand(Address.str()) == Address)
          Arg = Param == "const void *" ? Address.str()
                                        : "(" + Param + ")" + Address.str();
        else if (!Null && !Converts)
          Arg = "(" + Param + ")" + (WidensToPointer ? "(uintptr_t)" : "") +
                castOperand(Arg);
      } else if (Op->Type && Op->Type->Kind == NdTypeKind::Ptr) {
        Arg = "(" + Param + ")" + uintptrOperand(Arg);
      }
    }
    // A standard function's function-pointer parameter takes the value
    // converted to the type its header declares: a recovered function's
    // signature is not the one the parameter names.
    if (!HeaderCallee.empty())
      if (const auto Type = libc::functionPointerParameter(
              HeaderCallee, static_cast<unsigned>(I), Opts.libcVariant())) {
        const HighExpr *Value = unwrapIntegerView(Op);
        if (!Value || Value->Kind != ExprKind::Const || Value->ConstVal != 0)
          Arg = "(" + std::string(*Type) + ")" +
                (WidensToPointer ? "(uintptr_t)" : "") + castOperand(Arg);
      }
    // Its object pointer parameter takes a machine integer converted to a
    // pointer, which C does not do itself; any object pointer converts on.
    if (!PointerArgument && ObjectPointerAt(I) &&
        printsAsInteger(Imm ? *Imm : *Op, Arg))
      Arg = llvm::StringRef(Arg).starts_with("(uintptr_t)")
                ? "(void *)" + castOperand(Arg)
                : "(void *)(uintptr_t)" + castOperand(Arg);
    // A known arity without a source or library prototype declares plain
    // machine words. A folded string still passes its address in that word.
    if (Declared && I < *Declared && !Prototype && HeaderCallee.empty() &&
        !E.FloatingCallSignature &&
        (isStringLiteralText(Arg) || printsPointer(Imm ? *Imm : *Op, Arg)))
      Arg = uintptrOperand(Arg);
    // A callee printed in this file has a prototype: convert between pointer
    // and integer arguments the way the machine passed them, in a register.
    if (Defined && I < Defined->Params.size() && DefinedParam && Op->Type) {
      const TypeRef &Param = DefinedParam;
      const bool ParamPtr = Param->Kind == NdTypeKind::Ptr;
      if (ParamPtr)
        if (const auto Pointer = declaredPointerName(*Op, Arg))
          Arg = *Pointer;
      // A string or another pointer the machine passes as an integer still
      // converts to an integer parameter, as an element of a typed array of
      // pointers does.
      // A stripped view can print an integer immediate; byte offsets from
      // typed pointers can also print as uintptr_t arithmetic. Convert the
      // expression C receives, not just its pointer-typed IR carrier.
      if (ParamPtr && (Imm || Op->Type->Kind == NdTypeKind::Ptr) &&
          printsAsInteger(Imm ? *Imm : *Op, Arg)) {
        S += "(" + typeToC(Param) + ")" + uintptrOperand(Arg);
        continue;
      }
      const bool ArgPtr = Op->Type->Kind == NdTypeKind::Ptr ||
                          (!ParamPtr && (printsPointerValue(*Op, Arg) ||
                                         printsPointerElement(*Op, Arg)));
      if (ParamPtr != ArgPtr && (ParamPtr ? Op->Type->Kind == NdTypeKind::Int
                                          : Param->Kind == NdTypeKind::Int))
        Arg = "(" + typeToC(Param) + ")(uintptr_t)(" + Arg + ")";
    }
    // A note reads beside an argument that prints as an address. A number
    // the call passes names no string, though in an image loaded at zero a
    // bound such as 0x1000 lies among its sections.
    if (isIntegerLiteralText(Arg))
      Note.clear();
    S += Arg;
  }
  CloseDeferred();
  S += Note;
  S += ")";
  if (RecordCall && RecordCall->FloatingResult) {
    const bool RecordCarrier = [&] {
      if (!E.Type || E.Type->Kind != NdTypeKind::Struct ||
          !E.Type->RegisterReturnRecord ||
          E.Type->Alignment != Callee->ReturnType->Alignment)
        return false;
      const auto Members = sourceAggregateMembers(E.Type);
      const auto Leaves = sourceComplexComponentBytes(Callee->ReturnType)
                              ? std::optional(Callee->ReturnType->ScalarLeaves)
                              : aapcs64FloatingAggregate(Callee->ReturnType);
      return !Members.empty() && Leaves &&
             std::equal(Members.begin(), Members.end(), Leaves->begin(),
                        Leaves->end(),
                        [](const auto &Member, const auto &Leaf) {
                          return Member.Type->Kind == NdTypeKind::Float &&
                                 Leaf.Floating &&
                                 Member.Type->Size == Leaf.Size &&
                                 Member.ByteOffset == Leaf.Offset;
                        });
    }();
    if (!E.Type || E.Type->Size != Callee->ReturnType->Size ||
        (E.Type->Kind != NdTypeKind::Int && !RecordCarrier))
      throw std::runtime_error(
          "A record call has an incompatible result carrier");
    // Copy the exact declared bytes into the register record. Older integer
    // carriers may have trailing C padding (_BitInt(96) occupies sixteen
    // bytes for a twelve-byte HFA), so those still need a zeroed destination.
    S = "({ " + c_detail::recordCallType(Callee->ReturnType, Opts) +
        " __neverd_result = " + S + "; " + typeToC(E.Type) +
        " __neverd_bits = " + (RecordCarrier ? "{0}" : "0") +
        "; __builtin_memcpy(&__neverd_bits, "
        "&__neverd_result, sizeof(__neverd_result)); __neverd_bits; })";
  }
  if (RecordCall && RecordCall->RecordResult) {
    if (!E.Type || E.Type->Kind != NdTypeKind::Int ||
        E.Type->Size != RecordCall->RecordResult->CarrierBytes)
      throw std::runtime_error("MIPS record result lost its integer carrier");
    S = c_detail::recordCallResultWord(
        c_detail::recordCallType(Callee->ReturnType, Opts), S,
        *RecordCall->RecordResult, Opts.TheArch);
  }
  if (RecordCall && RecordCall->ResultPointer) {
    const unsigned Index = *RecordCall->ResultPointer;
    if (Index >= E.Operands.size() || !E.Operands[Index])
      throw std::runtime_error("A record call result pointer is incomplete");
    S = c_detail::recordCallResult(
        c_detail::recordCallType(Callee->ReturnType, Opts),
        exprStr(*E.Operands[Index]), S);
  }
  if (Defined && sourceComplexComponentBytes(Defined->ReturnType) && E.Type &&
      !sourceComplexComponentBytes(E.Type)) {
    if (E.Type->Size != Defined->ReturnType->Size)
      throw std::runtime_error(
          "A complex call lost its complete result carrier");
    S = c_detail::sourceRecordValue(
        Defined->ReturnType, typeToC(Defined->ReturnType), typeToC(E.Type), S);
  }
  // A caller that reads the first of the registers a function of the unit
  // returns a record in reads the record's first member. One that reads
  // more of the register than the function returns has no value in C.
  if (Defined && StatementCall != &E && !E.IsIndirectCall && E.Type &&
      !E.Type->RegisterReturnRecord &&
      (E.Type->Kind == NdTypeKind::Int || E.Type->Kind == NdTypeKind::Ptr) &&
      E.Type->Size <= pointerBytes(Opts.TheArch))
    if (const TypeRef Returned = declaredFunctionReturnType(*Defined);
        readsRegisterPair(Returned)) {
      const TypeRef &First = Returned->Fields.front();
      if (E.Type->Size > First->Size)
        throw std::runtime_error(
            "HighC call reads more of a register than its callee returns");
      S = "(" + S + ").field_0";
      if (E.Type->Kind == NdTypeKind::Ptr)
        S = "(" + typeToC(E.Type) + ")(uintptr_t)" + S;
      else if (E.Type->Size != First->Size)
        S = "(" + typeToC(E.Type) + ")" + S;
    }
  // The unit declares code that several functions share as the one of them
  // its definition is shown as. A call may be of any, and its result has the
  // type that all of them name (resolveCallee).
  if (Defined && StatementCall != &E && Callee && Callee->ReturnType &&
      Callee->Origin == NameOrigin::Analysis) {
    const TypeRef &Shared = Callee->ReturnType;
    const TypeRef Returned = declaredFunctionReturnType(*Defined);
    if (Returned && Shared->Kind != NdTypeKind::Struct &&
        (Returned->Kind == NdTypeKind::Ptr ||
         Shared->Kind == NdTypeKind::Ptr) &&
        typeToC(Returned) != typeToC(Shared))
      S = "(" + typeToC(Shared) + ")" + S;
  }
  // A callee declared as the register pair it returns in gives this call
  // the record it reads of the two registers.
  if (!E.IsIndirectCall && readsRegisterPair(E.Type) &&
      RegisterPairCallees.count(callIdentifier(E)))
    S = registerPairRecord(E.Type, S);
  return S;
}

bool HighCWriter::returnsRegisterPairs() const {
  // The first register holds the low half of the double word on these
  // targets, all little-endian. Win64 returns `__int128` through a pointer.
  static_assert(archLittleEndian(Arch::X64) &&
                archLittleEndian(Arch::AArch64) &&
                archLittleEndian(Arch::X86) && archLittleEndian(Arch::ARM));
  switch (Opts.TheArch) {
  case Arch::X64:
    return Opts.Format != BinaryFormat::COFF;
  case Arch::AArch64:
  case Arch::X86:
  case Arch::ARM:
    return true;
  default:
    return false;
  }
}

bool HighCWriter::readsRegisterPair(const TypeRef &Type) const {
  if (!Type || Type->Kind != NdTypeKind::Struct ||
      !Type->RegisterReturnRecord || Type->Fields.size() != 2)
    return false;
  return llvm::all_of(Type->Fields, [&](const TypeRef &Member) {
    return Member && Member->Kind == NdTypeKind::Int && Member->Size &&
           Member->Size <= pointerBytes(Opts.TheArch);
  });
}

bool HighCWriter::recordFillsRegisterPair(const TypeRef &Record) const {
  // Where the second member starts the record's second word, each has its
  // own. The x86-64 System V and AAPCS64 conventions return each of the two
  // eightbytes of a record in its register, and Win32 returns a record of
  // eight bytes in EDX:EAX. The i386 System V and ARM conventions return a
  // record of two members through a pointer.
  const bool OwnWords = Record->FieldOffsets.size() == 2 &&
                        Record->FieldOffsets[1] == pointerBytes(Opts.TheArch);
  switch (Opts.TheArch) {
  case Arch::X64:
  case Arch::AArch64:
    return OwnWords;
  case Arch::X86:
    return Opts.Format == BinaryFormat::COFF && OwnWords;
  default:
    return false;
  }
}

std::string HighCWriter::registerPairRecord(const TypeRef &Record,
                                            const std::string &Call) const {
  const unsigned Bytes = pointerBytes(Opts.TheArch);
  const char *Pair = Bytes == 8 ? "unsigned __int128" : "uint64_t";
  const auto Member = [&](unsigned Index) {
    const TypeRef &Type = Record->Fields[Index];
    std::string Register =
        Index ? "(__neverd_pair >> " + std::to_string(Bytes * 8) + ")"
              : "__neverd_pair";
    return "(" + typeToC(Type) + ")" + Register;
  };
  return std::string("({ ") + Pair + " __neverd_pair = " + Call + "; (" +
         typeToC(Record) + "){" + Member(0) + ", " + Member(1) + "}; })";
}

std::optional<std::pair<const HighExpr *, const HighCWriter::ImageObject *>>
HighCWriter::stringObjectArgument(const HighExpr &Arg) {
  // What the argument prints as: through the values it forwards.
  const HighExpr *Cur = &Arg;
  for (unsigned Depth = 0;
       Cur && Depth <= limits::kMaxIntegerViewUnwrapDepth &&
       (Cur->Kind == ExprKind::Var || Cur->Kind == ExprKind::Phi);
       ++Depth) {
    const auto Forward = ValueForward.find(copyForwardName(varName(Cur->Var)));
    if (Forward == ValueForward.end() || !Forward->second)
      return std::nullopt;
    Cur = Forward->second;
  }
  if (!Cur)
    return std::nullopt;
  std::optional<va_t> Addr;
  if (Cur->Kind == ExprKind::Const)
    Addr = Cur->ConstVal;
  else if (Cur->Kind == ExprKind::Load &&
           Cur->MemoryAddressSpace == NdMemoryAddressSpace::Default &&
           Cur->MemoryOrdering == NdMemoryOrdering::None &&
           Cur->Operands.size() == 1 && Cur->Operands[0])
    Addr = constAddress(*Cur->Operands[0]);
  if (!Addr || imageBackingAddress(*Addr))
    return std::nullopt;
  const auto Object = ImageObjects.find(*Addr);
  if (Object == ImageObjects.end() ||
      !(Cur->Kind == ExprKind::Const ? Object->second.String.has_value()
                                     : Object->second.PointsTo.has_value()))
    return std::nullopt;
  return std::make_pair(Cur, &Object->second);
}

const HighExpr *HighCWriter::functionAddressArgument(const HighExpr &Arg) {
  const HighExpr *Cur = &Arg;
  for (unsigned Depth = 0;
       Cur && Depth <= limits::kMaxIntegerViewUnwrapDepth &&
       (Cur->Kind == ExprKind::Var || Cur->Kind == ExprKind::Phi);
       ++Depth) {
    const auto Forward = ValueForward.find(copyForwardName(varName(Cur->Var)));
    if (Forward == ValueForward.end() || !Forward->second)
      return nullptr;
    Cur = Forward->second;
  }
  if (Cur && Cur->Kind == ExprKind::Const &&
      isAddressProvenance(Cur->ConstProvenance))
    if (const auto Key = functionAddressKey(*Cur);
        Key && FunctionAddressNames.count(*Key))
      return Cur;
  return nullptr;
}

std::optional<va_t>
HighCWriter::functionAddressKey(const HighExpr &Const) const {
  if (Opts.Image && (hasCompressedMIPSCode(Opts.Image->Mode))) {
    if (Const.ConstProvenance == ConstantAddressProvenance::DataAddress)
      return std::nullopt;
    const auto Entry = mips::serializedCodeTarget(*Opts.Image, Const.ConstVal);
    if (!Entry &&
        Const.ConstProvenance == ConstantAddressProvenance::CodeAddress)
      throw std::invalid_argument(
          "MIPS copied callable has an invalid mode tag");
    return Entry;
  }
  return Const.ConstProvenance == ConstantAddressProvenance::CodeAddress &&
                 Opts.Image
             ? normalizeCodeAddress(Const.ConstVal, Opts.Image->Arch,
                                    Opts.Image->Mode)
             : Const.ConstVal;
}

bool HighCWriter::debugDeclaresCallee(const HighExpr &E) const {
  const std::optional<FunctionSym> Callee = debugCallee(E);
  const auto Extern = DebugExternSigs.find(callIdentifier(E));
  if (!Callee && Extern == DebugExternSigs.end())
    return false;
  const auto Typed = [](const FunctionSym &Function) {
    return Function.ReturnType || !Function.Params.empty();
  };
  if ((Callee && Typed(*Callee)) ||
      (Extern != DebugExternSigs.end() && Typed(Extern->second)))
    return true;
  llvm::StringRef Symbol = E.CallTarget;
  if (!libc::isKnownFunction(Symbol.str()) && Symbol.starts_with("_"))
    Symbol = Symbol.drop_front();
  return !libc::isKnownFunction(Symbol.str()) || !includesHeaderOf(Symbol);
}

bool HighCWriter::headerTypeOfCallee(const HighExpr &E,
                                     const TypeRef &Type) const {
  TypeRef Pointee = Type;
  while (Pointee && Pointee->Kind == NdTypeKind::Ptr)
    Pointee = Pointee->Pointee;
  const bool Record = Pointee && Pointee->Kind == NdTypeKind::Struct &&
                      !Pointee->IsEnum && !Pointee->SourceName.empty();
  const bool Typedef = Pointee && Pointee != Type &&
                       Pointee->Kind == NdTypeKind::Int &&
                       !Pointee->TypedefName.empty();
  // An array parameter, as jmp_buf is, is a pointer to the header's element,
  // which may be long where the unit's exact widths say int32_t.
  const bool Array = Type && Type->Kind == NdTypeKind::Array;
  if ((!Record && !Typedef && !Array) || E.Kind != ExprKind::Call ||
      E.IsIndirectCall || E.CallTarget.empty() || calledDefinition(E))
    return false;
  llvm::StringRef Symbol = E.CallTarget;
  if (!libc::isKnownFunction(Symbol.str()) && Symbol.starts_with("_"))
    Symbol = Symbol.drop_front();
  return libc::isKnownFunction(Symbol.str()) && includesHeaderOf(Symbol);
}

bool HighCWriter::includesHeaderOf(llvm::StringRef Name) const {
  const char *Header = libc::headerFor(Name, Opts.Format);
  return Header && IncludedHeaders.count(Header);
}

bool HighCWriter::userDeclaresCallee(llvm::StringRef Name) const {
  const auto It = DebugExternSigs.find(Name.str());
  return It != DebugExternSigs.end() &&
         It->second.PrototypeLibrary == UserPrototypeLibrary &&
         !ConflictingDebugExternSigs.count(Name.str());
}

const libc::LibCPrototype *
HighCWriter::calleePrototype(const HighExpr &E) const {
  if (E.Kind != ExprKind::Call || E.IntrinsicId != Intrinsic::None)
    return nullptr;
  if (E.IsIndirectCall) {
    // A captured slot identifies the prototype, not the value now in
    // memory. The same transfer contract that fixes the number of words
    // also admits the library's pointer conversions without an SDK. Never
    // borrow a declaration from a name or from the call instruction.
    if (!E.IndirectTarget || !Opts.Image || !E.CallAddr ||
        calledDefinition(E) || E.CallAddr == E.CallSiteAddr ||
        E.SourceCallHint || E.SourceCalleeType || E.FloatingCallSignature ||
        E.IndirectResultArgument || E.I386Regparm ||
        !importBytePointerCount(*Opts.Image, E.CallAddr, E.Operands.size()) ||
        debugCallee(E))
      return nullptr;
    const auto *P = libc::libcPrototype(
        importCalleeCName(*Opts.Image, E.CallAddr), Opts.Format);
    return P && !P->Variadic && P->ParamCount == E.Operands.size() ? P
                                                                   : nullptr;
  }
  if (E.CallTarget.empty() || calledDefinition(E) || debugDeclaresCallee(E))
    return nullptr;
  const std::string Name = callIdentifier(E);
  if (SourceNativeSignatures.count(Name) ||
      ConflictingSourceNativeSignatures.count(Name) || msvcMember(Name))
    return nullptr;
  return prototypeForSymbol(resolvedCallTarget(E));
}

llvm::StringRef HighCWriter::headerDeclaredCallee(const HighExpr &E) const {
  if (E.Kind != ExprKind::Call || E.IntrinsicId != Intrinsic::None ||
      E.IsIndirectCall || E.CallTarget.empty() || calledDefinition(E) ||
      debugDeclaresCallee(E))
    return {};
  const std::string Name = callIdentifier(E);
  if (SourceNativeSignatures.count(Name) ||
      ConflictingSourceNativeSignatures.count(Name) || msvcMember(Name) ||
      (Opts.Format == BinaryFormat::ELF &&
       ImageHeaderSymbols.contains(E.CallTarget)))
    return {};
  // A symbol names the routine of its C name, which Mach-O and i386 COFF
  // spell with one more underscore and another format as it is: mingw-w64's
  // `_read` is io.h's routine, not unistd.h's `read`.
  llvm::StringRef Symbol = E.CallTarget;
  if (!libc::isKnownFunction(Symbol.str()))
    Symbol = cNameOfSymbol(Symbol, Opts.Format, Opts.TheArch);
  if (!libc::isKnownFunction(Symbol.str()))
    return {};
  // A callee the unit declares under another identifier than the routine's,
  // an import's slot (`__imp_fputs`) or a stub's own copy
  // (`write_109556C_11626C0`), takes as many integer parameters as the
  // tables count where they count them (writeForwardDecls), which take no
  // pointer the header's routine would. One it declares without parameters,
  // as a variadic routine's slot, converts its arguments as the header's
  // routine takes them.
  if (Name != Symbol)
    if (const auto Arity = knownArity(resolvedCallTarget(E), Name);
        Arity && Arity->FpArgs == 0 && Arity->IntArgs >= 0)
      return {};
  return Symbol;
}

const libc::LibCPrototype *
HighCWriter::prototypeForSymbol(llvm::StringRef Symbol) const {
  if (Opts.Format == BinaryFormat::ELF && ImageHeaderSymbols.contains(Symbol))
    return nullptr;
  // A symbol names the routine of its C name, which can differ from another
  // routine's C name by the format's underscore alone: i386 COFF links the
  // Universal CRT's `_set_app_type` as `__set_app_type`, the C name of the
  // msvcrt setter, whose prototype takes an int, not the header's enum.
  const llvm::StringRef CName =
      cNameOfSymbol(Symbol, Opts.Format, Opts.TheArch);
  if (const libc::LibCPrototype *Prototype =
          libc::libcPrototype(CName, Opts.Format))
    return Prototype;
  return CName != Symbol ? libc::libcPrototype(Symbol, Opts.Format) : nullptr;
}

const libc::LibCPrototype *
HighCWriter::externalPrototype(const std::string &Name) const {
  const auto Sources = ExternalCallSources.find(Name);
  return prototypeForSymbol(Sources != ExternalCallSources.end() &&
                                    Sources->second.size() == 1
                                ? llvm::StringRef(*Sources->second.begin())
                                : llvm::StringRef(Name));
}

std::vector<std::string>
HighCWriter::calleeHeaders(const std::string &Name) const {
  std::vector<std::string> Headers;
  if (const char *Header = libc::headerFor(Name, Opts.Format))
    Headers.push_back(Header);
  // A C library prototype can name a type a header declares.
  if (const libc::LibCPrototype *Prototype = externalPrototype(Name);
      Prototype && !Prototype->Header.empty())
    Headers.push_back(std::string(Prototype->Header));
  // Even a narrow printf can receive a wchar_t pointer through %ls.
  if (Opts.Format == BinaryFormat::COFF && Opts.TheArch == Arch::X64 &&
      libc::windowsPrintfRoutine(Name))
    Headers.emplace_back("stddef.h");
  return Headers;
}

std::string HighCWriter::prototypeType(std::string_view Type) const {
  return c_library::typeSpelling(Type, Opts.TheArch, Opts.Format);
}

bool HighCWriter::takesPointerArgument(const HighExpr &E, size_t Index,
                                       bool NarrowString) const {
  // A prototype printed in this file, from debug information or from a
  // source signature converts its arguments itself.
  if (E.Kind != ExprKind::Call || E.IntrinsicId != Intrinsic::None ||
      E.IsIndirectCall || E.CallTarget.empty() || calledDefinition(E) ||
      debugCallee(E))
    return false;
  const std::string Name = callIdentifier(E);
  if (SourceNativeSignatures.count(Name) ||
      ConflictingSourceNativeSignatures.count(Name) ||
      DebugExternSigs.count(Name) || msvcMember(Name))
    return false;
  // A known prototype's pointer parameter takes a pointer, cast to its type,
  // and its variadic arguments any pointer.
  if (const libc::LibCPrototype *Prototype = calleePrototype(E))
    return Index < Prototype->ParamCount
               ? libc::isPointerType(Prototype->Params[Index])
               : Prototype->Variadic;
  // A known C function is declared by its header: a variadic argument takes
  // any pointer, a function-pointer parameter a function and a string
  // parameter a narrow string.
  if (const llvm::StringRef Symbol = headerDeclaredCallee(E); !Symbol.empty()) {
    if (const unsigned Fixed =
            libc::varArgFixedCount(Symbol.str(), Opts.libcVariant());
        Fixed && Index >= Fixed)
      return true;
    if (libc::functionPointerParameter(Symbol, static_cast<unsigned>(Index),
                                       Opts.libcVariant()))
      return true;
    return NarrowString &&
           libc::isCStringParameter(Symbol.str(), static_cast<unsigned>(Index));
  }
  // This file declares any other function `int f()`, unless a known arity
  // gives it integer parameters.
  return !plainDeclarationArity(E);
}

// The object keeps its address. Its first string may be shorter than
// the normal discovery threshold. Quote only the bytes preceding its
// terminator, with the same escaping as for a counted argument.
static std::string
storedTextNote(const BinaryImage *Image, va_t Address,
               const RelocationProvenanceIndex *Relocations) {
  if (const auto Stored = imageCString(Image, Address, Relocations);
      Stored && Stored->UnitBytes == 1 && Stored->Bytes > 1)
    if (auto Text =
            imageCountedStringComment(Image, Address, Stored->Bytes - 1))
      return " /* " + *Text + " */";
  return {};
}

std::string HighCWriter::selectedAddressNote(const HighExpr &Value) const {
  if (Value.Kind != ExprKind::Const || !Opts.Image || !Opts.EmitComments ||
      Value.ConstProvenance != ConstantAddressProvenance::DataAddress ||
      !Value.Type || Value.Type->Size != Opts.Image->getPointerSize())
    return {};
  const auto Object = ImageObjects.find(Value.ConstVal);
  if (Object == ImageObjects.end() || !Object->second.NeedsEnclosingStorage)
    return {};
  const auto Literal = stringLiteral(Value.ConstVal);
  if (!Literal || Literal->empty() || Literal->front() != '"')
    return {};
  return storedTextNote(Opts.Image, Value.ConstVal, SharedRelocations);
}

std::string HighCWriter::stringArgumentNote(const HighExpr &Arg,
                                            llvm::StringRef External,
                                            size_t Index,
                                            std::optional<uint64_t> Count) {
  if (!Opts.Image || !Opts.EmitComments)
    return {};
  // What the argument prints as: through integer views and forwarded values.
  const HighExpr *Inner = unwrapIntegerView(&Arg);
  for (unsigned Depth = 0;
       Inner && Depth <= limits::kMaxIntegerViewUnwrapDepth &&
       (Inner->Kind == ExprKind::Var || Inner->Kind == ExprKind::Phi);
       ++Depth) {
    const auto Forward =
        ValueForward.find(copyForwardName(varName(Inner->Var)));
    if (Forward == ValueForward.end() || !Forward->second)
      return {};
    Inner = unwrapIntegerView(Forward->second);
  }
  if (!Inner)
    return {};
  std::optional<va_t> Target;
  bool HeldNarrowLiteral = false;
  if (Inner->Kind == ExprKind::Const) {
    // A number is no address, and a literal shows its text itself.
    if (isPlainNumber(*Inner))
      return {};
    if (auto Text = stringLiteral(Inner->ConstVal)) {
      if (!objectOutgrowsLiteral(Inner->ConstVal, *Text))
        return {};
      HeldNarrowLiteral = !Text->empty() && Text->front() == '"';
    }
    Target = Inner->ConstVal;
    if (Inner->Type && Inner->Type->Size == Opts.Image->getPointerSize())
      if (auto Text =
              codeFormatStringComment(*Opts.Image, *Target, External, Index))
        return " /* " + *Text + " */";
  } else if (Inner->Kind == ExprKind::Load && Inner->Operands.size() == 1 &&
             Inner->Operands[0]) {
    // A pointer the image holds, as the loader left it (`u8s`).
    const uint32_t PointerSize = Opts.Image->getPointerSize();
    if (const auto Slot = constAddress(*Inner->Operands[0]);
        Slot && PointerSize && Inner->Type && Inner->Type->Size == PointerSize)
      if (const uint8_t *Bytes = Opts.Image->readVA(*Slot, PointerSize))
        Target = PointerSize == 8 ? readLE<uint64_t>(Bytes)
                                  : readLE<uint32_t>(Bytes);
  }
  if (!Target)
    return {};
  if (auto Text = Count ? imageCountedStringComment(Opts.Image, *Target, *Count)
                        : imageStringComment(Opts.Image, *Target))
    return " /* " + *Text + " */";
  if (HeldNarrowLiteral && !Count)
    return storedTextNote(Opts.Image, *Target, SharedRelocations);
  return {};
}

TypeRef HighCWriter::callResultPointerType(const HighExpr &Value) const {
  if (Value.Kind != ExprKind::Var && Value.Kind != ExprKind::Phi)
    return nullptr;
  const std::string Name = varName(Value.Var);
  const auto Renamed = ProjectedResultNames.find(Name);
  return callResultPointerTypeNamed(
      Renamed == ProjectedResultNames.end() ? Name : Renamed->second);
}

TypeRef HighCWriter::callResultPointerTypeNamed(const std::string &Name) const {
  if (!CallResultTypes.count(Name))
    return nullptr;
  const auto Declared = DeclaredCTypes.find(Name);
  return Declared != DeclaredCTypes.end() && Declared->second &&
                 Declared->second->Kind == NdTypeKind::Ptr
             ? Declared->second
             : nullptr;
}

TypeRef HighCWriter::typedPointerMemberLoad(const HighExpr &Value) const {
  if (Value.Kind != ExprKind::Load || Value.Operands.empty() ||
      !Value.Operands[0])
    return nullptr;
  const uint16_t Size = Value.Type ? Value.Type->Size : 0;
  if (!typedMemberAccess(*Value.Operands[0], Size, /*EnterNestedAtZero=*/true,
                         accessClassOf(&Value)))
    return nullptr;
  const TypeRef Member =
      (typedMemberType(*Value.Operands[0], Size, accessClassOf(&Value)));
  return Member && Member->Kind == NdTypeKind::Ptr ? Member : nullptr;
}

const HighExpr *HighCWriter::printedPointerSource(const HighExpr &Value) const {
  const HighExpr *Shown = forwardedExpr(&Value);
  if (!Shown)
    return nullptr;
  // A temporary that carries a member prints as the load of it.
  if (Shown->Kind == ExprKind::Var || Shown->Kind == ExprKind::Phi)
    if (const auto Source = FieldForwardSources.find(varName(Shown->Var));
        Source != FieldForwardSources.end() && Source->second)
      Shown = Source->second;
  return printedPointerType(*Shown) ? Shown : nullptr;
}

bool HighCWriter::printsPointer(const HighExpr &Value,
                                llvm::StringRef Text) const {
  std::string Storage;
  Text = plainText(Text, Storage);
  if (const HighExpr *Shown = forwardedExpr(&Value); Shown) {
    if (isBarePointerName(*Shown, Text))
      return true;
    // A string's terminator can print as ("text" + length). It has the
    // same pointer type as the literal, even when the machine value and
    // its destination are integers. Match the actual spelling so a cast
    // of this address is not converted a second time.
    if (Shown->Kind == ExprKind::Const && !isPlainNumber(*Shown))
      if (const auto Interior = literalInterior(Shown->ConstVal);
          Interior && Text == *Interior)
        return true;
  }
  if (!printedPointerSource(Value)) {
    // A forwarded field keeps its declared type when the slot beneath
    // it becomes a view of frame storage. The load alone can now see
    // only the storage's integer member. Check the expression actually
    // printed, since a conversion of that field has its own type.
    if (FrameStorageSlots.empty() || FieldForward.empty() ||
        (Value.Kind != ExprKind::Var && Value.Kind != ExprKind::Phi) ||
        !readsMemberLast(Text))
      return false;
    const auto Field = FieldForward.find(copyForwardName(varName(Value.Var)));
    if (Field == FieldForward.end() || Field->second != Text)
      return false;
    const auto Type = FieldForwardTypes.find(Field->first);
    return Type != FieldForwardTypes.end() && Type->second &&
           Type->second->Kind == NdTypeKind::Ptr;
  }
  // The text is the pointer itself, not a conversion of it.
  return readsMemberLast(Text) ||
         (!Text.empty() &&
          (llvm::isAlpha(Text.front()) || Text.front() == '_') &&
          llvm::all_of(Text,
                       [](char C) { return llvm::isAlnum(C) || C == '_'; }));
}

bool HighCWriter::callPrintsPointer(const HighExpr &Call) const {
  if (Call.Kind != ExprKind::Call)
    return false;
  if (const TypeRef Result = callResultType(Call);
      Result && Result->Kind == NdTypeKind::Ptr)
    return true;
  const std::string Name = callIdentifier(Call);
  const auto Declared = DebugExternSigs.find(Name);
  return Declared != DebugExternSigs.end() &&
         !ConflictingDebugExternSigs.count(Name) &&
         Declared->second.ReturnType &&
         Declared->second.ReturnType->Kind == NdTypeKind::Ptr &&
         !portableExternDeclaration(Declared->second, Name).empty();
}

TypeRef HighCWriter::globalPointerType(const HighExpr &Load) const {
  if (Load.Kind != ExprKind::Load || Load.Operands.size() != 1 ||
      !Load.Operands[0] || !Load.Type ||
      Load.MemoryOrdering != NdMemoryOrdering::None ||
      Load.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      Load.Type->Size != pointerBytes(Opts.TheArch) ||
      (Load.Type->Kind != NdTypeKind::Int &&
       Load.Type->Kind != NdTypeKind::Ptr))
    return nullptr;
  const auto Address = constAddress(*Load.Operands[0]);
  if (!Address)
    return nullptr;
  return globalPointerTypeAt(*Address, Load.Type->Size);
}

TypeRef HighCWriter::globalPointerTypeAt(va_t Address, uint16_t Bytes) const {
  TypeRef Type;
  uint64_t Offset = 0;
  if (Opts.VariableTypes)
    Type = Opts.VariableTypes->global(Address, Bytes);
  if (!Type && Dbg) {
    auto Object = Dbg->resolveDataObject(Address);
    if (!Object)
      if (const auto Before = Dbg->dataSymbolsAround(Address).first;
          Before && *Before < Address) {
        Object = Dbg->resolveDataObject(*Before);
        if (Object && (Address - *Before >= Object->Size ||
                       Bytes > Object->Size - (Address - *Before)))
          Object.reset();
      }
    if (Object && Object->Addr <= Address) {
      Type = Object->Type;
      Offset = Address - Object->Addr;
    }
  }
  // An element of an array, or a member of one.
  while (Type && Type->Kind == NdTypeKind::Array && Type->ElemType &&
         Type->ElemType->Size &&
         Offset / Type->ElemType->Size < Type->ArrayCount) {
    Offset %= Type->ElemType->Size;
    Type = Type->ElemType;
  }
  if (Type && Type->Kind == NdTypeKind::Struct && !Type->IsEnum) {
    if (Dbg)
      Dbg->completeType(Type);
    Type = Type->displayFieldTypeAt(Offset, Bytes, /*ArrayElements=*/true,
                                    NdAccessClass::Pointer);
  } else if (Offset) {
    return nullptr;
  }
  // A pointer C cannot spell, as a callback whose signature names itself,
  // declares nothing: the object keeps the type its accesses give.
  return Type && Type->Kind == NdTypeKind::Ptr && Type->Size == Bytes &&
                 hasCSpelling(Type)
             ? Type
             : nullptr;
}

HighPointerTypeFacts HighCWriter::pointerTypeFacts(
    const HighFunc &Function, llvm::ArrayRef<TypeRef> Parameters,
    HighPointerLocations *Locations, HighPointerUseLocations *Uses) const {
  HighPointerTypeOrigins Origins;
  HighExprSet Seen;
  std::function<void(const ExprPtr &)> Visit = [&](const ExprPtr &E) {
    if (!E || !Seen.insert(E.get()).second)
      return;
    if (TypeRef Type = globalPointerType(*E);
        Type && Type->Pointee && Type->Pointee->Kind == NdTypeKind::Struct &&
        !Type->Pointee->IsEnum)
      Origins.emplace(E.get(), std::move(Type));
    if (E->Kind == ExprKind::Var || E->Kind == ExprKind::Phi) {
      if (TypeRef Type = statedVariableType(E->Var))
        Origins.emplace(E.get(), std::move(Type));
      else if (E->SourcePointerType) {
        if (Dbg)
          Dbg->completeType(E->SourcePointerType->Pointee);
        Origins.emplace(E.get(), E->SourcePointerType);
      }
    }
    if (E->Kind == ExprKind::Call && E->IntrinsicId == Intrinsic::None &&
        E->Type &&
        (E->Type->Kind == NdTypeKind::Int ||
         E->Type->Kind == NdTypeKind::Ptr)) {
      TypeRef Result;
      if (const auto Callee = VirtualCallees.find(E.get());
          Callee != VirtualCallees.end())
        Result = Callee->second.Function.ReturnType;
      else
        Result = callResultType(*E);
      // A checked virtual declaration can identify its pointer result even
      // when a record argument still needs the native call representation.
      if (Result && Result->Kind == NdTypeKind::Ptr && Result->Pointee &&
          Result->Pointee->Kind == NdTypeKind::Struct &&
          !Result->Pointee->IsEnum && Result->Size == E->Type->Size &&
          Result->Size == getTargetRegInfo(Opts.TheArch).PointerSize) {
        if (Dbg)
          Dbg->completeType(Result->Pointee);
        Origins.emplace(E.get(), std::move(Result));
      }
    }
    E->forEachChildExpr(Visit);
  };
  walkStmts(Function.Body,
            [&](const HighStmt &S) { forEachExprAndFilter(S, Visit); });
  auto Found = inferHighPointerLocations(Function, Opts.TheArch, Parameters,
                                         Origins, Uses);
  HighPointerTypeFacts Types;
  for (const auto &[Key, Location] : Found)
    if (!Location.ByteOffset)
      Types.emplace(Key, Location.Type);
  if (Locations)
    *Locations = std::move(Found);
  return Types;
}

TypeRef HighCWriter::printedPointerType(const HighExpr &Value) const {
  if (const TypeRef Local = callResultPointerType(Value))
    return Local;
  if (const TypeRef Member = typedPointerMemberLoad(Value))
    return Member;
  // A pointer member of a record a frame slot holds, as a debug local's
  // (`def.opaque`), which the storage's record view reads once the storage
  // replaces the slot.
  if (Value.Kind == ExprKind::Load && !Value.Operands.empty() &&
      Value.Operands[0] && Value.Type) {
    // A scalar member of the frame's record prints as the integer it is
    // declared, whatever record a call's parameter says lies there.
    if (Value.Type->Kind != NdTypeKind::Ptr &&
        frameRecordMember(*Value.Operands[0], Value.Type))
      return nullptr;
    if (const auto Disp = frameDisplacement(*Value.Operands[0]))
      for (const auto *Slots : {&FrameSlots, &FrameStorageSlots}) {
        auto Holder = Slots->upper_bound(*Disp);
        if (Holder == Slots->begin())
          continue;
        --Holder;
        const TypeRef &Record = Holder->second.Type;
        const int64_t Offset = *Disp - Holder->first;
        // A plain full-width read can name a debug pointer directly, even
        // when the IR transports its bits in an integer register.
        if (Slots == &FrameSlots && Offset == 0 && Record &&
            Record->Kind == NdTypeKind::Ptr &&
            Record->Size == Value.Type->Size &&
            Holder->second.Interior.empty() && !Value.SourceObservedLoad &&
            Value.MemoryOrdering == NdMemoryOrdering::None &&
            Value.MemoryAddressSpace == NdMemoryAddressSpace::Default)
          return Record;
        if (!Record || Record->Kind != NdTypeKind::Struct || Record->IsEnum ||
            Offset < 0 || static_cast<uint64_t>(Offset) >= Record->Size)
          continue;
        if (const TypeRef Member = (Record->displayFieldTypeAt(
                static_cast<uint64_t>(Offset), Value.Type->Size));
            Member && Member->Kind == NdTypeKind::Ptr)
          return Member;
      }
  }
  // The address of a part of a declared object points to that part, unless
  // the machine's integer holds it.
  if (Value.Kind == ExprKind::Const && Value.Type &&
      Value.Type->Kind == NdTypeKind::Ptr)
    if (const auto Address = declaredObjectAddress(Value, /*AsValue=*/true))
      if (const auto Part = declaredPartAddress(*Address))
        return Part->Type;
  if (Value.Kind != ExprKind::Load || Value.Operands.empty() ||
      !Value.Operands[0] || !Value.Type)
    return nullptr;
  const auto Address = constAddress(*Value.Operands[0]);
  if (!Address)
    return nullptr;
  // An integer load of a read-only slot prints as the address the slot holds,
  // converted already, and not as the pointer the slot is declared.
  if (Value.Type->Kind != NdTypeKind::Ptr && immutableSlotAddress(Value))
    return nullptr;
  const auto Object = ImageObjects.find(*Address);
  if (Object == ImageObjects.end() || !Object->second.Type)
    return nullptr;
  const TypeRef Declared = Object->second.Type;
  return Declared && Declared->Kind == NdTypeKind::Ptr &&
                 Declared->Size == Value.Type->Size
             ? Declared
             : nullptr;
}

std::optional<FunctionSym>
HighCWriter::debugFunctionCalled(const HighExpr &E) const {
  if (!Dbg || !E.CallAddr)
    return std::nullopt;
  std::optional<FunctionSym> Function = Dbg->resolveCallee(E.CallAddr);
  // An indirect call whose callee is unknown names its own instruction
  // (lowerCallInd), which debug information reads as inside its caller: the
  // function it gives is the caller, not the callee.
  if (Function && E.IsIndirectCall && Function->Addr &&
      Function->Addr != E.CallAddr)
    return std::nullopt;
  // A jump into another part of a function in parts calls no function the
  // declaration describes.
  if (Function && !Function->enteredAt(E.CallAddr))
    return std::nullopt;
  return Function;
}

const FunctionSym *HighCWriter::statedCallSite(const HighExpr &E) const {
  if (!Dbg || !E.IsIndirectCall || !E.CallSiteAddr || E.SourceCallHint ||
      E.IntrinsicId != Intrinsic::None)
    return nullptr;
  const auto [At, Fresh] = StatedCallSites.try_emplace(E.CallSiteAddr);
  auto &[Callee, Floating] = At->second;
  if (Fresh) {
    Callee = Dbg->resolveCallSite(E.CallSiteAddr);
    if (Callee && Callee->IsVariadic &&
        !libc::variadicCallArguments(*Callee, Opts.TheArch, Opts.Format))
      Callee.reset();
    if (Callee && !Callee->IsVariadic)
      Floating =
          libc::floatingCallArguments(*Callee, Opts.TheArch, Opts.Format, Dbg);
  }
  if (!Callee)
    return nullptr;
  const size_t Stated = Callee->Params.size(), Passed = E.Operands.size();
  if (Callee->IsVariadic)
    return Stated <= Passed ? &*Callee : nullptr;
  // The arguments are those of the statement only where the call was bound to
  // it, which shows where one of them or the result is floating.
  const bool Bound = E.FloatingCallSignature
                         ? Floating && *Floating == *E.FloatingCallSignature
                         : !Floating || Floating->Scalars.empty();
  return Bound && Stated == Passed ? &*Callee : nullptr;
}

std::optional<FunctionSym> HighCWriter::debugCallee(const HighExpr &E) const {
  // A PDB compiled with Rust line tables can give every routine void ().
  // The proven external call has its physical argument and result types.
  if (E.Win64WordPairCall && !calledDefinition(E))
    return std::nullopt;
  if (const auto Found = VirtualCallees.find(&E);
      Found != VirtualCallees.end() && Found->second.Compatible)
    return Found->second.Function;
  if (!Dbg)
    return std::nullopt;
  if (const FunctionSym *Stated = statedCallSite(E))
    return *Stated;
  if (Opts.Image && llvm::StringRef(E.CallTarget).starts_with(kOrdinalPrefix)) {
    va_t Slot = 0;
    if (E.CallAddr) {
      if (const Import *Imp = Opts.Image->findImportAt(E.CallAddr);
          Imp && Imp->IATAddr)
        Slot = Imp->IATAddr;
    }
    if (!Slot) {
      for (const Import &Imp : Opts.Image->Imports) {
        if (Imp.Name == E.CallTarget && Imp.IATAddr) {
          Slot = Imp.IATAddr;
          break;
        }
      }
    }
    if (Slot) {
      if (auto FS = Dbg->resolveFunction(Slot); FS && !FS->Name.empty())
        return FS;
    }
  }
  if (E.CallAddr)
    if (auto FS = debugFunctionCalled(E); FS) {
      if (!FS->Params.empty())
        return FS;
      const std::string Name = callIdentifier(E);
      if (auto It = DebugExternSigs.find(Name);
          It != DebugExternSigs.end() && !It->second.Params.empty())
        return It->second;
      // A public PDB symbol can identify an omitted CRT function without
      // describing its ABI. Let the exact platform prototype supply both
      // its declaration and its operands, just as it does for an import.
      if (!FS->ReturnType && !FS->IsVariadic && FS->Addr == E.CallAddr &&
          !E.IsIndirectCall && !calledDefinition(E) &&
          !isUserFunctionDeclaration(*FS))
        if (const auto *Prototype = prototypeForSymbol(FS->Name);
            Prototype && Prototype->Format == BinaryFormat::COFF)
          return std::nullopt;
      return FS;
    }
  const std::string Name = callIdentifier(E);
  if (auto It = DebugExternSigs.find(Name); It != DebugExternSigs.end())
    return It->second;
  // A direct call can still name an executable veneer. Its prototype is
  // bound to the import slot, not to the veneer. Without it C passes every
  // stack argument as its register carrier, including adjacent narrow ones.
  if (Opts.Image && !Opts.Image->Imports.empty() && E.CallAddr &&
      !E.CallTarget.empty() && !E.IsIndirectCall && !calledDefinition(E))
    if (const Import *Imp = Opts.Image->findImportStubAt(E.CallAddr);
        Imp && Imp->IATAddr && Imp->IATAddr != E.CallAddr &&
        Imp->Name == E.CallTarget)
      if (auto FS = Dbg->resolveFunction(Imp->IATAddr);
          FS && FS->Addr == Imp->IATAddr && FS->Name == Imp->Name &&
          FS->PrototypeFromHeader && !FS->IsVariadic &&
          FS->Params.size() == E.Operands.size() &&
          positionalDebugSignature(*FS, &E))
        return FS;
  return std::nullopt;
}

bool HighCWriter::isMeaningfulEntryRegister(const HighExpr *Op) const {
  const HighExpr *Inner = Op ? peelIntegerViewOps(Op) : nullptr;
  if (!Inner)
    Inner = Op;
  if (!Inner || Inner->Kind != ExprKind::Var ||
      Inner->Var.Kind != MedVar::Reg || Inner->Var.SSAVer != 0)
    return false;
  const auto &TRI = getTargetRegInfo(Opts.TheArch);
  return (TRI.isLinkRegister(Inner->Var.RegOff) &&
          Inner->Var.Size == TRI.addressRegisterBytes()) ||
         isPlatformRegisterEntry(*Inner) || isCallerFrameEntry(*Inner);
}

template <typename UnknownOnlyFn>
bool HighCWriter::unknownCallOperand(const HighExpr *Op,
                                     UnknownOnlyFn &&UnknownOnly) const {
  if (!Op)
    return true;
  if (FrameStorageActive && certifiedFrameStorageDisplacement(*Op))
    return false;
  // Narrowing a missing value does not observe it. PHI copies of low-byte
  // views transport the same availability as whole-register copies.
  const HighExpr *Inner = peelIntegerViewOps(Op);
  if (!Inner)
    Inner = Op;
  if (Inner->Kind == ExprKind::Undef)
    return true;
  if (Inner->Kind != ExprKind::Var && Inner->Kind != ExprKind::Phi)
    return false;
  // A field a thunk's call reads in place of an operand holds what the
  // function stored there, though no statement assigns the field.
  if (Inner->Var.Kind == MedVar::Temp &&
      SubstitutedVarNames.count(Inner->Var.Id))
    return false;
  // The unwinder hands a landing pad its exception object and selector; no
  // statement assigns them, but they are the pad's own values, not unknown.
  if (Inner->Var.Kind == MedVar::EHException ||
      Inner->Var.Kind == MedVar::EHSelector)
    return false;
  // The stack pointer the function was entered with is frame_base, which no
  // statement assigns: `_start` passes it to __libc_start_main as stack_end.
  if (CurrentFunc &&
      isSyntheticEntryStackPointer(Inner->Var, *CurrentFunc, Opts.TheArch))
    return false;
  const std::string Name = copyForwardName(varName(Inner->Var));
  if (auto It = ValueForward.find(Name); It != ValueForward.end() && It->second)
    return unknownCallOperand(It->second, UnknownOnly);
  if (UnknownOnly(Name))
    return true;
  return Inner->Var.Kind != MedVar::Param && !AssignedNames.count(Name) &&
         !AssignedNames.count(varName(Inner->Var));
}

template <typename CtorSourceFn>
bool HighCWriter::ctorSourceExpr(const HighExpr *Op,
                                 CtorSourceFn &&CtorSource) const {
  auto Rec = [&](auto &&Self, const HighExpr *E, unsigned Depth) -> bool {
    if (!E ||
        Depth >
            ::neverd::limits::backend::
                kHighCExprWriterHighCWriterIsCtorSourceExprRecRecDepthLimit ||
        isUnknownCallOperand(E))
      return false;
    const HighExpr *Inner = unwrapIntegerView(E);
    if (!Inner)
      return false;
    if (Inner->Type && Inner->Type->Kind == NdTypeKind::Ptr)
      return true;
    if (Inner->Kind == ExprKind::Addr)
      return true;
    if (auto Slot = namedFrameSlot(*Inner); Slot)
      return true;
    if (auto Member = typedMemberAccess(*Inner); Member)
      return true;
    if (Inner->Kind == ExprKind::Const) {
      if (Inner->ConstProvenance == ConstantAddressProvenance::Address ||
          Inner->ConstProvenance == ConstantAddressProvenance::DataAddress ||
          Inner->ConstProvenance == ConstantAddressProvenance::CodeAddress)
        return true;
      if (const auto Addr = constAddress(*Inner)) {
        if (isImageDataAddress(*Addr) || notesImageObject(*Addr))
          return true;
        // String/object VAs stay copy/string-ctor sources even when the
        // emitter has no BinaryImage (unit tests use 0x14000...).
        if (*Addr >= 0x10000)
          return true;
      }
      return false;
    }
    if (Inner->Kind == ExprKind::Call) {
      const TypeRef Ret = knownCallReturnType(*Inner);
      return Ret && Ret->Kind == NdTypeKind::Ptr;
    }
    if (Inner->Kind == ExprKind::Load && !Inner->Operands.empty() &&
        Inner->Operands[0])
      return Self(Self, Inner->Operands[0].get(), Depth + 1) ||
             (Inner->Type && Inner->Type->Kind == NdTypeKind::Ptr);
    if (Inner->Kind == ExprKind::BinOp &&
        (Inner->Op == NdOp::INT_ADD || Inner->Op == NdOp::INT_SUB) &&
        Inner->Operands.size() == 2) {
      if (Self(Self, Inner->Operands[0].get(), Depth + 1) ||
          Self(Self, Inner->Operands[1].get(), Depth + 1))
        return true;
      if (CurrentFunc && Inner->Operands[0] &&
          Inner->Operands[0]->Kind == ExprKind::Var &&
          isSyntheticEntryStackPointer(Inner->Operands[0]->Var, *CurrentFunc,
                                       Opts.TheArch))
        return true;
    }
    if (Inner->Kind != ExprKind::Var && Inner->Kind != ExprKind::Phi)
      return false;
    if (Inner->Var.Kind == MedVar::Param)
      return true;
    const std::string Name = copyForwardName(varName(Inner->Var));
    if (CtorSource(Name) || FieldForward.count(Name))
      return true;
    if (auto Fwd = ValueForward.find(Name);
        Fwd != ValueForward.end() && Fwd->second && Fwd->second != Inner)
      return Self(Self, Fwd->second, Depth + 1);
    const TypeRef ParamTy = declaredParamType(Inner->Var);
    return ParamTy && ParamTy->Kind == NdTypeKind::Ptr;
  };
  return Rec(Rec, Op, 0);
}

/// The AArch64 vector register \p V is the whole of or the low double of,
/// as its Q or D name in lower case; empty for any other view.
static std::string aarch64VectorView(const MedVar &V) {
  const auto &TRI = getTargetRegInfo(Arch::AArch64);
  if (V.Kind != MedVar::Reg || !TRI.GetRegName || !TRI.isVectorReg(V.RegOff))
    return {};
  // GetRegName reuses one buffer. Copy it before any other call.
  const std::string Reg(TRI.GetRegName(V.RegOff, V.Size));
  if (Reg.size() < 2 || (Reg.front() != 'Q' && Reg.front() != 'D') ||
      !llvm::all_of(llvm::StringRef(Reg).drop_front(),
                    [](char Ch) { return Ch >= '0' && Ch <= '9'; }))
    return {};
  return llvm::StringRef(Reg).lower();
}

/// The read of the AArch64 vector register \p E names as the machine holds
/// it: a Q register whole, a D register as the double or the bits its use
/// reads.
static std::string aarch64MachineVectorText(const HighExpr &E) {
  const std::string View = aarch64VectorView(E.Var);
  if (View.empty())
    return {};
  const std::string Number = View.substr(1);
  if (View.front() == 'q')
    return "({ unsigned __int128 __entry; __asm__ volatile(\"mov %0.16b, v" +
           Number + ".16b\" : \"=w\"(__entry)); __entry; })";
  if (E.Type && E.Type->Kind == NdTypeKind::Float &&
      E.Type->Size == sizeof(double))
    return "({ double __entry; __asm__ volatile(\"fmov %d0, d" + Number +
           "\" : \"=w\"(__entry)); __entry; })";
  return "({ uint64_t __entry; __asm__ volatile(\"fmov %0, d" + Number +
         "\" : \"=r\"(__entry)); __entry; })";
}

void HighCWriter::collectCapturedEntryRegisters(const HighFunc &Func) {
  CapturedEntryRegisters.clear();
  CapturedCallerFrame = false;
  SavesCallerFrame = false;
  // An observable save of the x86 frame pointer the function was entered
  // with keeps its caller's frame link, as LLVM C reads it: a prologue save
  // the code never reads back is left out before this, and keeps none.
  if (Opts.TheArch == Arch::X86 || Opts.TheArch == Arch::X64) {
    const auto &Registers = getTargetRegInfo(Opts.TheArch);
    walkStmts(Func.Body, [&](const HighStmt &S) {
      const HighExpr *Saved = S.Kind == StmtKind::Store && S.StoreVal
                                  ? unwrapIntegerView(S.StoreVal.get())
                                  : nullptr;
      if (Saved && Saved->Kind == ExprKind::Var &&
          Saved->Var.Kind == MedVar::Reg && Saved->Var.SSAVer == 0 &&
          Saved->Var.RenameTag < 0 &&
          Saved->Var.Size == Registers.PointerSize &&
          Registers.isFramePointer(Saved->Var.RegOff))
        SavesCallerFrame = true;
    });
  }
  const bool X64 = Opts.TheArch == Arch::X64;
  if ((Opts.TheArch != Arch::AArch64 && !X64) || Func.IsVariadic)
    return;
  const auto &TRI = getTargetRegInfo(Opts.TheArch);
  if (!TRI.GetRegName || TRI.PointerSize == 0)
    return;

  struct CandidateReg {
    uint64_t Offset = 0;
    /// A caller-saved general register: the kind whose saving shows a
    /// context save.
    bool CallerSaved = false;
    /// A register parameter of the printed signature: it counts as saved,
    /// and stays that parameter.
    bool Parameter = false;
  };
  const auto AsEntry = [&](const MedVar &V) -> std::optional<CandidateReg> {
    // A register parameter a context save stores is one of its registers.
    if (X64 && V.Kind == MedVar::Param && V.RegOff != kNoParamReg &&
        x64MachineRegister(V) == X64MachineRegister::General)
      return CandidateReg{V.RegOff, !TRI.isCalleeSaveReg(V.RegOff), true};
    // HighVarRename keeps a later definition's register offset, clears its
    // SSA version, and gives it a rename tag. That local is not the value
    // this function was entered with. The incoming register has no tag.
    const X64MachineRegister Machine =
        X64 ? x64MachineRegister(V) : X64MachineRegister::None;
    // A vector register a context save stores with the general ones: an
    // SSE register on x86-64, a Q or a D register on AArch64.
    const bool Vector = X64 ? Machine == X64MachineRegister::Vector
                            : !aarch64VectorView(V).empty();
    if (V.Kind != MedVar::Reg || V.SSAVer != 0 || V.RenameTag >= 0 ||
        (V.Size != TRI.PointerSize && !Vector))
      return std::nullopt;
    if (TRI.isLinkRegister(V.RegOff) || TRI.isPlatformRegister(V.RegOff) ||
        TRI.isStackPointer(V.RegOff) || TRI.isFlag(V.RegOff, V.Size))
      return std::nullopt;
    const char *RegName = TRI.GetRegName(V.RegOff, V.Size);
    if (!RegName || (X64 ? Machine == X64MachineRegister::None
                         : RegName[0] != 'X' && !Vector))
      return std::nullopt;
    const std::string Name = rawVarName(V);
    if (Name.empty() || isEmittedParamName(Name))
      return std::nullopt;
    return CandidateReg{V.RegOff, !Vector && !TRI.isCalleeSaveReg(V.RegOff),
                        false};
  };
  const auto PeeledVar = [&](const HighExpr *E) -> const HighExpr * {
    const HighExpr *Inner = unwrapIntegerView(E);
    if (!Inner ||
        (Inner->Kind != ExprKind::Var && Inner->Kind != ExprKind::Phi))
      return nullptr;
    return Inner;
  };

  struct Copy {
    std::string Dest;
    const HighExpr *Val = nullptr;
  };
  std::vector<Copy> Copies;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (S.Kind != StmtKind::Assign || !S.Dst || !S.Val)
      return;
    if (S.Dst->Kind != ExprKind::Var && S.Dst->Kind != ExprKind::Phi)
      return;
    const std::string Dest = rawVarName(S.Dst->Var);
    if (!Dest.empty())
      Copies.push_back({Dest, S.Val.get()});
  });
  std::map<std::string, CandidateReg> CopiedEntry;
  for (size_t Round = 0; Round <= Copies.size(); ++Round) {
    bool Progress = false;
    for (const Copy &C : Copies) {
      if (CopiedEntry.count(C.Dest))
        continue;
      const HighExpr *Src = PeeledVar(C.Val);
      if (!Src)
        continue;
      if (std::optional<CandidateReg> Entry = AsEntry(Src->Var)) {
        CopiedEntry.emplace(C.Dest, *Entry);
        Progress = true;
        continue;
      }
      const auto Earlier = CopiedEntry.find(rawVarName(Src->Var));
      if (Earlier == CopiedEntry.end())
        continue;
      CopiedEntry.emplace(C.Dest, Earlier->second);
      Progress = true;
    }
    if (!Progress)
      break;
  }

  struct Use {
    bool Capture = false;
    bool Other = false;
    bool CallerSaved = false;
    bool Parameter = false;
  };
  std::map<uint64_t, Use> Uses;
  const auto Note = [&](CandidateReg Entry, bool Capture) {
    Use &U = Uses[Entry.Offset];
    U.CallerSaved = Entry.CallerSaved;
    U.Parameter = Entry.Parameter;
    if (Capture)
      U.Capture = true;
    else
      U.Other = true;
  };
  const auto NoteExpr = [&](const HighExpr *E, bool Capture) {
    const HighExpr *Src = PeeledVar(E);
    if (!Src)
      return false;
    if (std::optional<CandidateReg> Entry = AsEntry(Src->Var)) {
      Note(*Entry, Capture);
      return true;
    }
    const auto Copied = CopiedEntry.find(rawVarName(Src->Var));
    if (Copied == CopiedEntry.end())
      return false;
    Note(Copied->second, Capture);
    return true;
  };
  const auto returnsEntryFramePointer = [&](const HighExpr *E) {
    const auto Entry = AsEntry(E->Var);
    const auto Copied = CopiedEntry.find(rawVarName(E->Var));
    const uint64_t Offset = Entry ? Entry->Offset
                            : Copied != CopiedEntry.end()
                                ? Copied->second.Offset
                                : ~0ull;
    return TRI.isFramePointer(Offset);
  };
  const auto Walk = [&](auto &&Self, const HighExpr *E,
                        bool CapturePos) -> void {
    if (!E)
      return;
    if (CapturePos && NoteExpr(E, /*Capture=*/true))
      return;
    if ((E->Kind == ExprKind::Var || E->Kind == ExprKind::Phi) &&
        !NoteExpr(E, /*Capture=*/false) && CapturePos)
      return;
    if (E->Kind == ExprKind::Var || E->Kind == ExprKind::Phi)
      NoteExpr(E, /*Capture=*/false);
    E->forEachChildExpr(
        [&](const ExprPtr &Child) { Self(Self, Child.get(), false); });
  };
  walkStmts(Func.Body, [&](const HighStmt &S) {
    const bool MemoryAssign = S.Kind == StmtKind::Assign && S.Dst &&
                              S.Dst->Kind != ExprKind::Var &&
                              S.Dst->Kind != ExprKind::Phi;
    const HighExpr *CopySrc = PeeledVar(S.Val.get());
    const bool RegisterCopy =
        S.Kind == StmtKind::Assign && S.Dst && CopySrc &&
        (S.Dst->Kind == ExprKind::Var || S.Dst->Kind == ExprKind::Phi) &&
        (AsEntry(CopySrc->Var) || CopiedEntry.count(rawVarName(CopySrc->Var)));
    if (S.Kind == StmtKind::Store) {
      Walk(Walk, S.StoreAddr.get(), false);
      Walk(Walk, S.StoreVal.get(), true);
    } else if (MemoryAssign) {
      Walk(Walk, S.Dst.get(), false);
      Walk(Walk, S.Val.get(), true);
    } else if (RegisterCopy) {
      // Defining the copy is not a use of the saved register.
    } else if (const HighExpr *Returned = S.Kind == StmtKind::Return
                                              ? PeeledVar(S.RetVal.get())
                                              : nullptr;
               Returned && returnsEntryFramePointer(Returned)) {
      // Handing back the frame pointer the function was entered with hands
      // back its caller's frame, as Go's `getfp` does.
      NoteExpr(Returned, /*Capture=*/true);
    } else {
      for (const ExprPtr *E : {&S.Cond, &S.Dst, &S.Val, &S.CallExpr, &S.RetVal,
                               &S.StoreAddr, &S.StoreVal, &S.SwitchExpr})
        if (*E)
          Walk(Walk, E->get(), false);
    }
    for (const HighEHClause &Clause : S.EHClauses)
      Walk(Walk, Clause.FilterValue.get(), false);
  });

  // Four caller-saved registers is the smallest group that is a context
  // save rather than one lost temporary. x9-x12 are that group; the kernel
  // entry saves x9-x17. Fewer stay unknown.
  constexpr unsigned kContextSaveCallerSaved = 4;
  unsigned CallerSaved = 0, CallerSavedParameters = 0;
  for (const auto &Item : Uses)
    if (Item.second.Capture && !Item.second.Other && Item.second.CallerSaved)
      ++(Item.second.Parameter ? CallerSavedParameters : CallerSaved);
  // Most caller-saved registers of x86-64 carry arguments, and a function
  // that stores four arguments keeps no context. A parameter it only stores
  // counts where the function stores a register no caller gives it.
  if (X64 && x64SavesUngivenRegister([&](uint64_t Register) {
        const auto Used = Uses.find(Register);
        if (Used == Uses.end())
          return X64EntryUse::None;
        return Used->second.Capture && !Used->second.Other &&
                       !Used->second.Parameter
                   ? X64EntryUse::Stored
                   : X64EntryUse::Read;
      }))
    CallerSaved += CallerSavedParameters;
  // LLVM C captures the registers of a function that keeps those of the code
  // it interrupted, however few it stores.
  const bool Interrupted =
      keepsInterruptedRegisters(Opts.TheArch, [&](uint64_t Register) {
        const auto Used = Uses.find(Register);
        return Used != Uses.end() && Used->second.Capture &&
               !Used->second.Parameter;
      });
  if (CallerSaved < kContextSaveCallerSaved && !Interrupted) {
    // The frame pointer alone is still a context's: a function that stores
    // the one it was entered with and reads it no other way keeps its
    // caller's frame, as Go's mcall, gosave and morestack do in gobuf.bp.
    CapturedCallerFrame = llvm::any_of(Uses, [&](const auto &Item) {
      return Item.second.Capture && !Item.second.Other &&
             TRI.isFramePointer(Item.first);
    });
    return;
  }
  for (const auto &Item : Uses)
    if (Item.second.Capture && !Item.second.Other && !Item.second.Parameter)
      CapturedEntryRegisters.insert(Item.first);
}

void HighCWriter::collectUnknownOnlyNames(const HighFunc &Func) {
  UnknownOnlyNames.clear();
  AssignedNames.clear();
  walkStmts(Func.Body, [&](const HighStmt &S) {
    const HighExpr *Call =
        S.Kind == StmtKind::Call ? S.CallExpr.get() : S.Val.get();
    if (Call && Call->Kind == ExprKind::Call)
      for (const MedVar &Output : Call->IntrinsicOutputs) {
        const std::string Name = varName(Output);
        if (!Name.empty())
          AssignedNames.insert(Name);
      }
    if (S.Kind != StmtKind::Assign || !S.Dst)
      return;
    if (S.Dst->Kind != ExprKind::Var && S.Dst->Kind != ExprKind::Phi)
      return;
    const std::string Name = varName(S.Dst->Var);
    if (!Name.empty())
      AssignedNames.insert(Name);
  });
  // Each `__except` arm assigns GetExceptionCode() to its handler's name.
  for (const auto &[HandlerVA, Name] : SEHExceptionCodeNames) {
    (void)HandlerVA;
    AssignedNames.insert(Name);
  }
  // A name has no payload only if every definition is missing. Count
  // the definitions still capable of providing one. Each copy loses
  // that possibility once, when its input becomes known to be absent.
  constexpr size_t NoUse = std::numeric_limits<size_t>::max();
  struct State {
    const std::string *Name;
    size_t FirstUse = NoUse;
    size_t Pending = 0;
    bool Defined = false;
  };
  struct Use {
    size_t Destination;
    size_t Next;
  };
  std::unordered_map<std::string, size_t> Ids;
  std::vector<State> States;
  std::vector<Use> Uses;
  const auto Id = [&](const std::string &Name) {
    const auto [It, Added] = Ids.try_emplace(Name, States.size());
    if (Added)
      States.push_back({&It->first});
    return It->second;
  };
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (S.Kind != StmtKind::Assign || !S.Dst || !S.Val)
      return;
    // Machine register reuse does not redefine the incoming source
    // parameter; statement rendering omits the same synthetic copy.
    if (isIncomingParamReuseAssign(S))
      return;
    if (S.Dst->Kind != ExprKind::Var && S.Dst->Kind != ExprKind::Phi)
      return;
    const std::string Name = varName(S.Dst->Var);
    if (Name.empty())
      return;
    const size_t Destination = Id(Name);
    States[Destination].Defined = true;
    if (S.Val->Kind == ExprKind::Call && knownVoidCall(*S.Val))
      return;
    std::optional<size_t> Source;
    if (unknownCallOperand(wholeTransferInput(S.Val.get()),
                           [&](const std::string &Input) {
                             Source = Id(Input);
                             return false;
                           }))
      return;
    ++States[Destination].Pending;
    if (Source) {
      auto &Head = States[*Source].FirstUse;
      Uses.push_back({Destination, Head});
      Head = Uses.size() - 1;
    }
  });

  // Parameters and cycles with no proof of absence must keep their values.
  llvm::SmallVector<size_t> Work;
  for (size_t I = 0; I < States.size(); ++I)
    if (States[I].Defined && !States[I].Pending)
      Work.push_back(I);
  while (!Work.empty()) {
    const State &S = States[Work.pop_back_val()];
    UnknownOnlyNames.insert(*S.Name);
    for (size_t I = S.FirstUse; I != NoUse; I = Uses[I].Next) {
      const size_t To = Uses[I].Destination;
      --States[To].Pending;
      if (!States[To].Pending)
        Work.push_back(To);
    }
  }
  collectCtorSourceNames(Func);
}

void HighCWriter::collectCtorSourceNames(const HighFunc &Func) {
  CtorSourceNames.clear();
  // Each assignment the rounds read, in walk order, and the names its last
  // test read CtorSourceNames for: the test reads nothing else that a round
  // changes, so it gives what it gave until one of them joins the set.
  struct Assignment {
    std::string Name;
    const HighExpr *Value;
    std::vector<std::string> Read;
    size_t TestedAt = 0;
    bool Tested = false;
  };
  std::vector<Assignment> Assignments;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (S.Kind != StmtKind::Assign || !S.Dst || !S.Val)
      return;
    if (S.Dst->Kind != ExprKind::Var && S.Dst->Kind != ExprKind::Phi)
      return;
    std::string Name = varName(S.Dst->Var);
    if (!Name.empty())
      Assignments.push_back({std::move(Name), S.Val.get(), {}});
  });
  std::unordered_map<std::string, size_t> JoinedAt;
  size_t Clock = 0;
  bool Changed = true;
  unsigned Guard = 0;
  while (Changed &&
         Guard++ <
             ::neverd::limits::backend::
                 kHighCExprWriterHighCWriterCollectCtorSourceNamesGuardLimit) {
    Changed = false;
    for (Assignment &A : Assignments) {
      if (CtorSourceNames.count(A.Name))
        continue;
      if (A.Tested && llvm::none_of(A.Read, [&](const std::string &Name) {
            const auto It = JoinedAt.find(Name);
            return It != JoinedAt.end() && It->second > A.TestedAt;
          }))
        continue;
      A.Read.clear();
      const bool Source = ctorSourceExpr(A.Value, [&](const std::string &Name) {
        A.Read.push_back(Name);
        return CtorSourceNames.count(Name) != 0;
      });
      A.Tested = true;
      A.TestedAt = Clock;
      if (Source) {
        CtorSourceNames.insert(A.Name);
        JoinedAt[A.Name] = ++Clock;
        Changed = true;
      }
    }
  }
}

TypeRef HighCWriter::knownCallReturnType(const HighExpr &E) const {
  if (E.Kind != ExprKind::Call || E.IntrinsicId != Intrinsic::None)
    return {};
  if (E.Win64WordPairCall && !calledDefinition(E))
    return E.Type;
  if (E.SourceCallHint &&
      E.SourceCallHint->CallKind == SourceCallTypeHint::Kind::Analyst)
    return callResultType(E);
  const std::string Name = callIdentifier(E);
  if (const MsvcCallee *Msvc = msvcMember(Name))
    return msvcSyntheticReturn(Msvc->ReturnKind);
  const auto Defined = DefinedFunctionsByIdentifier.find(Name);
  // A bound source declaration determines the definition's printed return
  // type, even when optional debug information disagrees.
  if (Defined != DefinedFunctionsByIdentifier.end() && Defined->second &&
      Defined->second->SourceTypeHint)
    if (const auto Return = declaredFunctionReturnType(*Defined->second))
      return Return;
  if (const auto Callee = debugCallee(E);
      Callee && debugCallReturnIsDeclared(E, *Callee)) {
    if (TypeRef Kept = keptDefinitionResult(E, *Callee))
      return Kept;
    if (auto Carrier = recordCallResultCarrier(E, *Callee))
      return Carrier;
    // A result whose type C cannot spell is the register it arrives in.
    if (!hasCValueLayout(Callee->ReturnType))
      return {};
    return Callee->ReturnType;
  }
  // A function this unit defines returns the type its definition prints.
  if (Defined != DefinedFunctionsByIdentifier.end() && Defined->second)
    return analyzeVoidReturn(*Defined->second) ? NdType::makeVoid()
                                               : Defined->second->ReturnType;
  // A C library routine returns the floating type its declaration names,
  // or a math routine the one its arguments have.
  if (const libc::LibCPrototype *Prototype = calleePrototype(E)) {
    if (const uint16_t Bytes = libc::floatReturnBytes(*Prototype))
      return NdType::makeFloat(Bytes);
    return {};
  }
  if (const auto Arity = libc::libcArityForSymbol(Name, Opts.libcVariant()))
    if (const uint16_t Bytes = libc::floatReturnBytes(*Arity))
      return NdType::makeFloat(Bytes);
  if (E.Type &&
      (E.Type->Kind == NdTypeKind::Float || E.Type->RegisterReturnRecord))
    return E.Type;
  return {};
}

bool HighCWriter::knownVoidCall(const HighExpr &E) const {
  if (E.Kind != ExprKind::Call || E.IntrinsicId != Intrinsic::None)
    return false;
  // A function this unit defines returns what its definition declares: a
  // bound source signature decides over debug information.
  if (const HighFunc *Definition = calledDefinition(E)) {
    if (const TypeRef Declared = declaredFunctionReturnType(*Definition))
      return Declared->Kind == NdTypeKind::Void;
    return analyzeVoidReturn(*Definition);
  }
  // Other special-member rows are declared `void` too, but an MSVC
  // constructor or assignment returns `this`, and so does an ARM32 Itanium
  // destructor: a read of their result is real.
  const auto StatedVoid = [&] {
    const auto Callee = debugCallee(E);
    return Callee && Callee->ReturnType &&
           Callee->ReturnType->Kind == NdTypeKind::Void;
  };
  if (const MsvcCallee *Msvc = msvcMember(callIdentifier(E))) {
    if (Msvc->Kind != MsvcCalleeKind::Dtor)
      return false;
    // Debug information names one without a public symbol as its source does,
    // `A::~A`.
    const std::string Target = resolvedCallTarget(E);
    return isMsvcDestructorName(Target) ||
           (Opts.Format == BinaryFormat::COFF &&
            !llvm::StringRef(Target).starts_with("?") && StatedVoid());
  }
  if (debugCallee(E))
    return StatedVoid();
  // A direct source declaration (e.g. a kernel format logger) also
  // fixes the return type even when no debug information is present.
  if (!E.IsIndirectCall && E.SourceCalleeType && E.SourceCalleeType->RetType)
    return E.SourceCalleeType->RetType->Kind == NdTypeKind::Void;
  if (const libc::LibCPrototype *Prototype = calleePrototype(E))
    return Prototype->Return == "void";
  // A routine a C library header declares returns what the header says:
  // `free` returns nothing, and `v = free(p)` is no C.
  if (const llvm::StringRef Symbol = headerDeclaredCallee(E);
      !Symbol.empty() && callIdentifier(E) == Symbol)
    return libc::libcResult(Symbol, Opts.libcVariant()) ==
           libc::LibCResult::Void;
  return false;
}

std::string HighCWriter::intrinsicOperandStr(const HighExpr &E) {
  return exprStr(intrinsicOperandExpr(E));
}

const HighExpr &HighCWriter::intrinsicOperandExpr(const HighExpr &E) const {
  const HighExpr *P = peelIntegerViewOps(&E);
  if (!P)
    return E;
  // A view wider than its source extends it, with zeros or its sign.  The
  // source's text says so only where C's own conversion to the wide type
  // extends the same way: zeros for an unsigned source, its sign for a
  // signed one.  A zero-extended signed source keeps the extension's text.
  if (P->Type && E.Type && P->Type->Size < E.Type->Size) {
    bool Zero = false, Sign = false;
    for (const HighExpr *Cur = &E; Cur && Cur != P;
         Cur = Cur->Operands.empty() ? nullptr : Cur->Operands[0].get())
      if (Cur->Kind == ExprKind::UnaryOp &&
          (Cur->Op == NdOp::INT_ZEXT || Cur->Op == NdOp::INT_SEXT) &&
          Cur->Operands.size() == 1 && Cur->Operands[0] &&
          Cur->Operands[0]->Type && Cur->Type &&
          Cur->Operands[0]->Type->Size < Cur->Type->Size)
        (Cur->Op == NdOp::INT_ZEXT ? Zero : Sign) = true;
    const bool SourceSigned =
        P->Type->Kind == NdTypeKind::Int && P->Type->IsSigned;
    if ((Zero && Sign) || (Zero && SourceSigned) || (Sign && !SourceSigned))
      return E;
  }
  if (P->Kind == ExprKind::Var || P->Kind == ExprKind::Phi ||
      P->Kind == ExprKind::Const || P->Kind == ExprKind::Load)
    return *P;
  return E;
}

const HighExpr *HighCWriter::peelIntegerViewOps(const HighExpr *E) const {
  const HighExpr *Inner = unwrapIntegerView(E);
  unsigned Peel = 0;
  while (Inner && Peel++ < limits::kMaxIntegerViewUnwrapDepth) {
    if (Inner->Kind == ExprKind::BinOp && Inner->Op == NdOp::SUBBYTES &&
        Inner->Operands.size() == 2 && Inner->Operands[0] &&
        Inner->Operands[1] && Inner->Operands[1]->Kind == ExprKind::Const &&
        Inner->Operands[1]->ConstVal == 0) {
      Inner = unwrapIntegerView(Inner->Operands[0].get());
      continue;
    }
    const HighExpr *Next = unwrapIntegerView(Inner);
    if (Next && Next != Inner) {
      Inner = Next;
      continue;
    }
    break;
  }
  return Inner;
}

std::string HighCWriter::addrStr(const HighExpr &E, int ParentPrec,
                                 bool ProjectImageBacking) {
  return addressText(E, ParentPrec, ProjectImageBacking,
                     /*Dereferenced=*/false);
}

std::string HighCWriter::memoryAddress(const HighExpr &E,
                                       NdMemoryAddressSpace Space) {
  return addressText(E, 0, Space == NdMemoryAddressSpace::Default,
                     /*Dereferenced=*/true);
}

std::string HighCWriter::addressText(const HighExpr &E, int ParentPrec,
                                     bool ProjectImageBacking,
                                     bool Dereferenced) {
  if (ProjectImageBacking && ProjectFrameAliasesIntoStorage)
    if (const auto Disp = certifiedFrameStorageDisplacement(E))
      return frameRecordAddress(*Disp);
  if (ProjectImageBacking && E.Kind == ExprKind::Const)
    if (auto Anchored = anchoredOwnerAddress(E))
      return *Anchored;
  if (auto VA = constAddress(E)) {
    if (!ProjectImageBacking)
      return constStr(*VA, E.Type);
    if (const auto Closure = GoStaticClosures.find(*VA);
        Closure != GoStaticClosures.end())
      return "&" + Closure->second.Name;
    if (auto Backing = imageBackingAddress(*VA))
      return *Backing;
    if (!*VA && Dereferenced)
      return c_memory::ZeroAddress.str();
  }
  const HighExpr *Inner = ProjectImageBacking ? &E : &intrinsicOperandExpr(E);
  if (!Inner)
    Inner = &E;
  if (Inner->Kind == ExprKind::BinOp &&
      (Inner->Op == NdOp::INT_ADD || Inner->Op == NdOp::INT_SUB) &&
      Inner->Operands.size() == 2 && Inner->Operands[0] && Inner->Operands[1]) {
    const HighExpr *Lhs = peelIntegerViewOps(Inner->Operands[0].get());
    const HighExpr *Rhs = peelIntegerViewOps(Inner->Operands[1].get());
    if (!Lhs)
      Lhs = Inner->Operands[0].get();
    if (!Rhs)
      Rhs = Inner->Operands[1].get();
    const HighExpr *Base = nullptr;
    const HighExpr *Off = nullptr;
    const bool Minus = Inner->Op == NdOp::INT_SUB;
    if (Rhs->Kind == ExprKind::Const) {
      Base = Lhs;
      Off = Rhs;
    } else if (!Minus && Lhs->Kind == ExprKind::Const) {
      Base = Rhs;
      Off = Lhs;
    }
    if (Base && Off && Off->Kind == ExprKind::Const) {
      // A displacement anchored before its owner's section is that object's
      // address less the distance, which the integer base adds to, whatever
      // object lies at the displacement itself.
      if (ProjectImageBacking && !Minus)
        if (auto Anchored = anchoredOwnerAddress(*Off)) {
          constexpr int AddPrec = 9;
          std::string B = addrStr(*Base, AddPrec, ProjectImageBacking);
          if (B != "frame_base" &&
              !llvm::StringRef(B).starts_with("(uintptr_t)"))
            B = "(uintptr_t)(" + B + ")";
          std::string S = B + " + " + *Anchored;
          return ParentPrec >= AddPrec ? "(" + S + ")" : S;
        }
      if (ProjectImageBacking) {
        if (auto Member = typedMemberAddress(*Inner))
          return "&" + *Member;
        if (auto Element = declaredElementAddress(*Inner))
          return Element->Text;
        if (auto Slot = namedFrameSlot(*Inner))
          return "&" + *Slot;
        // The constant is the table and the rest the offset into it.  The
        // offset prints as the operand is, not as what peeling found under
        // it: `(u64)(u8)i` indexes by the low byte of `i`, not by `i`.  A
        // header address is `__ImageBase`'s, which the rest is added to.
        if (Base->Kind != ExprKind::Const &&
            (indexedImageBase(*Inner) == Off ||
             (!Minus && isImageBaseConstant(*Off))))
          if (auto Table = imageBackingAddress(Off->ConstVal)) {
            constexpr int AddPrec = 9;
            const HighExpr &Index =
                Off == Rhs ? *Inner->Operands[0] : *Inner->Operands[1];
            std::string S =
                "(uintptr_t)" + *Table + " + " +
                integerView(
                    Index,
                    NdType::makeInt(getTargetRegInfo(Opts.TheArch).PointerSize,
                                    false),
                    AddPrec);
            return ParentPrec >= AddPrec ? "(" + S + ")" : S;
          }
      }
      constexpr int AddPrec = 9;
      // Peeling identifies the base/offset pattern; the emitted base must keep
      // its original truncation or extension before conversion to a pointer.
      const HighExpr &BaseExpression =
          Base == Lhs ? *Inner->Operands[0] : *Inner->Operands[1];
      std::string B = addrStr(BaseExpression, AddPrec, ProjectImageBacking);
      TypeRef BaseTy = Base->Type;
      if ((Base->Kind == ExprKind::Var || Base->Kind == ExprKind::Phi))
        if (auto Declared = declaredParamType(Base->Var))
          BaseTy = Declared;
      const bool BytePtr = BaseTy && BaseTy->Kind == NdTypeKind::Ptr &&
                           BaseTy->Pointee &&
                           BaseTy->Pointee->Kind == NdTypeKind::Int &&
                           BaseTy->Pointee->Size == 1;
      // addrStr gives a pointer variable as the pointer itself.  A void or
      // byte pointer offsets by bytes (GNU C for void *), so the access needs
      // no integer round trip: `*(_QWORD *)(p + 8)`; another pointer type
      // takes its integer view for a byte offset.
      if (ProjectImageBacking && isBarePointerName(*Base, B)) {
        if (BytePtr || pointsToVoid(declaredTypeOf(*Base, B))) {
          std::string S = B + (Minus ? " - " : " + ") + constStr(Off->ConstVal);
          return ParentPrec >= AddPrec ? "(" + S + ")" : S;
        }
        B = "(uintptr_t)" + B;
      }
      // Byte offsets from an unsigned pointer-width integer already wrap
      // like the machine address: the frame base, or a local or parameter
      // declared that way.
      const uint16_t PointerBytes = getTargetRegInfo(Opts.TheArch).PointerSize;
      const auto Declared = DeclaredCTypes.find(B);
      const bool UnsignedWord =
          B == "frame_base" ||
          (Declared != DeclaredCTypes.end() && Declared->second &&
           Declared->second->Kind == NdTypeKind::Int &&
           !Declared->second->IsSigned && !Declared->second->IsEnum &&
           Declared->second->Size == PointerBytes) ||
          ((Base->Kind == ExprKind::Var || Base->Kind == ExprKind::Phi) &&
           Base->Var.Kind == MedVar::Param && BaseTy &&
           BaseTy->Kind == NdTypeKind::Int && !BaseTy->IsSigned &&
           !BaseTy->IsEnum && BaseTy->Size == PointerBytes &&
           B == varName(Base->Var));
      if (!BytePtr && !UnsignedWord &&
          !llvm::StringRef(B).starts_with("(uintptr_t)"))
        B = "(uintptr_t)(" + B + ")";
      std::string S = B + (Minus ? " - " : " + ") + constStr(Off->ConstVal);
      if (ParentPrec >= AddPrec)
        return "(" + S + ")";
      return S;
    }
  }
  // A scale, mask or displacement can also be an image VA, particularly
  // when the per-CPU section starts at zero. Print it as an integer at
  // the point of use, without changing a shared expression's provenance.
  llvm::SaveAndRestore<bool> Offset(InSegmentOffset, !ProjectImageBacking);
  // A view of an indexed sum still reads the table. Keep the view itself
  // (which may narrow or extend the sum) and name only its base as storage.
  llvm::SaveAndRestore<const HighExpr *> Table(
      IndexedAddressOperand, ProjectImageBacking && !ImageBackings.empty()
                                 ? indexedImageBase(E)
                                 : nullptr);
  // An address needs only the bits, so a signed carrier result gives its
  // unsigned carrier.
  const HighExpr &Printed = Inner != &E ? *Inner : E;
  std::string Text = exprStr(Printed, ParentPrec);
  // A pointer variable is the address itself: every access converts it.
  if (ProjectImageBacking)
    if (auto Pointer = declaredPointerName(Printed, Text))
      return *Pointer;
  if (auto Carrier = unsignedCarrierText(Printed, ParentPrec))
    return *Carrier;
  return Text;
}

bool HighCWriter::isBarePointerName(const HighExpr &E,
                                    llvm::StringRef Text) const {
  std::string Storage;
  Text = plainText(Text, Storage);
  return (E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi) &&
         !Text.empty() &&
         (llvm::isAlpha(Text.front()) || Text.front() == '_') &&
         llvm::all_of(Text,
                      [](char C) { return llvm::isAlnum(C) || C == '_'; }) &&
         pointerNeedsIntegerView(declaredTypeOf(E, Text));
}

std::optional<std::string>
HighCWriter::declaredPointerName(const HighExpr &E,
                                 llvm::StringRef Text) const {
  // Only the integer view a pointer variable prints with, around its name.
  if (E.Kind != ExprKind::Var && E.Kind != ExprKind::Phi)
    return std::nullopt;
  if (!Text.consume_front("(uintptr_t)") || Text.empty() ||
      !(llvm::isAlpha(Text.front()) || Text.front() == '_') ||
      !llvm::all_of(Text, [](char C) { return llvm::isAlnum(C) || C == '_'; }))
    return std::nullopt;
  if (!pointerNeedsIntegerView(declaredTypeOf(E, Text)))
    return std::nullopt;
  return Text.str();
}

TypeRef HighCWriter::declaredTypeOf(const HighExpr &E,
                                    llvm::StringRef Name) const {
  if (E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi)
    if (TypeRef Stated = statedVariableType(E.Var))
      return Stated;
  if (E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi)
    if (TypeRef Param = declaredParamType(E.Var))
      return Param;
  if (auto It = DeclaredCTypes.find(Name.str()); It != DeclaredCTypes.end())
    return It->second;
  return nullptr;
}

bool HighCWriter::pointsToVoid(const TypeRef &Ty) {
  return Ty && Ty->Kind == NdTypeKind::Ptr &&
         (!Ty->Pointee || Ty->Pointee->Kind == NdTypeKind::Void);
}

bool HighCWriter::isIntegerViewOfScalar(const HighExpr &E) const {
  const HighExpr *Inner = peelIntegerViewOps(&E);
  return Inner &&
         (Inner->Kind == ExprKind::Var || Inner->Kind == ExprKind::Phi);
}

const HighExpr *HighCWriter::typedCallResult(const HighExpr *E) const {
  const HighExpr *Inner = E;
  TypeRef View;
  for (unsigned Depth = 0; Inner && Depth < limits::kMaxIntegerViewUnwrapDepth;
       ++Depth) {
    if (Inner->Kind == ExprKind::Call) {
      TypeRef Return = knownCallReturnType(*Inner);
      if (!Return)
        Return = Inner->Type;
      const TypeRef Carrier = Inner->Type ? Inner->Type : Return;
      // Only identical integer views can disappear around a call. Its
      // identity alone proves neither a truncation nor a sign change safe.
      // A wider lifted carrier also differs from the declared C result.
      if (!Return || Return->Kind != NdTypeKind::Int || !Carrier ||
          Carrier->Kind != NdTypeKind::Int || Return->Size != Carrier->Size ||
          Return->IsSigned != Carrier->IsSigned ||
          (View &&
           (View->Size != Return->Size || View->IsSigned != Return->IsSigned)))
        return nullptr;
      return Inner;
    }
    const TypeRef Type = Inner->Kind == ExprKind::Cast && Inner->CastTo
                             ? Inner->CastTo
                             : Inner->Type;
    if (!Type || Type->Kind != NdTypeKind::Int ||
        (View &&
         (View->Size != Type->Size || View->IsSigned != Type->IsSigned)))
      return nullptr;
    View = Type;
    if (Inner->Kind == ExprKind::Var || Inner->Kind == ExprKind::Phi) {
      const std::string Name = copyForwardName(varName(Inner->Var));
      if (auto Fwd = ValueForward.find(Name);
          Fwd != ValueForward.end() && Fwd->second && Fwd->second != Inner) {
        Inner = Fwd->second;
        continue;
      }
      return nullptr;
    }
    const bool ScalarView =
        (Inner->Kind == ExprKind::Cast || Inner->Kind == ExprKind::BitCast ||
         (Inner->Kind == ExprKind::UnaryOp &&
          (Inner->Op == NdOp::INT_ZEXT || Inner->Op == NdOp::INT_SEXT))) &&
        Inner->Operands.size() == 1;
    const bool LowPart = Inner->Kind == ExprKind::BinOp &&
                         Inner->Op == NdOp::SUBBYTES &&
                         Inner->Operands.size() == 2 && Inner->Operands[1] &&
                         Inner->Operands[1]->Kind == ExprKind::Const &&
                         Inner->Operands[1]->ConstVal == 0;
    if ((!ScalarView && !LowPart) || !Inner->Operands[0])
      return nullptr;
    Inner = Inner->Operands[0].get();
  }
  return nullptr;
}

bool HighCWriter::isCtorSourceExpr(const HighExpr *Op) const {
  return ctorSourceExpr(Op, [this](const std::string &Name) {
    return CtorSourceNames.count(Name) != 0;
  });
}

bool HighCWriter::isCtorDisplayOperand(const HighExpr *Op) const {
  if (!Op || isUnknownCallOperand(Op))
    return false;
  if (isCtorSourceExpr(Op))
    return true;
  const HighExpr *Inner = unwrapIntegerView(Op);
  return Inner && Inner->Kind == ExprKind::Const && Inner->ConstVal < 0x10000;
}

bool HighCWriter::isUnknownCallOperand(const HighExpr *Op) const {
  return unknownCallOperand(Op, [this](const std::string &Name) {
    return UnknownOnlyNames.count(Name) != 0;
  });
}

// XOR with a literal preserves availability. Classify that input the
// same way when finding names with no payload and when writing a flag.
// A concatenation with a missing high part may still have useful low bytes.
const HighExpr *HighCWriter::wholeTransferInput(const HighExpr *Op) const {
  if (Op && Op->Kind == ExprKind::BinOp && Op->Op == NdOp::INT_XOR)
    if (const auto *Source = deferredScalarSource(*Op))
      return Source;
  return Op;
}

bool HighCWriter::isDeferredUnknownInput(const HighExpr *Op) const {
  if (isUnknownCallOperand(wholeTransferInput(Op)))
    return true;
  return deferredLowPart(*Op, /*RequireIntegerPayload=*/false) != nullptr;
}

const HighExpr *HighCWriter::deferredLowPart(const HighExpr &Value,
                                             bool RequireIntegerPayload) const {
  if (Value.Kind != ExprKind::BinOp || Value.Op != NdOp::CONCAT ||
      Value.Operands.size() != 2 || !Value.Operands[0] || !Value.Operands[1] ||
      !isUnknownCallOperand(Value.Operands[0].get()))
    return nullptr;
  // A deferred write must never discard an observation on the known side.
  const HighExpr *Low = Value.Operands[1].get();
  while (Low &&
         (Low->Kind == ExprKind::Cast || Low->Kind == ExprKind::BitCast) &&
         Low->Operands.size() == 1)
    Low = Low->Operands[0].get();
  if (!Low || (Low->Kind != ExprKind::Const &&
               (Low->Kind != ExprKind::Var || Low->Var.Kind != MedVar::Param)))
    return nullptr;
  const auto &High = Value.Operands[0];
  const auto &Payload = Value.Operands[1];
  if (RequireIntegerPayload &&
      (!deferredPrefixDemand(Value, Value) ||
       !deferredPrefixDemand(*High, *High) ||
       !deferredPrefixDemand(*Payload, *Low) ||
       High->Type->Size + Payload->Type->Size != Value.Type->Size))
    return nullptr;
  return Payload.get();
}

bool HighCWriter::looksLikeHiddenSretOperand(const HighExpr *Op) const {
  if (!Op)
    return false;
  const HighExpr *Inner = unwrapIntegerView(Op);
  if (!Inner)
    Inner = Op;
  if (Inner->Kind == ExprKind::Addr)
    return true;
  if (Inner->Kind == ExprKind::Const && Inner->ConstVal != 0)
    return true;
  if (namedFrameSlot(*Inner) || certifiedFrameStorageDisplacement(*Inner))
    return true;
  if (Inner->Type && Inner->Type->Kind == NdTypeKind::Ptr)
    return true;
  if ((Inner->Kind == ExprKind::Var || Inner->Kind == ExprKind::Phi) &&
      Inner->Var.Kind == MedVar::Param &&
      isEmittedParamName(copyForwardName(varName(Inner->Var)))) {
    TypeRef ParamTy = debugParamType(Inner->Var);
    if (!ParamTy)
      ParamTy = declaredParamType(Inner->Var);
    return ParamTy && ParamTy->Kind == NdTypeKind::Ptr;
  }
  return false;
}

bool HighCWriter::debugExternUsesHiddenSret(const FunctionSym &FS,
                                            llvm::StringRef ExternName) const {
  if (isMsvcClassValueReturn(FS.ReturnType, Opts.TheArch, Opts.Format))
    return true;
  if (!isMsvcPointerEncodedClassReturn(FS.ReturnType, Opts.TheArch,
                                       Opts.Format))
    return false;
  return DebugExternHiddenSret.count(ExternName.str()) != 0;
}

size_t HighCWriter::renderedCallOperandBound(const HighExpr &E) const {
  const size_t Have = E.Operands.size();
  if (E.Kind != ExprKind::Call || E.IntrinsicId != Intrinsic::None)
    return Have;
  // A callee this unit defines takes what its definition prints, whatever
  // arity debug information gives it (a variadic `abort_message(format,
  // ...)` defined with every argument register).
  if (const HighFunc *Defined = calledDefinition(E);
      Defined && !Defined->SourceTypeHint)
    return Have;
  // Otherwise the call prints what debugCallArgLimit leaves, and at least
  // the arity of the external declaration it calls.
  size_t Bound = debugCallArgLimit(E);
  if (const std::optional<size_t> Declared = plainDeclarationArity(E))
    Bound = std::max(Bound, *Declared);
  return std::min(Bound, Have);
}

size_t HighCWriter::debugCallArgLimit(const HighExpr &E) const {
  const size_t Have = E.Operands.size();
  if (E.Kind != ExprKind::Call || E.IntrinsicId != Intrinsic::None)
    return Have;
  auto Clamp = [&](size_t Limit) { return std::min(Limit, Have); };
  // A call through a typed member that points to a function passes the
  // parameters its type declares, a UEFI protocol's OutputString(This,
  // String): a word the caller pushed to make room on the stack is none. One
  // bound to a signature of its own passes what that states: the source may
  // convert a member of one function type for all its callees.
  if (E.IsIndirectCall && E.IndirectTarget && !E.SourceCalleeType &&
      !E.FloatingCallSignature && !statedCallSite(E))
    if (const TypeRef Function = typedSlotFunction(*E.IndirectTarget);
        Function && !Function->ParamTypes.empty())
      return Function->FunctionVariadic ? Have
                                        : Clamp(Function->ParamTypes.size());
  const std::string Name = callIdentifier(E);
  const MsvcCallee *Msvc = msvcMember(Name);
  auto UnknownAt = [&](size_t I) {
    return I < Have && isUnknownCallOperand(E.Operands[I].get());
  };
  auto KeepExtra = [&](size_t I) {
    return I < Have && isCtorDisplayOperand(E.Operands[I].get());
  };
  // A constructor or destructor passes the parameters its symbol states,
  // whatever they look like: C runs the call, which needs them.
  const size_t Stated =
      Msvc && (Msvc->Kind == MsvcCalleeKind::Ctor ||
               Msvc->Kind == MsvcCalleeKind::Dtor)
          ? Clamp(msvcMemberArgCount(resolvedCallTarget(E)).value_or(0))
          : 0;
  if (const auto Callee = debugCallee(E)) {
    if ((Callee->Name == Name && includesHeaderOf(Name)) ||
        libc::floatingCallArguments(*Callee, Opts.TheArch, Opts.Format, Dbg))
      if (const auto Layout = libc::recordCallArguments(
              *Callee, Opts.TheArch, Opts.Format, Opts.libcVariant()))
        return Layout->Positions;
    const bool Indirect =
        isMsvcIndirectReturn(Callee->ReturnType, Opts.TheArch, Opts.Format);
    // The call passes the machine arguments of another signature, whatever
    // their count; at least the fixed parameters of the synthetic prototype
    // a Microsoft member's signature without parameters is declared by
    // (debugExternDeclaration). MSVC /O2's PDB places a destructor's `this`
    // in its register, and a call to one that reads no `this` passes none.
    if (Callee->IsVariadic || !positionalDebugSignature(*Callee, &E))
      return Msvc && Callee->Params.empty() && !Callee->IsVariadic && !Indirect
                 ? std::max(Have, msvcSyntheticFixedParameters(*Msvc))
                 : Have;
    // What the debug information says the call passes is all passed, whatever
    // it looks like.
    if (passesStatedArguments(Dbg, *Callee, Have))
      return Have;
    const bool Member = Indirect && isWin64MemberIndirectReturn(*Callee);
    size_t Limit = 0;
    if (Member)
      Limit = Callee->Params.empty() ? 1 : Callee->Params.size() + 1;
    else if (Indirect)
      Limit = Callee->Params.size() + 1;
    else
      Limit = Callee->Params.size();
    if (Limit == 0 && Msvc && Msvc->Kind == MsvcCalleeKind::Dtor)
      Limit = Msvc->MaxArgs;
    if (Limit > 0) {
      if (Msvc && Msvc->ArityKind == MsvcArityKind::Keep)
        return Have;
      if (Indirect &&
          (Member || isMsvcPointerEncodedClassReturn(
                         Callee->ReturnType, Opts.TheArch, Opts.Format))) {
        const size_t SretIdx = Member ? 1 : 0;
        if (SretIdx < Have &&
            !looksLikeHiddenSretOperand(E.Operands[SretIdx].get()))
          --Limit;
      }
      const size_t Clamped = Clamp(Limit);
      // A destructor a signature without parameters names is declared by its
      // synthetic prototype, whose `this` each call passes.
      const size_t Declared = Msvc && Msvc->Kind == MsvcCalleeKind::Dtor &&
                                      Callee->Params.empty() && !Indirect
                                  ? msvcSyntheticFixedParameters(*Msvc)
                                  : 0;
      if (Msvc && Msvc->ArityKind == MsvcArityKind::CtorDrop)
        return std::max(
            {msvcPrintedArgLimit(*Msvc, Clamped, UnknownAt, KeepExtra),
             Declared, Stated});
      if (Msvc && Msvc->ArityKind == MsvcArityKind::Fixed)
        return std::max({std::min(Clamped, static_cast<size_t>(Msvc->MaxArgs)),
                         Declared, Stated});
      return std::max(Clamped, Declared);
    }
  }
  if (Msvc)
    return std::max({msvcPrintedArgLimit(*Msvc, Have, UnknownAt, KeepExtra),
                     Msvc->Kind == MsvcCalleeKind::Dtor
                         ? msvcSyntheticFixedParameters(*Msvc)
                         : size_t(0),
                     Stated});
  // A routine with a C library prototype takes its parameters.
  if (const libc::LibCPrototype *Prototype = calleePrototype(E);
      Prototype && !Prototype->Variadic)
    return Clamp(Prototype->ParamCount);
  if (auto Arity = knownArity(resolvedCallTarget(E), Name);
      Arity && Arity->FpArgs == 0 && Arity->IntArgs >= 0)
    return Clamp(static_cast<size_t>(Arity->IntArgs));
  return Have;
}

std::optional<libc::LibCArity>
HighCWriter::knownArity(llvm::StringRef Symbol,
                        llvm::StringRef Identifier) const {
  if (Opts.Format == BinaryFormat::ELF)
    if (auto It = ImageHeaderSymbols.find(Symbol);
        It != ImageHeaderSymbols.end()) {
      if (It->second)
        return libc::LibCArity{*It->second};
      return std::nullopt;
    }
  // A separately named import slot keeps its flat machine signature. The
  // header's parameter count cannot declare that alias: a record may occupy
  // two registers or several stack slots after unused register positions.
  if (Dbg)
    if (const auto Function = Dbg->resolvePrototype(
            cNameOfSymbol(Symbol, Opts.Format, Opts.TheArch)))
      if (const auto Layout = libc::recordCallArguments(
              *Function, Opts.TheArch, Opts.Format, Opts.libcVariant()))
        return libc::LibCArity{static_cast<int>(Layout->Positions)};
  const unsigned WordBytes = getTargetRegInfo(Opts.TheArch).PointerSize;
  if (auto Arity =
          libc::libcArityForSymbol(Symbol, Opts.libcVariant(), WordBytes))
    return Arity;
  if (auto Arity = libc::libcArity(Identifier, Opts.libcVariant(), WordBytes))
    return Arity;
  // Where the tables know none, as the call analysis takes it: the slots
  // the call pushes, a 64-bit argument's two included.
  if (const std::optional<unsigned> Bytes = stdcallPops(Symbol, Identifier);
      Bytes && *Bytes % 4 == 0)
    return libc::LibCArity{static_cast<int>(*Bytes / 4)};
  return std::nullopt;
}

std::optional<unsigned>
HighCWriter::stdcallPops(llvm::StringRef Symbol,
                         llvm::StringRef Identifier) const {
  if (const std::optional<unsigned> Bytes =
          stdcallArgumentBytes(Symbol, Opts.Format, Opts.TheArch))
    return Bytes;
  if (const auto Imported = StdcallImportPops.find(Identifier);
      Imported != StdcallImportPops.end())
    return Imported->second;
  return std::nullopt;
}

std::optional<size_t>
HighCWriter::plainDeclarationArity(const HighExpr &E) const {
  if (E.Kind != ExprKind::Call || E.IntrinsicId != Intrinsic::None ||
      E.IsIndirectCall || E.CallTarget.empty() || calledDefinition(E) ||
      debugCallee(E))
    return std::nullopt;
  // Source, debug and MSVC knowledge declare the function their own way.
  const std::string Name = callIdentifier(E);
  if (SourceNativeSignatures.count(Name) ||
      ConflictingSourceNativeSignatures.count(Name) || msvcMember(Name))
    return std::nullopt;
  if (const libc::LibCPrototype *Prototype = calleePrototype(E))
    return static_cast<size_t>(Prototype->ParamCount);
  const auto Arity = knownArity(resolvedCallTarget(E), Name);
  if (!Arity || Arity->FpArgs != 0 || Arity->IntArgs < 0)
    return std::nullopt;
  return static_cast<size_t>(Arity->IntArgs);
}

namespace {
bool isNamedPointerDisplay(const TypeRef &Ty) {
  if (!Ty || Ty->Kind != NdTypeKind::Ptr || !Ty->Pointee)
    return false;
  return Ty->Pointee->Kind == NdTypeKind::Struct &&
         !Ty->Pointee->SourceName.empty();
}
} // namespace

TypeRef HighCWriter::displayCallArgType(const HighExpr &Call,
                                        size_t Index) const {
  // A type debug information states leaves a special member's own rule
  // nothing to say: a constructor's second argument may be an integer.
  bool Stated = false;
  auto FromFS = [&](const FunctionSym &FS) -> TypeRef {
    TypeRef Ty = (expectedDebugCallArgType(FS, Index, &Call));
    Stated |= Ty != nullptr;
    return isNamedPointerDisplay(Ty) && !headerTypeOfCallee(Call, Ty)
               ? Ty
               : TypeRef{};
  };
  if (auto FS = debugFunctionCalled(Call))
    if (TypeRef Ty = FromFS(*FS))
      return Ty;
  if (auto FS = debugCallee(Call))
    if (TypeRef Ty = FromFS(*FS))
      return Ty;
  const std::string Name = callIdentifier(Call);
  if (auto It = DebugExternSigs.find(Name); It != DebugExternSigs.end())
    if (TypeRef Ty = FromFS(It->second))
      return Ty;
  if (const MsvcCallee *Msvc = msvcMember(Name);
      Msvc && !Stated && !calledDefinition(Call)) {
    if (Index == 0 || msvcTypesCallArgAsPointer(*Msvc, Index) ||
        (Msvc->Kind == MsvcCalleeKind::Ctor && Index == 1)) {
      TypeRef Ty = (msvcSyntheticThis(msvcMemberStem(Name), *Msvc));
      if (isNamedPointerDisplay(Ty))
        return Ty;
    }
  }
  return nullptr;
}

TypeRef HighCWriter::expectedDebugCallArgType(const FunctionSym &FS,
                                              size_t Index,
                                              const HighExpr *Call) const {
  // A call's arguments come in the convention's order, which matches the
  // signature's only for a positional one.
  if (!positionalDebugSignature(FS, Call))
    return nullptr;
  const bool Indirect =
      isMsvcIndirectReturn(FS.ReturnType, Opts.TheArch, Opts.Format);
  const bool Member = Indirect && isWin64MemberIndirectReturn(FS);
  TypeRef Sret;
  if (Indirect) {
    if (TypeRef Record = msvcIndirectReturnRecordType(
            FS.ReturnType, Opts.TheArch, Opts.Format))
      Sret = NdType::makePtr(Record);
  }
  // The callee's declaration gives a parameter whose type C cannot spell the
  // register it travels in (debugExternPrototype).
  auto Declared = [&](size_t Param) -> TypeRef {
    if (Param >= FS.Params.size())
      return nullptr;
    return debugParameterCarrier((FS.Params[Param].second), Opts.TheArch,
                                 Opts.Format);
  };
  if (Member) {
    if (Index == 0)
      return Declared(0);
    if (Index == 1)
      return Sret;
    return Declared(Index - 1);
  }
  if (Indirect) {
    if (Index == 0)
      return Sret;
    return Declared(Index - 1);
  }
  return Declared(Index);
}

const HighExpr *HighCWriter::floatBitsSource(const HighExpr &Bits,
                                             const TypeRef &Float) const {
  if (!Float || Float->Kind != NdTypeKind::Float)
    return nullptr;
  // Each step keeps at least the float's bytes: a view of the low bytes, a
  // reinterpretation or a forwarded copy.  The walk ends at a value of the
  // float's type, or at a call, which carries no type of its own when
  // forwarded.
  const HighExpr *Inner = &Bits;
  for (unsigned Step = 0; Inner && Step < limits::kMaxIntegerViewUnwrapDepth;
       ++Step) {
    if (Inner->Kind == ExprKind::Call)
      return Inner;
    if (!Inner->Type)
      return nullptr;
    // The low bytes of the register a parameter arrives in are the parameter
    // however much of the register the code reads.
    if (Inner->Type->Kind == NdTypeKind::Float)
      return equalSourceTypes(Inner->Type, Float) ||
                     (Inner->Type->Size > Float->Size &&
                      equalSourceTypes(namedFloatParameter(*Inner), Float))
                 ? Inner
                 : nullptr;
    if (Inner->Type->Size < Float->Size)
      return nullptr;
    const HighExpr *Operand =
        Inner->Operands.empty() ? nullptr : Inner->Operands[0].get();
    const HighExpr *Next = nullptr;
    if (Inner->Kind == ExprKind::BinOp && Inner->Op == NdOp::SUBBYTES &&
        Inner->Operands.size() == 2 && Inner->Operands[1] &&
        Inner->Operands[1]->Kind == ExprKind::Const &&
        Inner->Operands[1]->ConstVal == 0)
      Next = Operand;
    else if (Inner->Kind == ExprKind::UnaryOp &&
             (Inner->Op == NdOp::INT_ZEXT || Inner->Op == NdOp::INT_SEXT))
      Next = Operand;
    // A cast of a floating value converts it; one of integer bits views
    // them.
    else if (Inner->Kind == ExprKind::Cast && Operand &&
             (!Operand->Type || Operand->Type->Kind == NdTypeKind::Int ||
              Operand->Type->Kind == NdTypeKind::Ptr))
      Next = Operand;
    else if (Inner->Kind == ExprKind::BitCast)
      Next = Operand;
    else if (Inner->Kind == ExprKind::Var || Inner->Kind == ExprKind::Phi)
      if (const auto Fwd =
              ValueForward.find(copyForwardName(varName(Inner->Var)));
          Fwd != ValueForward.end() && Fwd->second && Fwd->second != Inner)
        Next = Fwd->second;
    if (!Next)
      return Inner;
    Inner = Next;
  }
  return Inner;
}

std::optional<std::string> HighCWriter::floatSourceText(const HighExpr &Bits,
                                                        const TypeRef &Float) {
  const HighExpr *Source = floatBitsSource(Bits, Float);
  if (!Source)
    return std::nullopt;
  // A stored call result may already be declared as float even though the
  // IR still carries its register bits. Undoing those views reads the same
  // local directly, without a float -> integer bits -> float round trip.
  if (Source->Kind == ExprKind::Var || Source->Kind == ExprKind::Phi) {
    const std::string Name = copyForwardName(varName(Source->Var));
    if (const auto Declared = DeclaredCTypes.find(Name);
        Declared != DeclaredCTypes.end() &&
        equalSourceTypes(Declared->second, Float) &&
        !DeferredUnknownFlags.count(Name))
      return Name;
    if (const auto Field = FieldForwardTypes.find(Name);
        Field != FieldForwardTypes.end() &&
        equalSourceTypes(Field->second, Float))
      if (const auto Text = FieldForward.find(Name); Text != FieldForward.end())
        return Text->second;
  }
  if (Source->Kind == ExprKind::Load && Source->Operands.size() == 1 &&
      Source->Operands[0] && Source->MemoryOrdering == NdMemoryOrdering::None &&
      Source->MemoryAddressSpace == NdMemoryAddressSpace::Default) {
    if (equalSourceTypes(loadedMemberType(*Source), Float))
      if (const auto Member = loadedMemberAccess(*Source))
        return Member;
    if (const auto Member = floatAlternative(*Source->Operands[0], *Float))
      return Member;
    if (const auto Index = typedIndexAccess(*Source->Operands[0], Float->Size,
                                            NdAccessClass::Floating);
        Index && equalSourceTypes(Index->ElemType, Float))
      return Index->text();
    if (const auto Slot = namedSlotLoadDisplay(*Source);
        Slot && equalSourceTypes(declaredTypeNamed(*Slot), Float))
      return Slot;
  }
  // A scalar conditional move between floating constants selects their
  // values. Keep its original condition, including unordered FP flags.
  if (Source->Kind == ExprKind::BinOp && Source->Op == NdOp::SELECT &&
      Source->Operands.size() == 3) {
    const auto True = floatConstantBitsText(*Source->Operands[1], Float);
    const auto False = floatConstantBitsText(*Source->Operands[2], Float);
    if (True && False)
      return "(" + condStr(*Source->Operands[0]) + " ? " + *True + " : " +
             *False + ")";
  }
  if (Source->Kind != ExprKind::Call)
    return std::nullopt;
  const TypeRef Return = knownCallReturnType(*Source);
  if (!Return || !equalSourceTypes(Return, Float))
    return std::nullopt;
  if (!Source->SourceCallHint)
    return renderCallExpr(*Source);
  // A source-bound call prints its machine carrier, even when the callee
  // returns a float. Decode that carrier before using the floating value.
  // Validate before rendering, which records names and expression types.
  const TypeRef &Carrier = Source->Type;
  if (!Carrier || (Float->Size != 4 && Float->Size != 8) ||
      Carrier->Size != Float->Size ||
      (Carrier->Kind != NdTypeKind::Int && Carrier->Kind != NdTypeKind::Float))
    return std::nullopt;
  return sourceValue(renderCallExpr(*Source), Carrier, Float);
}

const HighExpr *HighCWriter::floatBitsValue(const HighExpr &Bits,
                                            const TypeRef &Float) const {
  const HighExpr *Source = floatBitsSource(Bits, Float);
  return Source && Source->Kind != ExprKind::Call && Source->Type &&
                 Source->Type->Kind == NdTypeKind::Float
             ? Source
             : nullptr;
}

std::optional<std::string> HighCWriter::floatBitsText(const HighExpr &Bits,
                                                      const TypeRef &Float,
                                                      int ParentPrec) {
  const HighExpr *Value = floatBitsValue(Bits, Float);
  if (!Value)
    return std::nullopt;
  if (!equalSourceTypes(Value->Type, Float))
    return copyForwardName(varName(Value->Var));
  if (computesWider(Float) && isFloatArithmetic(*Value))
    return "(" + typeToC(Float) + ")(" + exprStr(*Value) + ")";
  return exprStr(*Value, ParentPrec);
}

TypeRef HighCWriter::namedFloatParameter(const HighExpr &E) const {
  if ((E.Kind != ExprKind::Var && E.Kind != ExprKind::Phi) || !CurrentFunc)
    return nullptr;
  const auto Scalar = [](const TypeRef &Type) {
    return Type && Type->Kind == NdTypeKind::Float &&
           (Type->Size == sizeof(float) || Type->Size == sizeof(double));
  };
  if (E.Var.Kind == MedVar::Param) {
    const TypeRef Declared = declaredParamType(E.Var);
    return Scalar(Declared) ? Declared : nullptr;
  }
  // A copy forwarded to a parameter prints as the parameter.
  bindParams(*CurrentFunc);
  if (llvm::none_of(EmittedParamTypes, Scalar))
    return nullptr;
  const std::string Name = copyForwardName(varName(E.Var));
  if (ValueForward.count(Name))
    return nullptr;
  for (size_t I = 0; I < CurrentFunc->Params.size(); ++I) {
    MedVar Parameter;
    Parameter.Kind = MedVar::Param;
    Parameter.Id = static_cast<int>(I);
    if (Scalar(EmittedParamTypes[I]) && varName(Parameter) == Name)
      return EmittedParamTypes[I];
  }
  return nullptr;
}

std::optional<std::string>
HighCWriter::floatParameterBits(const HighExpr &E, const TypeRef &To) const {
  const TypeRef Declared = namedFloatParameter(E);
  if (!Declared || !E.Type || !To || E.Type->Size == Declared->Size ||
      To->Size != E.Type->Size ||
      (To->Kind != NdTypeKind::Int && To->Kind != NdTypeKind::Float))
    return std::nullopt;
  std::string Bits = "__builtin_bit_cast(" +
                     typeToC(NdType::makeInt(Declared->Size, false)) + ", " +
                     copyForwardName(varName(E.Var)) + ")";
  if (To->Kind == NdTypeKind::Int)
    return "(" + typeToC(To) + ")" + Bits;
  return "__builtin_bit_cast(" + typeToC(To) + ", (" +
         typeToC(NdType::makeInt(To->Size, false)) + ")" + Bits + ")";
}

std::optional<uint64_t>
HighCWriter::floatConstantBits(const HighExpr &Bits,
                               const TypeRef &Float) const {
  const HighExpr *Source = floatBitsSource(Bits, Float);
  // Bits written as the number they stand for have the float's type already.
  for (unsigned Step = 0; Source && Source->Kind == ExprKind::BitCast &&
                          Source->Operands.size() == 1 &&
                          Step < limits::kMaxIntegerViewUnwrapDepth;
       ++Step)
    Source = Source->Operands[0].get();
  if (!Source || !Source->Type || Source->Type->Size < Float->Size)
    return std::nullopt;
  std::optional<uint64_t> Value;
  if (Source->Kind == ExprKind::Const)
    Value = Source->ConstVal;
  else if (Source->Kind == ExprKind::Load &&
           Source->MemoryOrdering == NdMemoryOrdering::None &&
           Source->MemoryAddressSpace == NdMemoryAddressSpace::Default &&
           !Source->Operands.empty() && Source->Operands[0])
    if (const auto VA = constAddress(*Source->Operands[0]))
      Value = foldReadonlyScalar(*VA, Source->Type->Size);
  if (Value && Float->Size < 8)
    *Value &= (uint64_t{1} << (Float->Size * 8)) - 1;
  return Value;
}

std::optional<std::string>
HighCWriter::floatConstantBitsText(const HighExpr &Bits,
                                   const TypeRef &Float) const {
  const auto Value = floatConstantBits(Bits, Float);
  return Value ? floatConstantText(*Value, Float) : std::nullopt;
}

std::optional<std::string>
HighCWriter::widenedConstantText(const HighExpr &Widening) const {
  const TypeRef &To = Widening.Type;
  const HighExpr &Narrow = *Widening.Operands[0];
  if (!To || To->Kind != NdTypeKind::Float || To->Size != sizeof(double) ||
      !Narrow.Type || Narrow.Type->Kind != NdTypeKind::Float ||
      Narrow.Type->Size != sizeof(float))
    return std::nullopt;
  const auto Bits = floatConstantBits(Narrow, Narrow.Type);
  if (!Bits)
    return std::nullopt;
  llvm::APFloat Value(llvm::APFloat::IEEEsingle(), llvm::APInt(32, *Bits));
  if (!Value.isFinite())
    return std::nullopt;
  const bool Whole = Value.isInteger();
  bool Inexact = false;
  Value.convert(llvm::APFloat::IEEEdouble(), llvm::APFloat::rmNearestTiesToEven,
                &Inexact);
  auto Text = floatConstantText(Value.bitcastToAPInt().getZExtValue(), To);
  // A decimal the narrower format rounded, as 0.1f, says more than all the
  // digits of what it rounded to.
  return Whole || floatConstantText(*Bits, Narrow.Type) == *Text + "f"
             ? Text
             : std::nullopt;
}

std::optional<std::string>
HighCWriter::storedNumber(const HighExpr &Value, const TypeRef &Object) const {
  if (!Object || Object->Kind != NdTypeKind::Float || !Value.Type ||
      Value.Type->Kind != NdTypeKind::Int || Value.Type->Size != Object->Size)
    return std::nullopt;
  return floatConstantBitsText(Value, Object);
}

// Read the alternative member through the union itself. The
// initializer evaluates Value once and fixes its storage width.
static std::string scalarBitView(const HighCWriter &W, const TypeRef &To,
                                 const TypeRef &From,
                                 const std::string &Value) {
  if (localScalarViews(W) && To && From && To->Size == From->Size) {
    const bool ToReal = isPlainFloat(To) && isPlainInteger(From);
    const bool ToBits = isPlainInteger(To) && isPlainFloat(From);
    if (ToReal || ToBits) {
      const std::string Members =
          typeToC(From) + (ToReal ? " bits; " : " value; ") + typeToC(To) +
          (ToReal ? " value; " : " bits; ");
      return "((union { " + Members + "}){" + Value + "})." +
             (ToReal ? "value" : "bits");
    }
  }
  return "__builtin_bit_cast(" + typeToC(To) + ", " + Value + ")";
}

std::optional<std::string>
HighCWriter::floatArgumentText(const HighExpr &Arg, const TypeRef &Expected) {
  if (!Expected || Expected->Kind != NdTypeKind::Float ||
      (Expected->Size != sizeof(float) && Expected->Size != sizeof(double)) ||
      !Arg.Type || Arg.Type->Kind != NdTypeKind::Int ||
      Arg.Type->Size < Expected->Size)
    return std::nullopt;
  // The bits of a value of the parameter's own type, or of a call returning
  // it, pass as that value.
  if (const auto Value = floatBitsText(Arg, Expected))
    return *Value;
  if (const auto Call = floatSourceText(Arg, Expected))
    return *Call;
  if (const auto Literal = floatConstantBitsText(Arg, Expected))
    return *Literal;
  // A register's integer bits are the argument's bits: C would convert
  // their value instead.
  const auto Carrier = NdType::makeInt(Expected->Size, false);
  return scalarBitView(*this, Expected, Carrier, integerView(Arg, Carrier, 0));
}

unsigned HighCWriter::stringLiteralUnit(llvm::StringRef Text) const {
  if (!isStringLiteralText(Text))
    return 0;
  if (Text.starts_with("L\""))
    return Opts.Format == BinaryFormat::COFF ? 2 : 4;
  return Text.starts_with("u\"") ? 2 : Text.starts_with("U\"") ? 4 : 1;
}

TypeRef HighCWriter::argumentPointerType(const HighExpr &E,
                                         llvm::StringRef Text,
                                         bool &Unspelled) const {
  if (const TypeRef Held = declaredTypeNamed(Text))
    return Held;
  if (const TypeRef Held = printedPointerType(E))
    return Held;
  if (const HighExpr *Source = printedPointerSource(E))
    if (const TypeRef Held = printedPointerType(*Source))
      return Held;
  if (Text.starts_with("&")) {
    const HighExpr *Inner = peelIntegerViewOps(&E);
    if (!Inner)
      Inner = &E;
    for (unsigned Follow = 0;
         Follow < limits::kMaxIntegerViewUnwrapDepth &&
         (Inner->Kind == ExprKind::Var || Inner->Kind == ExprKind::Phi);
         ++Follow) {
      const auto Forward =
          ValueForward.find(copyForwardName(varName(Inner->Var)));
      if (Forward == ValueForward.end() || !Forward->second)
        break;
      Inner = peelIntegerViewOps(Forward->second);
      if (!Inner)
        Inner = Forward->second;
    }
    // The address of a member, the outermost at its offset or one nested
    // at that member's start, which typedArgumentText chose.
    if (Inner->Kind != ExprKind::Var && Inner->Kind != ExprKind::Phi &&
        Inner->Kind != ExprKind::Load && typedMemberAccess(*Inner))
      if (const auto Peeled = typedPointerOffset(*Inner))
        if (const TypeRef Record = declaredRecordPointee(*Peeled->first)) {
          // Several members can start there, as a base without data and
          // the first member do: the text's own path says which it names.
          if (const TypeRef Member =
                  memberNamedAt(Record, Text.drop_front(), Peeled->second)) {
            // A member C cannot spell, as an untagged record the debug
            // information gives no layout, is no type the text has.
            if (hasCSpelling(Member)) {
              auto Address = NdType::makePtr(Member);
              // &view->member points into the qualified record. Only the
              // new address inherits its qualifiers, never the shared member.
              if (const HighExpr *Base = printedPointerSource(*Peeled->first))
                if (const auto View = typedPointerMemberLoad(*Base)) {
                  Address->DisplayPointeeConst = View->DisplayPointeeConst;
                  Address->DisplayPointeeVolatile =
                      View->DisplayPointeeVolatile;
                }
              return Address;
            }
            Unspelled = true;
          }
        }
  }
  return nullptr;
}

std::string HighCWriter::headerRecordArgument(const HighExpr &E,
                                              std::string Text,
                                              const TypeRef &Expected) const {
  const auto Record = [](const TypeRef &Pointer) -> llvm::StringRef {
    return Pointer && Pointer->Kind == NdTypeKind::Ptr && Pointer->Pointee &&
                   Pointer->Pointee->Kind == NdTypeKind::Struct
               ? llvm::StringRef(Pointer->Pointee->SourceName)
               : llvm::StringRef();
  };
  const llvm::StringRef Wanted = Record(Expected);
  if (Wanted.empty() || Text.empty())
    return Text;
  bool Unspelled = false;
  const TypeRef Held = argumentPointerType(E, Text, Unspelled);
  if (!Unspelled &&
      (!Held || Held->Kind != NdTypeKind::Ptr || !Held->Pointee ||
       Held->Pointee->Kind == NdTypeKind::Void || Record(Held) == Wanted))
    return Text;
  if (Held) {
    if (Held->Pointee->Kind == NdTypeKind::Array && Text.front() == '&' &&
        Record(NdType::makePtr(Held->Pointee->ElemType)) == Wanted)
      return Text.substr(1);
    // A record that begins with the wanted one passes that member, as the
    // program's own source names it (`&p->mutex`).
    const DeclaredPart Member =
        partAddress({std::string(), Held->Pointee}, Expected->Pointee);
    if (llvm::StringRef Path(Member.Text); Path.consume_front("&."))
      return Text.front() == '&'
                 ? (Text + "." + Path).str()
                 : ("&" + castOperand(Text) + "->" + Path).str();
  }
  return "(void*)" + castOperand(Text);
}

std::string
HighCWriter::exprStrAsTypedArg(const HighExpr &E, const TypeRef &Expected,
                               const std::optional<std::string> &Spelled,
                               bool Declared) {
  std::string Text = typedArgumentText(E, Expected, Spelled);
  // The type a conversion names, as the declaration spells the parameter.
  auto Parameter = [&] { return Spelled ? *Spelled : typeToC(Expected); };
  // A local the function declares floating, passed to an integer or pointer
  // parameter its callee's declaration gives, passes its bits, as the
  // integer register that carries it holds them: Go passes a value's words
  // so, whatever a caller's typed local makes of them.
  if (Declared && Expected &&
      (Expected->Kind == NdTypeKind::Ptr ||
       (Expected->Kind == NdTypeKind::Int && !Expected->IsEnum)))
    if (const TypeRef Held = declaredTypeNamed(Text);
        Held && Held->Kind == NdTypeKind::Float &&
        (Held->Size == 4 || Held->Size == 8) &&
        (Expected->Kind == NdTypeKind::Ptr
             ? Held->Size == pointerBytes(Opts.TheArch)
             : Expected->Size == Held->Size))
      return "(" + Parameter() + ")" +
             (Expected->Kind == NdTypeKind::Ptr ? "(uintptr_t)" : "") +
             "__builtin_bit_cast(" +
             (Held->Size == 8 ? "uint64_t" : "uint32_t") + ", " + Text + ")";
  // A pointer converts to an integer parameter, which C does not do itself:
  // an address, or a value printed as a pointer, as Go's removefinalizer
  // takes an eface's data word.
  if (Expected && Expected->Kind == NdTypeKind::Int && !Expected->IsEnum &&
      (printsPointerValue(E, Text) || printsPointerElement(E, Text)))
    return "(" + Parameter() + ")" +
           (llvm::StringRef(Text).starts_with("(uintptr_t)")
                ? Text
                : "(uintptr_t)" + castOperand(Text));
  // Machine pointer types omit source qualifiers. C can add const to the
  // immediate pointee, but cannot implicitly pass T ** as const T **.
  // Use the selected declaration's type at this call boundary.
  if (Spelled && Expected && Expected->Kind == NdTypeKind::Ptr &&
      Expected->Pointee && Expected->Pointee->Kind == NdTypeKind::Ptr &&
      Text != "0") {
    const std::string Cast = "(" + *Spelled + ")";
    if (!llvm::StringRef(Text).starts_with(Cast))
      return Cast + castOperand(Text);
  }
  // So does a function pointer of another type to a function-pointer
  // parameter: a stub's prototype spells qsort's comparator
  // `int32_t (*)(void*, void*)` where its caller's parameter keeps the
  // header's `__compar_fn_t`, whose parameters are const.
  auto FunctionPointer = [](const TypeRef &Type) {
    return Type && Type->Kind == NdTypeKind::Ptr && Type->Pointee &&
           Type->Pointee->Kind == NdTypeKind::Func;
  };
  if (FunctionPointer(Expected))
    if (const HighExpr *Address = functionAddressArgument(E)) {
      const auto &Target =
          FunctionAddressNames.at(*functionAddressKey(*Address));
      if (!Target.Definition && FunctionAddressAliases.count(Target.Symbol))
        return "(" + Parameter() + ")" + castOperand(Text);
    }
  if (FunctionPointer(Expected))
    if (const HighExpr *Value = unwrapIntegerView(&E);
        Value && (Value->Kind == ExprKind::Var || Value->Kind == ExprKind::Phi))
      if (const TypeRef Held = declaredParamType(Value->Var);
          FunctionPointer(Held) && declaredAs(Held, "") != Parameter())
        return "(" + Parameter() + ")" + castOperand(Text);
  // And a name the function declares a pointer to one record, to a parameter
  // that points to another: a constructor passes its object to its first
  // member's, `Noisy_ctor((Noisy *)this, x)` from `Pair *this`.
  auto RecordPointer = [](const TypeRef &Type) {
    return Type && Type->Kind == NdTypeKind::Ptr && Type->Pointee &&
           Type->Pointee->Kind == NdTypeKind::Struct;
  };
  if (RecordPointer(Expected))
    if (const TypeRef Held = declaredTypeNamed(Text);
        RecordPointer(Held) &&
        Held->Pointee->SourceName != Expected->Pointee->SourceName &&
        declaredAs(Held, "") != Parameter())
      return "(" + Parameter() + ")" + castOperand(Text);
  // And one to a parameter its callee's declaration points to a value of
  // another type, as Go passes a note's first member, `&n.key`, the note's
  // own address: C converts between object pointers implicitly only through
  // void *.
  auto ObjectPointer = [](const TypeRef &Type) {
    return Type && Type->Kind == NdTypeKind::Ptr && Type->Pointee &&
           Type->Pointee->Kind != NdTypeKind::Void &&
           Type->Pointee->Kind != NdTypeKind::Func;
  };
  const bool Opaque = Expected && Expected->Kind == NdTypeKind::Ptr &&
                      Expected->Pointee &&
                      Expected->Pointee->Kind == NdTypeKind::Void;
  if (Declared && (ObjectPointer(Expected) || Opaque)) {
    bool CastsAcross = false;
    const TypeRef Held = argumentPointerType(E, Text, CastsAcross);
    // The display qualifiers of a pointer member apply where C reads
    // that member, not to the unqualified local that captured it.
    const bool QualifiedMember =
        Held && (Held->DisplayPointeeConst || Held->DisplayPointeeVolatile) &&
        !declaredTypeNamed(Text);
    if (Opaque && !QualifiedMember)
      return Text;
    // A pointer to the same record otherwise converts implicitly, as
    // does one to the parameter's machine pointee type. C adds qualifiers
    // itself (`char *` to stat's `const char *`).  One to another type
    // converts by a cast to the parameter as the callee's declaration spells
    // it (debugExternPrototype): `struct T` names no type where a header's T
    // is a typedef of an untagged record.
    const std::string Wanted =
        Spelled ? *Spelled : declarationToC(Expected, "");
    // C only adds qualifiers implicitly. Convert a qualified member at
    // this fixed parameter even when the declaration takes void *.
    if (QualifiedMember)
      return "(" + Wanted + ")" + castOperand(Text);
    // An array of what the parameter points to passes as itself (`o->name`).
    if (Held && Held->Kind == NdTypeKind::Ptr && Held->Pointee &&
        Held->Pointee->Kind == NdTypeKind::Array &&
        llvm::StringRef(Text).starts_with("&"))
      if (const std::string Element =
              declaredAs(NdType::makePtr(Held->Pointee->ElemType), "");
          Element == Wanted || Element == declarationToC(Expected, ""))
        return Text.substr(1);
    // The characters of a wide string are not the bytes a parameter reads,
    // nor a narrow string's the wide characters another does.
    if (const unsigned Unit = stringLiteralUnit(Text);
        Unit && Expected->Pointee->Kind == NdTypeKind::Int &&
        Expected->Pointee->Size != Unit)
      return "(" + Wanted + ")" + Text;
    const bool SameRecord =
        ObjectPointer(Held) && Held->Pointee->Kind == NdTypeKind::Struct &&
        Expected->Pointee->Kind == NdTypeKind::Struct &&
        !Held->Pointee->SourceName.empty() &&
        Held->Pointee->SourceName == Expected->Pointee->SourceName;
    if (CastsAcross || (ObjectPointer(Held) && !SameRecord &&
                        declaredAs(Held, "") != declarationToC(Expected, "") &&
                        declaredAs(Held, "") != Wanted))
      return "(" + Wanted + ")" + castOperand(Text);
  }
  return Text;
}

std::string
HighCWriter::typedArgumentText(const HighExpr &E, const TypeRef &Expected,
                               const std::optional<std::string> &Spelled) {
  auto Parameter = [&] { return Spelled ? *Spelled : typeToC(Expected); };
  if (const auto Float = floatArgumentText(E, Expected))
    return *Float;
  // A floating expression retains its conversion or reinterpretation; the
  // integer-view cleanup below must not strip a floating Cast or BitCast.
  if (Expected && Expected->Kind == NdTypeKind::Float && E.Type &&
      E.Type->Kind == NdTypeKind::Float)
    return exprStr(E);
  // C converts an integer argument by the signedness of its own type, so an
  // extension to a wider parameter cannot pass its narrower source unless
  // that source extends the same way.
  auto WideningExtension = [&](const HighExpr &Value) {
    if (!Expected || Expected->Kind != NdTypeKind::Int || Expected->IsEnum)
      return false;
    const HighExpr &Source = lowBytesSource(Value, Expected->Size);
    return Source.Kind == ExprKind::UnaryOp &&
           (Source.Op == NdOp::INT_ZEXT || Source.Op == NdOp::INT_SEXT) &&
           !Source.Operands.empty() && Source.Operands[0] &&
           Source.Operands[0]->Kind != ExprKind::Const &&
           Source.Operands[0]->Type &&
           Source.Operands[0]->Type->Size < Expected->Size;
  };
  auto ExtendedArgument = [&](const HighExpr &Value) {
    if (auto Converted = implicitIntegerConversion(Value, Expected))
      return *Converted;
    return exprStr(Value);
  };
  if (WideningExtension(E))
    return ExtendedArgument(E);
  const HighExpr *Inner = peelIntegerViewOps(&E);
  if (!Inner)
    Inner = &E;
  unsigned Follow = 0;
  while (Inner && Follow++ < limits::kMaxIntegerViewUnwrapDepth) {
    if (Inner->Kind != ExprKind::Var && Inner->Kind != ExprKind::Phi)
      break;
    const std::string Name = copyForwardName(varName(Inner->Var));
    auto Fwd = ValueForward.find(Name);
    if (Fwd == ValueForward.end() || !Fwd->second || Fwd->second == Inner)
      break;
    // So does a forwarded definition: peeling its extension would pass the
    // narrower source's own conversion instead.
    if (WideningExtension(*Fwd->second))
      return ExtendedArgument(*Fwd->second);
    const HighExpr *Next = peelIntegerViewOps(Fwd->second);
    if (!Next || Next == Inner)
      break;
    if (Next->Kind == ExprKind::BinOp &&
        (Next->Op == NdOp::INT_ADD || Next->Op == NdOp::INT_SUB ||
         Next->Op == NdOp::INT_MULT)) {
      Inner = Fwd->second;
      break;
    }
    Inner = Next;
  }
  if (!Inner)
    Inner = &E;
  if (Inner->Kind == ExprKind::Undef && Expected &&
      Expected->Kind == NdTypeKind::Ptr)
    return "(" + Parameter() + ")(uintptr_t)(" + exprStr(*Inner) + ")";
  // A floating expression passes its bits to an integer or a pointer, as the
  // views around it say: C would convert the value of the expression itself.
  const bool TakesBits =
      Expected &&
      (Expected->Kind == NdTypeKind::Int || Expected->Kind == NdTypeKind::Ptr ||
       (Expected->Kind == NdTypeKind::Struct && Expected->IsEnum));
  if (TakesBits && Inner->Type && Inner->Type->Kind == NdTypeKind::Float &&
      Inner->Kind != ExprKind::Var && Inner->Kind != ExprKind::Phi) {
    std::string Bits = exprStr(E);
    if (E.Type && E.Type->Kind == NdTypeKind::Float)
      Bits =
          reinterpretedBits(NdType::makeInt(E.Type->Size, false), E.Type, Bits)
              .value_or(std::move(Bits));
    return Expected->Kind == NdTypeKind::Ptr
               ? "(" + Parameter() + ")" + uintptrOperand(Bits)
               : Bits;
  }
  if (Expected && Expected->Kind == NdTypeKind::Ptr) {
    unsigned PeelZero = 0;
    while (Inner && PeelZero++ < limits::kMaxIntegerViewUnwrapDepth &&
           Inner->Kind == ExprKind::BinOp && Inner->Operands.size() == 2 &&
           Inner->Operands[0] && Inner->Operands[1] &&
           Inner->Operands[1]->Kind == ExprKind::Const &&
           Inner->Operands[1]->ConstVal == 0) {
      Inner = unwrapIntegerView(Inner->Operands[0].get());
    }
    if (!Inner)
      Inner = &E;
    if (Inner->Kind == ExprKind::Load && !Inner->Operands.empty() &&
        Inner->Operands[0]) {
      // A slot the unit declares an integer holds the address as one.
      if (auto Slot = namedFrameSlot(*Inner->Operands[0])) {
        const auto Disp = frameDisplacement(*Inner->Operands[0]);
        const auto Held = Disp ? FrameSlots.find(*Disp) : FrameSlots.end();
        if (Held != FrameSlots.end() && Held->second.Type &&
            Held->second.Type->Kind == NdTypeKind::Int)
          return "(" + Parameter() + ")(uintptr_t)" + copyForwardName(*Slot);
        return copyForwardName(*Slot);
      }
    }
    if (auto Slot = namedFrameSlot(*Inner))
      return "&" + *Slot;
    // A part of a declared object passes as itself to a pointer to its type.
    const auto Object = declaredObjectAddress(*Inner, /*AsValue=*/true);
    if (const auto Part =
            Object ? declaredPartAddress(*Object, Expected->Pointee)
                   : declaredElementAddress(*Inner, Expected->Pointee)) {
      const std::string Text = declaredObjectText(*Part);
      const bool Same = !Expected->Pointee ||
                        Expected->Pointee->Kind == NdTypeKind::Void ||
                        typeToC(Part->Type) == typeToC(Expected);
      return Same ? Text : "(" + Parameter() + ")" + Text;
    }
    if (const auto Disp = certifiedFrameStorageDisplacement(*Inner)) {
      // A member holding the pointer the parameter's callee stores passes
      // its address as the pointer to it the parameter takes.
      if (const auto Member = FrameRecordMembers.find(*Disp);
          Member != FrameRecordMembers.end() && Member->second.Type &&
          Member->second.Type->Kind == NdTypeKind::Ptr &&
          typeToC(NdType::makePtr(Member->second.Type)) == Parameter())
        return frameRecordPointer(*Disp);
      return "(" + Parameter() + ")" + frameRecordPointer(*Disp);
    }
    // An integer, such as a variable C declares as one or the integer
    // expression it forwards, converts to the pointer the parameter takes;
    // a pointer passes as it is.
    auto AsPointer = [&](const HighExpr &Printed, std::string Text) {
      if (!printsAsInteger(Printed, Text))
        return Text;
      // A pointer uses the address bits, not their signed view. Keep the
      // unsigned arithmetic already produced for this expression, without
      // changing how a narrower signed value extends to the pointer width.
      if (Printed.Type &&
          Printed.Type->Size == getTargetRegInfo(Opts.TheArch).PointerSize)
        if (auto Bits = unsignedCarrierText(Printed, 0))
          Text = std::move(*Bits);
      return "(" + Parameter() + ")" + uintptrOperand(Text);
    };
    if (Inner->Kind == ExprKind::Var || Inner->Kind == ExprKind::Phi) {
      // A variable that names a place passes the place, as exprStr prints
      // it: a frame alias has no assignment of its own to read.
      if (auto Place = placeVarText(*Inner, 16))
        return AsPointer(*Inner, std::move(*Place));
      const std::string Name = copyForwardName(varName(Inner->Var));
      const HighExpr *From = nullptr;
      std::string Text = printedForwardedVar(Name, 16, &From);
      if (!From && Text == Name)
        if (auto Unknown = unknownVarUse(*Inner, Name, varName(Inner->Var));
            !Unknown.empty())
          Text = std::move(Unknown);
      // A local its call's result names (ProjectedResultNames: gpgrt_getcwd's
      // `cwd`) is the variable under that name, of the type C declares.
      return AsPointer(From ? *From : *Inner, std::move(Text));
    }
    if (Inner->Kind == ExprKind::Addr)
      return exprStr(*Inner);
    if (Inner != &E)
      return AsPointer(*Inner, exprStr(*Inner));
    return AsPointer(E, exprStr(E));
  }
  if (Inner->Kind == ExprKind::Var || Inner->Kind == ExprKind::Phi) {
    // A variable that names a place passes the place, as exprStr prints it:
    // a frame alias has no assignment of its own to read.
    if (auto Place = placeVarText(*Inner, 16))
      return *Place;
    const std::string Name = copyForwardName(varName(Inner->Var));
    unsigned Bytes = 0;
    if (DeferredPartialWidths.count(Name) && isPlainInteger(Expected) &&
        !isBooleanType(Expected))
      if (const auto Demand = deferredPrefixDemand(E, *Inner)) {
        // A wider parameter must receive the converted expression. Passing
        // its backing variable would expose bits removed by an inner cast.
        if (Inner != &E && Demand < Expected->Size)
          return exprStr(E);
        Bytes = std::min<unsigned>(Expected->Size, Demand);
      }
    if (const auto Unknown =
            unknownVarUse(*Inner, Name, varName(Inner->Var), Bytes);
        !Unknown.empty())
      return Unknown;
    if (auto Printed = printedForwardedVar(Name, 16); !Printed.empty()) {
      if (Printed == Name)
        if (auto Slot = frameSlotVarText(*Inner))
          return *Slot;
      return Printed;
    }
    if (Expected)
      return Name;
  }
  if (Inner->Kind == ExprKind::Load && !Inner->Operands.empty() &&
      Inner->Operands[0]) {
    // A floating member that is read as an integer passes its bits.
    if (auto Member = loadedMemberAccess(*Inner))
      return reinterpretedBits(Inner->Type, loadedMemberType(*Inner), *Member)
          .value_or(*Member);
  }
  if (Expected && Expected->Kind == NdTypeKind::Struct && Expected->IsEnum) {
    const HighExpr *Const = Inner;
    if ((Inner->Kind == ExprKind::Var || Inner->Kind == ExprKind::Phi)) {
      const std::string Name = copyForwardName(varName(Inner->Var));
      if (auto It = ValueForward.find(Name);
          It != ValueForward.end() && It->second &&
          It->second->Kind == ExprKind::Const)
        Const = It->second;
    }
    if (Const && Const->Kind == ExprKind::Const) {
      if (auto Name = enumeratorDisplay(Expected, Const->ConstVal))
        return *Name;
    }
    if (Inner != &E && Inner->Kind == ExprKind::Call)
      return exprStr(*Inner);
  }
  if (Expected && Expected->Kind == NdTypeKind::Int && Inner != &E)
    return exprStr(*Inner);
  return exprStr(E);
}

bool HighCWriter::printsAsInteger(const HighExpr &E,
                                  llvm::StringRef Text) const {
  std::string Storage;
  Text = plainText(Text, Storage);
  auto Integer = [](const TypeRef &Type) {
    return Type && (Type->Kind == NdTypeKind::Int ||
                    (Type->Kind == NdTypeKind::Struct && Type->IsEnum));
  };
  // A string literal and an address are pointers; a constant 0 is a null
  // pointer constant.
  if (Text.starts_with("\"") || Text.starts_with("L\"") ||
      Text.starts_with("u\"") || Text.starts_with("U\"") ||
      Text.starts_with("u8\"") || Text.starts_with("&"))
    return false;
  // An address's integer view is the integer it converts the address to,
  // as a pointer passed in a machine word prints.
  if (Text.starts_with("(uintptr_t)"))
    return true;
  if (E.Kind == ExprKind::Const)
    return E.ConstVal != 0;
  // A name has the type C declares for it, and a member the type its record
  // gives it, whatever the machine value they print for.
  if (E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi) {
    const std::string Name = copyForwardName(varName(E.Var));
    if (Text == Name)
      if (const TypeRef Declared = declaredTypeOf(E, Name))
        return Integer(Declared);
  }
  if (const TypeRef Declared = declaredTypeNamed(Text))
    return Integer(Declared);
  if (E.Kind == ExprKind::Load && !E.Operands.empty() && E.Operands[0] &&
      !Text.starts_with("*"))
    if (const TypeRef Member = typedMemberType(
            *E.Operands[0], E.Type ? E.Type->Size : 0, accessClassOf(&E));
        // An array is read by its bytes, as the machine's type.
        Member && Member->Kind != NdTypeKind::Array)
      return Integer(Member);
  // The IR can describe an address while C computes its byte offset in
  // an integer carrier. A nested sum need not start with the base's cast.
  return Integer(E.Type) ||
         (printsIntegerArithmetic(E) && printedIntegerType(E));
}

std::optional<std::string>
HighCWriter::recordOfIntegerResult(const TypeRef &Declared,
                                   const HighExpr &Value,
                                   llvm::StringRef Text) const {
  if (Value.Kind != ExprKind::Call || !archLittleEndian(Opts.TheArch) ||
      !Declared || Declared->Kind != NdTypeKind::Struct || Declared->IsEnum)
    return std::nullopt;
  const TypeRef Returned = knownCallReturnType(Value);
  if (!Returned || Returned->Kind != NdTypeKind::Int || Returned->IsEnum ||
      Returned->Size != Declared->Size)
    return std::nullopt;
  return "__builtin_bit_cast(" + typeToC(Declared) + ", " + Text.str() + ")";
}

std::string HighCWriter::assignedText(const TypeRef &Declared,
                                      const HighExpr &Value,
                                      std::string Text) const {
  if (std::optional<std::string> Bits =
          recordOfIntegerResult(Declared, Value, Text))
    return std::move(*Bits);
  // A floating or record value converts by its value, not its bits.
  const bool Scalar =
      !Value.Type || Value.Type->Kind == NdTypeKind::Int ||
      Value.Type->Kind == NdTypeKind::Ptr ||
      (Value.Type->Kind == NdTypeKind::Struct && Value.Type->IsEnum);
  if (!Declared || !Scalar)
    return Text;
  auto Converted = [&] { return throughAddressInteger(Declared, Text); };
  if (Declared->Kind == NdTypeKind::Ptr) {
    if (printsAsInteger(Value, Text))
      return Converted();
    // A pointer of another type, unless either is void's.
    TypeRef Printed = declaredTypeNamed(Text);
    if (!Printed || Printed->Kind != NdTypeKind::Ptr)
      Printed = printedPointerType(Value);
    auto Void = [](const TypeRef &Pointer) {
      return !Pointer->Pointee || Pointer->Pointee->Kind == NdTypeKind::Void;
    };
    if (Printed && Printed->Kind == NdTypeKind::Ptr && !Void(Printed) &&
        !Void(Declared) && typeToC(Printed) != typeToC(Declared))
      return "(" + typeToC(Declared) + ")" + castOperand(Text);
    return Text;
  }
  if (Declared->Kind != NdTypeKind::Int || Declared->IsEnum)
    return Text;
  if (printsPointerValue(Value, Text))
    return Converted();
  return Text;
}

bool HighCWriter::printsPointerValue(const HighExpr &Value,
                                     llvm::StringRef Text) const {
  const TypeRef Called =
      Value.Kind == ExprKind::Call ? callResultType(Value) : nullptr;
  // A pointer object's value a text reads through an integer view, as
  // `*(int64_t *)&object`, is that integer already.
  return isStringLiteralText(Text) || printsAsPointer(Text) ||
         printsPointer(Value, Text) ||
         (printedPointerType(Value) && !printsAsInteger(Value, Text)) ||
         (Called && Called->Kind == NdTypeKind::Ptr);
}

bool HighCWriter::printsPointerElement(const HighExpr &Value,
                                       llvm::StringRef Text) {
  std::string Storage;
  Text = plainText(Text, Storage);
  if (!Text.ends_with("]") && !Text.contains("]."))
    return false;
  const HighExpr *Shown = forwardedExpr(&Value);
  if (!Shown || Shown->Kind != ExprKind::Load || Shown->Operands.size() != 1 ||
      !Shown->Operands[0] || !Shown->Type ||
      Shown->MemoryOrdering != NdMemoryOrdering::None ||
      Shown->MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return false;
  const auto Index = typedIndexAccess(*Shown->Operands[0], Shown->Type->Size,
                                      accessClassOf(Shown));
  return Index && Index->ElemType && Index->ElemType->Kind == NdTypeKind::Ptr &&
         Text == Index->text();
}

std::string HighCWriter::throughAddressInteger(const TypeRef &Type,
                                               llvm::StringRef Text) const {
  // A cast takes the whole text as its operand (`(uintptr_t)p | bits`).
  const std::string Operand = castOperand(Text.str());
  return "(" + typeToC(Type) + ")" +
         (llvm::StringRef(Operand).starts_with("(uintptr_t)")
              ? Operand
              : "(uintptr_t)" + Operand);
}

TypeRef HighCWriter::assignedImageObjectType(va_t Addr) const {
  const auto Object = ImageObjects.find(Addr);
  // A string is an array, and a string's pointer is declared from its
  // literal, not its type.
  if (Object == ImageObjects.end() || Object->second.String ||
      Object->second.PointsTo)
    return nullptr;
  return Object->second.HeaderType ? Object->second.HeaderType
                                   : Object->second.Type;
}

bool HighCWriter::printsAsPointer(llvm::StringRef Text) const {
  if (Text.starts_with("\"") || Text.starts_with("L\"") ||
      Text.starts_with("u\"") || Text.starts_with("U\"") ||
      Text.starts_with("u8\"") || Text.starts_with("&"))
    return true;
  const TypeRef Declared = declaredTypeNamed(Text);
  return Declared && Declared->Kind == NdTypeKind::Ptr;
}

TypeRef HighCWriter::declaredTypeNamed(llvm::StringRef Text) const {
  if (Text.empty() || !(llvm::isAlpha(Text[0]) || Text[0] == '_') ||
      !llvm::all_of(Text,
                    [](char Ch) { return llvm::isAlnum(Ch) || Ch == '_'; }))
    return nullptr;
  if (auto It = DeclaredCTypes.find(Text.str()); It != DeclaredCTypes.end())
    return It->second;
  const auto Named = [&]() -> const ImageObject * {
    if (ImageObjectsByName) {
      const auto Found = ImageObjectsByName->find(Text);
      return Found == ImageObjectsByName->end()
                 ? nullptr
                 : &ImageObjects.at(Found->second);
    }
    for (const auto &[Address, Object] : ImageObjects)
      if (Object.Name == Text && Object.Type)
        return &Object;
    return nullptr;
  };
  if (const ImageObject *Object = Named())
    return Object->Declared && Object->Type->Kind == NdTypeKind::Array
               ? NdType::makePtr(Object->Type->ElemType)
               : Object->Type;
  if (CurrentFunc)
    for (size_t PI = 0; PI < CurrentFunc->Params.size(); ++PI) {
      MedVar Param;
      Param.Kind = MedVar::Param;
      Param.Id = static_cast<int>(PI);
      if (varName(Param) == Text)
        return emittedParamType(*CurrentFunc, PI);
    }
  for (const auto &[Disp, Slot] : FrameSlots) {
    (void)Disp;
    if (Slot.Name == Text && Slot.Type)
      return Slot.Type;
  }
  return nullptr;
}

std::string HighCWriter::debugSignatureKey(const FunctionSym &FS) {
  // A type C cannot spell is declared as its machine type, the same for
  // every such type.
  auto Spell = [](const TypeRef &Ty) {
    return hasCSpelling(Ty) ? typeToC(Ty) : std::string("?");
  };
  std::string Key = FS.IsVariadic ? "variadic/" : "fixed/";
  if (FS.ReturnType)
    Key += Spell(FS.ReturnType);
  Key += "/";
  for (const auto &Param : FS.Params) {
    Key += Param.first;
    Key += ":";
    if (Param.second)
      Key += Spell(Param.second);
    Key += ";";
  }
  return Key;
}

int HighCWriter::debugSymRichness(const FunctionSym &FS) const {
  int Score = static_cast<int>(FS.Params.size()) * 10;
  if (FS.ReturnType) {
    Score += 2;
    if (isMsvcIndirectReturn(FS.ReturnType, Opts.TheArch, Opts.Format))
      Score += 5;
  }
  for (const auto &Param : FS.Params) {
    if (!Param.second)
      continue;
    ++Score;
    TypeRef Ty = Param.second;
    while (Ty && Ty->Kind == NdTypeKind::Ptr)
      Ty = Ty->Pointee;
    // Same arity + sret: an enumerator is the display type even when a
    // colliding pointer prototype has otherwise won.
    if (Ty && Ty->Kind == NdTypeKind::Struct && Ty->IsEnum)
      Score += 3;
  }
  return Score;
}

llvm::StringRef
HighCWriter::portableExternDeclaration(const FunctionSym &FS,
                                       llvm::StringRef Identifier) const {
  const auto Declaration = c_library::portableScalarDeclaration(FS, Identifier);
  return !Declaration.empty() && positionalDebugSignature(FS)
             ? Declaration
             : llvm::StringRef();
}

std::string HighCWriter::debugExternPrototype(const FunctionSym &FS,
                                              const std::string &Identifier,
                                              llvm::StringRef ExternName,
                                              bool PairResult) const {
  const std::string HeaderPrefix =
      "extern " + c_library::headerConvention(FS, Opts.TheArch).str();
  if (const auto Declaration = portableExternDeclaration(FS, Identifier);
      !Declaration.empty())
    return HeaderPrefix + Declaration.str();
  if (const auto Floating =
          libc::floatingCallArguments(FS, Opts.TheArch, Opts.Format, Dbg);
      (Floating &&
       (!Floating->ParameterElements.empty() || Floating->ReturnElements)) ||
      c_library::standaloneIntegerRecord(FS, Opts)) {
    const auto Declare = [&](const TypeRef &Type, const std::string &Name) {
      return Type->Kind == NdTypeKind::Struct && !Type->IsEnum
                 ? c_detail::recordCallType(Type, Opts) + " " + Name
                 : declarationToC(Type, Name);
    };
    CProjectionIdentifierAllocator Names;
    for (const auto &Param : FS.Params)
      reservePrototypeTypeNames(Names, Declare(Param.second, {}));
    std::string Signature = Identifier + "(";
    for (size_t I = 0; I < FS.Params.size(); ++I) {
      if (I)
        Signature += ", ";
      const auto &[Name, Type] = FS.Params[I];
      const auto Parameter =
          Name.empty() ? "arg" + std::to_string(I) : cVariableName(Name);
      Signature += Declare(Type, Names.allocateVerbatim(Parameter));
    }
    Signature += FS.Params.empty() ? "void)" : ")";
    return HeaderPrefix + Declare(FS.ReturnType, Signature);
  }
  // A symbol the debug information names without a type returns what its
  // register holds, whole: a narrower type would drop the upper bytes of a
  // pointer or a 64-bit result at every call. Where its calls read the
  // register pair it returns both, as line-table debug information names
  // Rust's std routines (`catch_unwind::cleanup` returns a `Box<dyn Any>`'s
  // data and vtable pointers in RAX:RDX).
  const uint16_t Register = pointerBytes(Opts.TheArch);
  TypeRef ReturnType =
      FS.ReturnType
          ? FS.ReturnType
          : NdType::makeInt(PairResult ? 2 * Register : Register, false);
  // So does one whose type C cannot spell: in the register pair the calls
  // read where it is wider than one register.
  if (!hasCValueLayout(ReturnType)) {
    const bool Pair = PairResult && ReturnType->Size > Register &&
                      ReturnType->Size <= 2 * Register;
    ReturnType = NdType::makeInt(Pair ? 2 * Register : Register, false);
  }
  TypeRef SretPtr;
  const bool Indirect = debugExternUsesHiddenSret(
      FS, ExternName.empty() ? Identifier : ExternName);
  const bool Member = Indirect && isWin64MemberIndirectReturn(FS);
  if (Indirect) {
    const NdType *Record =
        msvcIndirectReturnRecord(FS.ReturnType, Opts.TheArch, Opts.Format);
    const std::string Spell = cNamedTypeSpelling(Record->SourceName);
    SretPtr = NdType::makePtr(
        NdType::makeNamedRecord(Spell, Record->Size ? Record->Size : 8));
    ReturnType = SretPtr;
  }
  CProjectionIdentifierAllocator Names;
  if (SretPtr)
    reservePrototypeTypeNames(Names, typeToC(SretPtr));
  for (const auto &Param : FS.Params)
    reservePrototypeTypeNames(
        Names, typeToC(debugParameterCarrier(Param.second, Opts.TheArch,
                                             Opts.Format)));
  std::string Declarator = Identifier + "(";
  size_t Emitted = 0;
  const MsvcCallee *Msvc = msvcMember(Identifier);
  auto Emit = [&](TypeRef Ty, std::string Name) {
    if (Msvc && Msvc->ArityKind == MsvcArityKind::Fixed &&
        Emitted >= Msvc->MaxArgs)
      return;
    Ty = debugParameterCarrier(Ty, Opts.TheArch, Opts.Format);
    if (Name.empty())
      Name = "arg" + std::to_string(Emitted);
    if (Emitted++)
      Declarator += ", ";
    Declarator +=
        declarationToC(Ty, Names.allocateVerbatim(cVariableName(Name)));
  };
  if (Member) {
    if (!FS.Params.empty())
      Emit(FS.Params[0].second,
           FS.Params[0].first.empty() ? "this" : FS.Params[0].first);
    Emit(SretPtr, "result");
    for (size_t I = 1; I < FS.Params.size(); ++I)
      Emit(FS.Params[I].second, FS.Params[I].first);
  } else if (Indirect) {
    Emit(SretPtr, "result");
    for (const auto &Param : FS.Params)
      Emit(Param.second, Param.first);
  } else {
    for (const auto &Param : FS.Params)
      Emit(Param.second, Param.first);
  }
  if (Msvc && FS.Params.empty() && !Indirect)
    return msvcSyntheticPrototype(Identifier, *Msvc,
                                  Opts.TheArch == Arch::X64 && Msvc->FastCall,
                                  msvcMemberStem(Identifier));
  if (Msvc)
    ReturnType = msvcSyntheticReturn(Msvc->ReturnKind);
  if (Msvc && Emitted == 0)
    Emit(msvcSyntheticThis(msvcMemberStem(Identifier), *Msvc), "this");
  if (Msvc && Emitted == 1 && msvcTypesCallArgAsPointer(*Msvc, 1))
    Emit(msvcSyntheticThis(msvcMemberStem(Identifier), *Msvc), "src");
  // A debug signature without parameters says nothing about them:
  // debugCallArgLimit keeps every recovered argument for such a callee, so
  // `(void)` would reject the call.  Leave the declaration unprototyped.
  if (FS.IsVariadic)
    Declarator += Emitted ? ", ..." : "...";
  else if (Emitted == 0 && !FS.Params.empty())
    Declarator += "void";
  std::string Prefix = "extern ";
  // As the definition declares it: no Microsoft convention on System V.
  if (Opts.TheArch == Arch::X64 && Opts.Format != BinaryFormat::ELF &&
      Opts.Format != BinaryFormat::MachO &&
      ((Msvc && Msvc->FastCall) || Member || Indirect ||
       FS.CallConv == DebugCallConv::Thiscall ||
       FS.CallConv == DebugCallConv::Fastcall))
    Prefix += "__fastcall ";
  // An i386 callee declares how it takes its arguments and who pops them,
  // as its definition does: WINAPI's stdcall callee pops its own.
  else if (Opts.TheArch == Arch::X86 && FS.CallConv != DebugCallConv::Cdecl)
    Prefix += debugCallConvAttribute(FS.CallConv).str();
  return Prefix + declarationToC(ReturnType, Declarator + ")");
}

TypeRef HighCWriter::declaredParamType(const MedVar &V) const {
  if (!CurrentFunc || V.Kind != MedVar::Param || V.RenameTag >= 0 || V.Id < 0 ||
      static_cast<size_t>(V.Id) >= CurrentFunc->Params.size())
    return nullptr;
  // The definition may declare the debug information's type, such as
  // `int32_t *out` for a machine word: an offset from `out` is in bytes only
  // through its integer view.
  return emittedParamType(*CurrentFunc, static_cast<size_t>(V.Id));
}

TypeRef HighCWriter::debugParamType(const MedVar &V) const {
  if (!Dbg || !CurrentFunc || V.Kind != MedVar::Param || V.RenameTag >= 0 ||
      V.Id < 0)
    return nullptr;
  // The debug parameter whose whole value or address the parameter holds.
  const DebugParamBinding B =
      debugParamBinding(*CurrentFunc, static_cast<size_t>(V.Id));
  const TypeRef Type = static_cast<size_t>(V.Id) < BoundParamTypes.size()
                           ? BoundParamTypes[V.Id]
                           : nullptr;
  if (Type)
    Dbg->completeType(B.Indirect ? Type->Pointee : Type);
  return Type;
}

namespace {
void completeDisplayRecord(DebugContext *Dbg, const TypeRef &Ty) {
  if (!Dbg || !Ty)
    return;
  TypeRef Cur = Ty;
  while (Cur && Cur->Kind == NdTypeKind::Ptr)
    Cur = Cur->Pointee;
  if (!Cur)
    return;
  Dbg->completeType(Cur);
  if (Cur->Kind != NdTypeKind::Struct || Cur->IsEnum)
    return;
  if (Cur->FieldDisplayTypes.size() != Cur->FieldDisplayOffsets.size())
    return;
  for (const auto &F : Cur->FieldDisplayTypes) {
    if (!F)
      continue;
    TypeRef Inner = F;
    while (Inner && Inner->Kind == NdTypeKind::Ptr)
      Inner = Inner->Pointee;
    if (Inner && Inner->Kind == NdTypeKind::Struct && !Inner->IsEnum)
      Dbg->completeType(Inner);
  }
}

/// Whether reading \p AccessSize bytes \p Offset into \p Record as a value
/// would name a whole record no member of which holds them, as a union whose
/// alternatives are all that wide is: no scalar is a record, though the
/// address of one is.
bool readsWholeRecord(const NdType &Record, uint64_t Offset,
                      uint16_t AccessSize, bool EnterNestedAtZero,
                      NdAccessClass Class = NdAccessClass::Unknown) {
  if (!EnterNestedAtZero || !AccessSize)
    return false;
  const TypeRef Type = Record.displayFieldTypeAt(Offset, AccessSize,
                                                 /*ArrayElements=*/true, Class);
  return Type && Type->Kind == NdTypeKind::Struct && !Type->IsEnum &&
         !Type->displayFieldPathAt(0, AccessSize, /*EnterNestedAtZero=*/true,
                                   /*ArrayElements=*/true, Class);
}

/// Whether a record of the type \p Inner declares lies \p Offset bytes into
/// \p Record, as a member or inside one.
bool holdsRecordAt(const TypeRef &Record, uint64_t Offset, const TypeRef &Inner,
                   int Depth = 0) {
  if (!Record || Record->Kind != NdTypeKind::Struct ||
      Record->FieldDisplayTypes.size() != Record->FieldDisplayOffsets.size() ||
      Depth > limits::ir::kNdTypesLayoutDepthLimit)
    return false;
  for (size_t I = 0; I < Record->FieldDisplayTypes.size(); ++I) {
    const TypeRef &Member = Record->FieldDisplayTypes[I];
    const uint64_t Start = Record->FieldDisplayOffsets[I];
    if (!Member || Member->Kind != NdTypeKind::Struct || Offset < Start ||
        Offset - Start >= Member->Size)
      continue;
    if ((Offset == Start && sameDeclaredType(Member, Inner)) ||
        holdsRecordAt(Member, Offset - Start, Inner, Depth + 1))
      return true;
  }
  return false;
}

} // namespace

const HighPointerLocation *
HighCWriter::recordPointerLocation(const HighExpr &Value) const {
  const bool Local = Value.Kind == ExprKind::Var || Value.Kind == ExprKind::Phi;
  const HighPointerLocation *Location = nullptr;
  if (const auto Use = RecordPointerUses.find(&Value);
      Use != RecordPointerUses.end())
    Location = &Use->second;
  else if (Local)
    if (const auto Whole =
            RecordPointerLocations.find(highSourceLocalIdentity(Value.Var));
        Whole != RecordPointerLocations.end())
      Location = &Whole->second;
  // Stepping back from a member to the record around it, as container_of
  // does, leaves a pointer that lies before the member's record. Where the
  // unit declares the local a pointer to a record with that member there,
  // the declaration names every member, the location only the member's own.
  if (Local && Location && Location->ByteOffset < 0 && Location->Type)
    if (const auto Declared =
            DeclaredCTypes.find(copyForwardName(rawVarName(Value.Var)));
        Declared != DeclaredCTypes.end() && Declared->second &&
        Declared->second->Kind == NdTypeKind::Ptr) {
      const TypeRef &Around = Declared->second->Pointee;
      completeDisplayRecord(Dbg, Around);
      if (holdsRecordAt(Around, uint64_t(0) - uint64_t(Location->ByteOffset),
                        Location->Type->Pointee))
        return nullptr;
    }
  return Location;
}

TypeRef HighCWriter::declaredRecordPointee(const HighExpr &Base) const {
  auto RecordFrom = [](const TypeRef &Ty) -> TypeRef {
    if (!Ty)
      return nullptr;
    if (Ty->Kind == NdTypeKind::Ptr && Ty->Pointee &&
        Ty->Pointee->Kind == NdTypeKind::Struct &&
        !Ty->Pointee->SourceName.empty())
      return Ty->Pointee;
    if (Ty->Kind == NdTypeKind::Struct && !Ty->SourceName.empty())
      return Ty;
    return nullptr;
  };
  // A parameter that is a record holds its bytes, not its address.
  auto PointedRecord = [&](const TypeRef &Ty) -> TypeRef {
    return Ty && Ty->Kind == NdTypeKind::Ptr ? RecordFrom(Ty) : nullptr;
  };
  auto RicherRecord = [&](const TypeRef &A, const TypeRef &B) -> TypeRef {
    TypeRef RA = RecordFrom(A);
    TypeRef RB = RecordFrom(B);
    if (!RA)
      return RB;
    if (!RB)
      return RA;
    return RB->FieldDisplayNames.size() > RA->FieldDisplayNames.size() ? RB
                                                                       : RA;
  };
  const bool IsParam =
      (Base.Kind == ExprKind::Var || Base.Kind == ExprKind::Phi) &&
      Base.Var.Kind == MedVar::Param && Base.Var.RenameTag < 0;
  if (Base.Kind == ExprKind::Cast && Base.SourcePointerType)
    return RecordFrom(Base.SourcePointerType);
  if (TypeRef Global = RecordFrom(globalPointerType(Base)))
    return Global;
  if (Opts.VariableTypes && Base.Kind == ExprKind::Load && Base.Type &&
      Base.Operands.size() == 1 && Base.Operands[0])
    if (const HighExpr *Address = peelIntegerViewOps(Base.Operands[0].get());
        Address && Address->Kind == ExprKind::Const)
      if (TypeRef Stated = RecordFrom(
              Opts.VariableTypes->global(Address->ConstVal, Base.Type->Size)))
        return Stated;
  if (Base.Kind == ExprKind::Var || Base.Kind == ExprKind::Phi)
    if (TypeRef Stated = RecordFrom(statedVariableType(Base.Var)))
      return Stated;
  if (const auto *Location = recordPointerLocation(Base))
    if (TypeRef Record = RecordFrom(Location->Type))
      return Record;
  if (IsParam) {
    if (TypeRef Best = RicherRecord(
            Base.Type, RicherRecord(PointedRecord(declaredParamType(Base.Var)),
                                    PointedRecord(debugParamType(Base.Var)))))
      return Best;
  }
  if (TypeRef FromExpr = RecordFrom(Base.Type))
    return FromExpr;
  if (Base.Kind == ExprKind::Load && !Base.Operands.empty() && Base.Operands[0])
    if (TypeRef FromMember = RecordFrom(typedMemberType(*Base.Operands[0])))
      return FromMember;
  if (Base.Kind != ExprKind::Var && Base.Kind != ExprKind::Phi)
    return nullptr;
  const std::string FwdName = varName(Base.Var);
  if (auto It = FieldForward.find(FwdName); It != FieldForward.end())
    if (TypeRef Stated = RecordFrom(declaredTypeNamed(It->second)))
      return Stated;
  if (auto It = FieldForwardTypes.find(FwdName); It != FieldForwardTypes.end())
    if (TypeRef FromFwd = RecordFrom(It->second))
      return FromFwd;
  const std::string CfName = copyForwardName(FwdName);
  if (CfName != FwdName)
    if (auto It = FieldForwardTypes.find(CfName); It != FieldForwardTypes.end())
      if (TypeRef FromCf = RecordFrom(It->second))
        return FromCf;
  // A debug-typed call result may be declared as a record pointer even though
  // its HighIR register expression still has the machine-width integer type.
  // Use that same declared type when projecting a field through the local.
  if (auto It = CallResultTypes.find(FwdName); It != CallResultTypes.end())
    if (TypeRef FromCall = RecordFrom(It->second))
      return FromCall;
  if (CfName != FwdName)
    if (auto It = CallResultTypes.find(CfName); It != CallResultTypes.end())
      if (TypeRef FromCall = RecordFrom(It->second))
        return FromCall;
  // A local the unit declares as a record pointer, as one a call's record
  // pointer argument types (`freeaddrinfo(v88)` an addrinfo cursor), reads
  // its members as one; only its declaration says it is one (emitLocalDecls).
  for (const std::string &Name : {FwdName, CfName})
    if (auto It = DeclaredCTypes.find(Name); It != DeclaredCTypes.end())
      if (TypeRef Declared = RecordFrom(It->second))
        return Declared;
  if (auto It = ValueForward.find(FwdName);
      It != ValueForward.end() && It->second)
    if (TypeRef FromVal = declaredRecordPointee(*It->second))
      return FromVal;
  if (TypeRef FromDecl = PointedRecord(declaredParamType(Base.Var)))
    return FromDecl;
  if (TypeRef FromDbg = PointedRecord(debugParamType(Base.Var)))
    return FromDbg;
  const std::string &Printed = CfName;
  if (!Printed.empty() || !FwdName.empty()) {
    if (FrameSlotOffsetsByName) {
      std::optional<int64_t> First;
      TypeRef Record;
      for (const auto &Name : {Printed, FwdName}) {
        const auto Found = FrameSlotOffsetsByName->find(Name);
        if (Found == FrameSlotOffsetsByName->end())
          continue;
        for (const int64_t Offset : Found->second) {
          if (First && *First <= Offset)
            break;
          if (TypeRef FromSlot = RecordFrom(FrameSlots.at(Offset).Type)) {
            First = Offset;
            Record = std::move(FromSlot);
            break;
          }
        }
      }
      if (Record)
        return Record;
    } else {
      // Slot construction and catch renaming can query types before their
      // name index is rebuilt.
      for (const auto &[Disp, Slot] : FrameSlots) {
        if (Slot.Name != Printed && Slot.Name != FwdName)
          continue;
        if (TypeRef FromSlot = RecordFrom(Slot.Type))
          return FromSlot;
      }
    }
  }
  if (Printed.empty() || !CurrentFunc)
    return nullptr;
  // Only the parameter declarations remain after the local and forwarded
  // types above. Without a record among them, their names cannot name one.
  // Avoid formatting every parameter name for every untyped memory base.
  bindParams(*CurrentFunc);
  if (!HasRecordParamTypes)
    return nullptr;
  // The heading says what the name of one of the debug parameters is.
  for (size_t I = 0; I < CurrentFunc->Params.size(); ++I)
    if (ParamDebugNames[I] == Printed)
      return PointedRecord(EmittedParamTypes[I]);
  for (size_t I = 0; I < CurrentFunc->Params.size(); ++I) {
    if (CurrentFunc->Params[I].Name == Printed)
      return PointedRecord(EmittedParamTypes[I]);
    MedVar ParamVar;
    ParamVar.Kind = MedVar::Param;
    ParamVar.Id = static_cast<int>(I);
    ParamVar.TheArch = Opts.TheArch;
    if (copyForwardName(varName(ParamVar)) == Printed)
      return PointedRecord(debugParamType(ParamVar));
  }
  // A copy can already name a source pointer even when no convention
  // places the parameters. This identifies only that forwarded name.
  // Never infer a machine parameter or an address for a by-value record.
  if (IsParam || Printed == FwdName || DeclaredCTypes.count(Printed) ||
      CurrentFunc->SourceTypeHint || ParamsPlaced)
    return nullptr;
  const auto &Function = resolvedFunction(*CurrentFunc);
  if (!Function || !Function->enteredAt(CurrentFunc->Entry) ||
      hasDebugParamConvention(*Function))
    return nullptr;
  const TypeRef *Found = nullptr;
  for (const auto &[Name, Type] : Function->Params) {
    if (Name != Printed)
      continue;
    if (Found)
      return nullptr;
    Found = &Type;
  }
  return Found ? PointedRecord(*Found) : nullptr;
}

std::optional<std::pair<const HighExpr *, uint64_t>>
HighCWriter::typedPointerOffset(const HighExpr &Addr) const {
  // A use-specific view of a widened address must retain the extension.
  // Peeling to the narrow integer can change both the value and the type.
  auto peel = [&](const HighExpr *E) {
    return E && E->Kind == ExprKind::Cast && E->SourcePointerType
               ? E
               : unwrapIntegerView(E);
  };
  const HighExpr *Cur = peel(&Addr);
  int64_t Acc = 0;
  unsigned Depth = 0;
  while (Cur && Depth++ < limits::kMaxFrameDisplacementDepth) {
    Cur = peel(Cur);
    if (!Cur)
      return std::nullopt;
    if (Cur->Kind == ExprKind::Var || Cur->Kind == ExprKind::Phi) {
      if (statedVariableType(Cur->Var))
        break;
      const std::string Name = varName(Cur->Var);
      if (Cur->SourcePointerType) {
        const auto Forward = ValueForward.find(Name);
        if (Forward == ValueForward.end() || !Forward->second ||
            Forward->second->Kind == ExprKind::Var ||
            Forward->second->Kind == ExprKind::Phi || FieldForward.count(Name))
          break;
      }
      if (auto It = ValueForward.find(Name);
          It != ValueForward.end() && It->second && It->second != Cur) {
        // Keep the proved field projection and its type together. Expanding
        // it back to a raw frame load loses the type when frame slots have
        // been replaced by their shared byte storage.
        if (FieldForward.count(Name) && FieldForwardTypes.count(Name))
          break;
        Cur = It->second;
        continue;
      }
      // A forwarding proof can have removed this carrier's definition.
      // Honor that proof before consulting the carrier's source location.
      if (const auto *Location = recordPointerLocation(*Cur)) {
        if (llvm::AddOverflow(Acc, Location->ByteOffset, Acc))
          return std::nullopt;
        break;
      }
    }
    if (Cur->Kind == ExprKind::BinOp && Cur->Op == NdOp::SELECT &&
        recordPointerLocation(*Cur)) {
      // Use the proven displacement of the entire address, including any
      // common interior offset in the arms and arithmetic following it.
      // Choices with only an explicit declaration keep their usual view.
      if (const auto *Location = recordPointerLocation(Addr))
        Acc = Location->ByteOffset;
      else
        return std::nullopt;
      break;
    }
    if (Cur->Kind != ExprKind::BinOp || Cur->Operands.size() != 2 ||
        !Cur->Operands[0] || !Cur->Operands[1] ||
        (Cur->Op != NdOp::INT_ADD && Cur->Op != NdOp::INT_SUB))
      break;
    const HighExpr *LHS = peel(Cur->Operands[0].get());
    const HighExpr *RHS = peel(Cur->Operands[1].get());
    if (!LHS || !RHS)
      return std::nullopt;
    const bool Subtract = Cur->Op == NdOp::INT_SUB;
    if (RHS->Kind == ExprKind::Const) {
      int64_t Delta = static_cast<int64_t>(RHS->ConstVal);
      if (RHS->Type && RHS->Type->Size == 4)
        Delta = static_cast<int32_t>(RHS->ConstVal);
      int64_t Next;
      if (Subtract ? llvm::SubOverflow(Acc, Delta, Next)
                   : llvm::AddOverflow(Acc, Delta, Next))
        return std::nullopt;
      Acc = Next;
      Cur = LHS;
      continue;
    }
    if (!Subtract && LHS->Kind == ExprKind::Const) {
      int64_t Delta = static_cast<int64_t>(LHS->ConstVal);
      if (LHS->Type && LHS->Type->Size == 4)
        Delta = static_cast<int32_t>(LHS->ConstVal);
      if (llvm::AddOverflow(Acc, Delta, Acc))
        return std::nullopt;
      Cur = RHS;
      continue;
    }
    break;
  }
  Cur = peel(Cur);
  if (!Cur || Acc < 0)
    return std::nullopt;
  return std::make_pair(Cur, static_cast<uint64_t>(Acc));
}

std::optional<HighCWriter::TypedIndexAccess>
HighCWriter::typedIndexAccess(const HighExpr &Addr, uint16_t AccessSize,
                              NdAccessClass Class) {
  if (auto Element = declaredIndexAccess(Addr, AccessSize, Class))
    return Element;
  // A producer can certify the complete, widened element calculation.
  // Preserve the index mask and a separately proved member displacement.
  if (const auto &T = Addr.SourcePointerType;
      T && T->Kind == NdTypeKind::Ptr && T->Pointee &&
      Addr.Kind == ExprKind::BinOp && Addr.Op == NdOp::INT_ADD &&
      Addr.Operands.size() == 2) {
    const auto &Element = T->Pointee;
    const HighExpr *Sum = &Addr;
    uint64_t MemberOffset = 0;
    if (Addr.Operands[1]->Kind == ExprKind::Const) {
      MemberOffset = Addr.Operands[1]->ConstVal;
      Sum = Addr.Operands[0].get();
    }
    if (Sum->Op != NdOp::INT_ADD || Sum->Operands.size() != 2 ||
        Sum->Operands[0]->Kind != ExprKind::Const)
      return std::nullopt;
    const auto &Scale = Sum->Operands[1];
    if (Scale->Op != NdOp::INT_MULT || Scale->Operands.size() != 2 ||
        Scale->Operands[1]->Kind != ExprKind::Const ||
        Scale->Operands[1]->ConstVal != Element->Size ||
        Scale->Operands[0]->Op != NdOp::INT_ZEXT)
      return std::nullopt;
    TypedIndexAccess Result;
    if (Element->Kind == NdTypeKind::Struct) {
      if (!definesRecord(Element)) {
        wantRecord(Element);
        return std::nullopt;
      }
      const auto Member = Element->displayFieldPathAt(MemberOffset, AccessSize,
                                                      true, true, Class);
      if (!Member)
        return std::nullopt;
      auto Path = canonicalizeDisplayPath(*Member);
      if (!Path)
        return std::nullopt;
      Result.Member = "." + *Path;
      Result.ElemType =
          Element->displayFieldTypeAt(MemberOffset, AccessSize, true, Class);
    } else if (!MemberOffset && Element->Kind == NdTypeKind::Int &&
               Element->Size == AccessSize)
      Result.ElemType = Element;
    if (!Result.ElemType)
      return std::nullopt;
    Result.Base =
        "((" + typeToC(T) + ")(uintptr_t)" + exprStr(*Sum->Operands[0]) + ")";
    Result.Index = exprStr(*Scale->Operands[0]->Operands[0]);
    return Result;
  }
  const HighExpr *Add = unwrapIntegerView(&Addr);
  if (!Add || Add->Kind != ExprKind::BinOp || Add->Op != NdOp::INT_ADD ||
      Add->Operands.size() != 2 || !Add->Operands[0] || !Add->Operands[1])
    return std::nullopt;

  auto Scale = [&](const HighExpr *E)
      -> std::optional<std::pair<const HighExpr *, uint64_t>> {
    E = unwrapIntegerView(E);
    if (!E || E->Kind != ExprKind::BinOp || E->Operands.size() != 2 ||
        !E->Operands[0] || !E->Operands[1])
      return std::nullopt;
    const HighExpr *L = unwrapIntegerView(E->Operands[0].get());
    const HighExpr *R = unwrapIntegerView(E->Operands[1].get());
    if (!L || !R)
      return std::nullopt;
    if (E->Op == NdOp::INT_MULT) {
      if (R->Kind == ExprKind::Const)
        return std::make_pair(L, R->ConstVal);
      if (L->Kind == ExprKind::Const)
        return std::make_pair(R, L->ConstVal);
    }
    if (E->Op == NdOp::INT_LEFT && R->Kind == ExprKind::Const &&
        R->ConstVal < 8)
      return std::make_pair(L,
                            uint64_t{1} << static_cast<unsigned>(R->ConstVal));
    return std::nullopt;
  };

  const HighExpr *Base = nullptr;
  const HighExpr *Index = nullptr;
  uint64_t Stride = 0;
  if (auto S = Scale(Add->Operands[1].get())) {
    Base = unwrapIntegerView(Add->Operands[0].get());
    Index = S->first;
    Stride = S->second;
  } else if (auto S = Scale(Add->Operands[0].get())) {
    Base = unwrapIntegerView(Add->Operands[1].get());
    Index = S->first;
    Stride = S->second;
  }
  if (!Base || !Index || Stride == 0)
    return std::nullopt;

  std::string BasePath;
  TypeRef PtrTy;
  if (Base->Kind == ExprKind::Load && !Base->Operands.empty() &&
      Base->Operands[0] && Base->MemoryOrdering == NdMemoryOrdering::None &&
      Base->MemoryAddressSpace == NdMemoryAddressSpace::Default) {
    if (auto Member = loadedMemberAccess(*Base)) {
      BasePath = *Member;
      PtrTy = loadedMemberType(*Base);
      if (PtrTy && PtrTy->Kind != NdTypeKind::Ptr)
        PtrTy = nullptr;
      if (!PtrTy && Base->Type && Base->Type->Kind == NdTypeKind::Ptr)
        PtrTy = Base->Type;
    }
  } else if (Base->Kind == ExprKind::Var || Base->Kind == ExprKind::Phi) {
    const std::string Raw = varName(Base->Var);
    const std::string Name = copyForwardName(Raw);
    if (auto It = FieldForward.find(Name); It != FieldForward.end())
      BasePath = It->second;
    else if (auto It = FieldForward.find(Raw); It != FieldForward.end())
      BasePath = It->second;
    if (auto It = FieldForwardTypes.find(Name); It != FieldForwardTypes.end())
      PtrTy = It->second;
    else if (auto It = FieldForwardTypes.find(Raw);
             It != FieldForwardTypes.end())
      PtrTy = It->second;
    auto TakeLoad = [&](const HighExpr *E) {
      if (BasePath.empty() && E && E->Kind == ExprKind::Load &&
          !E->Operands.empty() && E->Operands[0]) {
        if (auto Member = loadedMemberAccess(*E)) {
          BasePath = *Member;
          TypeRef Ty = loadedMemberType(*E);
          if (Ty && Ty->Kind == NdTypeKind::Ptr)
            PtrTy = std::move(Ty);
        }
      }
    };
    if (auto It = ValueForward.find(Name); It != ValueForward.end())
      TakeLoad(It->second);
    else if (auto It = ValueForward.find(Raw); It != ValueForward.end())
      TakeLoad(It->second);
    if (PtrTy && PtrTy->Kind != NdTypeKind::Ptr &&
        (PtrTy->Kind != NdTypeKind::Struct || PtrTy->IsEnum))
      PtrTy = nullptr;
    if (!PtrTy && Base->Type && Base->Type->Kind == NdTypeKind::Ptr)
      PtrTy = Base->Type;
    // A pointer that holds an array member's address names that member,
    // as `s->heap` is the array `s + 0x10` indexes; a pointer to a record
    // holds the address of its elements, not of the first one's member.
    if (BasePath.empty())
      if (const auto Peeled = typedPointerOffset(*Base);
          Peeled && Peeled->second != 0)
        if (const TypeRef MemberTy = typedMemberType(*Base);
            MemberTy && MemberTy->Kind == NdTypeKind::Array)
          if (auto Member = typedMemberAccess(*Base))
            BasePath = *Member;
    if (BasePath.empty())
      BasePath = Name;
  }
  if (PtrTy && PtrTy->Kind == NdTypeKind::Struct && !PtrTy->IsEnum &&
      Stride != 0 && Stride <= 0xFFFF) {
    completeDisplayRecord(Dbg, PtrTy);
    const auto FieldSz = static_cast<uint16_t>(Stride);
    if (auto Field = PtrTy->displayFieldPathAt(0, FieldSz)) {
      TypeRef FieldTy = PtrTy->displayFieldTypeAt(0, FieldSz);
      if (FieldTy && FieldTy->Kind == NdTypeKind::Ptr && FieldTy->Pointee &&
          FieldTy->Pointee->Size == Stride) {
        if (!BasePath.empty())
          BasePath += '.';
        BasePath += *Field;
        PtrTy = std::move(FieldTy);
      }
    }
  }
  if (BasePath.empty() || !PtrTy || PtrTy->Kind != NdTypeKind::Ptr ||
      !PtrTy->Pointee || PtrTy->Pointee->Size == 0 ||
      PtrTy->Pointee->Size != Stride)
    return std::nullopt;
  // A variable whose own type is not that pointer, as one that holds the
  // pointer a member it loads has (`v = list->List.array`) can be, indexes
  // as the pointer its value is: its declaration is its own type's.
  if (Base->Kind == ExprKind::Var || Base->Kind == ExprKind::Phi) {
    TypeRef Own = statedVariableType(Base->Var);
    if (!Own)
      Own = Base->Type;
    if (BasePath == copyForwardName(varName(Base->Var)) &&
        (!Own || Own->Kind != NdTypeKind::Ptr ||
         typeToC(Own) != typeToC(PtrTy)))
      BasePath = "((" + typeToC(PtrTy) + ")(uintptr_t)" + BasePath + ")";
  }
  completeDisplayRecord(Dbg, PtrTy);
  completeDisplayRecord(Dbg, PtrTy->Pointee);
  // A record element is read by its definition, which the unit holds or
  // asks for (wantRecord), as a member of one is (typedMemberAccess).
  if (PtrTy->Pointee->Kind == NdTypeKind::Struct && !PtrTy->Pointee->IsEnum &&
      !definesRecord(PtrTy->Pointee)) {
    wantRecord(PtrTy->Pointee);
    return std::nullopt;
  }
  TypedIndexAccess Out;
  Out.ElemType = PtrTy->Pointee;
  // An access narrower than the element reads the member at its start of
  // its width, as `tree[n].fc.freq`, where one is; no scalar is a record,
  // and none is the element of another width.
  if (AccessSize && AccessSize != Out.ElemType->Size) {
    const NdType &Element = *Out.ElemType;
    if (Element.Kind != NdTypeKind::Struct || Element.IsEnum ||
        readsWholeRecord(Element, 0, AccessSize, /*EnterNestedAtZero=*/true,
                         Class))
      return std::nullopt;
    const auto Field =
        Element.displayFieldPathAt(0, AccessSize, /*EnterNestedAtZero=*/true,
                                   /*ArrayElements=*/true, Class);
    auto Path = Field ? canonicalizeDisplayPath(*Field) : std::nullopt;
    TypeRef FieldTy = Element.displayFieldTypeAt(0, AccessSize,
                                                 /*ArrayElements=*/true, Class);
    if (!Path || !FieldTy)
      return std::nullopt;
    Out.Member = "." + *Path;
    Out.ElemType = std::move(FieldTy);
  } else if (AccessSize && Out.ElemType->Kind == NdTypeKind::Struct &&
             !Out.ElemType->IsEnum) {
    return std::nullopt;
  }
  // A local the unit declares an integer holds the pointer's bits, as one
  // a join of a member's pointer and zero gives (`v6 = s->array` one way,
  // `v6 = 0` the other): the element is indexed through the pointer it is.
  if ((Base->Kind == ExprKind::Var || Base->Kind == ExprKind::Phi) &&
      BasePath == copyForwardName(varName(Base->Var)))
    if (const TypeRef Declared = declaredTypeOf(*Base, BasePath);
        Declared && Declared->Kind == NdTypeKind::Int)
      BasePath = "((" + typeToC(PtrTy) + ")(uintptr_t)" + BasePath + ")";
  Out.Base = std::move(BasePath);
  Out.Index = exprStr(*Index);
  return Out;
}

namespace {
bool canHaveInteriorFields(const TypeRef &Ty) {
  return Ty && Ty->Kind == NdTypeKind::Struct && !Ty->IsEnum;
}

std::optional<std::string> interiorFieldPath(const TypeRef &Ty, uint64_t Rel,
                                             uint16_t AccessSize = 0) {
  if (!canHaveInteriorFields(Ty))
    return std::nullopt;
  if (Rel == 0)
    return std::nullopt;
  if (Ty->Size != 0 && Rel >= Ty->Size)
    return std::nullopt;
  auto Field = Ty->displayFieldPathAt(Rel, AccessSize);
  if (!Field || readsWholeRecord(*Ty, Rel, AccessSize,
                                 /*EnterNestedAtZero=*/true))
    return std::nullopt;
  return canonicalizeDisplayPath(*Field);
}

TypeRef interiorFieldType(const TypeRef &Ty, uint64_t Rel,
                          uint16_t AccessSize = 0) {
  if (!interiorFieldPath(Ty, Rel, AccessSize))
    return nullptr;
  return Ty->displayFieldTypeAt(Rel, AccessSize);
}
} // namespace

std::optional<std::string>
HighCWriter::frameTypedMemberAccess(int64_t Disp, uint16_t AccessSize) const {
  const NamedFrameSlot *Owner = nullptr;
  int64_t OwnerDisp = 0;
  std::string Path;
  for (const auto &[SlotDisp, Slot] : FrameSlots) {
    if (Slot.Name.empty() || SlotDisp > Disp)
      continue;
    const bool Record = canHaveInteriorFields(Slot.Type);
    const bool CallRecord = canHaveInteriorFields(Slot.CallType);
    if (!Record && !CallRecord)
      continue;
    const uint64_t Rel =
        static_cast<uint64_t>(Disp) - static_cast<uint64_t>(SlotDisp);
    if (Dbg) {
      if (Record)
        Dbg->completeType(Slot.Type);
      if (CallRecord)
        Dbg->completeType(Slot.CallType);
    }
    auto Canon = interiorFieldPath(Slot.Type, Rel, AccessSize);
    if (!Canon)
      Canon = interiorFieldPath(Slot.CallType, Rel, AccessSize);
    if (!Canon)
      continue;
    if (Owner && OwnerDisp != SlotDisp)
      return std::nullopt;
    Owner = &Slot;
    OwnerDisp = SlotDisp;
    Path = std::move(*Canon);
  }
  if (!Owner)
    return std::nullopt;
  return Owner->Name + "." + Path;
}

std::optional<std::string>
HighCWriter::scalarRecordFieldDest(llvm::StringRef SlotName,
                                   const HighExpr &Val,
                                   llvm::StringRef PrintedValue) const {
  if (SlotName.empty())
    return std::nullopt;
  uint16_t ValSize = 0;
  if (Val.Type && Val.Type->Size)
    ValSize = Val.Type->Size;
  else if (Val.Kind == ExprKind::Var || Val.Kind == ExprKind::Phi)
    ValSize = Val.Var.Size;
  const bool ConstInt = Val.Kind == ExprKind::Const &&
                        (!Val.Type || Val.Type->Kind == NdTypeKind::Int);
  const uint16_t MachineSize =
      (Val.Kind == ExprKind::Var || Val.Kind == ExprKind::Phi) && Val.Var.Size
          ? Val.Var.Size
          : ValSize;
  TypeRef PrintedType = Val.Type;
  if (Val.Kind == ExprKind::Var || Val.Kind == ExprKind::Phi) {
    const std::string Name = copyForwardName(varName(Val.Var));
    if (auto It = ValueForward.find(Name);
        It != ValueForward.end() && It->second) {
      const HighExpr *Forwarded = peelIntegerViewOps(It->second);
      if (Forwarded && Forwarded->Kind == ExprKind::Call)
        if (TypeRef Ret = knownCallReturnType(*Forwarded);
            Ret && Ret->Kind == NdTypeKind::Ptr && Ret->Size == MachineSize)
          PrintedType = Ret;
    }
  }
  // A machine-width integer view of a named record still prints as that
  // record. Preserve its whole-object copy instead of casting only the
  // destination to an integer and then assigning the record expression.
  if (MachineSize == 16 &&
      (!PrintedType || PrintedType->Kind == NdTypeKind::Int)) {
    const HighExpr *Source = forwardedExpr(&Val);
    std::optional<int64_t> SourceDisp;
    if (Source && Source->Kind == ExprKind::Load && !Source->Operands.empty() &&
        Source->Operands[0])
      SourceDisp = frameDisplacement(*Source->Operands[0]);
    else if (Source &&
             (Source->Kind == ExprKind::Var || Source->Kind == ExprKind::Phi)) {
      const std::string Name = copyForwardName(varName(Source->Var));
      bool Ambiguous = false;
      for (const auto &[Disp, Slot] : FrameSlots) {
        if (Slot.Name != Name)
          continue;
        if (SourceDisp) {
          Ambiguous = true;
          break;
        }
        SourceDisp = Disp;
      }
      if (Ambiguous)
        SourceDisp.reset();
    }
    if (SourceDisp)
      if (auto It = FrameSlots.find(*SourceDisp);
          It != FrameSlots.end() && It->second.Type &&
          It->second.Type->Kind == NdTypeKind::Struct &&
          It->second.Type->Size == MachineSize)
        PrintedType = It->second.Type;
  }
  if (MachineSize == 16 &&
      (!PrintedType || PrintedType->Kind == NdTypeKind::Int) &&
      !PrintedValue.empty()) {
    TypeRef SourceType;
    bool Ambiguous = false;
    for (const auto &[Disp, Slot] : FrameSlots) {
      (void)Disp;
      if (Slot.Name != PrintedValue)
        continue;
      if (SourceType) {
        Ambiguous = true;
        break;
      }
      SourceType = Slot.Type;
    }
    if (!Ambiguous && SourceType && SourceType->Kind == NdTypeKind::Struct &&
        SourceType->Size == MachineSize)
      PrintedType = SourceType;
  }
  auto RawScalarStore = [&]() -> std::optional<std::string> {
    if (MachineSize != 1 && MachineSize != 2 && MachineSize != 4 &&
        MachineSize != 8 && MachineSize != 16)
      return std::nullopt;
    if (PrintedType && PrintedType->Kind == NdTypeKind::Ptr &&
        (MachineSize == 4 || MachineSize == 8))
      return "*(" + typeToC(PrintedType) + " *)&" + std::string(SlotName);
    if (!ConstInt && (!Val.Type || Val.Type->Kind != NdTypeKind::Int))
      return std::nullopt;
    return "*(" + typeToC(NdType::makeInt(MachineSize, false)) + " *)&" +
           std::string(SlotName);
  };
  auto ProjectTy = [&](const TypeRef &Ty) -> std::optional<std::string> {
    if (!Ty || Ty->Kind != NdTypeKind::Struct || Ty->IsEnum)
      return std::nullopt;
    if (PrintedType && PrintedType->Kind == NdTypeKind::Struct)
      return std::nullopt;
    if (Ty->Size && MachineSize > Ty->Size)
      return std::nullopt;
    if (!ConstInt && (ValSize == 0 || Ty->Size == 0 || ValSize > Ty->Size))
      return std::nullopt;
    auto Field = Ty->displayFieldNameAt(0);
    if (!Field) {
      if (Ty->SourceName == "ArgList" && MachineSize == 8 &&
          (ConstInt || (PrintedType && PrintedType->Kind == NdTypeKind::Int)))
        return std::string(SlotName) + ".types_";
      return RawScalarStore();
    }
    TypeRef FieldTy;
    for (size_t I = 0;
         I < Ty->FieldDisplayOffsets.size() && I < Ty->FieldDisplayTypes.size();
         ++I) {
      if (Ty->FieldDisplayOffsets[I] == 0 &&
          Ty->FieldDisplayNames[I] == *Field) {
        FieldTy = Ty->FieldDisplayTypes[I];
        break;
      }
    }
    if (!FieldTy ||
        (FieldTy->Kind != NdTypeKind::Int && FieldTy->Kind != NdTypeKind::Ptr))
      return RawScalarStore();
    if (PrintedType && PrintedType->Kind == NdTypeKind::Ptr &&
        FieldTy->Kind != NdTypeKind::Ptr)
      return RawScalarStore();
    // Assigning the wider field would overwrite bytes the machine store did
    // not touch. Keep a partial store on the record's exact-width byte view.
    if (FieldTy->Size && MachineSize < FieldTy->Size)
      return RawScalarStore();
    if (!ConstInt && FieldTy->Size != 0 && MachineSize > FieldTy->Size)
      return std::nullopt;
    // `CStringT` is an 8-byte wrapper around `m_pszData`.  A same-width
    // pointer store is that field, not a whole-record copy.
    if (!ConstInt && ValSize == Ty->Size && FieldTy->Size != Ty->Size &&
        MachineSize >= Ty->Size)
      return std::nullopt;
    auto Canon = canonicalizeDisplayPath(*Field);
    if (!Canon)
      return std::nullopt;
    return std::string(SlotName) + "." + *Canon;
  };
  auto Project = [&](const NamedFrameSlot &Slot) -> std::optional<std::string> {
    // A call overlay may only carry the record name, while the PDB type has
    // the actual field list. Prefer the richer field evidence before falling
    // back to a raw byte view.
    if (Slot.Type && Slot.CallType &&
        Slot.Type->FieldDisplayNames.size() >
            Slot.CallType->FieldDisplayNames.size()) {
      if (auto Path = ProjectTy(Slot.Type))
        return Path;
    }
    if (auto Path = ProjectTy(Slot.CallType)) {
      const std::string Base = SlotName.str() + ".";
      if (Slot.Type && Slot.CallType &&
          Slot.Type->SourceName != Slot.CallType->SourceName &&
          llvm::StringRef(*Path).starts_with(Base))
        return "((" + typeToC(Slot.CallType) + " *)&" + SlotName.str() + ")->" +
               Path->substr(Base.size());
      return Path;
    }
    return ProjectTy(Slot.Type);
  };
  std::optional<std::string> Found;
  for (const auto &[Disp, Slot] : FrameSlots) {
    if (Slot.Name != SlotName)
      continue;
    auto Path = Project(Slot);
    if (!Path)
      continue;
    if (Found && *Found != *Path)
      return std::nullopt;
    Found = std::move(Path);
  }
  return Found;
}

std::optional<std::string>
HighCWriter::callOverlayIntegerMemberStore(llvm::StringRef Member,
                                           const HighExpr &Val) const {
  if (Member.empty() || !isIntegerOverlayStore(Val))
    return std::nullopt;
  const auto Dot = Member.rfind('.');
  if (Dot == llvm::StringRef::npos || Dot == 0)
    return std::nullopt;
  const llvm::StringRef Base = Member.take_front(Dot);
  const llvm::StringRef Field = Member.drop_front(Dot + 1);
  if (Base.empty() || Field.empty())
    return std::nullopt;
  for (const auto &[Disp, Slot] : FrameSlots) {
    (void)Disp;
    if (Slot.Name != Base || !Slot.Type || !Slot.CallType)
      continue;
    if (Slot.Type->Kind != NdTypeKind::Struct || Slot.Type->IsEnum)
      continue;
    std::optional<uint64_t> Off;
    for (size_t I = 0; I < Slot.Type->FieldDisplayNames.size() &&
                       I < Slot.Type->FieldDisplayOffsets.size();
         ++I) {
      if (Slot.Type->FieldDisplayNames[I] != Field)
        continue;
      if (Off && *Off != Slot.Type->FieldDisplayOffsets[I])
        return std::nullopt;
      Off = Slot.Type->FieldDisplayOffsets[I];
    }
    if (!Off && Field == "p")
      Off = 8;
    if (!Off)
      continue;
    auto Overlay = Slot.CallType->displayFieldNameAt(*Off);
    if (!Overlay || *Overlay == Field)
      continue;
    if (Slot.Type->SourceName != Slot.CallType->SourceName)
      return "((" + typeToC(Slot.CallType) + " *)&" + Base.str() + ")->" +
             *Overlay;
    return Base.str() + "." + *Overlay;
  }
  return std::nullopt;
}

bool HighCWriter::isIntegerOverlayStore(const HighExpr &Val) const {
  const HighExpr *Inner = peelIntegerViewOps(&Val);
  if (!Inner)
    Inner = &Val;
  if ((Inner->Kind == ExprKind::Var || Inner->Kind == ExprKind::Phi)) {
    const std::string Name = varName(Inner->Var);
    if (auto It = ValueForward.find(Name);
        It != ValueForward.end() && It->second && It->second != Inner)
      return isIntegerOverlayStore(*It->second);
  }
  if (Inner->Kind == ExprKind::Const)
    return false;
  if (Inner->Type && Inner->Type->Kind == NdTypeKind::Ptr)
    return false;
  if (Inner->Kind != ExprKind::Call)
    return false;
  TypeRef Ty = knownCallReturnType(*Inner);
  return Ty && Ty->Kind == NdTypeKind::Int;
}

std::optional<int64_t>
HighCWriter::frameOverlayDisplacement(const HighExpr &Base,
                                      uint64_t Rel) const {
  const auto AddRelativeOffset = [Rel](int64_t Disp) -> std::optional<int64_t> {
    // Rel is unsigned: even an offset above INT64_MAX can fit when the
    // frame displacement is negative. Compare before forming the sum.
    if (Rel > static_cast<uint64_t>(INT64_MAX) - static_cast<uint64_t>(Disp))
      return std::nullopt;
    return static_cast<int64_t>(static_cast<uint64_t>(Disp) + Rel);
  };
  if (const auto Disp = frameDisplacement(Base))
    return AddRelativeOffset(*Disp);
  const HighExpr *Cur = unwrapIntegerView(&Base);
  if (Cur && Cur->Kind == ExprKind::Load && !Cur->Operands.empty() &&
      Cur->Operands[0] && Cur->MemoryOrdering == NdMemoryOrdering::None &&
      Cur->MemoryAddressSpace == NdMemoryAddressSpace::Default)
    if (const auto Disp = frameDisplacement(*Cur->Operands[0]))
      return AddRelativeOffset(*Disp);
  return std::nullopt;
}

TypeRef HighCWriter::frameTypedMemberType(int64_t Disp,
                                          uint16_t AccessSize) const {
  const NamedFrameSlot *Owner = nullptr;
  int64_t OwnerDisp = 0;
  TypeRef Ty;
  for (const auto &[SlotDisp, Slot] : FrameSlots) {
    if (Slot.Name.empty() || SlotDisp > Disp)
      continue;
    const bool Record = canHaveInteriorFields(Slot.Type);
    const bool CallRecord = canHaveInteriorFields(Slot.CallType);
    if (!Record && !CallRecord)
      continue;
    const uint64_t Rel =
        static_cast<uint64_t>(Disp) - static_cast<uint64_t>(SlotDisp);
    if (Dbg) {
      if (Record)
        Dbg->completeType(Slot.Type);
      if (CallRecord)
        Dbg->completeType(Slot.CallType);
    }
    TypeRef FieldTy = interiorFieldType(Slot.Type, Rel, AccessSize);
    if (!FieldTy)
      FieldTy = interiorFieldType(Slot.CallType, Rel, AccessSize);
    if (!FieldTy)
      continue;
    if (Owner && OwnerDisp != SlotDisp)
      return nullptr;
    Owner = &Slot;
    OwnerDisp = SlotDisp;
    Ty = std::move(FieldTy);
  }
  return Ty;
}

// Rebase the captured bits, without reading either source object again.
static std::string recordBaseText(const std::string &Type, std::string Value,
                                  int64_t Offset) {
  if (!Offset)
    return "((" + Type + ")(uintptr_t)(" + Value + "))";
  const uint64_t Magnitude =
      Offset < 0 ? uint64_t(0) - uint64_t(Offset) : uint64_t(Offset);
  return "((" + Type + ")(uintptr_t)((uintptr_t)(" + Value + ")" +
         (Offset < 0 ? " + 0x" : " - 0x") + llvm::utohexstr(Magnitude) + "))";
}

// The result of choosing between two declared record parameters already has
// their pointer type in C. Keep the machine view for computed addresses.
std::optional<std::string>
HighCWriter::recordChoiceText(const HighExpr &Choice, const TypeRef &Pointer) {
  // A view of a zero-extended scalar needs the unsigned source width,
  // then uintptr_t. Do not sign-extend a negative i32 address.
  if (Choice.SourcePointerType && Choice.SourcePointerType == Pointer) {
    const auto *Wide = &Choice;
    if (Wide->Kind == ExprKind::Cast && Wide->Operands.size() == 1)
      Wide = Wide->Operands[0].get();
    if (Wide->Kind == ExprKind::UnaryOp && Wide->Op == NdOp::INT_ZEXT &&
        Wide->Operands.size() == 1 && Wide->Operands[0]->Type &&
        Wide->Operands[0]->Type->Kind == NdTypeKind::Int) {
      const auto &Input = *Wide->Operands[0];
      const auto Unsigned = NdType::makeInt(Input.Type->Size, false);
      auto Text = exprStr(Input);
      const auto Member =
          Input.Kind == ExprKind::Load ? loadedMemberType(Input) : nullptr;
      if (!Member || !sameDeclaredType(Member, Unsigned))
        Text = "(" + typeToC(Unsigned) + ")" + castOperand(Text);
      return "(" + typeToC(Pointer) + ")(uintptr_t)" + castOperand(Text);
    }
  }
  if (Choice.Kind != ExprKind::BinOp || Choice.Op != NdOp::SELECT)
    return std::nullopt;
  const auto *Location = recordPointerLocation(Choice);
  if (!Location || Location->ByteOffset ||
      !sameDeclaredType(Location->Type, Pointer))
    return std::nullopt;
  auto Parameter = [&](const ExprPtr &Arm) -> const HighExpr * {
    const auto *E = unwrapIntegerView(Arm.get());
    if (!E || E->Kind != ExprKind::Var || E->Var.Kind != MedVar::Param ||
        E->Var.SSAVer || ValueForward.count(varName(E->Var)))
      return nullptr;
    const auto Declared = declaredParamType(E->Var);
    if (sameDeclaredType(Declared, Pointer))
      return E;
    return nullptr;
  };
  const auto *Left = Parameter(Choice.Operands[1]);
  const auto *Right = Parameter(Choice.Operands[2]);
  if (!Left || !Right)
    return std::nullopt;
  auto L = addrStr(*Left), R = addrStr(*Right);
  if (!isBarePointerName(*Left, L) || !isBarePointerName(*Right, R))
    return std::nullopt;
  // Reverse the arms of a plain zero test. Keep the operand's actual width
  // and never discard a named comparison or duplicate a condition.
  const HighExpr *Test = Choice.Operands[0].get();
  if (Test->Kind == ExprKind::BinOp && Test->Op == NdOp::INT_EQUAL &&
      Test->Operands.size() == 2 && !comparisonConstant(*Test)) {
    auto A = Test->Operands[0], B = Test->Operands[1];
    if (A && A->Kind == ExprKind::Const)
      std::swap(A, B);
    if (A && A->Kind == ExprKind::Var && A->Type &&
        A->Type->Kind == NdTypeKind::Int && B && B->Kind == ExprKind::Const &&
        B->ConstVal == 0) {
      Test = A.get();
      std::swap(L, R);
    }
  }
  return condStr(*Test) + " ? " + L + " : " + R;
}

std::optional<std::string> HighCWriter::renderMemberAccess(const HighExpr &Addr,
                                                           uint16_t AccessSize,
                                                           NdAccessClass Class,
                                                           bool Store) {
  auto RenderChoice = [&](const HighExpr &Choice,
                          const HighPointerLocation &Location) {
    if (const auto Text = recordChoiceText(Choice, Location.Type))
      return "(" + *Text + ")";
    return recordBaseText(typeToC(Location.Type), exprStr(Choice),
                          Location.ByteOffset);
  };
  return typedMemberAccess(Addr, AccessSize, true, Class, RenderChoice, Store);
}

std::optional<HighCWriter::DeclaredPart>
HighCWriter::declaredElementAt(va_t Address) const {
  const auto *Object = declaredObjectAt(Address);
  if (!Object)
    return std::nullopt;
  DeclaredPart Part{Object->second.Name, Object->second.Type,
                    Address - Object->first};
  while (Part.Type->Kind == NdTypeKind::Array) {
    const TypeRef Element = Part.Type->ElemType;
    if (!Element || !Element->Size ||
        Part.Offset / Element->Size >= Part.Type->ArrayCount)
      return std::nullopt;
    Part.Text += "[" + std::to_string(Part.Offset / Element->Size) + "]";
    Part.Offset %= Element->Size;
    Part.Type = Element;
  }
  return Part;
}

std::optional<HighCWriter::DeclaredPart>
HighCWriter::declaredPartAt(va_t Address, uint16_t AccessSize,
                            bool EnterNestedAtZero, NdAccessClass Class) const {
  auto Part = declaredElementAt(Address);
  return Part ? declaredPartIn(std::move(*Part), AccessSize, EnterNestedAtZero,
                               Class)
              : std::nullopt;
}

std::optional<HighCWriter::DeclaredPart>
HighCWriter::declaredPartIn(DeclaredPart Part, uint16_t AccessSize,
                            bool EnterNestedAtZero, NdAccessClass Class) const {
  const bool Outermost = !AccessSize && !EnterNestedAtZero;
  if (Outermost && !Part.Offset)
    return Part;
  if (Part.Type->Kind == NdTypeKind::Struct && !Part.Type->IsEnum) {
    const TypeRef Record = Part.Type;
    completeDisplayRecord(Dbg, Record);
    const auto Path =
        Record->displayFieldPathAt(Part.Offset, AccessSize, EnterNestedAtZero,
                                   /*ArrayElements=*/true, Class);
    if (!Path || readsWholeRecord(*Record, Part.Offset, AccessSize,
                                  EnterNestedAtZero, Class))
      return std::nullopt;
    const auto Spelled = canonicalizeDisplayPath(*Path);
    Part.Type = Outermost
                    ? memberNamedAt(Record, "x." + *Path, Part.Offset)
                    : Record->displayFieldTypeAt(Part.Offset, AccessSize,
                                                 /*ArrayElements=*/true, Class);
    if (!Spelled || !Part.Type)
      return std::nullopt;
    Part.Text += "." + *Spelled;
    Part.Offset = 0;
    // The address of an array is its first element's: C has no assignment
    // from the one to a pointer to the other.
    while (Outermost && Part.Type->Kind == NdTypeKind::Array) {
      Part.Text += "[0]";
      Part.Type = Part.Type->ElemType;
      if (!Part.Type)
        return std::nullopt;
    }
  } else if (Part.Offset) {
    return std::nullopt;
  }
  // C reads and writes neither an array nor a record as a scalar.
  if (AccessSize &&
      (Part.Type->Size != AccessSize || Part.Type->Kind == NdTypeKind::Array ||
       (Part.Type->Kind == NdTypeKind::Struct && !Part.Type->IsEnum)))
    return std::nullopt;
  return Part;
}

std::optional<HighCWriter::DeclaredPart>
HighCWriter::declaredPartAddress(va_t Address, const TypeRef &Pointee) const {
  auto Part = declaredPartAt(Address, 0, /*EnterNestedAtZero=*/false);
  if (!Part)
    return std::nullopt;
  return partAddress(std::move(*Part), Pointee);
}

HighCWriter::DeclaredPart
HighCWriter::partAddress(DeclaredPart Part, const TypeRef &Pointee) const {
  // Several parts can begin at one address, each inside the one before: the
  // pointer's type says which it points to, else it is the outermost.
  if (Pointee && Pointee->Kind != NdTypeKind::Void) {
    const std::string Wanted = typeToC(Pointee);
    DeclaredPart Inner = Part;
    for (int Depth = 0;
         Inner.Type && Depth <= limits::ir::kNdTypesLayoutDepthLimit; ++Depth) {
      if (typeToC(Inner.Type) == Wanted &&
          Inner.Type->Kind != NdTypeKind::Array) {
        Part = std::move(Inner);
        break;
      }
      if (Inner.Type->Kind == NdTypeKind::Array) {
        Inner.Text += "[0]";
        Inner.Type = Inner.Type->ElemType;
        continue;
      }
      if (Inner.Type->Kind != NdTypeKind::Struct || Inner.Type->IsEnum)
        break;
      completeDisplayRecord(Dbg, Inner.Type);
      const auto Path = Inner.Type->displayFieldPathAt(
          0, 0, /*EnterNestedAtZero=*/false, /*ArrayElements=*/true);
      const auto Spelled = Path ? canonicalizeDisplayPath(*Path) : std::nullopt;
      if (!Spelled)
        break;
      Inner.Type = memberNamedAt(Inner.Type, "x." + *Path, 0);
      Inner.Text += "." + *Spelled;
    }
  }
  Part.Text = "&" + Part.Text;
  Part.Type = NdType::makePtr(Part.Type);
  Part.Type->Size = pointerBytes(Opts.TheArch);
  return Part;
}

std::string HighCWriter::declaredObjectText(const DeclaredPart &Part) {
  llvm::StringRef Text(Part.Text);
  return Text.consume_front("&") && Text.consume_back("[0]") ? Text.str()
                                                             : Part.Text;
}

std::optional<va_t> HighCWriter::declaredObjectAddress(const HighExpr &Addr,
                                                       bool AsValue) const {
  if (!HasDeclaredObjects)
    return std::nullopt;
  std::optional<va_t> Address;
  if (const auto Peeled = typedPointerOffset(Addr);
      Peeled && Peeled->first->Kind == ExprKind::Const) {
    const HighExpr &Base = *Peeled->first;
    // A number the code computes with is no address, whatever lies there.
    if (AsValue && Base.ConstProvenance != ConstantAddressProvenance::Address &&
        Base.ConstProvenance != ConstantAddressProvenance::DataAddress &&
        (Base.ConstProvenance != ConstantAddressProvenance::Unknown ||
         isPlainNumber(Base) || !Base.Type ||
         Base.Type->Size != pointerBytes(Opts.TheArch) ||
         !notesImageObject(Base.ConstVal)))
      return std::nullopt;
    Address = Base.ConstVal + Peeled->second;
  } else if (!AsValue) {
    Address = constAddress(Addr);
  }
  return Address && declaredObjectAt(*Address) ? Address : std::nullopt;
}

std::optional<std::string> HighCWriter::typedMemberAccess(
    const HighExpr &Addr, uint16_t AccessSize, bool EnterNestedAtZero,
    NdAccessClass Class,
    llvm::function_ref<std::string(const HighExpr &,
                                   const HighPointerLocation &)>
        RenderChoice,
    bool Store) const {
  // An object the unit declares is reached by its name.
  if (const auto Address = declaredObjectAddress(
          Addr, /*AsValue=*/!AccessSize && !EnterNestedAtZero)) {
    auto Part = declaredPartAt(*Address, AccessSize, EnterNestedAtZero, Class);
    if (!Part)
      return std::nullopt;
    return std::move(Part->Text);
  }
  // A frame member holding a record's pointer reads as itself, the pointer.
  if (const FrameRecordMember *Member =
          statedFrameRecordMember(Addr, AccessSize))
    return frameMemberName(*Member);
  if (const auto Disp = frameDisplacement(Addr))
    if (auto FrameMember = frameTypedMemberAccess(*Disp, AccessSize))
      return FrameMember;
  const auto Peeled = typedPointerOffset(Addr);
  if (!Peeled)
    return std::nullopt;
  const HighExpr *Base = Peeled->first;
  if (const auto OverlayDisp = frameOverlayDisplacement(*Base, Peeled->second))
    if (auto Overlay = frameTypedMemberAccess(*OverlayDisp, AccessSize))
      return Overlay;
  const TypeRef Record = declaredRecordPointee(*Base);
  if (!Record)
    return std::nullopt;
  if (!definesRecord(Record)) {
    wantRecord(Record);
    return std::nullopt;
  }
  completeDisplayRecord(Dbg, Record);
  const auto Field =
      Record->displayFieldPathAt(Peeled->second, AccessSize, EnterNestedAtZero,
                                 /*ArrayElements=*/true, Class);
  if (!Field || readsWholeRecord(*Record, Peeled->second, AccessSize,
                                 EnterNestedAtZero, Class))
    return std::nullopt;
  auto Path = canonicalizeDisplayPath(*Field);
  if (!Path)
    return std::nullopt;
  auto Access = recordMemberAccess(*Base, *Path, Store);
  if (RenderChoice && Base->Kind == ExprKind::Cast && Base->SourcePointerType)
    Access = RenderChoice(*Base, {Base->SourcePointerType, 0}) + "->" + *Path;
  if (RenderChoice && Base->Kind == ExprKind::BinOp && Base->Op == NdOp::SELECT)
    if (const auto *Location = recordPointerLocation(*Base))
      Access = RenderChoice(*Base, *Location) + "->" + *Path;
  // A local the unit declares a pointer to another record, as Go's itab
  // and its type share an interface's first word, reads this record's
  // member through a pointer to it: its declaration does not have it.  Nor
  // does that of an integer, as a cursor over a list can be of which only
  // some uses tell the record.
  if (Access && (Base->Kind == ExprKind::Var || Base->Kind == ExprKind::Phi)) {
    const std::string Name = copyForwardName(varName(Base->Var));
    const auto Declared = DeclaredCTypes.find(Name);
    if (Declared != DeclaredCTypes.end() && Declared->second &&
        (Declared->second->Kind == NdTypeKind::Int ||
         (Declared->second->Kind == NdTypeKind::Ptr &&
          Declared->second->Pointee &&
          Declared->second->Pointee->Kind == NdTypeKind::Struct &&
          Declared->second->Pointee->SourceName != Record->SourceName)) &&
        llvm::StringRef(*Access).starts_with(Name + "->"))
      Access = "((" + typeToC(NdType::makePtr(Record)) + ")(uintptr_t)" + Name +
               ")" + Access->substr(Name.size());
  }
  // An array read or written whole as one scalar, as Go copies a `sigset`
  // ([2]uint32) in one word: C assigns no array, and an array read as a
  // value is its address.  The access goes through a scalar of its width
  // at the array's place, of the class the access reads.
  if (Access && AccessSize)
    if (const TypeRef FieldTy = Record->displayFieldTypeAt(
            Peeled->second, AccessSize, /*ArrayElements=*/true, Class);
        FieldTy && FieldTy->Kind == NdTypeKind::Array) {
      TypeRef Scalar;
      if (Class == NdAccessClass::Floating)
        Scalar = AccessSize == 4 || AccessSize == 8
                     ? NdType::makeFloat(AccessSize)
                     : nullptr;
      else if (Class == NdAccessClass::Pointer)
        Scalar = Opts.Image && AccessSize == Opts.Image->getPointerSize()
                     ? NdType::makePtr()
                     : nullptr;
      else if (AccessSize <= 8 && llvm::isPowerOf2_32(AccessSize))
        Scalar = NdType::makeInt(AccessSize, false);
      if (!Scalar)
        return std::nullopt;
      return "(*(" + typeToC(NdType::makePtr(Scalar)) + ")&" + *Access + ")";
    }
  return Access;
}

std::optional<std::string>
HighCWriter::recordMemberAccess(const HighExpr &Expression,
                                llvm::StringRef Path, bool Store) const {
  const HighExpr *Base = &Expression;
  std::string BaseName;
  if (Base->Kind == ExprKind::Var || Base->Kind == ExprKind::Phi) {
    const std::string Raw = varName(Base->Var);
    // A forwarded load still names the original member. Its pointer
    // qualifiers belong to that member, not to the temporary register.
    auto MemberText = [&](const auto &Field) {
      if (Store)
        if (auto Type = FieldForwardTypes.find(Field->first);
            Type != FieldForwardTypes.end())
          return writableDisplayBase(Field->second, Type->second);
      return Field->second;
    };
    BaseName = Raw;
    if (auto It = FieldForward.find(Raw); It != FieldForward.end())
      BaseName = MemberText(It);
    else {
      const std::string Cf = copyForwardName(Raw);
      const bool TypedCursor = FieldForwardTypes.count(Raw);
      if (auto It = FieldForward.find(Cf); It != FieldForward.end()) {
        if (!TypedCursor)
          BaseName = MemberText(It);
      } else if (!TypedCursor) {
        BaseName = Cf;
        if (auto It = ValueForward.find(Raw);
            It != ValueForward.end() && It->second &&
            (It->second->Kind == ExprKind::Var ||
             It->second->Kind == ExprKind::Phi)) {
          BaseName = copyForwardName(varName(It->second->Var));
          if (auto Fwd = FieldForward.find(BaseName); Fwd != FieldForward.end())
            BaseName = MemberText(Fwd);
        }
      }
    }
    // A local its call's result names prints by that name, as it does
    // anywhere else (ProjectedResultNames).
    if (auto It = ProjectedResultNames.find(BaseName);
        It != ProjectedResultNames.end())
      BaseName = It->second;
    if (!statedVariableType(Base->Var)) {
      if (const auto *Location = recordPointerLocation(*Base);
          Location && Location->ByteOffset) {
        BaseName = recordBaseText(typeToC(Location->Type), BaseName,
                                  Location->ByteOffset);
      } else if (Location) {
        auto Declared = declaredTypeOf(*Base, BaseName);
        if (!Declared)
          for (const auto &Name : {Raw, copyForwardName(Raw)})
            if (const auto Field = FieldForwardTypes.find(Name);
                Field != FieldForwardTypes.end()) {
              Declared = Field->second;
              break;
            }
        if (!Declared && BaseName != Raw)
          Declared = declaredTypeNamed(BaseName);
        // The declaration propagated to this use needs no cast, whether or
        // not both read the same graph of its type.
        if (!Declared || Declared->Kind != NdTypeKind::Ptr ||
            !sameDeclaredType(Declared, Location->Type))
          BaseName = recordBaseText(typeToC(Location->Type), BaseName, 0);
      }
    }
  } else if (Base->Kind == ExprKind::Load && !Base->Operands.empty() &&
             Base->Operands[0]) {
    if (globalPointerType(*Base))
      if (const auto Address = constAddress(*Base->Operands[0]))
        if (auto Object = imageObjectName(*Address)) {
          BaseName = *Object;
          if (!printedPointerType(*Base))
            BaseName = "((" + typeToC(globalPointerType(*Base)) +
                       ")(uintptr_t)(" + BaseName + "))";
        }
    if (BaseName.empty()) {
      auto Inner = loadedMemberAccess(*Base);
      if (!Inner)
        return std::nullopt;
      BaseName = std::move(*Inner);
      if (Store)
        BaseName = writableDisplayBase(std::move(BaseName),
                                       typedMemberType(*Base->Operands[0]));
    }
  } else
    return std::nullopt;
  if (BaseName.empty())
    return std::nullopt;
  if (Base->Type && Base->Type->Kind == NdTypeKind::Struct)
    return BaseName + "." + Path.str();
  return BaseName + "->" + Path.str();
}

std::optional<std::string>
HighCWriter::bitFieldUpdate(const HighExpr &Address,
                            const HighExpr &Value) const {
  if (!Value.Type || Value.Type->Kind != NdTypeKind::Int || !Value.Type->Size ||
      Value.Type->Size > 8 || !archLittleEndian(Opts.TheArch))
    return std::nullopt;
  const unsigned Bytes = Value.Type->Size;
  // Integer conversions preserve the low bits being stored, provided none
  // of their intermediate values narrows below the memory access's width.
  const auto LowBits = [Bytes](const HighExpr *E) {
    while (E && E->Type && E->Type->Kind == NdTypeKind::Int &&
           E->Type->Size >= Bytes &&
           (E->Kind == ExprKind::Cast || E->Kind == ExprKind::BitCast) &&
           E->Operands.size() == 1 && E->Operands[0] && E->Operands[0]->Type &&
           E->Operands[0]->Type->Kind == NdTypeKind::Int &&
           E->Operands[0]->Type->Size >= Bytes)
      E = E->Operands[0].get();
    return E;
  };
  const HighExpr *Operation = LowBits(&Value);
  if (!Operation || Operation->Kind != ExprKind::BinOp ||
      (Operation->Op != NdOp::INT_OR && Operation->Op != NdOp::INT_AND) ||
      Operation->Operands.size() != 2)
    return std::nullopt;
  const HighExpr *Read = LowBits(Operation->Operands[0].get());
  const HighExpr *Constant = LowBits(Operation->Operands[1].get());
  if (Read && Read->Kind == ExprKind::Const)
    std::swap(Read, Constant);
  if (!Constant || Constant->Kind != ExprKind::Const || !Read ||
      Read->Kind != ExprKind::Load || !Read->Type ||
      Read->Type->Size != Bytes ||
      Read->MemoryOrdering != NdMemoryOrdering::None ||
      Read->MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      Read->Operands.size() != 1 || !Read->Operands[0] ||
      !Read->Operands[0]->structuralEq(Address))
    return std::nullopt;
  const uint64_t FullMask =
      Bytes == 8 ? UINT64_MAX : (uint64_t(1) << (Bytes * 8)) - 1;
  const bool Set = Operation->Op == NdOp::INT_OR;
  const uint64_t Mask =
      (Set ? Constant->ConstVal : ~Constant->ConstVal) & FullMask;
  if (!llvm::isShiftedMask_64(Mask))
    return std::nullopt;
  const unsigned Shift = llvm::countr_zero(Mask);
  const auto Member = bitFieldAccess(Address, Bytes, Shift,
                                     llvm::popcount(Mask), /*Store=*/true);
  if (!Member)
    return std::nullopt;
  return *Member + " = " + std::to_string(Set ? Mask >> Shift : 0);
}

std::optional<std::string>
HighCWriter::bitFieldAccess(const HighExpr &Address, unsigned Bytes,
                            unsigned First, unsigned Count, bool Store) const {
  if (!archLittleEndian(Opts.TheArch) || !Count || First + Count > Bytes * 8)
    return std::nullopt;
  if (const auto At = declaredObjectAddress(Address, /*AsValue=*/false)) {
    const auto Part = declaredElementAt(*At);
    if (!Part || Part->Type->Kind != NdTypeKind::Struct || Part->Type->IsEnum ||
        Bytes > Part->Type->Size - Part->Offset)
      return std::nullopt;
    completeDisplayRecord(Dbg, Part->Type);
    const auto Field =
        Part->Type->displayBitFieldPathAt(Part->Offset * 8 + First, Count);
    const auto Path = Field ? canonicalizeDisplayPath(*Field) : std::nullopt;
    if (!Path)
      return std::nullopt;
    return Part->Text + "." + *Path;
  }
  const auto Peeled = typedPointerOffset(Address);
  if (!Peeled)
    return std::nullopt;
  const TypeRef Record = declaredRecordPointee(*Peeled->first);
  if (!Record || !definesRecord(Record)) {
    if (Record)
      wantRecord(Record);
    return std::nullopt;
  }
  completeDisplayRecord(Dbg, Record);
  const unsigned RecordBytes =
      Record->FieldDisplaySize ? Record->FieldDisplaySize : Record->Size;
  if (Peeled->second >= RecordBytes || Bytes > RecordBytes - Peeled->second)
    return std::nullopt;
  const auto Field = Record->displayBitFieldPathAt(
      uint64_t(Peeled->second) * 8 + First, Count);
  const auto Path = Field ? canonicalizeDisplayPath(*Field) : std::nullopt;
  if (!Path)
    return std::nullopt;
  return recordMemberAccess(*Peeled->first, *Path, Store);
}

std::optional<std::string>
HighCWriter::typedMemberAddress(const HighExpr &Addr) const {
  return typedMemberAccess(Addr, 0, false);
}

std::optional<std::string>
HighCWriter::loadedMemberAccess(const HighExpr &Load) const {
  if (Load.Operands.empty() || !Load.Operands[0])
    return std::nullopt;
  const HighExpr &Addr = *Load.Operands[0];
  const uint16_t Size = Load.Type ? Load.Type->Size : 0;
  if (auto Member = typedMemberAccess(Addr, Size, /*EnterNestedAtZero=*/true,
                                      accessClassOf(&Load)))
    return Member;
  // Another member that starts there holds the value only where it is as wide
  // as the load: a compiler copies two floats as one word, and the first of
  // them is half of it. Nor is a record or an array that no scalar of the
  // load's width reads the value: C reads no array as one, and an array read
  // is its address.
  const TypeRef Type = typedMemberType(Addr);
  if (!Type || (Size && Type->Size != Size) ||
      (Type->Kind == NdTypeKind::Struct && !Type->IsEnum) ||
      Type->Kind == NdTypeKind::Array)
    return std::nullopt;
  return typedMemberAccess(Addr);
}

std::optional<std::string>
HighCWriter::widerMemberRead(const HighExpr &Load) const {
  if (!archLittleEndian(Opts.TheArch) || !isPlainInteger(Load.Type) ||
      Load.Operands.empty() || !Load.Operands[0])
    return std::nullopt;
  const TypeRef Member = typedMemberType(*Load.Operands[0]);
  if (!isPlainInteger(Member) || Member->Size <= Load.Type->Size)
    return std::nullopt;
  return typedMemberAccess(*Load.Operands[0]);
}

bool HighCWriter::readsAsDeclared(const HighExpr &Value, const HighExpr &Read,
                                  const TypeRef &Member) {
  llvm::SmallVector<const HighExpr *, 8> Views;
  for (const HighExpr *E = &Value; E != &Read; E = E->Operands[0].get()) {
    if (Views.size() >= limits::kMaxIntegerViewUnwrapDepth ||
        E->Operands.empty() || !E->Operands[0])
      return false;
    Views.push_back(E);
  }
  const bool Integer = Member && Member->Kind == NdTypeKind::Int;
  // The bits of a floating member print as an unsigned integer
  // (reinterpretedBits), and the high bytes of a zero extension are zero
  // under either further one.
  const bool Unsigned =
      Integer ? !Member->IsSigned : Member && Member->Kind == NdTypeKind::Float;
  bool Widened =
      Member && Member->Size && Read.Type && Member->Size < Read.Type->Size;
  for (const HighExpr *View : llvm::reverse(Views)) {
    const TypeRef &From = View->Operands[0]->Type;
    const TypeRef &To = View->Kind == ExprKind::Cast && View->CastTo
                            ? View->CastTo
                            : View->Type;
    if (!To || !To->Size || !From || !From->Size || To->Size < From->Size)
      return false;
    if (To->Size == From->Size)
      continue;
    const bool ZeroExtends = View->Kind == ExprKind::UnaryOp
                                 ? View->Op != NdOp::INT_SEXT
                                 : !From->IsSigned;
    if (Unsigned ? !ZeroExtends && !Widened : !Integer || ZeroExtends)
      return false;
    Widened = true;
  }
  return true;
}

std::optional<std::string>
HighCWriter::floatAlternative(const HighExpr &Addr, const NdType &Float) const {
  if (Float.Kind != NdTypeKind::Float || !Float.Size)
    return std::nullopt;
  const auto Member =
      typedMemberAccess(Addr, Float.Size,
                        /*EnterNestedAtZero=*/true, NdAccessClass::Floating);
  const TypeRef Type =
      Member ? typedMemberType(Addr, Float.Size, NdAccessClass::Floating)
             : nullptr;
  if (!Type || Type->Kind != NdTypeKind::Float || Type->Size != Float.Size)
    return std::nullopt;
  return Member;
}

TypeRef HighCWriter::loadedMemberType(const HighExpr &Load) const {
  if (Load.Operands.empty() || !Load.Operands[0])
    return nullptr;
  const HighExpr &Addr = *Load.Operands[0];
  const uint16_t Size = Load.Type ? Load.Type->Size : 0;
  if (typedMemberAccess(Addr, Size, /*EnterNestedAtZero=*/true,
                        accessClassOf(&Load)))
    return typedMemberType(Addr, Size, accessClassOf(&Load));
  const TypeRef Type = typedMemberType(Addr);
  return Type && Size && Type->Size != Size ? nullptr : Type;
}

TypeRef HighCWriter::memberNamedAt(const TypeRef &Record, llvm::StringRef Text,
                                   uint64_t Offset) const {
  // The member \p Path names from the record on, by the names its
  // declaration and those of the records in it give.
  const auto follow = [&](llvm::StringRef Path) -> TypeRef {
    TypeRef Type = Record;
    uint64_t At = 0;
    while (!Path.empty()) {
      const auto [Step, Rest] = Path.split('.');
      const llvm::StringRef Name =
          Step.take_until([](char C) { return C == '['; });
      if (Dbg)
        Dbg->completeType(Type);
      if (!Type || Type->Kind != NdTypeKind::Struct || Type->IsEnum ||
          Type->FieldDisplayNames.size() != Type->FieldDisplayOffsets.size() ||
          Type->FieldDisplayTypes.size() != Type->FieldDisplayOffsets.size())
        return nullptr;
      const auto Found = llvm::find(Type->FieldDisplayNames, Name);
      if (Found == Type->FieldDisplayNames.end())
        return nullptr;
      const size_t Index = Found - Type->FieldDisplayNames.begin();
      At += Type->FieldDisplayOffsets[Index];
      Type = Type->FieldDisplayTypes[Index];
      for (llvm::StringRef Elements = Step.drop_front(Name.size());
           !Elements.empty();) {
        uint64_t Element = 0;
        if (!Elements.consume_front("[") ||
            Elements.consumeInteger(10, Element) ||
            !Elements.consume_front("]") || !Type ||
            Type->Kind != NdTypeKind::Array || !Type->ElemType)
          return nullptr;
        Type = Type->ElemType;
        At += Element * Type->Size;
      }
      Path = Rest;
    }
    return At == Offset ? Type : nullptr;
  };
  // The path begins after the pointer, or after the name of the object, which
  // may be a member of the frame's record itself.
  if (const size_t Arrow = Text.rfind("->"); Arrow != llvm::StringRef::npos)
    return follow(Text.drop_front(Arrow + 2));
  while (Text.contains('.')) {
    Text = Text.split('.').second;
    if (TypeRef Member = follow(Text))
      return Member;
  }
  return nullptr;
}

TypeRef HighCWriter::typedMemberType(const HighExpr &Addr, uint16_t AccessSize,
                                     NdAccessClass Class) const {
  if (const auto Address = declaredObjectAddress(Addr, /*AsValue=*/false)) {
    const auto Part = declaredPartAt(*Address, AccessSize,
                                     /*EnterNestedAtZero=*/true, Class);
    return Part ? Part->Type : nullptr;
  }
  if (const FrameRecordMember *Member =
          statedFrameRecordMember(Addr, AccessSize))
    return Member->Type;
  if (const auto Disp = frameDisplacement(Addr))
    if (TypeRef FrameTy = frameTypedMemberType(*Disp, AccessSize))
      return FrameTy;
  const auto Peeled = typedPointerOffset(Addr);
  if (!Peeled)
    return nullptr;
  if (const auto OverlayDisp =
          frameOverlayDisplacement(*Peeled->first, Peeled->second))
    if (TypeRef OverlayTy = frameTypedMemberType(*OverlayDisp, AccessSize))
      return OverlayTy;
  const TypeRef Record = declaredRecordPointee(*Peeled->first);
  if (!Record)
    return nullptr;
  if (!definesRecord(Record)) {
    wantRecord(Record);
    return nullptr;
  }
  completeDisplayRecord(Dbg, Record);
  if (readsWholeRecord(*Record, Peeled->second, AccessSize, true, Class))
    return nullptr;
  return Record->displayFieldTypeAt(Peeled->second, AccessSize,
                                    /*ArrayElements=*/true, Class);
}

TypeRef HighCWriter::typedSlotFunction(const HighExpr &Callee) const {
  const uint16_t PtrSize = getTargetRegInfo(Opts.TheArch).PointerSize;
  const HighExpr *Slot = peelIntegerViewOps(&Callee);
  if (!Slot || Slot->Kind != ExprKind::Load || Slot->Operands.empty() ||
      !Slot->Operands[0])
    return nullptr;
  const HighExpr *SlotAddr = peelIntegerViewOps(Slot->Operands[0].get());
  if (!SlotAddr || !typedMemberAccess(*SlotAddr, PtrSize))
    return nullptr;
  const TypeRef Member = typedMemberType(*SlotAddr, PtrSize);
  if (!Member || Member->Kind != NdTypeKind::Ptr || !Member->Pointee ||
      Member->Pointee->Kind != NdTypeKind::Func)
    return nullptr;
  return passesParametersInTurn(*Member->Pointee, PtrSize) ? Member->Pointee
                                                           : nullptr;
}

void HighCWriter::collectEntryVectorSpills(const HighFunc &Func) {
  EntryVectorSpills.clear();
  if (Opts.TheArch != Arch::AArch64)
    return;
  const auto Mark = [&](const HighExpr *Value) {
    const HighExpr *Inner = unwrapIntegerView(Value);
    if (!Inner ||
        (Inner->Kind != ExprKind::Var && Inner->Kind != ExprKind::Phi))
      return;
    if (Inner->Var.Kind != MedVar::Reg || Inner->Var.Size != 16)
      return;
    EntryVectorSpills.insert(Inner);
  };
  const auto Walk = [&](auto &&Self, const HighExpr *E) -> void {
    if (!E)
      return;
    if (E->Kind == ExprKind::Store && E->Operands.size() >= 2)
      Mark(E->Operands[1].get());
    // A store intrinsic's data register is a spill, same as STR/STP.
    if (E->Kind == ExprKind::Call &&
        (isAArch64AddressMemoryIntrinsic(E->IntrinsicId) ||
         isAArch64WritebackMemoryIntrinsic(E->IntrinsicId)))
      for (const auto &Op : E->Operands)
        Mark(Op.get());
    E->forEachChildExpr([&](const ExprPtr &Child) { Self(Self, Child.get()); });
  };
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (S.Kind == StmtKind::Store)
      Mark(S.StoreVal.get());
    forEachExprAndFilter(S, [&](const ExprPtr &E) { Walk(Walk, E.get()); });
  });
}

std::string HighCWriter::entryQRegisterText(const MedVar &V) const {
  if (Opts.TheArch != Arch::AArch64 || V.Kind != MedVar::Reg || V.SSAVer != 0 ||
      V.RenameTag >= 0 || V.Size != 16)
    return {};
  const std::string Name = rawVarName(V);
  if (Name.empty() || isEmittedParamName(Name) || AssignedNames.count(Name))
    return {};
  const auto &TRI = getTargetRegInfo(Arch::AArch64);
  if (!TRI.GetRegName)
    return {};
  // GetRegName reuses one buffer. Copy it before any other call.
  const std::string Reg(TRI.GetRegName(V.RegOff, V.Size));
  if (Reg.size() < 2 || Reg.front() != 'Q' ||
      !llvm::all_of(llvm::StringRef(Reg).drop_front(),
                    [](char Ch) { return Ch >= '0' && Ch <= '9'; }))
    return {};
  return "({ unsigned __int128 __vq; __asm__ volatile(\"mov %0.16b, v" +
         Reg.substr(1) + ".16b\" : \"=w\"(__vq)); __vq; })";
}

std::string HighCWriter::provedEntryOperandText(const HighExpr &Call,
                                                size_t Index,
                                                const HighExpr &Operand) const {
  if (Opts.TheArch != Arch::AArch64 || Call.IntrinsicId == Intrinsic::None)
    return {};
  // A base, a writeback address, or an authenticated load is an address.
  // The register at that use stays unknown.
  if (isAArch64AddressMemoryIntrinsic(Call.IntrinsicId) ||
      isAArch64WritebackMemoryIntrinsic(Call.IntrinsicId) ||
      isAArch64PAuthLoadIntrinsic(Call.IntrinsicId))
    return {};
  const HighExpr *Inner = unwrapIntegerView(&Operand);
  if (!Inner || Inner->Kind != ExprKind::Var)
    return {};
  const MedVar &V = Inner->Var;
  if (V.Kind != MedVar::Reg || V.SSAVer != 0 || V.RenameTag >= 0)
    return {};
  const std::string Name = rawVarName(V);
  if (Name.empty() || isEmittedParamName(Name) || AssignedNames.count(Name))
    return {};
  const auto &TRI = getTargetRegInfo(Arch::AArch64);
  if (!TRI.GetRegName)
    return {};
  // GetRegName reuses one buffer. Copy it before any other call.
  const std::string Reg(TRI.GetRegName(V.RegOff, V.Size));
  if (std::string Vector = entryQRegisterText(V); !Vector.empty())
    return Vector;
  const auto Digits = [](llvm::StringRef Text) {
    return Text.size() > 1 && llvm::all_of(Text.drop_front(), [](char Ch) {
             return Ch >= '0' && Ch <= '9';
           });
  };
  const bool Modifier = [&] {
    if (const auto Operation = aarch64PAuthOperation(Call.IntrinsicId))
      return !Operation->Strip && Index == 1;
    if (aarch64PAuthExtendedOperation(Call.IntrinsicId))
      return Index == 1 || Index == 2;
    if (Call.IntrinsicId == Intrinsic::A64_Pacga)
      return Index == 1;
    return Call.IntrinsicId == Intrinsic::A64_AuthBranch && Index == 2;
  }();
  // SP, the link register, and the platform register already have names.
  if (!Modifier || V.Size != TRI.PointerSize || !Digits(Reg) ||
      Reg.front() != 'X' || TRI.isStackPointer(V.RegOff) ||
      TRI.isLinkRegister(V.RegOff) || TRI.isPlatformRegister(V.RegOff))
    return {};
  return "({ uint64_t __entry; __asm__ volatile(\"mov %0, " +
         llvm::StringRef(Reg).lower() + "\" : \"=r\"(__entry)); __entry; })";
}

std::string HighCWriter::unknownValueText(const HighExpr &E,
                                          llvm::StringRef Kind) {
  const llvm::StringRef Reason = Kind == "register"
                                     ? "incoming register has no definition"
                                     : "no recovered semantics";
  const std::string Comment = failClosedComment(Reason, EmittingAddr);
  // A record's unknown value is a value of the record, as its members are
  // read from it (`.field_0`): an int would have none.
  if (E.Type && E.Type->Kind == NdTypeKind::Struct && !E.Type->IsEnum &&
      hasCValueLayout(E.Type))
    return "(__builtin_trap(), (" + typeToC(E.Type) + "){0} " + Comment + ")";
  const std::string Text = "(__builtin_trap(), 0 " + Comment + ")";
  if (E.Type && E.Type->Kind == NdTypeKind::Ptr)
    return "(" + typeToC(E.Type) + ")(uintptr_t)" + Text;
  return Text;
}

bool HighCWriter::isCallerFrameEntry(const HighExpr &E) const {
  const auto &TRI = getTargetRegInfo(Opts.TheArch);
  return E.Kind == ExprKind::Var && E.Var.Kind == MedVar::Reg &&
         E.Var.SSAVer == 0 && E.Var.RenameTag < 0 &&
         E.Var.Size == TRI.PointerSize && TRI.FramePointer &&
         TRI.isFramePointer(E.Var.RegOff) &&
         (CapturedCallerFrame || SavesCallerFrame ||
          (Opts.TheArch == Arch::X86 && Opts.Format == BinaryFormat::COFF) ||
          (Opts.TheArch == Arch::X64 &&
           CapturedEntryRegisters.count(E.Var.RegOff)));
}

bool HighCWriter::isPlatformRegisterEntry(const HighExpr &E) const {
  const auto &TRI = getTargetRegInfo(Opts.TheArch);
  return E.Kind == ExprKind::Var && E.Var.Kind == MedVar::Reg &&
         E.Var.SSAVer == 0 && E.Var.RenameTag < 0 &&
         llvm::isPowerOf2_32(E.Var.Size) && E.Var.Size <= TRI.PointerSize &&
         TRI.isPlatformRegister(E.Var.RegOff, Opts.Format);
}

std::string HighCWriter::unknownVarUse(const HighExpr &E,
                                       const std::string &Name,
                                       const std::string &RawName,
                                       unsigned Bytes) {
  // A field a thunk's call reads in place of an operand holds a value.
  if (!SubstitutedVarNames.empty() && E.Kind == ExprKind::Var &&
      E.Var.Kind == MedVar::Temp && SubstitutedVarNames.count(E.Var.Id))
    return {};
  if (!ReadingDeferredPayload)
    if (auto Flag = DeferredUnknownFlags.find(Name);
        Flag != DeferredUnknownFlags.end()) {
      // A cleared flag makes this observation a trap. Even mentioning
      // the uninitialized payload in an untaken arm can mislead a C
      // reader when the only assignment was on a terminating path.
      if (const auto It = DeferredFlagConstants.find(Flag->second);
          It != DeferredFlagConstants.end())
        return It->second ? Name : unknownValueText(E, "value");
      if (deferredValueAvailable(Name))
        return Name;
      const auto Declared = DeclaredCTypes.find(Name);
      const TypeRef Carrier =
          Declared == DeclaredCTypes.end() ? nullptr : Declared->second;
      const auto Guarded = [&](const std::string &Held) {
        return "(" + deferredReadTest(Name, Bytes) + " ? " + Held + " : " +
               unknownValueText(E, "value") + ")";
      };
      // One that is declared a pointer gives its address where an integer is
      // read, and an integer one the pointer it is where that is read: both
      // arms of the test have one type.
      if (Carrier && Carrier->Kind == NdTypeKind::Ptr &&
          isPlainInteger(E.Type)) {
        std::string Address = Guarded("(uintptr_t)" + Name);
        return getTargetRegInfo(Opts.TheArch).PointerSize == sizeof(uint64_t)
                   ? typedText(E, std::move(Address), sizeof(uint64_t),
                               /*Signed=*/false)
                   : Address;
      }
      if (isPlainInteger(Carrier) && E.Type && E.Type->Kind == NdTypeKind::Ptr)
        return Guarded("(" + typeToC(E.Type) + ")(uintptr_t)" + Name);
      // A carrier that is declared as the number it holds gives its bits.
      return Guarded(reinterpretedBits(E.Type, Carrier, Name).value_or(Name));
    }
  // Definitions consisting only of unknown values are omitted from C.
  // Their observable uses must still fail, including renamed SSA temps.
  if (UnknownOnlyNames.count(Name))
    return unknownValueText(E, "value");
  // An unassigned architectural register or flag can be a genuine unknown
  // live-in. Keep the failure at the point of use instead of emitting an
  // undeclared name or inventing zero.
  if ((E.Var.Kind == MedVar::Reg || E.Var.Kind == MedVar::Flag) &&
      E.Var.SSAVer == 0 && Name == RawName && !AssignedNames.count(RawName) &&
      !isEmittedParamName(RawName) &&
      !(CurrentFunc &&
        isSyntheticEntryStackPointer(E.Var, *CurrentFunc, Opts.TheArch))) {
    const auto &TRI = getTargetRegInfo(Opts.TheArch);
    // The link register's full entry value is the return address, as the
    // LLVM route reads it: AArch64 x30 and ARM LR alike (x86 has none).
    if (E.Var.Kind == MedVar::Reg && TRI.isLinkRegister(E.Var.RegOff) &&
        E.Var.Size == TRI.addressRegisterBytes())
      return hasMIPS32BitAddressIn64BitGPR(Opts.TheArch)
                 ? "(int64_t)(intptr_t)__builtin_return_address(0)"
                 : "(uintptr_t)__builtin_return_address(0)";
    // An x86 C++ frame's unwind action runs with the frame pointer of the
    // parent invocation whose state it unwinds, which the runtime sets.
    if (isX86UnwindActionFrameEntry(E))
      return typedText(E, registrationEntryExpression(E), E.Var.Size,
                       /*Signed=*/false);
    // Read the full entry value and project low register views from its bits.
    if (isPlatformRegisterEntry(E)) {
      std::string Read = Opts.Format == BinaryFormat::COFF
                             ? "__getReg(18)"
                             : "({ uint64_t __platform; __asm__ volatile("
                               "\"mov %0, x18\" : \"=r\"(__platform)); "
                               "__platform; })";
      if (E.Var.Size < TRI.PointerSize)
        Read = "(uint" + std::to_string(E.Var.Size * 8) + "_t)" + Read;
      return typedText(E, std::move(Read), E.Var.Size, /*Signed=*/false);
    }
    // The frame pointer a function was entered with is its caller's frame.
    // The prologue the compiler gives a function that asks for it saves
    // that register, and __builtin_frame_address(1) reads the saved value
    // back, whatever the caller keeps in the register.
    if (isCallerFrameEntry(E))
      return "(uintptr_t)__builtin_frame_address(1)";
    // A context save stores the entry register and does not use it as a
    // value. The stored bits are that register, same as x18 above.
    if (E.Var.Kind == MedVar::Reg &&
        CapturedEntryRegisters.count(E.Var.RegOff) && TRI.GetRegName) {
      if (HasInterruptedEntry)
        return x64InterruptedValue(E.Var.RegOff);
      const std::string Reg(TRI.GetRegName(E.Var.RegOff, E.Var.Size));
      if (Opts.TheArch == Arch::X64) {
        if (std::string Read = x64MachineRegisterText(E.Var); !Read.empty())
          return Read;
      } else if (!Reg.empty() && Reg.front() == 'X') {
        return "({ uint64_t __entry; __asm__ volatile(\"mov %0, " +
               llvm::StringRef(Reg).lower() +
               "\" : \"=r\"(__entry)); __entry; })";
      } else if (std::string Read = aarch64MachineVectorText(E);
                 !Read.empty()) {
        return Read;
      }
    }
    // EOR and the other data uses read the same incoming Q that AESE does.
    // The node recorded for a store is the spill and stays a trap.
    if (E.Var.Kind == MedVar::Reg && !EntryVectorSpills.count(&E))
      if (std::string Vector = entryQRegisterText(E.Var); !Vector.empty())
        return Vector;
    if (x87HelperFor(E) == X87CHelper::ControlWord)
      return useX87Helper(X87CHelper::ControlWord) + "()";
    return unknownValueText(E, "register");
  }
  // A temporary no statement assigns is unknown as well: the bytes of an
  // incoming register a partial write keeps, where the register is no
  // parameter (i386 `mov dl, 8; mov [esp + 44], edx`).  Nothing declares its
  // name. A specialized entry can also leave a numbered use in a
  // retained arm whose definition folded away with the original branch.
  // Keep the diagnostic at that use; never add an uninitialized local.
  if (E.Kind == ExprKind::Var && E.Var.Kind == MedVar::Temp &&
      Name == RawName && !AssignedNames.count(RawName) &&
      !isEmittedParamName(RawName) &&
      (E.Var.SSAVer == 0 ||
       (!DeclaredCNames.count(Name) && !namedFrameSlot(E))))
    return unknownValueText(E, "value");
  return {};
}

std::string HighCWriter::pointerObjectStr(const HighExpr &E) {
  const HighExpr *Inner = peelIntegerViewOps(&E);
  if (!Inner)
    Inner = &E;
  // The pointer E's value is: a load of a member prints as the member, and
  // the address of one as its address.  The member at E itself would be
  // what E points to, a load more: `t->boot` for the address `t + 0x48`
  // whose load the call reads.
  const bool Loaded =
      Inner->Kind == ExprKind::Load && !Inner->Operands.empty() &&
      Inner->Operands[0] && Inner->MemoryOrdering == NdMemoryOrdering::None &&
      Inner->MemoryAddressSpace == NdMemoryAddressSpace::Default;
  if (Loaded)
    if (auto Member = loadedMemberAccess(*Inner))
      return *Member;
  if (!Loaded && Inner->Kind != ExprKind::Var && Inner->Kind != ExprKind::Phi &&
      Inner->Kind != ExprKind::Const)
    if (auto Member = typedMemberAccess(*Inner))
      return "&" + *Member;
  if (Inner->Kind == ExprKind::Var || Inner->Kind == ExprKind::Phi) {
    // A variable that names a place is the place, as exprStr prints it.
    if (auto Place = placeVarText(*Inner, 16))
      return *Place;
    const std::string Name = copyForwardName(varName(Inner->Var));
    if (auto It = FieldForward.find(Name); It != FieldForward.end())
      return It->second;
    if (auto Printed = printedForwardedVar(Name, 16);
        !Printed.empty() && Printed != Name)
      return Printed;
    // An unknown value fails at this use too, instead of printing a name
    // nothing declares.
    if (std::string Unknown = unknownVarUse(*Inner, Name, varName(Inner->Var));
        !Unknown.empty())
      return Unknown;
    if (auto Slot = frameSlotVarText(*Inner))
      return *Slot;
    return Name;
  }
  return exprStr(*Inner);
}

TypeRef HighCWriter::indirectCallFunctionType(const HighExpr &Call) const {
  if (!Call.IsIndirectCall || !Call.IndirectTarget ||
      Call.IntrinsicId != Intrinsic::None)
    return nullptr;
  const auto Callee = debugCallee(Call);
  if (!Callee) {
    // A bound scalar prototype also owns the indirect call cast. In
    // particular an i386 IRQ descriptor arrives in EAX, not on the stack.
    // A verified variadic callback needs its ellipsis even when the
    // argument words are all integers (i386 switches to stack passing).
    if (Call.SourceCalleeType && Call.SourceCalleeType->RetType &&
        (Call.SourceCalleeType->RetType->Kind == NdTypeKind::Void ||
         Call.SourceCalleeType->RetType->Kind == NdTypeKind::Int) &&
        (Call.SourceCalleeType->FunctionVariadic
             ? !Call.SourceCalleeType->ParamTypes.empty() &&
                   Call.SourceCalleeType->ParamTypes.size() <=
                       Call.Operands.size()
             : Call.SourceCalleeType->ParamTypes.size() ==
                   Call.Operands.size()) &&
        hasCSpelling(NdType::makePtr(Call.SourceCalleeType)))
      return Call.SourceCalleeType;
    // A member's declared function type already owns its named arguments.
    // Keep its ellipsis in the callee cast as well: an unprototyped call can
    // place the unnamed values differently, as on Darwin AArch64.
    const TypeRef Function = typedSlotFunction(*Call.IndirectTarget);
    if (Function && Function->FunctionVariadic) {
      // The member's display return type does not replace the call's
      // recovered result carrier. Use the same result as the untyped cast.
      const TypeRef Result = callResultType(Call);
      const auto Prototype = NdType::makeFunc(
          Result      ? Result
          : Call.Type ? Call.Type
                      : NdType::makeVoid(),
          Function->ParamTypes, Function->FunctionConvention, true);
      if (hasCSpelling(NdType::makePtr(Prototype)))
        return Prototype;
    }
    return nullptr;
  }
  if (Callee->IsVariadic && statedCallSite(Call))
    return scalarCalleeFunctionType(*Callee);
  return checkedCalleeFunctionType(Call, *Callee);
}

TypeRef
HighCWriter::checkedCalleeFunctionType(const HighExpr &Call,
                                       const FunctionSym &Callee) const {
  // The checked record adapter reassembles flat machine operands into source
  // parameters and unpacks its source result. A captured target must use that
  // same signature, including when an HFA occupies several machine operands.
  if (!calledDefinition(Call) && Call.FloatingCallSignature) {
    auto Floating =
        libc::floatingCallArguments(Callee, Opts.TheArch, Opts.Format, Dbg);
    // An occurrence-bound scalar descriptor also authenticates a local
    // declaration. Reclassify its complete signature through the same ABI
    // owner; debug spelling alone must not authorize a typed callback.
    if (!Floating && Callee.PlatformConvention && !Callee.IsVariadic &&
        Callee.ParamEntryLocations.empty() &&
        Callee.CallConv != DebugCallConv::Fastcall &&
        Callee.CallConv != DebugCallConv::Thiscall &&
        Call.FloatingCallSignature->ParameterElements.empty() &&
        !Call.FloatingCallSignature->ReturnElements) {
      std::vector<TypeRef> Parameters;
      for (const auto &[Name, Type] : Callee.Params)
        Parameters.push_back(Type);
      Floating = floatingCallArguments(Opts.TheArch, Opts.Format,
                                       Callee.ReturnType, Parameters);
    }
    const auto Record = libc::recordCallArguments(
        Callee, Opts.TheArch, Opts.Format, Opts.libcVariant());
    if (Floating && *Floating == *Call.FloatingCallSignature &&
        (Record ? Record->Positions : Callee.Params.size()) ==
            Call.Operands.size()) {
      const auto Types =
          floatingCallTypes(Opts.TheArch, Opts.Format, *Floating);
      if (!Types)
        throw std::runtime_error(
            "A record callback lost its checked source layout");
      const auto SourceType = [&](const TypeRef &Type, const TypeRef &Layout) {
        if (Type->Kind != NdTypeKind::Struct || Type->IsEnum)
          return Type;
        // Header records carry classified scalar leaves, not the natural
        // field layout a C callback declarator validates. Reuse the checked
        // descriptor's complete HFA layout and the header's owned spelling.
        auto Named = std::make_shared<NdType>(*Layout);
        Named->SourceName = c_detail::recordCallType(Type, Opts);
        return Named;
      };
      std::vector<TypeRef> Parameters;
      for (size_t I = 0; I < Callee.Params.size(); ++I)
        Parameters.push_back(
            SourceType(Callee.Params[I].second, Types->Parameters[I]));
      return NdType::makeFunc(SourceType(Callee.ReturnType, Types->Result),
                              std::move(Parameters));
    }
  }
  if (Callee.Params.size() != Call.Operands.size())
    return nullptr;
  return fixedCalleeFunctionType(Callee);
}

namespace {
/// The source convention \p Convention declares.
types::CallingConvention declaredConvention(DebugCallConv Convention) {
  switch (Convention) {
  case DebugCallConv::Cdecl:
    return types::CallingConvention::Cdecl;
  case DebugCallConv::Stdcall:
    return types::CallingConvention::Stdcall;
  case DebugCallConv::Thiscall:
    return types::CallingConvention::Thiscall;
  case DebugCallConv::Fastcall:
    return types::CallingConvention::Fastcall;
  case DebugCallConv::GoRegisterABI:
    // The unit defines a Go function as a C function, whose convention its
    // calls take too.
  case DebugCallConv::Unknown:
    break;
  }
  return types::CallingConvention::Unspecified;
}
} // namespace

TypeRef HighCWriter::fixedCalleeFunctionType(const FunctionSym &Callee) const {
  return Callee.IsVariadic ? nullptr : scalarCalleeFunctionType(Callee);
}

TypeRef HighCWriter::scalarCalleeFunctionType(const FunctionSym &Callee) const {
  // The convention decides which prototypes an indirect call is written
  // through; a recovered name alone does not justify one. A hidden result
  // would shift the carriers expectedDebugCallArgType gives.
  const CallArgumentConvention *Convention =
      callArgumentConvention(Opts.TheArch, Opts.Format);
  if (!Convention || !Convention->ScalarPrototypeCall ||
      !Callee.PlatformConvention || !positionalDebugSignature(Callee) ||
      !Callee.ReturnType ||
      isMsvcIndirectReturn(Callee.ReturnType, Opts.TheArch, Opts.Format))
    return nullptr;
  // Reuse the same scalar ABI projection that owns argument rendering.
  std::vector<TypeRef> Carriers;
  for (size_t I = 0; I < Callee.Params.size(); ++I)
    Carriers.push_back(expectedDebugCallArgType(Callee, I));
  if (!Convention->ScalarPrototypeCall(*NdType::makeFunc(
          Callee.ReturnType, Carriers, declaredConvention(Callee.CallConv))))
    return nullptr;
  // Match the call's portable argument conversions: dropping a pointee
  // qualifier changes the callable type. Annotate only the projected
  // parameter, not the source type graph shared with other declarations.
  const auto Spellings =
      c_library::portableScalarParameterTypes(Callee, Callee.Name);
  for (size_t I = 0; I < Spellings.size(); ++I) {
    auto &Parameter = Carriers[I];
    if (Parameter->Kind != NdTypeKind::Ptr || Spellings[I].empty())
      continue;
    Parameter = std::make_shared<NdType>(*Parameter);
    Parameter->SourceName = Spellings[I];
  }
  // The convention is part of a captured pointer's type: calling an i386
  // stdcall import as cdecl would discard its arguments a second time.
  const auto CC = Callee.CallConv == DebugCallConv::Stdcall
                      ? types::CallingConvention::Stdcall
                      : types::CallingConvention::Unspecified;
  TypeRef Function = NdType::makeFunc(Callee.ReturnType, std::move(Carriers),
                                      CC, Callee.IsVariadic);
  // Unsupported declarator graphs keep the unprototyped call. Opaque record
  // and enumeration pointers can be declared without borrowing their layout.
  return hasCSpelling(NdType::makePtr(Function)) ? Function : nullptr;
}

std::string
HighCWriter::authenticatedCalleeStr(const HighExpr &E,
                                    llvm::StringRef FunctionPointerType) {
  if (E.Kind != ExprKind::Call || E.IntrinsicId != Intrinsic::A64_AuthBranch ||
      E.Operands.size() != 3 || !E.Operands[0] || !E.Operands[1] ||
      !E.Operands[2] || E.Operands[1]->Kind != ExprKind::Const ||
      E.Operands[1]->ConstVal > kAArch64PAuthKeyIB ||
      Opts.TheArch != Arch::AArch64)
    throw std::invalid_argument(kAArch64PAuthMalformedCall);
  return aarch64PAuthAuthenticatedCalleeC(
      FunctionPointerType, exprStr(*E.Operands[0]), exprStr(*E.Operands[1]),
      exprStr(*E.Operands[2]));
}

std::string HighCWriter::goInterfaceOfTab(const HighExpr &Value,
                                          unsigned Depth) {
  if (Depth > limits::kMaxCopyForwardAliasDepth)
    return {};
  const unsigned Word = getTargetRegInfo(Opts.TheArch).PointerSize;
  // An interface is two words, its itab's and its data's.
  const uint16_t InterfaceBytes = static_cast<uint16_t>(2 * Word);
  // The interface whose first word is at \p Offset of \p Record: the record
  // itself, or its member there.
  const auto At = [&](const TypeRef &Record, uint64_t Offset) -> std::string {
    if (!Record)
      return {};
    if (Offset == 0 && !Record->TypedefName.empty())
      return Record->TypedefName;
    if (Record->Kind != NdTypeKind::Struct || Record->IsEnum)
      return {};
    if (Dbg)
      Dbg->completeType(Record);
    const TypeRef Member = Record->displayFieldTypeAt(Offset, InterfaceBytes,
                                                      /*ArrayElements=*/true);
    return Member && Member->Size == InterfaceBytes ? Member->TypedefName
                                                    : std::string();
  };
  const HighExpr *Tab = peelIntegerViewOps(&Value);
  if (!Tab)
    return {};
  if (Tab->Kind == ExprKind::Var || Tab->Kind == ExprKind::Phi) {
    // A parameter's word: of an interface parameter, or of an interface
    // member of a record parameter.
    if (Tab->Var.Kind == MedVar::Param && Tab->Var.Id >= 0) {
      const DebugParamBinding B =
          debugParamBinding(*CurrentFunc, static_cast<size_t>(Tab->Var.Id));
      const auto &FS = resolvedFunction(*CurrentFunc);
      if (B.Index < 0 || !FS ||
          static_cast<size_t>(B.Index) >= FS->Params.size())
        return {};
      return At(FS->Params[B.Index].second, B.Offset);
    }
    // A variable, as what it is forwarded from.
    const std::string Name = copyForwardName(varName(Tab->Var));
    if (const auto Forward = ValueForward.find(Name);
        Forward != ValueForward.end() && Forward->second &&
        Forward->second != Tab)
      return goInterfaceOfTab(*Forward->second, Depth + 1);
    if (const auto Source = FieldForwardSources.find(Name);
        Source != FieldForwardSources.end() && Source->second &&
        Source->second != Tab)
      return goInterfaceOfTab(*Source->second, Depth + 1);
    return {};
  }
  // A load of a typed record's member: the interface member it opens.
  if (Tab->Kind == ExprKind::Load && !Tab->Operands.empty() && Tab->Operands[0])
    if (const auto Peeled = typedPointerOffset(*Tab->Operands[0]))
      return At(declaredRecordPointee(*Peeled->first), Peeled->second);
  return {};
}

std::optional<std::string>
HighCWriter::goInterfaceMethodCalled(const HighExpr &SlotAddr) {
  // internal/abi.ITab: the interface, the type, the hash and its padding,
  // then `fun`, a word for each method.
  const unsigned Word = getTargetRegInfo(Opts.TheArch).PointerSize;
  const uint64_t Fun = 3 * uint64_t(Word);
  if (!Opts.Image || !CurrentFunc || Word != 8 ||
      SlotAddr.Kind != ExprKind::BinOp || SlotAddr.Op != NdOp::INT_ADD ||
      SlotAddr.Operands.size() != 2 || !SlotAddr.Operands[0] ||
      !SlotAddr.Operands[1] || SlotAddr.Operands[1]->Kind != ExprKind::Const ||
      SlotAddr.Operands[1]->ConstVal < Fun ||
      (SlotAddr.Operands[1]->ConstVal - Fun) % Word)
    return std::nullopt;
  const uint64_t Index = (SlotAddr.Operands[1]->ConstVal - Fun) / Word;
  const std::string Named = goInterfaceOfTab(*SlotAddr.Operands[0], 0);
  if (Named.empty())
    return std::nullopt;
  if (!GoInterfaces)
    GoInterfaces = goInterfaceMethods(*Opts.Image);
  const auto Interface = GoInterfaces->find(Named);
  if (Interface == GoInterfaces->end() || Index >= Interface->second.size())
    return std::nullopt;
  const std::string Name = Interface->first + "." + Interface->second[Index];
  // A comment holds the name only while the name closes no comment.
  if (Name.find("*/") != std::string::npos)
    return std::nullopt;
  return Name;
}

std::string HighCWriter::indirectCalleeStr(
    const HighExpr &E, const TypeRef &ReturnType, const TypeRef &FunctionType,
    std::optional<uint8_t> Regparm, const libc::LibCPrototype *Prototype) {
  // Cast the captured value through the same declaration that converts its
  // arguments. An empty parameter list means no arguments in C23.
  const std::string CalleeType =
      "(" + (Regparm ? i386RegparmAttribute(*Regparm).str() : "") +
      (Prototype ? c_library::declaration(*Prototype, "(*)", Opts.TheArch,
                                          Opts.Format)
       : FunctionType
           ? declarationToC(NdType::makePtr(FunctionType), "")
           : declarationToC(ReturnType ? ReturnType : NdType::makeVoid(),
                            "(*)()")) +
      ")";
  if (E.Kind == ExprKind::Call && E.IntrinsicId == Intrinsic::A64_AuthBranch)
    return authenticatedCalleeStr(
        E, llvm::StringRef(CalleeType).drop_front().drop_back());
  if (FunctionType && !Regparm)
    if (auto Pointer =
            implicitPointerConversion(E, NdType::makePtr(FunctionType)))
      return *Pointer;
  auto UntypedCallee = [&](const std::string &Code) {
    return "(" + CalleeType + Code + ")";
  };
  const unsigned PtrSize = getTargetRegInfo(Opts.TheArch).PointerSize;
  const HighExpr *Cur = peelIntegerViewOps(&E);
  unsigned Depth = 0;
  const HighExpr *Base = Cur;
  while (Cur &&
         Depth < ::neverd::limits::backend::
                     kHighCExprWriterHighCWriterIndirectCalleeStrDepthLimit) {
    if (Cur->Kind != ExprKind::Load || Cur->Operands.empty() ||
        !Cur->Operands[0] || Cur->MemoryOrdering != NdMemoryOrdering::None ||
        Cur->MemoryAddressSpace != NdMemoryAddressSpace::Default)
      break;
    const uint16_t Size = Cur->Type ? Cur->Type->Size : 0;
    if (Size != 0 && Size != PtrSize)
      break;
    ++Depth;
    Base = Cur->Operands[0].get();
    Cur = peelIntegerViewOps(Base);
  }
  // A slot of this function's frame prints as its local, the way every other
  // load of it does.
  if (Depth == 1 && Base && (namedFrameSlot(*Base) || frameDisplacement(*Base)))
    return UntypedCallee("(uintptr_t)(" + exprStr(E) + ")");
  // A slot a typed record names prints as its member, which the call reads:
  // a UEFI protocol's function pointer, SystemTable->ConOut->OutputString,
  // or one at the start of what a member points to, t->boot->reset.
  if (Depth >= 1) {
    const HighExpr *Slot = peelIntegerViewOps(&E);
    if (Slot && !Slot->Operands.empty() && Slot->Operands[0])
      if (const HighExpr *SlotAddr =
              peelIntegerViewOps(Slot->Operands[0].get()))
        if (auto Member = typedMemberAccess(*SlotAddr, PtrSize)) {
          // A Go interface's method, which an itab's `fun` holds.
          const std::optional<std::string> Method =
              goInterfaceMethodCalled(*SlotAddr);
          return UntypedCallee("(" + *Member +
                               (Method ? " /* " + *Method + " */" : "") + ")");
        }
  }
  // Slot load of `*(vtbl + imm)` where `vtbl` is `*obj` (MSVC vfptr at 0).
  // Keep the inner vfptr load; `obj + imm` would name a field, not a method.
  // Only one load reads the slot: under a second (`**(p + imm)`, a call
  // through a field's pointer to a function pointer) the sum is the field.
  if (Depth == 1 && Base) {
    const HighExpr *Addr = peelIntegerViewOps(Base);
    if (Addr && Addr->Kind == ExprKind::BinOp && Addr->Op == NdOp::INT_ADD &&
        Addr->Operands.size() == 2 && Addr->Operands[0] && Addr->Operands[1]) {
      const HighExpr *Lhs = peelIntegerViewOps(Addr->Operands[0].get());
      const HighExpr *Rhs = peelIntegerViewOps(Addr->Operands[1].get());
      const HighExpr *Ptr = nullptr;
      const HighExpr *Off = nullptr;
      if (Rhs && Rhs->Kind == ExprKind::Const) {
        Ptr = Lhs;
        Off = Rhs;
      } else if (Lhs && Lhs->Kind == ExprKind::Const) {
        Ptr = Rhs;
        Off = Lhs;
      }
      // An image address added to an index is the table the call reads, not
      // a slot offset; it prints as the object the output defines there.
      if (Ptr && Off && Off->Kind == ExprKind::Const && Off->ConstVal != 0 &&
          !isExactAddressProvenance(Off->ConstProvenance)) {
        const HighExpr *Vptr = peelIntegerViewOps(Ptr);
        std::string SlotBase;
        // The table's address read from a slot the loader binds is the
        // symbol's, as every other load of the slot prints it: a call
        // through an exported table of a library, `ops.run(v)`, whose
        // address position-independent code takes from the GOT.
        if (const auto Bound = Vptr && Vptr->Kind == ExprKind::Load &&
                                       !Vptr->Operands.empty() &&
                                       Vptr->Operands[0]
                                   ? immutableSlotAddress(*Vptr)
                                   : std::nullopt) {
          SlotBase = *Bound;
        } else if (Vptr && Vptr->Kind == ExprKind::Load &&
                   !Vptr->Operands.empty() && Vptr->Operands[0]) {
          // Address of the vfptr load is the object pointer.  If that
          // pointer is itself a field load, print the field; do not call
          // typedMemberAccess on the Load (offset-0 of TPtr would add `->p`).
          const HighExpr *Obj = peelIntegerViewOps(Vptr->Operands[0].get());
          std::string ObjStr;
          if (Obj && Obj->Kind == ExprKind::Load && !Obj->Operands.empty() &&
              Obj->Operands[0]) {
            const HighExpr *FieldAddr =
                peelIntegerViewOps(Obj->Operands[0].get());
            if (FieldAddr)
              if (auto Member = typedMemberAccess(*FieldAddr, PtrSize))
                ObjStr = *Member;
            if (ObjStr.empty())
              ObjStr = pointerObjectStr(*Obj);
            SlotBase = "*(void **)(" + ObjStr + ")";
          } else if (Obj) {
            // The pointer-wide member at the object's address is the table
            // pointer the slot load reads: a UEFI protocol's
            // `SystemTable->ConOut`, or a vfptr.
            if (auto Member = typedMemberAccess(*Obj, PtrSize))
              SlotBase = "(" + *Member + ")";
            else
              SlotBase = "*(void **)(" + pointerObjectStr(*Obj) + ")";
          } else {
            SlotBase =
                "*(void **)(" + pointerObjectStr(*Vptr->Operands[0]) + ")";
          }
        } else {
          SlotBase = pointerObjectStr(*Ptr);
        }
        // A Go interface's method, which an itab's `fun` holds.
        const std::optional<std::string> Method =
            goInterfaceMethodCalled(*Addr);
        return UntypedCallee("(*(void **)((uintptr_t)(" + SlotBase + ") + " +
                             constStr(Off->ConstVal) + "))" +
                             (Method ? " /* " + *Method + " */" : ""));
      }
    }
  }
  if (Depth == 0) {
    if (E.Type && E.Type->Kind == NdTypeKind::Ptr && E.Type->Pointee &&
        E.Type->Pointee->Kind == NdTypeKind::Func)
      return "(*" + exprStr(E) + ")";
    return UntypedCallee("(uintptr_t)(" + exprStr(E) + ")");
  }
  // The innermost load of a slot the loader binds reads its symbol's
  // address, as every other load of the slot prints it. The slot's own
  // address is one of the original image, which no rebuilt program has: a
  // call through an exported function pointer of a library, `hook(v)`,
  // whose address position-independent code takes from the GOT, called
  // `(**(void ***)(0x3FD8))()`.
  if (Depth >= 1) {
    const HighExpr *Innermost = peelIntegerViewOps(&E);
    for (unsigned Level = 1; Innermost && Level < Depth; ++Level)
      Innermost = peelIntegerViewOps(Innermost->Operands[0].get());
    if (const auto Bound =
            Innermost ? immutableSlotAddress(*Innermost) : std::nullopt) {
      if (Depth == 1)
        return UntypedCallee(*Bound);
      return UntypedCallee("(" + std::string(Depth - 1, '*') + "(void " +
                           std::string(Depth, '*') + ")(" + *Bound + "))");
    }
  }
  // A slot of the image the code calls through prints as its object, or in
  // the bytes that hold it.  The load is what makes the constant an address:
  // the two halves an ARM routine builds it from say nothing of it.
  const auto SlotVA = constAddress(*Base);
  if (Depth == 1 && SlotVA) {
    if (auto Name = imageObjectName(*SlotVA))
      return UntypedCallee(*Name);
    if (const auto Member =
            declaredPartAt(*SlotVA, pointerBytes(Opts.TheArch),
                           /*EnterNestedAtZero=*/true, NdAccessClass::Pointer))
      return UntypedCallee(Member->Text);
  }
  const auto Held = SlotVA ? imageBackingAddress(*SlotVA) : std::nullopt;
  std::string B = Held ? "(uintptr_t)" + *Held : pointerObjectStr(*Base);
  std::string Stars(Depth, '*');
  std::string Ptrs(Depth + 1, '*');
  return UntypedCallee("(" + Stars + "(void " + Ptrs + ")(" + B + "))");
}

bool HighCWriter::pointerNeedsIntegerView(const TypeRef &Ty) const {
  // Machine carriers also participate in shifts and masks. Even byte
  // pointers, whose addition happens to have scale one, need an integer view.
  return Ty && Ty->Kind == NdTypeKind::Ptr;
}

bool HighCWriter::isSameWidthUnsigned(const HighExpr &E, uint16_t Width) const {
  if (Width == 0 || Width > 16)
    return false;
  const HighExpr *P = forwardedExpr(&E);
  if (!P)
    return false;
  auto Matches = [&](const TypeRef &Ty) {
    return Ty && Ty->Kind == NdTypeKind::Int && !Ty->IsSigned && !Ty->IsEnum &&
           Ty->Size == Width;
  };
  if (P->Kind == ExprKind::Load && !P->Operands.empty() && P->Operands[0])
    return Matches(typedMemberType(*P->Operands[0], Width, accessClassOf(P)));
  if (P->Kind == ExprKind::Var || P->Kind == ExprKind::Phi) {
    if (TypeRef Decl = declaredParamType(P->Var))
      return Matches(Decl);
    return Matches(P->Type);
  }
  return false;
}

std::string HighCWriter::floatOperandStr(const HighExpr &Operand,
                                         int ParentPrec) {
  if (computesWider(Operand.Type))
    if (const HighExpr *Printed = forwardedExpr(&Operand);
        Printed && isFloatArithmetic(*Printed))
      return "(" + typeToC(Operand.Type) + ")(" + exprStr(Operand) + ")";
  return exprStr(Operand, ParentPrec);
}

const HighExpr *HighCWriter::forwardedRead(const HighExpr &E) const {
  if (E.Kind != ExprKind::Var && E.Kind != ExprKind::Phi)
    return nullptr;
  const std::string Name = copyForwardName(varName(E.Var));
  const auto Forward = ValueForward.find(Name);
  if (Forward == ValueForward.end() || !Forward->second ||
      ReachingCatchFields.count(Name) || ReachingCatchPtrs.count(Name))
    return nullptr;
  const HighExpr *Read = peelIntegerViewOps(Forward->second);
  return Read && Read->Kind == ExprKind::Load ? Forward->second : nullptr;
}

const HighExpr *HighCWriter::forwardedExpr(const HighExpr *E) const {
  unsigned Depth = 0;
  while (E && Depth++ < limits::kMaxIntegerViewUnwrapDepth) {
    E = unwrapIntegerView(E);
    if (!E)
      return nullptr;
    if (E->Kind != ExprKind::Var && E->Kind != ExprKind::Phi)
      return E;
    auto It = ValueForward.find(varName(E->Var));
    if (It == ValueForward.end() || !It->second || It->second == E)
      return E;
    E = It->second;
  }
  return E;
}

uint16_t HighCWriter::zeroTestBytes(const HighExpr &Value,
                                    const HighExpr &Zero) {
  const uint16_t ValueBytes = Value.Type ? Value.Type->Size : 0;
  const uint16_t ZeroBytes = Zero.Type ? Zero.Type->Size : 0;
  return ValueBytes && ZeroBytes ? std::min(ValueBytes, ZeroBytes)
                                 : std::max(ValueBytes, ZeroBytes);
}

unsigned HighCWriter::lowBytesRead(const HighExpr *E) const {
  constexpr unsigned Unknown = std::numeric_limits<unsigned>::max();
  unsigned Bytes = Unknown;
  const auto Narrow = [&Bytes](const TypeRef &Type) {
    if (Type && Type->Size)
      Bytes = std::min<unsigned>(Bytes, Type->Size);
  };
  const auto IsZero = [this](const ExprPtr &Op) {
    const HighExpr *Value = unwrapIntegerView(Op.get());
    return Value && Value->Kind == ExprKind::Const && Value->ConstVal == 0;
  };
  for (unsigned Depth = 0; E && Depth < limits::kMaxIntegerViewUnwrapDepth;
       ++Depth) {
    if (E->Kind == ExprKind::Var || E->Kind == ExprKind::Phi) {
      if (E->Type && E->Type->Size)
        Narrow(E->Type);
      else if (E->Var.Size)
        Bytes = std::min<unsigned>(Bytes, E->Var.Size);
      const auto It = ValueForward.find(varName(E->Var));
      if (It == ValueForward.end() || !It->second || It->second == E)
        return Bytes == Unknown ? 0 : Bytes;
      E = It->second;
      continue;
    }
    if (E->Kind == ExprKind::UnaryOp && E->Op == NdOp::BOOL_NOT &&
        !E->Operands.empty()) {
      Bytes = Unknown;
      E = E->Operands[0].get();
      continue;
    }
    if ((E->Kind == ExprKind::Cast || E->Kind == ExprKind::BitCast ||
         (E->Kind == ExprKind::UnaryOp &&
          (E->Op == NdOp::INT_ZEXT || E->Op == NdOp::INT_SEXT))) &&
        !E->Operands.empty()) {
      Narrow(E->Type);
      E = E->Operands[0].get();
      continue;
    }
    if (E->Kind == ExprKind::BinOp && E->Operands.size() == 2 &&
        E->Operands[0] && E->Operands[1]) {
      const bool ZeroRight = IsZero(E->Operands[1]);
      if (ZeroRight || IsZero(E->Operands[0])) {
        if (E->Op == NdOp::INT_EQUAL || E->Op == NdOp::INT_NOTEQUAL ||
            E->Op == NdOp::INT_LESS || E->Op == NdOp::INT_LESSEQUAL ||
            E->Op == NdOp::INT_SLESS || E->Op == NdOp::INT_SLESSEQUAL) {
          // A test reads what its value does, whatever views its result passes
          // through, and its zero states how much of that value.
          Bytes = Unknown;
          Narrow(E->Operands[ZeroRight ? 1 : 0]->Type);
        } else {
          // Any other operation with zero keeps the value at its own width.
          Narrow(E->Type);
        }
        E = E->Operands[ZeroRight ? 0 : 1].get();
        continue;
      }
    }
    Narrow(E->Type);
    return Bytes == Unknown ? 0 : Bytes;
  }
  return 0;
}

bool HighCWriter::printsWiderThanItsValue(const HighExpr &E) const {
  // A test is 0 or 1, and where only its truth counts its text can be what it
  // tests, all of which it reads: `x` for `x != 0`.
  if (printsTruthValue(E))
    return false;
  const auto Printed = printedIntegerType(E);
  return Printed && E.Type && E.Type->Kind == NdTypeKind::Int && E.Type->Size &&
         Printed->first > E.Type->Size;
}

bool HighCWriter::readsSameBytes(const HighExpr *A, const HighExpr *B) const {
  const unsigned Bytes = lowBytesRead(A);
  return Bytes && Bytes == lowBytesRead(B);
}

const HighExpr *HighCWriter::sameWidthVariable(const HighExpr &E) const {
  // Integers and pointers, which convert by their bits; a float converts by
  // its value.
  auto WidthOf = [](const HighExpr &Node) -> uint16_t {
    if (Node.Type)
      return Node.Type->Kind == NdTypeKind::Int ||
                     Node.Type->Kind == NdTypeKind::Ptr
                 ? Node.Type->Size
                 : 0;
    return Node.Kind == ExprKind::Var || Node.Kind == ExprKind::Phi
               ? Node.Var.Size
               : 0;
  };
  const uint16_t Width = WidthOf(E);
  const HighExpr *Cur = &E;
  for (unsigned Depth = 0;
       Cur && Width && Depth < limits::kMaxIntegerViewUnwrapDepth; ++Depth) {
    if (Cur->Kind == ExprKind::Var || Cur->Kind == ExprKind::Phi)
      return WidthOf(*Cur) == Width ? Cur : nullptr;
    const bool View =
        Cur->Kind == ExprKind::Cast || Cur->Kind == ExprKind::BitCast ||
        (Cur->Kind == ExprKind::UnaryOp &&
         (Cur->Op == NdOp::INT_ZEXT || Cur->Op == NdOp::INT_SEXT)) ||
        (Cur->Kind == ExprKind::BinOp && Cur->Op == NdOp::SUBBYTES &&
         Cur->Operands.size() == 2 && Cur->Operands[1] &&
         Cur->Operands[1]->Kind == ExprKind::Const &&
         Cur->Operands[1]->ConstVal == 0);
    if (!View || Cur->Operands.empty() || !Cur->Operands[0] ||
        WidthOf(*Cur) != Width || WidthOf(*Cur->Operands[0]) != Width)
      return nullptr;
    Cur = Cur->Operands[0].get();
  }
  return nullptr;
}

std::string HighCWriter::intrinsicInstruction(const HighExpr &E) const {
  if (E.Kind != ExprKind::Call ||
      (E.IntrinsicId == Intrinsic::Ud0 && Opts.TheArch == Arch::X64) ||
      !intrinsicCarriesInstructionOperand(E.IntrinsicId) ||
      E.Operands.empty() || !E.Operands[0])
    return {};
  const HighExpr *Operand = unwrapIntegerView(E.Operands[0].get());
  if (!Operand || Operand->Kind != ExprKind::Const)
    return {};
  return intrinsicInstructionText(E.IntrinsicId, Operand->ConstVal);
}

std::string HighCWriter::intrinsicInstructionComment(const HighExpr &E) const {
  if (E.IntrinsicId == Intrinsic::Brk || !intrinsicCName(E.IntrinsicId))
    return {};
  // An instruction without an operand (`isb`) says no more than its C.
  const std::string Instruction = intrinsicInstruction(E);
  if (Instruction.find(' ') == std::string::npos)
    return {};
  return " /* " + Instruction + " */";
}

std::string HighCWriter::callStatementText(const HighExpr &Call) {
  std::string Text = statementCallText(Call);
  // A function pointer or a callee also called on a returning path has
  // no declaration carrying this site's noreturn proof. Keep the stop in
  // the same statement so it cannot close a sibling path or a handler.
  // A bound Darwin runtime call is emitted by name even when the machine
  // call went through an import slot. Its declaration carries that proof.
  const auto &Hint = Call.SourceCallHint;
  const bool DeclaredNoReturn =
      Hint && Hint->CallKind == SourceCallTypeHint::Kind::DarwinRuntimeCall &&
      Hint->DoesNotReturn;
  if (Call.DoesNotReturn && Call.IntrinsicId == Intrinsic::None &&
      !DeclaredNoReturn &&
      (Call.IsIndirectCall ||
       (!Hint && !NoReturnCallTargets.count(callIdentifier(Call)))))
    Text = "(" + Text + ", __builtin_unreachable())";
  if (Call.IntrinsicId == Intrinsic::A64_ShadowCallStackPop ||
      aarch64PointerCRequiresDiscard(Call.IntrinsicId))
    Text = llvm::formatv(kAArch64PointerCDiscardExpression, Text).str();
  return Text + ";" + intrinsicInstructionComment(Call) +
         analysisDispatchComment(Call);
}

const HighExpr *HighCWriter::unwrapIntegerView(const HighExpr *E) const {
  unsigned Depth = 0;
  while (E && Depth++ < limits::kMaxIntegerViewUnwrapDepth &&
         !E->Operands.empty() && E->Operands[0]) {
    if (E->Kind == ExprKind::Cast || E->Kind == ExprKind::BitCast) {
      E = E->Operands[0].get();
      continue;
    }
    if (E->Kind == ExprKind::UnaryOp &&
        (E->Op == NdOp::INT_ZEXT || E->Op == NdOp::INT_SEXT)) {
      E = E->Operands[0].get();
      continue;
    }
    // The low bytes of an extension, as wide as what it extends, are that
    // value: i386 `SUBBYTES((i64)(esp - 12), 0)` is `esp - 12`.
    if (E->Kind == ExprKind::BinOp && E->Op == NdOp::SUBBYTES &&
        E->Operands.size() == 2 && E->Operands[1] &&
        E->Operands[1]->Kind == ExprKind::Const &&
        E->Operands[1]->ConstVal == 0 && E->Type) {
      const HighExpr *Extension = E->Operands[0].get();
      if (Extension->Kind == ExprKind::UnaryOp &&
          (Extension->Op == NdOp::INT_ZEXT ||
           Extension->Op == NdOp::INT_SEXT) &&
          !Extension->Operands.empty() && Extension->Operands[0] &&
          Extension->Operands[0]->Type &&
          Extension->Operands[0]->Type->Size == E->Type->Size) {
        E = Extension->Operands[0].get();
        continue;
      }
    }
    break;
  }
  return E;
}

/// The width of the integer or pointer \p E holds, or 0 for another value
/// or an untyped one.
static uint16_t integerViewWidth(const HighExpr &E) {
  if (E.Type)
    return E.Type->Kind == NdTypeKind::Int || E.Type->Kind == NdTypeKind::Ptr
               ? E.Type->Size
               : 0;
  return E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi ? E.Var.Size : 0;
}

bool HighCWriter::valueFitsInBytes(const HighExpr &E, uint16_t Bytes,
                                   unsigned Depth) const {
  if (Depth > limits::kMaxIntegerViewUnwrapDepth)
    return false;
  if (E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi) {
    const auto It = ValueForward.find(varName(E.Var));
    if (It != ValueForward.end() && It->second && It->second != &E)
      return valueFitsInBytes(*It->second, Bytes, Depth + 1);
  }
  const uint16_t Width = integerViewWidth(E);
  if (Width && Width <= Bytes)
    return true;
  auto Fits = [&](size_t I) {
    return I < E.Operands.size() && E.Operands[I] &&
           valueFitsInBytes(*E.Operands[I], Bytes, Depth + 1);
  };
  // A sign extension keeps a fitting value's high bytes zero only where its
  // own top byte is.
  auto ExtensionFits = [&](bool Signed) {
    if (E.Operands.empty() || !E.Operands[0])
      return false;
    const uint16_t In = integerViewWidth(*E.Operands[0]);
    if (!In)
      return false;
    if (Width <= In || !Signed)
      return Fits(0);
    return Bytes < In && Fits(0);
  };
  switch (E.Kind) {
  case ExprKind::Const:
    return Bytes >= sizeof(E.ConstVal) || (E.ConstVal >> (8 * Bytes)) == 0;
  case ExprKind::Cast:
  case ExprKind::BitCast:
    return ExtensionFits(E.Operands.empty() || !E.Operands[0] ||
                         !E.Operands[0]->Type || E.Operands[0]->Type->IsSigned);
  case ExprKind::UnaryOp:
    if (E.Op == NdOp::BOOL_NOT)
      return true;
    if (E.Op == NdOp::INT_ZEXT || E.Op == NdOp::INT_SEXT)
      return ExtensionFits(E.Op == NdOp::INT_SEXT);
    return false;
  case ExprKind::BinOp:
    switch (E.Op) {
    case NdOp::INT_EQUAL:
    case NdOp::INT_NOTEQUAL:
    case NdOp::INT_LESS:
    case NdOp::INT_LESSEQUAL:
    case NdOp::INT_SLESS:
    case NdOp::INT_SLESSEQUAL:
    case NdOp::BOOL_AND:
    case NdOp::BOOL_OR:
    case NdOp::BOOL_XOR:
      return true;
    case NdOp::INT_AND:
      return Fits(0) || Fits(1);
    case NdOp::INT_OR:
    case NdOp::INT_XOR:
      return Fits(0) && Fits(1);
    case NdOp::SUBBYTES:
      return E.Operands.size() == 2 && E.Operands[1] &&
             E.Operands[1]->Kind == ExprKind::Const &&
             E.Operands[1]->ConstVal == 0 && Fits(0);
    default:
      return false;
    }
  default:
    return false;
  }
}

const HighExpr *HighCWriter::truthTestedValue(const HighExpr *E) const {
  for (unsigned Depth = 0; E && Depth < limits::kMaxIntegerViewUnwrapDepth;
       ++Depth) {
    if (E->Kind == ExprKind::Var || E->Kind == ExprKind::Phi) {
      const auto It = ValueForward.find(varName(E->Var));
      if (It == ValueForward.end() || !It->second || It->second == E)
        return E;
      E = It->second;
      continue;
    }
    const bool View =
        !E->Operands.empty() && E->Operands[0] &&
        (E->Kind == ExprKind::Cast || E->Kind == ExprKind::BitCast ||
         (E->Kind == ExprKind::UnaryOp &&
          (E->Op == NdOp::INT_ZEXT || E->Op == NdOp::INT_SEXT)) ||
         (E->Kind == ExprKind::BinOp && E->Op == NdOp::SUBBYTES &&
          E->Operands.size() == 2 && E->Operands[1] &&
          E->Operands[1]->Kind == ExprKind::Const &&
          E->Operands[1]->ConstVal == 0));
    if (!View)
      return E;
    // Integer extensions preserve zero. A narrower view can discard the
    // only set bits, and floating negative zero has a nonzero bit pattern.
    const HighExpr &Inner = *E->Operands[0];
    const uint16_t Outer = integerViewWidth(*E);
    uint16_t In = integerViewWidth(Inner);
    // A call the IR leaves untyped yields its declared C result.
    if (!In && Inner.Kind == ExprKind::Call)
      if (const TypeRef Return = knownCallReturnType(Inner);
          Return &&
          (Return->Kind == NdTypeKind::Int || Return->Kind == NdTypeKind::Ptr))
        In = Return->Size;
    if (!Outer || !In || (Outer < In && !valueFitsInBytes(Inner, Outer)))
      return E;
    E = &Inner;
  }
  return E;
}

bool HighCWriter::disjointMemory(const HighExpr &A, const HighExpr &B,
                                 uint64_t Bytes) const {
  return disjointMemory(A, B, Bytes, Bytes);
}

bool HighCWriter::disjointMemory(const HighExpr &A, const HighExpr &B,
                                 uint64_t ABytes, uint64_t BBytes) const {
  if (!ABytes || !BBytes)
    return false;
  const auto Apart = [](uint64_t Low, uint64_t High, uint64_t Bytes) {
    return High - Low >= Bytes;
  };
  if (const auto DA = frameDisplacement(A))
    if (const auto DB = frameDisplacement(B))
      return *DA <= *DB ? Apart(static_cast<uint64_t>(*DA),
                                static_cast<uint64_t>(*DB), ABytes)
                        : Apart(static_cast<uint64_t>(*DB),
                                static_cast<uint64_t>(*DA), BBytes);
  const HighExpr *CA = unwrapIntegerView(&A);
  const HighExpr *CB = unwrapIntegerView(&B);
  if (CA && CB && CA->Kind == ExprKind::Const && CB->Kind == ExprKind::Const)
    return CA->ConstVal <= CB->ConstVal
               ? Apart(CA->ConstVal, CB->ConstVal, ABytes)
               : Apart(CB->ConstVal, CA->ConstVal, BBytes);
  const unsigned Width = getTargetRegInfo(Opts.TheArch).PointerSize;
  if (Width != 4 && Width != 8)
    return false;
  const uint64_t Mask = Width == 4 ? UINT32_MAX : UINT64_MAX;
  const auto Base = [&](const HighExpr &Address, uint64_t &Offset) {
    const HighExpr *E = &Address;
    for (unsigned Depth = 0; Depth < limits::kMaxIntegerViewUnwrapDepth;
         ++Depth) {
      if (!E || !E->Type || E->Type->Size != Width ||
          (E->Type->Kind != NdTypeKind::Int &&
           E->Type->Kind != NdTypeKind::Ptr))
        return static_cast<const HighExpr *>(nullptr);
      if ((E->Kind == ExprKind::Cast || E->Kind == ExprKind::BitCast) &&
          E->Operands.size() == 1) {
        E = E->Operands[0].get();
        continue;
      }
      if (E->Kind != ExprKind::BinOp || E->Operands.size() != 2 ||
          (E->Op != NdOp::INT_ADD && E->Op != NdOp::INT_SUB))
        return E;
      const HighExpr *Root = E->Operands[0].get();
      const HighExpr *Delta = E->Operands[1].get();
      if (E->Op == NdOp::INT_ADD && Root && Root->Kind == ExprKind::Const)
        std::swap(Root, Delta);
      if (!Delta || Delta->Kind != ExprKind::Const || !Delta->Type ||
          Delta->Type->Kind != NdTypeKind::Int || !Delta->Type->Size ||
          Delta->Type->Size > Width)
        return E;
      const uint64_t Bits =
          llvm::APInt(Delta->Type->Size * 8, Delta->ConstVal).getZExtValue();
      Offset = (E->Op == NdOp::INT_ADD ? Offset + Bits : Offset - Bits) & Mask;
      E = Root;
    }
    return static_cast<const HighExpr *>(nullptr);
  };
  uint64_t AOffset = 0, BOffset = 0;
  CA = Base(A, AOffset);
  CB = Base(B, BOffset);
  if (!CA || !CB || !CA->structuralEq(*CB))
    return false;
  // Distances in both directions also reject ranges crossing pointer wrap.
  return ((BOffset - AOffset) & Mask) >= ABytes &&
         ((AOffset - BOffset) & Mask) >= BBytes;
}

std::optional<int64_t>
HighCWriter::frameDisplacement(const HighExpr &E, bool RequireKnownRoot) const {
  if (!CurrentFunc ||
      FrameDisplacementDepth >= limits::kMaxFrameDisplacementDepth)
    return std::nullopt;
  ++FrameDisplacementDepth;
  struct DepthGuard {
    unsigned &Depth;
    ~DepthGuard() { --Depth; }
  } Guard{FrameDisplacementDepth};
  const auto &Slots =
      ProjectFrameAliasesIntoStorage ? FrameStorageSlots : FrameSlots;
  const HighExpr *Cur = unwrapIntegerView(&E);
  int64_t Acc = 0;
  const auto AddOffset = [&](int64_t Offset) -> std::optional<int64_t> {
    int64_t Result;
    if (llvm::AddOverflow(Acc, Offset, Result))
      return std::nullopt;
    return Result;
  };
  unsigned Depth = 0;
  while (Cur && Depth++ < limits::kMaxFrameDisplacementDepth) {
    Cur = unwrapIntegerView(Cur);
    if (!Cur)
      return std::nullopt;
    // The low pointer-width word of an n32 stack address is the same
    // address in the source ABI. Keep looking for its actual frame root.
    if (isMIPSN32(Opts.TheArch) && Cur->Kind == ExprKind::BinOp &&
        Cur->Op == NdOp::SUBBYTES && Cur->Operands.size() == 2 &&
        Cur->Operands[0] && Cur->Operands[1] &&
        Cur->Operands[1]->Kind == ExprKind::Const &&
        Cur->Operands[1]->ConstVal == 0 &&
        integerViewWidth(*Cur) == sizeof(uint32_t) &&
        integerViewWidth(*Cur->Operands[0]) == sizeof(uint64_t)) {
      RequireKnownRoot = true;
      Cur = Cur->Operands[0].get();
      continue;
    }
    if (Cur->Kind == ExprKind::BinOp && Cur->Op == NdOp::INT_AND &&
        Cur->Operands.size() == 2 && Cur->Operands[0] && Cur->Operands[1] &&
        Cur->Type && (Cur->Type->Size == 4 || Cur->Type->Size == 8)) {
      const HighExpr *LHS = unwrapIntegerView(Cur->Operands[0].get());
      const HighExpr *RHS = unwrapIntegerView(Cur->Operands[1].get());
      if (!LHS || !RHS)
        return std::nullopt;
      const HighExpr *Mask = RHS->Kind == ExprKind::Const ? RHS : LHS;
      const HighExpr *Base = Mask == RHS ? LHS : RHS;
      if (Mask->Kind != ExprKind::Const)
        return std::nullopt;
      const uint64_t WidthMask = Cur->Type->Size == 4 ? UINT32_MAX : UINT64_MAX;
      const uint64_t Cleared = ~Mask->ConstVal & WidthMask;
      const uint64_t Alignment = Cleared + 1;
      if (!Cleared || !Alignment || Alignment > kSyntheticStackAlignment ||
          (Alignment & Cleared) != 0 || CurrentFunc->FrameSize <= 0 ||
          Cur->Type->Size != getTargetRegInfo(Opts.TheArch).PointerSize)
        return std::nullopt;
      const auto BaseDisp = certifiedFrameStorageDisplacement(*Base);
      if (!BaseDisp || *BaseDisp < -CurrentFunc->FrameSize || *BaseDisp > 0)
        return std::nullopt;
      const int64_t Residue = static_cast<int64_t>(syntheticEntryStackResidue(
          Opts.TheArch, Opts.Format, CurrentFunc->EntryKind));
      const int64_t Position = *BaseDisp + Residue;
      const int64_t Remainder = (Position % static_cast<int64_t>(Alignment) +
                                 static_cast<int64_t>(Alignment)) %
                                static_cast<int64_t>(Alignment);
      if (*BaseDisp < INT64_MIN + Remainder)
        return std::nullopt;
      const int64_t AlignedDisp = *BaseDisp - Remainder;
      // The synthetic byte buffer shares this alignment and entry residue;
      // rounding a proved in-frame address stays within its padded lower end.
      return AddOffset(AlignedDisp);
    }
    if (Cur->Kind == ExprKind::Var) {
      if (isCatchFuncletParentFrame(Cur->Var)) {
        // rdx is the parent's established frame, the same rebase SEH handlers
        // use so [rdx+k] names the try body's var_mN slots.
        if (CurrentFunc->FrameSize > 0)
          return AddOffset(-CurrentFunc->FrameSize);
        return Acc;
      }
      // SSA version zero is always the architectural entry SP. Exceptional
      // establisher adjustments are explicit shared MedIR definitions; doing
      // another frame-size rebase here changes the handler's memory identity.
      if (isSyntheticEntryStackPointer(Cur->Var, *CurrentFunc, Opts.TheArch))
        return Acc;
      auto Alias = FrameAliases.find(varName(Cur->Var));
      if (Alias != FrameAliases.end())
        return AddOffset(Alias->second);
      if (RequireKnownRoot && !isRegistrationEstablisherFrame(Cur->Var))
        return std::nullopt;
      if (CurrentFunc->ExceptionMetadata && Cur->Var.Kind == MedVar::Reg &&
          Cur->Var.RenameTag < 0 &&
          Cur->Var.RegOff == getTargetRegInfo(Opts.TheArch).FramePointer) {
        // An EH clause body printed inside its parent, or a funclet a
        // Windows EH runtime enters with its parent's frame pointer, reads
        // the parent's slots through it.  Where the runtime calls no
        // funclets (the Itanium, compact unwind, ARM EHABI and Go models), a
        // function that reads a frame pointer it never set holds its
        // caller's (a machine-outlined sequence, a cold part split from its
        // function): what it reads through it is the caller's memory, which
        // no slot of its own holds.  So does one for x64 Windows, whose
        // runtime hands a funclet the parent's frame in RDX: a part of the
        // kernel's dispatcher entered by a jump reads the trap frame of the
        // code before it through RBP.
        const ExceptionModel Model =
            getExceptionEncodingModel(CurrentFunc->ExceptionMetadata->Encoding);
        if (!InEHClauseBody &&
            ((Model != ExceptionModel::WindowsTable &&
              Model != ExceptionModel::WindowsRegistration) ||
             Opts.TheArch == Arch::X64))
          return std::nullopt;
        // A callback printed alone has only its own frame: what its parent's
        // frame pointer addresses is the parent's.
        if (isOutOfLineSEHCallback(CurrentFunc->Entry))
          return std::nullopt;
        const int64_t Slot =
            static_cast<int64_t>(getTargetRegInfo(Opts.TheArch).PointerSize);
        // The x86 registration frame is restored explicitly by shared MedIR.
        // Without that proof an arbitrary incoming EBP is not entry ESP - 4.
        if (Opts.TheArch == Arch::X86)
          return std::nullopt;
        const std::optional<int64_t> Order[] = {AddOffset(-Slot), Acc,
                                                AddOffset(Slot)};
        for (const auto Adj : Order)
          if (Adj && Slots.count(*Adj))
            return Adj;
        return Acc;
      }
      // Incoming SP sometimes survives as an unassigned SSA 0 temp after
      // prologue lowering. Treat it as the frame so `sp+k` can name a slot.
      // A register the convention does not preserve holds an argument or
      // what the caller left there, never this frame: Go passes arguments
      // and its closure context in such registers, and `[r9+8]` named the
      // slot of another argument.  A callee-saved one may hold the parent's
      // frame, as an EH funclet's EBP, R11 or X19 does, but never in an SEH
      // callback printed alone: its slot of that name would be a local of
      // its own that nothing assigns, where the machine reads the parent's.
      // The platform register holds the platform's state, Windows' TEB in
      // x18, never a frame. Nor does a value no instruction left: the
      // exception and selector a landing pad receives (GCC's pad compares
      // RDX, the selector, with each filter), an exception code or an
      // unspecified register.
      if (Acc != 0 && CurrentFunc->FrameSize > 0 && Cur->Var.SSAVer == 0 &&
          Cur->Var.RenameTag < 0 &&
          (Cur->Var.Kind == MedVar::Temp || Cur->Var.Kind == MedVar::Reg) &&
          (Cur->Var.Kind != MedVar::Reg ||
           (getTargetRegInfo(Opts.TheArch)
                .isCallPreserved(Cur->Var.RegOff, Cur->Var.Size, Opts.Format) &&
            !getTargetRegInfo(Opts.TheArch)
                 .isPlatformRegister(Cur->Var.RegOff, Opts.Format) &&
            !isOutOfLineSEHCallback(CurrentFunc->Entry))) &&
          !Analysis.AssignedVars.count(varName(Cur->Var)))
        return Acc;
    }
    if (Cur->Kind != ExprKind::BinOp || Cur->Operands.size() != 2 ||
        !Cur->Operands[0] || !Cur->Operands[1] ||
        (Cur->Op != NdOp::INT_ADD && Cur->Op != NdOp::INT_SUB))
      return std::nullopt;
    const HighExpr *LHS = unwrapIntegerView(Cur->Operands[0].get());
    const HighExpr *RHS = unwrapIntegerView(Cur->Operands[1].get());
    if (!LHS || !RHS)
      return std::nullopt;
    const HighExpr *Base = nullptr;
    const HighExpr *Imm = nullptr;
    const bool Subtract = Cur->Op == NdOp::INT_SUB;
    if (RHS->Kind == ExprKind::Const) {
      Base = LHS;
      Imm = RHS;
    } else if (!Subtract && LHS->Kind == ExprKind::Const) {
      Base = RHS;
      Imm = LHS;
    } else
      return std::nullopt;
    int64_t Delta = static_cast<int64_t>(Imm->ConstVal);
    if (Imm->Type && Imm->Type->Size == 4)
      Delta = static_cast<int32_t>(Imm->ConstVal);
    int64_t Next;
    if (Subtract ? llvm::SubOverflow(Acc, Delta, Next)
                 : llvm::AddOverflow(Acc, Delta, Next))
      return std::nullopt;
    Acc = Next;
    Cur = Base;
  }
  return std::nullopt;
}

bool HighCWriter::isRegistrationEstablisherFrame(const MedVar &V) const {
  return InEHClauseBody && Opts.TheArch == Arch::X86 && CurrentFunc &&
         CurrentFunc->ExceptionMetadata &&
         CurrentFunc->ExceptionMetadata->Registration &&
         V.Kind == MedVar::Reg && V.SSAVer == 0 && V.RenameTag < 0 &&
         V.RegOff == getTargetRegInfo(Opts.TheArch).FramePointer;
}

std::optional<int64_t>
HighCWriter::certifiedFrameStorageDisplacement(const HighExpr &E) const {
  // frameDisplacement also has a display-only heuristic for an unassigned
  // SSA-0 value. That is insufficient to redirect a real memory address into
  // stack_storage. Check the root in the same walk that accumulates its offset.
  return frameDisplacement(E, /*RequireKnownRoot=*/true);
}

bool HighCWriter::frameStorageAlignmentHolds(const HighExpr &Call) const {
  if (!CurrentFunc || Call.IntrinsicId != Intrinsic::RequireAligned ||
      Call.Operands.size() != 2 || !Call.Operands[0] || !Call.Operands[1] ||
      Call.Operands[1]->Kind != ExprKind::Const ||
      Call.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return false;
  const uint64_t Bytes = Call.Operands[1]->ConstVal;
  if (Bytes == 0 || (Bytes & (Bytes - 1)) != 0 ||
      Bytes > kSyntheticStackAlignment)
    return false;
  // A guard on a proven entry-relative address tests the original SP, not
  // the location the C compiler will choose for a scalar. Only an actual
  // synthetic frame can supply alignment beyond the ABI guarantee.
  if ((!FrameStorageActive || !ProjectFrameAliasesIntoStorage) &&
      Bytes > guaranteedEntryStackAlignment(Opts.TheArch, Opts.Format,
                                            CurrentFunc->EntryKind))
    return false;
  const auto Disp = certifiedFrameStorageDisplacement(*Call.Operands[0]);
  if (!Disp)
    return false;
  // The storage is aligned to the synthetic stack alignment, and the entry
  // stack pointer sits at its residue above an aligned lower part.
  const uint64_t Residue = syntheticEntryStackResidue(Opts.TheArch, Opts.Format,
                                                      CurrentFunc->EntryKind);
  // Bytes is a power of two: the unsigned sum preserves its low bits even
  // when a signed displacement plus the entry residue would overflow.
  return ((static_cast<uint64_t>(*Disp) + Residue) & (Bytes - 1)) == 0;
}

bool HighCWriter::imageAddressAlignmentHolds(const HighExpr &Call) const {
  // The linker still places the sections of an object file.
  if (!Opts.Image || Opts.Image->IsRelocatable ||
      Call.IntrinsicId != Intrinsic::RequireAligned ||
      Call.Operands.size() < 2 || !Call.Operands[0] || !Call.Operands[1] ||
      Call.Operands[1]->Kind != ExprKind::Const ||
      Call.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return false;
  // A loader moves an image by whole pages. The object the address lies in
  // is declared with the alignment the check asks for (AlignedBytes).
  const uint64_t Bytes = Call.Operands[1]->ConstVal;
  if (!llvm::isPowerOf2_64(Bytes) || Bytes > kPageSize4K)
    return false;
  const auto Address = constAddress(*Call.Operands[0]);
  return Address && (*Address & (Bytes - 1)) == 0;
}

const HighFunc::VaStartForwarder *
HighCWriter::vaStartForwarder(const HighFunc &Func) const {
  if (!Func.VaStart || Func.SourceTypeHint)
    return nullptr;
  const auto &Va = *Func.VaStart;
  if (!Dbg && Va.Junk.empty())
    return &Va;

  // The decision is shared by declarations, definitions and calls. A cycle
  // through the calls checked by vaStartJunkPassed cannot prove the list safe.
  const auto [It, Inserted] = VaStartForwarders.try_emplace(&Func, false);
  if (!Inserted)
    return It->second ? &Va : nullptr;
  if (const auto Declared = debugFunction(Func)) {
    // gp_offset counts integer registers. A hidden result pointer, a record
    // split across registers or a floating parameter can make that count
    // differ from the position of the last named parameter in C.
    if (!Declared->IsVariadic || !Declared->takesParamsInOrder() ||
        Declared->Params.size() != Va.NamedParams)
      return nullptr;
    bindParams(Func);
    if (!ParamsPlaced)
      return nullptr;
    for (size_t I = 0; I < Va.NamedParams; ++I) {
      const auto Bound = debugParamBinding(Func, I);
      if (Bound.Index != static_cast<int>(I) || !Bound.Whole)
        return nullptr;
    }
  }
  if (!Va.Junk.empty() && vaStartJunkPassed(Func))
    return nullptr;
  It->second = true;
  return &Va;
}

bool HighCWriter::vaStartJunkPassed(const HighFunc &Func) const {
  const auto &Junk = Func.VaStart->Junk;
  bool Passed = false;
  std::function<void(const HighExpr &)> Visit = [&](const HighExpr &E) {
    if (Passed)
      return;
    if (E.Kind == ExprKind::Call && E.CallSiteAddr)
      for (auto It = Junk.lower_bound({E.CallSiteAddr, 0});
           It != Junk.end() && It->first == E.CallSiteAddr; ++It) {
        // Only past the parameters its callee's definition prints does a
        // call pass none of its operands: the ones printedCallOperands
        // lists, or else the first as many as the definition declares.
        const HighFunc *Defined = calledDefinition(E);
        const std::vector<size_t> Printed = printedCallOperands(E);
        if (!Defined || Defined->SourceTypeHint ||
            (Printed.empty() ? It->second < emittedParamCount(*Defined)
                             : llvm::is_contained(Printed, It->second))) {
          Passed = true;
          return;
        }
      }
    E.forEachChildExpr([&](const ExprPtr &Child) {
      if (Child)
        Visit(*Child);
    });
  };
  walkStmts(Func.Body, [&](const HighStmt &S) {
    forEachExprAndFilter(S, [&](const ExprPtr &E) {
      if (E)
        Visit(*E);
    });
  });
  return Passed;
}

bool HighCWriter::vaStartStatement(const HighStmt &Stmt) const {
  const HighFunc::VaStartForwarder *Va = currentVaStart();
  if (!Va)
    return false;
  ExprPtr Address;
  bool Check = false;
  if (Stmt.Kind == StmtKind::Store)
    Address = Stmt.StoreAddr;
  else if (Stmt.Kind == StmtKind::Assign && Stmt.Dst &&
           Stmt.Dst->Kind == ExprKind::Load && Stmt.Dst->Operands.size() == 1)
    Address = Stmt.Dst->Operands[0];
  else if (Stmt.Kind == StmtKind::Call && Stmt.CallExpr &&
           Stmt.CallExpr->IntrinsicId == Intrinsic::RequireAligned &&
           !Stmt.CallExpr->Operands.empty()) {
    Address = Stmt.CallExpr->Operands[0];
    Check = true;
  }
  if (!Address)
    return false;
  const auto Disp = certifiedFrameStorageDisplacement(*Address);
  if (!Disp)
    return false;
  // recognizeVaStartForwarder proved every write to these is va_start's.
  const bool InSaveArea =
      *Disp >= Va->SaveArea &&
      *Disp < Va->SaveArea + HighFunc::VaStartForwarder::SaveAreaBytes;
  if (Check)
    return InSaveArea;
  return InSaveArea || *Disp >= 0 ||
         (*Disp >= Va->VaList &&
          *Disp < Va->VaList + HighFunc::VaStartForwarder::VaListBytes);
}

bool HighCWriter::reachesFrameThroughIndex(const HighExpr &E) const {
  if (E.Kind != ExprKind::BinOp)
    return false;
  // A choice between whole addresses (`csel x8, x9, x10, ne`, or a run-time
  // mask `(p & m) | (&slot & ~m)`) reaches whichever it picks.  C takes a
  // named slot's address for it; only a choice of other frame bytes is an
  // index.
  const auto ChoosesFrameBytes = [&](const ExprPtr &Operand) {
    return Operand && certifiedFrameStorageDisplacement(*Operand) &&
           !namedFrameSlot(*Operand);
  };
  if (E.Op == NdOp::SELECT)
    return E.Operands.size() == 3 && (ChoosesFrameBytes(E.Operands[1]) ||
                                      ChoosesFrameBytes(E.Operands[2]));
  // A frame address plus a run-time index (`&buf[i]`), or one with the index
  // inserted into its bits (AArch64 `bfi x10, x9, #2, #2` over `mov x10, sp`
  // is `(sp & ~12) | i << 2`).
  if ((E.Op != NdOp::INT_ADD && E.Op != NdOp::INT_SUB &&
       E.Op != NdOp::INT_AND && E.Op != NdOp::INT_OR &&
       E.Op != NdOp::INT_XOR) ||
      E.Operands.size() != 2 || !E.Operands[0] || !E.Operands[1] ||
      certifiedFrameStorageDisplacement(E))
    return false;
  if (E.Op == NdOp::INT_AND) {
    bool ConstantMask = false;
    for (const ExprPtr &Operand : E.Operands)
      if (const HighExpr *Mask = unwrapIntegerView(Operand.get());
          Mask && Mask->Kind == ExprKind::Const && E.Type && E.Type->Size) {
        ConstantMask = true;
        // A mask clearing only low bits aligns the address (`and rsp,
        // -32`); it selects no frame bytes by a run-time value.
        const uint64_t Width = E.Type->Size >= 8
                                   ? UINT64_MAX
                                   : (UINT64_C(1) << (8 * E.Type->Size)) - 1;
        const uint64_t Cleared = ~Mask->ConstVal & Width;
        if ((Cleared & (Cleared + 1)) == 0)
          return false;
      }
    if (!ConstantMask)
      return ChoosesFrameBytes(E.Operands[0]) ||
             ChoosesFrameBytes(E.Operands[1]);
  }
  return certifiedFrameStorageDisplacement(*E.Operands[0]) ||
         certifiedFrameStorageDisplacement(*E.Operands[1]);
}

std::optional<std::string>
HighCWriter::namedFrameSlot(const HighExpr &E, const TypeRef &Access) const {
  const auto Disp = frameDisplacement(E);
  if (!Disp)
    return std::nullopt;
  const auto It = FrameSlots.find(*Disp);
  if (It == FrameSlots.end())
    return std::nullopt;
  const NamedFrameSlot &Slot = It->second;
  const bool Narrow =
      Access && Access->Size && Slot.Type && Access->Size < Slot.Type->Size;
  if (!Slot.Interior.empty())
    return Narrow
               ? "(*(" + memoryTypeName(Access) + " *)((char *)&" + Slot.Outer +
                     " + " + std::to_string(Slot.OuterOffset) + "))"
               : Slot.Interior;
  if (Narrow)
    return "(*(" + memoryTypeName(Access) + " *)&" + Slot.Name + ")";
  return Slot.Name;
}

bool HighCWriter::isNamedFrameMemory(const HighExpr &E) const {
  if ((E.Kind == ExprKind::Load || E.Kind == ExprKind::Store) &&
      !E.Operands.empty() && E.Operands[0] && namedFrameSlot(*E.Operands[0]))
    return true;
  if (E.Kind == ExprKind::Addr && !E.Operands.empty() && E.Operands[0] &&
      E.Operands[0]->Kind == ExprKind::Load &&
      !E.Operands[0]->Operands.empty() && E.Operands[0]->Operands[0] &&
      namedFrameSlot(*E.Operands[0]->Operands[0]))
    return true;
  return false;
}

std::string HighCWriter::exprStr(const HighExpr &E, int ParentPrec,
                                 MemoryLoadDestination *Destination,
                                 bool InInitializer) {
  // A throw's ThrowInfo, which the C states again with addresses
  // (collectMsvcExceptionReferences).
  if (!MsvcThrowOperands.empty() && CurrentFunc)
    if (const auto Throw = MsvcThrowOperands.find(&E);
        Throw != MsvcThrowOperands.end())
      return "(uintptr_t)neverd_eh_msvc_throw_info(&" +
             msvcThrowDescriptor(Throw->second) + ")";
  PrintedIntegerTypes.erase(&E);
  UntypedArithmeticTexts.erase(&E);
  AddressNumberTexts.erase(&E);
  UnsignedCarrierTexts.erase(&E);
  WiderMemberTexts.erase(&E);
  DeclaredResultTexts.erase(&E);
  // A load or call feeding the index still addresses its own objects.
  std::optional<llvm::SaveAndRestore<bool>> Flat;
  if (InSegmentOffset &&
      (E.Kind == ExprKind::Load || E.Kind == ExprKind::Store ||
       E.Kind == ExprKind::Call))
    Flat.emplace(InSegmentOffset, false);
  std::string Text = exprStrImpl(E, ParentPrec, Destination, InInitializer);
  // C has no bitwise, shift, multiplicative or remainder operator on a
  // pointer: a local the text declares one, a pointer member or element, or
  // an object's address is the address it holds as an integer there.
  if (IntegerViewOperands.count(&E) &&
      (llvm::StringRef(Text).starts_with("&") || printsPointer(E, Text) ||
       printsPointerElement(E, Text))) {
    Text = "(uintptr_t)" + castOperand(Text);
    if (getTargetRegInfo(Opts.TheArch).PointerSize == sizeof(uint64_t))
      PrintedIntegerTypes[&E] = {sizeof(uint64_t), false};
    else
      AddressNumberTexts.insert(&E);
    return SourceRecorder && CurrentFunc
               ? SourceRecorder->expression(CurrentFunc->Entry, E,
                                            std::move(Text))
               : std::move(Text);
  }
  // A local's name has its declared type.
  std::string Storage;
  if (const llvm::StringRef Name = plainText(Text, Storage);
      !Name.empty() && (llvm::isAlpha(Name.front()) || Name.front() == '_'))
    if (const auto Declared = DeclaredCTypes.find(Name.str());
        Declared != DeclaredCTypes.end()) {
      // A floating local HighIR reads as the integer of its register, or an
      // integer one it reads as floating, gives its bits: find's double
      // `v2` passes to the state helper of addsd as the bits it holds.
      if ((E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi ||
           E.Kind == ExprKind::Load) &&
          E.Type)
        if (auto Bits = reinterpretedBits(E.Type, Declared->second, Text)) {
          if (isPlainInteger(E.Type))
            PrintedIntegerTypes[&E] = {E.Type->Size, E.Type->IsSigned};
          Text = std::move(*Bits);
          return SourceRecorder && CurrentFunc
                     ? SourceRecorder->expression(CurrentFunc->Entry, E,
                                                  std::move(Text))
                     : std::move(Text);
        }
      if (isPlainInteger(Declared->second))
        PrintedIntegerTypes[&E] = {Declared->second->Size,
                                   Declared->second->IsSigned};
    }
  // Loads forwarded into returns or call operands need the same byte comment
  // as an explicit assignment. Attach it at the expression owner, after type
  // inference, so statement folding cannot discard the only visible text.
  if (Opts.EmitComments && E.Kind == ExprKind::Load &&
      E.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
      E.Operands.size() == 1 && E.Operands[0])
    if (const auto Address = constAddress(*E.Operands[0]))
      if (const auto Comment = imageStringComment(Opts.Image, *Address))
        Text += " /* " + *Comment + " */";
  return SourceRecorder && CurrentFunc
             ? SourceRecorder->expression(CurrentFunc->Entry, E,
                                          std::move(Text))
             : std::move(Text);
}

std::optional<std::string>
HighCWriter::reinterpretedBits(const TypeRef &To, const TypeRef &From,
                               const std::string &Text) const {
  auto Floating = [](const TypeRef &Type) {
    return Type && Type->Kind == NdTypeKind::Float &&
           (Type->Size == 4 || Type->Size == 8);
  };
  auto Integer = [](const TypeRef &Type) {
    return Type && Type->Kind == NdTypeKind::Int && !Type->IsEnum;
  };
  // The bits of a floating value, which the text casts back: the value.  A
  // call's result HighIR leaves untyped prints so too.
  if (Floating(To) && (!From || Integer(From))) {
    const std::string Unsigned = typeToC(NdType::makeInt(To->Size, false));
    const std::string Prefix = "__builtin_bit_cast(" + Unsigned + ", ";
    if (llvm::StringRef(Text).starts_with(Prefix) && Text.back() == ')') {
      int Depth = 0;
      size_t Close = std::string::npos;
      for (size_t I = Prefix.find('('); I < Text.size(); ++I)
        if (Text[I] == '(')
          ++Depth;
        else if (Text[I] == ')' && --Depth == 0) {
          Close = I;
          break;
        }
      if (Close + 1 == Text.size())
        return Text.substr(Prefix.size(), Close - Prefix.size());
    }
    if (!From || From->Size != To->Size)
      return std::nullopt;
    return scalarBitView(*this, To, NdType::makeInt(To->Size, false),
                         "(" + Unsigned + ")(" + Text + ")");
  }
  // A floating value's bits as an integer at least as wide: the vector
  // register a double fills reads as its integer, zero past the double, as
  // the local holds no more.
  if (!Floating(From) || !Integer(To) || To->Size < From->Size)
    return std::nullopt;
  // A name has its type already; another text converts to it first.
  const bool Name =
      !Text.empty() && (llvm::isAlpha(Text.front()) || Text.front() == '_') &&
      llvm::all_of(Text, [](char C) { return llvm::isAlnum(C) || C == '_'; });
  const std::string Value =
      Name ? Text : "(" + typeToC(From) + ")(" + Text + ")";
  if (To->Size == From->Size)
    return scalarBitView(*this, To, From, Value);
  return "(" + typeToC(To) + ")" +
         scalarBitView(*this, NdType::makeInt(From->Size, false), From, Value);
}

std::string HighCWriter::exprStrImpl(const HighExpr &E, int ParentPrec,
                                     MemoryLoadDestination *Destination,
                                     bool InInitializer) {
  // What a thunk's call reads in place of an operand is a field of its
  // argument record, with the operand's type, and no value of the function.
  if (!SubstitutedVarNames.empty() && E.Kind == ExprKind::Var &&
      E.Var.Kind == MedVar::Temp)
    if (auto It = SubstitutedVarNames.find(E.Var.Id);
        It != SubstitutedVarNames.end())
      return It->second;
  // On a 64-bit target the source is built on a 64-bit host, where a
  // pointer converted to uintptr_t is the unsigned 64-bit integer already.
  auto PointerInteger = [&](std::string Text) {
    if (getTargetRegInfo(Opts.TheArch).PointerSize != sizeof(uint64_t)) {
      AddressNumberTexts.insert(&E);
      return Text;
    }
    return typedText(E, std::move(Text), sizeof(uint64_t), /*IsSigned=*/false);
  };
  static thread_local int Depth = 0;
  struct Guard {
    int &D;
    Guard(int &D_) : D(D_) { ++D; }
    ~Guard() { --D; }
  };
  Guard G(Depth);
  if (Depth > limits::kMaxCExprPrintDepth)
    return "(0 /* truncated: expr too deep */)";

  switch (E.Kind) {
  case ExprKind::IncomingStack:
    return llvm::formatv(c_stack::kNativeEntryValue.data(),
                         c_stack::kNativeEntrySPName)
        .str();
  case ExprKind::EntryRegister:
    if ((Opts.TheArch == Arch::X64 || Opts.TheArch == Arch::X86) &&
        Opts.Format == BinaryFormat::ELF && CurrentFunc &&
        E.EntryVA == CurrentFunc->Entry && E.EntryFunctionVA == E.EntryVA &&
        E.Var.Kind == MedVar::Reg && E.Var.SSAVer == 0 && E.Operands.empty() &&
        E.Type && E.Type->Size == E.Var.Size)
      return renderX86LinuxEntry(Opts.TheArch, E.Var.RegOff, E.Var.Size);
    if (Opts.Format == BinaryFormat::COFF && CurrentFunc &&
        c_stub::isStartupCapture(Opts.TheArch, *CurrentFunc, E))
      return c_stub::startupValue(Opts.TheArch, E.Var.RegOff, E.Var.Size);
    return registrationEntryExpression(E);
  case ExprKind::Var:
  case ExprKind::Phi: {
    // HighIR arithmetic still operates on machine bytes when source type
    // recovery gives an ABI parameter a pointed-to type.  Convert the value
    // before any operation: casting the final load address is too late to
    // prevent C's element-scaled pointer arithmetic.  Consult the declaration
    // because a machine-width expression can retain its original integer type.
    auto DeclaredType = declaredParamType(E.Var);
    const HighParam *DeclaredParameter =
        DeclaredType ? &CurrentFunc->Params[E.Var.Id] : nullptr;
    const bool MIPSFullGPR = isMIPS64(Opts.TheArch) &&
                             Opts.Format == BinaryFormat::ELF &&
                             E.Var.Size == 8;
    const std::string RawName = varName(E.Var);
    std::string Name = copyForwardName(RawName);
    // A copy forwarded to a parameter prints as that parameter, so it has
    // the parameter's declared type.
    if (!DeclaredType && CurrentFunc)
      for (size_t I = 0; I < CurrentFunc->Params.size(); ++I) {
        const HighParam &Param = CurrentFunc->Params[I];
        MedVar Parameter;
        Parameter.Kind = MedVar::Param;
        Parameter.Id = static_cast<int>(I);
        if (Param.Name == Name ||
            (MIPSFullGPR && rawVarName(Parameter) == Name)) {
          DeclaredType = emittedParamType(*CurrentFunc, I);
          DeclaredParameter = &Param;
          break;
        }
      }
    if (auto Place = placeVarText(E, ParentPrec))
      return *Place;
    const HighExpr *Forwarded = nullptr;
    if (auto Printed = printedForwardedVar(Name, ParentPrec, &Forwarded);
        Printed != Name) {
      // The definition printed in place keeps the type of its own text;
      // arithmetic of no known type reads as C converts its operands.
      if (Forwarded) {
        // Forwarding removes the floating local, not the integer view of
        // its register. Reading the call's bits is not an FP conversion.
        if (Forwarded->Kind == ExprKind::Call && isPlainFloat(Forwarded->Type))
          if (auto Bits = reinterpretedBits(E.Type, Forwarded->Type, Printed))
            return typedText(E, std::move(*Bits), E.Type->Size,
                             E.Type->IsSigned);
        if (const auto Typed = printedIntegerType(*Forwarded))
          PrintedIntegerTypes[&E] = *Typed;
        else if (printsIntegerArithmetic(*Forwarded))
          UntypedArithmeticTexts.insert(&E);
        else if (AddressNumberTexts.count(Forwarded))
          AddressNumberTexts.insert(&E);
      }
      return Printed;
    }
    if (std::string Unknown = unknownVarUse(E, Name, RawName); !Unknown.empty())
      return Unknown;
    if (auto Slot = frameSlotVarText(E))
      return *Slot;
    // The C declaration is a logical value; a full GPR use observes the
    // ABI carrier. n32/n64 sign-extend even unsigned 32-bit integer
    // parameters. Keep narrow uses narrow so an explicit zero extension
    // still observes only the logical low word. Stack padding is not a GPR.
    const bool MIPSWordParameter =
        MIPSFullGPR && DeclaredType && DeclaredParameter &&
        llvm::is_contained(getTargetRegInfo(Opts.TheArch)
                               .integerArgumentLayout(Opts.Format)
                               .Registers,
                           DeclaredParameter->RegOff);
    if (MIPSWordParameter && DeclaredType->Kind == NdTypeKind::Int &&
        DeclaredType->Size == 4)
      return typedText(E, "(int64_t)(int32_t)" + Name, 8, true);
    if (pointerNeedsIntegerView(DeclaredType)) {
      if (MIPSWordParameter && hasMIPS32BitAddressIn64BitGPR(Opts.TheArch))
        return typedText(E, "(int64_t)(intptr_t)" + Name, 8, true);
      return PointerInteger("(uintptr_t)" + Name);
    }
    if (isSourceAArch64VectorType(DeclaredType))
      return "__builtin_bit_cast(" +
             typeToC(
                 NdType::makeInt(DeclaredType->Size, DeclaredType->IsSigned)) +
             ", " + Name + ")";
    if (const auto Bits = floatParameterBits(E, E.Type))
      return isPlainInteger(E.Type)
                 ? typedText(E, *Bits, E.Type->Size, E.Type->IsSigned)
                 : *Bits;
    return Name;
  }
  case ExprKind::Const: {
    if (InSegmentOffset)
      return constStr(E.ConstVal, E.Type);
    // The address of an object's bytes, as the integer or the pointer the
    // expression is.  An integer the machine computes with stays an
    // integer: `~` or a multiplication takes no pointer.
    const auto BackingAddress = [&](const std::string &Backing) {
      if (E.Type && E.Type->Kind == NdTypeKind::Int && !E.Type->IsEnum)
        return E.Type->Size == sizeof(uint64_t) && !E.Type->IsSigned &&
                       getTargetRegInfo(Opts.TheArch).PointerSize ==
                           sizeof(uint64_t)
                   ? typedText(E, "(uintptr_t)" + Backing, E.Type->Size,
                               /*IsSigned=*/false)
                   : "(" + typeToC(E.Type) + ")(uintptr_t)" + Backing;
      return IntegerViewOperands.count(&E)
                 ? PointerInteger("(uintptr_t)" + Backing)
                 : Backing;
    };
    // The addresses a walk's cursor starts at and the one it is compared
    // with are addresses of the object walked, one past its end among them,
    // whatever else names their bytes (WalkAddresses): a string, a named
    // object, the next section.
    if (const auto Walk = WalkAddresses.find(&E); Walk != WalkAddresses.end()) {
      if (const auto Address =
              imageBackingAddressWith(E.ConstVal, Walk->second))
        return BackingAddress(*Address);
      throw std::runtime_error(
          "HighC cannot name the object a walk and its bound are in");
    }
    if (E.ConstProvenance == ConstantAddressProvenance::DataAddress &&
        E.AddressOwnerVA == E.ConstVal)
      if (auto Label = TextLabels.find(E.ConstVal); Label != TextLabels.end())
        return PointerInteger("(uintptr_t)" +
                              ExternalDataNames.at(Label->second));
    if (E.ConstProvenance == ConstantAddressProvenance::DataAddress &&
        E.AddressOwnerVA != InvalidVA && Opts.Image &&
        Opts.Image->X86LinuxSites)
      if (const auto *Name = Opts.Image->X86LinuxSites->sectionLabel(
              E.AddressOwnerVA, E.ConstVal))
        return PointerInteger("(uintptr_t)" + ExternalDataNames.at(*Name));
    if (const auto *Page = linuxLinkerAddress(
            Opts.Image, E.ConstVal, E.Type ? E.Type->Size : 0,
            E.ConstProvenance, E.AddressOwnerVA)) {
      const auto &Name = ExternalDataNames.at(Page->Name);
      if (Page->Addend) {
        const auto Address =
            "&" + Name + "[" + std::to_string(Page->Addend) + "]";
        return PointerArgumentOperands.count(&E)
                   ? Address
                   : PointerInteger("(uintptr_t)" + Address);
      }
      return PointerArgumentOperands.count(&E)
                 ? Name
                 : PointerInteger("(uintptr_t)" + Name);
    }
    // A page-aligned boot variable can reach a join both through ADRP
    // and through its folded address. Reuse the exact object already
    // accessed at that width so both arms load the same runtime word.
    if (E.ConstProvenance == ConstantAddressProvenance::AddressFragment &&
        E.Type && E.Type->Size == 8 && E.AddressOwnerVA == InvalidVA &&
        E.ConstVal % 4096 == 0 && Opts.Image &&
        Opts.Image->AArch64LinuxKernel) {
      const auto [Begin, End] =
          Opts.Image->AArch64LinuxKernel->ReadOnlyAfterInit;
      if (E.ConstVal >= Begin && E.ConstVal < End && End - E.ConstVal >= 8) {
        const auto It = ImageObjects.find(E.ConstVal);
        if (It != ImageObjects.end() && It->second.AddressTaken &&
            It->second.MemoryWidths.contains(8)) {
          const auto *Sym = imageSymbolAt(E.ConstVal);
          if (Sym && !Sym->IsFunc && Sym->Size == 8)
            if (auto Name = imageObjectName(E.ConstVal))
              return PointerInteger("(uintptr_t)&" + *Name);
        }
      }
    }
    // Numeric equality with a collected global or string is not pointer
    // provenance. A number stays one even when another memory use materializes
    // an object at the same image VA.
    // LOAD/STORE addresses use addrStr() separately to project actual memory.
    if (isPlainNumber(E))
      return constStr(E.ConstVal, E.Type);
    // Another function can materialize a shared backing at zero. Neither
    // null nor a number that coincides with a per-CPU offset names that
    // backing. Keep explicit addresses and relocation owners distinct.
    if (E.ConstProvenance == ConstantAddressProvenance::Unknown &&
        E.AddressOwnerVA == InvalidVA &&
        (!E.ConstVal ||
         (Opts.Image && isLinkedPerCpuOffset(*Opts.Image, E.ConstVal))))
      return constStr(E.ConstVal, E.Type);
    // A narrow integer occurrence is not a complete machine pointer. Its
    // bits may coincide with an image string, including after a register
    // slice feeds a byte/halfword store. Preserve the integer unless this
    // occurrence already carries explicit address provenance; memory-address
    // contexts still use addrStr() to project their actual storage.
    if (E.ConstProvenance == ConstantAddressProvenance::Unknown && E.Type &&
        E.Type->Kind == NdTypeKind::Int &&
        E.Type->Size < getTargetRegInfo(Opts.TheArch).PointerSize)
      return constStr(E.ConstVal, E.Type);
    // A static Go closure is the unit's word holding the translated function
    // (collectGoStaticClosures), which the image's copy of it is not.
    if (const auto Closure = GoStaticClosures.find(E.ConstVal);
        Closure != GoStaticClosures.end()) {
      const std::string Address = "&" + Closure->second.Name;
      if (PointerArgumentOperands.count(&E))
        return Address;
      if (E.Type && E.Type->Kind == NdTypeKind::Int) {
        if (!E.Type->IsSigned && !E.Type->IsEnum &&
            E.Type->Size == sizeof(uint64_t))
          return typedText(E, "(uintptr_t)" + Address, E.Type->Size,
                           /*IsSigned=*/false);
        return "(" + typeToC(E.Type) + ")(uintptr_t)(" + Address + ")";
      }
      return IntegerViewOperands.count(&E)
                 ? PointerInteger("(uintptr_t)" + Address)
                 : Address;
    }
    // A relocation that names an object and subtracts from it (i386
    // `SA@GOTOFF - 1` for `SA[i - 1]`) leaves an address before the object's
    // section: the object's address less the distance, whatever lies at the
    // address itself.
    if (auto Anchored = anchoredOwnerAddress(E)) {
      if (E.Type &&
          (E.Type->Kind == NdTypeKind::Ptr ||
           (E.Type->Kind == NdTypeKind::Int &&
            (E.Type->IsSigned ||
             E.Type->Size != getTargetRegInfo(Opts.TheArch).PointerSize))))
        return "(" + typeToC(E.Type) + ")" + *Anchored;
      return PointerInteger(*Anchored);
    }
    // An interior field may start with printable bytes followed by zero.
    // That does not bound accesses to the same field in subsequent records.
    if (IndexedAddressOperand == &E)
      if (auto Backing = ownedImageBackingAddress(E))
        return BackingAddress(*Backing);
    // A string an aligned access reads is its aligned object instead.
    const auto Aligned = ImageObjects.find(E.ConstVal);
    // The parameter fixes the element width before generic string guessing:
    // "C\0next\0" is a valid narrow string even though it is not wide text.
    std::optional<std::string> Literal;
    if (NarrowStringOperands.count(&E))
      Literal = imageStringLiteral(Opts.Image, E.ConstVal,
                                   /*AllowEmpty=*/false, /*Narrow=*/true,
                                   SharedRelocations, &SymbolSizes);
    if (!Literal)
      Literal = stringLiteral(E.ConstVal);
    if (!Literal) {
      if (auto Interior = literalInterior(E.ConstVal))
        return LiteralAddressOperands.count(&E)
                   ? PointerInteger("(uintptr_t)" + *Interior)
                   : *Interior;
    } else if (!objectOutgrowsLiteral(E.ConstVal, *Literal) &&
               (Aligned == ImageObjects.end() ||
                (Aligned->second.alignment() <= 1 &&
                 !Aligned->second.Compared &&
                 !(Aligned->second.AddressTaken && Aligned->second.String &&
                   Opts.Image && Opts.Image->X86LinuxSites)))) {
      return LiteralAddressOperands.count(&E)
                 ? PointerInteger("(uintptr_t)" + *Literal)
                 : *Literal;
    }
    // Preserve the existing exact-object spelling, but do not turn an
    // unrelated numeric immediate that happens to lie inside a backing range
    // into an address.
    // A bitwise, shift or multiplicative operator takes the address as an
    // integer; C has no such operator on a pointer.
    if (notesImageObject(E.ConstVal) ||
        E.ConstProvenance == ConstantAddressProvenance::Address ||
        E.ConstProvenance == ConstantAddressProvenance::DataAddress)
      if (auto Backing = ownedImageBackingAddress(E)) {
        // The address of a part of a declared object is that part's.
        if (declaredObjectAt(E.ConstVal) &&
            Backing == imageBackingAddress(E.ConstVal))
          if (const auto Part = declaredPartAddress(E.ConstVal))
            return BackingAddress(Part->Text);
        return BackingAddress(*Backing);
      }
    if (auto Name = imageObjectName(E.ConstVal)) {
      // An array is its own address in C, which a string parameter takes.
      const auto Object = ImageObjects.find(E.ConstVal);
      const bool Array = Object != ImageObjects.end() && Object->second.String;
      if (Array && PointerArgumentOperands.count(&E))
        return *Name;
      const std::string Address = Array ? *Name : "&" + *Name;
      // Replacing a machine integer address with a C object pointer must
      // preserve the expression's integer type (for example, a block
      // descriptor address stored through a uint64_t memory helper).
      if (E.Type && E.Type->Kind == NdTypeKind::Int) {
        // A 64-bit target's source is built on a 64-bit host, where uintptr_t
        // is that unsigned integer already.
        if (!E.Type->IsSigned && !E.Type->IsEnum &&
            E.Type->Size == sizeof(uint64_t) &&
            getTargetRegInfo(Opts.TheArch).PointerSize == sizeof(uint64_t))
          return typedText(E, "(uintptr_t)" + Address, E.Type->Size,
                           /*IsSigned=*/false);
        return "(" + typeToC(E.Type) + ")(uintptr_t)(" + Address + ")";
      }
      return IntegerViewOperands.count(&E)
                 ? PointerInteger("(uintptr_t)" + Address)
                 : Address;
    }
    // A function's address prints as the function, whose designator C
    // converts to its address; it keeps the integer type the machine moves.
    if (const auto Key = isAddressProvenance(E.ConstProvenance)
                             ? functionAddressKey(E)
                             : std::nullopt;
        Key)
      if (const auto Function = FunctionAddressNames.find(*Key);
          Function != FunctionAddressNames.end()) {
        const std::string Identifier =
            functionAddressIdentifier(Function->second);
        if (PointerArgumentOperands.count(&E))
          return Identifier;
        if (E.Type && E.Type->Kind == NdTypeKind::Int)
          return "(" + typeToC(E.Type) + ")(uintptr_t)" + Identifier;
        return IntegerViewOperands.count(&E) ? "(uintptr_t)" + Identifier
                                             : Identifier;
      }
    return constStr(E.ConstVal, E.Type);
  }
  case ExprKind::Undef:
    if (auto Input = Win64CallStackInput::from(E.Var)) {
      if (Opts.PrecallMemory != Win64PrecallMemory::None &&
          (!CurrentFunc || CurrentFunc->Entry != Opts.PrecallEntry))
        throw std::invalid_argument(
            "original_call_state cannot bind another function's stack");
      const auto Text = win64CallStackInputText(*Input, Opts.PrecallMemory);
      return E.Type && E.Type->Kind == NdTypeKind::Ptr
                 ? "(" + typeToC(E.Type) + ")(uintptr_t)" + Text
                 : Text;
    }
    // An observed unknown value has no recovered semantics. Fail at this
    // use; an unchosen conditional operand must not fail eagerly.
    return unknownValueText(E, "value");
  case ExprKind::BinOp:
    if (E.Op == NdOp::INT_AND)
      if (const auto Field = bitFieldRead(E))
        return *Field;
    if (ProjectFrameAliasesIntoStorage)
      if (const auto Disp = certifiedFrameStorageDisplacement(E))
        return frameAddressText(E, *Disp);
    if (auto Slot = namedFrameSlot(E))
      return IntegerViewOperands.count(&E)
                 ? PointerInteger("(uintptr_t)&" + *Slot)
                 : "&" + *Slot;
    if (auto Member = typedMemberAddress(E))
      return "&" + *Member;
    if (auto Element = declaredElementAddress(E))
      return Element->Text;
    return renderBinOp(E, ParentPrec);
  case ExprKind::UnaryOp:
    return renderUnaryOp(E, ParentPrec);
  case ExprKind::Load: {
    if (CurrentFunc && E.Operands.size() == 1 &&
        isSwiftErrorEntrySlot(*CurrentFunc, E.Operands.front()) && E.Type &&
        E.Type->Kind == NdTypeKind::Ptr && E.Type->Size == 8 &&
        E.MemoryOrdering == NdMemoryOrdering::None &&
        E.MemoryAddressSpace == NdMemoryAddressSpace::Default)
      return "(*" + varName(E.Operands.front()->Var) + ")";
    if (E.Operands.empty())
      return "/* bad load */";
    if (E.SourceObservedLoad)
      return "(" + observedObjectText(E.Type, *E.Operands[0], false) + ")";
    // A plain access through an integer alias has exactly the alias's type:
    // `*(_QWORD *)p` is a uint64_t.
    auto Access = [&](std::string Text) {
      if (!isPlainInteger(E.Type) ||
          E.MemoryOrdering != NdMemoryOrdering::None ||
          E.MemoryAddressSpace != NdMemoryAddressSpace::Default)
        return Text;
      return typedText(E, std::move(Text), E.Type->Size, E.Type->IsSigned);
    };
    if (const auto Address = immutableSlotAddress(E))
      return "(" + typeToC(E.Type) + ")" + *Address;
    // A member or an element has the type its record declares.
    const auto Declared = [&](std::string Text, const TypeRef &Type) {
      if (const auto Bits = reinterpretedBits(E.Type, Type, Text))
        return Access(*Bits);
      return isPlainInteger(Type)
                 ? typedText(E, std::move(Text), Type->Size, Type->IsSigned)
                 : Text;
    };
    const auto LowPart = [&](std::string Wider) {
      std::string Text = "(" + typeToC(E.Type) + ")" + castOperandText(Wider);
      WiderMemberTexts[&E] = std::move(Wider);
      return typedText(E, std::move(Text), E.Type->Size, E.Type->IsSigned);
    };
    MemoryTarget Target = MemoryTarget::Raw;
    if (E.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
      if (auto VA = constAddress(*E.Operands[0])) {
        // A section backing contains the on-disk import lookup word. An
        // ordered read must perform that same access to the live slot.
        const bool ImportRead = E.Type && Opts.Image &&
                                E.Type->Size == Opts.Image->getPointerSize() &&
                                ImportDataSlotNames.count(*VA);
        if (ImportRead && E.MemoryOrdering != NdMemoryOrdering::None)
          return bareLoad(memoryLoadExpr(E.Type,
                                         "&" + ImportDataSlotNames.at(*VA),
                                         E.MemoryOrdering, E.MemoryAddressSpace,
                                         MemoryTarget::Raw, Destination),
                          ParentPrec);
        if (!ImportRead && imageBackingAddress(*VA)) {
          // A plain read of the image's read-only data is its value whether
          // a backing holds the bytes or none does, as a read no backing
          // covers folds below.  Instruction bytes are no image data, so a
          // read of code a program may rewrite keeps the backing's, and so
          // does a word the loader relocates (a MinGW `.refptr` slot), whose
          // value is the address the backing's initializer spells, not the
          // number the file holds.
          const uint16_t Size = E.Type ? E.Type->Size : 0;
          if (E.MemoryOrdering == NdMemoryOrdering::None)
            if (const auto Imm = foldReadonlyScalar(*VA, Size)) {
              if (const auto Float = floatConstantText(*Imm, E.Type))
                return *Float;
              return constStr(*Imm);
            }
          if (E.MemoryOrdering == NdMemoryOrdering::None &&
              declaredObjectAt(*VA)) {
            if (auto Member = loadedMemberAccess(E))
              return Declared(std::move(*Member), loadedMemberType(E));
            if (auto Wider = widerMemberRead(E))
              return LowPart(std::move(*Wider));
          }
          return Access(
              bareLoad(memoryLoadExpr(E.Type, addrStr(*E.Operands[0]),
                                      E.MemoryOrdering, E.MemoryAddressSpace,
                                      MemoryTarget::Image, Destination),
                       ParentPrec));
        }
        if (*VA == 0)
          Target = MemoryTarget::AbsoluteZero;
      }
    }
    if (E.MemoryOrdering == NdMemoryOrdering::None &&
        E.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
      if (auto Member = renderMemberAccess(
              *E.Operands[0], E.Type ? E.Type->Size : 0, accessClassOf(&E)))
        return Declared(std::move(*Member), loadedMemberType(E));
      if (auto Index = typedIndexAccess(
              *E.Operands[0], E.Type ? E.Type->Size : 0, accessClassOf(&E)))
        return Declared(Index->text(), Index->ElemType);
      if (auto Field = cxxCatchFieldAccess(*E.Operands[0]))
        return *Field;
    }
    std::string Addr = memoryAddress(*E.Operands[0], E.MemoryAddressSpace);
    if (E.MemoryOrdering == NdMemoryOrdering::None &&
        E.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
      if (auto Fwd = forwardedStoreValue(*E.Operands[0], Addr))
        return "(" + typeToC(E.Type) + ")(" + *Fwd + ")";
      bool ReadLowBytes = false;
      if (auto Slot = namedSlotLoadDisplay(E, &ReadLowBytes)) {
        if (ReadLowBytes)
          return LowPart(std::move(*Slot));
        return *Slot;
      }
      if (auto Member = frameRecordMemberValue(*E.Operands[0], E.Type))
        return Access(bareFrameRead(*Member, ParentPrec));
      // A data import's slot holds the import's address, which the read
      // takes: `(int64_t)__imp__commode`.
      if (const auto Slot =
              importDataSlotRead(*E.Operands[0], E.Type ? E.Type->Size : 0))
        if (const auto Name = ImportDataSlotNames.find(*Slot);
            Name != ImportDataSlotNames.end())
          return "(" + typeToC(E.Type) + ")" + Name->second;
      if (auto VA = constAddress(*E.Operands[0])) {
        const uint16_t Size = E.Type ? E.Type->Size : 0;
        if (auto Imm = foldReadonlyScalar(*VA, Size)) {
          // A float read from constant data is its value: the bits printed
          // as an integer would convert to another one.
          if (const auto Float = floatConstantText(*Imm, E.Type))
            return *Float;
          return constStr(*Imm);
        }
        if (auto Name = imageObjectName(*VA)) {
          // A string's pointer reads as the integer the machine loads where
          // no parameter takes it as the pointer it is.
          if (const auto Object = ImageObjects.find(*VA);
              Object != ImageObjects.end() && Object->second.PointsTo &&
              !PointerArgumentOperands.count(&E) && E.Type &&
              E.Type->Kind != NdTypeKind::Ptr)
            return "(" + typeToC(E.Type) + ")" + *Name;
          return *Name;
        }
      }
      if (auto Wider = widerMemberRead(E))
        return LowPart(std::move(*Wider));
      const TypeRef &AddressType = E.Operands[0]->Type;
      if (Target == MemoryTarget::Raw && AddressType &&
          AddressType->Kind == NdTypeKind::Ptr && AddressType->Pointee &&
          E.Type &&
          (E.Type->Kind != NdTypeKind::Int || E.Type->Size == 1 ||
           E.Type->Size == 2 || E.Type->Size == 4 || E.Type->Size == 8 ||
           E.Type->Size == 16 || E.Type->Size == 32 || E.Type->Size == 64) &&
          equalSourceTypes(AddressType->Pointee, E.Type))
        return Access(bareLoad(
            "(*(" + accessTypeName(E.Type) + " *)(" + Addr + "))", ParentPrec));
    }
    // Typed members, image objects and saved values above keep their own
    // types. Only the raw scalar access can take the consumer's view.
    if (Destination && Destination->IntegerView && UnalignedTypesWritten &&
        E.MemoryOrdering == NdMemoryOrdering::None &&
        E.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
      const auto &View = Destination->IntegerView;
      return typedText(E,
                       bareLoad(memoryLoadExpr(View, Addr, E.MemoryOrdering,
                                               E.MemoryAddressSpace, Target),
                                ParentPrec),
                       View->Size, View->IsSigned);
    }
    return Access(bareLoad(
        memoryLoadExpr(E.Type, Addr, E.MemoryOrdering, E.MemoryAddressSpace,
                       Target, Destination,
                       E.Operands[0]->Kind == ExprKind::Const &&
                               E.Operands[0]->Type &&
                               E.Operands[0]->Type->Size >= 4
                           ? std::optional<uint64_t>(E.Operands[0]->ConstVal)
                           : std::nullopt),
        ParentPrec));
  }
  case ExprKind::Store: {
    if (E.Operands.size() < 2)
      return "/* bad store */";
    std::string Addr = memoryAddress(*E.Operands[0], E.MemoryAddressSpace);
    std::string Val = exprStr(*E.Operands[1]);
    const auto Target = storeTarget(*E.Operands[0], E.MemoryAddressSpace);
    if (Target == MemoryTarget::Image &&
        (E.MemoryOrdering != NdMemoryOrdering::None ||
         !declaredObjectAddress(*E.Operands[0], /*AsValue=*/false) ||
         !typedMemberAccess(*E.Operands[0],
                            E.Operands[1]->Type ? E.Operands[1]->Type->Size : 0,
                            /*EnterNestedAtZero=*/true,
                            accessClassOf(E.Operands[1].get()))))
      return memoryStoreExpr(E.Operands[1]->Type, Addr, Val, E.MemoryOrdering,
                             E.MemoryAddressSpace, Target);
    if (E.MemoryOrdering == NdMemoryOrdering::None &&
        E.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
      if (auto Member = renderMemberAccess(
              *E.Operands[0],
              E.Operands[1] && E.Operands[1]->Type ? E.Operands[1]->Type->Size
                                                   : 0,
              accessClassOf(E.Operands[1].get()))) {
        const TypeRef MemberType =
            typedMemberType(*E.Operands[0], E.Operands[1]->Type->Size,
                            accessClassOf(E.Operands[1].get()));
        if (const auto Number = storedNumber(*E.Operands[1], MemberType))
          return *Member + " = " + *Number;
        return *Member + " = " +
               reinterpretedBits(MemberType, E.Operands[1]->Type, Val)
                   .value_or(Val);
      }
      if (auto Slot = namedFrameSlot(*E.Operands[0]))
        return *Slot + " = " + Val;
      if (auto Member = frameRecordMember(*E.Operands[0], E.Operands[1]->Type))
        return *Member + " = " +
               frameRecordStored(E.Operands[1]->Type, std::move(Val));
    }
    return memoryStoreExpr(E.Operands[1]->Type, Addr, Val, E.MemoryOrdering,
                           E.MemoryAddressSpace, Target);
  }
  case ExprKind::Call: {
    std::string Text = renderCallExpr(E);
    // A routine returning a pointer returns it in the integer register the
    // machine reads, as a function's address is one: arithmetic on it adds
    // bytes.  A call assigned to a variable has the variable's type.
    if (&E != StatementCall && (!E.Type || E.Type->Kind == NdTypeKind::Int))
      if (const libc::LibCPrototype *Prototype = calleePrototype(E);
          Prototype && libc::isPointerType(Prototype->Return))
        return E.Type && (E.Type->Size != pointerBytes(Opts.TheArch) ||
                          E.Type->IsSigned)
                   ? "(" + typeToC(E.Type) + ")(uintptr_t)" + Text
                   : PointerInteger("(uintptr_t)" + Text);
    // A struct returned across several registers arrives whole in the
    // integer the HighIR unpacks its fields from, one register's scalar
    // after another.  An integer of another width than those fields would
    // invent or drop field bytes.
    if (&E != StatementCall && (!E.Type || E.Type->Kind == NdTypeKind::Int))
      if (const TypeRef Return = knownCallReturnType(E);
          Return && Return->Kind == NdTypeKind::Struct && !Return->IsEnum) {
        const TypeRef Carrier =
            E.Type ? E.Type : NdType::makeInt(Return->Size, false);
        const auto Members = sourceValueMembers(Return);
        uint16_t Packed = 0;
        for (const auto &Member : Members)
          Packed += Member.Type->Size;
        if (Members.empty() || Packed != Carrier->Size)
          return "((void)" + Text + ", (__builtin_trap(), (" +
                 typeToC(Carrier) + ")0 " +
                 failClosedComment(
                     "no recovered struct fields",
                     E.CallSiteAddr
                         ? E.CallSiteAddr
                         : (E.CallAddr ? E.CallAddr : EmittingAddr)) +
                 "))";
        if (Return->Size == Carrier->Size &&
            (Carrier->Size == 4 || Carrier->Size == 8 || Carrier->Size == 16))
          // Materialize the aggregate once before reading its representation.
          // Clang's C frontend cannot lower bit_cast of an aggregate call
          // rvalue on supported Apple toolchains.
          return typedText(E,
                           c_detail::sourceRecordValue(Return, typeToC(Return),
                                                       typeToC(Carrier), Text),
                           Carrier->Size, Carrier->IsSigned);
        // No integer bit casts from the record (three floats are twelve
        // bytes, and an int beside a double leaves padding): place each
        // member's bits where the packed fields put them.
        const std::string Wide = typeToC(Carrier);
        std::string Fields;
        uint16_t Offset = 0;
        for (size_t I = 0; I < Members.size(); ++I) {
          std::string Term =
              "(" + Wide + ")__builtin_bit_cast(" +
              typeToC(NdType::makeInt(Members[I].Type->Size, false)) +
              ", nd_record.field_" + std::to_string(I) + ")";
          if (Offset != 0)
            Term = "(" + Term + " << " + std::to_string(Offset * 8) + ")";
          Fields += (I ? " | " : "") + Term;
          Offset += Members[I].Type->Size;
        }
        return typedText(E,
                         "({ " + typeToC(Return) + " nd_record = " + Text +
                             "; " + Fields + "; })",
                         Carrier->Size, Carrier->IsSigned);
      }
    // A struct the callee returns in more registers than its C declaration
    // carries has fields the C cannot read: they are unknown, not zeros.
    if (&E != StatementCall && E.Type && E.Type->Kind == NdTypeKind::Int &&
        E.Type->Size > 8)
      if (const TypeRef Return = knownCallReturnType(E);
          Return && Return->Kind != NdTypeKind::Struct &&
          Return->Size < E.Type->Size)
        return "((void)" + Text + ", (__builtin_trap(), (" + typeToC(E.Type) +
               ")0 " +
               failClosedComment(
                   "no recovered struct fields",
                   E.CallSiteAddr ? E.CallSiteAddr
                                  : (E.CallAddr ? E.CallAddr : EmittingAddr)) +
               "))";
    // A floating result returns in the low lane of a register the HighIR
    // reads as integer bits: the C reads those bits, not the value converted
    // to an integer.  The lane's other bytes are unspecified after a call.
    if (&E != StatementCall && (!E.Type || E.Type->Kind == NdTypeKind::Int))
      if (const TypeRef Return = knownCallReturnType(E);
          Return && Return->Kind == NdTypeKind::Float &&
          (Return->Size == sizeof(float) || Return->Size == sizeof(double)))
        return typedText(E,
                         "__builtin_bit_cast(" +
                             typeToC(NdType::makeInt(Return->Size, false)) +
                             ", " + Text + ")",
                         Return->Size, false);
    // `callee(...)` has the return type its declaration prints.
    if (const TypeRef Return = knownCallReturnType(E); isPlainInteger(Return)) {
      const std::string Prefix = callIdentifier(E) + "(";
      if (llvm::StringRef(Text).starts_with(Prefix) && Text.back() == ')' &&
          c_memory::castOperand(Text.substr(Prefix.size() - 1)) ==
              Text.substr(Prefix.size() - 1)) {
        // Match MedLLVM's integer carrier assignment: retain the declared
        // result's bits, then zero-extend or truncate them to the lifted
        // width. C's implicit widening of a signed status would sign-extend.
        if (const auto Carrier = integerCallResultCarrier(E, Return);
            &E != StatementCall && Carrier) {
          if (Carrier->Size > Return->Size) {
            DeclaredResultTexts[&E] = {Text, Return};
            Text = "(" + typeToC(NdType::makeInt(Return->Size, false)) + ")" +
                   Text;
          }
          Text =
              "(" + typeToC(Carrier) + ")" + castOperandText(std::move(Text));
          return typedText(E, std::move(Text), Carrier->Size,
                           Carrier->IsSigned);
        }
        return typedText(E, std::move(Text), Return->Size, Return->IsSigned);
      }
    }
    return Text;
  }
  case ExprKind::Cast: {
    if (E.Operands.empty())
      return "/* bad cast */";
    if (const HighExpr *Call = typedCallResult(&E))
      return exprStr(*Call, ParentPrec);
    const TypeRef &To = E.CastTo ? E.CastTo : E.Type;
    if (auto Pointer = implicitPointerConversion(E, To))
      return *Pointer;
    if (isPlainInteger(To) && isPlainInteger(E.Operands[0]->Type))
      return typedText(E, integerView(*E.Operands[0], To, ParentPrec), To->Size,
                       To->IsSigned);
    const HighExpr &Operand = *E.Operands[0];
    if (isPlainInteger(To) && To->Size < pointerBytes(Opts.TheArch) &&
        !isBooleanType(To) && Operand.Type &&
        Operand.Type->Kind == NdTypeKind::Ptr)
      return typedText(E, throughAddressInteger(To, exprStr(Operand, 99)),
                       To->Size, To->IsSigned);
    std::string Text = "(" + typeToC(To) + ")" + exprStr(Operand, 99);
    // A conversion's text has its type, whatever it converts: `(int8_t)v`
    // of a 128-bit v is a signed byte wherever it is printed in place.
    if (isPlainInteger(To))
      return typedText(E, std::move(Text), To->Size, To->IsSigned);
    return Text;
  }
  case ExprKind::BitCast: {
    if (E.Operands.size() != 1 || !E.Operands[0] || !E.Type ||
        !E.Operands[0]->Type || E.Type->Size != E.Operands[0]->Type->Size)
      llvm::report_fatal_error("HighC cannot render an invalid bit cast");
    const HighExpr &Src = *E.Operands[0];
    if (E.Type->Kind == NdTypeKind::Int && Src.Type->Kind == NdTypeKind::Int &&
        !sourceAArch64VectorBytes(E.Type) &&
        !sourceAArch64VectorBytes(Src.Type)) {
      if (E.Type->IsSigned == Src.Type->IsSigned) {
        std::string Text = exprStr(Src, ParentPrec);
        if (const auto Printed = printedIntegerType(Src))
          PrintedIntegerTypes[&E] = *Printed;
        return Text;
      }
      if (isPlainInteger(E.Type) && isPlainInteger(Src.Type))
        return typedText(E, integerView(Src, E.Type, ParentPrec), E.Type->Size,
                         E.Type->IsSigned);
      return "(" + typeToC(E.Type) + ")" + exprStr(Src, 99);
    }
    // The bits of a call that returns this float are its result, and those
    // of a value of this type are that value.
    if (const auto Call = floatSourceText(Src, E.Type))
      return *Call;
    if (const auto Value = floatBitsText(Src, E.Type, ParentPrec))
      return *Value;
    // A floating parameter's register read at another width: C would convert
    // the parameter's value.
    if (const auto Bits = floatParameterBits(Src, E.Type))
      return isPlainInteger(E.Type)
                 ? typedText(E, *Bits, E.Type->Size, E.Type->IsSigned)
                 : *Bits;
    // A float whose bits are a constant, or read from constant data, is that
    // constant.
    if (const auto Literal = floatConstantBitsText(Src, E.Type))
      return *Literal;
    // A float read as the bits of a union member is the union's floating
    // alternative of its width: `v->d`, not the bits of `v->i`.
    if (Src.Kind == ExprKind::Load && Src.Operands.size() == 1 &&
        Src.Operands[0] && Src.MemoryOrdering == NdMemoryOrdering::None &&
        Src.MemoryAddressSpace == NdMemoryAddressSpace::Default)
      if (const auto Member = floatAlternative(*Src.Operands[0], *E.Type))
        return *Member;
    // An x87 value's 80 bits are the low ten bytes of a `long double` and
    // of the `unsigned _BitInt(80)` carrying them; the bytes past them are
    // padding to both, which every x86-64 ABI gives 16 bytes, so one
    // __builtin_bit_cast converts either way.  The i386 ABIs disagree, 12
    // and 12 bytes on Linux, 12 and 16 on MinGW, 16 and 12 on Darwin, so
    // there the bytes convert through a union where the value is used.
    if (isX87Value(E) || isX87Value(Src)) {
      const bool ToValue = isX87Value(E);
      const std::string Operand =
          (ToValue ? "(unsigned _BitInt(80))(" : "(long double)(") +
          exprStr(Src) + ")";
      if (Opts.TheArch != Arch::X86)
        return (ToValue ? "__builtin_bit_cast(long double, "
                        : "__builtin_bit_cast(unsigned _BitInt(80), ") +
               Operand + ")";
      // Set through the first member, read through the second.
      const char *Union =
          ToValue ? "((union { unsigned _BitInt(80) bits; long double value; "
                    "}){"
                  : "((union { long double value; unsigned _BitInt(80) bits; "
                    "}){";
      return Union + Operand + (ToValue ? "}).value" : "}).bits");
    }
    // The explicit source cast prevents integer promotions (or an unsuffixed
    // constant) from changing the operand's byte width inside the builtin.
    return scalarBitView(*this, E.Type, Src.Type,
                         "(" + typeToC(Src.Type) + ")(" + exprStr(Src) + ")");
  }
  case ExprKind::Addr: {
    if (E.Operands.empty())
      return "/* bad addr */";
    const HighExpr &Operand = *E.Operands[0];
    if (Operand.Kind == ExprKind::Load && !Operand.Operands.empty()) {
      if (auto Slot = namedFrameSlot(*Operand.Operands[0]))
        return "&" + *Slot;
      if (Operand.MemoryAddressSpace == NdMemoryAddressSpace::Default)
        if (auto Bytes = frameRecordBytes(
                *Operand.Operands[0],
                Operand.Type && Operand.Type->Size ? Operand.Type->Size : 1))
          return "(" + typeToC(Operand.Type) + " *)" + *Bytes;
      if (auto VA = constAddress(*Operand.Operands[0]))
        if (auto Name = imageObjectName(*VA))
          return "&" + *Name;
      // An integer address converts to the pointer by its bits, which its
      // unsigned view holds without a signed reinterpretation.
      const HighExpr &Address = *Operand.Operands[0];
      return "(" + typeToC(Operand.Type) + " *)(" +
             (Address.Type && Address.Type->Kind == NdTypeKind::Int
                  ? integerView(
                        Address,
                        NdType::makeInt(
                            getTargetRegInfo(Opts.TheArch).PointerSize, false),
                        0)
                  : exprStr(Address)) +
             ")";
    }
    if (Operand.Kind == ExprKind::Var || Operand.Kind == ExprKind::Phi)
      return "&" + varName(Operand.Var);
    return "&" + exprStr(*E.Operands[0], 99);
  }
  case ExprKind::Record: {
    const bool Array = E.Type && E.Type->Kind == NdTypeKind::Array;
    const bool Complex = sourceComplexComponentBytes(E.Type);
    if (!E.Type ||
        (Array ? !equalSourceTypes(E.Type, E.Type)
               : sourceValueMembers(E.Type).empty()) ||
        E.Operands.size() !=
            (Array ? E.Type->ArrayCount : E.Type->Fields.size()))
      llvm::report_fatal_error(c_detail::kInvalidSourceRecord);
    std::string Result =
        Complex ? std::string(c_detail::kSourceComplexInitializerOpen.data(),
                              c_detail::kSourceComplexInitializerOpen.size())
        : Array || InInitializer
            ? c_detail::kSourceAggregateInitializerOpen.str()
            : "(" + typeToC(E.Type) + "){";
    for (size_t I = 0; I < E.Operands.size(); ++I) {
      const TypeRef &Field = Array ? E.Type->ElemType : E.Type->Fields[I];
      const HighExpr *Operand = E.Operands[I].get();
      const bool Equal = Operand && equalSourceTypes(Field, Operand->Type);
      // HighIR passes choose an integer value's signedness for its other
      // readers: a slice folds into the local it reads, and a local takes
      // the signedness most of its uses read.  The field takes the same bits
      // as its own integer type, as a call argument does.
      const bool Reinterpreted = Operand && !Equal && isPlainInteger(Field) &&
                                 isPlainInteger(Operand->Type) &&
                                 Operand->Type->Size == Field->Size;
      if (!Equal && !Reinterpreted)
        llvm::report_fatal_error(c_detail::kInvalidSourceRecordFieldType);
      if (I)
        Result += ", ";
      if (E.Type->IsUnion) {
        const auto Name =
            E.Type->displayFieldNameAt(0, Field->Size, NdAccessClass::Integer);
        if (!Name)
          throw std::runtime_error(c_detail::kUnknownNamedRecordField.str());
        Result += "." + *Name + " = ";
      }
      if (Reinterpreted) {
        Result += integerView(*Operand, Field, /*ParentPrec=*/0);
        continue;
      }
      // Braces initialize the destination member's own C type, including an
      // anonymous struct whose identical layout has a different type identity.
      const auto Text = exprStr(*Operand, 0, nullptr, /*InInitializer=*/true);
      if (Field->Kind == NdTypeKind::Ptr) {
        // Pointer expressions retain their integer machine carrier in HighC.
        // A record initializer needs the same source conversion as a call.
        const auto Value = sourceValue(Text, E.Operands[I]->Type, Field);
        if (!Value)
          llvm::report_fatal_error("HighC source pointer field is invalid");
        Result += *Value;
      } else if (Field->Kind == NdTypeKind::Int && !Field->IsEnum &&
                 (printsPointerValue(*Operand, Text) ||
                  printsPointerElement(*Operand, Text))) {
        // So does an integer field a value printed as a pointer fills, as
        // a Go result word an m's address is.
        Result += throughAddressInteger(Field, Text);
      } else {
        Result += Text;
      }
    }
    return Result + (Complex ? ")" : "}");
  }
  case ExprKind::Field: {
    if (E.Operands.size() != 1 || !E.Operands[0] || !E.Operands[0]->Type)
      llvm::report_fatal_error(c_detail::kInvalidSourceRecordField);
    const auto &Record = E.Operands[0]->Type;
    if (sourceComplexComponentBytes(Record)) {
      if (E.ConstVal >= 2 ||
          !equalSourceTypes(E.Type, Record->Fields[E.ConstVal]))
        llvm::report_fatal_error(c_detail::kInvalidSourceRecordField);
      return llvm::formatv(E.ConstVal ? c_detail::kSourceComplexImaginary.data()
                                      : c_detail::kSourceComplexReal.data(),
                           exprStr(*E.Operands[0]))
          .str();
    }
    if (Record->Kind == NdTypeKind::Array) {
      if (E.ConstVal >= Record->ArrayCount ||
          !equalSourceTypes(E.Type, Record->ElemType))
        llvm::report_fatal_error(c_detail::kInvalidSourceRecordField);
      return llvm::formatv(c_detail::kSourceArrayField.data(),
                           exprStr(*E.Operands[0]), E.ConstVal)
          .str();
    }
    if (Record->Kind != NdTypeKind::Struct ||
        E.ConstVal >= E.Operands[0]->Type->Fields.size() ||
        !equalSourceTypes(E.Type, E.Operands[0]->Type->Fields[E.ConstVal]))
      llvm::report_fatal_error(c_detail::kInvalidSourceRecordField);
    // A field of a declared object still uses that declaration's spelling
    // through anonymous members and array elements. A standalone anonymous
    // value uses the generated field names of its structural C tag.
    const HighExpr *Base = E.Operands.front().get();
    while (Base->Type && Base->Type->SourceName.empty() &&
           Base->Kind == ExprKind::Field && Base->Operands.size() == 1 &&
           Base->Operands.front())
      Base = Base->Operands.front().get();
    if (Base->Type && Base->Type->Kind == NdTypeKind::Struct &&
        !Base->Type->SourceName.empty()) {
      const auto Field = Record->displayFieldPathAt(
          Record->FieldOffsets[E.ConstVal], E.Type->Size,
          /*EnterNestedAtZero=*/false, /*ArrayElements=*/true,
          Record->IsUnion ? NdAccessClass::Integer : NdAccessClass::Unknown);
      if (!Field)
        throw std::runtime_error(c_detail::kUnknownNamedRecordField.str());
      return "(" + exprStr(*E.Operands[0]) + ")." + *Field;
    }
    return "(" + exprStr(*E.Operands[0]) + ").field_" +
           std::to_string(E.ConstVal);
  }
  default:
    return unknownValueText(E, "value");
  }
}

std::string HighCWriter::unwrapCastVar(const HighExpr &E) {
  if (E.Kind == ExprKind::Var)
    return varName(E.Var);
  if (E.Kind == ExprKind::Load && !E.Operands.empty()) {
    if (E.MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return {};
    std::string Addr = exprStr(*E.Operands[0]);
    auto Fwd = Analysis.StoreFwd.find(Addr);
    if (Fwd != Analysis.StoreFwd.end())
      return "(" + typeToC(E.Type) + ")(" + Fwd->second + ")";
  }
  if (E.Kind == ExprKind::UnaryOp &&
      (E.Op == NdOp::INT_ZEXT || E.Op == NdOp::INT_SEXT) && !E.Operands.empty())
    return unwrapCastVar(*E.Operands[0]);
  if (E.Kind == ExprKind::Cast && !E.Operands.empty())
    return unwrapCastVar(*E.Operands[0]);
  return {};
}

std::string HighCWriter::collapseHiLo(const HighExpr &Expr) {
  auto Result = tryCollapseHiLo(
      Expr, HiLoPairs, [this](const HighExpr &E) { return unwrapCastVar(E); });
  if (!Result.Collapsed.empty()) {
    Analysis.DeadVars.insert(Result.DeadLo);
    Analysis.DeadVars.insert(Result.DeadHi);
    Analysis.DeadStmts.insert(static_cast<const HighStmt *>(Result.DeadStmt));
    HasCIntrinsics = true;
  }
  return Result.Collapsed;
}

// A conversion of the returned value spells the type as the function's
// signature does (declaredAs): a typedef the unit defines by its name, which
// its expansion need not match where the unit spells an integer otherwise
// (Windows' LONG in LPTOP_LEVEL_EXCEPTION_FILTER).
std::string HighCWriter::formatReturnExpr(const HighExpr &Expr) {
  // The MSVC dispatcher compares the catch result with original image
  // addresses or table indices. Relocating it into a copy of the image
  // would change the value compared by the parent's continuation switch.
  if (Expr.Kind == ExprKind::Const && CurrentFunc &&
      CurrentFunc->CxxCatchReturns &&
      MsvcCatchBlocks.count(CurrentFunc->Entry) &&
      llvm::is_contained(*CurrentFunc->CxxCatchReturns, Expr.ConstVal))
    return constStr(Expr.ConstVal, Expr.Type);
  if (FuncReturnType && FuncReturnType->Kind == NdTypeKind::Int) {
    const HighExpr *Value = &Expr;
    if (Value->Kind == ExprKind::Var || Value->Kind == ExprKind::Phi) {
      const std::string Name = copyForwardName(varName(Value->Var));
      if (auto Forward = ValueForward.find(Name);
          Forward != ValueForward.end() && Forward->second &&
          Forward->second != Value)
        Value = Forward->second;
    }
    if (Value->Kind == ExprKind::BinOp && Value->Op == NdOp::CONCAT &&
        Value->Operands.size() == 2 && Value->Operands[0] &&
        Value->Operands[1] && Value->Operands[1]->Type &&
        Value->Operands[1]->Type->Kind == NdTypeKind::Int &&
        Value->Operands[1]->Type->Size >= FuncReturnType->Size) {
      const HighExpr *High = Value->Operands[0].get();
      for (unsigned Depth = 0;
           High && Depth < limits::kMaxIntegerViewUnwrapDepth; ++Depth) {
        if (High->Kind == ExprKind::BinOp && High->Op == NdOp::SUBBYTES &&
            High->Operands.size() == 2 && High->Operands[0] &&
            High->Operands[1] && High->Operands[1]->Kind == ExprKind::Const) {
          High = High->Operands[0].get();
          continue;
        }
        break;
      }
      // A narrow declared return does not read the unbound upper register
      // slice. Keep demanded unknown bits, loads and calls fail-closed.
      if (High &&
          (High->Kind == ExprKind::Undef ||
           ((High->Kind == ExprKind::Var || High->Kind == ExprKind::Phi) &&
            isUnknownCallOperand(High))))
        return formatReturnExpr(*Value->Operands[1]);
    }
  }
  if (FuncReturnType && FuncReturnType->Kind == NdTypeKind::Ptr) {
    const HighExpr *Inner = unwrapIntegerView(&Expr);
    if (Inner &&
        (Inner->Kind == ExprKind::Var || Inner->Kind == ExprKind::Phi) &&
        Inner->Var.Kind == MedVar::Param) {
      const std::string Name = varName(Inner->Var);
      if (!IndirectReturnName.empty() && Name == IndirectReturnName)
        return Name;
    }
    if (Expr.Kind == ExprKind::Var) {
      auto Declared = declaredParamType(Expr.Var);
      if (Declared && equalSourceTypes(Declared, FuncReturnType))
        return varName(Expr.Var);
    }
    if (Expr.Type && equalSourceTypes(Expr.Type, FuncReturnType))
      return exprStr(Expr);
    return "(" + declaredAs(FuncReturnType, "") + ")(uintptr_t)(" +
           exprStr(Expr) + ")";
  }

  auto HiLo = collapseHiLo(Expr);
  if (!HiLo.empty())
    return HiLo;

  if (FuncReturnType && FuncReturnType->Kind == NdTypeKind::Float) {
    // A call that returns this float is the value returned.
    if (const auto Call = floatSourceText(Expr, FuncReturnType))
      return *Call;
    const HighExpr *Raw = &Expr;
    if (Raw->Kind == ExprKind::UnaryOp && Raw->Op == NdOp::INT_ZEXT &&
        !Raw->Operands.empty() && Raw->Operands[0] && Raw->Operands[0]->Type &&
        Raw->Operands[0]->Type->Size == FuncReturnType->Size)
      Raw = Raw->Operands[0].get();
    // Integer bits are the float's: those of a vector register, wider than
    // the float, hold it in their low bytes.  C converts an integer it
    // returns as a float numerically, so they are reinterpreted.
    if (Raw->Type && Raw->Type->Kind == NdTypeKind::Int &&
        Raw->Type->Size >= FuncReturnType->Size) {
      auto RawType = NdType::makeInt(FuncReturnType->Size, false);
      return "__builtin_bit_cast(" + declaredAs(FuncReturnType, "") + ", (" +
             typeToC(RawType) + ")(" + exprStr(*Raw) + "))";
    }
  }

  if (!FuncReturnType || FuncReturnType->Kind != NdTypeKind::Int)
    return exprStr(Expr);
  if (isBooleanType(FuncReturnType))
    return booleanText(Expr);

  // A string literal is an array: an integer return takes its address.
  if (const HighExpr *Inner = unwrapIntegerView(&Expr);
      Inner && Inner->Kind == ExprKind::Const)
    if (std::string Text = exprStr(*Inner); isStringLiteralText(Text))
      return "(" + declaredAs(FuncReturnType, "") + ")(uintptr_t)(" + Text +
             ")";

  // EAX/RAX leftovers are Cast / same-width zext / SUBBYTES 0 around the
  // i32 add. A real widen (i16→i64) stays so narrowing the C return does
  // not turn zero extension into sign extension.
  auto PeelReturnViews = [&](const HighExpr *Cur) {
    return Cur ? &lowBytesSource(*Cur, FuncReturnType->Size) : nullptr;
  };
  const HighExpr *Inner = PeelReturnViews(&Expr);
  if (Inner && (Inner->Kind == ExprKind::Var || Inner->Kind == ExprKind::Phi)) {
    const std::string Name = copyForwardName(varName(Inner->Var));
    if (auto Fwd = ValueForward.find(Name);
        Fwd != ValueForward.end() && Fwd->second && Fwd->second != Inner)
      Inner = PeelReturnViews(Fwd->second);
  }
  // A call that returns a pointer returns the address it is, which the
  // integer result takes; so does an object the unit declares a pointer
  // (`return variable_buffer;`), whose integer the machine returns.
  if (Inner && (callPrintsPointer(*Inner) || printedPointerType(*Inner)))
    return "(" + declaredAs(FuncReturnType, "") + ")(uintptr_t)" +
           castOperand(exprStr(*Inner));
  if (Inner && Inner != &Expr) {
    const bool SameWidth = Inner->Type &&
                           Inner->Type->Kind == NdTypeKind::Int &&
                           Inner->Type->Size == FuncReturnType->Size;
    const bool SameSign =
        SameWidth && Inner->Type->IsSigned == FuncReturnType->IsSigned;
    if (auto Converted = implicitIntegerConversion(*Inner, FuncReturnType))
      return *Converted;
    if (Inner->Kind == ExprKind::Const || SameSign)
      return exprStr(*Inner);
    return "(" + declaredAs(FuncReturnType, "") + ")" + exprStr(*Inner, 99);
  }

  if (Expr.Kind == ExprKind::UnaryOp &&
      (Expr.Op == NdOp::INT_ZEXT || Expr.Op == NdOp::INT_SEXT) &&
      !Expr.Operands.empty()) {
    auto &Inner = *Expr.Operands[0];
    if (Inner.Type && Inner.Type->Kind == NdTypeKind::Int) {
      if (Inner.Type->Size == FuncReturnType->Size)
        return exprStr(Inner);
      // If the return slot lies between the operand and its carrier,
      // converting the source-width view directly performs the extension.
      if (Inner.Type->Size < FuncReturnType->Size && Expr.Type &&
          Expr.Type->Size > FuncReturnType->Size)
        if (auto Converted = implicitIntegerConversion(Expr, FuncReturnType))
          return *Converted;
      // Keep the source-width interpretation of zext/sext when narrowing the
      // final C return type; a direct C cast from a signed input would turn
      // zero extension into sign extension.  An extension printed as the
      // return type already is the value returned.
      std::string Text = exprStr(Expr);
      if (const auto Printed = printedIntegerType(Expr);
          Printed && Printed->first == FuncReturnType->Size &&
          Printed->second == FuncReturnType->IsSigned)
        return Text;
      return "(" + declaredAs(FuncReturnType, "") + ")(" + Text + ")";
    }
  }

  if (Expr.Type && Expr.Type->Kind == NdTypeKind::Int &&
      Expr.Type->Size > FuncReturnType->Size) {
    if (auto Converted = implicitIntegerConversion(Expr, FuncReturnType))
      return *Converted;
    return "(" + declaredAs(FuncReturnType, "") + ")" + exprStr(Expr);
  }

  if (Expr.Type && Expr.Type->Kind == NdTypeKind::Int &&
      Expr.Type->Size == FuncReturnType->Size)
    if (auto Converted = implicitIntegerConversion(Expr, FuncReturnType))
      return *Converted;
  // A pointer a local, a member or an object holds returns as the address
  // it is, which the integer result takes, and so does the address of one
  // (`return &self->inner.__variants[4];`, a Rust payload's data word), as
  // an assignment converts it.
  std::string Text = exprStr(Expr);
  if (printsPointer(Expr, Text))
    return "(" + declaredAs(FuncReturnType, "") + ")(uintptr_t)" +
           castOperand(Text);
  if (!Text.empty() && Text.front() == '&')
    return "(" + declaredAs(FuncReturnType, "") + ")(uintptr_t)(" + Text + ")";
  return Text;
}

std::optional<std::string> HighCWriter::placeVarText(const HighExpr &E,
                                                     int ParentPrec) {
  if (E.Kind != ExprKind::Var && E.Kind != ExprKind::Phi)
    return std::nullopt;
  const std::string RawName = varName(E.Var);
  const std::string Name = copyForwardName(RawName);
  if (auto Reach = ReachingCatchFields.find(Name);
      Reach != ReachingCatchFields.end())
    return Reach->second;
  if (auto Reach = ReachingCatchPtrs.find(Name);
      Reach != ReachingCatchPtrs.end())
    return Reach->second;
  if (InEHClauseBody && isCatchFuncletParentFrame(E.Var))
    return frameAddressText(
        E, CurrentFunc->FrameSize > 0 ? -CurrentFunc->FrameSize : 0);
  // The registration handler's EBP already has an establisher identity in
  // frameDisplacement. Keep that identity when named slots are replaced by
  // byte storage; an independent SSA root does not make it an unknown input.
  if (FrameStorageActive && isRegistrationEstablisherFrame(E.Var))
    if (const auto Disp = frameDisplacement(E))
      return frameAddressText(E, *Disp);
  if (!ProjectFrameAliasesIntoStorage)
    return std::nullopt;
  if (CurrentFunc &&
      isSyntheticEntryStackPointer(E.Var, *CurrentFunc, Opts.TheArch))
    return CompactStorage ? frameRecordAddress(0) : "frame_base";
  // A frame pointer may be assigned only on a normal try path. Project its
  // certified displacement at each use so the exceptional edge also
  // addresses the single byte backing store, rather than reading that
  // potentially skipped C assignment.
  if (auto Alias = FrameAliases.find(RawName); Alias != FrameAliases.end())
    return frameAddressText(E, Alias->second);
  if (const auto *Entry = frameStorageSlotNamed(Name);
      Entry && E.Var.Kind != MedVar::Param && !isEmittedParamName(Name) &&
      !isCxxCatchObjectName(Name)) {
    const auto &[Disp, Slot] = *Entry;
    const TypeRef &Type = Slot.Type ? Slot.Type : E.Type;
    if (auto Member = frameRecordRead(Disp, Type))
      return bareFrameRead(*Member, ParentPrec);
    return bareLoad(memoryLoadExpr(Type, frameRecordAddress(Disp)), ParentPrec);
  }
  return std::nullopt;
}

std::optional<std::string> HighCWriter::frameSlotVarText(const HighExpr &E) {
  const auto Slot = namedFrameSlot(E);
  if (!Slot)
    return std::nullopt;
  const auto Disp = frameDisplacement(E);
  if (!Disp)
    return std::nullopt;
  const auto It = FrameSlots.find(*Disp);
  if (It == FrameSlots.end() || !It->second.UsedAsMemory)
    return std::nullopt;
  if (!IntegerViewOperands.count(&E))
    return "&" + *Slot;
  // On a 64-bit target the source is built on a 64-bit host, where a
  // pointer converted to uintptr_t is the unsigned 64-bit integer already.
  std::string Text = "(uintptr_t)&" + *Slot;
  if (getTargetRegInfo(Opts.TheArch).PointerSize != sizeof(uint64_t))
    return Text;
  return typedText(E, std::move(Text), sizeof(uint64_t), /*IsSigned=*/false);
}

std::string HighCWriter::printedForwardedVar(const std::string &Name,
                                             int ParentPrec,
                                             const HighExpr **PrintedFrom) {
  if (auto Fwd = FieldForward.find(Name); Fwd != FieldForward.end()) {
    std::string Text = Fwd->second;
    const auto Source = FieldForwardSources.find(Name);
    const auto Type = FieldForwardTypes.find(Name);
    if (Source != FieldForwardSources.end() && Type != FieldForwardTypes.end())
      if (const auto Bits =
              reinterpretedBits(Source->second->Type, Type->second, Text))
        Text = *Bits;
    if (SourceRecorder && CurrentFunc && Source != FieldForwardSources.end())
      return SourceRecorder->expression(CurrentFunc->Entry, *Source->second,
                                        Text);
    return Text;
  }
  if (auto Fwd = ValueForward.find(Name);
      Fwd != ValueForward.end() && Fwd->second) {
    const HighExpr *Inner = peelIntegerViewOps(Fwd->second);
    if (Inner && Inner->Kind == ExprKind::Load && !Inner->Operands.empty() &&
        Inner->Operands[0]) {
      const TypeRef MemberType = loadedMemberType(*Inner);
      if (auto Member = loadedMemberAccess(*Inner);
          Member && readsAsDeclared(*Fwd->second, *Inner, MemberType)) {
        if (const auto Bits =
                reinterpretedBits(Fwd->second->Type, MemberType, *Member))
          Member = *Bits;
        return SourceRecorder && CurrentFunc
                   ? SourceRecorder->expression(CurrentFunc->Entry,
                                                *Fwd->second, *Member)
                   : *Member;
      }
    }
    if (PrintedFrom)
      *PrintedFrom = Fwd->second;
    if (auto Text = localArgumentConstant(Name, *Fwd->second))
      return "(" + *Text + ")";
    return exprStr(*Fwd->second, ParentPrec);
  }
  if (auto It = ProjectedResultNames.find(Name);
      It != ProjectedResultNames.end())
    return It->second;
  return Name;
}

std::string HighCWriter::copyForwardName(const std::string &Name) const {
  std::string Cur = Name;
  for (unsigned Depth = 0; Depth < limits::kMaxCopyForwardAliasDepth; ++Depth) {
    auto It = CopyForward.find(Cur);
    if (It == CopyForward.end())
      return Cur;
    Cur = It->second;
  }
  return Cur;
}

std::optional<std::string>
HighCWriter::forwardedStoreValue(const HighExpr &Addr,
                                 const std::string &Printed) const {
  auto Find = [&](const std::string &Key) -> std::optional<std::string> {
    auto It = Analysis.StoreFwd.find(Key);
    if (It == Analysis.StoreFwd.end())
      return std::nullopt;
    return It->second;
  };
  if (auto Hit = Find(Printed))
    return Hit;
  auto KeyIt = Analysis.AddressKeys.find(&Addr);
  if (KeyIt == Analysis.AddressKeys.end())
    return std::nullopt;
  if (auto Hit = Find(KeyIt->second))
    return Hit;
  auto Alias = Analysis.StoreFwdByAddressKey.find(KeyIt->second);
  if (Alias == Analysis.StoreFwdByAddressKey.end())
    return std::nullopt;
  return Alias->second;
}

bool HighCWriter::isCopyForwardDestination(const MedVar &V) const {
  return V.Kind == MedVar::Temp || V.RenameTag >= 0;
}

std::optional<va_t> HighCWriter::constAddress(const HighExpr &E) const {
  const auto ScalarBytes = [](const HighExpr &V) -> unsigned {
    return V.Type &&
                   (V.Type->Kind == NdTypeKind::Int ||
                    V.Type->Kind == NdTypeKind::Ptr) &&
                   V.Type->Size <= sizeof(va_t)
               ? V.Type->Size
               : 0;
  };
  const auto Bytes = ScalarBytes(E);
  if (E.Kind == ExprKind::Const) {
    if (!E.Type)
      return E.ConstVal;
    return Bytes ? std::optional<va_t>(
                       llvm::APInt(Bytes * 8, E.ConstVal).getZExtValue())
                 : std::nullopt;
  }
  // A view's source bits and extension determine its address value. Merely
  // peeling sext/zext or a narrowing cast changes constant segment offsets.
  if (Bytes && E.Operands.size() == 1 && E.Operands[0] &&
      (E.Kind == ExprKind::Cast || E.Kind == ExprKind::BitCast ||
       (E.Kind == ExprKind::UnaryOp &&
        (E.Op == NdOp::INT_ZEXT || E.Op == NdOp::INT_SEXT)))) {
    const auto &Source = *E.Operands[0];
    const auto SourceBytes = ScalarBytes(Source);
    if (!SourceBytes || (E.Kind == ExprKind::BitCast && Bytes != SourceBytes))
      return std::nullopt;
    if (const auto Value = constAddress(Source)) {
      const bool Signed = E.Kind == ExprKind::UnaryOp
                              ? E.Op == NdOp::INT_SEXT
                              : E.Kind == ExprKind::Cast &&
                                    Source.Type->Kind == NdTypeKind::Int &&
                                    Source.Type->IsSigned;
      const llvm::APInt Bits(SourceBytes * 8, *Value);
      return (Signed ? Bits.sextOrTrunc(Bytes * 8)
                     : Bits.zextOrTrunc(Bytes * 8))
          .getZExtValue();
    }
    return std::nullopt;
  }
  if (Bytes && E.Kind == ExprKind::BinOp && E.Op == NdOp::SUBBYTES &&
      E.Operands.size() == 2 && E.Operands[0] && E.Operands[1] &&
      E.Operands[1]->Kind == ExprKind::Const) {
    const auto SourceBytes = ScalarBytes(*E.Operands[0]);
    const auto Offset = E.Operands[1]->ConstVal;
    if (!SourceBytes || Offset >= SourceBytes || Bytes > SourceBytes - Offset)
      return std::nullopt;
    if (const auto Value = constAddress(*E.Operands[0]))
      return llvm::APInt(SourceBytes * 8, *Value)
          .lshr(Offset * 8)
          .zextOrTrunc(Bytes * 8)
          .getZExtValue();
    return std::nullopt;
  }
  if (Bytes && E.Kind == ExprKind::BinOp && E.Type->Kind == NdTypeKind::Int &&
      E.Operands.size() == 2 &&
      (E.Op == NdOp::INT_ADD || E.Op == NdOp::INT_SUB)) {
    const auto Left = constAddress(*E.Operands[0]);
    const auto Right = constAddress(*E.Operands[1]);
    if (Left && Right) {
      const llvm::APInt L(Bytes * 8, *Left), R(Bytes * 8, *Right);
      return (E.Op == NdOp::INT_ADD ? L + R : L - R).getZExtValue();
    }
  }
  return std::nullopt;
}

/// The `$d` mapping interval of an AArch32 ELF image that holds \p Addr:
/// data wherever it lies, the literal pool of a function among its code.
static const ARMCodeRegion *armLiteralPoolAt(const BinaryImage &Img,
                                             va_t Addr) {
  const ARMCodeRegion *Region = Img.armMappingRegionAt(Addr);
  return Region && Region->Kind == ARMCodeRegionKind::Data ? Region : nullptr;
}

bool isImageDataAt(const BinaryImage &Img, va_t Addr) {
  // The image's own headers are `__ImageBase`, never a copied object, and
  // another module's storage an undefined data symbol names is no object of
  // the image's.
  if (Addr == 0 || Addr == InvalidVA || Img.imageBaseOffset(Addr) ||
      declaredObjectExternAt(Img, Addr))
    return false;
  const Segment *Seg = Img.getSegmentFor(Addr);
  if (!Seg || !Seg->isReadable())
    return false;
  // Instruction bytes are not data objects.  Read-only constants live in
  // .rdata / .rodata (readable, not writable, not executable), and where
  // the debug information places data among the code, or an AArch32 `$d`
  // mapping interval does (a literal pool).
  if (Seg->isExecutable() && !Seg->isWritable() &&
      !Img.hasObjectDataProvenance(Addr) && !isCodeSectionData(&Img, Addr) &&
      !armLiteralPoolAt(Img, Addr))
    return false;
  // A slot or veneer can only name an existing import. On a linked
  // kernel, probing every read-only symbol for an import thunk would scan
  // the entire function table once per symbol in a mixed RX load.
  if (Img.Imports.empty())
    return true;
  const Import *Imported = Img.findImportAt(Addr);
  if (!Imported)
    return true;
  // ELF names no slot as COFF names `__imp_`: the GOT slot of an import is
  // read as the data word it is, never by its bare address.
  return Img.isELF() && Imported->IATAddr == Addr;
}

bool HighCWriter::isImageDataAddress(va_t Addr) const {
  // An object the unit names by its symbol is no object it defines.
  return Opts.Image && !linkedObjectAt(Addr) &&
         isImageDataAt(*Opts.Image, Addr);
}

bool HighCWriter::isPlainNumber(const HighExpr &Const) const {
  switch (Const.ConstProvenance) {
  case ConstantAddressProvenance::Scalar:
  case ConstantAddressProvenance::AddressFragment:
    return true;
  case ConstantAddressProvenance::Unknown:
    return Const.AddressOwnerVA == InvalidVA && Opts.Image &&
           relocatesItsAddresses(*Opts.Image);
  default:
    return false;
  }
}

std::optional<uint64_t> HighCWriter::foldReadonlyScalar(va_t Addr,
                                                        uint16_t Size) const {
  if (!isImageDataAddress(Addr) || !Opts.Image ||
      DataSymbolBindings->count(Addr))
    return std::nullopt;
  return foldReadOnlyImageScalar(*Opts.Image, Opts.TheArch, Addr, Size,
                                 SharedRelocations);
}

std::optional<std::string> HighCWriter::imageObjectName(va_t Addr) const {
  if (imageBackingAddress(Addr))
    return std::nullopt;
  auto It = ImageObjects.find(Addr);
  if (It == ImageObjects.end())
    return std::nullopt;
  return It->second.Name;
}

const HighExpr *HighCWriter::indexedImageBase(const HighExpr &Address) const {
  // The terms of a sum, through nested sums: `(i * 8 + &table) + 3` reads a
  // field of an entry.
  std::vector<const HighExpr *> Terms;
  std::function<bool(const HighExpr &, unsigned)> Collect =
      [&](const HighExpr &E, unsigned Depth) {
        const HighExpr *Inner = peelIntegerViewOps(&E);
        if (!Inner || Depth > limits::kMaxIntegerViewUnwrapDepth)
          return false;
        if (Inner->Kind == ExprKind::BinOp && Inner->Operands.size() == 2 &&
            Inner->Operands[0] && Inner->Operands[1]) {
          if (Inner->Op == NdOp::INT_ADD)
            return Collect(*Inner->Operands[0], Depth + 1) &&
                   Collect(*Inner->Operands[1], Depth + 1);
          // A number taken off a sum leaves its terms: `SA[i - 1]` reads
          // `SA + i - 1`.
          if (Inner->Op == NdOp::INT_SUB)
            if (const HighExpr *Taken =
                    peelIntegerViewOps(Inner->Operands[1].get());
                Taken && Taken->Kind == ExprKind::Const &&
                !isExactAddressProvenance(Taken->ConstProvenance))
              return Collect(*Inner->Operands[0], Depth + 1);
        }
        Terms.push_back(Inner);
        return true;
      };
  const HighExpr *Inner = peelIntegerViewOps(&Address);
  if (!Inner || Inner->Kind != ExprKind::BinOp ||
      (Inner->Op != NdOp::INT_ADD && Inner->Op != NdOp::INT_SUB) ||
      !Collect(Address, 0))
    return nullptr;
  // One term is the object's address and another varies.  A number equal to
  // an address is no address; an object without a size has no extent to
  // declare.
  const HighExpr *Base = nullptr;
  bool Varies = false;
  for (const HighExpr *Term : Terms) {
    if (Term->Kind != ExprKind::Const) {
      Varies = true;
      continue;
    }
    if (isPlainNumber(*Term) || !isImageDataAddress(Term->ConstVal) ||
        !indexedObjectAt(Term->ConstVal))
      continue;
    if (Base)
      return nullptr;
    Base = Term;
  }
  return Varies ? Base : nullptr;
}

std::optional<std::pair<va_t, uint64_t>>
HighCWriter::sizedObjectAt(va_t Addr) const {
  const auto &SizedObjects = dataObjects().SizedObjects;
  const auto &SizedObjectReach = dataObjects().SizedObjectReach;
  const auto After = llvm::upper_bound(
      SizedObjects, Addr,
      [](va_t A, const std::pair<va_t, uint64_t> &O) { return A < O.first; });
  // Walk back while an object at or before this one may still reach Addr:
  // the last object that holds it encloses the others.
  std::optional<std::pair<va_t, uint64_t>> Outermost;
  for (size_t I = After - SizedObjects.begin();
       I > 0 && SizedObjectReach[I - 1] > Addr; --I)
    if (Addr - SizedObjects[I - 1].first < SizedObjects[I - 1].second)
      Outermost = SizedObjects[I - 1];
  // The debug information of a view may list only what the view asks for.
  if (!Outermost && Dbg)
    if (const auto Declared = Dbg->sizedObjectBefore(Addr);
        Declared && Addr - Declared->first < Declared->second)
      Outermost = Declared;
  if (!Outermost && Opts.Image && Opts.Image->AArch64LinuxKernel)
    if (const auto Object =
            Opts.Image->AArch64LinuxKernel->embeddedDataAt(Addr);
        Object && Object->second <= limits::kMaxSingleGlobalEmbedLen)
      return Object;
  return Outermost;
}

std::optional<HighCWriter::DataStretch>
HighCWriter::dataStretchAt(va_t Addr) const {
  if (!Opts.Image)
    return std::nullopt;
  const Section *Sec = Opts.Image->getSectionFor(Addr);
  const Segment *Seg = Opts.Image->getSegmentFor(Addr);
  // A layout-authenticated segment with no section table still owns data.
  // Keep the common symbol/object bounds below; a gap in an existing section
  // table cannot acquire this route.  An executable section holds data only
  // where the image says it does, as a kernel keeps constants in its paged
  // code.
  const ARMCodeRegion *Pool = armLiteralPoolAt(*Opts.Image, Addr);
  const bool AmongCode = isCodeSectionData(Opts.Image, Addr) || Pool;
  // A Mach-O section holds code only where it says it holds instructions:
  // the __cstring and __const of an executable __TEXT are its data, as
  // hasObjectDataProvenance takes them.  Data among instructions stays
  // among code.
  const bool SectionCode =
      Sec && (Opts.Image->isMachO()
                  ? (Sec->Type & (llvm::MachO::S_ATTR_PURE_INSTRUCTIONS |
                                  llvm::MachO::S_ATTR_SOME_INSTRUCTIONS)) != 0
                  : Sec->isExecutable());
  if ((!Sec && (!Seg || Opts.Image->layoutAddressOwner(Addr) != Seg->VA)) ||
      (Sec ? !Sec->isReadable() || (SectionCode && !AmongCode)
           : !Seg->isReadable() || Seg->isExecutable()))
    return std::nullopt;
  va_t Begin = Sec ? Sec->VA : Seg->VA;
  const uint64_t Size = Sec ? Sec->Size : Seg->Size;
  if (!Size || Size > std::numeric_limits<va_t>::max() - Begin)
    return std::nullopt;
  va_t End = Begin + Size;
  const auto &SizedObjects = dataObjects().SizedObjects;
  const auto &SizedObjectReach = dataObjects().SizedObjectReach;
  const auto &DataSymbolStarts = dataObjects().DataSymbolStarts;
  const auto After = llvm::upper_bound(
      SizedObjects, Addr,
      [](va_t A, const std::pair<va_t, uint64_t> &O) { return A < O.first; });
  if (After != SizedObjects.end() && After->first < End)
    End = After->first;
  if (After != SizedObjects.begin()) {
    const va_t Reach = SizedObjectReach[After - SizedObjects.begin() - 1];
    if (Reach > Begin)
      Begin = Reach;
  }
  // A data symbol begins another object even when unsized, as each PDB
  // public does: the table runs from the nearest one at or before it to the
  // next, as a disassembler bounds an item, not across every unsized object
  // in the section.
  bool Stated = false;
  const auto BeginsAt = [&](va_t Start) {
    if (Start < Begin)
      return;
    Begin = Start;
    Stated = true;
  };
  const auto NextSymbol = llvm::upper_bound(DataSymbolStarts, Addr);
  if (NextSymbol != DataSymbolStarts.end() && *NextSymbol < End)
    End = *NextSymbol;
  if (NextSymbol != DataSymbolStarts.begin())
    BeginsAt(*std::prev(NextSymbol));
  if (Dbg) {
    if (const auto Declared = Dbg->sizedObjectBefore(Addr);
        Declared && Declared->second <= Addr - Declared->first)
      Begin = std::max(Begin, Declared->first + Declared->second);
    const auto [Before, After] = Dbg->dataSymbolsAround(Addr);
    if (After && *After > Addr && *After < End)
      End = *After;
    if (Before && *Before <= Addr)
      BeginsAt(*Before);
  }
  // Among code, the object starts where the image says, and the next function
  // ends it as a next object would.  A literal pool is its mapping interval:
  // the code may reach any of it from an address inside.
  if (Pool) {
    Begin = std::max(Begin, Pool->Start);
    End = std::min(End, Pool->End);
    Stated = true;
  } else if (AmongCode) {
    Begin = std::max(Begin, Addr);
    Stated = true;
    const auto &CodeStarts = dataObjects().CodeSymbolStarts;
    const auto NextCode = llvm::upper_bound(CodeStarts, Addr);
    if (NextCode != CodeStarts.end() && *NextCode < End)
      End = *NextCode;
  }
  if (Begin > Addr || End <= Addr)
    return std::nullopt;
  return DataStretch{Begin, End, Stated};
}

bool HighCWriter::keepsImageStorage(const DataStretch &Stretch) const {
  if (!Opts.AllowMappedImageReferences || Stretch.Stated ||
      DefinesImageStretches || !Opts.Image || Opts.Image->IsRelocatable ||
      Stretch.End - Stretch.Begin <= limits::kMaxImageViewStretchLen)
    return false;
  const auto [Long, Added] =
      LongStretches.try_emplace({Stretch.Begin, Stretch.End});
  if (Added)
    Long->second = imageBytesEnd(Stretch.Begin, Stretch.End) - Stretch.Begin >
                   limits::kMaxImageViewStretchLen;
  return Long->second;
}

void HighCWriter::keepReachedImageStorage() {
  if (!Opts.AllowMappedImageReferences)
    return;
  const auto Kept = [&](va_t Addr) -> std::optional<va_t> {
    const Segment *Seg = Opts.Image->getSegmentFor(Addr);
    if (!Seg || !Seg->isWritable() || sizedObjectAt(Addr))
      return std::nullopt;
    const auto Stretch = dataStretchAt(Addr);
    if (!Stretch || !keepsImageStorage(*Stretch))
      return std::nullopt;
    return Stretch->Begin;
  };
  std::set<va_t> Reached;
  for (const auto &[Addr, Object] : ImageObjects)
    if (Object.UsesOriginalAddress)
      if (const auto Stretch = Kept(Addr))
        Reached.insert(*Stretch);
  if (Reached.empty())
    return;
  for (auto &[Addr, Object] : ImageObjects)
    if (!Object.UsesOriginalAddress && !Object.String && Object.Header.empty())
      if (const auto Stretch = Kept(Addr); Stretch && Reached.count(*Stretch))
        Object.UsesOriginalAddress = true;
}

std::optional<std::pair<va_t, uint64_t>>
HighCWriter::indexedObjectAt(va_t Addr) const {
  if (Opts.Image && Opts.Image->imageBaseOffset(Addr))
    return std::nullopt;
  if (auto Object = sizedObjectAt(Addr))
    return Object;
  const auto Stretch = dataStretchAt(Addr);
  if (!Stretch || keepsImageStorage(*Stretch))
    return std::nullopt;
  va_t Begin = Stretch->Begin, End = Stretch->End;
  // C writes an initializer only up to the last nonzero byte: the bound
  // is on those bytes, however long the zeros after them.
  const auto Holds = [&](uint64_t Longest) {
    return End - Begin <= Longest ||
           imageBytesEnd(Begin, End) - Begin <= Longest;
  };
  if (Holds(limits::kMaxSingleGlobalEmbedLen))
    return std::pair{Begin, static_cast<uint64_t>(End - Begin)};
  // A unit of selected functions defines no longer an object. A whole
  // program's holds the section no symbol divides whole: an address kept
  // into it reaches any of its bytes, and nothing else gives them storage.
  // A slot holding a code address no function begins at ends the stretch,
  // as a symbol would: C names no such address for its initializer.
  if (!Opts.WholeProgram)
    return std::nullopt;
  const unsigned SlotBytes = pointerBytes(Opts.TheArch);
  const std::vector<va_t> &Unnamed = unnamedCodeSlots();
  const auto Next = llvm::upper_bound(Unnamed, Addr);
  if (Next != Unnamed.begin()) {
    const va_t Before = *std::prev(Next);
    if (Addr - Before < SlotBytes)
      return std::nullopt;
    Begin = std::max(Begin, Before + SlotBytes);
  }
  if (Next != Unnamed.end() && *Next < End)
    End = *Next;
  if (!Holds(limits::kMaxWholeProgramStretchLen))
    return std::nullopt;
  return std::pair{Begin, static_cast<uint64_t>(End - Begin)};
}

const HighCImageFunctionSymbols &HighCWriter::imageFunctionSymbols() {
  if (SharedFunctionSymbols)
    return *SharedFunctionSymbols;
  if (!OwnFunctionSymbols)
    OwnFunctionSymbols = collectImageFunctionSymbols(*Opts.Image);
  return *OwnFunctionSymbols;
}

void HighCWriter::readUnnamedCodeSlots() {
  UnnamedCodeSlots.clear();
  if (!Opts.Image || !Opts.WholeProgram)
    return;
  const unsigned SlotBytes = pointerBytes(Opts.TheArch);
  const HighCImageFunctionSymbols &Symbols = imageFunctionSymbols();
  const auto Begins = [&](va_t Entry) {
    return DefinedFunctionsByAddress.count(Entry) || Symbols.count(Entry);
  };
  // The slots are in address order (CodePtrRelocSlots).
  for (const va_t Slot : Opts.Image->CodePtrRelocSlots) {
    const uint8_t *Bytes = Opts.Image->readVA(Slot, SlotBytes);
    if (!Bytes)
      continue;
    va_t Target =
        readPtr(Bytes, SlotBytes == 8, archLittleEndian(Opts.TheArch));
    if (const auto Entry = relocatedCodePointerEntry(*Opts.Image, Target);
        Entry && Begins(*Entry))
      continue;
    UnnamedCodeSlots.push_back(Slot);
  }
}

va_t HighCWriter::imageBytesEnd(va_t Begin, va_t End) const {
  va_t Held = Begin;
  if (!Opts.Image)
    return Held;
  for (const Segment &Seg : Opts.Image->Segments) {
    // What readVA reads: the bytes the segment holds.  A loader zero-fills
    // a section's uninitialized tail into them, as the PE loader does, and
    // a zero byte needs no initializer either: the end is past the last
    // nonzero byte.
    const uint64_t Bytes = Seg.Data.size();
    if (!Bytes || Seg.VA >= End || Seg.VA + Bytes <= Begin)
      continue;
    // Only a nonzero byte past the end found so far moves it.
    const va_t From = std::max({Begin, Seg.VA, Held});
    const va_t To = std::min<va_t>(End, Seg.VA + Bytes);
    if (To <= From)
      continue;
    const auto First = Seg.Data.begin() + (From - Seg.VA);
    const auto Last = Seg.Data.begin() + (To - Seg.VA);
    const auto Nonzero = std::find_if(std::make_reverse_iterator(Last),
                                      std::make_reverse_iterator(First),
                                      [](uint8_t Byte) { return Byte != 0; });
    if (Nonzero.base() != First)
      Held = Seg.VA + (Nonzero.base() - Seg.Data.begin());
  }
  return Held;
}

bool HighCWriter::objectOutgrowsLiteral(va_t Addr,
                                        llvm::StringRef Literal) const {
  // The unit defines a declared object whole: its address is the object's.
  if (declaredObjectAt(Addr))
    return true;
  const auto Object = ImageObjects.find(Addr);
  if (!Opts.Image || Object == ImageObjects.end() || Object->second.String)
    return false;
  const ImageObject &Held = Object->second;
  if (Held.NeedsEnclosingStorage)
    return true;
  uint64_t Extent =
      std::max<uint64_t>({Held.Type ? Held.Type->Size : uint64_t{0},
                          Held.ArrayBytes, Held.IndexedBytes});
  for (const uint16_t Width : Held.MemoryWidths)
    Extent = std::max<uint64_t>(Extent, Width);
  // The literal's units run to its terminator, which ends it inside the
  // object when the object holds more.
  const unsigned Unit = Literal.starts_with("L\"") || Literal.starts_with("u\"")
                            ? 2
                        : Literal.starts_with("U\"") ? 4
                                                     : 1;
  for (uint64_t At = 0; At + Unit <= Extent; At += Unit) {
    const uint8_t *Bytes = Opts.Image->readVA(Addr + At, Unit);
    if (!Bytes)
      return false;
    if (std::all_of(Bytes, Bytes + Unit, [](uint8_t Byte) { return !Byte; }))
      return At + Unit < Extent;
  }
  return false;
}

const HighCWriter::InteriorLiteral *
HighCWriter::interiorStringAt(va_t Addr) const {
  if (!Opts.Image || Opts.Image->isCodeAddress(Addr))
    return nullptr;
  if (const Segment *Seg = Opts.Image->getSegmentFor(Addr);
      !Seg || !Seg->isReadable() || Seg->isWritable())
    return nullptr;
  auto [Known, Added] = InteriorLiterals.try_emplace(Addr);
  if (Added) {
    const auto IsText = [](uint8_t Byte) {
      return Byte >= 0x20 ? Byte != 0x7F
                          : Byte == '\t' || Byte == '\n' || Byte == '\r';
    };
    va_t Start = Addr;
    for (size_t Read = 0;
         Start && Read < ::neverd::limits::backend::kCTypeFormatStringWindow;
         ++Read) {
      const uint8_t *Byte = Opts.Image->readVA(Start - 1, 1);
      if (!Byte || !IsText(*Byte))
        break;
      --Start;
    }
    if (Start != Addr)
      if (auto Literal = stringLiteral(Start);
          Literal && Literal->front() == '"' &&
          !objectOutgrowsLiteral(Start, *Literal)) {
        uint64_t Bytes = 0;
        for (const uint8_t *Byte;
             (Byte = Opts.Image->readVA(Start + Bytes, 1)) && *Byte;)
          ++Bytes;
        Known->second = InteriorLiteral{Start, std::move(*Literal), Bytes + 1};
      }
  }
  if (!Known->second)
    return nullptr;
  const InteriorLiteral &String = *Known->second;
  uint64_t Extent = 1;
  if (const auto Object = ImageObjects.find(Addr);
      Object != ImageObjects.end()) {
    const ImageObject &Held = Object->second;
    if (Held.Written || Held.alignment() > 1 ||
        (Held.AddressTaken && Held.IndexedBytes && Opts.Image->X86LinuxSites))
      return nullptr;
    Extent = std::max<uint64_t>(
        {Extent, Held.Type ? uint64_t(Held.Type->Size) : uint64_t{0},
         Held.ArrayBytes, Held.IndexedBytes});
    for (const uint16_t Width : Held.MemoryWidths)
      Extent = std::max<uint64_t>(Extent, Width);
  }
  const uint64_t Offset = Addr - String.Start;
  if (Offset + Extent > String.ArrayBytes)
    return nullptr;
  return &String;
}

std::optional<std::string> HighCWriter::literalInterior(va_t Addr) const {
  const auto *Text = interiorStringAt(Addr);
  if (!Text)
    return std::nullopt;
  return "(" + Text->Literal + " + " + std::to_string(Addr - Text->Start) + ")";
}

const HighCWriter::ImageBacking *
HighCWriter::imageBackingAt(va_t Address) const {
  const auto After = llvm::upper_bound(
      ImageBackings, Address,
      [](va_t At, const ImageBacking &Backing) { return At < Backing.Base; });
  const auto Holds = [Address](const ImageBacking &Backing) {
    return Address < Backing.End;
  };
  // Where no two share a byte only the last that begins there or before can
  // hold it.
  const auto From = ImageBackingsOverlap || After == ImageBackings.begin()
                        ? ImageBackings.begin()
                        : std::prev(After);
  const auto Found = std::find_if(From, After, Holds);
  return Found == After ? nullptr : &*Found;
}

// The linker owns one relocated object. A separate ELF function view
// can see just its tag and the extern, not the union's members. Address
// its representation directly; the offset includes any alignment prefix.
// In the unit defining the storage, keep the member names on initializers.
static std::string backingByteAddress(const HighCWriter &W,
                                      const HighCWriter::ImageBacking &Backing,
                                      va_t Address) {
  const auto Offset = Backing.Pad + (Address - Backing.Base);
  if (!Backing.Words.empty() && W.CurrentFunc && !W.Opts.WholeProgram &&
      W.Opts.Format == BinaryFormat::ELF) {
    std::string Bytes = "((unsigned char *)&" + Backing.Words;
    if (Offset)
      Bytes += " + " + std::to_string(Offset);
    return Bytes + ")";
  }
  return "&" + Backing.Name + "[" + std::to_string(Offset) + "]";
}

std::optional<std::string> HighCWriter::imageBackingAddress(va_t Addr) const {
  if (const ImageBacking *Backing = imageBackingAt(Addr))
    return backingByteAddress(*this, *Backing, Addr);
  // Any other address of the image, one past its end included, lies in the
  // original loaded image storage, by its offset there as the image's
  // addresses read: but a function's, which is the translated function.
  if (OriginalImageStorage && Addr >= OriginalImageStorage->Base &&
      Addr <= OriginalImageStorage->End && !FunctionAddressNames.count(Addr))
    return "&" + OriginalImageStorage->Name + "[0x" +
           llvm::utohexstr(Addr - OriginalImageStorage->Base) + "]";
  return std::nullopt;
}

std::optional<std::string>
HighCWriter::imageStorageAddress(va_t Address) const {
  if (auto Part = declaredPartAddress(Address))
    return std::move(Part->Text);
  return imageBackingAddress(Address);
}

std::string HighCWriter::backingObject(const ImageBacking &Backing) const {
  if (Backing.Declared)
    return ImageObjects.at(Backing.Base).Name;
  return Backing.Words.empty() ? Backing.Name : Backing.Words;
}

std::optional<std::string>
HighCWriter::ownedImageBackingAddress(const HighExpr &Const) const {
  // A relocation's owner is the section it names.  Inside that section an
  // address is whatever object lies there; one past its end no object of
  // the section starts, and the next section's first object is no owner.
  const va_t Owner = Const.AddressOwnerVA;
  if (Opts.Image && isExactAddressProvenance(Const.ConstProvenance) &&
      Owner != InvalidVA && Const.ConstVal != 0)
    for (const Section &Sec : Opts.Image->Sections) {
      if (!Sec.isReadable() || Sec.VA != Owner || Sec.Size == 0 ||
          Sec.Size > InvalidVA - Sec.VA || Const.ConstVal != Sec.VA + Sec.Size)
        continue;
      if (auto End =
              imageBackingAddressWith(Const.ConstVal, Const.ConstVal - 1))
        return End;
      break;
    }
  return imageBackingAddress(Const.ConstVal);
}

std::optional<std::string>
HighCWriter::imageBackingAddressWith(va_t Address, va_t From) const {
  if (From > Address)
    return std::nullopt;
  const ImageBacking *Backing = imageBackingAt(From);
  if (!Backing || Address > Backing->End)
    return std::nullopt;
  return backingByteAddress(*this, *Backing, Address);
}

std::optional<va_t> HighCWriter::anchoredOwner(const HighExpr &Const) const {
  if (!Opts.Image || Const.Kind != ExprKind::Const ||
      !isExactAddressProvenance(Const.ConstProvenance) ||
      Const.AddressOwnerVA == InvalidVA)
    return std::nullopt;
  if (linkedGlobalPointerAnchor(*Opts.Image, Const.ConstVal) ==
      Const.AddressOwnerVA)
    return Const.AddressOwnerVA;
  const auto Anchor = Opts.Image->RodataAnchorSeg.find(Const.ConstVal);
  if (Anchor == Opts.Image->RodataAnchorSeg.end() ||
      Anchor->second != Const.AddressOwnerVA ||
      Const.ConstVal >= Anchor->second)
    return std::nullopt;
  return Anchor->second;
}

std::optional<std::string>
HighCWriter::anchoredOwnerAddress(const HighExpr &Const) const {
  const std::optional<va_t> Owner = anchoredOwner(Const);
  if (!Owner)
    return std::nullopt;
  std::optional<std::string> Object = stringLiteral(*Owner);
  if (!Object)
    Object = imageStorageAddress(*Owner);
  if (!Object)
    if (const auto Name = imageObjectName(*Owner)) {
      const auto It = ImageObjects.find(*Owner);
      Object =
          It != ImageObjects.end() && It->second.String ? *Name : "&" + *Name;
    }
  if (!Object)
    return std::nullopt;
  const bool WordGP =
      (isMIPSN32(Opts.TheArch) || isMIPSEABI(Opts.TheArch)) &&
      linkedGlobalPointerAnchor(*Opts.Image, Const.ConstVal) == *Owner;
  const va_t VA = WordGP ? uint32_t(Const.ConstVal) : Const.ConstVal;
  const bool Below = VA < *Owner;
  std::string Address = "((uintptr_t)" + *Object + (Below ? " - " : " + ") +
                        std::to_string(Below ? *Owner - VA : VA - *Owner) + ")";
  if (WordGP)
    return "((int64_t)(int32_t)(uintptr_t)" + Address + ")";
  return Address;
}

HighCWriter::ImageSymbolName HighCWriter::imageSymbolName(va_t Addr) const {
  ImageSymbolName Named;
  if (const std::string *User = Opts.userName(Addr))
    Named.Raw = *User;
  // A literal's symbol spells its text, not a name (MSVC's `??_C@`).
  if (Named.Raw.empty() && Dbg) {
    if (auto Data = Dbg->resolveDataObject(Addr);
        Data && !Data->Name.empty() && !isStringLiteralName(Data->Name))
      Named.Raw = Data->Name;
  }
  if (Named.Raw.empty() && Opts.Image) {
    if (const Symbol *Sym = imageStorageSymbolAt(Addr);
        Sym && !Sym->IsFunc && !Sym->Name.empty() &&
        llvm::StringRef(Sym->Name).find(kAutoFuncPrefix) != 0) {
      // A mangled name keeps the underscores its scheme starts with
      // (`_ZTV8QDomNode` is `QDomNode_vtable`).  A comment reads a name the
      // identifier is spelled from: `vtable for QDomNode`, Go's
      // `main.Flags`, or `__dso_handle`, whose underscores C drops.
      const llvm::StringRef CName =
          cNameOfSymbol(Sym->Name, Opts.Format, Opts.TheArch);
      Named.Raw = symbolScheme(CName) != SymbolScheme::None
                      ? CName.str()
                      : stripLeadingUnderscores(Sym->Name).str();
      // An object named as an import slot (`__imp_X`) is that slot, a
      // variable such as MinGW's, and not the function `X` a call through
      // it reaches, which symbolComment() reads it as.
      Named.Readable = stripImportSymbolPrefix(CName) != CName &&
                               symbolScheme(CName) == SymbolScheme::None &&
                               isPlainSymbolText(CName)
                           ? CName.str()
                           : symbolComment(CName, Named.Raw);
      Named.Symbol = Sym->Name;
    }
  }
  return Named;
}

namespace {
/// The type of a C library header's data object (LibCDataObjects.def) as
/// HighC holds it: a pointer of the target's width, an int, or a long; null
/// for another type, which the code's accesses then give the object.
TypeRef headerDataObjectType(const char *Type, Arch A, BinaryFormat F) {
  if (!Type)
    return nullptr;
  const llvm::StringRef Spelled(Type);
  if (Spelled.ends_with("*")) {
    TypeRef Pointer = NdType::makePtr();
    Pointer->Size = pointerBytes(A);
    return Pointer;
  }
  if (Spelled == "int")
    return NdType::makeInt(4, true);
  if (Spelled == "long")
    return NdType::makeInt(F == BinaryFormat::COFF ? 4 : pointerBytes(A), true);
  return nullptr;
}
} // namespace

void HighCWriter::noteImageObject(va_t Addr, const TypeRef &Ty, bool Written,
                                  bool MemoryAccess) {
  if (!isImageDataAddress(Addr))
    return;
  ImageObject &Obj = ImageObjects[Addr];
  // An object of its declared type keeps it: the access says what it reaches.
  if (Obj.Declared) {
    uint64_t &Reached = Obj.Reached[Addr];
    Reached = std::max<uint64_t>(Reached, Ty ? Ty->Size : 0);
    Obj.Written |= Written;
    return;
  }
  if (MemoryAccess && Ty)
    Obj.MemoryWidths.insert(Ty->Size);
  if (Obj.Name.empty()) {
    const ImageSymbolName Named = imageSymbolName(Addr);
    if (!Named.Raw.empty()) {
      // A C alias can step around a function, but its linker label still
      // owns the original spelling. Do not define reconstructed data there.
      if (imageFunctionOwnsLinkIdentifier(Named.Raw) &&
          !GlobalIdentifierAllocator.holds(Named.Raw))
        GlobalIdentifierAllocator.allocateVerbatim(Named.Raw);
      // A name C cannot spell, as Rust's `<T as Trait>::{vtable}`, takes the
      // object's address: a constant fallback named different objects alike,
      // which units of different functions then both defined.
      Obj.Name = GlobalIdentifierAllocator.allocate(
          Named.Raw, makeSyntheticGlobalName(Addr));
    }
    // The image's copy of an object a C library header declares is the
    // header's, by its name: the copy relocation gives the program one.
    if (!Named.Raw.empty() && Obj.Name == Named.Raw)
      if (const char *Header = libc::headerOfDataObject(Named.Raw)) {
        Obj.Header = Header;
        Obj.HeaderType = headerDataObjectType(libc::typeOfDataObject(Named.Raw),
                                              Opts.TheArch, Opts.Format);
        Obj.HeaderBytes = !Obj.HeaderType;
      }
    // An identifier spelled from the name, or numbered after another object
    // took it, has the name in its comment.
    Obj.Readable = !Named.Readable.empty() || Named.Raw.empty()
                       ? Named.Readable
                       : symbolComment(Named.Raw, Obj.Name);
    if (!Named.Symbol.empty())
      Obj.Symbol = Named.Symbol;
    if (Obj.Symbol.empty())
      Obj.Symbol = Named.Raw;
    // Debug globals have a declaration even when loads use integer machine
    // carriers. Retain pointer storage, without changing individual widths.
    Obj.DebugType = globalPointerTypeAt(Addr, pointerBytes(Opts.TheArch));
  }
  auto NamedDisplayPointer = [](const TypeRef &Type) {
    return Type && Type->Kind == NdTypeKind::Ptr && Type->Pointee &&
           !Type->Pointee->SourceName.empty();
  };
  if (Ty && Obj.WeakType) {
    Obj.Type = Ty;
    Obj.WeakType = false;
  } else if (Ty) {
    if (!Obj.Type)
      Obj.Type = Ty;
    else if (NamedDisplayPointer(Ty) && !NamedDisplayPointer(Obj.Type) &&
             Ty->Size >= Obj.Type->Size)
      Obj.Type = Ty;
    else if (!NamedDisplayPointer(Obj.Type) && Ty->Size > Obj.Type->Size)
      Obj.Type = Ty;
  }
  if (!Obj.Type)
    Obj.Type = NdType::makeInt(4);
  if (Obj.DebugType) {
    Obj.Type = Obj.DebugType;
    Obj.WeakType = false;
  }
  // vcruntime.h declares the image's cookie as uintptr_t. Retain the
  // image's definition and initializer with the declared unsigned width.
  if (Opts.Format == BinaryFormat::COFF && Obj.Name == "__security_cookie" &&
      Obj.Type->Kind == NdTypeKind::Int &&
      Obj.Type->Size == pointerBytes(Opts.TheArch))
    Obj.Type = NdType::makeInt(Obj.Type->Size, false);
  // A header's object has the type the header declares it with; of a
  // pointer, the accesses may say what it points to.
  if (Obj.HeaderType && !(Obj.HeaderType->Kind == NdTypeKind::Ptr &&
                          Obj.Type->Kind == NdTypeKind::Ptr &&
                          Obj.Type->Size == Obj.HeaderType->Size)) {
    Obj.Type = Obj.HeaderType;
    Obj.WeakType = false;
  }
  Obj.Written |= Written;
  if (Opts.SourceMap && CurrentFunc && !sourceBodyOrigin(*CurrentFunc)) {
    SourceVariable Variable;
    Variable.Function = CurrentFunc->Entry;
    Variable.Address = Addr;
    Variable.Id = "global:" + std::to_string(Addr);
    Variable.Name = Obj.Name;
    Variable.Bytes = Obj.Type->Size;
    Variable.Type = Obj.Type;
    recordSourceVariable(Opts.SourceMap->Variables, std::move(Variable));
  }
  if (Opts.VariableTypes)
    if (TypeRef Stated = Opts.VariableTypes->global(Addr, Obj.Type->Size)) {
      if ((Stated->Kind == NdTypeKind::Float) !=
          (Obj.Type->Kind == NdTypeKind::Float))
        throw std::runtime_error(
            "source object type changes floating-point bit interpretation");
      Obj.Type = Stated;
      Obj.WeakType = false;
      Obj.Header.clear();
      Obj.HeaderType.reset();
    }
}

void HighCWriter::noteImageAddress(va_t Addr) {
  if (!isImageDataAddress(Addr))
    return;
  if (auto It = ImageObjects.find(Addr);
      It != ImageObjects.end() && It->second.Type)
    return;
  // The address alone stands in with an integer as wide as the object its
  // symbol sizes, else as the accesses that name it, or the pointer a
  // relocated slot holds, which the type of any access replaces.
  uint64_t Size = Opts.Image ? SymbolSizes.largestAt(*Opts.Image, Addr) : 0;
  if (!Size)
    if (const auto *Widths = Opts.dataAccessWidths())
      Size = Widths->at(Addr).value_or(0);
  if (!Size && Opts.Image &&
      (Opts.Image->CodePtrRelocSlots.count(Addr) ||
       Opts.Image->DataPtrRelocSlots.count(Addr)))
    Size = Opts.Image->getPointerSize();
  noteImageObject(
      Addr,
      NdType::makeInt(Size == 1 || Size == 2 || Size == 4 || Size == 8 ? Size
                                                                       : 2),
      false);
  ImageObjects[Addr].WeakType = !ImageObjects[Addr].DebugType;
}

std::optional<uint64_t>
HighCWriter::dataNameWidth(va_t Addr, const ImageObject &Obj) const {
  if (const auto *Widths = Opts.dataAccessWidths()) {
    if (const auto Width = Widths->at(Addr); Width && *Width)
      return *Width;
    return std::nullopt;
  }
  if (Obj.MemoryWidths.size() == 1)
    return *Obj.MemoryWidths.begin();
  return std::nullopt;
}

bool HighCWriter::isParamCopy(const HighExpr &E) const {
  const HighExpr *Cur = unwrapIntegerView(&E);
  return Cur && (Cur->Kind == ExprKind::Var || Cur->Kind == ExprKind::Phi) &&
         Cur->Var.Kind == MedVar::Param;
}

bool HighCWriter::isAddressTakenSlot(llvm::StringRef Name) const {
  if (Name.empty())
    return false;
  for (const auto &[_, Slot] : FrameSlots)
    if (Slot.AddressTaken && Slot.Name == Name)
      return true;
  return false;
}

bool HighCWriter::slotChangesUnseen(llvm::StringRef Name) const {
  return !Name.empty() && llvm::any_of(FrameSlots, [&](const auto &Entry) {
    const NamedFrameSlot &Slot = Entry.second;
    return (Slot.AddressTaken || Slot.FilterWrites) && Slot.Name == Name;
  });
}

bool HighCWriter::hidesAddressTakenParamHome(llvm::StringRef Slot,
                                             const HighExpr &Val) const {
  if (auto Src = copyForwardSource(Val)) {
    if (*Src == "result" || *Src == "this")
      return true;
    if (!IndirectReturnName.empty() && *Src == IndirectReturnName)
      return true;
  }
  if (Val.Type && Val.Type->Kind == NdTypeKind::Ptr)
    return true;
  for (const auto &[_, FrameSlot] : FrameSlots) {
    if (FrameSlot.Name == Slot && FrameSlot.Type &&
        !FrameSlot.Type->SourceName.empty())
      return true;
  }
  return false;
}

bool HighCWriter::isEmittedParamName(llvm::StringRef Name) const {
  if (Name.empty())
    return false;
  if (isReservedParamDisplayName(Name))
    return true;
  if (CurrentFunc) {
    for (const HighParam &Param : CurrentFunc->Params)
      if (!Param.Name.empty() && Name == Param.Name)
        return true;
  }
  for (const auto &[_, Display] : ParamDisplayNames)
    if (!Display.empty() && Name == Display)
      return true;
  if (Name.starts_with("arg") && Name.size() > 3 &&
      llvm::all_of(Name.drop_front(3), [](char Ch) {
        return std::isdigit(static_cast<unsigned char>(Ch));
      }))
    return true;
  return false;
}

bool HighCWriter::namesFileScope(llvm::StringRef Name) const {
  const std::string Key = Name.str();
  return GlobalIdentifierAllocator.holds(Name) || UnitCallTargets.count(Key) ||
         ExternFuncs.count(Key) || DefinedFuncs.count(Key) ||
         RecordTypedefs.count(Key);
}

const llvm::StringSet<> &
HighCWriter::fileScopeNames(const HighFunc &Function) const {
  if (FileScopeNamesOf == &Function && FileScopeNamesEntry == Function.Entry)
    return FileScopeNames;
  FileScopeNamesOf = &Function;
  FileScopeNamesEntry = Function.Entry;
  FileScopeNames.clear();
  llvm::SmallPtrSet<const HighExpr *, 32> Seen;
  const auto Visit = [&](auto &Self, const ExprPtr &E) -> void {
    if (!E || !Seen.insert(E.get()).second)
      return;
    if (E->Kind == ExprKind::Call) {
      FileScopeNames.insert(callIdentifier(*E));
    } else if (E->Kind == ExprKind::Const) {
      if (const auto Routine = FunctionAddressNames.find(E->ConstVal);
          Routine != FunctionAddressNames.end())
        FileScopeNames.insert(functionAddressIdentifier(Routine->second));
      // An address inside an object prints as a distance from it.
      if (const auto After = ImageObjects.upper_bound(E->ConstVal);
          After != ImageObjects.begin())
        FileScopeNames.insert(std::prev(After)->second.Name);
    }
    E->forEachChildExpr([&](const ExprPtr &Child) { Self(Self, Child); });
  };
  walkStmts(Function.Body, [&](const HighStmt &Stmt) {
    forEachExprAndFilter(Stmt, [&](const ExprPtr &E) { Visit(Visit, E); });
  });
  return FileScopeNames;
}

const std::optional<FunctionSym> &
HighCWriter::resolvedFunction(const HighFunc &Function) const {
  auto *Debug = functionDebugContext(Function);
  if (!Debug) {
    static const std::optional<FunctionSym> None;
    return None;
  }
  auto [It, Added] = ResolvedFunctions.try_emplace(Function.Entry);
  if (Added)
    It->second = Debug->resolveFunction(Function.Entry);
  return It->second;
}

bool HighCWriter::isReservedParamDisplayName(llvm::StringRef Name) const {
  if (Name.empty())
    return false;
  if (!IndirectReturnName.empty() && Name == IndirectReturnName)
    return true;
  if (CurrentFunc) {
    for (const HighParam &Param : CurrentFunc->Params)
      if (!Param.Name.empty() && Name == Param.Name)
        return true;
  }
  for (const auto &[_, Display] : ParamDisplayNames)
    if (!Display.empty() && Name == Display)
      return true;
  if (Dbg && CurrentFunc) {
    if (const auto &FS = resolvedFunction(*CurrentFunc); FS) {
      if (isMsvcIndirectReturn(FS->ReturnType, Opts.TheArch, Opts.Format) &&
          Name == "result")
        return true;
      for (const auto &Param : FS->Params)
        if (!Param.first.empty() && Name == Param.first)
          return true;
    }
    // The names the debug signature gives the parameters where they arrive,
    // such as `p_8` for a record's second register.  Compared in place:
    // copying each one for every slot of a large function is the same test.
    bindParams(*CurrentFunc);
    for (const std::string &DebugName : ParamDebugNames)
      if (!DebugName.empty() && Name == DebugName)
        return true;
  }
  return false;
}

bool HighCWriter::isIncomingParamReuseAssign(const HighStmt &Stmt) const {
  if (Stmt.Kind != StmtKind::Assign || !Stmt.Dst || !Stmt.Val)
    return false;
  if (Stmt.Dst->Kind != ExprKind::Var && Stmt.Dst->Kind != ExprKind::Phi)
    return false;
  if (Stmt.Dst->Var.Kind != MedVar::Param)
    return false;
  const HighExpr *Src = unwrapIntegerView(Stmt.Val.get());
  if (!Src || (Src->Kind != ExprKind::Var && Src->Kind != ExprKind::Phi))
    return false;
  if (Src->Var.Kind == MedVar::Param)
    return Src->Var.Id != Stmt.Dst->Var.Id;
  return true;
}

bool HighCWriter::exceptionClausesUseFunctionFrame() const {
  return CurrentFunc && CurrentFunc->ExceptionMetadata &&
         (CurrentFunc->ExceptionMetadata->Itanium ||
          CurrentFunc->ExceptionMetadata->SEH);
}

bool HighCWriter::isCatchFuncletParentFrame(const MedVar &V) const {
  if (!CurrentFunc || Opts.TheArch != Arch::X64 ||
      exceptionClausesUseFunctionFrame())
    return false;
  if (V.Kind != MedVar::Param || V.Id != 1)
    return false;
  // Inside a catch body, rdx is always the establisher frame, even when the
  // parent also has an rdx argument. Itanium and SEH clauses were excluded
  // above: their Param 1 is the printed function's own second argument.
  if (InEHClauseBody)
    return true;
  // Whole-function walks (local decls) do not set InEHClauseBody. A Param 1
  // the parent does not own is the attached funclet frame pointer.
  return static_cast<size_t>(V.Id) >= CurrentFunc->Params.size();
}

const HighExpr *
HighCWriter::parentFrameStoredValue(const HighStmt &Stmt) const {
  if (!InEHClauseBody || exceptionClausesUseFunctionFrame())
    return nullptr;
  const HighExpr *Addr = nullptr;
  const HighExpr *Val = nullptr;
  if (Stmt.Kind == StmtKind::Store && Stmt.StoreAddr && Stmt.StoreVal) {
    Addr = Stmt.StoreAddr.get();
    Val = Stmt.StoreVal.get();
  } else if (Stmt.Kind == StmtKind::Assign && Stmt.Dst && Stmt.Val &&
             Stmt.Dst->Kind == ExprKind::Load && !Stmt.Dst->Operands.empty()) {
    Addr = Stmt.Dst->Operands[0].get();
    Val = Stmt.Val.get();
  }
  if (!Addr || !Val)
    return nullptr;
  return frameDisplacement(*Addr) ? Val : nullptr;
}

std::optional<std::string>
HighCWriter::copyForwardSource(const HighExpr &E) const {
  if (E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi)
    return copyForwardName(varName(E.Var));
  // A partial read is not a copy of the parameter in the whole slot, even
  // while the slot's own forwarding candidate is still being collected.
  if (E.Kind == ExprKind::Load && !E.Operands.empty())
    if (auto Slot = namedFrameSlot(*E.Operands[0], E.Type))
      return copyForwardName(*Slot);
  return std::nullopt;
}

std::string HighCWriter::condStr(const HighExpr &E) {
  std::string Text = condStrImpl(E);
  return SourceRecorder && CurrentFunc
             ? SourceRecorder->expression(CurrentFunc->Entry, E,
                                          std::move(Text))
             : std::move(Text);
}

std::string HighCWriter::condStrImpl(const HighExpr &E) {
  if ((E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi) &&
      ValueForward.empty())
    return truthOperandStr(E);
  const HighExpr *Cur = truthTestedValue(&E);
  if (Cur)
    if (auto Logical =
            logicalChoiceStr(*Cur, /*Inverted=*/false, /*Tested=*/true))
      return std::move(*Logical);
  auto IsZeroLike = [this](const ExprPtr &Op) {
    if (!Op)
      return false;
    const HighExpr *Z = unwrapIntegerView(Op.get());
    return Z && Z->Kind == ExprKind::Const && Z->ConstVal == 0;
  };
  if (Cur && Cur->Kind == ExprKind::BinOp && Cur->Operands.size() == 2 &&
      Cur->Operands[0] && Cur->Operands[1] && Cur->Op == NdOp::INT_NOTEQUAL &&
      !comparisonConstant(*Cur)) {
    if (IsZeroLike(Cur->Operands[1]))
      return condStr(*Cur->Operands[0]);
    if (IsZeroLike(Cur->Operands[0]))
      return condStr(*Cur->Operands[1]);
  }
  if (Cur && Cur->Kind == ExprKind::BinOp && Cur->Operands.size() == 2 &&
      Cur->Operands[0] && Cur->Operands[1] && Cur->Op == NdOp::INT_EQUAL) {
    const HighExpr *X = nullptr;
    if (IsZeroLike(Cur->Operands[1]))
      X = truthTestedValue(Cur->Operands[0].get());
    else if (IsZeroLike(Cur->Operands[0]))
      X = truthTestedValue(Cur->Operands[1].get());
    if (X) {
      if (const HighExpr *Call = typedCallResult(X))
        return "!" + exprStr(*Call, 99);
      if (X->Kind == ExprKind::Call)
        return "!" + exprStr(*X, 99);
    }
  }
  if (Cur && Cur->Kind == ExprKind::BinOp && Cur->Operands.size() == 2 &&
      Cur->Operands[0] && Cur->Operands[1] &&
      (Cur->Op == NdOp::BOOL_AND || Cur->Op == NdOp::BOOL_OR)) {
    if (Cur->Op == NdOp::BOOL_AND) {
      // `x && !(x < 0)` is the signed `test; jle` split. Print `x > 0`.
      auto NonzeroOperand = [&](const HighExpr *Test) -> const HighExpr * {
        Test = truthTestedValue(Test);
        if (Test && Test->Kind == ExprKind::BinOp &&
            Test->Op == NdOp::INT_NOTEQUAL && Test->Operands.size() == 2) {
          if (IsZeroLike(Test->Operands[1]))
            return Test->Operands[0].get();
          if (IsZeroLike(Test->Operands[0]))
            return Test->Operands[1].get();
        }
        return Test;
      };
      // The value tested by `!(x < 0)`, `(x < 0) == 0`, or the normalized
      // `0 <= x`, and the width of that test.
      auto NonNegativeValue = [&](const HighExpr *E,
                                  uint16_t &Bytes) -> ExprPtr {
        E = truthTestedValue(E);
        if (!E || E->Operands.empty() || !E->Operands[0])
          return nullptr;
        if (E->Kind == ExprKind::BinOp && E->Op == NdOp::INT_SLESSEQUAL &&
            E->Operands.size() == 2 && E->Operands[1] &&
            IsZeroLike(E->Operands[0])) {
          Bytes = zeroTestBytes(*E->Operands[1], *E->Operands[0]);
          return E->Operands[1];
        }
        const HighExpr *Below = nullptr;
        if (E->Kind == ExprKind::UnaryOp && E->Op == NdOp::BOOL_NOT)
          Below = E->Operands[0].get();
        else if (E->Kind == ExprKind::BinOp && E->Op == NdOp::INT_EQUAL &&
                 E->Operands.size() == 2 && E->Operands[1])
          Below = IsZeroLike(E->Operands[1])   ? E->Operands[0].get()
                  : IsZeroLike(E->Operands[0]) ? E->Operands[1].get()
                                               : nullptr;
        if (!Below)
          return nullptr;
        const HighExpr *Cmp = truthTestedValue(Below);
        if (!Cmp || Cmp->Kind != ExprKind::BinOp ||
            Cmp->Op != NdOp::INT_SLESS || Cmp->Operands.size() != 2 ||
            !Cmp->Operands[0] || !IsZeroLike(Cmp->Operands[1]))
          return nullptr;
        Bytes = zeroTestBytes(*Cmp->Operands[0], *Cmp->Operands[1]);
        return Cmp->Operands[0];
      };
      for (unsigned Truth = 0; Truth != 2; ++Truth) {
        uint16_t Bytes = 0;
        const ExprPtr Value =
            NonNegativeValue(Cur->Operands[1 - Truth].get(), Bytes);
        if (!Value || !Bytes ||
            !sameComparisonValue(
                truthTestedValue(NonzeroOperand(Cur->Operands[Truth].get())),
                truthTestedValue(Value.get())) ||
            !readsSameBytes(Cur->Operands[0].get(), Cur->Operands[1].get()))
          continue;
        // Printed as the negated comparison, which spells the view it reads.
        return exprStr(*HighExpr::makeUnary(
            NdOp::BOOL_NOT,
            HighExpr::makeBinop(NdOp::INT_SLESSEQUAL, Value,
                                HighExpr::makeConst(0, Bytes))));
      }
    }
    std::string L = condStr(*Cur->Operands[0]);
    std::string R = condStr(*Cur->Operands[1]);
    return joinLogicalConditions(std::move(L), std::move(R),
                                 Cur->Op == NdOp::BOOL_AND);
  }
  // Boolean context: a view the test keeps whether it reads zero through is
  // no sanitizer wrap. Keep wraps on add/sub/mul.
  const HighExpr *Tested =
      Cur && Cur != &E &&
              (Cur->Kind == ExprKind::Var || Cur->Kind == ExprKind::Phi ||
               Cur->Kind == ExprKind::Call ||
               (Cur->Kind == ExprKind::UnaryOp && Cur->Op == NdOp::BOOL_NOT) ||
               (Cur->Kind == ExprKind::BinOp &&
                (Cur->Op == NdOp::INT_EQUAL || Cur->Op == NdOp::INT_NOTEQUAL ||
                 Cur->Op == NdOp::INT_LESS || Cur->Op == NdOp::INT_LESSEQUAL ||
                 Cur->Op == NdOp::INT_SLESS ||
                 Cur->Op == NdOp::INT_SLESSEQUAL)))
          ? Cur
          : &E;
  return truthOperandStr(*Tested);
}

std::string HighCWriter::truthOperandStr(const HighExpr &E) {
  const HighExpr *Enclosing = TruthTested;
  TruthTested = &E;
  std::string Text = exprStr(E);
  TruthTested = Enclosing;
  // A name declared wider than its value has bytes the test does not read.
  if (printsWiderThanItsValue(E)) {
    const auto &View = E.Type;
    const std::string Unsigned =
        !View->IsSigned && View->SourceName.empty()
            ? typeToC(View)
            : typeToC(NdType::makeInt(View->Size, false));
    return "(" + Unsigned + ")" + castOperandText(std::move(Text));
  }
  return Text;
}

std::string HighCWriter::invertedTruthValue(const HighExpr &Test,
                                            const HighExpr &Node,
                                            int ParentPrec) {
  // A branch can test x directly. A returned or stored truth value is 0 or 1.
  if (&Node != TruthTested && Test.Kind == ExprKind::UnaryOp &&
      Test.Op == NdOp::BOOL_NOT && Test.Operands.size() == 1 &&
      Test.Operands[0])
    return "!!(" + condStr(*Test.Operands[0]) + ")";
  if (&Node != TruthTested && Test.Kind == ExprKind::BinOp &&
      Test.Op == NdOp::INT_EQUAL && Test.Operands.size() == 2 &&
      Test.Operands[0] && Test.Operands[1]) {
    const auto IsZero = [&](const ExprPtr &Op) {
      const HighExpr *Literal = unwrapIntegerView(Op.get());
      return Literal && Literal->Kind == ExprKind::Const &&
             Literal->ConstVal == 0;
    };
    if (IsZero(Test.Operands[0]) || IsZero(Test.Operands[1])) {
      HighExpr NotZero = Test;
      NotZero.Op = NdOp::INT_NOTEQUAL;
      return renderBinOp(NotZero, ParentPrec);
    }
  }
  // The inverse is a condition of its own, `!a && !b` of `!(a || b)` or
  // `a >= b` of `!(a < b)`: as an operand it keeps its grouping.
  std::string Inverted = invertCondStr(Test);
  if (ParentPrec > 0 && hasTopLevelBinaryOperator(Inverted))
    Inverted = "(" + Inverted + ")";
  return Inverted;
}

std::optional<std::string>
HighCWriter::preferGreaterIfElseCond(const HighExpr &E) {
  const HighExpr *Cur = truthTestedValue(&E);
  if (!Cur || Cur->Kind != ExprKind::UnaryOp || Cur->Op != NdOp::BOOL_NOT ||
      Cur->Operands.size() != 1)
    return std::nullopt;
  const HighExpr *And = truthTestedValue(Cur->Operands[0].get());
  const HighExpr *Le = And ? strictLessComparison(*And) : nullptr;
  if (!Le)
    return std::nullopt;
  return renderBinOpOperands(*Le, 0, FoldedRelation::SwappedGreater);
}

std::string HighCWriter::invertCondStr(const HighExpr &E) {
  std::string Text = invertCondStrImpl(E);
  return SourceRecorder && CurrentFunc
             ? SourceRecorder->expression(CurrentFunc->Entry, E,
                                          std::move(Text))
             : std::move(Text);
}

std::string HighCWriter::invertCondStrImpl(const HighExpr &E) {
  const HighExpr *Cur = truthTestedValue(&E);
  if (!Cur)
    return "!(" + exprStr(E) + ")";
  if (Cur->Kind == ExprKind::UnaryOp && Cur->Op == NdOp::BOOL_NOT &&
      !Cur->Operands.empty() && Cur->Operands[0])
    return condStr(*Cur->Operands[0]);
  if (auto Logical = logicalChoiceStr(*Cur, /*Inverted=*/true, /*Tested=*/true))
    return std::move(*Logical);

  auto IsZeroLike = [this](const ExprPtr &Op) {
    if (!Op)
      return false;
    const HighExpr *Z = unwrapIntegerView(Op.get());
    return Z && Z->Kind == ExprKind::Const && Z->ConstVal == 0;
  };
  auto IsCompareOp = [](NdOp Op) {
    switch (Op) {
    case NdOp::INT_EQUAL:
    case NdOp::INT_NOTEQUAL:
    case NdOp::INT_LESS:
    case NdOp::INT_LESSEQUAL:
    case NdOp::INT_SLESS:
    case NdOp::INT_SLESSEQUAL:
    case NdOp::FLOAT_EQUAL:
    case NdOp::FLOAT_NOTEQUAL:
    case NdOp::FLOAT_LESS:
    case NdOp::FLOAT_LESSEQUAL:
    case NdOp::BOOL_AND:
    case NdOp::BOOL_OR:
    case NdOp::BOOL_XOR:
      return true;
    default:
      return false;
    }
  };
  const auto LooksBool = [&](auto &&Self, const HighExpr *Op,
                             unsigned Depth) -> bool {
    if (!Op ||
        Depth >
            ::neverd::limits::backend::
                kHighCExprWriterHighCWriterInvertCondStrImplLooksBoolDepthLimit)
      return false;
    Op = truthTestedValue(Op);
    if (!Op)
      return false;
    if (Op->Kind == ExprKind::UnaryOp && Op->Op == NdOp::BOOL_NOT)
      return true;
    if (Op->Kind != ExprKind::BinOp || Op->Operands.size() != 2)
      return false;
    if (IsCompareOp(Op->Op))
      return true;
    if (Op->Op != NdOp::INT_OR && Op->Op != NdOp::INT_AND)
      return false;
    return Self(Self, Op->Operands[0].get(), Depth + 1) &&
           Self(Self, Op->Operands[1].get(), Depth + 1);
  };

  if (Cur->Kind == ExprKind::BinOp && Cur->Operands.size() == 2 &&
      Cur->Operands[0] && Cur->Operands[1]) {
    if (Cur->Op == NdOp::BOOL_AND || Cur->Op == NdOp::INT_AND)
      if (const HighExpr *Le = strictLessComparison(*Cur))
        return renderBinOpOperands(*Le, 0, FoldedRelation::GreaterEqual);
    if (Cur->Op == NdOp::BOOL_OR || Cur->Op == NdOp::INT_OR)
      if (auto NonPositive = nonPositiveComparison(*Cur))
        return exprStr(*HighExpr::makeUnary(NdOp::BOOL_NOT, NonPositive));

    const bool BoolOr = Cur->Op == NdOp::BOOL_OR ||
                        (Cur->Op == NdOp::INT_OR &&
                         LooksBool(LooksBool, Cur->Operands[0].get(), 0) &&
                         LooksBool(LooksBool, Cur->Operands[1].get(), 0));
    const bool BoolAnd = Cur->Op == NdOp::BOOL_AND ||
                         (Cur->Op == NdOp::INT_AND &&
                          LooksBool(LooksBool, Cur->Operands[0].get(), 0) &&
                          LooksBool(LooksBool, Cur->Operands[1].get(), 0));
    if (BoolOr || BoolAnd) {
      std::string L = invertCondStr(*Cur->Operands[0]);
      std::string R = invertCondStr(*Cur->Operands[1]);
      return joinLogicalConditions(std::move(L), std::move(R), BoolOr);
    }
    if (Cur->Op == NdOp::INT_EQUAL && !comparisonConstant(*Cur)) {
      const HighExpr *X = nullptr;
      if (IsZeroLike(Cur->Operands[1]) && Cur->Operands[0])
        X = Cur->Operands[0].get();
      else if (IsZeroLike(Cur->Operands[0]) && Cur->Operands[1])
        X = Cur->Operands[1].get();
      if (X) {
        std::string S = condStr(*X);
        const HighExpr *V = unwrapIntegerView(X);
        if (V && V->Kind == ExprKind::BinOp &&
            (V->Op == NdOp::BOOL_OR || V->Op == NdOp::BOOL_AND ||
             V->Op == NdOp::INT_OR || V->Op == NdOp::INT_AND))
          return "(" + S + ")";
        return S;
      }
    }
    // `!(x >= 0)` reads as `x < 0`.
    if (Cur->Op == NdOp::INT_SLESSEQUAL && IsZeroLike(Cur->Operands[0]))
      return exprStr(*HighExpr::makeBinop(NdOp::INT_SLESS, Cur->Operands[1],
                                          Cur->Operands[0]));
    NdOp Inv = NdOp::NOP;
    switch (Cur->Op) {
    case NdOp::INT_EQUAL:
      Inv = NdOp::INT_NOTEQUAL;
      break;
    case NdOp::INT_NOTEQUAL:
      Inv = NdOp::INT_EQUAL;
      break;
    default:
      break;
    }
    if (Inv != NdOp::NOP) {
      HighExpr Flipped = *Cur;
      Flipped.Op = Inv;
      return exprStr(Flipped);
    }
  }
  return "!(" + truthOperandStr(*Cur) + ")";
}

bool HighCWriter::stmtSuppressedAsDead(const HighStmt &Stmt) const {
  // Rejecting frame-alias forwarding restores the join's own assignment.
  // Its payload and availability writes remain real even at a C label.
  return Analysis.DeadStmts.count(&Stmt) &&
         !(Stmt.Kind == StmtKind::Assign && Stmt.Dst &&
           (Stmt.Dst->Kind == ExprKind::Var ||
            Stmt.Dst->Kind == ExprKind::Phi) &&
           AmbiguousFrameAliases.count(varName(Stmt.Dst->Var)));
}

bool HighCWriter::stmtHiddenFromC(const HighStmt &Stmt) const {
  // The name of the variable an assignment writes, which several tests read.
  std::string DstName;
  if (Stmt.Kind == StmtKind::Assign && Stmt.Dst &&
      (Stmt.Dst->Kind == ExprKind::Var || Stmt.Dst->Kind == ExprKind::Phi)) {
    DstName = varName(Stmt.Dst->Var);
    // A join may need its own name after frame-alias forwarding is rejected.
    // Unknown-only copies still transport no observable value: their reads
    // diagnose missing state, so retaining the join must not revive a trap
    // on every incoming edge.
    if (UnknownOnlyNames.count(DstName) && Stmt.Val &&
        !highCExpressionHasEffect(*Stmt.Val))
      return true;
    if (AmbiguousFrameAliases.count(DstName) || JoinPhiNames.count(DstName))
      return false;
  }
  if (Analysis.DeadStmts.count(&Stmt) || Stmt.Kind == StmtKind::Nop)
    return true;
  if (vaStartStatement(Stmt))
    return true;
  if (Stmt.Kind == StmtKind::Call && Stmt.CallExpr &&
      imageAddressAlignmentHolds(*Stmt.CallExpr))
    return true;
  if (Stmt.Kind == StmtKind::Block)
    return stmtsEffectivelyEmpty(Stmt.Body);

  if (isRegistrationMaintenance(Stmt))
    return true;
  auto IsForeignFuncletParam = [&](const HighExpr &E) {
    if (!InEHClauseBody || !CurrentFunc || exceptionClausesUseFunctionFrame() ||
        !isParamCopy(E))
      return false;
    const HighExpr *Src = unwrapIntegerView(&E);
    if (!Src)
      return false;
    const std::string Name = varName(Src->Var);
    for (const auto &Param : CurrentFunc->Params)
      if (Param.Name == Name)
        return false;
    return true;
  };

  // A choice between ways that print nothing prints what its condition does.
  if (Stmt.Kind == StmtKind::If || Stmt.Kind == StmtKind::IfElse)
    return !Stmt.Cond || (stmtsEffectivelyEmpty(Stmt.Body) &&
                          (Stmt.Kind == StmtKind::If ||
                           stmtsEffectivelyEmpty(Stmt.ElseBody)) &&
                          !highEvaluationActs(*Stmt.Cond));

  if (Stmt.Kind == StmtKind::Assign) {
    if (!Stmt.Dst || !Stmt.Val)
      return true;
    if (isIncomingParamReuseAssign(Stmt))
      return true;
    if (IsForeignFuncletParam(*Stmt.Val))
      return true;
    if (Stmt.Dst->Kind == ExprKind::Load) {
      if (!Stmt.Dst->Operands.empty() &&
          Stmt.Dst->MemoryOrdering == NdMemoryOrdering::None &&
          Stmt.Dst->MemoryAddressSpace == NdMemoryAddressSpace::Default) {
        if (auto Slot = namedFrameSlot(*Stmt.Dst->Operands[0])) {
          if (isReservedParamDisplayName(*Slot))
            return true;
          if (isCompilerEHStore(Stmt, *Stmt.Val))
            return true;
          if (isParamCopy(*Stmt.Val)) {
            // Hide the Win64 sret/home write into an address-taken C
            // object (`CStringT var; f(&var)`).  An integer initializer
            // of `&slot` must stay (`var = arg0; return &var`).
            if (isAddressTakenSlot(*Slot) &&
                hidesAddressTakenParamHome(*Slot, *Stmt.Val))
              return true;
            if (auto Src = copyForwardSource(*Stmt.Val)) {
              auto It = CopyForward.find(*Slot);
              if (It != CopyForward.end() && It->second == *Src)
                return true;
            }
          }
        }
      }
    }
    if (isHiddenCopyForwardAssign(Stmt))
      return true;
    if ((Stmt.Dst->Kind == ExprKind::Var || Stmt.Dst->Kind == ExprKind::Phi)) {
      const std::string &Name = DstName;
      if (!JoinPhiNames.count(Name) &&
          (FieldForward.count(Name) || ValueForward.count(Name)))
        return true;
    }
    if ((Stmt.Dst->Kind == ExprKind::Var || Stmt.Dst->Kind == ExprKind::Phi) &&
        Stmt.Val) {
      const std::string &Name = DstName;
      if (!AmbiguousFrameAliases.count(Name)) {
        auto Alias = FrameAliases.find(Name);
        if (Alias != FrameAliases.end()) {
          if (auto Disp = frameDisplacement(*Stmt.Val);
              Disp && *Disp == Alias->second)
            return true;
          // Funclet reuse of a parent FP temp for leftover EAX / flag bits
          // is not a second home.  Keep Var/Call copies so `v = dtor();`
          // can still fold onto the following return.
          if (InEHClauseBody && Stmt.Val->Kind != ExprKind::Var &&
              Stmt.Val->Kind != ExprKind::Phi &&
              Stmt.Val->Kind != ExprKind::Call &&
              Stmt.Val->Kind != ExprKind::Load)
            return true;
        }
      }
    }
    return false;
  }

  if (Stmt.Kind == StmtKind::Store) {
    if (!Stmt.StoreAddr || !Stmt.StoreVal)
      return true;
    if (IsForeignFuncletParam(*Stmt.StoreVal))
      return true;
    if (isCompilerEHStore(Stmt, *Stmt.StoreVal))
      return true;
    if (Stmt.MemoryOrdering == NdMemoryOrdering::None &&
        Stmt.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
      if (auto Slot = namedFrameSlot(*Stmt.StoreAddr)) {
        if (isReservedParamDisplayName(*Slot))
          return true;
        if (isParamCopy(*Stmt.StoreVal)) {
          if (isAddressTakenSlot(*Slot) &&
              hidesAddressTakenParamHome(*Slot, *Stmt.StoreVal))
            return true;
          if (auto Src = copyForwardSource(*Stmt.StoreVal)) {
            auto It = CopyForward.find(*Slot);
            if (It != CopyForward.end() && It->second == *Src)
              return true;
          }
        }
      }
    }
    return false;
  }
  return false;
}

bool HighCWriter::isHiddenCopyForwardAssign(const HighStmt &Stmt) const {
  if (Stmt.Kind != StmtKind::Assign || !Stmt.Dst || !Stmt.Val)
    return false;
  if (Stmt.Dst->Kind != ExprKind::Var && Stmt.Dst->Kind != ExprKind::Phi)
    return false;
  if (!isCopyForwardDestination(Stmt.Dst->Var))
    return false;
  auto Src = copyForwardSource(*Stmt.Val);
  if (!Src)
    return false;
  auto It = CopyForward.find(varName(Stmt.Dst->Var));
  return It != CopyForward.end() && It->second == *Src;
}

bool HighCWriter::stmtsEffectivelyEmpty(
    const std::vector<HighStmt> &Stmts) const {
  for (const HighStmt &Stmt : Stmts) {
    if (Stmt.Addr != 0 && Stmt.Addr != InvalidVA &&
        GotoTargets.count(Stmt.Addr))
      return false;
    if (stmtHiddenFromC(Stmt))
      continue;
    if (InCxxCleanupBody && Stmt.Kind == StmtKind::Return)
      continue;
    return false;
  }
  return true;
}

void HighCWriter::markHiddenControlDead(const std::vector<HighStmt> &Stmts,
                                        bool Cleanup) {
  const bool SavedCleanup = InCxxCleanupBody;
  const bool SavedHandler = InEHClauseBody;
  InCxxCleanupBody = Cleanup;
  if (Cleanup)
    InEHClauseBody = true;
  for (const HighStmt &S : Stmts) {
    if ((S.Kind == StmtKind::If || S.Kind == StmtKind::IfElse) &&
        stmtHiddenFromC(S)) {
      Analysis.DeadStmts.insert(&S);
      std::function<void(const std::vector<HighStmt> &)> Kill =
          [&](const std::vector<HighStmt> &Inner) {
            for (const HighStmt &C : Inner) {
              // A choice that only supplies a known frame address prints
              // nothing. A later load or store can still need the alias.
              // Leave its definitions to ordinary use analysis so the
              // next frame-slot walk can recover the same displacement.
              if (C.Kind == StmtKind::Assign && C.Dst &&
                  isNamedValueExpr(*C.Dst) &&
                  FrameAliases.count(varName(C.Dst->Var)))
                continue;
              Analysis.DeadStmts.insert(&C);
              Kill(C.Body);
              Kill(C.ElseBody);
              Kill(C.DefaultBody);
              for (const auto &Case : C.Cases)
                Kill(Case.Body);
            }
          };
      Kill(S.Body);
      Kill(S.ElseBody);
    }
    markHiddenControlDead(S.Body, Cleanup);
    markHiddenControlDead(S.ElseBody, Cleanup);
    markHiddenControlDead(S.DefaultBody, Cleanup);
    for (const auto &Case : S.Cases)
      markHiddenControlDead(Case.Body, Cleanup);
    for (size_t C = 0; C < S.EHClauseBodies.size(); ++C) {
      const bool ClauseCleanup =
          C < S.EHClauses.size() &&
          S.EHClauses[C].Kind == HighEHClauseKind::CxxCleanup;
      markHiddenControlDead(S.EHClauseBodies[C], ClauseCleanup);
    }
  }
  InCxxCleanupBody = SavedCleanup;
  InEHClauseBody = SavedHandler;
}

} // namespace neverd

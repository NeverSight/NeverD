#include "../../../loader/Swift/SwiftBooleanSourceBinding.h"
#include "../../../loader/Swift/SwiftErrorRuntime.h"
#include "../../../loader/Swift/SwiftErrorSourceProjection.h"
#include "../CRecordCall.h"
#include "HighCWriter.h"

#include "neverd/Limits.h"
#include "neverd/backend/Limits.h"
#include "neverd/backend/c/render/AArch64/AArch64PAuthC.h"
#include "neverd/backend/llvm/AArch64/AArch64SourceResultCall.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/SourceCallABI.h"
#include "neverd/ir/high/HighSwiftErrorProjection.h"
#include "neverd/libc/LibCObjC.h"
#include "neverd/loader/MachO/CFunctionParameterCalls.h"
#include "neverd/loader/MachO/DarwinRuntimeCalls.h"
#include "neverd/loader/MachO/ImmutableNativeCalls.h"
#include "neverd/loader/ObjC/ObjCCallHints.h"
#include "neverd/loader/ObjC/ObjCSourceDeclarations.h"
#include "neverd/loader/SymbolDecoration.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/FormatVariadic.h"

#include <algorithm>
#include <stdexcept>

namespace neverd {
namespace {
#define HIGH_C_SOURCE_CALL_TEXT(Name, Text) constexpr char Name[] = Text;
#include "HighCSourceCalls.def"

std::string quotedRuntimeName(llvm::StringRef Name) {
  std::string Result = "\"";
  for (unsigned char Byte : Name.bytes()) {
    if (Byte == '\\' || Byte == '"' || Byte == '?') {
      Result += '\\';
      Result += char(Byte);
    } else if (Byte >= 0x20 && Byte <= 0x7e) {
      Result += char(Byte);
    } else {
      // Three octal digits cannot consume a following hex/decimal character,
      // and escaping '?' also prevents translation-phase trigraph surprises.
      Result += '\\';
      Result += char('0' + ((Byte >> 6) & 7));
      Result += char('0' + ((Byte >> 3) & 7));
      Result += char('0' + (Byte & 7));
    }
  }
  return Result + "\"";
}

bool scalar(const TypeRef &Type) {
  if (!Type)
    return false;
  if (Type->Kind == NdTypeKind::Float)
    return Type->Size == 4 || Type->Size == 8;
  if (Type->Kind == NdTypeKind::Ptr)
    return Type->Size == 8 && Type->Pointee;
  return Type->Kind == NdTypeKind::Int && (Type->Size == 1 || Type->Size == 2 ||
                                           Type->Size == 4 || Type->Size == 8);
}

bool integerPair(const TypeRef &Type) {
  return Type && Type->Kind == NdTypeKind::Int && Type->Size == 16;
}

std::string bad(llvm::StringRef Reason) {
  return "(0 /* bad source call: " + Reason.str() + " */)";
}

} // namespace

// HighIR retains scalar machine carriers. A floating register's bits must be
// reinterpreted at a source-call boundary, not numerically converted by C.
std::optional<std::string> HighCWriter::sourceValue(llvm::StringRef Text,
                                                    const TypeRef &Carrier,
                                                    const TypeRef &Source) {
  if (Carrier && Source && Carrier->Kind == NdTypeKind::Struct &&
      Source->Kind == NdTypeKind::Struct && equalSourceTypes(Carrier, Source))
    return Text.str();
  if (const auto Bytes = sourceComplexComponentBytes(Carrier);
      Bytes && Source && Source->RegisterReturnRecord &&
      Source->Size == 2 * Bytes && Source->Alignment == Bytes) {
    const auto Members = sourceAggregateMembers(Source);
    if (Members.size() == 2 && Members[0].ByteOffset == 0 &&
        Members[1].ByteOffset == Bytes &&
        llvm::all_of(Members, [&](const auto &Member) {
          return Member.Type->Kind == NdTypeKind::Float &&
                 Member.Type->Size == Bytes;
        }))
      // The call is evaluated once, preserving real/imaginary bits in the
      // same complete floating register record used by direct calls.
      return c_detail::sourceComplexToRecord(typeToC(Carrier), typeToC(Source),
                                             Text);
  }
  if (Carrier->Kind == NdTypeKind::Int && Source->Kind == NdTypeKind::Int &&
      Carrier->Size == Source->Size &&
      (isSourceAArch64VectorType(Carrier) || isSourceAArch64VectorType(Source)))
    return "__builtin_bit_cast(" + typeToC(Source) + ", (" + typeToC(Carrier) +
           ")(" + Text.str() + "))";
  if (integerPair(Carrier) && integerPair(Source))
    return "(" + typeToC(Source) + ")(" + Text.str() + ")";
  if (!scalar(Carrier) || !scalar(Source) || Carrier->Size != Source->Size)
    return std::nullopt;
  const bool CarrierFloat = Carrier->Kind == NdTypeKind::Float;
  const bool SourceFloat = Source->Kind == NdTypeKind::Float;
  if (CarrierFloat != SourceFloat) {
    if (Carrier->Kind == NdTypeKind::Ptr || Source->Kind == NdTypeKind::Ptr)
      return std::nullopt;
    return "__builtin_bit_cast(" + typeToC(Source) + ", (" + typeToC(Carrier) +
           ")(" + Text.str() + "))";
  }
  if (Carrier->Kind == NdTypeKind::Ptr || Source->Kind == NdTypeKind::Ptr)
    return "(" + typeToC(Source) + ")(uintptr_t)(" + Text.str() + ")";
  return "(" + typeToC(Source) + ")(" + Text.str() + ")";
}

llvm::StringRef HighCWriter::sourceConventionAttribute(
    SourceFunctionTypeHint::ConventionKind Convention) {
  switch (Convention) {
  case SourceFunctionTypeHint::ConventionKind::C:
    return "";
  case SourceFunctionTypeHint::ConventionKind::Swift:
    return "__attribute__((swiftcall)) ";
  }
  throw std::invalid_argument("Unsupported source calling convention");
}

std::string
HighCWriter::sourceParameterType(const SourceParameterTypeHint &Parameter,
                                 llvm::StringRef Name, bool DeclarationOnly) {
  // A declaration specifies the callee's ABI without copying an object.
  // Function bodies and value projections still require storage evidence.
  if (Parameter.IndirectByValue && !DeclarationOnly)
    throw std::invalid_argument(
        "Indirect by-value source parameters require a copy storage proof");
  std::string Result = Name.empty()
                           ? typeToC(Parameter.Type)
                           : declarationToC(Parameter.Type, Name.str());
  switch (Parameter.TheRole) {
  case SourceParameterTypeHint::Role::Ordinary:
    return Result;
  case SourceParameterTypeHint::Role::SwiftIndirectResult:
    return Result + " __attribute__((swift_indirect_result))";
  case SourceParameterTypeHint::Role::SwiftContext:
    return Result + " __attribute__((swift_context))";
  case SourceParameterTypeHint::Role::SwiftErrorResult:
    return Result + " __attribute__((swift_error_result))";
  }
  throw std::invalid_argument("Unsupported source parameter role");
}

const HighFunc *
HighCWriter::sourceCallDefinition(const SourceCallTypeHint &Hint,
                                  llvm::StringRef Name) const {
  if (Hint.TargetAddress) {
    auto It = DefinedFunctionsByAddress.find(Hint.TargetAddress);
    return It == DefinedFunctionsByAddress.end() ? nullptr : It->second;
  }
  auto It = DefinedFuncs.find(Name.str());
  if (It != DefinedFuncs.end())
    return It->second;
  auto Identifier = DefinedFunctionsByIdentifier.find(Name.str());
  return Identifier == DefinedFunctionsByIdentifier.end() ? nullptr
                                                          : Identifier->second;
}

// A type check on a callback proves the calling convention at this site,
// not the identity of a function. The display name of an indirect target
// is not a declaration, even if it happens to match an actual symbol.
bool HighCWriter::isAnonymousNativeCall(const HighExpr &E,
                                        const SourceCallTypeHint &Hint) {
  return E.IsIndirectCall && E.IndirectTarget && !E.CallAddr &&
         Hint.CallKind == SourceCallTypeHint::Kind::Native &&
         !Hint.TargetAddress && Hint.TargetName.empty() &&
         !Hint.ImmutableNativeCall &&
         Hint.Signature.Convention == SourceFunctionTypeHint::ConventionKind::C;
}

std::string HighCWriter::renderSourceCallExpr(const HighExpr &E) {
  const auto &Hint = *E.SourceCallHint;
  const auto &Signature = Hint.Signature;
  const bool AuthenticatedTarget =
      E.IsIndirectCall && E.IndirectTarget &&
      E.IndirectTarget->IntrinsicId == Intrinsic::A64_AuthBranch;
  if (AuthenticatedTarget &&
      Hint.CallKind != SourceCallTypeHint::Kind::Analyst &&
      (Hint.CallKind != SourceCallTypeHint::Kind::Native ||
       Signature.Convention != SourceFunctionTypeHint::ConventionKind::C))
    throw std::invalid_argument(kUnsupportedAuthenticatedSourceCall);
  const auto OriginalCallee = [&](unsigned Fixed, bool Variadic) {
    std::string Prototype = "(*)(";
    if (!Fixed)
      Prototype += "void";
    for (unsigned I = 0; I < Fixed; ++I) {
      if (I)
        Prototype += ", ";
      const auto &Parameter = Signature.Parameters[I];
      Prototype +=
          declarationToC(Hint.CallKind == SourceCallTypeHint::Kind::Analyst
                             ? sourceCallParameterType(Parameter)
                             : Parameter.Type,
                         "");
    }
    if (Variadic)
      Prototype += ", ...";
    Prototype += ")";
    if (E.IsIndirectCall && !E.IndirectTarget)
      throw std::invalid_argument(
          "The original indirect call target is unavailable");
    const std::string PointerType =
        declarationToC(Signature.ReturnType, Prototype);
    std::string Callee;
    if (E.IsIndirectCall &&
        E.IndirectTarget->IntrinsicId == Intrinsic::A64_AuthBranch) {
      Callee = authenticatedCalleeStr(*E.IndirectTarget, PointerType);
    } else {
      const std::string Target =
          E.IsIndirectCall
              ? exprStr(*E.IndirectTarget)
              : functionIdentifier(!E.CallTarget.empty() ? E.CallTarget
                                                         : Hint.TargetName);
      if (Target.empty())
        throw std::invalid_argument(
            "The original call-site target is unresolved");
      Callee = llvm::formatv(kTypedSourceCallee, PointerType, Target).str();
      if (E.IsIndirectCall && wrapsRawAArch64Calls())
        Callee = aarch64PAuthRawCalleeC(Callee);
    }
    return Callee;
  };
  const bool RetainResultStorage = sourceCallRetainsResultStorage(Hint);
  const auto MachineCall = [&]() -> std::string {
    std::string Diagnostic;
    const auto Bindings = sourceABIParameters(Signature);
    const size_t ArgumentCount =
        RetainResultStorage ? Bindings.size() : Signature.Parameters.size();
    const bool Analyst = Hint.CallKind == SourceCallTypeHint::Kind::Analyst;
    if ((Analyst && (!Hint.AnalystSite ||
                     Hint.AnalystSite->Instruction != E.CallSiteAddr)) ||
        (!Analyst && (Hint.AnalystFixedCount >= 0 || Hint.ByValueCopy ||
                      (Signature.ReturnLocation.Kind ==
                           SourceABICarrierKind::IndirectResultPointer &&
                       !RetainResultStorage))) ||
        Signature.Architecture != Opts.TheArch ||
        !validateSourceABI(Signature, Diagnostic) ||
        E.Operands.size() != ArgumentCount + unsigned(RetainResultStorage) ||
        (E.IsIndirectCall && !E.IndirectTarget))
      throw std::invalid_argument(kResultCallError);
    std::optional<unsigned> Key;
    std::string Target, Modifier = std::to_string(0);
    if (AuthenticatedTarget) {
      const auto &Auth = *E.IndirectTarget;
      if (Auth.Kind != ExprKind::Call || Auth.Operands.size() != 3 ||
          !Auth.Operands[0] || !Auth.Operands[1] || !Auth.Operands[2] ||
          Auth.Operands[1]->Kind != ExprKind::Const ||
          Auth.Operands[1]->ConstVal > kAArch64PAuthKeyIB)
        throw std::invalid_argument(kAArch64PAuthMalformedCall);
      Key = Auth.Operands.at(1)->ConstVal;
      Target = exprStr(*Auth.Operands.at(0));
      Modifier = exprStr(*Auth.Operands.at(2));
    } else if (E.IsIndirectCall) {
      Target = exprStr(*E.IndirectTarget);
    } else {
      Target = llvm::formatv(kResultCallDirectC,
                             functionIdentifier(!E.CallTarget.empty()
                                                    ? E.CallTarget
                                                    : Hint.TargetName))
                   .str();
    }
    const auto ArgumentCarrier = [&](const HighExpr &Argument) {
      // exprStr may have read a floating declaration as integer register bits.
      // Marshal the emitted expression's type, not the declaration it read.
      if (const auto Printed = printedIntegerType(Argument))
        return NdType::makeInt(Printed->first, Printed->second);
      if (Argument.Kind == ExprKind::Var || Argument.Kind == ExprKind::Phi)
        if (auto Declared = declaredParamType(Argument.Var))
          return Declared;
      return Argument.Type;
    };
    std::vector<std::string> Arguments;
    for (const auto &Operand : E.Operands) {
      if (!Operand)
        throw std::invalid_argument(kResultCallError);
      Arguments.push_back(exprStr(*Operand));
    }
    Arguments.push_back(Target);
    Arguments.push_back(Modifier);
    const llvm::SmallVector<llvm::StringRef, 4> Names(Arguments.begin(),
                                                      Arguments.end());
    const auto Packet = aarch64PAuthTemporary(kResultCallPacket, Names);
    const auto ValueName = aarch64PAuthTemporary(kResultCallValue, Names);
    const auto Storage =
        RetainResultStorage
            ? sourceValue(Arguments[Bindings.size()],
                          ArgumentCarrier(*E.Operands.back()),
                          NdType::makeInt(kResultCallWordBytes, false))
            : std::optional<std::string>(std::to_string(0));
    if (!Storage)
      throw std::invalid_argument(kResultCallError);
    const auto Results = sourceResultCallResults(Signature);
    const auto Layout = sourceResultCallPacketLayout(Bindings, Results);
    const auto Alignment =
        Layout.Alignment > kResultCallWordBytes
            ? llvm::formatv(kResultCallAlignmentC, Layout.Alignment).str()
            : std::string();
    std::string Result =
        llvm::formatv(RetainResultStorage ? kResultCallPacketC
                                          : kValueCallPacketC,
                      Packet, Layout.Words, Target, Modifier, *Storage,
                      sourceResultCallStackBytes(Bindings), Alignment)
            .str();
    unsigned At = 0;
    for (unsigned I = 0; I < ArgumentCount; ++I) {
      const auto Type = RetainResultStorage
                            ? Bindings[I].Type
                            : sourceCallParameterType(Signature.Parameters[I]);
      const auto Value =
          sourceValue(Arguments[I], ArgumentCarrier(*E.Operands[I]), Type);
      if (!Value)
        throw std::invalid_argument(kResultCallError);
      if (RetainResultStorage || Signature.Parameters[I].Components.empty()) {
        Result += llvm::formatv(kResultCallArgumentC,
                                declarationToC(Type, ValueName), *Value, Packet,
                                Layout.Arguments[At++], ValueName, Type->Size)
                      .str();
        continue;
      }
      // HighIR owns one logical argument. Evaluate it once, then marshal only
      // the declared pieces; record padding is not an ABI operand.
      Result += llvm::formatv(kResultCallLogicalArgumentC,
                              declarationToC(Type, ValueName), *Value)
                    .str();
      while (At < Bindings.size() && Bindings[At].ParameterIndex == I) {
        const auto &Piece = Bindings[At];
        Result += llvm::formatv(kResultCallArgumentPieceC, Packet,
                                Layout.Arguments[At], ValueName,
                                Piece.ByteOffset, Piece.Type->Size)
                      .str();
        ++At;
      }
      Result += kResultCallArgumentEndC;
    }
    Result += sourceResultCallAsmC(
        sourceResultCallAsm(Bindings, Key, RetainResultStorage, Results),
        Packet, kResultCallFrameC,
        RetainResultStorage
            ? std::string()
            : std::to_string(sourceResultCallStackBytes(Bindings)));
    if (Results.empty())
      return Result + kResultCallEndC;
    Result += llvm::formatv(kResultCallResultDeclarationC,
                            declarationToC(Signature.ReturnType, ValueName))
                  .str();
    for (unsigned I = 0; I < Results.size(); ++I)
      Result += llvm::formatv(kResultCallResultCopyC, ValueName,
                              Results[I].ByteOffset, Packet, Layout.Results[I],
                              Results[I].Type->Size)
                    .str();
    const auto Value = sourceValue(ValueName, Signature.ReturnType, E.Type);
    if (!Value)
      throw std::invalid_argument(kResultCallError);
    return Result + llvm::formatv(kResultCallValueEndC, *Value).str();
  };
  const bool Analyst = Hint.CallKind == SourceCallTypeHint::Kind::Analyst;
  const bool MIPSStorage = Signature.MIPSRecords && RetainResultStorage;
  if (Analyst || MIPSStorage) {
    if (sourceCallUsesMachineABI(Hint, Opts.Format, AuthenticatedTarget))
      return MachineCall();
    std::string Diagnostic;
    if ((Analyst && (!Hint.AnalystSite ||
                     Hint.AnalystSite->Instruction != E.CallSiteAddr)) ||
        Hint.Signature.Architecture != Opts.TheArch ||
        !validateSourceABI(Hint.Signature, Diagnostic) ||
        E.Operands.size() !=
            Signature.Parameters.size() + unsigned(MIPSStorage))
      throw std::invalid_argument("The call-site contract lost its original "
                                  "occurrence or complete operands");
    const unsigned Fixed = Hint.AnalystFixedCount < 0
                               ? Signature.Parameters.size()
                               : Hint.AnalystFixedCount;
    if (Fixed > Signature.Parameters.size())
      throw std::invalid_argument("Invalid call-site variadic prefix");
    std::string Callee = OriginalCallee(Fixed, Hint.AnalystFixedCount >= 0);
    std::string Call = Callee + "(";
    for (unsigned I = 0; I < Signature.Parameters.size(); ++I) {
      const auto &Argument = E.Operands[I];
      const auto Value =
          Argument
              ? sourceValue(exprStr(*Argument), Argument->Type,
                            sourceCallParameterType(Signature.Parameters[I]))
              : std::nullopt;
      if (!Value)
        throw std::invalid_argument(
            "A complete call-site argument carrier is unavailable");
      if (I)
        Call += ", ";
      Call += *Value;
    }
    Call += ")";
    if (MIPSStorage)
      return llvm::formatv(c_detail::kSourceRecordStore.data(),
                           declarationToC(Signature.ReturnType, ""),
                           exprStr(*E.Operands.back()), Call)
          .str();
    if (Signature.ReturnType->Kind == NdTypeKind::Void ||
        Signature.ReturnType->Kind == NdTypeKind::Ptr)
      return Call;
    const auto Value = sourceValue(Call, Signature.ReturnType, E.Type);
    if (!Value)
      throw std::invalid_argument(
          "The call-site result carrier is incompatible");
    return *Value;
  }
  if (((hasIndirectSourceParameters(Hint.Signature) &&
        !sourceCallRetainsNativeCarriers(Hint)) ||
       Hint.ByValueCopy) &&
      (!CurrentFunc ||
       !isObjCByValueCopyHint(Hint, CurrentFunc->Entry, Opts.TheArch) ||
       E.IsIndirectCall || E.CallAddr != Hint.ByValueCopy->Site.StaticTarget))
    throw std::invalid_argument(
        "Indirect by-value source calls require a copy storage proof");
  using Kind = SourceCallTypeHint::Kind;
  if (E.IntrinsicId != Intrinsic::None ||
      E.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      E.MemoryOrdering != NdMemoryOrdering::None)
    return bad("incompatible operation effects");
  if (Hint.ImmutableNativeCall &&
      (!CurrentFunc ||
       !isImmutableNativeSourceCall(E, CurrentFunc->Entry, Opts.TheArch)))
    return bad("invalid immutable native call binding");
  if (Hint.BooleanResult && Hint.CallKind != Kind::SwiftBooleanProjection)
    return bad("Boolean projection belongs to another binding kind");
  if (Hint.FunctionParameterCall &&
      Hint.CallKind != Kind::CFunctionParameterCall)
    return bad("function parameter evidence belongs to another binding kind");
  if (Hint.CallKind == Kind::SwiftBooleanProjection) {
    if (!isSwiftBooleanSourceBinding(Hint) || Opts.TheArch != Arch::AArch64 ||
        !CurrentFunc ||
        CurrentFunc->Entry != Hint.BooleanResult->FunctionEntry ||
        E.IsIndirectCall ||
        E.CallAddr != Hint.BooleanResult->Site.StaticTarget ||
        E.Operands.size() != Hint.Signature.Parameters.size() ||
        !equalSourceTypes(E.Type, Hint.Signature.ReturnType))
      return bad("invalid Swift Boolean projection");
    const auto Link = Hint.TargetName;
    const auto SourceName = swiftBooleanSourceName(Link);
    if (SourceNativeSignatures.count(Link) ||
        SourceRuntimeLinkNames.count(Link) ||
        std::any_of(SourceRuntimeLinkNames.begin(),
                    SourceRuntimeLinkNames.end(),
                    [&](const auto &Entry) { return Entry.second == Link; }) ||
        DefinedFuncs.count(Link) || DefinedFuncs.count("_" + Link) ||
        SourceNativeSignatures.count(SourceName))
      return bad("conflicting Swift Boolean runtime declaration");
    std::string Call = "((uint8_t)" + SourceName + "(";
    for (unsigned I = 0; I != E.Operands.size(); ++I) {
      if (!E.Operands[I])
        return bad("missing Swift Boolean argument");
      const auto Value =
          sourceValue(exprStr(*E.Operands[I]), E.Operands[I]->Type,
                      Hint.Signature.Parameters[I].Type);
      if (!Value)
        return bad("incompatible Swift Boolean argument carrier");
      if (I)
        Call += ", ";
      Call += *Value;
    }
    return Call + "))";
  }
  const bool ErrorSlot = hasSwiftErrorResult(Signature);
  const bool NativeError = isNativeSwiftErrorSourceCall(Hint, Opts.TheArch);
  if (ErrorSlot) {
    const auto ResultType = NativeError ? swiftErrorCallResultType(Signature)
                                        : Signature.ReturnType;
    if ((!NativeError && !isSwiftWillThrowSourceCall(Hint, Opts.TheArch)) ||
        E.IsIndirectCall || (NativeError && E.CallAddr != Hint.TargetAddress) ||
        E.Operands.size() != Signature.Parameters.size() ||
        !equalSourceTypes(E.Type, ResultType))
      return bad("unsupported Swift in/out error binding");
    for (const auto &Argument : E.Operands)
      if (!Argument || !Argument->Type ||
          (!NativeError && (Argument->Type->Size != 8 ||
                            (Argument->Type->Kind != NdTypeKind::Ptr &&
                             Argument->Type->Kind != NdTypeKind::Int))))
        return bad("incomplete Swift error-register input");
    if (NativeError) {
      const auto *Definition = sourceCallDefinition(Hint, E.CallTarget);
      if (!Definition ||
          !isSwiftErrorEntryProjected(*Definition, Opts.TheArch) ||
          !equalSourceABIs(*Definition->SourceTypeHint, Signature))
        return bad(
            "Swift error call has no current projected native definition");
    }
  }
  if (Hint.CallKind == Kind::CFunctionParameterCall) {
    if (!CurrentFunc ||
        !isCFunctionParameterSourceCall(E, *CurrentFunc, Opts.TheArch))
      return bad("invalid C function parameter binding");
    const auto Parameter = Hint.FunctionParameterCall->Parameter;
    const auto Target =
        sourceValue(exprStr(*E.IndirectTarget), E.IndirectTarget->Type,
                    CurrentFunc->SourceTypeHint->Parameters[Parameter].Type);
    if (!Target)
      return bad("C callback target carrier disagrees with its declaration");
    std::string Call = "(*(" + *Target + "))(";
    for (unsigned I = 0; I < E.Operands.size(); ++I) {
      const auto Argument =
          sourceValue(exprStr(*E.Operands[I]), E.Operands[I]->Type,
                      Signature.Parameters[I].Type);
      if (!Argument)
        return bad("C callback argument carrier disagrees with ABI");
      if (I)
        Call += ", ";
      Call += *Argument;
    }
    Call += ")";
    if (Signature.ReturnType->Kind == NdTypeKind::Void)
      return Call;
    const auto Result = sourceValue(Call, Signature.ReturnType, E.Type);
    return Result ? *Result
                  : bad("C callback result carrier disagrees with ABI");
  }
  if (Hint.CallKind == Kind::DarwinRuntimeCall &&
      (Hint.ByteCount || Hint.TargetName == "CGContextConcatCTM" ||
       Hint.TargetName == "CGAffineTransformTranslate" ||
       Hint.TargetName == "CGAffineTransformScale" ||
       Hint.TargetName == "CGAffineTransformRotate" ||
       Hint.TargetName == "CGAffineTransformConcat" ||
       Hint.TargetName == "CGAffineTransformInvert" ||
       Hint.TargetName == "CATransform3DScale" ||
       Hint.TargetName == "CGRectApplyAffineTransform")) {
    const auto Expected =
        darwinIndirectAffineTransformSignature(Opts.TheArch, Hint.TargetName);
    const auto Bytes =
        darwinIndirectAffineTransformInputBytes(Opts.TheArch, Hint.TargetName);
    if (Opts.TheArch != Arch::AArch64 || Hint.ByteCount != Bytes || !Expected ||
        Hint.WeakImport || Hint.DoesNotReturn || Hint.Format ||
        !equalSourceABIs(Signature, *Expected))
      return bad("invalid indirect transform source binding");
  }
  if (Hint.NilTerminated &&
      (Hint.CallKind != Kind::ObjCMessage || Hint.Format || !Hint.Receiver ||
       Hint.DoesNotReturn || Hint.WeakImport || Hint.ReturnedArgument ||
       Hint.RuntimeObjCResultType || Hint.ValueWitness ||
       !Hint.OwnerClass.empty() || !Hint.BorrowedByteInputs.empty() ||
       !Hint.SwiftStaticStringInputs.empty() ||
       !Hint.SwiftStringInputs.empty() || Hint.SwiftTypeMetadata ||
       Hint.SelectorResultUse || Hint.SelectorResultTypeUse ||
       Hint.SelectorArgumentTypeUse || Hint.SelectorForwardingUse ||
       Hint.SelectorArgumentStorageUse || Hint.ObjCIndirectResultStorage ||
       Hint.ByteCount || Hint.ImmutablePointerSlot ||
       Hint.TargetName != "objc_msgSend" || Hint.Selector.empty() ||
       !Hint.TargetAddress || !Hint.SelectorReferenceAddress ||
       Hint.Receiver->Origin !=
           ObjCReceiverTypeHint::OriginKind::ClassReference ||
       !Hint.Receiver->IsClassMethod || !Hint.Receiver->Steps.empty() ||
       Hint.Receiver->ClassName.empty() || !Hint.Receiver->Address ||
       !Signature.ReturnType || Signature.ReturnType->Kind != NdTypeKind::Ptr ||
       Signature.ReturnType->Size != 8 ||
       Signature.Architecture != Arch::AArch64 ||
       Opts.TheArch != Arch::AArch64 || !Signature.HasExplicitABI ||
       Signature.Origin != SourceFunctionTypeHint::OriginKind::ObjCSDK ||
       Hint.NilTerminated->Objects.size() >
           ::neverd::limits::backend::
               kHighCSourceCallsHighCWriterRenderSourceCallExprObjcMsgSendHintNilTerminatedObjectsSizeLimit ||
       Signature.Parameters.size() != 3 + Hint.NilTerminated->Objects.size() ||
       std::any_of(Hint.NilTerminated->Objects.begin(),
                   Hint.NilTerminated->Objects.end(),
                   [](va_t Address) { return !Address; }) ||
       std::any_of(Signature.Parameters.begin(), Signature.Parameters.end(),
                   [](const auto &Parameter) {
                     return !Parameter.Type ||
                            Parameter.Type->Kind != NdTypeKind::Ptr ||
                            Parameter.Type->Size != 8;
                   })))
    return bad("invalid nil-terminated source declaration");
  if (Hint.NilTerminated) {
    auto Expected = Signature;
    std::string Diagnostic;
    if (!assignDarwinVariadicSourceABI(Expected, 3, Arch::AArch64,
                                       Diagnostic) ||
        !equalSourceABIs(Signature, Expected))
      return bad("nil-terminated arguments disagree with the variadic ABI");
  }

  if (Hint.WeakImport &&
      ((Hint.CallKind != Kind::DarwinRuntimeCall &&
        Hint.CallKind != Kind::DarwinRuntimeGlobalAddress) ||
       Signature.Origin != SourceFunctionTypeHint::OriginKind::DarwinSDK))
    return bad("weak import belongs to another binding kind");
  if (Hint.ValueWitness && Hint.CallKind != Kind::SwiftValueWitness)
    return bad("value-witness operation belongs to another binding kind");
  if (Hint.Virtual && Hint.CallKind != Kind::SwiftVirtual)
    return bad("Swift virtual evidence belongs to another binding kind");
  if (Hint.CallKind == Kind::SwiftValueWitness) {
    if (!isSwiftValueWitnessSourceCallHint(Hint, Opts.TheArch) ||
        !E.IsIndirectCall || E.CallAddr || !Hint.ValueWitness ||
        E.Operands.size() != Signature.Parameters.size())
      return bad("invalid Swift value-witness binding");
    std::vector<std::string> Arguments;
    for (size_t I = 0; I < E.Operands.size(); ++I) {
      if (!E.Operands[I])
        return bad("missing Swift value-witness argument");
      auto Argument = sourceValue(exprStr(*E.Operands[I]), E.Operands[I]->Type,
                                  Signature.Parameters[I].Type);
      if (!Argument)
        return bad("Swift value-witness argument carrier disagrees with ABI");
      Arguments.push_back(std::move(*Argument));
    }
    const auto Slot = swiftValueWitnessSlot(*Hint.ValueWitness);
    if (!Slot)
      return bad("unsupported Swift value-witness operation");
    std::string Prototype = typeToC(Signature.ReturnType);
    Prototype += " (__attribute__((swiftcall)) *)(";
    for (size_t I = 0; I < Arguments.size(); ++I) {
      if (I)
        Prototype += ", ";
      Prototype += sourceParameterType(Signature.Parameters[I]);
    }
    const std::string Metadata = Arguments.back();
    const std::string Target =
        "((" + Prototype + "))((void **)*(void **)((char *)(uintptr_t)(" +
        Metadata + ") - sizeof(void *)))[" + std::to_string(*Slot) + "])";
    std::string Call = Target + "(";
    for (size_t I = 0; I < Arguments.size(); ++I) {
      if (I)
        Call += ", ";
      Call += Arguments[I];
    }
    Call += ")";
    if (Signature.ReturnType->Kind == NdTypeKind::Void)
      return Call;
    auto Result = sourceValue(Call, Signature.ReturnType, E.Type);
    return Result
               ? *Result
               : bad("Swift value-witness result carrier disagrees with ABI");
  }
  if (Hint.CallKind == Kind::SwiftVirtual) {
    if (!Hint.Virtual || !CurrentFunc ||
        CurrentFunc->Entry != Hint.Virtual->MethodEntry || !E.IsIndirectCall ||
        E.CallAddr || !E.IndirectTarget ||
        E.IndirectTarget->Kind != ExprKind::Var ||
        Signature.Architecture != Arch::AArch64 ||
        Opts.TheArch != Arch::AArch64 || !Signature.HasExplicitABI ||
        Signature.Convention != SourceFunctionTypeHint::ConventionKind::Swift ||
        !Signature.ReturnType)
      return bad("invalid Swift virtual binding");
    const bool VoidCall = Signature.ReturnType->Kind == NdTypeKind::Void;
    const bool Setter = VoidCall && Signature.Parameters.size() == 2;
    const bool ZeroArguments = Hint.Virtual->ZeroArgumentWords == 2;
    if ((!ZeroArguments && Hint.Virtual->ZeroArgumentWords != 0) ||
        (ZeroArguments && !VoidCall) || (Setter && ZeroArguments) ||
        Signature.Parameters.size() != (ZeroArguments ? 3U
                                        : Setter      ? 2U
                                                      : 1U) ||
        E.Operands.size() != Signature.Parameters.size() ||
        std::any_of(E.Operands.begin(), E.Operands.end(),
                    [](const auto &Operand) { return !Operand; }) ||
        (Setter && Signature.Parameters[0].TheRole !=
                       SourceParameterTypeHint::Role::Ordinary) ||
        (ZeroArguments &&
         (!Signature.Parameters[0].Type || !Signature.Parameters[1].Type ||
          Signature.Parameters[0].Type->Kind != NdTypeKind::Int ||
          Signature.Parameters[1].Type->Kind != NdTypeKind::Int ||
          Signature.Parameters[0].Type->Size != 8 ||
          Signature.Parameters[1].Type->Size != 8 ||
          Signature.Parameters[0].Type->IsSigned ||
          Signature.Parameters[1].Type->IsSigned ||
          Signature.Parameters[0].TheRole !=
              SourceParameterTypeHint::Role::Ordinary ||
          Signature.Parameters[1].TheRole !=
              SourceParameterTypeHint::Role::Ordinary)) ||
        Signature.Parameters.back().TheRole !=
            SourceParameterTypeHint::Role::SwiftContext ||
        !Signature.Parameters.back().Type ||
        Signature.Parameters.back().Type->Kind != NdTypeKind::Ptr ||
        Signature.Parameters.back().Type->Size != 8)
      return bad("invalid Swift virtual binding");
    const auto &ValueType =
        Setter ? Signature.Parameters[0].Type : Signature.ReturnType;
    if (!VoidCall &&
        (!ValueType ||
         !((ValueType->Kind == NdTypeKind::Float && ValueType->Size == 8) ||
           (ValueType->Kind == NdTypeKind::Int && ValueType->Size == 1 &&
            !ValueType->IsSigned))))
      return bad("invalid Swift virtual binding");
    if (Setter &&
        (!ValueType ||
         !((ValueType->Kind == NdTypeKind::Float && ValueType->Size == 8) ||
           (ValueType->Kind == NdTypeKind::Int && ValueType->Size == 1 &&
            !ValueType->IsSigned))))
      return bad("invalid Swift virtual binding");
    const size_t ContextIndex = Signature.Parameters.size() - 1;
    auto Context = sourceValue(exprStr(*E.Operands[ContextIndex]),
                               E.Operands[ContextIndex]->Type,
                               Signature.Parameters[ContextIndex].Type);
    if (!Context)
      return bad("Swift context carrier disagrees with ABI");
    std::optional<std::string> Value;
    if (Setter) {
      Value = sourceValue(exprStr(*E.Operands[0]), E.Operands[0]->Type,
                          Signature.Parameters[0].Type);
      if (!Value)
        return bad("Swift value carrier disagrees with ABI");
    }
    std::string ArgumentTypes;
    std::string Arguments;
    if (ZeroArguments) {
      for (size_t I = 0; I < 2; ++I) {
        auto Argument =
            sourceValue(exprStr(*E.Operands[I]), E.Operands[I]->Type,
                        Signature.Parameters[I].Type);
        if (!Argument)
          return bad("Swift zero-word carrier disagrees with ABI");
        ArgumentTypes += "uint64_t, ";
        Arguments += *Argument + ", ";
      }
    } else if (Setter) {
      ArgumentTypes = ValueType->Kind == NdTypeKind::Int
                          ? "_Bool, "
                          : typeToC(ValueType) + ", ";
      Arguments = *Value + ", ";
    }
    const std::string ReturnType = Signature.ReturnType->Kind == NdTypeKind::Int
                                       ? "_Bool"
                                       : typeToC(Signature.ReturnType);
    const std::string Prototype =
        ReturnType + " __attribute__((swiftcall)) (*)(" + ArgumentTypes +
        sourceParameterType(Signature.Parameters.back()) + ")";
    const std::string Call = "((" + Prototype + ")(uintptr_t)(" +
                             exprStr(*E.IndirectTarget) + "))(" + Arguments +
                             *Context + ")";
    if (VoidCall)
      return Call;
    auto Result = sourceValue(Call, Signature.ReturnType, E.Type);
    return Result ? *Result
                  : bad("Swift virtual result carrier disagrees with ABI");
  }
  if ((Hint.CallKind == Kind::SwiftStringBridge ||
       Hint.CallKind == Kind::SwiftStringFromNSString) &&
      Signature.Convention != SourceFunctionTypeHint::ConventionKind::Swift)
    return bad("Swift string call has the wrong calling convention");
  if (Hint.CallKind == Kind::RuntimeObjCSuperGetter ||
      Hint.CallKind == Kind::RuntimeObjCMetadataFactory ||
      Hint.CallKind == Kind::RuntimeObjCMergedSetter ||
      Hint.CallKind == Kind::RuntimeObjCForwardedInitializer) {
    const bool Getter = Hint.CallKind == Kind::RuntimeObjCSuperGetter;
    const auto GetterSignature =
        Getter ? objcSuperGetterHelperSourceDeclaration(Signature.Architecture,
                                                        Signature.ReturnType)
               : std::nullopt;
    const bool Factory = Hint.CallKind == Kind::RuntimeObjCMetadataFactory;
    const bool Setter = Hint.CallKind == Kind::RuntimeObjCMergedSetter;
    const auto SetterSignature =
        Setter && Signature.Parameters.size() == 7
            ? objcMergedSetterHelperSourceDeclaration(
                  Signature.Architecture, Signature.Parameters[2].Type)
            : std::nullopt;
    const bool Forwarded =
        Hint.CallKind == Kind::RuntimeObjCForwardedInitializer;
    const auto Name =
        std::string(Factory     ? "neverd_objc_metadata_factory_"
                    : Forwarded ? "neverd_objc_forwarded_initializer_"
                    : Setter    ? "neverd_objc_merged_setter_"
                                : "neverd_objc_super_getter_") +
        llvm::utohexstr(Hint.TargetAddress, true) +
        (GetterSignature && !GetterSignature->ReturnComponents.empty()
             ? "_cgrect"
             : "");
    if (!Hint.TargetAddress || Hint.TargetName != Name ||
        (Getter &&
         (!GetterSignature || !equalSourceABIs(Signature, *GetterSignature))) ||
        (Setter &&
         (!SetterSignature || !equalSourceABIs(Signature, *SetterSignature))) ||
        E.CallAddr != Hint.TargetAddress || !E.CallTarget.empty() ||
        E.IsIndirectCall || !E.IntrinsicOutputs.empty() ||
        Signature.Architecture != Arch::AArch64 ||
        Signature.Convention != SourceFunctionTypeHint::ConventionKind::C ||
        Signature.Origin !=
            SourceFunctionTypeHint::OriginKind::NativeAnalysis ||
        !Signature.ReturnType ||
        (!Getter &&
         (Signature.ReturnType->Kind !=
              (Factory || Forwarded ? NdTypeKind::Ptr : NdTypeKind::Void) ||
          Signature.ReturnType->Size != (Factory || Forwarded ? 8U : 0U))) ||
        Signature.Parameters.size() != (Factory  ? 2U
                                        : Setter ? 7U
                                                 : 4U) ||
        !Signature.HasExplicitABI || Hint.DoesNotReturn || Hint.WeakImport ||
        Hint.ReturnedArgument || Hint.RuntimeObjCResultType ||
        Hint.ValueWitness || Hint.Receiver || !Hint.Selector.empty() ||
        !Hint.OwnerClass.empty() || Hint.SelectorReferenceAddress ||
        !Hint.BorrowedByteInputs.empty() ||
        !Hint.SwiftStaticStringInputs.empty() ||
        !Hint.SwiftStringInputs.empty() || Hint.Format || Hint.NilTerminated ||
        Hint.SwiftTypeMetadata || Hint.SelectorResultUse ||
        Hint.SelectorResultTypeUse || Hint.SelectorArgumentTypeUse ||
        Hint.SelectorForwardingUse || Hint.SelectorArgumentStorageUse ||
        Hint.ObjCIndirectResultStorage || Hint.ByteCount ||
        Hint.ImmutablePointerSlot ||
        std::any_of(Signature.Parameters.begin(), Signature.Parameters.end(),
                    [&](const auto &Parameter) {
                      const bool Value =
                          Setter && &Parameter == &Signature.Parameters[2];
                      return !Parameter.Type ||
                             (!Value &&
                              (Parameter.Type->Kind != NdTypeKind::Ptr ||
                               Parameter.Type->Size != 8U));
                    }))
      return bad("invalid compiler getter/factory declaration");
    auto Expected = Signature;
    std::string Diagnostic;
    if (!(Getter || Setter
              ? assignDarwinFixedSourceABI(Expected, Arch::AArch64, Diagnostic)
              : assignDarwinScalarSourceABI(Expected, Arch::AArch64,
                                            Diagnostic)) ||
        !equalSourceABIs(Signature, Expected))
      return bad("compiler getter/factory ABI is not canonical");
  }
  if (Hint.CallKind == Kind::RuntimeCFunctionAddress ||
      Hint.CallKind == Kind::NativeAddress ||
      Hint.CallKind == Kind::RuntimeBlockIsa ||
      Hint.CallKind == Kind::RuntimeBlockDescriptor ||
      Hint.CallKind == Kind::RuntimeBlockLiteral ||
      Hint.CallKind == Kind::RuntimeAssociationKey ||
      Hint.CallKind == Kind::RuntimeKVOContext ||
      Hint.CallKind == Kind::RuntimeStaticIdentity ||
      Hint.CallKind == Kind::RuntimeClassReferenceAddress ||
      Hint.CallKind == Kind::RuntimeMetaclassReferenceAddress ||
      Hint.CallKind == Kind::RuntimeLocalStorageAddress ||
      Hint.CallKind == Kind::RuntimeSwiftSmallStringAddress ||
      Hint.CallKind == Kind::RuntimeSwiftTypeMetadataAddress ||
      Hint.CallKind == Kind::RuntimeSwiftNominalDescriptorAddress ||
      Hint.CallKind == Kind::RuntimeSwiftConformanceDescriptorAddress ||
      Hint.CallKind == Kind::RuntimeSwiftNominalMetadataAddress ||
      Hint.CallKind == Kind::RuntimeSwiftPrivateNominalMetadataAddress ||
      Hint.CallKind == Kind::RuntimeSwiftWitnessTableAddress ||
      Hint.CallKind == Kind::RuntimeSwiftWitnessCacheAddress ||
      Hint.CallKind == Kind::RuntimeSwiftWitnessAccessor ||
      Hint.CallKind == Kind::RuntimeSwiftOnceAccessor ||
      Hint.CallKind == Kind::RuntimeSelectorReferenceAddress ||
      Hint.CallKind == Kind::RuntimeConstantString ||
      Hint.CallKind == Kind::RuntimeConstantObject ||
      Hint.CallKind == Kind::RuntimeBorrowedBytes ||
      Hint.CallKind == Kind::RuntimeReadOnlyBytes ||
      Hint.CallKind == Kind::RuntimeSwiftScalarStorageAddress ||
      Hint.CallKind == Kind::RuntimeCStringStorage ||
      Hint.CallKind == Kind::RuntimeConstantObjectTable ||
      Hint.CallKind == Kind::DarwinRuntimeGlobalAddress ||
      Hint.CallKind == Kind::RuntimeProfileCounterStorage) {
    if (!E.Operands.empty() || !Signature.Parameters.empty() ||
        !Signature.ReturnType ||
        Signature.ReturnType->Kind != NdTypeKind::Ptr ||
        Signature.ReturnType->Size != 8)
      return bad("invalid source address declaration");
    std::string Value;
    if (Hint.CallKind == Kind::RuntimeCFunctionAddress) {
      std::string Error;
      if (!Hint.AddressedFunctionABI || Hint.TargetName.empty() ||
          Hint.AddressedFunctionABI->Convention !=
              SourceFunctionTypeHint::ConventionKind::C ||
          !validateSourceABI(*Hint.AddressedFunctionABI, Error) ||
          !Signature.ReturnType->Pointee ||
          Signature.ReturnType->Pointee->Kind != NdTypeKind::Func ||
          !equalSourceTypes(Signature.ReturnType->Pointee->RetType,
                            Hint.AddressedFunctionABI->ReturnType) ||
          Signature.ReturnType->Pointee->ParamTypes.size() !=
              Hint.AddressedFunctionABI->Parameters.size())
        return bad("runtime function address has no ordinary C declaration");
      for (size_t I = 0; I < Hint.AddressedFunctionABI->Parameters.size(); ++I)
        if (!equalSourceTypes(Signature.ReturnType->Pointee->ParamTypes[I],
                              Hint.AddressedFunctionABI->Parameters[I].Type) ||
            Hint.AddressedFunctionABI->Parameters[I].TheRole !=
                SourceParameterTypeHint::Role::Ordinary)
          return bad("runtime function address disagrees with its C type");
      std::string DeclaredName;
      if (Hint.Signature.Origin ==
              SourceFunctionTypeHint::OriginKind::DarwinSDK ||
          (Hint.Signature.Origin ==
               SourceFunctionTypeHint::OriginKind::DarwinRuntime &&
           Hint.TargetName == "__isPlatformVersionAtLeast"))
        DeclaredName = "neverd_darwin_" + Hint.TargetName;
      llvm::StringRef Name(DeclaredName.empty() ? Hint.TargetName
                                                : DeclaredName);
      Name.consume_front("_");
      auto Canonical = *Hint.AddressedFunctionABI;
      if (!assignDarwinScalarSourceABI(Canonical, Opts.TheArch, Error) ||
          !equalSourceABIs(Canonical, *Hint.AddressedFunctionABI))
        return bad("runtime function address has a non-C argument carrier");
      if (Name.empty() || !SourceNativeSignatures.count(Name.str()) ||
          ConflictingSourceNativeSignatures.count(Name.str()))
        return bad("runtime function address has no unique declaration");
      Value = "&" + Name.str();
    } else if (Hint.CallKind == Kind::NativeAddress) {
      const auto *Definition =
          Hint.TargetAddress ? sourceCallDefinition(Hint, {}) : nullptr;
      if (!Definition)
        return bad("native address has no recovered definition");
      if (Definition->SourceTypeHint &&
          Definition->SourceTypeHint->Convention !=
              SourceFunctionTypeHint::ConventionKind::C)
        return bad("unsupported native callback calling convention");
      Value = "&" + functionIdentifier(*Definition);
    } else if (Hint.CallKind == Kind::DarwinRuntimeGlobalAddress) {
      if (Signature.Origin == SourceFunctionTypeHint::OriginKind::DarwinSDK ||
          Signature.Origin ==
              SourceFunctionTypeHint::OriginKind::SwiftRuntime) {
        auto It = SourceRuntimeDataIdentifiers.find(Hint.TargetName);
        const auto Weak = SourceRuntimeDataWeakImports.find(Hint.TargetName);
        if (It == SourceRuntimeDataIdentifiers.end() ||
            Weak == SourceRuntimeDataWeakImports.end() ||
            Weak->second != Hint.WeakImport ||
            ConflictingSourceRuntimeDataIdentities.count(Hint.TargetName))
          return bad("unknown runtime data identity");
        Value = It->second;
      } else if (Hint.TargetName == "__stack_chk_guard")
        Value = "__stack_chk_guard";
      else
        return bad("unknown runtime data identity");
    } else if (Hint.CallKind == Kind::RuntimeBlockIsa) {
      llvm::StringRef Name(Hint.TargetName);
      if (Name.starts_with("__"))
        Name = Name.drop_front();
      if (Name != "_NSConcreteStackBlock" && Name != "_NSConcreteGlobalBlock")
        return bad("unknown concrete block class");
      Value = Name.str();
    } else if (Hint.CallKind == Kind::RuntimeBorrowedBytes ||
               Hint.CallKind == Kind::RuntimeReadOnlyBytes ||
               Hint.CallKind == Kind::RuntimeSwiftScalarStorageAddress) {
      if (!Hint.TargetAddress ||
          Hint.ByteCount > limits::kMaxSourceCallBorrowedBytes)
        return bad("borrowed bytes have no bounded source extent");
      Value = "neverd_borrowed_bytes_" +
              llvm::utohexstr(Hint.TargetAddress, true) + "_" +
              std::to_string(Hint.ByteCount) + "_address()";
    } else if (Hint.CallKind == Kind::RuntimeCStringStorage) {
      if (!Hint.TargetAddress || !Hint.ByteCount ||
          Hint.ByteCount > limits::kMaxSourceCallBorrowedBytes)
        return bad("C string storage has no complete bounded source extent");
      Value =
          std::string(Hint.ImmutablePointerSlot ? "neverd_cstring_pointer_"
                                                : "neverd_cstring_storage_") +
          llvm::utohexstr(Hint.ImmutablePointerSlot ? Hint.ImmutablePointerSlot
                                                    : Hint.TargetAddress,
                          true) +
          "_address()";
    } else if (Hint.CallKind == Kind::RuntimeConstantObjectTable) {
      if (!Hint.TargetAddress || !Hint.ByteCount ||
          Hint.ByteCount >
              ::neverd::limits::backend::
                  kHighCSourceCallsHighCWriterRenderSourceCallExprHintByteCountLimit ||
          Hint.ByteCount % 8)
        return bad("constant-object table has no complete bounded extent");
      Value = "neverd_objc_constant_object_table_" +
              llvm::utohexstr(Hint.TargetAddress, true) + "_address()";
    } else if (Hint.CallKind == Kind::RuntimeConstantString ||
               Hint.CallKind == Kind::RuntimeConstantObject) {
      if (!Hint.TargetAddress)
        return bad("constant literal has no object identity");
      Value = std::string(Hint.CallKind == Kind::RuntimeConstantString
                              ? "neverd_objc_constant_string_"
                              : "neverd_objc_constant_object_") +
              llvm::utohexstr(Hint.TargetAddress, true) + "_address()";
    } else if (Hint.CallKind == Kind::RuntimeProfileCounterStorage) {
      if (!Hint.TargetAddress)
        return bad("profile counters have no storage identity");
      Value = "neverd_profile_counters_" +
              llvm::utohexstr(Hint.TargetAddress, true) + "_address()";
    } else if (Hint.CallKind == Kind::RuntimeAssociationKey) {
      if (!Hint.TargetAddress)
        return bad("association key has no source identity");
      Value = "neverd_objc_association_key_" +
              llvm::utohexstr(Hint.TargetAddress, true) + "_address()";
    } else if (Hint.CallKind == Kind::RuntimeKVOContext) {
      if (!Hint.TargetAddress)
        return bad("KVO context has no source identity");
      Value = "neverd_objc_kvo_context_" +
              llvm::utohexstr(Hint.TargetAddress, true) + "_address()";
    } else if (Hint.CallKind == Kind::RuntimeStaticIdentity) {
      if (!Hint.TargetAddress)
        return bad("static identity has no source identity");
      Value = "neverd_static_identity_" +
              llvm::utohexstr(Hint.TargetAddress, true) + "_address()";
    } else if (Hint.CallKind == Kind::RuntimeClassReferenceAddress ||
               Hint.CallKind == Kind::RuntimeMetaclassReferenceAddress) {
      if (!Hint.TargetAddress || Hint.TargetName.empty())
        return bad("Objective-C class-reference cell has no identity");
      Value = "neverd_objc_class_reference_" +
              llvm::utohexstr(Hint.TargetAddress, true) + "_address()";
    } else if (Hint.CallKind == Kind::RuntimeLocalStorageAddress) {
      if (!Hint.TargetAddress || !Hint.ByteCount)
        return bad("local storage has no source extent");
      Value = "neverd_local_storage_" +
              llvm::utohexstr(Hint.TargetAddress, true) + "_address()";
    } else if (Hint.CallKind == Kind::RuntimeSwiftSmallStringAddress) {
      if (!Hint.TargetAddress || Hint.ByteCount != 16)
        return bad("Swift small string has no complete source extent");
      Value = "neverd_swift_small_string_" +
              llvm::utohexstr(Hint.TargetAddress, true) + "_address()";
    } else if (Hint.CallKind == Kind::RuntimeSwiftTypeMetadataAddress) {
      if (!Hint.TargetAddress || !Hint.SwiftTypeMetadata || Hint.ByteCount ||
          (Hint.TargetAddress != Hint.SwiftTypeMetadata->CacheAddress &&
           Hint.TargetAddress != Hint.SwiftTypeMetadata->ReferenceAddress) ||
          !Hint.SwiftTypeMetadata->CacheAddress ||
          !Hint.SwiftTypeMetadata->ReferenceAddress ||
          ((Hint.SwiftTypeMetadata->DescriptorSlot == 0) !=
           Hint.SwiftTypeMetadata->DescriptorSymbol.empty()) ||
          Hint.SwiftTypeMetadata->Suffix.empty())
        return bad("Swift type metadata has no complete pair identity");
      Value = "neverd_swift_type_metadata_" +
              llvm::utohexstr(Hint.SwiftTypeMetadata->CacheAddress, true) +
              "_" +
              llvm::utohexstr(Hint.SwiftTypeMetadata->ReferenceAddress, true) +
              (Hint.TargetAddress == Hint.SwiftTypeMetadata->CacheAddress
                   ? "_cache_address()"
                   : "_reference_address()");
    } else if (Hint.CallKind == Kind::RuntimeSwiftNominalDescriptorAddress) {
      if (!Hint.TargetAddress || Hint.TargetName.empty() || Hint.ByteCount)
        return bad("Swift nominal descriptor has no source identity");
      Value = "neverd_swift_nominal_descriptor_" +
              llvm::utohexstr(Hint.TargetAddress, true) + "_address()";
    } else if (Hint.CallKind ==
               Kind::RuntimeSwiftConformanceDescriptorAddress) {
      if (!Hint.TargetAddress || Hint.TargetName.empty() || Hint.ByteCount)
        return bad("Swift conformance descriptor has no source identity");
      Value = "neverd_swift_conformance_descriptor_" +
              llvm::utohexstr(Hint.TargetAddress, true) + "_address()";
    } else if (Hint.CallKind == Kind::RuntimeSwiftNominalMetadataAddress) {
      if (!Hint.TargetAddress || Hint.TargetName.empty() || Hint.ByteCount)
        return bad("Swift nominal metadata has no source identity");
      Value = "neverd_swift_nominal_metadata_" +
              llvm::utohexstr(Hint.TargetAddress, true) + "_address()";
    } else if (Hint.CallKind ==
               Kind::RuntimeSwiftPrivateNominalMetadataAddress) {
      if (!Hint.TargetAddress || Hint.TargetName.empty() || Hint.ByteCount)
        return bad("Swift private nominal metadata has no source identity");
      Value = "neverd_swift_private_nominal_metadata_" +
              llvm::utohexstr(Hint.TargetAddress, true) + "_address()";
    } else if (Hint.CallKind == Kind::RuntimeSwiftWitnessTableAddress) {
      if (!Hint.TargetAddress || Hint.TargetName.empty() || Hint.ByteCount)
        return bad("Swift witness table has no source identity");
      Value = "neverd_swift_witness_table_" +
              llvm::utohexstr(Hint.TargetAddress, true) + "_address()";
    } else if (Hint.CallKind == Kind::RuntimeSwiftWitnessCacheAddress) {
      if (!Hint.TargetAddress || Hint.ByteCount || Hint.TargetName.empty())
        return bad("Swift witness cache has no complete identity");
      Value = "neverd_swift_witness_cache_" +
              llvm::utohexstr(Hint.TargetAddress, true) + "_address()";
    } else if (Hint.CallKind == Kind::RuntimeSwiftWitnessAccessor) {
      if (!Hint.TargetAddress || Hint.ByteCount || Hint.TargetName.empty())
        return bad("Swift witness accessor has no complete identity");
      Value = "neverd_swift_witness_accessor_" +
              llvm::utohexstr(Hint.TargetAddress, true) + "()";
    } else if (Hint.CallKind == Kind::RuntimeSelectorReferenceAddress) {
      const auto Name = "neverd_objc_selector_reference_" +
                        llvm::utohexstr(Hint.TargetAddress, true) + "_address";
      if (!Hint.TargetAddress || Hint.TargetName != Name || Hint.ByteCount)
        return bad("selector-reference cell has no complete identity");
      Value = Name + "()";
    } else if (Hint.CallKind == Kind::RuntimeSwiftOnceAccessor) {
      if (!Hint.TargetAddress || Hint.ByteCount || Hint.TargetName.empty())
        return bad("Swift once accessor has no complete identity");
      Value = "neverd_swift_once_accessor_" +
              llvm::utohexstr(Hint.TargetAddress, true) + "()";
    } else {
      if (!Hint.TargetAddress)
        return bad("block source address has no runtime identity");
      Value = "neverd_block_" +
              std::string(Hint.CallKind == Kind::RuntimeBlockDescriptor
                              ? "descriptor_"
                              : "literal_") +
              llvm::utohexstr(Hint.TargetAddress, true) + "_address()";
    }
    auto Result = sourceValue(Value, Signature.ReturnType, E.Type);
    return Result ? *Result : bad("incompatible source address carrier");
  }
  const bool RuntimeReference = Hint.CallKind == Kind::RuntimeSelector ||
                                Hint.CallKind == Kind::RuntimeClass ||
                                Hint.CallKind == Kind::RuntimeMetaclass ||
                                Hint.CallKind == Kind::RuntimeIvarOffset ||
                                Hint.CallKind == Kind::RuntimeProtocol;
  if (RuntimeReference) {
    if (!E.Operands.empty() || !Signature.Parameters.empty() ||
        Hint.TargetName.empty() ||
        llvm::StringRef(Hint.TargetName).contains('\0'))
      return bad("invalid runtime reference");
    std::string Value;
    const auto Name = quotedRuntimeName(Hint.TargetName);
    if (Hint.CallKind == Kind::RuntimeIvarOffset) {
      if (Hint.OwnerClass.empty() ||
          llvm::StringRef(Hint.OwnerClass).contains('\0') ||
          !Signature.ReturnType ||
          Signature.ReturnType->Kind != NdTypeKind::Int ||
          (Signature.ReturnType->Size != 4 && Signature.ReturnType->Size != 8))
        return bad("invalid ivar offset identity");
      Value =
          "(" + typeToC(Signature.ReturnType) +
          ")ivar_getOffset(class_getInstanceVariable((Class)objc_getClass(" +
          quotedRuntimeName(Hint.OwnerClass) + "), " + Name + "))";
    } else {
      if (!Signature.ReturnType ||
          Signature.ReturnType->Kind != NdTypeKind::Ptr)
        return bad("runtime reference has a non-pointer type");
      const char *Function =
          Hint.CallKind == Kind::RuntimeSelector   ? "sel_registerName"
          : Hint.CallKind == Kind::RuntimeProtocol ? "objc_getProtocol"
          : Hint.CallKind == Kind::RuntimeClass    ? "objc_getClass"
                                                   : "objc_getMetaClass";
      Value = std::string(Function) + "(" + Name + ")";
    }
    auto Result = sourceValue(Value, Signature.ReturnType, E.Type);
    return Result ? *Result : bad("incompatible runtime result carrier");
  }
  if (Hint.CallKind != Kind::Native && Hint.CallKind != Kind::ObjCMessage &&
      Hint.CallKind != Kind::ObjCSuper2 && Hint.CallKind != Kind::BlockInvoke &&
      Hint.CallKind != Kind::ObjCRuntimeCall &&
      Hint.CallKind != Kind::SwiftRuntimeCall &&
      Hint.CallKind != Kind::SwiftStringBridge &&
      Hint.CallKind != Kind::SwiftStringFromNSString &&
      Hint.CallKind != Kind::DarwinRuntimeCall &&
      Hint.CallKind != Kind::RuntimeObjCSuperGetter &&
      Hint.CallKind != Kind::RuntimeObjCMergedSetter &&
      Hint.CallKind != Kind::RuntimeObjCMetadataFactory &&
      Hint.CallKind != Kind::RuntimeObjCForwardedInitializer)
    return bad("unknown binding kind");
  if (Signature.Parameters.size() >
          ::neverd::limits::backend::
              kHighCSourceCallsHighCWriterRenderSourceCallExprSignatureParametersSizeLimit ||
      E.Operands.size() != (RetainResultStorage
                                ? sourceABIParameters(Signature).size() + 1
                                : Signature.Parameters.size()))
    return bad("argument count disagrees with the source declaration");
  std::string ABIDiagnostic;
  if (Signature.HasExplicitABI && !validateSourceABI(Signature, ABIDiagnostic))
    return bad("invalid source ABI declaration");
  const bool PairResult = integerPair(Signature.ReturnType) &&
                          validateSourceABI(Signature, ABIDiagnostic);
  if (!Signature.ReturnType ||
      (Signature.ReturnType->Kind != NdTypeKind::Void &&
       !scalar(Signature.ReturnType) && !PairResult && !RetainResultStorage &&
       !Signature.MIPSRecords &&
       sourceAggregateMembers(Signature.ReturnType).empty()))
    return bad("unsupported result type");
  for (const auto &Parameter : Signature.Parameters)
    if (!scalar(Parameter.Type) &&
        !(Parameter.IndirectByValue && sourceCallRetainsNativeCarriers(Hint)) &&
        !Signature.MIPSRecords &&
        sourceAggregateMembers(Parameter.Type).empty() &&
        !(Signature.HasExplicitABI &&
          Signature.Origin ==
              SourceFunctionTypeHint::OriginKind::NativeAnalysis &&
          integerPair(Parameter.Type) &&
          validateSourceABI(Signature, ABIDiagnostic)))
      return bad("unsupported parameter type");
  const bool Block = Hint.CallKind == Kind::BlockInvoke;
  if (Block &&
      (Signature.Parameters.empty() ||
       Signature.Parameters[0].Type->Kind != NdTypeKind::Ptr ||
       (Signature.Origin != SourceFunctionTypeHint::OriginKind::BlockRuntime &&
        Signature.Origin !=
            SourceFunctionTypeHint::OriginKind::NativeAnalysis)))
    return bad("block invocation has no complete source binding");
  const bool Message =
      Hint.CallKind == Kind::ObjCMessage || Hint.CallKind == Kind::ObjCSuper2;
  if (Hint.Format) {
    const auto &Format = *Hint.Format;
    const bool DeclaredMessage =
        Hint.CallKind == Kind::ObjCMessage &&
        Signature.Origin == SourceFunctionTypeHint::OriginKind::ObjCSDK;
    const bool DeclaredC =
        Hint.CallKind == Kind::DarwinRuntimeCall &&
        Signature.Origin == SourceFunctionTypeHint::OriginKind::DarwinSDK;
    const bool DynamicWithoutArguments =
        Format.DynamicWithoutArguments && DeclaredMessage &&
        !Format.DynamicPointerArguments && !Format.DynamicInteger64Arguments &&
        !Format.FormatAddress && Format.AlternativeFormatAddresses.empty() &&
        Format.FixedCount == Signature.Parameters.size();
    const bool DynamicPointerArguments =
        Format.DynamicPointerArguments && DeclaredMessage &&
        !Format.DynamicInteger64Arguments && !Format.DynamicWithoutArguments &&
        !Format.FormatAddress && Format.AlternativeFormatAddresses.empty() &&
        Format.FixedCount < Signature.Parameters.size() &&
        std::all_of(
            Signature.Parameters.begin() + Format.FixedCount,
            Signature.Parameters.end(),
            [](const auto &Parameter) {
              return Parameter.Type &&
                     Parameter.Type->Kind == NdTypeKind::Ptr &&
                     Parameter.Type->Size == 8;
            });
    const bool DynamicInteger64Arguments =
        Format.DynamicInteger64Arguments && DeclaredMessage &&
        Signature.Architecture == Arch::AArch64 && Signature.HasExplicitABI &&
        !Format.DynamicWithoutArguments && !Format.DynamicPointerArguments &&
        !Format.FormatAddress && Format.AlternativeFormatAddresses.empty() &&
        Format.FixedCount < Signature.Parameters.size() &&
        std::all_of(
            Signature.Parameters.begin() + Format.FixedCount,
            Signature.Parameters.end(),
            [](const auto &Parameter) {
              return Parameter.Type &&
                     Parameter.Type->Kind == NdTypeKind::Int &&
                     Parameter.Type->Size == 8;
            }) &&
        [&] {
          auto Expected = Signature;
          std::string Error;
          return assignDarwinVariadicSourceABI(Expected, Format.FixedCount,
                                               Arch::AArch64, Error) &&
                 equalSourceABIs(Signature, Expected);
        }();
    if ((!DeclaredMessage && !DeclaredC) ||
        (!Format.FormatAddress && !DynamicWithoutArguments &&
         !DynamicPointerArguments && !DynamicInteger64Arguments) ||
        (Format.DynamicWithoutArguments && !DynamicWithoutArguments) ||
        (Format.DynamicPointerArguments && !DynamicPointerArguments) ||
        (Format.DynamicInteger64Arguments && !DynamicInteger64Arguments) ||
        Format.AlternativeFormatAddresses.size() >=
            ::neverd::limits::backend::
                kHighCSourceCallsHighCWriterRenderSourceCallExprFormatAlternativeFormatAddressesSizeLimit ||
        !std::is_sorted(Format.AlternativeFormatAddresses.begin(),
                        Format.AlternativeFormatAddresses.end()) ||
        std::adjacent_find(Format.AlternativeFormatAddresses.begin(),
                           Format.AlternativeFormatAddresses.end()) !=
            Format.AlternativeFormatAddresses.end() ||
        (!Format.AlternativeFormatAddresses.empty() &&
         Format.AlternativeFormatAddresses.front() <= Format.FormatAddress) ||
        Format.FixedCount < (Message ? 3U : 1U) ||
        Format.FixedCount > Signature.Parameters.size() ||
        (Message && Format.FormatParameter < 2) ||
        Format.FormatParameter >= Format.FixedCount)
      return bad("invalid variadic source declaration");
  }
  if (Message && (Signature.Parameters.size() < 2 || Hint.Selector.empty() ||
                  Signature.Parameters[0].Type->Kind != NdTypeKind::Ptr ||
                  Signature.Parameters[1].Type->Kind != NdTypeKind::Ptr))
    return bad("invalid message receiver or selector declaration");

  std::string Name = sourceCallName(E, Hint);
  if (Block) {
    if (!E.Operands[0])
      return bad("missing block receiver expression");
    auto Receiver = sourceValue(exprStr(*E.Operands[0]), E.Operands[0]->Type,
                                Signature.Parameters[0].Type);
    if (!Receiver)
      return bad("incompatible block receiver carrier");
    std::string Prototype = "(^)(";
    for (size_t I = 1; I < Signature.Parameters.size(); ++I) {
      if (I > 1)
        Prototype += ", ";
      Prototype += typeToC(Signature.Parameters[I].Type);
    }
    if (Signature.Parameters.size() == 1)
      Prototype += "void";
    Prototype = declarationToC(Signature.ReturnType, Prototype + ")");
    // The source-bound LowIR proof establishes that the original target was
    // loaded from this same receiver's invoke slot. Clang evaluates the block
    // expression once and supplies its hidden receiver itself.
    Name = "((" + Prototype + ")(" + *Receiver + "))";
  } else if (!Message && !isAnonymousNativeCall(E, Hint)) {
    const bool Runtime = Hint.CallKind == Kind::ObjCRuntimeCall ||
                         Hint.CallKind == Kind::SwiftRuntimeCall ||
                         Hint.CallKind == Kind::SwiftStringBridge ||
                         Hint.CallKind == Kind::SwiftStringFromNSString ||
                         Hint.CallKind == Kind::DarwinRuntimeCall ||
                         Hint.CallKind == Kind::RuntimeObjCSuperGetter ||
                         Hint.CallKind == Kind::RuntimeObjCMergedSetter ||
                         Hint.CallKind == Kind::RuntimeObjCMetadataFactory ||
                         Hint.CallKind == Kind::RuntimeObjCForwardedInitializer;
    if (Runtime)
      Name = Hint.TargetName;
    if (ErrorSlot && !NativeError)
      Name = SwiftWillThrowValueSourceName;
    else if (Hint.CallKind == Kind::SwiftStringBridge)
      Name = "neverd_swift_string_to_nsstring";
    else if (Hint.CallKind == Kind::SwiftStringFromNSString)
      Name = "neverd_nsstring_to_swift_string";
    else if (Hint.CallKind == Kind::DarwinRuntimeCall &&
             (Signature.Origin ==
                  SourceFunctionTypeHint::OriginKind::DarwinSDK ||
              (Signature.Origin ==
                   SourceFunctionTypeHint::OriginKind::DarwinRuntime &&
               Hint.TargetName == "__isPlatformVersionAtLeast")))
      Name = "neverd_darwin_" + Hint.TargetName;
    const auto *Definition =
        Runtime ? nullptr : sourceCallDefinition(Hint, Name);
    if (Hint.ImmutableNativeCall &&
        (!Definition || !Definition->SourceTypeHint ||
         !equalSourceABIs(*Definition->SourceTypeHint, Signature)))
      return bad("immutable native call has no matching source definition");
    if (!Runtime && Hint.TargetAddress && !Definition &&
        DefinedFuncs.count(Name))
      return bad("native target address disagrees with the source definition");
    if (Definition)
      Name = functionIdentifier(*Definition);
    llvm::StringRef NormalizedName(Name);
    if (!Definition)
      NormalizedName = cNameOfSymbol(Name, Opts.Format, Opts.TheArch);
    if (ConflictingSourceNativeSignatures.count(NormalizedName.str()))
      return bad("conflicting native declarations");
    if (Definition) {
      const auto &Function = *Definition;
      const auto Convention = Function.SourceTypeHint
                                  ? Function.SourceTypeHint->Convention
                                  : SourceFunctionTypeHint::ConventionKind::C;
      if (Convention != Signature.Convention ||
          !equalSourceTypes(Function.ReturnType, Signature.ReturnType) ||
          Function.Params.size() != Signature.Parameters.size())
        return bad("native definition disagrees with the call declaration");
      for (size_t I = 0; I < Function.Params.size(); ++I)
        if (!equalSourceTypes(Function.Params[I].Type,
                              Signature.Parameters[I].Type))
          return bad("native parameter disagrees with the call declaration");
    }
    if (Name.empty())
      return bad("native binding has no source name");
    // These bindings carry exact C spellings; the remaining leading
    // underscores belong to the runtime API, not Mach-O decoration.
    const bool ExactRuntimeName =
        Hint.CallKind == Kind::DarwinRuntimeCall &&
        (Name == "__stack_chk_fail" || Name == "_Block_copy" ||
         Name == "_Block_release" || Name == "_Block_object_assign" ||
         Name == "_Block_object_dispose");
    if (!ExactRuntimeName) {
      if (Runtime) {
        const auto It = ExternalFunctionIdentifiers.find(Name);
        Name = It == ExternalFunctionIdentifiers.end()
                   ? functionIdentifier(Name)
                   : It->second;
      } else
        Name = Definition ? functionIdentifier(*Definition)
                          : functionIdentifier(Name);
    }
  } else if (Message) {
    std::string Prototype = "(*)(";
    const auto FixedCount = Hint.Format          ? Hint.Format->FixedCount
                            : Hint.NilTerminated ? 3U
                                                 : Signature.Parameters.size();
    for (size_t I = 0; I < FixedCount; ++I) {
      if (I)
        Prototype += ", ";
      if (I == 0)
        Prototype +=
            Hint.CallKind == Kind::ObjCSuper2 ? "struct objc_super *" : "id";
      else if (I == 1)
        Prototype += "SEL";
      else
        Prototype += typeToC(Signature.Parameters[I].Type);
    }
    if (Hint.Format || Hint.NilTerminated)
      Prototype += ", ...";
    Prototype = declarationToC(Signature.ReturnType, Prototype + ")");
    Name = "((" + Prototype + ")" +
           (Hint.CallKind == Kind::ObjCSuper2 ? "objc_msgSendSuper2"
                                              : "objc_msgSend") +
           ")";
  }
  // Native bindings must pass the same identity, effects and declaration
  // checks as ordinary source calls before using their physical carriers.
  if (sourceCallUsesMachineABI(Hint, Opts.Format, AuthenticatedTarget))
    return MachineCall();
  if (E.IsIndirectCall && Hint.CallKind == Kind::Native &&
      Signature.Convention == SourceFunctionTypeHint::ConventionKind::C)
    Name = OriginalCallee(Signature.Parameters.size(), false);
  std::string Call = Name + "(";
  std::string IncomingError;
  const std::string ErrorName =
      NativeError ? MemoryIdentifiers.allocate("nd_error") : "";
  const std::string ResultName =
      NativeError ? MemoryIdentifiers.allocate("nd_result") : "";
  const size_t FirstArgument = Block ? 1 : 0;
  for (size_t I = FirstArgument; I < E.Operands.size(); ++I) {
    if (!E.Operands[I])
      return bad("missing argument expression");
    const auto &Argument = *E.Operands[I];
    const std::string ArgumentText = exprStr(Argument);
    const auto &Parameter = Signature.Parameters[I];
    const auto SourceType =
        Parameter.TheRole == SourceParameterTypeHint::Role::SwiftErrorResult
            ? Parameter.Type->Pointee
            : Parameter.Type;
    TypeRef Carrier = Argument.Type;
    if (const auto Printed = printedIntegerType(Argument)) {
      // C promotes narrow arithmetic such as a byte masked with 1 to
      // int. The cast in sourceValue restores the exact argument width
      // when the IR and the declaration agree. Do not truncate a wider
      // machine carrier or reinterpret a promoted value as floating bits.
      const bool Promoted = Printed->first == 4 && Carrier &&
                            Carrier->Kind == NdTypeKind::Int &&
                            (Carrier->Size == 1 || Carrier->Size == 2) &&
                            SourceType && SourceType->Kind == NdTypeKind::Int &&
                            SourceType->Size == Carrier->Size;
      // A checked AAPCS64 argument may read Wn from a parameter that
      // is also used as Xn elsewhere. The declaration controls how the
      // variable is printed, not the width of that register use. Preserve
      // the proven low word; never infer a slice from the prototype alone.
      const bool WordView =
          Printed->first == 8 && Argument.Kind == ExprKind::Var && Carrier &&
          Carrier->Kind == NdTypeKind::Int && Carrier->Size == 4 &&
          SourceType && SourceType->Kind == NdTypeKind::Int &&
          SourceType->Size == 4 && Hint.CallKind == Kind::Native &&
          Signature.HasExplicitABI && Signature.Architecture == Arch::AArch64 &&
          Parameter.Location.Kind == SourceABICarrierKind::IntegerRegister &&
          Parameter.Location.ValueBytes == 4;
      if (!Promoted && !WordView)
        Carrier = NdType::makeInt(Printed->first, Printed->second);
    } else if (Argument.Kind == ExprKind::Var || Argument.Kind == ExprKind::Phi)
      if (auto Declared = declaredParamType(Argument.Var);
          Declared && Declared->Kind == NdTypeKind::Float)
        Carrier = Declared;
    // A machine register may carry a null pointer through a subregister (for
    // example W0 on AArch64).  Preserve the exact zero as a C null pointer
    // constant instead of requiring the integer carrier to have pointer width.
    // Do not widen any nonzero integer here: those still require an explicit,
    // size-compatible pointer carrier.
    std::optional<std::string> Value;
    if (Signature.Parameters[I].IndirectByValue) {
      if (!Hint.ByValueCopy || Hint.ByValueCopy->Parameter != I || !Carrier ||
          Carrier->Size != 8 ||
          (Carrier->Kind != NdTypeKind::Ptr &&
           Carrier->Kind != NdTypeKind::Int))
        return bad("invalid by-value copy carrier");
      // The current source gate proves disposable initialized storage. A
      // memcpy snapshot avoids alignment/aliasing assumptions and evaluates
      // the physical pointer exactly once while retaining the logical ABI.
      Value = "({ " + declarationToC(SourceType, "nd_copy") +
              "; __builtin_memcpy(&nd_copy, (const void *)(uintptr_t)(" +
              ArgumentText + "), " + std::to_string(Hint.ByValueCopy->Bytes) +
              "); nd_copy; })";
    } else
      Value = Argument.Kind == ExprKind::Const && Carrier &&
                      Carrier->Kind == NdTypeKind::Int &&
                      Argument.ConstVal == 0 && SourceType &&
                      SourceType->Kind == NdTypeKind::Ptr &&
                      Carrier->Size != SourceType->Size
                  ? std::optional<std::string>("(" + typeToC(SourceType) + ")0")
                  : sourceValue(ArgumentText, Carrier, SourceType);
    if (!Value)
      return bad("argument carrier disagrees with the source declaration");
    if (I != FirstArgument)
      Call += ", ";
    if (Message && I == 0)
      Call +=
          Hint.CallKind == Kind::ObjCSuper2 ? "(struct objc_super *)" : "(id)";
    else if (Message && I == 1)
      Call += "(SEL)";
    else if (I == 0 && Hint.CallKind == Kind::ObjCRuntimeCall &&
             libc::objcHasObjectStorageArgument(Hint.TargetName))
      Call += "(id *)";
    if (NativeError &&
        Parameter.TheRole == SourceParameterTypeHint::Role::SwiftErrorResult) {
      IncomingError = *Value;
      Call += "&" + ErrorName;
    } else
      Call += *Value;
  }
  Call += ")";
  if (NativeError) {
    const auto ResultType = swiftErrorCallResultType(Signature);
    if (IncomingError.empty())
      return bad("Swift call lost its incoming error value");
    return "({ void *" + ErrorName + " = " + IncomingError + "; " +
           declarationToC(ResultType, ResultName) + "; " + ResultName +
           ".field_0 = (uint64_t)(uintptr_t)(" + Call + "); " + ResultName +
           ".field_1 = " + ErrorName + "; " + ResultName + "; })";
  }
  // An effect-only statement still invokes the declared callee. Only a use of
  // the return value needs its source-to-register carrier conversion.
  if (&E == StatementCall || Signature.ReturnType->Kind == NdTypeKind::Void)
    return Call;
  auto Result = sourceValue(Call, Signature.ReturnType, E.Type);
  return Result ? *Result
                : bad("result carrier disagrees with the source declaration");
}
} // namespace neverd

//===- ProcedureSignature.cpp - What procedures take and return -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/debug/ProcedureSignature.h"

#include "neverd/ir/SourceParameterPlacement.h"
#include "neverd/ir/TargetRegInfo.h"

#include <string>
#include <utility>

using namespace neverd;

namespace {
/// Whether \p A and \p B are one type, a record or an enumeration by its name.
bool sameType(const TypeRef &A, const TypeRef &B) {
  if (!A || !B || A == B)
    return A == B;
  if (A->Kind != B->Kind || A->IsEnum != B->IsEnum ||
      A->SourceName != B->SourceName)
    return false;
  // A record is what its name says, also where only one of them is complete:
  // that depends on what the program's reader has asked for before.
  if (A->Kind != NdTypeKind::Struct && A->Size != B->Size)
    return false;
  switch (A->Kind) {
  case NdTypeKind::Void:
  case NdTypeKind::Float:
    return true;
  case NdTypeKind::Int:
    return A->IsSigned == B->IsSigned;
  case NdTypeKind::Struct:
    return !A->SourceName.empty();
  case NdTypeKind::Ptr:
    return sameType(A->Pointee, B->Pointee);
  case NdTypeKind::Array:
    return A->ArrayCount == B->ArrayCount && sameType(A->ElemType, B->ElemType);
  case NdTypeKind::Func:
    return A->FunctionConvention == B->FunctionConvention &&
           A->FunctionVariadic == B->FunctionVariadic &&
           sameType(A->RetType, B->RetType) &&
           llvm::equal(A->ParamTypes, B->ParamTypes, sameType);
  default:
    return false;
  }
}

/// What a value is that is an \p A for one and a \p B for another, which pass
/// alike: a pointer to what neither names, or an integer.
TypeRef commonType(const TypeRef &A, const TypeRef &B) {
  if (sameType(A, B))
    return A;
  if (A->Kind == NdTypeKind::Float)
    return A;
  if (A->Kind != NdTypeKind::Ptr || B->Kind != NdTypeKind::Ptr)
    return NdType::makeInt(A->Size, (A->IsSigned || A->IsEnum) &&
                                        (B->IsSigned || B->IsEnum));
  const auto ToPointer = [](const TypeRef &Type) {
    return Type->Pointee && Type->Pointee->Kind == NdTypeKind::Ptr;
  };
  return NdType::makePtr(ToPointer(A) && ToPointer(B)
                             ? commonType(A->Pointee, B->Pointee)
                             : nullptr);
}

/// Whether a register holds a value of \p Type as it is: no record, and no
/// vector.
bool isScalar(const NdType &Type) {
  return Type.IsEnum || Type.Kind == NdTypeKind::Int ||
         Type.Kind == NdTypeKind::Ptr || Type.Kind == NdTypeKind::Float;
}
} // namespace

CallSignature
neverd::microsoftCallSignature(const ProcedureSignature &Signature) {
  CallSignature Call;
  Call.Result = Signature.Result;
  if (Signature.InstanceMethod)
    Call.Parameters.push_back(NdType::makePtr());
  if (Signature.ResultByAddress) {
    Call.ResultAddress = Call.Parameters.size();
    Call.Parameters.push_back(NdType::makePtr(Signature.Result));
    Call.Result = Call.Parameters.back();
  }
  Call.Parameters.insert(Call.Parameters.end(), Signature.Parameters.begin(),
                         Signature.Parameters.end());
  if (Signature.TakesFlag)
    Call.Parameters.insert(Signature.Variadic ? Call.Parameters.begin() + 1
                                              : Call.Parameters.end(),
                           NdType::makeInt(sizeof(int32_t)));
  if (Signature.ReturnsObject)
    Call.Result = NdType::makePtr();
  return Call;
}

std::optional<FunctionSym>
neverd::microsoftCallScalars(const ProcedureSignature &Signature) {
  // Of the conventions a source can name, only a vector one places arguments
  // otherwise here, and that has no name in the context.
  if (Signature.Convention == DebugCallConv::Unknown)
    return std::nullopt;
  const CallSignature Call = microsoftCallSignature(Signature);
  const auto Placement = placeSourceParameters(Arch::X64, BinaryFormat::COFF,
                                               Call.Result, Call.Parameters);
  if (!Placement || !Call.Result ||
      Placement->Parameters.size() != Call.Parameters.size())
    return std::nullopt;
  const unsigned Word = getTargetRegInfo(Arch::X64).PointerSize;
  FunctionSym Function;
  Function.CallConv = DebugCallConv::Cdecl;
  Function.IsVariadic = Signature.Variadic;
  Function.StatesCall = true;
  if (Signature.ReturnsObject)
    Function.ReturnedParameter = 0;
  else if (Call.ResultAddress)
    Function.ReturnedParameter = *Call.ResultAddress;
  if (Placement->ResultPointer) {
    // A method's object comes before it, where its signature lists it.
    if (Signature.InstanceMethod)
      return std::nullopt;
    Function.ReturnType = NdType::makePtr(Call.Result);
    Function.ReturnedParameter = 0;
    Function.Params.emplace_back(std::string(), Function.ReturnType);
  } else if (Call.Result->Kind == NdTypeKind::Void || isScalar(*Call.Result)) {
    Function.ReturnType = Call.Result;
  } else if (Call.Result->Kind == NdTypeKind::Struct &&
             Call.Result->Size <= Word) {
    Function.ReturnType = NdType::makeInt(Call.Result->Size, false);
  } else {
    return std::nullopt;
  }
  for (size_t I = 0; I < Call.Parameters.size(); ++I) {
    const TypeRef &Type = Call.Parameters[I];
    const auto &Pieces = Placement->Parameters[I];
    if (Pieces.size() != 1 || Pieces.front().Offset != 0)
      return std::nullopt;
    TypeRef Passed;
    if (Pieces.front().Indirect)
      Passed = NdType::makePtr(Type);
    else if (isScalar(*Type))
      Passed = Type;
    // What passes in place of a class that may have a copy constructor is its
    // bytes or the address of a copy: the argument is the whole word.
    else if (Type->Kind == NdTypeKind::Struct)
      Passed = NdType::makeInt(
          Type->Passing == NdRecordPassing::Microsoft ? Word : Type->Size,
          false);
    else
      return std::nullopt;
    Function.Params.emplace_back(std::string(), std::move(Passed));
  }
  return Function;
}

std::optional<FunctionSym> neverd::callScalarsOfBoth(FunctionSym A,
                                                     const FunctionSym &B) {
  const auto Floating = [](const TypeRef &Type) {
    return Type->Kind == NdTypeKind::Float;
  };
  if (A.IsVariadic != B.IsVariadic)
    return std::nullopt;
  if (A.Params.size() > B.Params.size())
    A.Params.resize(B.Params.size());
  for (size_t I = 0; I < A.Params.size(); ++I) {
    TypeRef &Type = A.Params[I].second;
    const TypeRef &Other = B.Params[I].second;
    if (Floating(Type) != Floating(Other))
      return std::nullopt;
    if (Other->Size < Type->Size)
      Type = Other;
    else if (Other->Size == Type->Size)
      Type = commonType(Type, Other);
  }
  if (A.ReturnType->Kind == NdTypeKind::Void) {
    A.ReturnType = B.ReturnType;
  } else if (B.ReturnType->Kind != NdTypeKind::Void) {
    if (Floating(A.ReturnType) != Floating(B.ReturnType))
      return std::nullopt;
    if (B.ReturnType->Size > A.ReturnType->Size)
      A.ReturnType = B.ReturnType;
    else if (B.ReturnType->Size == A.ReturnType->Size)
      A.ReturnType = commonType(A.ReturnType, B.ReturnType);
  }
  // The same code returns the same value, whichever of them says which.
  if (!A.ReturnedParameter)
    A.ReturnedParameter = B.ReturnedParameter;
  else if (B.ReturnedParameter && *B.ReturnedParameter != *A.ReturnedParameter)
    A.ReturnedParameter.reset();
  if (A.ReturnedParameter && *A.ReturnedParameter >= A.Params.size())
    A.ReturnedParameter.reset();
  return A;
}

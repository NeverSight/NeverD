//===- FloatingCallArguments.cpp - Scalar FP call carriers ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Validate complete scalar floating-point register arguments and results.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/FloatingCallArguments.h"

#include "neverd/ArchSupport.h"
#include "neverd/Limits.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/TargetRegInfo.h"

#include "llvm/ADT/STLExtras.h"

#include <algorithm>
#include <utility>

namespace neverd {

std::optional<FloatingCallArguments>
floatingCallArguments(Arch A, BinaryFormat F, const TypeRef &ReturnType,
                      llvm::ArrayRef<TypeRef> Parameters,
                      std::optional<unsigned> FixedCount,
                      InstructionMode EntryMode) {
  if (FixedCount &&
      (!isMIPS(A) || !*FixedCount || *FixedCount > Parameters.size()))
    return std::nullopt;
  if (A != Arch::X86 && A != Arch::X64 && A != Arch::AArch64 &&
      A != Arch::ARM && !isMIPS(A))
    return std::nullopt;
  // The o32 MIPS16 result contract defines f0 and the matching v0/v1 bits.
  // A source body must prove its runtime transfer; a declaration alone does
  // not erase the helper's machine call or establish its effects. The 64-bit
  // compressed result convention still needs a separate carrier contract.
  if (EntryMode == InstructionMode::MIPS16 && isMIPS64(A) && ReturnType &&
      ReturnType->Kind == NdTypeKind::Float)
    return std::nullopt;
  const auto Scalar = [](const TypeRef &Type) {
    return Type && Type->Kind == NdTypeKind::Float &&
           (Type->Size == sizeof(float) || Type->Size == sizeof(double));
  };
  if (Parameters.size() > static_cast<size_t>(limits::kMaxBoundSourceCallArgs))
    return std::nullopt;
  const auto MIPSSignedInteger = [&](const TypeRef &Type) {
    return isMIPS(A) && (Type->Kind == NdTypeKind::Int || Type->IsEnum) &&
           Type->IsSigned;
  };
  const auto ScalarParameter = [&](const TypeRef &Type) {
    return Scalar(Type) ||
           (Type &&
            (Type->Size == 1 || Type->Size == 2 || Type->Size == 4 ||
             Type->Size == 8) &&
            (Type->Kind != NdTypeKind::Ptr ||
             Type->Size == getTargetRegInfo(A).PointerSize) &&
            (Type->Kind == NdTypeKind::Int || Type->Kind == NdTypeKind::Ptr ||
             (Type->Kind == NdTypeKind::Struct && Type->IsEnum)));
  };
  // Keep the original record placement. Flattening the source signature
  // before placement would split an HFA between the last FP register and
  // the stack, or give each stacked float an independent eight-byte slot.
  const auto HFA =
      [&](const TypeRef &Type) -> std::optional<std::vector<NdScalarLeaf>> {
    if (A != Arch::AArch64 || !Type ||
        Type->Passing != NdRecordPassing::ByValue)
      return std::nullopt;
    const auto Leaves = aapcs64FloatingAggregate(Type);
    if (!Leaves || Leaves->empty() ||
        (Leaves->front().Size != 4 && Leaves->front().Size != 8) ||
        Type->Alignment != Leaves->front().Size)
      return std::nullopt;
    unsigned End = 0;
    for (const auto &Leaf : *Leaves) {
      if (Leaf.Offset != End)
        return std::nullopt;
      End += Leaf.Size;
    }
    return End == Type->Size ? Leaves : std::nullopt;
  };
  const bool ComplexResult =
      isMIPS(A) && !FixedCount && sourceComplexComponentBytes(ReturnType);
  bool HasRecord = ReturnType && ReturnType->Kind == NdTypeKind::Struct &&
                   !ReturnType->IsEnum && !ComplexResult;
  for (const auto &Type : Parameters)
    HasRecord |= Type && Type->Kind == NdTypeKind::Struct && !Type->IsEnum;
  if (HasRecord) {
    const auto ResultLeaves = HFA(ReturnType);
    if (!Scalar(ReturnType) && !ResultLeaves)
      return std::nullopt;
    const auto Placement = placeSourceParameters(A, F, ReturnType, Parameters);
    if (!Placement || Placement->ResultPointer ||
        Placement->Parameters.size() != Parameters.size())
      return std::nullopt;
    FloatingCallArguments Result;
    Result.ReturnElements = ResultLeaves ? ResultLeaves->size() : 0;
    Result.ReturnBytes = ReturnType->Size;
    for (size_t I = 0; I < Parameters.size(); ++I) {
      const auto &Type = Parameters[I];
      const auto Leaves = HFA(Type);
      const auto &Pieces = Placement->Parameters[I];
      if (Type && Type->Kind == NdTypeKind::Struct && !Type->IsEnum) {
        if (!Leaves)
          return std::nullopt;
        const bool Stacked =
            Pieces.size() == 1 && !Pieces[0].Indirect && !Pieces[0].Offset &&
            Pieces[0].Location.Kind == SourceABICarrierKind::Stack &&
            Pieces[0].Location.ValueBytes == Type->Size;
        if (!Stacked && Pieces.size() != Leaves->size())
          return std::nullopt;
        Result.ParameterElements.push_back(Leaves->size());
        for (size_t J = 0; J < Leaves->size(); ++J) {
          const auto &Leaf = (*Leaves)[J];
          if (Stacked) {
            Result.Scalars.push_back(
                {SourceABICarrierKind::Stack, 0,
                 Pieces[0].Location.EntryStackOffset + Leaf.Offset, Leaf.Size,
                 true, false});
          } else {
            const auto &Piece = Pieces[J];
            if (Piece.Indirect || Piece.Offset != Leaf.Offset ||
                Piece.Location.Kind != SourceABICarrierKind::FloatingRegister ||
                Piece.Location.ValueBytes != Leaf.Size)
              return std::nullopt;
            Result.Scalars.push_back({Piece.Location.Kind,
                                      Piece.Location.RegisterOffset, 0,
                                      Leaf.Size, true, false});
          }
        }
      } else {
        if (!ScalarParameter(Type) || Pieces.size() != 1 ||
            Pieces[0].Indirect || Pieces[0].Offset ||
            Pieces[0].Location.ValueBytes != Type->Size)
          return std::nullopt;
        const auto &Location = Pieces[0].Location;
        if (Location.Kind != SourceABICarrierKind::IntegerRegister &&
            Location.Kind != SourceABICarrierKind::FloatingRegister &&
            Location.Kind != SourceABICarrierKind::Stack)
          return std::nullopt;
        Result.ParameterElements.push_back(0);
        Result.Scalars.push_back(
            {Location.Kind, Location.RegisterOffset, Location.EntryStackOffset,
             Location.ValueBytes, Scalar(Type), Type->Kind == NdTypeKind::Ptr});
      }
      if (Result.Scalars.size() >
          static_cast<size_t>(limits::kMaxBoundSourceCallArgs))
        return std::nullopt;
    }
    return Result;
  }
  const bool VoidReturn = ReturnType && ReturnType->Kind == NdTypeKind::Void;
  if (!Scalar(ReturnType) && !ComplexResult) {
    const bool IntegerPair =
        isMIPS(A) && ReturnType && ReturnType->Kind == NdTypeKind::Int &&
        ReturnType->Size == 2 * getTargetRegInfo(A).integerReturnWordBytes();
    // A 64-bit integer returns in a register pair on i386 and ARM (`llrint`).
    const bool ScalarIntegerResult = (A == Arch::X64 || A == Arch::AArch64 ||
                                      A == Arch::X86 || A == Arch::ARM) &&
                                     ScalarParameter(ReturnType);
    if ((!isMIPS(A) && !VoidReturn && !ScalarIntegerResult) || !ReturnType ||
        (!isMIPS(A) && !llvm::any_of(Parameters, Scalar)) ||
        (ReturnType->Kind != NdTypeKind::Void && !IntegerPair &&
         !ScalarParameter(ReturnType)))
      return std::nullopt;
  }
  if (FixedCount)
    for (const auto &Type : Parameters.drop_front(*FixedCount))
      if (!Type || (Type->Kind == NdTypeKind::Float && Type->Size != 8) ||
          ((Type->Kind == NdTypeKind::Int || Type->IsEnum) && Type->Size < 4))
        return std::nullopt;
  const auto Registers = getTargetRegInfo(A).floatingParamRegs(F);
  bool AllFloating = true;
  for (const auto &Type : Parameters)
    if (!Scalar(Type)) {
      AllFloating = false;
      if (!ScalarParameter(Type))
        return std::nullopt;
    }
  if (A != Arch::X86 && !isMIPS(A) && AllFloating &&
      Parameters.size() > Registers.size())
    return std::nullopt;
  const auto Placement =
      placeSourceParameters(A, F, ReturnType, Parameters,
                            FixedCount.has_value(), FixedCount, EntryMode);
  if (!Placement || Placement->ResultPointer ||
      Placement->Parameters.size() != Parameters.size())
    return std::nullopt;
  FloatingCallArguments Result;
  Result.ReturnBytes = ReturnType->Size;
  Result.ReturnComplex = ComplexResult;
  Result.ReturnElements = ComplexResult ? 2 : 0;
  if (ComplexResult)
    Result.ParameterElements.assign(Parameters.size(), 0);
  Result.ReturnKind = ComplexResult        ? NdTypeKind::Float
                      : ReturnType->IsEnum ? NdTypeKind::Int
                                           : ReturnType->Kind;
  Result.SignedResult = MIPSSignedInteger(ReturnType);
  Result.FixedCount = FixedCount;
  Result.MIPS16Parameters = isMIPS(A) && EntryMode == InstructionMode::MIPS16;
  // AAPCS-VFP back-fills a float into the single register a double skipped,
  // which no position in the argument bank names: ARM keeps each carrier.
  if (A == Arch::X86 || A == Arch::ARM || !AllFloating || !Scalar(ReturnType) ||
      isMIPS(A)) {
    for (size_t I = 0; I < Parameters.size(); ++I) {
      const auto &Pieces = Placement->Parameters[I];
      // o32 passes an eight-byte scalar outside the FP prefix as two
      // consecutive words. Keep one logical call argument; lowering joins
      // the register pair, or reads the contiguous stack object, once.
      if (isMIPSO32(A) && Parameters[I]->Size == 8 && Pieces.size() == 2) {
        const auto &First = Pieces[0].Location;
        const auto &Second = Pieces[1].Location;
        if (First.Kind == SourceABICarrierKind::IntegerRegister) {
          Result.Scalars.push_back({First.Kind, First.RegisterOffset, 0, 8,
                                    Scalar(Parameters[I]), false,
                                    MIPSSignedInteger(Parameters[I])});
        } else if (First.Kind == SourceABICarrierKind::Stack &&
                   Second.Kind == First.Kind) {
          Result.Scalars.push_back({First.Kind, 0, First.EntryStackOffset, 8,
                                    Scalar(Parameters[I]), false,
                                    MIPSSignedInteger(Parameters[I])});
        } else {
          return std::nullopt;
        }
        continue;
      }
      if (Pieces.size() != 1 || Pieces[0].Indirect || Pieces[0].Offset != 0 ||
          Pieces[0].Location.ValueBytes != Parameters[I]->Size)
        return std::nullopt;
      const auto &Location = Pieces[0].Location;
      if (Location.Kind != SourceABICarrierKind::IntegerRegister &&
          Location.Kind != SourceABICarrierKind::FloatingRegister &&
          Location.Kind != SourceABICarrierKind::Stack)
        return std::nullopt;
      Result.Scalars.push_back({Location.Kind, Location.RegisterOffset,
                                Location.EntryStackOffset, Location.ValueBytes,
                                Scalar(Parameters[I]),
                                Parameters[I]->Kind == NdTypeKind::Ptr,
                                MIPSSignedInteger(Parameters[I])});
    }
    return Result;
  }
  for (size_t I = 0; I < Parameters.size(); ++I) {
    const auto &Pieces = Placement->Parameters[I];
    if (Pieces.size() != 1 || Pieces[0].Indirect || Pieces[0].Offset != 0 ||
        Pieces[0].Location.Kind != SourceABICarrierKind::FloatingRegister ||
        Pieces[0].Location.RegisterOffset != Registers[I] ||
        Pieces[0].Location.ValueBytes != Parameters[I]->Size)
      return std::nullopt;
    Result.ParameterBytes.push_back(Parameters[I]->Size);
  }
  return Result;
}

bool integerResultInTemporary(Arch A, const FloatingCallArguments &Signature) {
  if (!Signature.ReturnBytes || Signature.ReturnElements ||
      Signature.ReturnKind == NdTypeKind::Float ||
      Signature.ReturnKind == NdTypeKind::Void)
    return false;
  const unsigned Word = getTargetRegInfo(A).integerReturnWordBytes();
  return isMIPS(A) ? Signature.ReturnBytes != Word
                   : (A == Arch::X86 || A == Arch::ARM) &&
                         Signature.ReturnBytes == 2 * Word;
}

std::optional<FloatingCallTypes>
floatingCallTypes(Arch A, BinaryFormat F,
                  const FloatingCallArguments &Signature) {
  if ((A != Arch::X86 && A != Arch::X64 && A != Arch::AArch64 &&
       A != Arch::ARM && !isMIPS(A)) ||
      Signature.Scalars.size() >
          static_cast<size_t>(limits::kMaxBoundSourceCallArgs) ||
      Signature.ParameterBytes.size() >
          static_cast<size_t>(limits::kMaxBoundSourceCallArgs) ||
      Signature.ParameterElements.size() >
          static_cast<size_t>(limits::kMaxBoundSourceCallArgs) ||
      Signature.ReturnElements > 4)
    return std::nullopt;
  FloatingCallTypes Types;
  const auto Record = [](llvm::ArrayRef<TypeRef> Members) -> TypeRef {
    if (Members.empty() || Members.size() > 4)
      return nullptr;
    for (const auto &Member : Members)
      if (Member->Kind != NdTypeKind::Float ||
          Member->Size != Members.front()->Size)
        return nullptr;
    auto Type = NdType::makeStruct(
        std::vector<TypeRef>(Members.begin(), Members.end()));
    if (Type)
      Type->Passing = NdRecordPassing::ByValue;
    return Type;
  };
  for (const auto &Parameter : Signature.Scalars) {
    if (Parameter.Pointer &&
        (Parameter.Floating ||
         Parameter.Bytes != getTargetRegInfo(A).PointerSize))
      return std::nullopt;
    auto Type =
        Parameter.Floating ? NdType::makeFloat(Parameter.Bytes)
        : Parameter.Pointer
            ? NdType::makePtr()
            : NdType::makeInt(Parameter.Bytes, !isMIPS(A) || Parameter.Signed);
    Type->Size = Parameter.Bytes;
    Types.Parameters.push_back(std::move(Type));
  }
  if (Signature.Scalars.empty())
    for (uint16_t Bytes : Signature.ParameterBytes)
      Types.Parameters.push_back(NdType::makeFloat(Bytes));
  if (!Signature.ParameterElements.empty()) {
    std::vector<TypeRef> Grouped;
    size_t At = 0;
    for (uint16_t Count : Signature.ParameterElements) {
      const size_t Pieces = std::max<uint16_t>(Count, 1);
      if (Pieces > Types.Parameters.size() - At)
        return std::nullopt;
      auto Type =
          Count ? Record(llvm::ArrayRef(Types.Parameters).slice(At, Pieces))
                : Types.Parameters[At];
      if (!Type)
        return std::nullopt;
      Grouped.push_back(std::move(Type));
      At += Pieces;
    }
    if (At != Types.Parameters.size())
      return std::nullopt;
    Types.Parameters = std::move(Grouped);
  }
  switch (Signature.ReturnKind) {
  case NdTypeKind::Void:
    Types.Result = NdType::makeVoid();
    break;
  case NdTypeKind::Int:
    Types.Result =
        NdType::makeInt(Signature.ReturnBytes, Signature.SignedResult);
    break;
  case NdTypeKind::Ptr:
    Types.Result = NdType::makePtr();
    Types.Result->Size = Signature.ReturnBytes;
    break;
  case NdTypeKind::Float:
    Types.Result = NdType::makeFloat(Signature.ReturnBytes);
    break;
  default:
    return std::nullopt;
  }
  if (Signature.ReturnComplex) {
    if (Signature.ReturnElements != 2 ||
        Signature.ReturnKind != NdTypeKind::Float)
      return std::nullopt;
    Types.Result = NdType::makeComplex(Signature.ReturnBytes / 2);
    if (!Types.Result || Types.Result->Size != Signature.ReturnBytes)
      return std::nullopt;
  } else if (Signature.ReturnElements) {
    if (Signature.ReturnBytes % Signature.ReturnElements)
      return std::nullopt;
    Types.Result = Record(std::vector<TypeRef>(
        Signature.ReturnElements,
        NdType::makeFloat(Signature.ReturnBytes / Signature.ReturnElements)));
  }
  const auto Expected = floatingCallArguments(
      A, F, Types.Result, Types.Parameters, Signature.FixedCount,
      Signature.MIPS16Parameters ? InstructionMode::MIPS16
                                 : InstructionMode::Default);
  return Expected && *Expected == Signature ? std::optional(std::move(Types))
                                            : std::nullopt;
}

} // namespace neverd

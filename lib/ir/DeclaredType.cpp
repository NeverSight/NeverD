//===- DeclaredType.cpp - Two readings of one declared type ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/DeclaredType.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/SourceABI.h"

#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"

#include <limits>
#include <utility>

namespace neverd {

namespace {

/// Compares how C spells two types, whose graphs may lead back to themselves.
class SpellingComparison {
public:
  bool same(const TypeRef &Left, const TypeRef &Right, int Depth = 0);

private:
  /// The unnamed records and the functions compared so far, in pairs.  A type
  /// that leads back to one of them says nothing new about it.
  llvm::SmallDenseSet<std::pair<const NdType *, const NdType *>, 4> Compared;
};

bool SpellingComparison::same(const TypeRef &Left, const TypeRef &Right,
                              int Depth) {
  if (Left == Right)
    return true;
  if (!Left || !Right || Left->Kind != Right->Kind ||
      Left->Size != Right->Size || Left->IsSigned != Right->IsSigned ||
      Left->IsUnion != Right->IsUnion || Left->IsEnum != Right->IsEnum)
    return false;
  // A reader stops converting a declaration at about this depth too: what
  // lies below cannot tell two of its readings apart.
  if (Depth >= limits::ir::kSourceABIEqualTypesDepthLimit)
    return true;
  const auto Same = [&](const TypeRef &L, const TypeRef &R) {
    return same(L, R, Depth + 1);
  };
  switch (Left->Kind) {
  case NdTypeKind::Ptr:
    return Same(Left->Pointee, Right->Pointee);
  case NdTypeKind::Array:
    return Left->ArrayCount == Right->ArrayCount &&
           Same(Left->ElemType, Right->ElemType);
  case NdTypeKind::Vector:
    // The lanes of a polynomial vector differ from an integer one's in the
    // vector's name alone.
    return Left->SourceName == Right->SourceName &&
           Left->ArrayCount == Right->ArrayCount &&
           Same(Left->ElemType, Right->ElemType);
  case NdTypeKind::Func:
    return Left->FunctionVariadic == Right->FunctionVariadic &&
           Left->FunctionConvention == Right->FunctionConvention &&
           (!Compared.insert({Left.get(), Right.get()}).second ||
            (Same(Left->RetType, Right->RetType) &&
             llvm::equal(Left->ParamTypes, Right->ParamTypes, Same)));
  case NdTypeKind::Struct:
    if (Left->SourceName != Right->SourceName)
      return false;
    // A record is given its members when they are first displayed, so one of
    // two readings of a named record may still have none.  Its members' types
    // may lead back to it, and its name already stands for them.
    if (!Left->SourceName.empty())
      return Left->FieldDisplayOffsets.empty() ||
             Right->FieldDisplayOffsets.empty() ||
             Left->FieldDisplayOffsets == Right->FieldDisplayOffsets;
    return Left->FieldOffsets == Right->FieldOffsets &&
           Left->FieldDisplayNames == Right->FieldDisplayNames &&
           Left->FieldDisplayOffsets == Right->FieldDisplayOffsets &&
           (!Compared.insert({Left.get(), Right.get()}).second ||
            (Left->FieldDisplayTypes.empty()
                 ? llvm::equal(Left->Fields, Right->Fields, Same)
                 : llvm::equal(Left->FieldDisplayTypes,
                               Right->FieldDisplayTypes, Same)));
  default:
    // A typedef of a scalar is that scalar.
    return Left->SourceName == Right->SourceName ||
           equalSourceTypes(Left, Right);
  }
}

} // namespace

bool sameDeclaredType(const TypeRef &Left, const TypeRef &Right) {
  return Left && Right &&
         (Left == Right || equalSourceTypes(Left, Right) ||
          SpellingComparison().same(Left, Right));
}

std::optional<uint64_t> declaredTypeSize(const TypeRef &Type) {
  uint64_t Count = 1;
  const NdType *Element = Type.get();
  llvm::SmallDenseSet<const NdType *, 4> Entered;
  for (; Element && Element->Kind == NdTypeKind::Array;
       Element = Element->ElemType.get()) {
    if (!Entered.insert(Element).second || !Element->ArrayCount ||
        Count > std::numeric_limits<uint64_t>::max() / Element->ArrayCount)
      return std::nullopt;
    Count *= Element->ArrayCount;
  }
  if (!Element || !Element->Size ||
      Count > std::numeric_limits<uint64_t>::max() / Element->Size)
    return std::nullopt;
  return Count * Element->Size;
}

} // namespace neverd

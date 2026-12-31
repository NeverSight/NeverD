//===- AAPCS64WordPair.h - Two-word integer records -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_AARCH64_AAPCS64WORDPAIR_H
#define NEVERD_LIB_IR_AARCH64_AAPCS64WORDPAIR_H

#include "neverd/ir/SourceABI.h"

namespace neverd {

/// A source record whose members correspond one-to-one to X0 and X1.
/// A size alone cannot rule out an HFA, a nested object or padding.
inline bool isAAPCS64WordPairRecord(const TypeRef &Type) {
  if (!Type || Type->Kind != NdTypeKind::Struct || Type->IsUnion ||
      Type->IsEnum || Type->RegisterReturnRecord ||
      Type->Passing != NdRecordPassing::ByValue || Type->Fields.size() != 2)
    return false;
  const auto Word = [](const TypeRef &Field) {
    return Field && Field->Kind == NdTypeKind::Int && Field->Size == 8;
  };
  return Word(Type->Fields[0]) && Word(Type->Fields[1]) &&
         sourceAggregateMembers(Type).size() == 2;
}

} // namespace neverd

#endif // NEVERD_LIB_IR_AARCH64_AAPCS64WORDPAIR_H

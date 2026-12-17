//===- CILSignature.h - The signatures of CIL metadata ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read the signature blobs of CLI metadata (ECMA-335 II.23.2): methods,
/// fields, locals and type specifications, each a tree of element types,
/// and name a type as C# spells it.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_CIL_CILSIGNATURE_H
#define NEVERD_LOADER_CIL_CILSIGNATURE_H

#include "neverd/loader/CIL/CILMetadata.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace neverd::cil {

/// An element type (II.23.1.16).
enum class ElementType : uint8_t {
  End = 0x00,
  Void = 0x01,
  Boolean = 0x02,
  Char = 0x03,
  I1 = 0x04,
  U1 = 0x05,
  I2 = 0x06,
  U2 = 0x07,
  I4 = 0x08,
  U4 = 0x09,
  I8 = 0x0A,
  U8 = 0x0B,
  R4 = 0x0C,
  R8 = 0x0D,
  String = 0x0E,
  Ptr = 0x0F,
  ByRef = 0x10,
  ValueType = 0x11,
  Class = 0x12,
  Var = 0x13,
  Array = 0x14,
  GenericInst = 0x15,
  TypedByRef = 0x16,
  I = 0x18,
  U = 0x19,
  FnPtr = 0x1B,
  Object = 0x1C,
  SzArray = 0x1D,
  MVar = 0x1E,
};

/// A type of a signature.
struct SigType {
  ElementType Kind = ElementType::Void;
  /// A class or value type's TypeDef, TypeRef or TypeSpec row.
  RowRef Type;
  /// A generic parameter's index (Var, MVar), or an array's rank.
  uint32_t Number = 0;
  /// Ptr, ByRef, SzArray, Array: the element; GenericInst: the generic type
  /// then its arguments; FnPtr: the result then the parameters.
  std::vector<SigType> Args;
  /// A local pinned for unmanaged code.
  bool Pinned = false;
};

/// A method's or a call site's signature.
struct MethodSig {
  bool HasThis = false;
  bool ExplicitThis = false;
  /// The calling convention's kind (0 default, 5 vararg, 1-4 unmanaged).
  uint8_t Convention = 0;
  uint32_t GenericParams = 0;
  SigType Return;
  std::vector<SigType> Params;
  /// A vararg call site's parameters from this one on are its variable
  /// arguments.
  std::optional<size_t> Sentinel;

  /// The values a call of it pops, `this` included unless the parameters
  /// hold it, and pushes.
  unsigned pops() const {
    return unsigned(Params.size()) + (HasThis && !ExplicitThis ? 1 : 0);
  }
  unsigned pushes() const { return Return.Kind == ElementType::Void ? 0 : 1; }
};

llvm::Expected<MethodSig> parseMethodSig(llvm::ArrayRef<uint8_t> Blob);
llvm::Expected<SigType> parseFieldSig(llvm::ArrayRef<uint8_t> Blob);
llvm::Expected<std::vector<SigType>>
parseLocalsSig(llvm::ArrayRef<uint8_t> Blob);
llvm::Expected<SigType> parseTypeSpec(llvm::ArrayRef<uint8_t> Blob);
/// A MethodSpec's instantiation (II.23.2.15): its type arguments.
llvm::Expected<std::vector<SigType>>
parseInstantiation(llvm::ArrayRef<uint8_t> Blob);

/// The name C# gives \p T (`int`, `string`, `List<int>`, `T[]`), its
/// classes by their namespace-qualified metadata names.
std::string typeName(const Metadata &M, const SigType &T);
/// The namespace-qualified name of a TypeDef or TypeRef row, or of a
/// TypeSpec's type; nested types after their enclosing type and a `.`.
std::string rowTypeName(const Metadata &M, RowRef Row);

/// The type a value of type \p T is on the evaluation stack as: an enum
/// (II.14.3) its underlying integer type, the type of its one instance
/// field; any other type itself. Another assembly's enum is that assembly's
/// to state: its underlying type where \p M's caller gave the assembly
/// (Metadata::Referenced), else the enum itself.
SigType underlyingType(const Metadata &M, const SigType &T);

} // namespace neverd::cil

#endif // NEVERD_LOADER_CIL_CILSIGNATURE_H

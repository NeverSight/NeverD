//===- CILSignature.cpp - The signatures of CIL metadata -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The signature encoding of ECMA-335 II.23.2, read within its blob and to a
/// bounded depth, and the C# names of the types it describes.
//===----------------------------------------------------------------------===//

#include "neverd/loader/CIL/CILSignature.h"

#include "neverd/loader/CIL/CILReferences.h"
#include "neverd/loader/Limits.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/Twine.h"

namespace neverd::cil {
namespace {

llvm::Error fail(const llvm::Twine &Why) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                 "CLI signature: " + Why);
}

class SigReader {
public:
  explicit SigReader(llvm::ArrayRef<uint8_t> Blob) : B(Blob) {}

  bool done() const { return Pos == B.size(); }

  llvm::Expected<uint8_t> byte() {
    if (Pos >= B.size())
      return fail("runs past its " + llvm::Twine(B.size()) + " bytes");
    return B[Pos++];
  }
  llvm::Expected<uint8_t> peek() {
    if (Pos >= B.size())
      return fail("runs past its " + llvm::Twine(B.size()) + " bytes");
    return B[Pos];
  }

  /// A compressed unsigned integer (II.23.2).
  llvm::Expected<uint32_t> compressed() {
    auto First = byte();
    if (!First)
      return First.takeError();
    if (!(*First & 0x80))
      return uint32_t(*First);
    if ((*First & 0xC0) == 0x80) {
      auto Second = byte();
      if (!Second)
        return Second.takeError();
      return uint32_t(*First & 0x3F) << 8 | *Second;
    }
    if ((*First & 0xE0) == 0xC0) {
      uint32_t Value = *First & 0x1F;
      for (unsigned K = 0; K < 3; ++K) {
        auto Next = byte();
        if (!Next)
          return Next.takeError();
        Value = Value << 8 | *Next;
      }
      return Value;
    }
    return fail("compressed integer 0x" + llvm::utohexstr(*First) +
                " is not one ECMA-335 encodes");
  }

  /// A TypeDefOrRefOrSpecEncoded (II.23.2.8).
  llvm::Expected<RowRef> typeRow() {
    auto Value = compressed();
    if (!Value)
      return Value.takeError();
    static const Table Tags[] = {Table::TypeDef, Table::TypeRef,
                                 Table::TypeSpec};
    if ((*Value & 3) == 3)
      return fail("type reference tag 3 names no table");
    return RowRef{Tags[*Value & 3], *Value >> 2};
  }

  llvm::Expected<SigType> type(unsigned Depth);
  llvm::Error methodSig(MethodSig &Sig, unsigned Depth);

private:
  llvm::ArrayRef<uint8_t> B;
  size_t Pos = 0;
};

llvm::Expected<SigType> SigReader::type(unsigned Depth) {
  if (Depth > limits::loader::kMaxCILSignatureDepth)
    return fail("nests deeper than " +
                llvm::Twine(limits::loader::kMaxCILSignatureDepth));
  SigType T;
  for (;;) {
    auto Code = byte();
    if (!Code)
      return Code.takeError();
    if (*Code == 0x1F || *Code == 0x20) { // a custom modifier: its type
      if (auto Modifier = typeRow(); !Modifier)
        return Modifier.takeError();
      continue;
    }
    if (*Code == 0x45) { // pinned
      T.Pinned = true;
      continue;
    }
    T.Kind = ElementType(*Code);
    break;
  }
  const auto Child = [&]() -> llvm::Error {
    auto Element = type(Depth + 1);
    if (!Element)
      return Element.takeError();
    T.Args.push_back(std::move(*Element));
    return llvm::Error::success();
  };
  switch (T.Kind) {
  case ElementType::Void:
  case ElementType::Boolean:
  case ElementType::Char:
  case ElementType::I1:
  case ElementType::U1:
  case ElementType::I2:
  case ElementType::U2:
  case ElementType::I4:
  case ElementType::U4:
  case ElementType::I8:
  case ElementType::U8:
  case ElementType::R4:
  case ElementType::R8:
  case ElementType::String:
  case ElementType::TypedByRef:
  case ElementType::I:
  case ElementType::U:
  case ElementType::Object:
    return std::move(T);
  case ElementType::Ptr:
  case ElementType::ByRef:
  case ElementType::SzArray:
    if (auto E = Child())
      return std::move(E);
    return std::move(T);
  case ElementType::ValueType:
  case ElementType::Class: {
    auto Row = typeRow();
    if (!Row)
      return Row.takeError();
    T.Type = *Row;
    return std::move(T);
  }
  case ElementType::Var:
  case ElementType::MVar: {
    auto Number = compressed();
    if (!Number)
      return Number.takeError();
    T.Number = *Number;
    return std::move(T);
  }
  case ElementType::Array: {
    if (auto E = Child())
      return std::move(E);
    auto Rank = compressed();
    if (!Rank)
      return Rank.takeError();
    T.Number = *Rank;
    // The sizes and lower bounds the shape states are skipped.
    for (unsigned List = 0; List < 2; ++List) {
      auto Count = compressed();
      if (!Count)
        return Count.takeError();
      if (*Count > *Rank)
        return fail("an array of rank " + llvm::Twine(*Rank) + " states " +
                    llvm::Twine(*Count) + " bounds");
      for (uint32_t K = 0; K < *Count; ++K)
        if (auto Bound = compressed(); !Bound)
          return Bound.takeError();
    }
    return std::move(T);
  }
  case ElementType::GenericInst: {
    auto Kind = byte();
    if (!Kind)
      return Kind.takeError();
    if (*Kind != uint8_t(ElementType::Class) &&
        *Kind != uint8_t(ElementType::ValueType))
      return fail("a generic instance of element type 0x" +
                  llvm::utohexstr(*Kind));
    SigType Generic;
    Generic.Kind = ElementType(*Kind);
    auto Row = typeRow();
    if (!Row)
      return Row.takeError();
    Generic.Type = *Row;
    T.Args.push_back(std::move(Generic));
    auto Count = compressed();
    if (!Count)
      return Count.takeError();
    for (uint32_t K = 0; K < *Count; ++K)
      if (auto E = Child())
        return std::move(E);
    return std::move(T);
  }
  case ElementType::FnPtr: {
    MethodSig Sig;
    if (auto E = methodSig(Sig, Depth + 1))
      return std::move(E);
    T.Args.push_back(std::move(Sig.Return));
    for (SigType &P : Sig.Params)
      T.Args.push_back(std::move(P));
    return std::move(T);
  }
  default:
    return fail("element type 0x" + llvm::utohexstr(uint8_t(T.Kind)) +
                " is not one a type holds");
  }
}

llvm::Error SigReader::methodSig(MethodSig &Sig, unsigned Depth) {
  auto First = byte();
  if (!First)
    return First.takeError();
  Sig.Convention = *First & 0x0F;
  Sig.HasThis = *First & 0x20;
  Sig.ExplicitThis = *First & 0x40;
  if (Sig.Convention > 5)
    return fail("calling convention " + llvm::Twine(Sig.Convention) +
                " is not a method's");
  if (*First & 0x10) {
    auto Generic = compressed();
    if (!Generic)
      return Generic.takeError();
    Sig.GenericParams = *Generic;
  }
  auto Count = compressed();
  if (!Count)
    return Count.takeError();
  if (*Count > limits::loader::kMaxCILSignatureParams)
    return fail(llvm::Twine(*Count) + " parameters");
  auto Return = type(Depth);
  if (!Return)
    return Return.takeError();
  Sig.Return = std::move(*Return);
  for (uint32_t K = 0; K < *Count; ++K) {
    auto Next = peek();
    if (!Next)
      return Next.takeError();
    if (*Next == 0x41) { // the sentinel before a vararg call's extra values
      (void)byte();
      if (Sig.Sentinel)
        return fail("two sentinels");
      Sig.Sentinel = K;
    }
    auto Param = type(Depth);
    if (!Param)
      return Param.takeError();
    Sig.Params.push_back(std::move(*Param));
  }
  return llvm::Error::success();
}

} // namespace

llvm::Expected<MethodSig> parseMethodSig(llvm::ArrayRef<uint8_t> Blob) {
  SigReader R(Blob);
  MethodSig Sig;
  if (auto E = R.methodSig(Sig, 0))
    return std::move(E);
  return std::move(Sig);
}

llvm::Expected<SigType> parseFieldSig(llvm::ArrayRef<uint8_t> Blob) {
  SigReader R(Blob);
  auto First = R.byte();
  if (!First)
    return First.takeError();
  if (*First != 0x06)
    return fail("a field signature starts with 0x" + llvm::utohexstr(*First) +
                ", not 0x6");
  return R.type(0);
}

llvm::Expected<std::vector<SigType>>
parseLocalsSig(llvm::ArrayRef<uint8_t> Blob) {
  SigReader R(Blob);
  auto First = R.byte();
  if (!First)
    return First.takeError();
  if (*First != 0x07)
    return fail("a locals signature starts with 0x" + llvm::utohexstr(*First) +
                ", not 0x7");
  auto Count = R.compressed();
  if (!Count)
    return Count.takeError();
  if (*Count > limits::loader::kMaxCILLocals)
    return fail(llvm::Twine(*Count) + " locals");
  std::vector<SigType> Locals;
  for (uint32_t K = 0; K < *Count; ++K) {
    auto Local = R.type(0);
    if (!Local)
      return Local.takeError();
    Locals.push_back(std::move(*Local));
  }
  return std::move(Locals);
}

llvm::Expected<SigType> parseTypeSpec(llvm::ArrayRef<uint8_t> Blob) {
  SigReader R(Blob);
  return R.type(0);
}

llvm::Expected<std::vector<SigType>>
parseInstantiation(llvm::ArrayRef<uint8_t> Blob) {
  SigReader R(Blob);
  auto First = R.byte();
  if (!First)
    return First.takeError();
  if (*First != 0x0A)
    return fail("an instantiation starts with 0x" + llvm::utohexstr(*First) +
                ", not 0xA");
  auto Count = R.compressed();
  if (!Count)
    return Count.takeError();
  if (*Count > limits::loader::kMaxCILSignatureParams)
    return fail(llvm::Twine(*Count) + " type arguments");
  std::vector<SigType> Args;
  for (uint32_t K = 0; K < *Count; ++K) {
    auto Arg = R.type(0);
    if (!Arg)
      return Arg.takeError();
    Args.push_back(std::move(*Arg));
  }
  return std::move(Args);
}

namespace {
std::string rowName(const Metadata &M, RowRef Row, unsigned Depth);

std::string nameOf(const Metadata &M, const SigType &T, unsigned Depth) {
  if (Depth > limits::loader::kMaxCILSignatureDepth)
    return "?";
  switch (T.Kind) {
  case ElementType::Void:
    return "void";
  case ElementType::Boolean:
    return "bool";
  case ElementType::Char:
    return "char";
  case ElementType::I1:
    return "sbyte";
  case ElementType::U1:
    return "byte";
  case ElementType::I2:
    return "short";
  case ElementType::U2:
    return "ushort";
  case ElementType::I4:
    return "int";
  case ElementType::U4:
    return "uint";
  case ElementType::I8:
    return "long";
  case ElementType::U8:
    return "ulong";
  case ElementType::R4:
    return "float";
  case ElementType::R8:
    return "double";
  case ElementType::String:
    return "string";
  case ElementType::Object:
    return "object";
  case ElementType::I:
    return "nint";
  case ElementType::U:
    return "nuint";
  case ElementType::TypedByRef:
    return "TypedReference";
  case ElementType::Ptr:
    return nameOf(M, T.Args.at(0), Depth + 1) + "*";
  case ElementType::ByRef:
    return "ref " + nameOf(M, T.Args.at(0), Depth + 1);
  case ElementType::SzArray:
    return nameOf(M, T.Args.at(0), Depth + 1) + "[]";
  case ElementType::Array:
    return nameOf(M, T.Args.at(0), Depth + 1) + "[" +
           std::string(T.Number > 1 ? T.Number - 1 : 0, ',') + "]";
  case ElementType::ValueType:
  case ElementType::Class:
    return rowName(M, T.Type, Depth + 1);
  case ElementType::Var:
    return "T" + std::to_string(T.Number);
  case ElementType::MVar:
    return "M" + std::to_string(T.Number);
  case ElementType::GenericInst: {
    // `List`1` names the generic type; its arguments follow in brackets.
    std::string Base = nameOf(M, T.Args.at(0), Depth + 1);
    if (const size_t Tick = Base.rfind('`'); Tick != std::string::npos)
      Base.resize(Tick);
    std::string Name = Base + "<";
    for (size_t K = 1; K < T.Args.size(); ++K)
      Name += (K > 1 ? ", " : "") + nameOf(M, T.Args[K], Depth + 1);
    return Name + ">";
  }
  case ElementType::FnPtr: {
    std::string Name = "delegate*<";
    for (size_t K = 1; K < T.Args.size(); ++K)
      Name += nameOf(M, T.Args[K], Depth + 1) + ", ";
    return Name + nameOf(M, T.Args.at(0), Depth + 1) + ">";
  }
  default:
    return "?";
  }
}

std::string rowName(const Metadata &M, RowRef Row, unsigned Depth) {
  if (Depth > limits::loader::kMaxCILSignatureDepth || !Row ||
      Row.Row > M.rows(Row.Of))
    return "?";
  const auto Text = [&](uint32_t Index) -> std::string {
    auto S = M.string(Index);
    if (!S) {
      llvm::consumeError(S.takeError());
      return "?";
    }
    return S->str();
  };
  const auto Qualified = [&](uint32_t Namespace, uint32_t Name) {
    const std::string Space = Text(Namespace);
    return Space.empty() ? Text(Name) : Space + "." + Text(Name);
  };
  switch (Row.Of) {
  case Table::TypeDef: {
    // A nested type names its enclosing type first.
    for (uint32_t N = 1; N <= M.rows(Table::NestedClass); ++N)
      if (M.cell(Table::NestedClass, N, 0) == Row.Row)
        return rowName(M,
                       RowRef{Table::TypeDef, M.cell(Table::NestedClass, N, 1)},
                       Depth + 1) +
               "." + Text(M.cell(Table::TypeDef, Row.Row, 1));
    return Qualified(M.cell(Table::TypeDef, Row.Row, 2),
                     M.cell(Table::TypeDef, Row.Row, 1));
  }
  case Table::TypeRef: {
    auto Scope = M.decode(CodedIndex::ResolutionScope,
                          M.cell(Table::TypeRef, Row.Row, 0));
    if (Scope && Scope->Of == Table::TypeRef && *Scope)
      return rowName(M, *Scope, Depth + 1) + "." +
             Text(M.cell(Table::TypeRef, Row.Row, 1));
    if (!Scope)
      llvm::consumeError(Scope.takeError());
    return Qualified(M.cell(Table::TypeRef, Row.Row, 2),
                     M.cell(Table::TypeRef, Row.Row, 1));
  }
  case Table::TypeSpec: {
    auto Blob = M.blob(M.cell(Table::TypeSpec, Row.Row, 0));
    if (!Blob) {
      llvm::consumeError(Blob.takeError());
      return "?";
    }
    auto Spec = parseTypeSpec(*Blob);
    if (!Spec) {
      llvm::consumeError(Spec.takeError());
      return "?";
    }
    return nameOf(M, *Spec, Depth + 1);
  }
  default:
    return "?";
  }
}
} // namespace

std::string typeName(const Metadata &M, const SigType &T) {
  return nameOf(M, T, 0);
}

SigType underlyingType(const Metadata &M, const SigType &T) {
  // Another assembly's enum is as its assembly defines it, where the
  // caller gave that assembly: its underlying type is an assembly's own.
  if (T.Kind == ElementType::ValueType && T.Type.Of == Table::TypeRef &&
      M.Referenced)
    if (const auto Defined = M.Referenced->resolve(M, T.Type.Row)) {
      SigType There = T;
      There.Type = RowRef{Table::TypeDef, Defined->TypeDef};
      const SigType Underlying = underlyingType(*Defined->Assembly, There);
      return Underlying.Kind == ElementType::ValueType ? T : Underlying;
    }
  if (T.Kind != ElementType::ValueType || T.Type.Of != Table::TypeDef ||
      !T.Type.Row || T.Type.Row > M.rows(Table::TypeDef))
    return T;
  // An enum extends System.Enum: the core library's, which an assembly
  // references, or its own where it is the core library, which references
  // no other assembly ...
  auto Base =
      M.decode(CodedIndex::TypeDefOrRef, M.cell(Table::TypeDef, T.Type.Row, 3));
  if (!Base) {
    llvm::consumeError(Base.takeError());
    return T;
  }
  const bool CoreLibrary = M.rows(Table::AssemblyRef) == 0;
  if (!*Base ||
      (Base->Of != Table::TypeRef &&
       !(Base->Of == Table::TypeDef && CoreLibrary)) ||
      rowTypeName(M, *Base) != "System.Enum")
    return T;
  // ... and holds one instance field, of its underlying type; its other
  // fields are its static constants.
  constexpr uint32_t FieldStatic = 0x0010;
  const auto [First, End] = M.ownedRange(Table::TypeDef, T.Type.Row, 4);
  std::optional<SigType> Underlying;
  for (uint32_t Field = First; Field < End; ++Field) {
    if (M.cell(Table::Field, Field, 0) & FieldStatic)
      continue;
    auto Blob = M.blob(M.cell(Table::Field, Field, 2));
    if (!Blob) {
      llvm::consumeError(Blob.takeError());
      return T;
    }
    auto Type = parseFieldSig(*Blob);
    if (!Type) {
      llvm::consumeError(Type.takeError());
      return T;
    }
    if (Underlying)
      return T;
    Underlying = std::move(*Type);
  }
  if (!Underlying)
    return T;
  switch (Underlying->Kind) {
  case ElementType::Boolean:
  case ElementType::Char:
  case ElementType::I1:
  case ElementType::U1:
  case ElementType::I2:
  case ElementType::U2:
  case ElementType::I4:
  case ElementType::U4:
  case ElementType::I8:
  case ElementType::U8:
  case ElementType::I:
  case ElementType::U:
    return *Underlying;
  default:
    return T;
  }
}

std::string rowTypeName(const Metadata &M, RowRef Row) {
  return rowName(M, Row, 0);
}

} // namespace neverd::cil

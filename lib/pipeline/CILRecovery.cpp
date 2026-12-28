//===- CILRecovery.cpp - C of a CLI assembly ------------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The C writer reads names and data through an image: the carrier's image
/// of an assembly holds its static fields at their addresses, their initial
/// data where the assembly gives one and zero elsewhere, the string
/// literals its code loads as UTF-16 code units ending in a zero, and a
/// symbol for each method, stand-in and static field.
///
/// What the runtime provides is a stand-in the C calls by name: `T__new`
/// allocates a T and runs the constructor of its arguments' types; a call
/// of another assembly's method by callvirt is that method as the object's
/// type has it; the throw helpers raise their exceptions and do not return.
/// A type's initializer (`T__cctor`) is a method of its own, which the
/// runtime runs before the type's static fields are first used.
//===----------------------------------------------------------------------===//

#include "neverd/pipeline/CILRecovery.h"

#include "VMDocumentSources.h"

#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/ir/med/MedNoReturn.h"
#include "neverd/ir/med/MedTypePass.h"
#include "neverd/lift/CIL/CILLowering.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/CIL/CILCode.h"
#include "neverd/loader/CIL/CILMetadata.h"
#include "neverd/loader/CIL/CILNames.h"
#include "neverd/loader/CIL/CILReferences.h"
#include "neverd/loader/CIL/CILSignature.h"
#include "neverd/loader/Limits.h"
#include "neverd/pipeline/VMDocument.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <map>
#include <optional>
#include <set>

namespace neverd {
namespace {

using cil::CILHelper;
using cil::CILLayout;
using cil::ElementType;
using cil::Metadata;
using cil::MethodSig;
using cil::RowRef;
using cil::SigType;
using cil::Table;

constexpr uint32_t FieldStatic = 0x0010;

/// \p Text as a C identifier.
std::string identifier(llvm::StringRef Text) {
  std::string Name;
  for (char C : Text)
    Name += llvm::isAlnum(C) || C == '_' ? C : '_';
  if (Name.empty() || llvm::isDigit(Name.front()))
    Name.insert(Name.begin(), '_');
  return Name;
}

std::string text(const Metadata &M, uint32_t Index) {
  auto S = M.string(Index);
  if (!S) {
    llvm::consumeError(S.takeError());
    return "?";
  }
  return S->str();
}

std::string specName(const Metadata &M, const SigType &T, unsigned Depth = 0);

/// A type's name without its namespace or its generic arity (`List`1` is
/// `List`), an enclosing type's first; a generic type's instance adds its
/// arguments (`List_String`), which tell one instance's members from
/// another's.
std::string shortTypeName(const Metadata &M, RowRef Row, unsigned Depth = 0) {
  if (Depth > limits::loader::kMaxCILSignatureDepth || !Row ||
      Row.Row > M.rows(Row.Of))
    return "?";
  const auto Bare = [&](uint32_t Name) {
    std::string S = text(M, Name);
    return S.substr(0, S.find('`'));
  };
  switch (Row.Of) {
  case Table::TypeDef:
    for (uint32_t N = 1; N <= M.rows(Table::NestedClass); ++N)
      if (M.cell(Table::NestedClass, N, 0) == Row.Row)
        return shortTypeName(
                   M, RowRef{Table::TypeDef, M.cell(Table::NestedClass, N, 1)},
                   Depth + 1) +
               "_" + Bare(M.cell(Table::TypeDef, Row.Row, 1));
    return Bare(M.cell(Table::TypeDef, Row.Row, 1));
  case Table::TypeRef: {
    auto Scope = M.decode(cil::CodedIndex::ResolutionScope,
                          M.cell(Table::TypeRef, Row.Row, 0));
    if (!Scope)
      llvm::consumeError(Scope.takeError());
    else if (Scope->Of == Table::TypeRef && *Scope)
      return shortTypeName(M, *Scope, Depth + 1) + "_" +
             Bare(M.cell(Table::TypeRef, Row.Row, 1));
    return Bare(M.cell(Table::TypeRef, Row.Row, 1));
  }
  case Table::TypeSpec: {
    auto Blob = M.blob(M.cell(Table::TypeSpec, Row.Row, 0));
    if (!Blob) {
      llvm::consumeError(Blob.takeError());
      return "?";
    }
    auto Spec = cil::parseTypeSpec(*Blob);
    if (!Spec) {
      llvm::consumeError(Spec.takeError());
      return "?";
    }
    if (Spec->Kind == ElementType::GenericInst && !Spec->Args.empty())
      return specName(M, *Spec, Depth + 1);
    return cil::typeName(M, *Spec);
  }
  default:
    return "?";
  }
}

/// A member's name as C reads it: `.ctor` as `ctor`.
std::string memberName(llvm::StringRef Name) { return Name.ltrim('.').str(); }

/// The type a MemberRef's parent names, or the module or method it does.
std::string parentName(const Metadata &M, uint32_t Row) {
  auto Parent = M.decode(cil::CodedIndex::MemberRefParent,
                         M.cell(Table::MemberRef, Row, 0));
  if (!Parent) {
    llvm::consumeError(Parent.takeError());
    return "?";
  }
  switch (Parent->Of) {
  case Table::ModuleRef:
    return text(M, M.cell(Table::ModuleRef, Parent->Row, 0));
  case Table::MethodDef: {
    const auto Owner = cil::owningType(M, Table::MethodDef, Parent->Row);
    return Owner ? shortTypeName(M, RowRef{Table::TypeDef, *Owner}) : "?";
  }
  default:
    return shortTypeName(M, *Parent);
  }
}

/// The signature a call of MemberRef row \p Row makes (calleeSignature),
/// or none for a field's.
std::optional<MethodSig> memberRefSig(const Metadata &M, uint32_t Row) {
  auto Sig = cil::calleeSignature(M, 0x0A000000 | Row);
  if (!Sig) {
    llvm::consumeError(Sig.takeError());
    return std::nullopt;
  }
  return std::move(*Sig);
}

std::optional<MethodSig> methodSig(const Metadata &M, uint32_t Blob) {
  auto Bytes = M.blob(Blob);
  if (!Bytes) {
    llvm::consumeError(Bytes.takeError());
    return std::nullopt;
  }
  if (!Bytes->empty() && (*Bytes)[0] == 0x06) // a field's
    return std::nullopt;
  auto Sig = cil::parseMethodSig(*Bytes);
  if (!Sig) {
    llvm::consumeError(Sig.takeError());
    return std::nullopt;
  }
  return std::move(*Sig);
}

std::optional<SigType> fieldSig(const Metadata &M, uint32_t Blob) {
  auto Bytes = M.blob(Blob);
  if (!Bytes) {
    llvm::consumeError(Bytes.takeError());
    return std::nullopt;
  }
  if (Bytes->empty() || (*Bytes)[0] != 0x06)
    return std::nullopt;
  auto Type = cil::parseFieldSig(*Bytes);
  if (!Type) {
    llvm::consumeError(Type.takeError());
    return std::nullopt;
  }
  return cil::underlyingType(M, *Type);
}

/// The C names of an assembly's methods, the stand-ins of the members of
/// other assemblies it uses and of its allocations, its static fields and
/// the helpers, each unique.
struct Names {
  std::map<va_t, std::string> Functions;
  std::map<va_t, std::string> Fields;
  /// The functions the C library defines, which the image does not.
  std::set<va_t> Library;
};

/// A type's name as a stand-in spells it: a built-in type's as its System
/// type's, an array's as its element's with `_array`, a generic type's
/// instance's with its arguments'.
std::string specName(const Metadata &M, const SigType &T, unsigned Depth) {
  if (Depth > limits::loader::kMaxCILSignatureDepth)
    return "?";
  static const std::pair<ElementType, const char *> BuiltIn[] = {
      {ElementType::Boolean, "Boolean"}, {ElementType::Char, "Char"},
      {ElementType::I1, "SByte"},        {ElementType::U1, "Byte"},
      {ElementType::I2, "Int16"},        {ElementType::U2, "UInt16"},
      {ElementType::I4, "Int32"},        {ElementType::U4, "UInt32"},
      {ElementType::I8, "Int64"},        {ElementType::U8, "UInt64"},
      {ElementType::R4, "Single"},       {ElementType::R8, "Double"},
      {ElementType::I, "IntPtr"},        {ElementType::U, "UIntPtr"},
      {ElementType::String, "String"},   {ElementType::Object, "Object"}};
  for (const auto &[Kind, Name] : BuiltIn)
    if (T.Kind == Kind)
      return Name;
  switch (T.Kind) {
  case ElementType::SzArray:
    if (!T.Args.empty())
      return specName(M, T.Args.front(), Depth + 1) + "_array";
    break;
  case ElementType::Class:
  case ElementType::ValueType:
    return shortTypeName(M, T.Type, Depth + 1);
  case ElementType::GenericInst:
    if (!T.Args.empty()) {
      std::string Name = shortTypeName(M, T.Args.front().Type, Depth + 1);
      for (size_t K = 1; K < T.Args.size(); ++K)
        Name += "_" + specName(M, T.Args[K], Depth + 1);
      return Name;
    }
    break;
  default:
    break;
  }
  return identifier(cil::typeName(M, T));
}

/// A type token's name as a type test's or an allocation's stand-in
/// spells it.
std::string testedTypeName(const Metadata &M, uint32_t Token) {
  const auto Of = Table(Token >> 24);
  if (Of == Table::TypeSpec && (Token & 0xFFFFFF) &&
      (Token & 0xFFFFFF) <= M.rows(Table::TypeSpec)) {
    auto Blob = M.blob(M.cell(Table::TypeSpec, Token & 0xFFFFFF, 0));
    if (!Blob) {
      llvm::consumeError(Blob.takeError());
      return "?";
    }
    auto Spec = cil::parseTypeSpec(*Blob);
    if (!Spec) {
      llvm::consumeError(Spec.takeError());
      return "?";
    }
    return specName(M, *Spec);
  }
  return shortTypeName(M, RowRef{Of, Token & 0xFFFFFF});
}

/// Another assembly's value type's own implementation a constrained call
/// calls (ObjectLayouts::constrainedCall): the type the call names, the
/// method it calls, and the stand-in's address.
struct ConstrainedStandIn {
  uint32_t Type = 0;
  uint32_t Method = 0;
  va_t Address = 0;
};

/// The name of the method \p Token, a MethodDef or a MemberRef.
std::string methodNameOf(const Metadata &M, uint32_t Token) {
  const uint32_t Of = Token >> 24, Row = Token & 0xFFFFFF;
  return text(M,
              M.cell(Table(Of), Row, Of == uint32_t(Table::MemberRef) ? 1 : 3));
}

Names nameAssembly(const Metadata &M, const std::set<uint32_t> &TypeTests,
                   const std::set<uint32_t> &NewArrays,
                   const std::set<uint32_t> &Boxes,
                   const std::vector<ConstrainedStandIn> &Constrained) {
  Names N;
  llvm::StringSet<> Used;
  // Overloads share a name; each after the first adds its parameters'
  // types, then a number.
  const auto Unique = [&](std::string Name, const MethodSig *Sig) {
    if (Used.insert(Name).second)
      return Name;
    if (Sig) {
      std::string Typed = Name;
      for (const SigType &P : Sig->Params)
        Typed += "_" + identifier(cil::typeName(M, P));
      if (Sig->Params.empty())
        Typed += "_void";
      if (Used.insert(Typed).second)
        return Typed;
      Name = std::move(Typed);
    }
    for (unsigned K = 2;; ++K)
      if (Used.insert(Name + "_" + std::to_string(K)).second)
        return Name + "_" + std::to_string(K);
  };
  for (unsigned H = 0; H < cil::kCILHelperCount; ++H) {
    const auto Helper = CILHelper(H);
    Used.insert(cil::helperName(Helper));
    N.Functions.emplace(cil::helperAddress(Helper), cil::helperName(Helper));
    if (cil::helperFromCLibrary(Helper))
      N.Library.insert(cil::helperAddress(Helper));
  }
  for (uint32_t R = 1; R <= M.rows(Table::MethodDef); ++R) {
    const auto Owner = cil::owningType(M, Table::MethodDef, R);
    const std::string Type =
        Owner ? shortTypeName(M, RowRef{Table::TypeDef, *Owner}) : "";
    const std::string Name = text(M, M.cell(Table::MethodDef, R, 3));
    const auto Sig = methodSig(M, M.cell(Table::MethodDef, R, 4));
    N.Functions.emplace(CILLayout::methodAddress(R),
                        Unique(identifier(Type + "__" + memberName(Name)),
                               Sig ? &*Sig : nullptr));
  }
  for (uint32_t R = 1; R <= M.rows(Table::MemberRef); ++R) {
    const std::string Name = text(M, M.cell(Table::MemberRef, R, 1));
    const std::string Owner = parentName(M, R);
    if (const auto Type = fieldSig(M, M.cell(Table::MemberRef, R, 2))) {
      N.Fields.emplace(CILLayout::memberRefAddress(R),
                       Unique(identifier(Owner + "__" + Name), nullptr));
      continue;
    }
    const auto Sig = methodSig(M, M.cell(Table::MemberRef, R, 2));
    N.Functions.emplace(CILLayout::memberRefAddress(R),
                        Unique(identifier(Owner + "__" + memberName(Name)),
                               Sig ? &*Sig : nullptr));
    // Its non-virtual call (`call`, as a base call makes), which calls the
    // method itself.
    if (Sig && Sig->HasThis && Name != ".ctor")
      N.Functions.emplace(
          CILLayout::nonVirtualAddress(R),
          Unique(identifier(Owner + "__" + memberName(Name) + "__nonvirtual"),
                 &*Sig));
  }
  // Each generic method's instance the assembly names, a function of its
  // own: the method's name and the instance's arguments.
  for (uint32_t R = 1; R <= M.rows(Table::MethodSpec); ++R) {
    auto Sig = cil::calleeSignature(M, 0x2B000000 | R);
    if (!Sig) {
      llvm::consumeError(Sig.takeError());
      continue;
    }
    auto Method = M.decode(cil::CodedIndex::MethodDefOrRef,
                           M.cell(Table::MethodSpec, R, 0));
    auto Blob = M.blob(M.cell(Table::MethodSpec, R, 1));
    if (!Method || !Blob) {
      llvm::consumeError(Method.takeError());
      llvm::consumeError(Blob.takeError());
      continue;
    }
    auto Arguments = cil::parseInstantiation(*Blob);
    if (!Arguments) {
      llvm::consumeError(Arguments.takeError());
      continue;
    }
    std::string Name;
    if (Method->Of == Table::MethodDef) {
      const auto Owner = cil::owningType(M, Table::MethodDef, Method->Row);
      Name = (Owner ? shortTypeName(M, RowRef{Table::TypeDef, *Owner}) : "") +
             "__" +
             memberName(text(M, M.cell(Table::MethodDef, Method->Row, 3)));
    } else {
      Name = parentName(M, Method->Row) + "__" +
             memberName(text(M, M.cell(Table::MemberRef, Method->Row, 1)));
    }
    for (const SigType &Arg : *Arguments)
      Name += "_" + specName(M, Arg);
    N.Functions.emplace(CILLayout::methodSpecAddress(R),
                        Unique(identifier(Name), &*Sig));
  }
  // The dispatch callvirt makes to each method a derived type may override.
  for (uint32_t R = 1; R <= M.rows(Table::MethodDef); ++R) {
    constexpr uint32_t Virtual = 0x0040, Final = 0x0020;
    const uint32_t Flags = M.cell(Table::MethodDef, R, 2);
    if (!(Flags & Virtual) || (Flags & Final))
      continue;
    const auto Owner = cil::owningType(M, Table::MethodDef, R);
    const auto Sig = methodSig(M, M.cell(Table::MethodDef, R, 4));
    N.Functions.emplace(
        CILLayout::dispatchAddress(R),
        Unique(identifier(
                   (Owner ? shortTypeName(M, RowRef{Table::TypeDef, *Owner})
                          : std::string()) +
                   "__" + memberName(text(M, M.cell(Table::MethodDef, R, 3))) +
                   "__virtual"),
               Sig ? &*Sig : nullptr));
  }
  // The arrays the code allocates, by element type.
  for (uint32_t Token : NewArrays)
    N.Functions.emplace(
        CILLayout::newArrayAddress(Token),
        Unique(identifier(testedTypeName(M, Token) + "__newarr"), nullptr));
  // The implementations of another assembly's value types constrained
  // calls make: the type's and the method's name, `Int32__ToString`.
  for (const ConstrainedStandIn &C : Constrained)
    N.Functions.emplace(
        C.Address, Unique(identifier(testedTypeName(M, C.Type) + "__" +
                                     memberName(methodNameOf(M, C.Method))),
                          nullptr));
  // The boxes the code makes of value types, and their unboxes.
  for (uint32_t Token : Boxes)
    for (bool Unbox : {false, true})
      N.Functions.emplace(CILLayout::boxAddress(Token, Unbox),
                          Unique(identifier(testedTypeName(M, Token) +
                                            (Unbox ? "__unbox" : "__box")),
                                 nullptr));
  // The type tests the code makes.
  for (uint32_t Token : TypeTests)
    for (bool Cast : {false, true})
      N.Functions.emplace(
          CILLayout::typeTestAddress(Token, Cast),
          Unique(identifier(testedTypeName(M, Token) +
                            (Cast ? "__castclass" : "__isinst")),
                 nullptr));
  // An allocation with each constructor.
  for (uint32_t R = 1; R <= M.rows(Table::MethodDef); ++R) {
    if (text(M, M.cell(Table::MethodDef, R, 3)) != ".ctor")
      continue;
    const auto Owner = cil::owningType(M, Table::MethodDef, R);
    const auto Sig = methodSig(M, M.cell(Table::MethodDef, R, 4));
    N.Functions.emplace(
        CILLayout::newAddress(0x06000000 | R),
        Unique(
            identifier((Owner ? shortTypeName(M, RowRef{Table::TypeDef, *Owner})
                              : std::string()) +
                       "__new"),
            Sig ? &*Sig : nullptr));
  }
  for (uint32_t R = 1; R <= M.rows(Table::MemberRef); ++R) {
    if (text(M, M.cell(Table::MemberRef, R, 1)) != ".ctor")
      continue;
    const auto Sig = methodSig(M, M.cell(Table::MemberRef, R, 2));
    N.Functions.emplace(
        CILLayout::newAddress(0x0A000000 | R),
        Unique(identifier(parentName(M, R) + "__new"), Sig ? &*Sig : nullptr));
  }
  for (uint32_t R = 1; R <= M.rows(Table::Field); ++R) {
    if (!(M.cell(Table::Field, R, 0) & FieldStatic))
      continue;
    const auto Owner = cil::owningType(M, Table::Field, R);
    N.Fields.emplace(
        CILLayout::fieldAddress(R),
        Unique(
            identifier((Owner ? shortTypeName(M, RowRef{Table::TypeDef, *Owner})
                              : std::string()) +
                       "__" + text(M, M.cell(Table::Field, R, 1))),
            nullptr));
  }
  return N;
}

/// Each method's and stand-in's signature, which a call to it binds by.
std::map<va_t, SourceFunctionTypeHint>
signatures(const Metadata &M, const std::set<uint32_t> &TypeTests,
           const std::set<uint32_t> &NewArrays, const std::set<uint32_t> &Boxes,
           const std::vector<ConstrainedStandIn> &Constrained) {
  std::map<va_t, SourceFunctionTypeHint> Hints;
  const auto Add = [&](va_t Address, const MethodSig &Sig) {
    auto ABI = cil::carrierSignature(M, Sig);
    if (!ABI) {
      llvm::consumeError(ABI.takeError());
      return;
    }
    Hints.emplace(Address, std::move(*ABI));
  };
  // An allocation takes its constructor's arguments, without `this`, and
  // returns the object.
  const auto Allocation = [](MethodSig Sig) {
    Sig.HasThis = false;
    Sig.Return = SigType();
    Sig.Return.Kind = ElementType::Object;
    return Sig;
  };
  for (uint32_t R = 1; R <= M.rows(Table::MethodDef); ++R)
    if (const auto Sig = methodSig(M, M.cell(Table::MethodDef, R, 4))) {
      Add(CILLayout::methodAddress(R), *Sig);
      // The dispatch to an overridable method takes the method's signature.
      constexpr uint32_t Virtual = 0x0040, Final = 0x0020;
      const uint32_t Flags = M.cell(Table::MethodDef, R, 2);
      if ((Flags & Virtual) && !(Flags & Final))
        Add(CILLayout::dispatchAddress(R), *Sig);
      if (text(M, M.cell(Table::MethodDef, R, 3)) == ".ctor")
        Add(CILLayout::newAddress(0x06000000 | R), Allocation(*Sig));
    }
  for (uint32_t R = 1; R <= M.rows(Table::MemberRef); ++R)
    if (const auto Sig = memberRefSig(M, R)) {
      Add(CILLayout::memberRefAddress(R), *Sig);
      if (Sig->HasThis && text(M, M.cell(Table::MemberRef, R, 1)) != ".ctor")
        Add(CILLayout::nonVirtualAddress(R), *Sig);
      if (text(M, M.cell(Table::MemberRef, R, 1)) == ".ctor")
        Add(CILLayout::newAddress(0x0A000000 | R), Allocation(*Sig));
    }
  // A generic method's instance takes and gives its arguments.
  for (uint32_t R = 1; R <= M.rows(Table::MethodSpec); ++R) {
    auto Sig = cil::calleeSignature(M, 0x2B000000 | R);
    if (!Sig) {
      llvm::consumeError(Sig.takeError());
      continue;
    }
    Add(CILLayout::methodSpecAddress(R), *Sig);
  }
  // A type test takes the object and gives it back, or null (isinst).
  MethodSig Test;
  Test.Return.Kind = ElementType::Object;
  Test.Params.push_back(Test.Return);
  for (uint32_t Token : TypeTests)
    for (bool Cast : {false, true})
      Add(CILLayout::typeTestAddress(Token, Cast), Test);
  // A box takes the address of the value and gives the object; an unbox
  // takes the object and gives the address of its value.
  MethodSig Box;
  Box.Return.Kind = ElementType::Object;
  Box.Params.emplace_back().Kind = ElementType::Object;
  MethodSig Unbox;
  Unbox.Return.Kind = ElementType::Object;
  Unbox.Params.emplace_back().Kind = ElementType::Object;
  for (uint32_t Token : Boxes) {
    Add(CILLayout::boxAddress(Token, false), Box);
    Add(CILLayout::boxAddress(Token, true), Unbox);
  }
  // A value type's implementation takes the value's address as `this`.
  for (const ConstrainedStandIn &C : Constrained) {
    auto Sig = cil::calleeSignature(M, C.Method);
    if (!Sig) {
      llvm::consumeError(Sig.takeError());
      continue;
    }
    Add(C.Address, *Sig);
  }
  // An array's allocation takes its length as a native integer.
  MethodSig NewArray;
  NewArray.Return.Kind = ElementType::Object;
  NewArray.Params.emplace_back().Kind = ElementType::I;
  for (uint32_t Token : NewArrays)
    Add(CILLayout::newArrayAddress(Token), NewArray);
  // The throw helpers: `throw_exception` takes the object it throws.
  MethodSig Raise;
  Add(cil::helperAddress(CILHelper::ThrowDivideByZero), Raise);
  Add(cil::helperAddress(CILHelper::ThrowOverflow), Raise);
  Add(cil::helperAddress(CILHelper::ThrowNullReference), Raise);
  Add(cil::helperAddress(CILHelper::ThrowIndexOutOfRange), Raise);
  SigType Object;
  Object.Kind = ElementType::Object;
  Raise.Params.push_back(Object);
  Add(cil::helperAddress(CILHelper::Throw), Raise);
  // The array store check takes the array and the object stored.
  MethodSig Check;
  Check.Params = {Object, Object};
  Add(cil::helperAddress(CILHelper::ArrayStoreCheck), Check);
  // The C library's remainders, by their C declarations.
  for (const auto [Helper, Kind] :
       {std::pair{CILHelper::FloatRemainder, ElementType::R4},
        std::pair{CILHelper::DoubleRemainder, ElementType::R8}}) {
    MethodSig Remainder;
    Remainder.Return.Kind = Kind;
    Remainder.Params.resize(2, Remainder.Return);
    Add(cil::helperAddress(Helper), Remainder);
  }
  return Hints;
}

/// The carrier's image of the assembly.
BinaryImage imageOf(const Metadata &M, const Names &N,
                    const std::vector<uint32_t> &Strings) {
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Format = BinaryFormat::ELF;
  Img.Bits = Bitness::Bits64;
  const auto Map = [&](llvm::StringRef Name, va_t VA,
                       std::vector<uint8_t> Bytes, bool Writable) {
    const auto Flags = Writable
                           ? SegmentFlags::Readable | SegmentFlags::Writable
                           : SegmentFlags::Readable;
    Segment S;
    S.Name = Name.str();
    S.VA = VA;
    S.Size = Bytes.size();
    S.FileSz = Bytes.size();
    S.Flags = Flags;
    S.Data = Bytes;
    Img.Segments.push_back(std::move(S));
    Section C;
    C.Name = Name.str();
    C.SegmentName = Name.str();
    C.VA = VA;
    C.Size = Bytes.size();
    C.FileSz = Bytes.size();
    C.Flags = Flags;
    C.Data = std::move(Bytes);
    Img.Sections.push_back(std::move(C));
  };
  // The static fields, each at its row's address: zero, or the initial data
  // the assembly gives the field (FieldRVA).
  std::map<uint32_t, uint32_t> InitialData;
  for (uint32_t R = 1; R <= M.rows(Table::FieldRVA); ++R)
    InitialData.emplace(M.cell(Table::FieldRVA, R, 1),
                        M.cell(Table::FieldRVA, R, 0));
  const uint32_t Fields = M.rows(Table::Field);
  if (Fields) {
    std::vector<uint8_t> Storage(16 * size_t(Fields));
    for (uint32_t R = 1; R <= Fields; ++R) {
      if (!(M.cell(Table::Field, R, 0) & FieldStatic))
        continue;
      const auto Type = fieldSig(M, M.cell(Table::Field, R, 2));
      if (!Type || !cil::stackKind(*Type))
        continue;
      const uint16_t Bytes = cil::variableBytes(*Type);
      const auto Name = N.Fields.find(CILLayout::fieldAddress(R));
      if (Name != N.Fields.end())
        Img.addSymbol(Name->second, CILLayout::fieldAddress(R), Bytes, false);
      const auto Data = InitialData.find(R);
      if (Data == InitialData.end())
        continue;
      auto Initial = M.rvaBytes(Data->second, Bytes);
      if (!Initial) {
        llvm::consumeError(Initial.takeError());
        continue;
      }
      std::copy(Initial->begin(), Initial->end(),
                Storage.begin() + 16 * size_t(R - 1));
    }
    Map(".data", CILLayout::fieldAddress(1), std::move(Storage), true);
  }
  // Another assembly's static field is its storage, as a relocatable
  // object's undefined data symbol is.
  for (uint32_t R = 1; R <= M.rows(Table::MemberRef); ++R)
    if (const auto Type = fieldSig(M, M.cell(Table::MemberRef, R, 2));
        Type && cil::stackKind(*Type))
      Img.ObjectExternDataSymbols.emplace(
          CILLayout::memberRefAddress(R),
          BinaryImage::ObjectExternData{
              N.Fields.at(CILLayout::memberRefAddress(R)),
              cil::variableBytes(*Type)});
  // The string literals the code loads, from the first to the last, each
  // as its UTF-16 code units and a zero.
  if (!Strings.empty()) {
    const uint32_t First = Strings.front();
    std::vector<uint8_t> Bytes;
    for (uint32_t Index : Strings) {
      auto Units = M.userStringUnits(Index);
      if (!Units) {
        llvm::consumeError(Units.takeError());
        continue;
      }
      const size_t At = 2 * size_t(Index - First);
      Bytes.resize(std::max(Bytes.size(), At + 2 * Units->size() + 2));
      for (size_t K = 0; K < Units->size(); ++K) {
        Bytes[At + 2 * K] = uint8_t((*Units)[K]);
        Bytes[At + 2 * K + 1] = uint8_t((*Units)[K] >> 8);
      }
    }
    Map(".rodata", CILLayout::stringAddress(First), std::move(Bytes), false);
  }
  // The C library's routines are the library's, not the image's.
  for (const auto &[Address, Name] : N.Functions)
    if (!N.Library.count(Address))
      Img.addSymbol(Name, Address, 0, true);
  // The throw helpers do not return, as a user would state of them.
  for (CILHelper H : {CILHelper::ThrowDivideByZero, CILHelper::ThrowOverflow,
                      CILHelper::ThrowNullReference, CILHelper::Throw,
                      CILHelper::ThrowIndexOutOfRange})
    Img.UserNoReturn[cil::helperAddress(H)] = true;
  return Img;
}

llvm::Expected<CILRecoveryResult>
recover(llvm::ArrayRef<uint8_t> File,
        const std::vector<std::filesystem::path> &ReferenceDirectories,
        const VMDocumentView<cil::MethodCode> *View) {
  const auto Cancelled = [&] { return View && View->Cancelled(); };
  const auto CancelledError = [] {
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "CLI assembly: recovery cancelled");
  };
  auto M = cil::readMetadata(File);
  if (!M)
    return M.takeError();
  // The assemblies its references name, where the caller gave them.
  std::optional<cil::References> Referenced;
  if (!ReferenceDirectories.empty()) {
    Referenced.emplace(ReferenceDirectories);
    M->Referenced = &*Referenced;
  }
  // Each method's code, read once: the strings it loads go in the image,
  // and the types it tests take stand-ins.
  CILRecoveryResult Result;
  std::vector<std::optional<cil::MethodCode>> Codes;
  std::vector<uint32_t> Strings;
  std::set<uint32_t> TypeTests, NewArrays, Boxes;
  std::vector<ConstrainedStandIn> Constrained;
  const uint32_t Methods = M->rows(Table::MethodDef);
  if (View)
    if (auto E = View->Begin(Methods))
      return std::move(E);
  const cil::ObjectLayouts Layouts(*M);
  Result.Methods.resize(Methods);
  Codes.resize(Methods);
  for (uint32_t R = 1; R <= Methods; ++R) {
    if (Cancelled())
      return CancelledError();
    auto &Recovered = Result.Methods[R - 1];
    if (!M->cell(Table::MethodDef, R, 0)) {
      Recovered.HasBody = false;
      continue;
    }
    auto Code = cil::readMethodCode(*M, R, View ? &View->Budget : nullptr);
    if (!Code) {
      if (View && View->Budget.Exceeded)
        return Code.takeError();
      // Consume the error now: a later cancellation can end either pass.
      Recovered.Refusal = llvm::toString(Code.takeError());
      continue;
    }
    if (View)
      View->Decoded(*Code);
    for (const cil::Instruction &I : Code->Instructions) {
      if (I.Code == 0x72)
        Strings.push_back(I.Token & 0xFFFFFF);
      const uint32_t Of = I.Token >> 24;
      if ((I.Code == 0x74 || I.Code == 0x75) &&
          (Of == uint32_t(Table::TypeDef) || Of == uint32_t(Table::TypeRef) ||
           Of == uint32_t(Table::TypeSpec)))
        TypeTests.insert(I.Token);
      if (I.Code == 0x8D)
        NewArrays.insert(I.Token);
      if ((I.Code == 0x8C || I.Code == 0x79 || I.Code == 0xA5) &&
          (Of == uint32_t(Table::TypeDef) || Of == uint32_t(Table::TypeRef) ||
           Of == uint32_t(Table::TypeSpec)))
        Boxes.insert(I.Token);
      // A constrained call boxes a value type that does not implement
      // the method, and calls another assembly's that does through its
      // stand-in.
      if (I.Code == 0x6F && I.Constrained) {
        using Kind = cil::ObjectLayouts::ConstrainedCall::Kind;
        const auto &Plan = Layouts.constrainedCall(I.Constrained, I.Token);
        if (Plan.How == Kind::Boxed)
          Boxes.insert(I.Constrained);
        if (Plan.How == Kind::Implemented &&
            llvm::none_of(Constrained, [&](const ConstrainedStandIn &C) {
              return C.Address == Plan.Address;
            }))
          Constrained.push_back({I.Constrained, I.Token, Plan.Address});
      }
    }
    Codes[R - 1] = std::move(*Code);
  }
  if (Cancelled())
    return CancelledError();
  const Names N = nameAssembly(*M, TypeTests, NewArrays, Boxes, Constrained);
  const auto Hints = signatures(*M, TypeTests, NewArrays, Boxes, Constrained);
  llvm::sort(Strings);
  Strings.erase(std::unique(Strings.begin(), Strings.end()), Strings.end());
  const BinaryImage Img = imageOf(*M, N, Strings);
  std::vector<MedFunc> Meds;
  for (uint32_t R = 1; R <= Methods; ++R) {
    if (Cancelled())
      return CancelledError();
    auto &Recovered = Result.Methods[R - 1];
    Recovered.Row = R;
    Recovered.Entry = CILLayout::methodAddress(R);
    Recovered.Name = N.Functions.at(Recovered.Entry);
    Recovered.FullName = cil::tokenName(*M, 0x06000000 | R);
    const auto &Code = Codes[R - 1];
    if (!Code)
      continue;
    const auto Refuse = [&](llvm::Error E) {
      Recovered.Refusal = llvm::toString(std::move(E));
    };
    if (!Hints.count(Recovered.Entry)) {
      auto ABI = cil::carrierSignature(*M, Code->Signature);
      Refuse(ABI ? llvm::createStringError(llvm::inconvertibleErrorCode(),
                                           "its signature has no carrier")
                 : ABI.takeError());
      continue;
    }
    auto Low = cil::lowerMethod(*M, *Code, &Layouts);
    if (!Low) {
      Refuse(Low.takeError());
      continue;
    }
    Low->Name = Recovered.Name;
    LowToMedConverter Converter;
    Converter.setSourceCallHintsEnabled(true);
    Converter.setSourceEntryTypeHints(&Hints);
    Converter.setSourceCalleeTypeHints(&Hints);
    auto Med = Converter.convert(*Low, Arch::AArch64);
    Med.SourceTypeHint = Hints.at(Low->Entry);
    inferMedTypes(Med, Arch::AArch64);
    recoverCallAbi(Med, Arch::AArch64, N.Functions);
    if (Med.SkippedSSA || !verifyMedFunc(Med, "cil-source")) {
      Refuse(llvm::createStringError(llvm::inconvertibleErrorCode(),
                                     "its MedIR did not verify"));
      continue;
    }
    Meds.push_back(std::move(Med));
  }
  // Which methods never return, over the whole assembly as over a native
  // program: one whose every path throws ends its callers' paths too.
  propagateInternalNoReturn(Meds, Arch::AArch64, Img.UserNoReturn, {}, &Img);
  // A call that does not return says so in its source binding, which
  // HighIR's source flow and the C's declarations read.
  for (MedFunc &Med : Meds)
    for (MedBlock &Block : Med.Blocks)
      for (MedOp &Op : Block.Ops)
        if (Op.Opcode == NdOp::CALL && Op.DoesNotReturn && Op.SourceCallHint &&
            !Op.SourceCallHint->DoesNotReturn) {
          auto Hint = std::make_shared<SourceCallTypeHint>(*Op.SourceCallHint);
          Hint->DoesNotReturn = true;
          Op.SourceCallHint = std::move(Hint);
        }
  std::vector<HighFunc> Functions;
  for (const MedFunc &Med : Meds) {
    if (Cancelled())
      return CancelledError();
    MedToHighConverter High;
    High.setFuncNames(&N.Functions);
    if (View)
      observeVMFunction(High, Med.Entry, View->Observations);
    Functions.push_back(High.convert(Med, Arch::AArch64));
  }
  if (Cancelled())
    return CancelledError();
  CEmitterOptions Options;
  if (View)
    Options.SourceMap = &View->Sources;
  Options.TheArch = Arch::AArch64;
  Options.Format = BinaryFormat::ELF;
  Options.Image = &Img;
  // The assembly is one program; the carrier's machine is not its.
  Options.WholeProgram = true;
  Options.PortableCarrier = true;
  llvm::raw_string_ostream OS(Result.Source);
  if (!HighCEmitter().emit(Functions, OS, Options))
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "CLI assembly: C emission failed");
  OS.flush();
  return std::move(Result);
}

} // namespace

llvm::Expected<CILRecoveryResult> recoverCILSource(
    llvm::ArrayRef<uint8_t> File,
    const std::vector<std::filesystem::path> &ReferenceDirectories) {
  return recover(File, ReferenceDirectories, nullptr);
}

llvm::Expected<CILRecoveryResult>
recoverCILDocument(llvm::ArrayRef<uint8_t> File,
                   const VMDocumentView<cil::MethodCode> &View) {
  return recover(File, {}, &View);
}

} // namespace neverd

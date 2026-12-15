//===- MicrosoftDecoration.cpp - Types a decorated name states ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Reads the function type of a Microsoft C++ decorated name from the
/// demangler's tree (MicrosoftDecoration.h).
///
//===----------------------------------------------------------------------===//

#include "neverd/types/MicrosoftDecoration.h"

#include "neverd/types/Limits.h"

#include "llvm/Demangle/MicrosoftDemangle.h"
#include "llvm/Demangle/MicrosoftDemangleNodes.h"

#include <string>
#include <string_view>
#include <utility>

namespace neverd::types {
namespace {

namespace ms = llvm::ms_demangle;

std::optional<Builtin> builtinOf(ms::PrimitiveKind Kind) {
  switch (Kind) {
  case ms::PrimitiveKind::Void:
    return Builtin::Void;
  case ms::PrimitiveKind::Bool:
    return Builtin::Bool;
  case ms::PrimitiveKind::Char:
    return Builtin::Char;
  case ms::PrimitiveKind::Schar:
    return Builtin::SChar;
  case ms::PrimitiveKind::Uchar:
    return Builtin::UChar;
  case ms::PrimitiveKind::Char8:
    return Builtin::Char8;
  case ms::PrimitiveKind::Char16:
    return Builtin::Char16;
  case ms::PrimitiveKind::Char32:
    return Builtin::Char32;
  case ms::PrimitiveKind::Short:
    return Builtin::Short;
  case ms::PrimitiveKind::Ushort:
    return Builtin::UShort;
  case ms::PrimitiveKind::Int:
    return Builtin::Int;
  case ms::PrimitiveKind::Uint:
    return Builtin::UInt;
  case ms::PrimitiveKind::Long:
    return Builtin::Long;
  case ms::PrimitiveKind::Ulong:
    return Builtin::ULong;
  case ms::PrimitiveKind::Int64:
    return Builtin::LongLong;
  case ms::PrimitiveKind::Uint64:
    return Builtin::ULongLong;
  case ms::PrimitiveKind::Wchar:
    return Builtin::WChar;
  case ms::PrimitiveKind::Float:
    return Builtin::Float;
  case ms::PrimitiveKind::Double:
    return Builtin::Double;
  case ms::PrimitiveKind::Ldouble:
    return Builtin::LongDouble;
  default:
    // nullptr_t, auto and decltype(auto) are C++'s own.
    return std::nullopt;
  }
}

/// The conventions a FunctionSym states a call by.
std::optional<CallingConvention> conventionOf(ms::CallingConv Convention) {
  switch (Convention) {
  case ms::CallingConv::Cdecl:
    return CallingConvention::Cdecl;
  case ms::CallingConv::Stdcall:
    return CallingConvention::Stdcall;
  case ms::CallingConv::Fastcall:
    return CallingConvention::Fastcall;
  case ms::CallingConv::Thiscall:
    return CallingConvention::Thiscall;
  default:
    return std::nullopt;
  }
}

class Decoder {
public:
  explicit Decoder(unsigned PointerBytes) : PointerBytes(PointerBytes) {}

  TypeExprRef type(const ms::Node *Node, unsigned Depth) const {
    if (!Node || !ms::TypeNode::classof(Node) ||
        Depth > limits::types::kMicrosoftDecorationMaxDepth)
      return nullptr;
    const auto &Type = static_cast<const ms::TypeNode &>(*Node);
    TypeExprRef Out;
    switch (Node->kind()) {
    case ms::NodeKind::PrimitiveType:
      if (const std::optional<Builtin> Builtin = builtinOf(
              static_cast<const ms::PrimitiveTypeNode &>(Type).PrimKind))
        Out = makeBuiltin(*Builtin);
      break;
    case ms::NodeKind::PointerType:
      Out = pointer(static_cast<const ms::PointerTypeNode &>(Type), Depth);
      break;
    case ms::NodeKind::TagType: {
      const auto &Tag = static_cast<const ms::TagTypeNode &>(Type);
      if (!Tag.QualifiedName)
        break;
      const TypeKind Kind = Tag.Tag == ms::TagKind::Union  ? TypeKind::Union
                            : Tag.Tag == ms::TagKind::Enum ? TypeKind::Enum
                                                           : TypeKind::Struct;
      Out = makeNamed(Tag.QualifiedName->toString(ms::OF_NoTagSpecifier), Kind);
      break;
    }
    default:
      break;
    }
    if (!Out)
      return nullptr;
    const bool Const = Type.Quals & ms::Q_Const;
    const bool Volatile = Type.Quals & ms::Q_Volatile;
    return Const || Volatile ? qualified(std::move(Out), Const, Volatile) : Out;
  }

  std::optional<FunctionDef>
  function(const ms::FunctionSignatureNode &Signature, unsigned Depth) const {
    const std::optional<CallingConvention> Convention =
        conventionOf(Signature.CallConvention);
    if (!Convention || !Signature.ReturnType ||
        Depth > limits::types::kMicrosoftDecorationMaxDepth)
      return std::nullopt;
    FunctionDef Function;
    Function.Convention = *Convention;
    Function.Variadic = Signature.IsVariadic;
    Function.Return = type(Signature.ReturnType, Depth + 1);
    if (!Function.Return)
      return std::nullopt;
    const ms::NodeArrayNode *Params = Signature.Params;
    for (size_t I = 0; Params && I < Params->Count; ++I) {
      TypeExprRef Param = type(Params->Nodes[I], Depth + 1);
      if (!Param)
        return std::nullopt;
      // (void) declares no parameter.
      if (Params->Count == 1 && Param->Kind == TypeExprKind::Builtin &&
          Param->TheBuiltin == Builtin::Void)
        break;
      Function.Params.push_back({std::string(), std::move(Param)});
    }
    return Function;
  }

private:
  unsigned PointerBytes;

  TypeExprRef pointer(const ms::PointerTypeNode &Pointer,
                      unsigned Depth) const {
    // A member pointer's word is no address; an authenticated one is not
    // a plain pointer either.
    if (Pointer.ClassParent || Pointer.PointerAuthQualifier ||
        Pointer.Affinity == ms::PointerAffinity::None)
      return nullptr;
    TypeExprRef Pointee;
    if (Pointer.Pointee &&
        ms::FunctionSignatureNode::classof(Pointer.Pointee)) {
      if (std::optional<FunctionDef> Called = function(
              static_cast<const ms::FunctionSignatureNode &>(*Pointer.Pointee),
              Depth + 1))
        Pointee =
            makeFunction(std::make_shared<FunctionDef>(std::move(*Called)));
    } else {
      Pointee = type(Pointer.Pointee, Depth + 1);
    }
    // What it points to only names it: a pointee C cannot write is void.
    if (!Pointee)
      Pointee = makeBuiltin(Builtin::Void);
    return makePointer(std::move(Pointee), PointerBytes,
                       Pointer.Affinity != ms::PointerAffinity::Pointer);
  }
};

/// The class \p Name's function is a member of: every component of its
/// qualified name but the last.
std::string classOf(const ms::QualifiedNameNode &Name) {
  std::string Class;
  for (size_t I = 0; I + 1 < Name.Components->Count; ++I) {
    if (I)
      Class += "::";
    Class += Name.Components->Nodes[I]->toString(ms::OF_NoTagSpecifier);
  }
  return Class;
}

} // namespace

std::optional<FunctionDef> microsoftDecoratedFunction(llvm::StringRef Name,
                                                      unsigned PointerBytes) {
  if (!Name.starts_with("?") || (PointerBytes != 4 && PointerBytes != 8))
    return std::nullopt;
  std::string_view Remaining(Name.data(), Name.size());
  ms::Demangler Demangler;
  const ms::SymbolNode *Symbol = Demangler.parse(Remaining);
  if (Demangler.Error || !Remaining.empty() || !Symbol ||
      Symbol->kind() != ms::NodeKind::FunctionSymbol)
    return std::nullopt;
  const auto &Function = static_cast<const ms::FunctionSymbolNode &>(*Symbol);
  const ms::FunctionSignatureNode *Signature = Function.Signature;
  // A thunk adjusts `this` before it reaches the function its name names.
  if (!Signature || Signature->kind() != ms::NodeKind::FunctionSignature ||
      (Signature->FunctionClass &
       (ms::FC_VirtualThisAdjust | ms::FC_VirtualThisAdjustEx |
        ms::FC_StaticThisAdjust | ms::FC_NoParameterList)))
    return std::nullopt;
  const ms::QualifiedNameNode *Qualified = Function.Name;
  if (!Qualified || !Qualified->Components || !Qualified->Components->Count)
    return std::nullopt;
  // Constructors and destructors return what their convention says, not
  // what their name does.
  const ms::Node *Last =
      Qualified->Components->Nodes[Qualified->Components->Count - 1];
  if (!Last || Last->kind() == ms::NodeKind::StructorIdentifier ||
      Last->kind() == ms::NodeKind::DynamicStructorIdentifier ||
      Last->kind() == ms::NodeKind::VcallThunkIdentifier)
    return std::nullopt;
  const Decoder Decode(PointerBytes);
  std::optional<FunctionDef> Result = Decode.function(*Signature, 0);
  if (!Result)
    return std::nullopt;
  if (Signature->FunctionClass & (ms::FC_Global | ms::FC_Static))
    return Result;
  // A member function takes its object first.  A record it returns comes
  // back through storage the caller passes after `this`, which no C
  // signature of these places.
  if (Qualified->Components->Count < 2 ||
      (Result->Return->Kind == TypeExprKind::Named &&
       Result->Return->NamedKind != TypeKind::Enum))
    return std::nullopt;
  const bool Const = Signature->Quals & ms::Q_Const;
  const bool Volatile = Signature->Quals & ms::Q_Volatile;
  TypeExprRef Object = makeNamed(classOf(*Qualified), TypeKind::Struct);
  if (Const || Volatile)
    Object = qualified(std::move(Object), Const, Volatile);
  Result->Params.insert(
      Result->Params.begin(),
      Parameter{"this", makePointer(std::move(Object), PointerBytes)});
  return Result;
}

} // namespace neverd::types

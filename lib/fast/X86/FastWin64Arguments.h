//===- FastWin64Arguments.h - Windows kernel arguments --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Fixed integer argument positions shared by the Windows declaration
/// generator and the reader used when cross-compiling.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_X86_FASTWIN64ARGUMENTS_H
#define NEVERD_LIB_FAST_X86_FASTWIN64ARGUMENTS_H

#include "neverd/types/LocalTypes.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace neverd {
struct BinaryImage;

namespace fast {

using Win64Arguments = llvm::SmallVector<uint8_t>;

/// Widths at the call boundary. Do not infer an ordinary integer signature
/// for an unresolved type, a floating argument or an indirect result.
inline std::optional<Win64Arguments>
win64IntegerArguments(const types::TypeLibrary &Library,
                      const types::FunctionDef &Function) {
  using types::BuiltinClass;
  using types::CallingConvention;
  using types::TypeExprKind;
  using types::TypeKind;
  if (Function.Variadic || !Function.Return ||
      Function.Convention == CallingConvention::Vectorcall ||
      Function.Convention == CallingConvention::SysV ||
      Function.Convention == CallingConvention::Thiscall)
    return std::nullopt;
  const auto Width = [&](const types::TypeExpr *Type,
                         bool Result) -> std::optional<uint8_t> {
    // A longer chain would have visited a typedef twice.
    for (size_t Steps = 0; Type && Type->Kind == TypeExprKind::Named &&
                           Type->NamedKind == TypeKind::Typedef;
         ++Steps) {
      const types::LocalType *Alias = Library.find(Type->Name);
      if (!Alias || Steps >= Library.size())
        return std::nullopt;
      Type = Alias->Target.get();
    }
    if (!Type)
      return std::nullopt;
    if (Type->Kind == TypeExprKind::Builtin) {
      const auto Class = types::builtinInfo(Type->TheBuiltin).Class;
      if (Result && Class == BuiltinClass::Void)
        return 0;
      if (Class == BuiltinClass::Float || Class == BuiltinClass::Complex)
        return std::nullopt;
    }
    if (!Result && (Type->Kind == TypeExprKind::Array ||
                    Type->Kind == TypeExprKind::Function))
      return 8;
    const auto Size = Library.sizeOf(*Type);
    if (!Size || !*Size)
      return std::nullopt;
    if (*Size == 1 || *Size == 2 || *Size == 4 || *Size == 8)
      return static_cast<uint8_t>(*Size);
    // A larger record is passed by address. As a result it would shift
    // the argument positions by a hidden first parameter.
    if (!Result && (Type->Kind == TypeExprKind::Record ||
                    (Type->Kind == TypeExprKind::Named &&
                     (Type->NamedKind == TypeKind::Struct ||
                      Type->NamedKind == TypeKind::Union))))
      return 8;
    return std::nullopt;
  };
  if (!Width(Function.Return.get(), true))
    return std::nullopt;
  Win64Arguments Bytes;
  for (const types::Parameter &Param : Function.Params) {
    const auto Size = Width(Param.Type.get(), false);
    if (!Size)
      return std::nullopt;
    Bytes.push_back(*Size);
  }
  return Bytes;
}

/// Use the kernel's own declaration, or a native service declared under
/// both spellings in the native headers. Every available declaration must
/// agree, including the other spelling. Neither prefix alone is evidence.
inline std::optional<Win64Arguments>
win64KernelDeclaration(const types::TypeLibrary &Kernel,
                       const types::TypeLibrary &User, llvm::StringRef Name) {
  const auto *Own = Kernel.findPrototype(Name);
  const bool Nt = Name.starts_with("Nt");
  const bool Service = Name.size() > 2 && (Nt || Name.starts_with("Zw"));
  if (!Own && !Service)
    return std::nullopt;
  const auto *Native = User.findPrototype(Name);
  if (!Own && !Native)
    return std::nullopt;
  auto Args = Own ? win64IntegerArguments(Kernel, *Own)
                  : win64IntegerArguments(User, *Native);
  if (!Args || (Own && Native && win64IntegerArguments(User, *Native) != Args))
    return std::nullopt;
  if (Service) {
    const std::string Other =
        std::string(Nt ? "Zw" : "Nt") + Name.drop_front(2).str();
    const auto *Peer = User.findPrototype(Other);
    if ((!Own && !Peer) || (Peer && win64IntegerArguments(User, *Peer) != Args))
      return std::nullopt;
    if (const auto *Definition = Kernel.findPrototype(Other);
        Definition && win64IntegerArguments(Kernel, *Definition) != Args)
      return std::nullopt;
  }
  return Args;
}

/// The kernel declaration for a named definition or import of this image.
std::optional<Win64Arguments>
x64WindowsKernelArguments(const BinaryImage &Image, llvm::StringRef Name);

} // namespace fast
} // namespace neverd

#endif // NEVERD_LIB_FAST_X86_FASTWIN64ARGUMENTS_H

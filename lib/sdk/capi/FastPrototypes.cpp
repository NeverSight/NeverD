//===- FastPrototypes.cpp - What is stated to the fast route --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Reads what a session's debug information and its user declare of its
/// functions, and places it by the calling convention of the image.
///
//===----------------------------------------------------------------------===//

#include "FastPrototypes.h"

#include "DebugPrototypes.h"
#include "LocalTypesDebugContext.h"
#include "SessionImpl.h"

#include "llvm/ADT/DenseMap.h"

#include <optional>
#include <utility>
#include <vector>

using namespace neverd;
using namespace neverd::sdk;

namespace {
/// What the user's declaration of the function at \p Entry states. None if
/// the route cannot be told that, and reads the code.
std::optional<fast::StatedFunction>
declaredPrototype(const Session &S, const LocalTypesDebugContext &Types,
                  va_t Entry) {
  const std::optional<FunctionSym> Function = Types.userDeclaration(Entry);
  if (!Function)
    return std::nullopt;
  std::vector<TypeRef> Parameters;
  for (const auto &[Name, Type] : Function->Params) {
    if (Type)
      Types.completeType(Type);
    Parameters.push_back(Type);
  }
  if (Function->ReturnType)
    Types.completeType(Function->ReturnType);
  return fast::statedFunction(S.Img.Arch, S.Img.abiFormat(),
                              Function->ReturnType, Parameters,
                              Function->IsVariadic);
}
} // namespace

std::shared_ptr<const fast::StatedFunctions>
neverd::sdk::statedFunctions(Session &S) {
  if (!S.FastStated) {
    auto Stated = std::make_shared<FastPrototypes>();
    Stated->DebugInfo = debugInfoPrototypes(S.Img, S.DbgKind, S.Dbg.get());
    Stated->All = Stated->DebugInfo;
    S.FastStated = std::move(Stated);
  }
  FastPrototypes &Known = *S.FastStated;
  std::map<va_t, std::string> Declarations = S.functionDeclarations();
  // What they name is read with the types of the program, which the session
  // keeps from then on.
  if (!Declarations.empty())
    S.decompileDebug();
  if (Declarations == Known.Declarations &&
      (Declarations.empty() || Known.Context == S.LocalTypesContexts))
    return Known.All;
  Known.Declarations = std::move(Declarations);
  Known.Context = S.LocalTypesContexts;
  Known.All = Known.DebugInfo;
  if (Known.Declarations.empty())
    return Known.All;
  auto Both = std::make_shared<fast::StatedFunctions>();
  Both->reserve(Known.DebugInfo->size() + Known.Declarations.size());
  // Keep the sharing of the immutable table. Its first entry for a
  // declaration might itself have an edit and be absent from this copy.
  llvm::DenseMap<const fast::StatedFunction *, va_t> First;
  Known.DebugInfo->forEach([&](va_t Entry, const fast::StatedFunction &F) {
    if (Known.Declarations.count(Entry))
      return;
    const auto [At, New] = First.try_emplace(&F, Entry);
    if (New || !Both->share(Entry, At->second))
      Both->add(Entry, F);
  });
  if (S.LocalTypesDbg)
    for (const auto &[Entry, Text] : Known.Declarations)
      if (auto Stated = declaredPrototype(S, *S.LocalTypesDbg, Entry))
        Both->add(Entry, std::move(*Stated));
  Known.All = std::move(Both);
  return Known.All;
}

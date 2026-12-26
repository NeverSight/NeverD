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

#include "LocalTypesDebugContext.h"
#include "SessionImpl.h"

#include "neverd/debug/PDBLoader.h"
#include "neverd/debug/ProcedureSignature.h"

#include <optional>
#include <utility>
#include <vector>

using namespace neverd;
using namespace neverd::sdk;

namespace {
/// What the debug information states of the session's functions.
std::shared_ptr<const fast::StatedFunctions>
debugInfoPrototypes(const Session &S) {
  auto Table = std::make_shared<fast::StatedFunctions>();
  if (S.DbgKind != DebugInfoKind::PDB || !S.Dbg || S.Img.Arch != Arch::X64 ||
      S.Img.abiFormat() != BinaryFormat::COFF)
    return Table;
  const ProcedureSignatures Signatures =
      static_cast<const PDBDebugContext &>(*S.Dbg).procedureSignatures();
  std::vector<std::optional<fast::StatedFunction>> Placed(
      Signatures.Distinct.size());
  for (size_t I = 0; I < Placed.size(); ++I) {
    const ProcedureSignature &Signature = Signatures.Distinct[I];
    // Of the conventions a source can name, only a vector one places
    // arguments otherwise here, and that has no name in the context.
    if (Signature.Convention == DebugCallConv::Unknown)
      continue;
    const CallSignature Call = microsoftCallSignature(Signature);
    Placed[I] = fast::statedFunction(S.Img.Arch, S.Img.abiFormat(), Call.Result,
                                     Call.Parameters, Signature.Variadic);
  }
  const auto &Procedures = Signatures.Procedures;
  Table->reserve(Procedures.size());
  for (size_t I = 0; I < Procedures.size();) {
    // One entry has the signature of each procedure the linker found alike.
    const va_t Entry = Procedures[I].first;
    std::optional<fast::StatedFunction> Function;
    for (; I < Procedures.size() && Procedures[I].first == Entry; ++I)
      if (const auto &One = Placed[Procedures[I].second])
        Function =
            Function ? fast::statedOfBoth(std::move(*Function), *One) : *One;
    if (Function)
      Table->add(Entry, std::move(*Function));
  }
  return Table;
}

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
    Stated->DebugInfo = debugInfoPrototypes(S);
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
  Known.DebugInfo->forEach([&](va_t Entry, const fast::StatedFunction &F) {
    if (!Known.Declarations.count(Entry))
      Both->add(Entry, F);
  });
  if (S.LocalTypesDbg)
    for (const auto &[Entry, Text] : Known.Declarations)
      if (auto Stated = declaredPrototype(S, *S.LocalTypesDbg, Entry))
        Both->add(Entry, std::move(*Stated));
  Known.All = std::move(Both);
  return Known.All;
}

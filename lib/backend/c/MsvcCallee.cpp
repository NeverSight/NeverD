//===- MsvcCallee.cpp - What a decorated member name states ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/backend/c/MsvcCallee.h"

#include "llvm/Demangle/MicrosoftDemangle.h"
#include "llvm/Demangle/MicrosoftDemangleNodes.h"

#include <string_view>

namespace neverd {

std::optional<unsigned> msvcMemberArgCount(llvm::StringRef Symbol) {
  namespace ms = llvm::ms_demangle;
  if (!Symbol.starts_with("?"))
    return std::nullopt;
  std::string_view Remaining(Symbol.data(), Symbol.size());
  ms::Demangler Demangler;
  const ms::SymbolNode *Node = Demangler.parse(Remaining);
  if (Demangler.Error || !Remaining.empty() || !Node ||
      Node->kind() != ms::NodeKind::FunctionSymbol)
    return std::nullopt;
  const ms::FunctionSignatureNode *Signature =
      static_cast<const ms::FunctionSymbolNode *>(Node)->Signature;
  if (!Signature || Signature->IsVariadic ||
      (Signature->FunctionClass & (ms::FC_Global | ms::FC_Static)))
    return std::nullopt;
  return static_cast<unsigned>(
      (Signature->Params ? Signature->Params->Count : 0) + 1);
}

} // namespace neverd

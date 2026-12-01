//===- NeverDCAPIFast.cpp - Fast decompile C API --------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Adapts the fast decompile route to a loaded session.
//===----------------------------------------------------------------------===//

#include "neverd/sdk/NeverDCAPIFast.h"

#include "SessionImpl.h"

#include "neverd/fast/FastDecompile.h"

#include "llvm/Support/Error.h"
#include "llvm/Support/raw_ostream.h"

#include <exception>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;
using namespace neverd::sdk;

const char *neverd_fast_decompile(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  S->clearError();
  if (!S->Loaded) {
    S->setError("no binary loaded");
    return nullptr;
  }
  try {
    if (const std::optional<std::string> Why =
            fast::fastDecompileRefusal(S->Img)) {
      S->setError(*Why);
      return nullptr;
    }
    // The entries are the session's discovered functions, as a caller of
    // neverd_session_discover_functions() lists them.
    if (neverd_session_discover_functions(Sess) < 0)
      return nullptr;
    S->clearError();
    std::vector<std::pair<va_t, std::string>> Functions;
    Functions.reserve(S->Functions.size());
    for (const FuncInfo &Function : S->Functions)
      Functions.emplace_back(Function.Entry, Function.Name);
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    if (llvm::Error Failure = fast::fastDecompile(S->Img, Functions, OS)) {
      S->setError(llvm::toString(std::move(Failure)));
      return nullptr;
    }
    return dupStr(Text);
  } catch (const std::exception &E) {
    S->setError(std::string("fast decompile failed: ") + E.what());
    return nullptr;
  }
}

//===- NeverDCAPIInstructionHelp.cpp - Instruction reference C ABI --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Adapt the shared instruction reference without changing a loaded session.
//===----------------------------------------------------------------------===//

#include "neverd/sdk/NeverDCAPIInstructionHelp.h"

#include "InstructionHelp.h"
#include "SessionImpl.h"

#include <exception>
#include <string>
#include <utility>

namespace {

/// The architecture a query is about: the one named, else the loaded binary's.
/// Empty, with the reason set on \p Session, when neither exists.
std::string queriedArchitecture(neverd::sdk::Session &Session,
                                const char *Architecture) {
  if (Architecture && *Architecture)
    return Architecture;
  if (!Session.Loaded) {
    Session.setError("instruction help needs an architecture: name one or "
                     "load a binary first");
    return {};
  }
  return getArchName(Session.Img.Arch);
}

char *own(neverd::sdk::Session &Session, llvm::json::Object Reply) {
  char *Result = neverd::sdk::dupStr(
      neverd::sdk::jsonToString(llvm::json::Value(std::move(Reply))));
  if (!Result)
    Session.setError("instruction help allocation failed");
  return Result;
}

} // namespace

extern "C" const char *neverd_instruction_help_json(neverd_session_t Sess,
                                                    const char *Architecture,
                                                    const char *Mnemonic,
                                                    const char *Language) {
  auto *Session = neverd::sdk::toSession(Sess);
  if (!Session)
    return nullptr;
  Session->clearError();
  try {
    if (!Mnemonic || !*Mnemonic) {
      Session->setError("instruction help needs a mnemonic");
      return nullptr;
    }
    const std::string Arch = queriedArchitecture(*Session, Architecture);
    if (Arch.empty())
      return nullptr;
    return own(*Session, neverd::sdk::instruction_help::lookup(
                             Arch, Mnemonic, Language ? Language : ""));
  } catch (const std::exception &Error) {
    Session->setError(std::string("instruction help failed: ") + Error.what());
  } catch (...) {
    Session->setError("instruction help failed with an unexpected exception");
  }
  return nullptr;
}

extern "C" const char *neverd_instruction_help_list_json(
    neverd_session_t Sess, const char *Architecture, const char *Language) {
  auto *Session = neverd::sdk::toSession(Sess);
  if (!Session)
    return nullptr;
  Session->clearError();
  try {
    const std::string Arch = queriedArchitecture(*Session, Architecture);
    if (Arch.empty())
      return nullptr;
    return own(*Session, neverd::sdk::instruction_help::list(
                             Arch, Language ? Language : ""));
  } catch (const std::exception &Error) {
    Session->setError(std::string("instruction help failed: ") + Error.what());
  } catch (...) {
    Session->setError("instruction help failed with an unexpected exception");
  }
  return nullptr;
}

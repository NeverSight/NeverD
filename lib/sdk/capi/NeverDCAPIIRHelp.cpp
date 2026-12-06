//===- NeverDCAPIIRHelp.cpp - LowIR and MedIR reference C ABI -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Adapt the shared IR reference without changing a loaded session.
//===----------------------------------------------------------------------===//

#include "neverd/sdk/NeverDCAPIIRHelp.h"

#include "IRHelp.h"
#include "SessionImpl.h"

#include <exception>
#include <string>
#include <utility>

namespace {

char *own(neverd::sdk::Session &Session, llvm::json::Object Reply) {
  char *Result = neverd::sdk::dupStr(
      neverd::sdk::jsonToString(llvm::json::Value(std::move(Reply))));
  if (!Result)
    Session.setError("IR help allocation failed");
  return Result;
}

} // namespace

extern "C" const char *neverd_ir_help_json(neverd_session_t Sess,
                                           const char *Name,
                                           const char *Language) {
  auto *Session = neverd::sdk::toSession(Sess);
  if (!Session)
    return nullptr;
  Session->clearError();
  try {
    if (!Name || !*Name) {
      Session->setError("IR help needs an operation or a topic name");
      return nullptr;
    }
    return own(*Session,
               neverd::sdk::ir_help::lookup(Name, Language ? Language : ""));
  } catch (const std::exception &Error) {
    Session->setError(std::string("IR help failed: ") + Error.what());
  } catch (...) {
    Session->setError("IR help failed with an unexpected exception");
  }
  return nullptr;
}

extern "C" const char *neverd_ir_help_list_json(neverd_session_t Sess,
                                                const char *Language) {
  auto *Session = neverd::sdk::toSession(Sess);
  if (!Session)
    return nullptr;
  Session->clearError();
  try {
    return own(*Session, neverd::sdk::ir_help::list(Language ? Language : ""));
  } catch (const std::exception &Error) {
    Session->setError(std::string("IR help failed: ") + Error.what());
  } catch (...) {
    Session->setError("IR help failed with an unexpected exception");
  }
  return nullptr;
}

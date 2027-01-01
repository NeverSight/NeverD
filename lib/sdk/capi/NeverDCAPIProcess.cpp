//===- NeverDCAPIProcess.cpp - Guest process C ABI -----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "neverd/sdk/NeverDCAPIProcess.h"

#include "ProcessReportStream.h"
#include "SessionImpl.h"

#include "neverd/emulation/ProcessReportFields.h"
#ifdef NEVERD_ENABLE_CPU_EMULATION
#include "neverd/emulation/ProcessReport.h"
#endif
#include "neverd/loader/ELF/ELFLoader.h"

#include "llvm/Support/JSON.h"
#include "llvm/Support/raw_ostream.h"

#include <exception>
#include <filesystem>
#include <string>

using namespace neverd;
using namespace neverd::sdk;

bool neverd::sdk::withProcessReport(
    neverd_session_t Sess, const char *Path, const char *Profile,
    const char *OptionsJSON,
    llvm::function_ref<void(const ProcessReportView &)> Publish) {
  namespace field = emulation::process_report;
  auto *S = toSession(Sess);
  if (!S)
    return false;
  S->clearError();
  try {
    if (!Path || !*Path) {
      S->setError(field::PathRequired);
      return false;
    }
    if (!Profile || !*Profile) {
      S->setError(field::ProfileRequired);
      return false;
    }
#ifdef NEVERD_ENABLE_CPU_EMULATION
    auto Guest = emulation::parseProcessProfile(Profile);
    if (!Guest) {
      S->setError(llvm::toString(Guest.takeError()));
      return false;
    }
    emulation::ProcessOptions Options;
    if (OptionsJSON) {
      size_t Length = 0;
      while (Length <= field::JSONLimit && OptionsJSON[Length])
        ++Length;
      if (Length > field::JSONLimit) {
        S->setError(field::TooLarge);
        return false;
      }
      auto Parsed = emulation::processOptionsFromJSON(
          llvm::StringRef(OptionsJSON, Length), *Guest);
      if (!Parsed) {
        S->setError(llvm::toString(Parsed.takeError()));
        return false;
      }
      Options = std::move(*Parsed);
    }
    auto Result = emulation::emulateProcess(std::filesystem::u8path(Path),
                                            *Guest, Options);
    if (!Result) {
      S->setError(llvm::toString(Result.takeError()));
      return false;
    }
    // Let the publisher discard its temporary file before translating a
    // serialization exception at the session boundary.
    std::exception_ptr Failure;
    auto Write = [&](llvm::raw_ostream &Out) {
      try {
        emulation::writeProcessResultJSON(Out, *Result);
        return true;
      } catch (...) {
        Failure = std::current_exception();
        return false;
      }
    };
    Publish({Result->Stop, Result->ExitStatus, Write});
    if (Failure)
      std::rethrow_exception(Failure);
    return true;
#else
    S->setError(field::Disabled);
    return false;
#endif
  } catch (const std::exception &Error) {
    S->setError(std::string(field::RunFailed) + Error.what());
  } catch (...) {
    S->setError(field::UnexpectedException);
  }
  return false;
}

extern "C" const char *neverd_emulate_process_json(neverd_session_t Sess,
                                                   const char *Path,
                                                   const char *Profile,
                                                   const char *OptionsJSON) {
  const char *Report = nullptr;
  auto Save = [&](const ProcessReportView &View) {
    std::string Text;
    llvm::raw_string_ostream Out(Text);
    if (!View.WriteJSON(Out))
      return;
    Report = dupStr(Text);
    if (!Report)
      toSession(Sess)->setError(emulation::process_report::AllocationFailed);
  };
  withProcessReport(Sess, Path, Profile, OptionsJSON, Save);
  return Report;
}

extern "C" const char *neverd_elf_dependencies_json(neverd_session_t Sess,
                                                    const char *Path) {
  namespace field = emulation::process_report;
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  S->clearError();
  try {
    if (!Path || !*Path) {
      S->setError(field::PathRequired);
      return nullptr;
    }
    ELFLoader Loader;
    auto Image = Loader.load(std::filesystem::path(
        std::u8string(reinterpret_cast<const char8_t *>(Path))));
    if (!Image) {
      S->setError(std::string(field::DependencyFailed) +
                  llvm::toString(Image.takeError()));
      return nullptr;
    }
    // The names are what the guest's interpreter will open, byte for byte;
    // one JSON cannot carry is refused rather than altered.
    const std::string Interpreter =
        Image->ELFMetadata ? Image->ELFMetadata->Interpreter : std::string();
    llvm::json::Array Needed;
    for (const auto &Name : Image->DynInfo.NeededLibs) {
      if (!llvm::json::isUTF8(Name)) {
        S->setError(field::DependencyNames);
        return nullptr;
      }
      Needed.push_back(Name);
    }
    if (!llvm::json::isUTF8(Interpreter)) {
      S->setError(field::DependencyNames);
      return nullptr;
    }
    llvm::json::Object Report;
    Report[field::Architecture] = getArchName(Image->Arch);
    Report[field::Interpreter] = Interpreter.empty()
                                     ? llvm::json::Value(nullptr)
                                     : llvm::json::Value(Interpreter);
    Report[field::Needed] = std::move(Needed);
    std::string Text;
    llvm::raw_string_ostream(Text) << llvm::json::Value(std::move(Report));
    char *Out = dupStr(Text);
    if (!Out)
      S->setError(field::AllocationFailed);
    return Out;
  } catch (const std::exception &Error) {
    S->setError(std::string(field::DependencyFailed) + Error.what());
  } catch (...) {
    S->setError(field::UnexpectedException);
  }
  return nullptr;
}

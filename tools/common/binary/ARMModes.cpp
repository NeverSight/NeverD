//===- ARMModes.cpp - ARM and Thumb modes as an agent reads them ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The asserted function modes of a load choice, and the engine's failures
/// for want of a mode in an agent's words.
///
//===----------------------------------------------------------------------===//

#include "ARMModes.h"

#include "Tools.h"

#include "neverd/loader/ARM/ARMModeCLIStrings.h"

#include <cctype>
#include <string>
#include <string_view>

namespace neverd::binary_tools::arm_modes {
namespace {
/// Who supplies a missing mode, and what an agent does meanwhile.
std::string remedy(bool CanAssume) {
  const std::string Entry = "0xADDRESS:";
  const std::string Person =
      "The person who loaded the image can assert a function's mode, under "
      "ARM/Thumb function modes, as " +
      Entry + arm_mode_cli::ARM + " or " + Entry + arm_mode_cli::Thumb + ".";
  if (CanAssume)
    return "Read the bytes at the function's entry. Where they are plainly "
           "ARM or Thumb code, " +
           std::string(AssumeOperation) +
           " decodes the function that way for this session; name each mode "
           "you assume in your answer. " +
           Person;
  return Person + " Until then read the bytes, and say in your answer which "
                  "function and mode you infer.";
}
} // namespace

Json asserted(const Json &Metadata) {
  const auto &Modes =
      member(member(Metadata, "load_options"), "arm_function_modes");
  return Modes.is_object() && !Modes.empty() ? Modes : Json(nullptr);
}

void rewordUnknownMode(Json &Response, const std::function<bool()> &ARMImage,
                       const std::function<bool()> &CanAssume) {
  if (!Response.is_object())
    return;
  const auto Error = Response.find("error");
  if (Error == Response.end() || !Error->is_object())
    return;
  const auto &Given = member(*Error, "message");
  if (!Given.is_string())
    return;
  std::string Said = Given.get<std::string>();
  // A function without a mode: the engine names the function, then the
  // option of its command line that asserts one.
  const auto Option = Said.find(std::string("--") + arm_mode_cli::Option);
  std::string Function;
  if (Option != std::string::npos) {
    const auto Clause = Said.rfind(';', Option);
    Said.erase(Clause == std::string::npos ? Option : Clause);
    if (const auto At = Said.rfind("0x"); At != std::string::npos)
      Function = entryKey(Said.substr(
          At, Said.find_first_not_of("0123456789abcdefABCDEFx", At) - At));
  } else if (Said.find(UndecodedModeText) == std::string::npos || !ARMImage()) {
    return;
  }
  while (!Said.empty() && (Said.back() == ' ' || Said.back() == '\n'))
    Said.pop_back();
  (*Error)["code"] = UnknownModeCode;
  // Only a function the engine names is one to assume a mode for. Bytes at
  // an address can as well be a literal pool or the inside of a function.
  if (!Function.empty())
    (*Error)["function"] = Function;
  (*Error)["message"] =
      Said + ". " + remedy(!Function.empty() && CanAssume && CanAssume());
}

std::string entryKey(const std::string &Text) {
  if (Text.size() < 3 || Text.size() > 18 || Text[0] != '0' ||
      (Text[1] != 'x' && Text[1] != 'X'))
    return {};
  std::string Digits;
  for (std::size_t At = 2; At < Text.size(); ++At) {
    const char C =
        static_cast<char>(std::tolower(static_cast<unsigned char>(Text[At])));
    if (!std::isxdigit(static_cast<unsigned char>(C)))
      return {};
    if (!Digits.empty() || C != '0')
      Digits.push_back(C);
  }
  if (Digits.empty())
    Digits = "0";
  return Digits.size() > 8 ? std::string() : "0x" + Digits;
}

} // namespace neverd::binary_tools::arm_modes

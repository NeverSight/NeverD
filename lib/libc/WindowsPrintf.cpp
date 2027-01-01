//===- WindowsPrintf.cpp - Windows CRT argument types --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Parse the integer and pointer subset of Microsoft CRT output formats.
///
//===----------------------------------------------------------------------===//

#include "neverd/libc/WindowsPrintf.h"

#include "neverd/Limits.h"
#include "neverd/libc/LibCNames.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"

#include <cstdint>

namespace neverd::libc {

const LibCVariadicForward *windowsPrintfRoutine(std::string_view Name) {
  static constexpr std::string_view Names[] = {
      "printf",   "fprintf",   "sprintf",    "snprintf",  "wprintf",
      "fwprintf", "_snprintf", "_snwprintf", "_scprintf", "_scwprintf"};
  return llvm::is_contained(Names, Name)
             ? libcFormatRoutine(Name, LibCVariant::Windows)
             : nullptr;
}

std::optional<std::vector<WindowsPrintfArgument>>
windowsPrintfArguments(std::string_view Text, bool Wide) {
  return windowsPrintfArguments(Text, Wide, sizeof(uint64_t));
}

std::optional<std::vector<WindowsPrintfArgument>>
windowsPrintfArguments(std::string_view Text, bool Wide,
                       unsigned PointerBytes) {
  if (PointerBytes != sizeof(uint32_t) && PointerBytes != sizeof(uint64_t))
    return std::nullopt;
  llvm::StringRef Format(Text);
  if (Format.contains('\0'))
    return std::nullopt;
  std::vector<WindowsPrintfArgument> Args;
  const auto Add = [&](std::string_view Type, unsigned Bytes) {
    if (Args.size() >= limits::kMaxBoundSourceCallArgs)
      return false;
    Args.push_back({Type, Bytes});
    return true;
  };
  const auto Field = [&] {
    if (Format.consume_front("*"))
      return Add("int32_t", 4);
    if (Format.empty() || !llvm::isDigit(Format.front()))
      return true;
    uint32_t Value;
    return !Format.consumeInteger(10, Value) && Value <= INT32_MAX;
  };
  // Both Microsoft CRTs keep long at 32 bits, accept I32/I64 and
  // select the default width of %s from the formatter itself.
  while (!Format.empty()) {
    const size_t At = Format.find('%');
    if (At == llvm::StringRef::npos)
      break;
    Format = Format.drop_front(At + 1);
    if (Format.consume_front("%"))
      continue;
    Format = Format.ltrim("-+ #0");
    if (!Field())
      return std::nullopt;
    const bool Precision = Format.consume_front(".");
    if (Precision && !Field())
      return std::nullopt;
    llvm::StringRef Length;
    for (llvm::StringRef Prefix :
         {"hh", "ll", "I32", "I64", "h", "l", "I", "j", "z", "t", "w"})
      if (Format.consume_front(Prefix)) {
        Length = Prefix;
        break;
      }
    if (Format.empty())
      return std::nullopt;
    const char Conversion = Format.front();
    Format = Format.drop_front();
    if (llvm::StringRef("diouxX").contains(Conversion)) {
      if (Length == "w")
        return std::nullopt;
      const bool PointerSized = Length == "I" || Length == "z" || Length == "t";
      const bool TwoWords = Length == "ll" || Length == "I64" ||
                            Length == "j" ||
                            (PointerSized && PointerBytes == sizeof(uint64_t));
      // Both signed and unsigned shorts and bytes promote to int.
      const bool Signed = Conversion == 'd' || Conversion == 'i' ||
                          Length == "h" || Length == "hh";
      if (!Add(TwoWords ? (Signed ? "int64_t" : "uint64_t")
                        : (Signed ? "int32_t" : "uint32_t"),
               TwoWords ? 8 : 4))
        return std::nullopt;
    } else if (Conversion == 'p') {
      if (!Length.empty() || !Add("void *", PointerBytes))
        return std::nullopt;
    } else if (llvm::StringRef("csCS").contains(Conversion)) {
      if (!Length.empty() && Length != "h" && Length != "l" && Length != "w")
        return std::nullopt;
      if (Conversion == 'c' || Conversion == 'C') {
        if (Precision || !Add("int32_t", 4))
          return std::nullopt;
      } else {
        const bool WideString =
            Length.empty() ? (Conversion == 's') == Wide : Length != "h";
        if (!Add(WideString ? "const wchar_t *" : "const char *", PointerBytes))
          return std::nullopt;
      }
    } else {
      // %n writes through a pointer; floating values need a separate
      // bit-transport contract. Neither is an integer conversion.
      return std::nullopt;
    }
  }
  return Args;
}

} // namespace neverd::libc

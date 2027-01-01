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
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ReadOnlyBytes.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/ConvertUTF.h"

#include <algorithm>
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

/// The complete format, not the escaped and possibly shortened preview.
std::optional<strings::FoundString>
windowsFormatText(const BinaryImage &Image, va_t Addr,
                  const libc::LibCVariadicForward &Routine, bool CodeOnly) {
  const Section *Sec = Image.getSectionFor(Addr);
  if (!Routine.FixedCount || !Sec || (CodeOnly && !Sec->isExecutable()) ||
      Sec->isWritable())
    return std::nullopt;
  const uint64_t Offset = Addr - Sec->VA;
  if (Offset >= Sec->FileSz || Offset >= Sec->Size)
    return std::nullopt;
  const size_t Window = std::min<uint64_t>(
      std::min(Sec->Size, Sec->FileSz) - Offset, limits::kMaxStringScanLen);
  const auto *Bytes = Image.readVA(Addr, Window);
  if (!Bytes)
    return std::nullopt;

  // This is a typed read, not string discovery. Even L"%d" is a complete
  // format, though it has too few letters for the wide-text heuristic.
  const auto Type = libc::forwardFixedType(Routine, Routine.FixedCount - 1,
                                           libc::LibCVariant::Windows);
  const bool Wide = Type == "const wchar_t *";
  if (!Wide && Type != "const char *")
    return std::nullopt;
  const unsigned Unit = Wide ? 2 : 1;
  size_t Length = 0;
  while (Length + Unit <= Window &&
         (Bytes[Length] || (Wide && Bytes[Length + 1])))
    Length += Unit;
  if (!Length || Length + Unit > Window)
    return std::nullopt;
  // Check exactly the text and terminator, not unrelated fixups later in
  // the scan window. A code section proves storage, not literal identity.
  const auto Storage =
      Sec->isExecutable() ? readImmutableCodeBytes(Image, Addr, Length + Unit)
                          : readImmutableImageBytes(Image, Addr, Length + Unit);
  if (!Storage)
    return std::nullopt;
  strings::FoundString Text;
  Text.Kind = Wide ? strings::Encoding::UTF16LE : strings::Encoding::UTF8;
  Text.Bytes = Length;
  bool Valid = true;
  strings::decode(llvm::ArrayRef(*Storage).take_front(Length), Text.Kind,
                  [&](const strings::DecodedCharacter &C) {
                    const auto Code = C.Code[0];
                    if (!C.Codes ||
                        (!strings::isShownCharacter(Code) && Code != '\t' &&
                         Code != '\n' && Code != '\r')) {
                      Valid = false;
                      return;
                    }
                    char Buffer[UNI_MAX_UTF8_BYTES_PER_CODE_POINT];
                    char *End = Buffer;
                    llvm::ConvertCodePointToUTF8(Code, End);
                    Text.Text.append(Buffer, End);
                    ++Text.Chars;
                  });
  if (!Valid)
    return std::nullopt;
  return Text;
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
  const auto Add = [&](std::string_view Type, unsigned Bytes,
                       bool IsLong = false) {
    if (Args.size() >= limits::kMaxBoundSourceCallArgs)
      return false;
    Args.push_back({Type, Bytes, IsLong});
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
               TwoWords ? 8 : 4, Length == "l"))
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

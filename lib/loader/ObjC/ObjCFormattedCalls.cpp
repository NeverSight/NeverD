#include "neverd/loader/ObjC/ObjCFormattedCalls.h"

#include "neverd/Limits.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/Limits.h"
#include "neverd/loader/ObjC/ObjCConstantStrings.h"
#include "neverd/loader/ObjC/ObjCSourceDeclarations.h"
#include "neverd/loader/ReadOnlyBytes.h"

#include <algorithm>
#include <map>

namespace neverd {
namespace {
std::optional<std::vector<uint16_t>>
readImmutableCFormat(const BinaryImage &Image, va_t Address) {
  uint32_t Units = 0;
  for (; Units <= ::neverd::limits::loader::kObjCFormattedCallsMaxUnits;
       ++Units) {
    if (Address > InvalidVA - Units)
      return std::nullopt;
    const auto *Byte = Image.readVA(Address + Units, 1);
    if (!Byte)
      return std::nullopt;
    if (!*Byte)
      break;
  }
  if (Units > ::neverd::limits::loader::kObjCFormattedCallsMaxUnits)
    return std::nullopt;
  auto Bytes = readImmutableImageBytes(Image, Address, Units + 1);
  if (!Bytes || Bytes->size() != Units + 1 || Bytes->back())
    return std::nullopt;
  std::vector<uint16_t> Result;
  Result.reserve(Units);
  for (uint32_t I = 0; I < Units; ++I)
    Result.push_back((*Bytes)[I]);
  return Result;
}

std::optional<SourceCallTypeHint>
bindFormatArguments(const BinaryImage &Image, SourceCallTypeHint Result,
                    unsigned FormatParameter, va_t FormatAddress,
                    SourceCallTypeHint::FormatSyntax Syntax,
                    llvm::ArrayRef<uint16_t> Format) {
  auto Arguments = objcFormatArgumentTypes(Format, Syntax);
  if (!Arguments || FormatParameter >= Result.Signature.Parameters.size() ||
      !Result.Signature.Parameters[FormatParameter].Type ||
      Result.Signature.Parameters[FormatParameter].Type->Kind !=
          NdTypeKind::Ptr ||
      Result.Signature.Parameters.size() + Arguments->size() >
          ::neverd::limits::loader::
              kObjCFormattedCallsBindFormatArgumentsResultSignatureParametersSizeArgumentsSizeLimit)
    return std::nullopt;
  const auto Fixed = unsigned(Result.Signature.Parameters.size());
  Result.Format = SourceCallTypeHint::FormatArguments{Fixed, FormatParameter,
                                                      FormatAddress, Syntax};
  for (const auto &Type : *Arguments)
    Result.Signature.Parameters.push_back({"format_arg", Type});
  std::string Diagnostic;
  if (!assignDarwinVariadicSourceABI(Result.Signature, Fixed, Image.Arch,
                                     Diagnostic))
    return std::nullopt;
  return Result;
}

// Predicate substitutions are tokens outside quoted literals. Extract only
// the proven conversion tokens, then share the promoted scalar type rules
// with NSString. The original string still goes to the framework parser.
std::optional<std::vector<uint16_t>>
predicateConversions(llvm::ArrayRef<uint16_t> Format) {
  std::vector<uint16_t> Result;
  uint16_t Quote = 0;
  for (size_t I = 0; I < Format.size(); ++I) {
    const auto C = Format[I];
    // Escape sequences can affect token boundaries; they need their own
    // lexical contract before their argument consumption can be inferred.
    if (C == '\\')
      return std::nullopt;
    if (Quote) {
      if (C == Quote)
        Quote = 0;
      continue;
    }
    if (C == '\'' || C == '"') {
      Quote = C;
      continue;
    }
    if (C != '%')
      continue;
    Result.push_back('%');
    if (++I == Format.size())
      return std::nullopt;
    if (Format[I] == 'K' || Format[I] == '@') {
      Result.push_back('@');
      continue;
    }
    // Width, precision, positional, and string-storage modifiers are not
    // established by this predicate contract. No guessed argument slots.
    if (Format[I] < 128 &&
        llvm::StringRef("hlqjzt").contains(char(Format[I]))) {
      const auto Length = Format[I];
      Result.push_back(Length);
      if (++I == Format.size())
        return std::nullopt;
      if ((Length == 'h' || Length == 'l') && Format[I] == Length) {
        Result.push_back(Length);
        if (++I == Format.size())
          return std::nullopt;
      }
    }
    if (Format[I] >= 128 ||
        !llvm::StringRef("diouxXaAeEfFgG").contains(char(Format[I])))
      return std::nullopt;
    Result.push_back(Format[I]);
  }
  return Quote ? std::nullopt : std::optional(std::move(Result));
}
} // namespace

// lib/vsprintf.c:vsscanf. Only the carriers are needed here. The width
// and qualifier never turn a destination pointer into multiple arguments.
static std::optional<std::vector<TypeRef>>
linuxScanArguments(llvm::ArrayRef<uint16_t> Format) {
  unsigned Count = 0;
  size_t I = 0;
  auto Peek = [&] { return I < Format.size() ? Format[I] : 0; };
  while (I < Format.size()) {
    if (Format[I++] != '%')
      continue;
    if (Peek() == '%') {
      ++I;
      continue;
    }
    const bool Suppressed = Peek() == '*';
    I += Suppressed;
    const size_t WidthStart = I;
    unsigned Width = 0;
    while (Peek() >= '0' && Peek() <= '9') {
      Width = 10 * Width + (Format[I++] - '0');
      if (Width > INT16_MAX)
        return std::nullopt;
    }
    if (I != WidthStart && !Width)
      return std::nullopt;
    const auto Length = Peek();
    const bool Qualified =
        Length == 'h' || Length == 'l' || Length == 'L' || Length == 'z';
    if (Qualified) {
      ++I;
      if ((Length == 'h' || Length == 'l') && Peek() == Length)
        ++I;
    }
    const auto Conversion = Peek();
    if (!Conversion || Conversion > 127)
      return std::nullopt;
    ++I;
    if (Conversion == '[') {
      // Linux requires an explicit field width and a nonempty set.
      if (!Width || Qualified || Suppressed)
        return std::nullopt;
      I += Peek() == '^';
      const size_t Begin = I;
      while (Peek() && Peek() != ']')
        ++I;
      if (I == Begin || !Peek())
        return std::nullopt;
      ++I;
    } else if (!llvm::StringRef("diouxX").contains(char(Conversion)) &&
               (Qualified ||
                !llvm::StringRef("scn").contains(char(Conversion)))) {
      return std::nullopt;
    }
    if (!Suppressed && ++Count > limits::kMaxBoundSourceCallArgs)
      return std::nullopt;
  }
  return std::vector<TypeRef>(Count, NdType::makePtr(NdType::makeVoid()));
}

namespace {

enum class FormatDialect { Default, Win64, LinuxPrint, LinuxScan };

std::optional<std::vector<TypeRef>>
formatArgumentTypes(llvm::ArrayRef<uint16_t> Format,
                    SourceCallTypeHint::FormatSyntax Syntax,
                    FormatDialect Dialect = FormatDialect::Default,
                    unsigned LinuxWordBytes = 0) {
  if (Format.size() >
          ::neverd::limits::loader::
              kObjCFormattedCallsObjcFormatArgumentTypesFormatSizeLimit ||
      llvm::is_contained(Format, uint16_t(0)))
    return std::nullopt;
  if (Dialect == FormatDialect::LinuxScan)
    return linuxScanArguments(Format);
  const bool Win64 = Dialect == FormatDialect::Win64;
  if (Syntax == SourceCallTypeHint::FormatSyntax::Predicate) {
    auto Tokens = predicateConversions(Format);
    return Tokens ? objcFormatArgumentTypes(*Tokens) : std::nullopt;
  }
  const bool Printf = Syntax == SourceCallTypeHint::FormatSyntax::Printf;
  if (!Printf && Syntax != SourceCallTypeHint::FormatSyntax::NSString)
    return std::nullopt;
  size_t Cursor = 0;
  unsigned Sequential = 0;
  bool Positional = false, Unnumbered = false;
  std::map<unsigned, TypeRef> Types;
  auto Peek = [&]() { return Cursor < Format.size() ? Format[Cursor] : 0; };
  auto Digit = [&]() { return Peek() >= '0' && Peek() <= '9'; };
  auto Position = [&]() -> std::optional<unsigned> {
    const auto Start = Cursor;
    unsigned N = 0;
    while (Digit()) {
      N = std::min(
          ::neverd::limits::loader::
              kObjCFormattedCallsObjcFormatArgumentTypesPositionNMinArgument1,
          N * 10 + (Format[Cursor++] - '0'));
    }
    if (Peek() != '$') {
      Cursor = Start;
      return 0;
    }
    ++Cursor;
    if (Dialect != FormatDialect::Default || !N ||
        N > limits::kMaxBoundSourceCallArgs)
      return std::nullopt;
    return N;
  };
  auto Argument = [&](unsigned Position, TypeRef Type) {
    Positional |= Position != 0;
    Unnumbered |= Position == 0;
    if (Positional && Unnumbered)
      return false;
    if (!Position)
      Position = ++Sequential;
    if (Position > limits::kMaxBoundSourceCallArgs)
      return false;
    auto [It, Added] = Types.emplace(Position, Type);
    return Added || equalSourceTypes(It->second, Type);
  };
  auto Width = [&]() {
    if (Peek() == '*') {
      ++Cursor;
      auto P = Position();
      return P && Argument(*P, NdType::makeInt(4, true));
    }
    while (Digit())
      ++Cursor;
    return true;
  };
  while (Cursor < Format.size()) {
    if (Format[Cursor++] != '%')
      continue;
    if (Peek() == '%') {
      ++Cursor;
      continue;
    }
    auto P = Position();
    if (!P)
      return std::nullopt;
    while (Peek() && Peek() < 128 &&
           llvm::StringRef(Win64 ? "-+ #0" : "-+ #0'").contains(char(Peek())))
      ++Cursor;
    if (!Width())
      return std::nullopt;
    if (Peek() == '.') {
      ++Cursor;
      if (!Width())
        return std::nullopt;
    }
    std::string Length;
    if (Peek() && Peek() < 128 &&
        llvm::StringRef("hlqjztL").contains(char(Peek()))) {
      Length += char(Format[Cursor++]);
      if ((Length == "h" || Length == "l") && Peek() == Length.front())
        Length += char(Format[Cursor++]);
    }
    const auto Conversion = Peek();
    if (!Conversion || Conversion > 127)
      return std::nullopt;
    ++Cursor;
    TypeRef Type;
    if (llvm::StringRef("diouxX").contains(char(Conversion))) {
      if (LinuxWordBytes ? (Length == "j" || Length == "q") : Length == "L")
        return std::nullopt;
      if (Win64 && Length == "q")
        return std::nullopt;
      const bool Narrow = Length.empty() || Length == "h" || Length == "hh" ||
                          (Win64 && Length == "l");
      const bool Native =
          LinuxWordBytes && (Length == "l" || Length == "z" || Length == "t");
      Type = NdType::makeInt(Narrow   ? 4
                             : Native ? LinuxWordBytes
                                      : 8,
                             Conversion == 'd' || Conversion == 'i' ||
                                 Length == "h" || Length == "hh");
    } else if (llvm::StringRef("aAeEfFgG").contains(char(Conversion))) {
      if (Win64 || LinuxWordBytes || (!Length.empty() && Length != "l"))
        return std::nullopt;
      Type = NdType::makeFloat(8);
    } else if (Conversion == 'c' || (!Printf && Conversion == 'C')) {
      if (!Length.empty())
        return std::nullopt;
      Type = NdType::makeInt(4, true);
    } else if (Conversion == 's' || (!Printf && Conversion == 'S')) {
      if (!Length.empty())
        return std::nullopt;
      Type = NdType::makePtr(
          NdType::makeInt(Conversion == 's' ? 1 : 2, Conversion == 's'));
    } else if ((!Printf && Conversion == '@') || Conversion == 'p') {
      if (!Length.empty())
        return std::nullopt;
      Type = NdType::makePtr(NdType::makeVoid());
    } else {
      // Count writes, locale extensions, long double, and wide C strings need
      // their own contracts; a plausible argument count is insufficient.
      return std::nullopt;
    }
    if (!Argument(*P, std::move(Type)))
      return std::nullopt;
  }
  std::vector<TypeRef> Result;
  for (const auto &[Position, Type] : Types) {
    if (Position != Result.size() + 1)
      return std::nullopt;
    Result.push_back(Type);
  }
  return Result;
}

} // namespace

std::optional<std::vector<TypeRef>>
win64PrintfArgumentTypes(const BinaryImage &Image, va_t FormatAddress) {
  if (Image.Arch != Arch::X64 || Image.abiFormat() != BinaryFormat::COFF ||
      !FormatAddress)
    return std::nullopt;
  const Section *Section = Image.getSectionFor(FormatAddress);
  if (!Section || Section->IsImageHeader || Section->isDebugInfo())
    return std::nullopt;
  const auto Format = readImmutableCFormat(Image, FormatAddress);
  if (!Format || Image.hasBytePatchIn(FormatAddress, Format->size() + 1))
    return std::nullopt;
  return formatArgumentTypes(*Format, SourceCallTypeHint::FormatSyntax::Printf,
                             FormatDialect::Win64);
}

std::optional<std::vector<TypeRef>>
objcFormatArgumentTypes(llvm::ArrayRef<uint16_t> Format,
                        SourceCallTypeHint::FormatSyntax Syntax) {
  return formatArgumentTypes(Format, Syntax);
}

std::optional<std::vector<TypeRef>>
linuxPrintfArgumentTypes(llvm::ArrayRef<uint16_t> Format) {
  return linuxFormatArgumentTypes(Format, 8, false);
}

std::optional<std::vector<TypeRef>>
linuxFormatArgumentTypes(llvm::ArrayRef<uint16_t> Format, unsigned WordBytes,
                         bool Scan) {
  if (WordBytes != 4 && WordBytes != 8)
    return std::nullopt;
  return formatArgumentTypes(
      Format, SourceCallTypeHint::FormatSyntax::Printf,
      Scan ? FormatDialect::LinuxScan : FormatDialect::LinuxPrint, WordBytes);
}

std::optional<SourceCallTypeHint>
bindObjCFormatArguments(const BinaryImage &Image, SourceCallTypeHint Result,
                        unsigned FormatParameter, va_t FormatAddress,
                        SourceCallTypeHint::FormatSyntax Syntax) {
  auto Format = readObjCConstantString(Image, FormatAddress);
  if (!Format || Syntax == SourceCallTypeHint::FormatSyntax::Printf)
    return std::nullopt;
  return bindFormatArguments(Image, std::move(Result), FormatParameter,
                             FormatAddress, Syntax, Format->Units);
}

std::optional<std::vector<TypeRef>>
cFormatArgumentTypes(const BinaryImage &Image, va_t FormatAddress) {
  const auto Format = readImmutableCFormat(Image, FormatAddress);
  if (!Format)
    return std::nullopt;
  return formatArgumentTypes(*Format, SourceCallTypeHint::FormatSyntax::Printf);
}

std::optional<SourceCallTypeHint>
bindCFormatArguments(const BinaryImage &Image, SourceCallTypeHint Result,
                     unsigned FormatParameter, va_t FormatAddress) {
  auto Format = readImmutableCFormat(Image, FormatAddress);
  if (!Format)
    return std::nullopt;
  return bindFormatArguments(Image, std::move(Result), FormatParameter,
                             FormatAddress,
                             SourceCallTypeHint::FormatSyntax::Printf, *Format);
}

std::optional<SourceCallTypeHint>
objcFormattedSourceCallHint(const BinaryImage &Image, llvm::StringRef Selector,
                            va_t FormatAddress) {
  auto Declaration = objcSelectorFormatDeclaration(Image, Selector);
  if (!Declaration)
    return std::nullopt;
  SourceCallTypeHint Call;
  Call.CallKind = SourceCallTypeHint::Kind::ObjCMessage;
  Call.Selector = Selector.str();
  Call.TargetName = "objc_msgSend";
  Call.Signature = std::move(Declaration->Signature);
  return bindObjCFormatArguments(Image, std::move(Call),
                                 Declaration->FormatParameter, FormatAddress,
                                 Declaration->Syntax);
}

std::optional<SourceCallTypeHint>
objcFormattedSourceCallHint(const BinaryImage &Image, llvm::StringRef Selector,
                            llvm::ArrayRef<va_t> FormatAddresses) {
  if (FormatAddresses.empty() ||
      FormatAddresses.size() >
          ::neverd::limits::loader::
              kObjCFormattedCallsObjcFormattedSourceCallHintFormatAddressesSizeLimit)
    return std::nullopt;
  std::vector<va_t> Addresses(FormatAddresses.begin(), FormatAddresses.end());
  llvm::sort(Addresses);
  if (!Addresses.front() ||
      std::adjacent_find(Addresses.begin(), Addresses.end()) != Addresses.end())
    return std::nullopt;
  auto Result = objcFormattedSourceCallHint(Image, Selector, Addresses.front());
  if (!Result || !Result->Format)
    return std::nullopt;
  for (size_t I = 1; I < Addresses.size(); ++I) {
    auto Candidate = objcFormattedSourceCallHint(Image, Selector, Addresses[I]);
    if (!Candidate || !Candidate->Format ||
        Candidate->CallKind != Result->CallKind ||
        Candidate->TargetName != Result->TargetName ||
        Candidate->Selector != Result->Selector ||
        Candidate->Format->FixedCount != Result->Format->FixedCount ||
        Candidate->Format->FormatParameter != Result->Format->FormatParameter ||
        Candidate->Format->Syntax != Result->Format->Syntax ||
        !equalSourceABIs(Candidate->Signature, Result->Signature))
      return std::nullopt;
  }
  Result->Format->AlternativeFormatAddresses.assign(Addresses.begin() + 1,
                                                    Addresses.end());
  return Result;
}

std::optional<SourceCallTypeHint>
objcDynamicFormatWithoutArgumentsSourceCallHint(const BinaryImage &Image,
                                                llvm::StringRef Selector) {
  return objcDynamicFormatPointerArgumentsSourceCallHint(Image, Selector, 0);
}

std::optional<SourceCallTypeHint>
objcDynamicFormatPointerArgumentsSourceCallHint(const BinaryImage &Image,
                                                llvm::StringRef Selector,
                                                unsigned PointerArguments) {
  auto Declaration = objcSelectorFormatDeclaration(Image, Selector);
  if (!Declaration || PointerArguments > 64 ||
      Declaration->Signature.Parameters.size() + PointerArguments >
          ::neverd::limits::loader::
              kObjCFormattedCallsObjcDynamicFormatPointerArgumentsSourceCallHintDeclarationSignatureParametersSizePointerArgumentsLimit)
    return std::nullopt;
  SourceCallTypeHint Call;
  Call.CallKind = SourceCallTypeHint::Kind::ObjCMessage;
  Call.Selector = Selector.str();
  Call.TargetName = "objc_msgSend";
  Call.Signature = std::move(Declaration->Signature);
  const auto Fixed = unsigned(Call.Signature.Parameters.size());
  for (unsigned I = 0; I < PointerArguments; ++I)
    Call.Signature.Parameters.push_back(
        {"format_pointer_arg", NdType::makePtr(NdType::makeVoid())});
  Call.Format =
      SourceCallTypeHint::FormatArguments{Fixed,
                                          Declaration->FormatParameter,
                                          0,
                                          Declaration->Syntax,
                                          {},
                                          PointerArguments == 0,
                                          PointerArguments != 0};
  std::string Diagnostic;
  if (!assignDarwinVariadicSourceABI(Call.Signature, Fixed, Image.Arch,
                                     Diagnostic))
    return std::nullopt;
  return Call;
}

std::optional<SourceCallTypeHint>
objcDynamicFormatInteger64ArgumentsSourceCallHint(
    const BinaryImage &Image, llvm::StringRef Selector,
    llvm::ArrayRef<TypeRef> IntegerArguments) {
  if (Image.Arch != Arch::AArch64 || IntegerArguments.empty() ||
      IntegerArguments.size() >
          ::neverd::limits::loader::
              kObjCFormattedCallsObjcDynamicFormatInteger64ArgumentsSourceCallHintIntegerArgumentsSizeLimit ||
      !std::all_of(IntegerArguments.begin(), IntegerArguments.end(),
                   [](const TypeRef &Type) {
                     return Type && Type->Kind == NdTypeKind::Int &&
                            Type->Size == 8;
                   }))
    return std::nullopt;
  auto Call = objcDynamicFormatWithoutArgumentsSourceCallHint(Image, Selector);
  if (!Call || !Call->Format ||
      Call->Signature.Parameters.size() + IntegerArguments.size() >
          ::neverd::limits::loader::
              kObjCFormattedCallsObjcDynamicFormatInteger64ArgumentsSourceCallHintCallSignatureParametersSizeIntegerArgumentsSizeLimit)
    return std::nullopt;
  for (const auto &Type : IntegerArguments)
    Call->Signature.Parameters.push_back({"format_integer_arg", Type});
  Call->Format->DynamicWithoutArguments = false;
  Call->Format->DynamicInteger64Arguments = true;
  std::string Diagnostic;
  if (!assignDarwinVariadicSourceABI(Call->Signature, Call->Format->FixedCount,
                                     Image.Arch, Diagnostic))
    return std::nullopt;
  return Call;
}
} // namespace neverd

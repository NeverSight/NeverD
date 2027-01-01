//===- LinuxKernelNumbers.cpp - Numeric helpers for kernel modules -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Checked parameter conversions use the target type width, including for
/// bounded user copies. The simple_strto* functions use wrapping arithmetic.

#include "../LinuxGKI.h"
#include "LinuxKernelImage.h"
#include "LinuxKernelReader.h"

#include "neverd/emulation/CPU.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"

#include <climits>
#include <iterator>

namespace neverd::emulation::linux_supervisor {
namespace {
using limits::emulation::kLinuxKernelMaxServiceBytes;
constexpr uint32_t Invalid = uint32_t(-22), OutOfRange = uint32_t(-34);

// Kernel strings are read lazily, stopping at the first invalid byte. The
// userspace wrappers first perform a bounded copy, even for embedded NULs.
class NumberInput {
public:
  NumberInput(KernelServices &S, ExecutionBackend &CPU, uint64_t Address)
      : Transferred(S.Transferred), Guest(CPU, Address) {}

  llvm::Expected<bool> copyUser(KernelServices &S, ExecutionBackend &CPU,
                                uint64_t Address, uint64_t Count) {
    if (!S.UserBuffer.Size)
      return failure("numeric user input requires user_buffer");
    if (Count > kLinuxKernelMaxServiceBytes - Transferred)
      return failure("kernel memory helper budget exhausted");
    const auto Copied = S.UserBuffer.prefix(Address, Count);
    auto Bytes = llvm::MutableArrayRef(Local).take_front(Count);
    if (Copied)
      if (auto E = CPU.read(Address, Bytes.take_front(Copied)))
        return std::move(E);
    Transferred += Count;
    S.UserBuffer.FromUser += Copied;
    S.UserBuffer.ZeroFilled += Count - Copied;
    S.UserBuffer.Faults += Copied != Count;
    if (Copied != Count)
      return false;
    Local[Count] = 0;
    Buffered = llvm::ArrayRef(Local).take_front(Count + 1);
    LocalOnly = true;
    return true;
  }

  // The containing copy has already been charged, including any bytes
  // after an embedded NUL. std::string supplies the final terminator.
  void setString(const std::string &Text, size_t Offset) {
    LocalOnly = true;
    Buffered = llvm::ArrayRef(reinterpret_cast<const uint8_t *>(Text.data()),
                              Text.size() + 1)
                   .drop_front(Offset);
  }

  llvm::Expected<uint8_t> next(uint64_t Limit = UINT64_MAX) {
    if (Buffered.empty()) {
      if (LocalOnly)
        return failure("numeric conversion passed the local terminator");
      const auto Left = kLinuxKernelMaxServiceBytes - Transferred;
      if (!Left)
        return failure("kernel string read budget exhausted");
      auto Part = Guest.peek(std::min(Left, Limit));
      if (!Part)
        return Part.takeError();
      Buffered = *Part;
      Guest.advance(Buffered.size());
    }
    const auto C = Buffered.front();
    Buffered = Buffered.drop_front();
    if (!LocalOnly)
      ++Transferred;
    return C;
  }

private:
  uint64_t &Transferred;
  Reader Guest;
  llvm::ArrayRef<uint8_t> Buffered;
  bool LocalOnly = false;
  uint8_t Local[1 + 64 + 1 + 1] = {};
};

struct Conversion {
  llvm::StringRef Symbol;
  unsigned Bytes;
  bool Signed;
};
constexpr Conversion Conversions[] = {
    {"kstrtoull", 8, false}, {"kstrtoll", 8, true},    {"_kstrtoul", 8, false},
    {"_kstrtol", 8, true},   {"kstrtouint", 4, false}, {"kstrtoint", 4, true},
    {"kstrtou16", 2, false}, {"kstrtos16", 2, true},   {"kstrtou8", 1, false},
    {"kstrtos8", 1, true}};

llvm::Expected<uint64_t> parseBoolean(KernelServices &Services,
                                      ExecutionBackend &CPU, NumberInput &Input,
                                      uint64_t Output) {
  using linux_model::BoolPrefixes;
  auto Letter = [&]() -> llvm::Expected<uint8_t> {
    auto C = Input.next(1);
    if (!C)
      return C.takeError();
    return llvm::toLower(*C);
  };
  auto First = Letter();
  if (!First)
    return First.takeError();
  uint8_t Value;
  switch (*First) {
  case '1':
  case 'y':
    Value = 1;
    break;
  case '0':
  case 'n':
    Value = 0;
    break;
  case 'o': {
    auto Second = Letter();
    if (!Second)
      return Second.takeError();
    if (*Second != 'n' && *Second != 'f')
      return Invalid;
    Value = *Second == 'n';
    break;
  }
  case 't':
  case 'f':
  case 'e':
  case 'd': {
    if (!Services.Kstrtobool)
      return failure("this kstrtobool prefix requires an explicit gki or "
                     "kstrtobool selection");
    const bool Enable = *First == 'e' || *First == 'd';
    const auto Prefixes = *Services.Kstrtobool;
    if (Prefixes == BoolPrefixes::YesNo ||
        (Enable && Prefixes != BoolPrefixes::EnableDisable))
      return Invalid;
    Value = *First == 't' || *First == 'e';
    break;
  }
  default:
    return Invalid;
  }
  if (auto E = Services.store(CPU, Output, llvm::ArrayRef(Value)))
    return std::move(E);
  return 0;
}

llvm::Expected<uint64_t> parseInteger(KernelServices &Services,
                                      ExecutionBackend &CPU, Conversion Type,
                                      NumberInput &Input, uint32_t Base,
                                      uint64_t Output) {
  if (Base == 1 || Base > 16)
    return failure("kstrto integer base must be zero or 2 through 16");
  enum {
    Start,
    FirstDigit,
    LeadingZero,
    HexPrefix,
    Digits,
    Newline
  } State = Start;
  bool Negative = false, Overflow = false;
  uint64_t Magnitude = 0;
  for (;;) {
    auto Next = Input.next();
    if (!Next)
      return Next.takeError();
    const uint8_t C = *Next;
    if (State == Start) {
      State = FirstDigit;
      if (C == '+' || (C == '-' && Type.Signed)) {
        Negative = C == '-';
        continue;
      }
    }
    if (State == FirstDigit) {
      if (C == '0' && (!Base || Base == 16)) {
        State = LeadingZero;
        continue;
      }
      if (!Base)
        Base = 10;
    } else if (State == LeadingZero) {
      if (llvm::toLower(C) == 'x') {
        Base = 16;
        State = HexPrefix;
        continue;
      }
      if (!Base)
        Base = 8;
      State = Digits;
    }
    const auto Digit = llvm::hexDigitValue(C);
    if (State != Newline && Digit < Base) {
      State = Digits;
      // The wide scan consumes the entire run of digits, including on
      // overflow. Narrow conversions happen only after syntax succeeds.
      if (Magnitude > (UINT64_MAX - Digit) / Base)
        Overflow = true;
      Magnitude = Magnitude * Base + Digit;
      continue;
    }
    if (Overflow)
      return OutOfRange;
    if (State == Digits && C == '\n') {
      State = Newline;
      continue;
    }
    if (C || (State != Digits && State != Newline))
      return Invalid;
    const auto Max = llvm::maskTrailingOnes<uint64_t>(8 * Type.Bytes -
                                                      unsigned(Type.Signed));
    if (Magnitude > Max + uint64_t(Negative))
      return OutOfRange;
    uint8_t Bytes[8];
    llvm::support::endian::write64le(Bytes, Negative ? -Magnitude : Magnitude);
    if (auto E = Services.store(CPU, Output,
                                llvm::ArrayRef(Bytes).take_front(Type.Bytes)))
      return std::move(E);
    return 0;
  }
}

// The simple_strto* family returns the low bits even on overflow and
// optionally reports where scanning stopped. Only the signed forms eat '-'.
struct Prefix {
  uint64_t Value;
  uint64_t Used;
};

llvm::Expected<Prefix> scanPrefix(NumberInput &Input, bool Signed,
                                  unsigned Base, bool Memory = false) {
  if (Base == 1 || Base > 16)
    return failure("simple_strto integer base must be zero or 2 through 16");
  auto C = Input.next();
  if (!C)
    return C.takeError();
  uint64_t Used = 0, Value = 0;
  const bool Negative = *C == '-' && Signed;
  if (Negative) {
    ++Used;
    C = Input.next();
    if (!C)
      return C.takeError();
  }
  if (*C == '0' && (!Base || Base == 16)) {
    ++Used;
    C = Input.next();
    if (!C)
      return C.takeError();
    if (llvm::toLower(*C) == 'x') {
      C = Input.next();
      if (!C)
        return C.takeError();
      // "0x" without a hex digit consumes only the zero in auto mode.
      if (Base || llvm::isHexDigit(*C)) {
        Base = 16;
        ++Used;
      } else {
        C = uint8_t('x');
      }
    }
    if (!Base)
      Base = 8;
  }
  if (!Base)
    Base = 10;
  while (llvm::hexDigitValue(*C) < Base) {
    Value = Value * Base + llvm::hexDigitValue(*C);
    ++Used;
    C = Input.next();
    if (!C)
      return C.takeError();
  }
  if (Negative)
    Value = uint64_t(0) - Value;
  if (Memory) {
    auto Unit = llvm::StringRef("kmgtpe").find(llvm::toLower(*C));
    if (Unit != llvm::StringRef::npos) {
      Value <<= 10 * (Unit + 1);
      ++Used;
    }
  }
  return Prefix{Value, Used};
}

llvm::Expected<uint64_t> parsePrefix(KernelServices &S, ExecutionBackend &CPU,
                                     const IntegerABI &ABI,
                                     llvm::StringRef Name, uint64_t Source,
                                     uint64_t Output, unsigned Base) {
  const bool Memory = Name == "memparse";
  if (Memory)
    Base = 0;
  NumberInput Input(S, CPU, Source);
  auto Parsed = scanPrefix(
      Input, Name == "simple_strtol" || Name == "simple_strtoll", Base, Memory);
  if (!Parsed)
    return Parsed.takeError();
  const auto [Value, Used] = *Parsed;
  const auto &Info = ABI.info();
  if (Output) {
    if (Used > Info.wordMax() - Source)
      return failure("numeric end pointer wraps the guest address");
    uint8_t Bytes[8];
    llvm::support::endian::write64le(Bytes, Source + Used);
    if (auto E = S.store(CPU, Output,
                         llvm::ArrayRef(Bytes).take_front(Info.WordSize)))
      return std::move(E);
  }
  if (Info.WordSize == 4 && (Memory || Name.ends_with("ll")))
    if (auto E = CPU.writeRegister(CPURegister::X86EDX, {Value >> 32, 0}))
      return std::move(E);
  return Value;
}

// The caller supplies MAX_OPT_ARGS pairs of guest pointers. match_token
// updates fields even in candidates that lose. A later literal or the table
// terminator leaves those fields intact, so stage their last values in order.
class TokenArguments {
public:
  llvm::Expected<bool> match(KernelServices &S, ExecutionBackend &CPU,
                             uint64_t Source, const std::string &Text,
                             const std::string &Pattern) {
    NumberInput Input(S, CPU, Source);
    llvm::StringRef Rest(Text), Format(Pattern);
    size_t Index = 0;
    while (true) {
      auto [Literal, Next] = Format.split('%');
      if (!Rest.consume_front(Literal))
        return false;
      if (Format.size() == Literal.size())
        return Rest.empty();
      Format = Next;
      if (Format.consume_front("%")) {
        if (!Rest.consume_front("%"))
          return false;
        continue;
      }
      if (Index == std::size(Fields))
        return false;
      size_t Width = std::string::npos;
      if (!Format.empty() && llvm::isDigit(Format.front())) {
        Input.setString(Pattern, Pattern.size() - Format.size());
        auto Parsed = scanPrefix(Input, false, 10);
        if (!Parsed)
          return Parsed.takeError();
        if (Parsed->Value > INT_MAX)
          return failure("match_token string width exceeds INT_MAX");
        Width = Parsed->Value;
        Format = Format.drop_front(Parsed->Used);
      }
      auto Put = [&](uint64_t Pointer) {
        Fields[Index++] = Pointer;
        Written = std::max(Written, Index);
      };
      const size_t At = Text.size() - Rest.size();
      Put(Source + At);
      if (Format.empty())
        return false;
      const char Spec = Format.front();
      Format = Format.drop_front();
      if (Spec == 's') {
        if (Rest.empty())
          return false;
        auto Size = std::min(Width, Rest.size());
        Put(Source + At + Size);
        Rest = Rest.drop_front(Size);
        continue;
      }
      if (Spec != 'u' && Spec != 'd' && Spec != 'x' && Spec != 'o')
        return false;
      Input.setString(Text, At);
      auto Number = scanPrefix(Input, Spec == 'd',
                               Spec == 'o'   ? 8
                               : Spec == 'x' ? 16
                                             : 0);
      if (!Number)
        return Number.takeError();
      Put(Source + At + Number->Used);
      if (!Number->Used)
        return false;
      Rest = Rest.drop_front(Number->Used);
    }
  }

  llvm::Error store(KernelServices &S, ExecutionBackend &CPU,
                    const IntegerABIInfo &Info, uint64_t Destination) const {
    if (!Written)
      return llvm::Error::success();
    auto Size = Written * Info.WordSize;
    if (!Destination || Destination > Info.wordMax() - (Size - 1) ||
        S.UserBuffer.overlaps(Destination, Size))
      return failure("invalid match_token argument array");
    uint8_t Bytes[sizeof(Fields)];
    for (size_t I = 0; I < Written; ++I) {
      auto *Out = Bytes + I * Info.WordSize;
      if (Info.WordSize == 4)
        llvm::support::endian::write32le(Out, Fields[I]);
      else
        llvm::support::endian::write64le(Out, Fields[I]);
    }
    return S.store(CPU, Destination, llvm::ArrayRef(Bytes).take_front(Size));
  }

private:
  uint64_t Fields[2 * 3];
  size_t Written = 0;
};

llvm::Expected<uint64_t> matchToken(KernelServices &S, ExecutionBackend &CPU,
                                    const IntegerABIInfo &Info, uint64_t Source,
                                    uint64_t Table, uint64_t Arguments) {
  TokenArguments Captures;
  constexpr auto MaxFormat = limits::emulation::kLinuxKernelMaxFormatBytes;
  const auto Stride = 2 * Info.WordSize;
  // A null pattern is the default token. Read the pattern pointer first
  // and read the int (not its LP64 padding) only for the selected entry.
  for (size_t I = 0; I < 4096; ++I) {
    if (!Table || Table > Info.wordMax() - (Stride - 1) ||
        S.UserBuffer.overlaps(Table, Stride))
      return failure("invalid match_token table");
    auto P = readKernelPointer(CPU, Table + Info.WordSize, S.Transferred,
                               "match_token pattern");
    if (!P)
      return P.takeError();
    if (*P) {
      auto Pattern = S.string(CPU, *P, MaxFormat + 1);
      if (!Pattern)
        return Pattern.takeError();
      if (Pattern->size() > MaxFormat)
        return failure("match_token pattern exceeds the format limit");
      // Charge each candidate's string scan to the same service budget.
      auto Text = S.string(CPU, Source, UINT64_MAX);
      if (!Text)
        return Text.takeError();
      if (S.UserBuffer.overlaps(*P, Pattern->size() + 1) ||
          S.UserBuffer.overlaps(Source, Text->size() + 1))
        return failure("match_token requires kernel strings");
      auto Found = Captures.match(S, CPU, Source, *Text, *Pattern);
      if (!Found)
        return Found.takeError();
      if (!*Found) {
        Table += Stride;
        continue;
      }
    }
    auto ID = readKernelWord<uint32_t>(CPU, Table, S.Transferred,
                                       "match_token value");
    if (!ID)
      return ID.takeError();
    if (auto E = Captures.store(S, CPU, Info, Arguments))
      return std::move(E);
    return *ID;
  }
  return failure("match_token table exceeds 4096 entries");
}

llvm::Expected<uint64_t>
convertSubstring(KernelServices &S, ExecutionBackend &CPU,
                 const IntegerABIInfo &Info, llvm::StringRef Name,
                 const std::string &Text, uint64_t Result) {
  NumberInput Input(S, CPU, 0);
  Input.setString(Text, 0);
  const bool Wide = Name == "match_u64";
  if (S.UserBuffer.overlaps(Result, Wide ? 8 : 4))
    return failure("match_number output overlaps user_buffer");
  if (Wide || Name == "match_uint")
    return parseInteger(S, CPU, {Name, Wide ? 8U : 4U, false}, Input,
                        Wide ? 0 : 10, Result);

  // match_number first converts to a guest long, then checks the int
  // range. In particular, i386 has no additional narrowing step.
  auto Parsed = scanPrefix(Input, true,
                           Name == "match_octal" ? 8
                           : Name == "match_hex" ? 16
                                                 : 0);
  if (!Parsed)
    return Parsed.takeError();
  if (!Parsed->Used)
    return Invalid;
  if (Info.WordSize == 8 && !llvm::isInt<32>(int64_t(Parsed->Value)))
    return OutOfRange;
  uint8_t Bytes[4];
  llvm::support::endian::write32le(Bytes, Parsed->Value);
  if (auto E = S.store(CPU, Result, Bytes))
    return std::move(E);
  return 0;
}

llvm::Expected<uint64_t> matchSubstring(KernelServices &S,
                                        ExecutionBackend &CPU,
                                        const IntegerABIInfo &Info,
                                        llvm::StringRef Name, uint64_t A,
                                        uint64_t B, uint64_t C) {
  const bool Copy = Name == "match_strlcpy";
  const bool Duplicate = Name == "match_strdup";
  const bool Numeric = !Copy && !Duplicate;
  if (Numeric && !S.StackMatchNumber)
    return failure("substring numbers require gki or match_number");
  const auto Address = Copy ? B : A;
  const auto W = Info.WordSize;
  if (!Address || Address > Info.wordMax() - (2 * W - 1) ||
      S.UserBuffer.overlaps(Address, 2 * W))
    return failure("invalid kernel substring_t");
  auto From = readKernelPointer(CPU, Address, S.Transferred, "substring start");
  if (!From)
    return From.takeError();
  auto To = readKernelPointer(CPU, Address + W, S.Transferred, "substring end");
  if (!To)
    return To.takeError();
  if (*To < *From)
    return failure("reversed kernel substring");
  const uint64_t Length = *To - *From;
  const bool Stack = Numeric && *S.StackMatchNumber;
  // lib/parser.c copies at most 23 bytes into its 24-byte buffer.
  // Older implementations duplicate the entire substring on the heap.
  const uint64_t Size = Copy    ? std::min(Length, C ? C - 1 : 0)
                        : Stack ? std::min<uint64_t>(Length, 23)
                                : Length;
  if (Size > kLinuxKernelMaxServiceBytes - S.Transferred)
    return failure("kernel substring exceeds the service budget");
  std::string Text;
  if (Size) {
    if (S.UserBuffer.overlaps(*From, Size))
      return failure("substring overlaps user_buffer");
    auto Ok = CPU.canAccess(*From, Size, Read);
    if (!Ok)
      return Ok.takeError();
    if (!*Ok)
      return failure("kernel substring is not readable");
    Text.resize(Size);
    if (auto E = CPU.read(
            *From, llvm::MutableArrayRef(
                       reinterpret_cast<uint8_t *>(Text.data()), Text.size())))
      return std::move(E);
    S.Transferred += Size;
  }
  if (Copy) {
    if (C) {
      if (!A || A > Info.wordMax() - Size || S.UserBuffer.overlaps(A, Size + 1))
        return failure("invalid match_strlcpy destination");
      Text.push_back('\0');
      if (auto E = S.store(CPU, A, llvm::arrayRefFromStringRef(Text)))
        return std::move(E);
    }
    return Length;
  }
  if (Stack) {
    if (Length > Size)
      return OutOfRange;
    return convertSubstring(S, CPU, Info, Name, Text, B);
  }
  if (Duplicate)
    return S.duplicateText(CPU, std::move(Text), 0, std::nullopt);
  auto Temp = S.duplicateText(CPU, Text, 0, std::nullopt);
  if (!Temp)
    return Temp.takeError();
  if (!*Temp)
    return uint32_t(-12);
  auto Result = convertSubstring(S, CPU, Info, Name, Text, B);
  if (auto E = S.Heap.release(CPU, *Temp, 0, S.Transferred))
    return llvm::joinErrors(Result.takeError(), std::move(E));
  return Result;
}

} // namespace

llvm::Expected<uint64_t> KernelServices::numberCall(ExecutionBackend &CPU,
                                                    const IntegerABI &ABI,
                                                    llvm::StringRef Name,
                                                    uint64_t A, uint64_t B,
                                                    uint64_t C) {
  if (Name == "match_token")
    return matchToken(*this, CPU, ABI.info(), A, B, C);
  if (Name.starts_with("match_"))
    return matchSubstring(*this, CPU, ABI.info(), Name, A, B, C);
  if (Name == "memparse" || Name == "simple_strtoul" ||
      Name == "simple_strtoull" || Name == "simple_strtol" ||
      Name == "simple_strtoll")
    return parsePrefix(*this, CPU, ABI, Name, A, B, uint32_t(C));

  auto Key = Name;
  const bool User = Key.consume_back("_from_user");
  NumberInput Input(*this, CPU, A);
  if (Key == "kstrtobool") {
    if (!User && !A)
      return Invalid;
    if (User) {
      auto Ok = Input.copyUser(*this, CPU, A, std::min<uint64_t>(B, 3));
      if (!Ok)
        return Ok.takeError();
      if (!*Ok)
        return uint32_t(-14);
      if (UserBuffer.overlaps(C, 1))
        return failure("kernel numeric result overlaps user_buffer");
    }
    return parseBoolean(*this, CPU, Input, User ? C : B);
  }
  for (auto Type : Conversions) {
    // Only the direct long helpers carry the leading underscore.
    auto Export = Type.Symbol;
    if (Export.consume_front("_")) {
      if (!User)
        Export = Type.Symbol;
      Type.Bytes = ABI.info().WordSize;
    }
    if (Export != Key)
      continue;
    if (!User)
      return parseInteger(*this, CPU, Type, Input, uint32_t(B), C);

    // One sign, the base-2 digits and a newline, then a local terminator.
    auto Ok = Input.copyUser(*this, CPU, A,
                             std::min<uint64_t>(B, 8 * Type.Bytes + 2));
    if (!Ok)
      return Ok.takeError();
    if (!*Ok)
      return uint32_t(-14);
    auto SP = CPU.readRegister(ABI.info().StackPointer);
    if (!SP)
      return SP.takeError();
    auto Output = ABI.readArgument(CPU, (*SP)[0], 3);
    if (!Output)
      return Output.takeError();
    if (UserBuffer.overlaps(*Output, Type.Bytes))
      return failure("kernel numeric result overlaps user_buffer");
    return parseInteger(*this, CPU, Type, Input, uint32_t(C), *Output);
  }
  return failure("unmodeled kernel import: " + Name);
}
} // namespace neverd::emulation::linux_supervisor

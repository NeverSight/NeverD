//===- LinuxKernelScan.cpp - Guest kernel scanf conversions -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Linux lib/vsprintf.c uses its own integer grammar and byte sets.
/// Guest input, format and destination addresses never reach host scanf.

#include "LinuxKernelPrint.h"
#include "LinuxKernelReader.h"

#include "neverd/emulation/AddressSpace.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"

#include <bitset>

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace limits::emulation;
using Bytes = std::vector<uint8_t>;

void skipSpaces(llvm::StringRef &S) {
  while (!S.empty() && kernelSpace(S.front()))
    S = S.drop_front();
}

Bytes integerBytes(uint64_t N, unsigned Size) {
  uint8_t B[8];
  llvm::support::endian::write64le(B, N);
  return Bytes(B, B + Size);
}

// The radix is chosen before the field width limits the prefix. Overflow
// wraps in simple_strntoull, unlike kstrtoull's checked conversion.
std::optional<uint64_t> number(llvm::StringRef &S, char Kind, size_t Width) {
  skipSpaces(S);
  const bool Signed = Kind == 'd' || Kind == 'i';
  const bool Negative = Signed && S.starts_with("-");
  if (Negative) {
    if (Width == 1)
      return std::nullopt;
    S = S.drop_front();
    --Width;
  }
  if (S.empty())
    return std::nullopt;
  const bool Prefix = S.starts_with_insensitive("0x");
  unsigned Base = 10;
  if (Kind == 'x' || Kind == 'X')
    Base = 16;
  else if (Kind == 'o')
    Base = 8;
  else if (Kind == 'i' && S.front() == '0')
    Base = Prefix && S.size() > 2 && llvm::isHexDigit(S[2]) ? 16 : 8;
  if (llvm::hexDigitValue(S.front()) >= Base)
    return std::nullopt;
  if (Base == 16 && Prefix) {
    auto N = std::min<size_t>(2, Width);
    S = S.drop_front(N);
    Width -= N;
  }
  uint64_t Value = 0;
  while (Width && !S.empty()) {
    unsigned D = llvm::hexDigitValue(S.front());
    if (D >= Base)
      break;
    Value = Value * Base + D;
    S = S.drop_front();
    --Width;
  }
  return Negative ? uint64_t(0) - Value : Value;
}

std::optional<Bytes> byteField(llvm::StringRef &Input, llvm::StringRef &Format,
                               char Kind, unsigned Width) {
  size_t N = 0;
  if (Kind == 'c') {
    N = std::min<size_t>(Width ? Width : 1, Input.size());
  } else if (Kind == 's') {
    skipSpaces(Input);
    const size_t Max = Width ? Width : INT16_MAX;
    while (N < Max && N < Input.size() && !kernelSpace(Input[N]))
      ++N;
  } else {
    // Bracket fields need a width. '-' names a literal byte, not a range.
    const bool Negate = Format.consume_front("^");
    auto End = Format.find(']');
    if (!Width || End == 0 || End == llvm::StringRef::npos)
      return std::nullopt;
    std::bitset<256> Set;
    for (uint8_t C : Format.take_front(End))
      Set.set(C);
    Format = Format.drop_front(End + 1);
    while (N < Width && N < Input.size() && Set[uint8_t(Input[N])] != Negate)
      ++N;
    if (!N)
      return std::nullopt;
  }
  Bytes B(Input.begin(), Input.begin() + N);
  Input = Input.drop_front(N);
  if (Kind != 'c')
    B.push_back(0);
  return B;
}

std::optional<unsigned> width(llvm::StringRef &Format) {
  if (Format.empty() || !llvm::isDigit(Format.front()))
    return 0;
  // Linux stores the parsed decimal width in a signed short.
  uint16_t W = 0;
  do {
    W = uint16_t(W * 10 + Format.front() - '0');
    Format = Format.drop_front();
  } while (!Format.empty() && llvm::isDigit(Format.front()));
  if (!W || W > INT16_MAX)
    return std::nullopt;
  return W;
}

unsigned integerSize(llvm::StringRef &F, unsigned WordSize) {
  if (F.consume_front("hh"))
    return 1;
  if (F.consume_front("h"))
    return 2;
  if (F.consume_front("ll") || F.consume_front("L"))
    return 8;
  if (F.consume_front("l") || F.consume_front("z"))
    return WordSize;
  return 4;
}
} // namespace

llvm::Expected<uint64_t> scanKernelInput(KernelServices &Services,
                                         ExecutionBackend &CPU,
                                         const IntegerABI &ABI) {
  auto SP = CPU.readRegister(ABI.info().StackPointer);
  if (!SP)
    return SP.takeError();
  KernelVarArgs Next(CPU, ABI, (*SP)[0]);
  auto Source = Next();
  if (!Source)
    return Source.takeError();
  auto Pattern = Next();
  if (!Pattern)
    return Pattern.takeError();
  auto Spec = Services.string(CPU, *Pattern, kLinuxKernelMaxFormatBytes + 1);
  if (!Spec)
    return Spec.takeError();
  if (Spec->size() > kLinuxKernelMaxFormatBytes)
    return failure("kernel sscanf format too large");
  if (Spec->empty())
    return 0;
  auto Text = Services.string(CPU, *Source, kLinuxKernelMaxServiceBytes);
  if (!Text)
    return Text.takeError();
  llvm::StringRef F(*Spec), S(*Text);
  unsigned Matches = 0;
  std::vector<Bytes> Storage;
  llvm::SmallVector<BackingPatch, 4> Outputs;
  while (!F.empty()) {
    if (kernelSpace(F.front())) {
      skipSpaces(F);
      skipSpaces(S);
      continue;
    }
    if (!F.consume_front("%")) {
      if (S.empty() || S.front() != F.front())
        break;
      S = S.drop_front();
      F = F.drop_front();
      continue;
    }
    if (F.consume_front("*")) {
      // Kernel suppression skips the input token and the corresponding
      // format token. Suppression of a character set stops conversion.
      if (S.empty())
        break;
      while (!F.empty() && !kernelSpace(F.front()) && F.front() != '%') {
        if (F.front() == '[')
          break;
        F = F.drop_front();
      }
      if (F.starts_with("["))
        break;
      while (!S.empty() && !kernelSpace(S.front()))
        S = S.drop_front();
      continue;
    }
    auto W = width(F);
    if (!W)
      break;
    const unsigned Size = integerSize(F, ABI.info().WordSize);
    if (F.empty())
      break;
    const char Kind = F.front();
    F = F.drop_front();
    if (Kind != 'n' && S.empty())
      break;
    std::optional<Bytes> Value;
    if (Kind == '%') {
      if (!S.consume_front("%"))
        break;
      continue;
    }
    if (Kind == 'n')
      Value = integerBytes(Text->size() - S.size(), 4);
    else if (Kind == 'c' || Kind == 's' || Kind == '[')
      Value = byteField(S, F, Kind, *W);
    else if (llvm::StringRef("diouxX").contains(Kind)) {
      auto N = number(S, Kind, *W ? *W : SIZE_MAX);
      if (N)
        Value = integerBytes(*N, Size);
    }
    // A mismatch, including a conversion absent from the kernel grammar,
    // ends parsing and keeps earlier assignments. A bad guest destination
    // instead stops emulation before publishing any of them.
    if (!Value)
      break;
    auto Dest = Next();
    if (!Dest)
      return Dest.takeError();
    Storage.push_back(std::move(*Value));
    Outputs.push_back({*Dest, Storage.back()});
    Matches += Kind != 'n';
  }
  if (auto E = Services.storePatches(CPU, Outputs))
    return std::move(E);
  return Matches;
}
} // namespace neverd::emulation::linux_supervisor

//===- LinuxKernelBitmaps.cpp - Kernel bitmap imports ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Guest bitmaps are arrays of little-endian unsigned long words.
/// A search can finish before the logical end of the bitmap is mapped.

#include "LinuxKernelImage.h"
#include "LinuxKernelReader.h"

#include "neverd/emulation/CPU.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/ADT/bit.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"

#include <bit>

namespace neverd::emulation::linux_supervisor {
namespace {
using limits::emulation::kLinuxKernelMaxServiceBytes;

uint64_t bitmapWord(const uint8_t *P, unsigned Width) {
  return Width == 4 ? llvm::support::endian::read32le(P)
                    : llvm::support::endian::read64le(P);
}

llvm::Error checkBitmap(ExecutionBackend &CPU, uint64_t Address, uint64_t Size,
                        uint64_t Max) {
  if (Address > Max - (Size - 1))
    return failure("kernel bitmap address overflow");
  auto Readable = CPU.canAccess(Address, Size, Read);
  if (!Readable)
    return Readable.takeError();
  if (!*Readable)
    return failure("kernel bitmap is not readable");
  return llvm::Error::success();
}

uint64_t rangeMask(uint64_t Base, uint64_t Start, uint64_t End,
                   unsigned WordBits) {
  auto Mask = llvm::maskTrailingOnes<uint64_t>(
      unsigned(std::min<uint64_t>(WordBits, End - Base)));
  if (Base < Start)
    Mask &= ~llvm::maskTrailingOnes<uint64_t>(unsigned(Start - Base));
  return Mask;
}

// The exports take an unsigned start and a signed length. Both read and
// write complete guest words, including the two partial ends.
llvm::Expected<uint64_t> changeBitmap(ExecutionBackend &CPU,
                                      uint64_t &Transferred, uint64_t Address,
                                      uint32_t Start, uint32_t Length,
                                      bool Set) {
  if (!Length)
    return 0;
  if (Length > INT32_MAX)
    return failure("negative kernel bitmap length");
  const uint64_t End = uint64_t(Start) + Length;
  if (End - 1 > UINT32_MAX)
    return failure("kernel bitmap bit range overflow");
  const unsigned Width = CPU.architecture() == GuestArchitecture::X86 ? 4 : 8;
  const unsigned WordBits = Width * 8;
  const auto First = Start / WordBits;
  const auto Size = ((End - 1) / WordBits - First + 1) * Width;
  if (2 * Size > kLinuxKernelMaxServiceBytes - Transferred)
    return failure("kernel memory helper budget exhausted");
  const auto Max = Width == 4 ? uint64_t(UINT32_MAX) : UINT64_MAX;
  if (Address > Max - First * Width)
    return failure("kernel bitmap address overflow");
  Address += First * Width;
  if (auto E = checkBitmap(CPU, Address, Size, Max))
    return std::move(E);
  auto Writable = CPU.canAccess(Address, Size, Write);
  if (!Writable)
    return Writable.takeError();
  if (!*Writable)
    return failure("kernel bitmap is not writable");
  uint8_t Bytes[PageSize];
  for (uint64_t Offset = 0; Offset < Size;) {
    const size_t N = std::min<uint64_t>(Size - Offset, sizeof(Bytes));
    if (auto E = CPU.read(Address + Offset, {Bytes, N}))
      return std::move(E);
    Transferred += N;
    for (size_t I = 0; I < N; I += Width) {
      const auto Base = First * WordBits + (Offset + I) * 8;
      const auto Mask = rangeMask(Base, Start, End, WordBits);
      const auto Word = bitmapWord(Bytes + I, Width);
      const auto Value = Set ? Word | Mask : Word & ~Mask;
      if (Width == 4)
        llvm::support::endian::write32le(Bytes + I, uint32_t(Value));
      else
        llvm::support::endian::write64le(Bytes + I, Value);
    }
    if (auto E = CPU.write(Address + Offset, {Bytes, N}))
      return std::move(E);
    Transferred += N;
    Offset += N;
  }
  return 0;
}

// bitmap_parse consumes hex groups from right to left and commits complete
// 32-bit chunks even on EINVAL or EOVERFLOW. The unused high bits of a
// partially filled unsigned long need not be zero.
llvm::Expected<uint64_t> parseBitmap(KernelServices &Services,
                                     ExecutionBackend &CPU, uint64_t Address,
                                     uint32_t Length, uint64_t Output,
                                     uint32_t Bits) {
  if (Bits > INT32_MAX)
    return failure("negative kernel bitmap length");
  auto Text = Reader(CPU, Address).text(Length, Services.Transferred, '\n');
  if (!Text)
    return Text.takeError();
  const uint64_t Capacity = ((Bits + 31) / 32) * 4;
  if (!Text->empty() && Capacity &&
      (Output >= Address ? Output - Address < Text->size()
                         : Address - Output < Capacity))
    return failure("overlapping bitmap_parse text and output");
  llvm::SmallVector<uint8_t, 64> Parsed;
  auto Finish = [&](uint32_t Status) -> llvm::Expected<uint64_t> {
    if (auto E = Services.store(CPU, Output, Parsed))
      return std::move(E);
    const uint32_t Written = Parsed.size() * 8;
    if (!Status && Written < Bits)
      return changeBitmap(CPU, Services.Transferred, Output, Written,
                          Bits - Written, false);
    return Status;
  };
  auto Separator = [](uint8_t C) {
    // Linux ctype also marks the non-breaking space as white space.
    return C == ',' || C == ' ' || C == 0xa0 || (C >= '\t' && C <= '\r');
  };
  constexpr uint32_t Invalid = uint32_t(-22), Overflow = uint32_t(-75);
  llvm::StringRef Rest(*Text);
  while (!Rest.empty()) {
    if (Separator(Rest.back())) {
      Rest = Rest.drop_back();
      continue;
    }
    if (Parsed.size() == Capacity)
      return Finish(Overflow);
    uint32_t Value = 0;
    for (unsigned Shift = 0; Shift != 32; Shift += 4) {
      const auto Digit = llvm::hexDigitValue(Rest.back());
      if (Digit > 15)
        return Finish(Invalid);
      Value |= Digit << Shift;
      Rest = Rest.drop_back();
      if (Rest.empty() || Separator(Rest.back()))
        break;
      // bitmap_get_x32_reverse checks and consumes the ninth character.
      if (Shift == 28) {
        if (llvm::isHexDigit(Rest.back()))
          return Finish(Overflow);
        Rest = Rest.drop_back();
      }
    }
    if (Parsed.size() + 4 > kLinuxKernelMaxServiceBytes - Services.Transferred)
      return failure("kernel memory helper budget exhausted");
    Parsed.resize(Parsed.size() + 4);
    llvm::support::endian::write32le(Parsed.end() - 4, Value);
    if (Parsed.size() == Capacity && Bits % 32 && (Value >> (Bits % 32)))
      return Finish(Overflow);
  }
  return Finish(0);
}

// The last partial word must be readable in full. Only bits below the
// caller's limit participate, including for the two-input variants.
llvm::Expected<uint64_t> bitmapWeight(ExecutionBackend &CPU,
                                      uint64_t &Transferred,
                                      llvm::StringRef Name, uint64_t A,
                                      uint64_t B, uint64_t C) {
  const bool Pair = Name != "__bitmap_weight";
  const bool Invert = Name == "__bitmap_weight_andnot";
  const auto Bits = uint32_t(Pair ? C : B);
  if (!Bits)
    return 0;
  const unsigned Width = CPU.architecture() == GuestArchitecture::X86 ? 4 : 8;
  const auto Size = llvm::alignTo(uint64_t(Bits), Width * 8) / 8;
  if (Size * (1 + unsigned(Pair)) > kLinuxKernelMaxServiceBytes - Transferred)
    return failure("kernel memory helper budget exhausted");
  const auto Max = Width == 4 ? uint64_t(UINT32_MAX) : UINT64_MAX;
  if (auto E = checkBitmap(CPU, A, Size, Max))
    return std::move(E);
  if (Pair)
    if (auto E = checkBitmap(CPU, B, Size, Max))
      return std::move(E);

  uint64_t Result = 0;
  uint8_t Left[4096], Right[4096];
  for (uint64_t Offset = 0; Offset < Size;) {
    const auto N = std::min<uint64_t>(Size - Offset, sizeof(Left));
    if (auto E = CPU.read(A + Offset, {Left, size_t(N)}))
      return std::move(E);
    Transferred += N;
    if (Pair) {
      if (auto E = CPU.read(B + Offset, {Right, size_t(N)}))
        return std::move(E);
      Transferred += N;
    }
    for (size_t I = 0; I < N; I += Width) {
      auto Value = bitmapWord(Left + I, Width);
      if (Pair) {
        const auto Other = bitmapWord(Right + I, Width);
        Value &= Invert ? ~Other : Other;
      }
      if (Offset + I + Width == Size && Bits % (Width * 8))
        Value &= llvm::maskTrailingOnes<uint64_t>(Bits % (Width * 8));
      Result += std::popcount(Value);
    }
    Offset += N;
  }
  return Result;
}

struct Search {
  uint64_t Address, Bits;
  uint64_t Start = 0;
  std::optional<uint64_t> Other = std::nullopt;
  uint64_t Invert = 0;
  bool Swap = false;
  bool InvertOther = false;
  std::optional<uint64_t> Rank = std::nullopt;
};

unsigned selectBit(uint64_t Value, unsigned Rank, unsigned WordBits) {
  while (Value && Rank) {
    Value &= Value - 1;
    --Rank;
  }
  return Value ? std::countr_zero(Value) : WordBits;
}

// lib/find_bit.c used min(result, size) before Linux removed that
// clamp. The later loop retains its last word on a word-aligned miss.
llvm::Expected<uint64_t> nthResult(uint64_t Raw, uint64_t Bits,
                                   std::optional<bool> Clamp) {
  if (Raw <= Bits)
    return Raw;
  if (!Clamp)
    return failure(
        "ambiguous __find_nth_bit miss requires gki or bitmap_abi.clamp_nth");
  return *Clamp ? Bits : Raw;
}

llvm::Expected<uint64_t> findBit(ExecutionBackend &CPU, uint64_t &Transferred,
                                 Search Q, std::optional<bool> Clamp) {
  if (Q.Rank && !Q.Bits)
    return failure("__find_nth_bit requires a nonempty bitmap");
  if (Q.Start >= Q.Bits)
    return Q.Bits;
  const unsigned Width = CPU.architecture() == GuestArchitecture::X86 ? 4 : 8;
  const unsigned WordBits = Width * 8;
  const auto Max = Width == 4 ? uint64_t(UINT32_MAX) : UINT64_MAX;
  const auto Last = (Q.Bits - 1) / WordBits;
  const auto Cost = Width * (1 + unsigned(Q.Other.has_value()));
  if (Q.Rank && Q.Bits >= WordBits && *Q.Rank >= Q.Bits)
    return Q.Bits;

  uint8_t Left[PageSize], Right[PageSize];
  for (auto Index = Q.Start / WordBits; Index <= Last;) {
    auto Count = std::min<uint64_t>(
        Last - Index + 1, (kLinuxKernelMaxServiceBytes - Transferred) / Cost);
    if (!Count)
      return failure("kernel memory helper budget exhausted");
    // Read ahead only within the current page of each input. The current
    // word can straddle two pages when the address is unaligned.
    auto Limit = [&](uint64_t Address) {
      if (Index > (Max - Address) / Width)
        return false;
      const auto At = Address + Index * Width;
      Count = std::min(
          Count, std::max<uint64_t>(1, (PageSize - At % PageSize) / Width));
      return true;
    };
    if (!Limit(Q.Address) || (Q.Other && !Limit(*Q.Other)))
      return failure("kernel bitmap address overflow");
    auto ReadWords = [&](uint64_t Address, uint8_t *Words) -> llvm::Error {
      const auto At = Address + Index * Width;
      if (auto E = checkBitmap(CPU, At, Count * Width, Max))
        return E;
      return CPU.read(At, {Words, size_t(Count * Width)});
    };
    if (auto E = ReadWords(Q.Address, Left))
      return std::move(E);
    if (Q.Other)
      if (auto E = ReadWords(*Q.Other, Right))
        return std::move(E);

    for (size_t I = 0; I < Count; ++I, ++Index) {
      auto Value = bitmapWord(Left + I * Width, Width);
      if (Q.Other) {
        const auto Other = bitmapWord(Right + I * Width, Width);
        Value &= Q.InvertOther ? ~Other : Other;
      }
      Transferred += Cost;
      Value ^= Q.Invert;
      if (Q.Swap)
        Value = Width == 4 ? llvm::byteswap(uint32_t(Value))
                           : llvm::byteswap(Value);
      const auto Base = Index * WordBits;
      Value &= rangeMask(Base, Q.Start, Q.Bits, WordBits);
      if (!Q.Rank) {
        if (Value)
          return Base + std::countr_zero(Value);
        continue;
      }

      // Rank is zero-based. The kernel skips a whole word only if
      // the remaining search can still contain the requested bit.
      auto &Rank = *Q.Rank;
      const auto Remaining = Q.Bits - Base;
      const unsigned Population = std::popcount(Value);
      if (Remaining < WordBits || Rank < Population)
        return nthResult(Base + selectBit(Value, unsigned(Rank), WordBits),
                         Q.Bits, Clamp);
      Rank -= Population;
      if (Remaining == WordBits)
        return nthResult(Q.Bits + selectBit(Value, unsigned(Rank), WordBits),
                         Q.Bits, Clamp);
      if (Remaining >= 2 * WordBits && Rank >= Remaining - WordBits)
        return Q.Bits;
    }
  }
  return Q.Bits;
}
} // namespace

bool KernelServices::bitmapHelper(llvm::StringRef Name) {
  return llvm::StringSwitch<bool>(Name)
      .Case("bitmap_parse", true)
      .Cases({"__bitmap_weight", "__bitmap_weight_and",
              "__bitmap_weight_andnot", "__bitmap_set", "__bitmap_clear"},
             true)
      .Cases({"find_first_bit", "find_first_zero_bit", "find_next_bit",
              "find_next_zero_bit", "find_next_and_bit"},
             true)
      .Cases({"_find_first_bit", "_find_first_zero_bit", "_find_first_and_bit",
              "_find_next_bit", "_find_next_zero_bit", "_find_next_and_bit",
              "_find_next_andnot_bit", "__find_nth_bit", "__find_nth_and_bit",
              "__find_nth_andnot_bit"},
             true)
      .Default(false);
}

llvm::Expected<uint64_t> KernelServices::bitmapCall(ExecutionBackend &CPU,
                                                    const IntegerABI &ABI,
                                                    llvm::StringRef Name,
                                                    uint64_t A, uint64_t B,
                                                    uint64_t C) {
  if (Name == "bitmap_parse") {
    auto SP = CPU.readRegister(ABI.info().StackPointer);
    if (!SP)
      return SP.takeError();
    auto Bits = ABI.readArgument(CPU, (*SP)[0], 3);
    if (!Bits)
      return Bits.takeError();
    return parseBitmap(*this, CPU, A, uint32_t(B), C, uint32_t(*Bits));
  }
  if (Name == "__bitmap_set" || Name == "__bitmap_clear")
    return changeBitmap(CPU, Transferred, A, uint32_t(B), uint32_t(C),
                        Name == "__bitmap_set");
  if (Name.starts_with("__bitmap_weight"))
    return bitmapWeight(CPU, Transferred, Name, A, B, C);

  Search Q{A, B};
  const bool Nth = Name.starts_with("__find_nth_");
  // Unlike the three-argument helpers, the Linux 5.15 export takes
  // (left, optional right, bits, start, invert, swap). The second argument
  // alone cannot reliably distinguish a guest address from a bit count.
  if (Name == "_find_next_bit" && !Bitmap.NextBitArgs)
    return failure("_find_next_bit requires gki or bitmap_abi.next_bit_args");
  const bool Combined = Name == "_find_next_bit" && Bitmap.NextBitArgs == 6;
  const bool Pair = Name.ends_with("_and_bit") || Name.ends_with("_andnot_bit");
  if (Combined || Pair) {
    if (Pair || B)
      Q.Other = B;
    Q.Bits = C;
    Q.InvertOther = Name.ends_with("_andnot_bit");
  }
  if (Name.ends_with("_zero_bit"))
    Q.Invert = ABI.info().wordMax();
  if (!Name.contains("_first_")) {
    uint64_t Position = C;
    if (Combined || Pair) {
      auto SP = CPU.readRegister(ABI.info().StackPointer);
      if (!SP)
        return SP.takeError();
      auto Arg = ABI.readArgument(CPU, (*SP)[0], 3);
      if (!Arg)
        return Arg.takeError();
      Position = *Arg;
      if (Combined) {
        auto Invert = ABI.readArgument(CPU, (*SP)[0], 4);
        if (!Invert)
          return Invert.takeError();
        auto Swap = ABI.readArgument(CPU, (*SP)[0], 5);
        if (!Swap)
          return Swap.takeError();
        Q.Invert = *Invert;
        Q.Swap = *Swap != 0;
      }
    }
    if (Nth)
      Q.Rank = Position;
    else
      Q.Start = Position;
  }
  return findBit(CPU, Transferred, Q, Bitmap.ClampNth);
}
} // namespace neverd::emulation::linux_supervisor

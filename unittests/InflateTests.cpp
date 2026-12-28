//===- InflateTests.cpp - Expanding zlib streams of known size ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// inflateZlib() on what zlib compresses at every level, strategy and window,
/// and on the same streams damaged: it takes and refuses the ones that
/// zlib's uncompress() does, and what it takes expands to the same bytes.
/// Streams laid out by hand have the codes that zlib never writes.
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/support/AppleCompression.h"
#include "neverd/support/Inflate.h"

#include <algorithm>
#include <cstdint>
#include <random>
#include <string_view>
#include <vector>
#include <zlib.h>

using namespace neverd::compression;

namespace {

using Bytes = std::vector<uint8_t>;

/// Numbers that are the same with every standard library.
class Numbers {
public:
  uint32_t below(size_t Bound) {
    return static_cast<uint32_t>(Engine() % Bound);
  }

private:
  std::mt19937 Engine{20261227};
};

enum class Content { Noise, FewSymbols, Words, NearRepeats, Runs, FarRepeats };
constexpr Content Contents[] = {Content::Noise, Content::FewSymbols,
                                Content::Words, Content::NearRepeats,
                                Content::Runs,  Content::FarRepeats};

Bytes make(Content Kind, size_t Size, Numbers &Next) {
  Bytes Out(Size);
  constexpr std::string_view Text = "the return of the native int ";
  constexpr size_t Window = 32768;
  for (size_t I = 0; I < Size; ++I)
    switch (Kind) {
    case Content::Noise:
      Out[I] = static_cast<uint8_t>(Next.below(256));
      break;
    case Content::FewSymbols:
      Out[I] = static_cast<uint8_t>(Next.below(4));
      break;
    case Content::Words:
      Out[I] = static_cast<uint8_t>(Text[Next.below(Text.size())]);
      break;
    case Content::NearRepeats:
      Out[I] = I && Next.below(8)
                   ? Out[I - 1 - Next.below(std::min<size_t>(I, 20))]
                   : static_cast<uint8_t>(Next.below(256));
      break;
    case Content::Runs:
      Out[I] = I && Next.below(400) ? Out[I - 1]
                                    : static_cast<uint8_t>(Next.below(256));
      break;
    case Content::FarRepeats:
      Out[I] = I >= Window && Next.below(300)
                   ? Out[I - Window]
                   : static_cast<uint8_t>(Next.below(256));
      break;
    }
  return Out;
}

Bytes compressed(const Bytes &Plain, int Level, int Strategy, int WindowBits,
                 int Memory) {
  z_stream Stream{};
  EXPECT_EQ(
      deflateInit2(&Stream, Level, Z_DEFLATED, WindowBits, Memory, Strategy),
      Z_OK);
  Bytes Out(deflateBound(&Stream, static_cast<uLong>(Plain.size())));
  Stream.next_in = const_cast<Bytef *>(Plain.data());
  Stream.avail_in = static_cast<uInt>(Plain.size());
  Stream.next_out = Out.data();
  Stream.avail_out = static_cast<uInt>(Out.size());
  EXPECT_EQ(deflate(&Stream, Z_FINISH), Z_STREAM_END);
  Out.resize(Stream.total_out);
  deflateEnd(&Stream);
  return Out;
}

/// What zlib makes of \p Stream, where it expands to all of \p Out.
bool expandedByZlib(const Bytes &Stream, Bytes &Out) {
  uLongf Size = static_cast<uLongf>(Out.size());
  return uncompress(Out.data(), &Size, Stream.data(),
                    static_cast<uLong>(Stream.size())) == Z_OK &&
         Size == Out.size();
}

/// Writes a stream bit by bit, as RFC 1951 lays its fields out.
class StreamWriter {
public:
  StreamWriter() : Out{0x78, 0x01} {}
  /// A number, its lowest bit first.
  StreamWriter &bits(unsigned Value, unsigned Count) {
    for (unsigned I = 0; I < Count; ++I)
      bit(Value >> I & 1);
    return *this;
  }
  /// A code word, its highest bit first.
  StreamWriter &word(unsigned Value, unsigned Count) {
    for (unsigned I = Count; I; --I)
      bit(Value >> (I - 1) & 1);
    return *this;
  }
  /// The stream, with the checksum of what it should expand to.
  Bytes end(const Bytes &Plain) {
    const uint32_t Sum = adler32(Plain);
    for (int Shift = 24; Shift >= 0; Shift -= 8)
      Out.push_back(static_cast<uint8_t>(Sum >> Shift));
    return Out;
  }

private:
  void bit(unsigned Value) {
    if (Used == 0)
      Out.push_back(0);
    Out.back() |= static_cast<uint8_t>(Value << Used);
    Used = (Used + 1) % 8;
  }
  Bytes Out;
  unsigned Used = 0;
};

/// The start of a last block with its own codes, whose code of lengths gives
/// 0, 1, 2 and 18 two bits each: of 257 literals and \p Distances distances.
StreamWriter ownCodes(unsigned Distances) {
  StreamWriter Out;
  Out.bits(1, 1).bits(2, 2);
  Out.bits(0, 5).bits(Distances - 1, 5).bits(14, 4);
  // In their order: 16 17 18 0 8 7 9 6 10 5 11 4 12 3 13 2 14 1.
  for (const unsigned Length :
       {0, 0, 2, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 2})
    Out.bits(Length, 3);
  return Out;
}
constexpr unsigned WordOf0 = 0, WordOf1 = 1, WordOf2 = 2, WordOf18 = 3;

/// Both take \p Stream for \p Plain, or both refuse it.
void expectSame(const Bytes &Stream, const Bytes &Plain, bool Taken) {
  Bytes Zlib(Plain.size()), Here(Plain.size());
  EXPECT_EQ(expandedByZlib(Stream, Zlib), Taken);
  EXPECT_EQ(inflateZlib(Stream, Here), Taken);
  if (Taken) {
    EXPECT_EQ(Zlib, Plain);
    EXPECT_EQ(Here, Plain);
  }
}

TEST(InflateZlib, ExpandsWhatZlibCompresses) {
  Numbers Next;
  for (const Content Kind : Contents)
    for (const size_t Size : {1, 40, 700, 5000, 150000})
      for (int Level = 0; Level <= 9; Level += 3)
        for (const int Strategy :
             {Z_DEFAULT_STRATEGY, Z_FILTERED, Z_HUFFMAN_ONLY, Z_RLE, Z_FIXED}) {
          const Bytes Plain = make(Kind, Size, Next);
          const Bytes Stream = compressed(Plain, Level, Strategy,
                                          9 + Next.below(7), 1 + Next.below(9));
          Bytes Out(Size);
          ASSERT_TRUE(inflateZlib(Stream, Out))
              << "content " << static_cast<int>(Kind) << " size " << Size
              << " level " << Level << " strategy " << Strategy;
          ASSERT_EQ(Out, Plain);
        }
}

TEST(InflateZlib, TakesAndRefusesTheDamagedStreamsZlibDoes) {
  Numbers Next;
  size_t Taken = 0, Refused = 0;
  for (int Round = 0; Round < 600; ++Round) {
    const Bytes Plain = make(Contents[Next.below(std::size(Contents))],
                             1 + Next.below(Round % 50 ? 1500 : 60000), Next);
    const Bytes Whole = compressed(Plain, Next.below(10), Next.below(5),
                                   9 + Next.below(7), 1 + Next.below(9));
    for (int Damage = 0; Damage < 30; ++Damage) {
      Bytes Stream = Whole;
      size_t Size = Plain.size();
      switch (Next.below(5)) {
      case 0:
        Stream.resize(Next.below(Stream.size()));
        break;
      case 1:
        for (unsigned Times = 1 + Next.below(3); Times; --Times)
          Stream[Next.below(Stream.size())] ^=
              static_cast<uint8_t>(1u << Next.below(8));
        break;
      case 2:
        // Where a block states its codes.
        Stream[Next.below(std::min<size_t>(Stream.size(), 40))] =
            static_cast<uint8_t>(Next.below(256));
        break;
      case 3:
        Stream[Next.below(Stream.size())] =
            static_cast<uint8_t>(Next.below(256));
        break;
      default:
        Size += 1 + Next.below(3);
        break;
      }
      Bytes Zlib(Size), Here(Size);
      const bool Expected = expandedByZlib(Stream, Zlib);
      ASSERT_EQ(inflateZlib(Stream, Here), Expected)
          << "round " << Round << " damage " << Damage;
      if (Expected)
        ASSERT_EQ(Here, Zlib);
      ++(Expected ? Taken : Refused);
    }
  }
  EXPECT_GT(Taken, 20u);
  EXPECT_GT(Refused, 10000u);
}

TEST(InflateZlib, ExpandsToAllOfItsRoomOrFails) {
  const Bytes Plain(1000, 7);
  Bytes Stream = compressed(Plain, 6, Z_DEFAULT_STRATEGY, 15, 8);
  Bytes Out(Plain.size());
  EXPECT_TRUE(inflateZlib(Stream, Out));
  for (const size_t Size : {0, 1, 999, 1001, 5000}) {
    Bytes Other(Size);
    EXPECT_FALSE(inflateZlib(Stream, Other)) << Size;
  }
  EXPECT_FALSE(inflateZlib({}, Out));
  // What follows the stream is none of its business.
  Stream.insert(Stream.end(), 20, 0xff);
  EXPECT_TRUE(inflateZlib(Stream, Out));
  EXPECT_EQ(Out, Plain);
  const Bytes Nothing = compressed({}, 6, Z_DEFAULT_STRATEGY, 15, 8);
  EXPECT_TRUE(inflateZlib(Nothing, {}));
}

TEST(InflateZlib, ReadsTheCodesAStreamMayState) {
  // 65 has the word 0 and the end of the block 1, and there is no distance.
  const auto Literals = [](StreamWriter &Out, unsigned WordOfEnd) {
    Out.word(WordOf18, 2).bits(65 - 11, 7).word(WordOf1, 2);
    Out.word(WordOf18, 2).bits(127, 7).word(WordOf18, 2).bits(52 - 11, 7);
    Out.word(WordOfEnd, 2);
  };
  const Bytes Plain(5, 65);
  StreamWriter None = ownCodes(1);
  Literals(None, WordOf1);
  None.word(WordOf0, 2).word(0, 5).word(1, 1);
  expectSame(None.end(Plain), Plain, true);

  // No word for the end of the block.
  StreamWriter Endless = ownCodes(1);
  Literals(Endless, WordOf0);
  Endless.word(WordOf0, 2).word(0, 5).word(1, 1);
  expectSame(Endless.end(Plain), Plain, false);

  // Fewer words than there is room for.
  StreamWriter Partial = ownCodes(1);
  Literals(Partial, WordOf2);
  Partial.word(WordOf0, 2).word(0, 5).word(2, 2);
  expectSame(Partial.end(Plain), Plain, false);

  // Three distances of one bit.
  StreamWriter TooMany = ownCodes(3);
  Literals(TooMany, WordOf1);
  for (int I = 0; I < 3; ++I)
    TooMany.word(WordOf1, 2);
  TooMany.word(0, 5).word(1, 1);
  expectSame(TooMany.end(Plain), Plain, false);
}

TEST(InflateZlib, ReadsAMatchOfTheFixedCodes) {
  // 'a', then a length of 3 to 258 at a distance of 1 or 2.
  const auto Match = [](unsigned Length, unsigned LengthBits,
                        unsigned Distance) {
    StreamWriter Out;
    Out.bits(1, 1).bits(1, 2).word(0x30 + 'a', 8);
    Out.word(Length, LengthBits).word(Distance, 5).word(0, 7);
    return Out;
  };
  expectSame(Match(1, 7, 0).end(Bytes(4, 'a')), Bytes(4, 'a'), true);
  expectSame(Match(0xc5, 8, 0).end(Bytes(259, 'a')), Bytes(259, 'a'), true);
  // From before the first byte.
  expectSame(Match(1, 7, 1).end(Bytes(4, 'a')), Bytes(4, 'a'), false);
  // The lengths and distances that no stream may use.
  expectSame(Match(0xc6, 8, 0).end(Bytes(259, 'a')), Bytes(259, 'a'), false);
  expectSame(Match(1, 7, 30).end(Bytes(4, 'a')), Bytes(4, 'a'), false);
}

TEST(InflateZlib, ChecksumGoesOnFromAnother) {
  Numbers Next;
  const Bytes All = make(Content::Noise, 20000, Next);
  const Bytes High(20000, 0xff);
  for (const Bytes &Data : {All, High})
    for (const size_t At : {0, 1, 31, 32, 5552, 5553, 12345, 20000}) {
      const llvm::ArrayRef<uint8_t> Whole(Data);
      const uint32_t Expected =
          static_cast<uint32_t>(::adler32_z(1, Data.data(), Data.size()));
      EXPECT_EQ(neverd::compression::adler32(
                    Whole.drop_front(At),
                    neverd::compression::adler32(Whole.take_front(At))),
                Expected);
    }
}

} // namespace

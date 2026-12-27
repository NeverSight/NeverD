//===- Inflate.cpp - Expand a zlib stream of known size -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/support/Inflate.h"

#include "neverd/support/AppleCompression.h"

#include "llvm/Support/Endian.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>

namespace neverd::compression {

namespace {

// The numbers of the format (RFC 1951, 3.2).
constexpr unsigned MaxCodeBits = 15;
constexpr unsigned LiteralSymbols = 288;
constexpr unsigned MaxLiteralCodes = 286;
constexpr unsigned EndOfBlock = 256;
constexpr unsigned DistanceSymbols = 32;
constexpr unsigned MaxDistanceCodes = 30;
constexpr unsigned LengthCodes = 19;
constexpr unsigned MaxLengthCodeBits = 7;
constexpr unsigned MaxMatch = 258;

/// What the next bits of the stream mean, found in a table by as many of
/// them as the table takes for its index: in its low byte all the bits that
/// belong to it, the code word and the number that follows it; above them the
/// bits of the code word alone; in its upper half a literal, the number that
/// the one in the stream is added to, or a place in the table.
using Entry = uint32_t;
constexpr unsigned WordShift = 8;
constexpr Entry WordMask = 0x1f;
constexpr unsigned ValueShift = 16;
constexpr Entry ValueMask = 0x7fff;
constexpr Entry Literal = Entry{1} << 31;
/// Neither a literal nor a number: with LongWord a code word longer than the
/// index, which goes on with WordMask's bits of index at the place given;
/// with BlockEnd the end of the block; and else no code word.
constexpr Entry Special = 1u << 15;
constexpr Entry LongWord = 1u << 14;
constexpr Entry BlockEnd = 1u << 13;

/// The bits a table is indexed by before its longer words, and the room of
/// those: a table for K more bits stands for at least K + 1 symbols, so that
/// all of them take the most room when they are as deep as they can be.
constexpr unsigned LiteralBits = 11;
constexpr unsigned DistanceBits = 8;
constexpr size_t roomFor(unsigned Bits, unsigned Symbols) {
  const unsigned Deepest = MaxCodeBits - Bits;
  return (size_t{1} << Bits) +
         (Symbols / (Deepest + 1) + 1) * (size_t{1} << Deepest);
}

struct Tables {
  std::array<Entry, roomFor(LiteralBits, LiteralSymbols)> Literals;
  std::array<Entry, roomFor(DistanceBits, DistanceSymbols)> Distances;
};

/// The meaning of each symbol, without the bits of its code word.
constexpr std::array<Entry, LiteralSymbols> LiteralMeaning = [] {
  std::array<Entry, LiteralSymbols> Meaning{};
  for (unsigned S = 0; S < EndOfBlock; ++S)
    Meaning[S] = Literal | S << ValueShift;
  Meaning[EndOfBlock] = Special | BlockEnd;
  // Lengths from 3 on: eight without more bits, then four to each number of
  // them. The last symbol is 258 alone.
  unsigned Length = 3;
  for (unsigned S = EndOfBlock + 1; S < MaxLiteralCodes - 1; ++S) {
    const unsigned Place = S - EndOfBlock - 1;
    const unsigned More = Place < 8 ? 0 : Place / 4 - 1;
    Meaning[S] = Length << ValueShift | More;
    Length += 1u << More;
  }
  Meaning[MaxLiteralCodes - 1] = MaxMatch << ValueShift;
  for (unsigned S = MaxLiteralCodes; S < LiteralSymbols; ++S)
    Meaning[S] = Special;
  return Meaning;
}();

constexpr std::array<Entry, DistanceSymbols> DistanceMeaning = [] {
  std::array<Entry, DistanceSymbols> Meaning{};
  // Distances from 1 on: four without more bits, then two to each number.
  unsigned Distance = 1;
  for (unsigned S = 0; S < MaxDistanceCodes; ++S) {
    const unsigned More = S < 4 ? 0 : S / 2 - 1;
    Meaning[S] = Distance << ValueShift | More;
    Distance += 1u << More;
  }
  for (unsigned S = MaxDistanceCodes; S < DistanceSymbols; ++S)
    Meaning[S] = Special;
  return Meaning;
}();

constexpr std::array<Entry, LengthCodes> LengthMeaning = [] {
  std::array<Entry, LengthCodes> Meaning{};
  for (unsigned S = 0; S < LengthCodes; ++S)
    Meaning[S] = S << ValueShift;
  return Meaning;
}();

constexpr uint64_t lowBits(unsigned Count) {
  return (uint64_t{1} << Count) - 1;
}

/// The number an entry stands for, with the bits of \p Bits that follow its
/// code word.
inline unsigned number(Entry E, uint64_t Bits) {
  return (E >> ValueShift) + static_cast<unsigned>((Bits & lowBits(E & 0xff)) >>
                                                   (E >> WordShift & WordMask));
}

/// Fills \p Table for the canonical code whose symbols have code words of
/// \p Lengths bits, zero for a symbol without one. False when the lengths
/// give no code: more words than there is room for, or fewer, unless there
/// is but one, of one bit, or none and \p MayBePartial.
bool fillTable(llvm::ArrayRef<uint8_t> Lengths, const Entry *Meaning,
               unsigned IndexBits, bool MayBePartial,
               llvm::MutableArrayRef<Entry> Table) {
  std::array<uint16_t, MaxCodeBits + 1> Count{};
  for (const uint8_t Length : Lengths)
    ++Count[Length];
  int Free = 1;
  unsigned Longest = 0;
  for (unsigned Bits = 1; Bits <= MaxCodeBits; ++Bits) {
    Free = 2 * Free - Count[Bits];
    if (Free < 0)
      return false;
    if (Count[Bits])
      Longest = Bits;
  }
  if (Free > 0) {
    if (!MayBePartial || Longest > 1)
      return false;
    std::fill_n(Table.begin(), size_t{1} << IndexBits, Special);
  }

  // The symbols by length, those of a length in their own order.
  std::array<uint16_t, MaxCodeBits + 2> Place{};
  for (unsigned Bits = 1; Bits <= MaxCodeBits; ++Bits)
    Place[Bits + 1] = Place[Bits] + Count[Bits];
  std::array<uint16_t, LiteralSymbols> Sorted;
  for (unsigned S = 0; S < Lengths.size(); ++S)
    if (Lengths[S])
      Sorted[Place[Lengths[S]]++] = static_cast<uint16_t>(S);

  // Code words are read from their first bit on, which is the lowest one of
  // the index: Word is the next one that way round.
  uint32_t Word = 0;
  const uint16_t *Symbol = Sorted.data();
  const auto Next = [&](unsigned Bits) {
    uint32_t Bit = uint32_t{1} << (Bits - 1);
    while (Word & Bit) {
      Word ^= Bit;
      Bit >>= 1;
    }
    Word |= Bit;
  };
  const size_t Index = size_t{1} << IndexBits;
  for (unsigned Bits = 1; Bits <= std::min(Longest, IndexBits); ++Bits)
    for (unsigned N = Count[Bits]; N; --N) {
      const Entry E = Meaning[*Symbol++] + (Bits | Bits << WordShift);
      for (size_t I = Word; I < Index; I += size_t{1} << Bits)
        Table[I] = E;
      Next(Bits);
    }
  size_t End = Index;
  size_t Start = 0;
  unsigned More = 0;
  uint32_t Prefix = UINT32_MAX;
  for (unsigned Bits = IndexBits + 1; Bits <= Longest; ++Bits)
    for (; Count[Bits]; --Count[Bits]) {
      if ((Word & (Index - 1)) != Prefix) {
        // A table for all the words that go on from here: as deep as the
        // longest of them, which are the next ones there are.
        Prefix = Word & (Index - 1);
        More = Bits - IndexBits;
        for (int Room = 1 << More; IndexBits + More < Longest; ++More) {
          Room -= Count[IndexBits + More];
          if (Room <= 0)
            break;
          Room *= 2;
        }
        Start = End;
        End += size_t{1} << More;
        if (End > Table.size())
          return false;
        Table[Prefix] = static_cast<Entry>(Start << ValueShift) | Special |
                        LongWord | More << WordShift | IndexBits;
      }
      const unsigned Rest = Bits - IndexBits;
      const Entry E = Meaning[*Symbol++] + (Rest | Rest << WordShift);
      for (size_t I = Word >> IndexBits; I < size_t{1} << More;
           I += size_t{1} << Rest)
        Table[Start + I] = E;
      Next(Bits);
    }
  return true;
}

class Inflater {
public:
  Inflater(llvm::ArrayRef<uint8_t> Stream, llvm::MutableArrayRef<uint8_t> Room)
      : In(Stream.begin()), InEnd(Stream.end()), Begin(Room.begin()),
        Out(Room.begin()), OutEnd(Room.end()) {}

  bool run();

private:
  /// Has 57 bits at hand, or all there are: past the end of the stream zeros
  /// stand for them, and Missing counts their bytes.
  void refill() {
    for (; Count <= 56; Count += 8)
      if (In != InEnd)
        Bits |= uint64_t{*In++} << Count;
      else
        ++Missing;
  }
  unsigned take(unsigned N) {
    const unsigned Value = static_cast<unsigned>(Bits & lowBits(N));
    Bits >>= N;
    Count -= N;
    return Value;
  }
  /// Goes on at the next whole byte of the stream; false when that lies past
  /// its end.
  bool alignToByte() {
    const unsigned Unread = Count / 8;
    if (Missing > Unread)
      return false;
    In -= Unread - Missing;
    Bits = Count = Missing = 0;
    return true;
  }

  bool storedBlock();
  bool readCodes();
  bool codedBlock();
  bool codedBlockTail();

  const uint8_t *In;
  const uint8_t *const InEnd;
  uint8_t *const Begin;
  uint8_t *Out;
  uint8_t *const OutEnd;
  uint64_t Bits = 0;
  unsigned Count = 0;
  unsigned Missing = 0;
  Tables T;
};

bool Inflater::storedBlock() {
  if (!alignToByte() || InEnd - In < 4)
    return false;
  const size_t Size = llvm::support::endian::read16le(In);
  if ((Size ^ llvm::support::endian::read16le(In + 2)) != 0xffff)
    return false;
  In += 4;
  if (static_cast<size_t>(InEnd - In) < Size ||
      static_cast<size_t>(OutEnd - Out) < Size)
    return false;
  std::copy_n(In, Size, Out);
  In += Size;
  Out += Size;
  return true;
}

/// Reads the codes of a block that states its own.
bool Inflater::readCodes() {
  refill();
  const unsigned Literals = take(5) + 257;
  const unsigned Distances = take(5) + 1;
  const unsigned Given = take(4) + 4;
  if (Literals > MaxLiteralCodes || Distances > MaxDistanceCodes)
    return false;
  static constexpr uint8_t Order[LengthCodes] = {
      16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
  std::array<uint8_t, LengthCodes> OfLengths{};
  for (unsigned I = 0; I < Given; ++I) {
    if (Count < 3)
      refill();
    OfLengths[Order[I]] = static_cast<uint8_t>(take(3));
  }
  std::array<Entry, size_t{1} << MaxLengthCodeBits> Words;
  if (!fillTable(OfLengths, LengthMeaning.data(), MaxLengthCodeBits,
                 /*MayBePartial=*/false, Words))
    return false;
  // The lengths of both codes run on from one to the other.
  std::array<uint8_t, MaxLiteralCodes + MaxDistanceCodes> Lengths;
  for (unsigned I = 0; I < Literals + Distances;) {
    refill();
    const Entry E = Words[Bits & lowBits(MaxLengthCodeBits)];
    take(E & 0xff);
    const unsigned Symbol = E >> ValueShift;
    if (Symbol < 16) {
      Lengths[I++] = static_cast<uint8_t>(Symbol);
      continue;
    }
    uint8_t Length = 0;
    unsigned Times;
    if (Symbol == 16) {
      if (I == 0)
        return false;
      Length = Lengths[I - 1];
      Times = 3 + take(2);
    } else {
      Times = Symbol == 17 ? 3 + take(3) : 11 + take(7);
    }
    if (Times > Literals + Distances - I)
      return false;
    std::fill_n(Lengths.begin() + I, Times, Length);
    I += Times;
  }
  const llvm::ArrayRef<uint8_t> All(Lengths);
  return Lengths[EndOfBlock] != 0 &&
         fillTable(All.take_front(Literals), LiteralMeaning.data(), LiteralBits,
                   /*MayBePartial=*/true, T.Literals) &&
         fillTable(All.slice(Literals, Distances), DistanceMeaning.data(),
                   DistanceBits, /*MayBePartial=*/true, T.Distances);
}

/// Copies \p Length bytes from \p Distance bytes before \p To, which may
/// write up to a chunk past them.
inline void copyMatch(uint8_t *To, size_t Distance, size_t Length) {
  const uint8_t *From = To - Distance;
  uint8_t *const End = To + Length;
  constexpr size_t Word = 8;
  const auto CopyWord = [&](size_t Step) {
    uint64_t Bytes;
    std::memcpy(&Bytes, From, Word);
    std::memcpy(To, &Bytes, Word);
    To += Step;
    From += Step;
  };
  if (Distance >= Word) {
    // Most matches are no longer than two words.
    do {
      CopyWord(Word);
      CopyWord(Word);
    } while (To < End);
  } else if (Distance == 1) {
    std::memset(To, *From, Length);
  } else {
    // Words that repeat are each written over what the one before wrote
    // past the distance.
    do
      CopyWord(Distance);
    while (To < End);
  }
}

/// Reads a block's literals and matches, without asking for each whether
/// there are bytes left to read and to write, as long as there are plenty.
bool Inflater::codedBlock() {
  // What one round of the loop reads and writes at most, and what its loads
  // and stores reach over that.
  constexpr ptrdiff_t InputOfRound = 32;
  constexpr ptrdiff_t OutputOfRound = MaxMatch + 32;
  if (InEnd - In < InputOfRound || OutEnd - Out < OutputOfRound)
    return codedBlockTail();
  const uint8_t *const LastIn = InEnd - InputOfRound;
  uint8_t *const LastOut = OutEnd - OutputOfRound;
  const Entry *const Literals = T.Literals.data();
  const Entry *const Distances = T.Distances.data();
  const uint8_t *From = In;
  uint8_t *To = Out;
  uint64_t B = Bits;
  unsigned N = Count;
  // Whole bytes that do not fit are read again the next time, over the same
  // bits: B may have them above its N bits.
  const auto Refill = [&] {
    B |= llvm::support::endian::read64le(From) << N;
    From += (63 - N) >> 3;
    N |= 56;
  };
  const auto Take = [&](Entry E) {
    B >>= E & 0xff;
    N -= E & 0xff;
  };
  const auto Find = [&] { return Literals[B & lowBits(LiteralBits)]; };
  const auto IsLiteral = [](Entry E) { return static_cast<int32_t>(E) < 0; };
  const auto Write = [&](Entry E) {
    *To++ = static_cast<uint8_t>(E >> ValueShift);
  };
  bool Ended = false;
  Refill();
  Entry E = Find();
  do {
    // 56 bits hold three literals of the index and one length: the bits of
    // a distance are read after them.
    if (IsLiteral(E)) {
      Take(E);
      Write(E);
      E = Find();
      if (IsLiteral(E)) {
        Take(E);
        Write(E);
        E = Find();
        if (IsLiteral(E)) {
          Take(E);
          Write(E);
          Refill();
          E = Find();
          continue;
        }
      }
    }
    if (E & Special) {
      if (E & LongWord) {
        Take(E);
        E = Literals[(E >> ValueShift & ValueMask) +
                     (B & lowBits(E >> WordShift & WordMask))];
        if (IsLiteral(E)) {
          Take(E);
          Write(E);
          Refill();
          E = Find();
          continue;
        }
      }
      if (E & Special) {
        if (!(E & BlockEnd))
          return false;
        Take(E);
        Ended = true;
        break;
      }
    }
    const unsigned Length = number(E, B);
    Take(E);
    Refill();
    E = Distances[B & lowBits(DistanceBits)];
    if (E & Special) {
      if (!(E & LongWord))
        return false;
      Take(E);
      E = Distances[(E >> ValueShift) +
                    (B & lowBits(E >> WordShift & WordMask))];
      if (E & Special)
        return false;
    }
    const size_t Distance = number(E, B);
    Take(E);
    if (Distance > static_cast<size_t>(To - Begin))
      return false;
    uint8_t *const At = To;
    To += Length;
    // The next entry is looked up while the bytes are copied.
    Refill();
    E = Find();
    copyMatch(At, Distance, Length);
  } while (From < LastIn && To < LastOut);
  In = From;
  Out = To;
  Bits = B & lowBits(N);
  Count = N;
  return Ended || codedBlockTail();
}

/// The same for the last bytes of the stream or of the room.
bool Inflater::codedBlockTail() {
  for (;;) {
    refill();
    Entry E = T.Literals[Bits & lowBits(LiteralBits)];
    if (E & Special && E & LongWord) {
      take(E & 0xff);
      E = T.Literals[(E >> ValueShift) +
                     (Bits & lowBits(E >> WordShift & WordMask))];
    }
    if (E & Literal) {
      if (Out == OutEnd)
        return false;
      take(E & 0xff);
      *Out++ = static_cast<uint8_t>(E >> ValueShift);
      continue;
    }
    if (E & Special) {
      take(E & 0xff);
      return E & BlockEnd;
    }
    const unsigned Length = number(E, Bits);
    take(E & 0xff);
    E = T.Distances[Bits & lowBits(DistanceBits)];
    if (E & Special) {
      if (!(E & LongWord))
        return false;
      take(E & 0xff);
      E = T.Distances[(E >> ValueShift) +
                      (Bits & lowBits(E >> WordShift & WordMask))];
      if (E & Special)
        return false;
    }
    const size_t Distance = number(E, Bits);
    take(E & 0xff);
    if (Distance > static_cast<size_t>(Out - Begin) ||
        Length > static_cast<size_t>(OutEnd - Out))
      return false;
    for (unsigned I = 0; I < Length; ++I, ++Out)
      *Out = *(Out - Distance);
  }
}

bool Inflater::run() {
  // The two bytes of the header: deflate with a window of 32 KB at most, no
  // preset dictionary, and a sum that is a multiple of 31.
  if (InEnd - In < 2)
    return false;
  const unsigned Header = llvm::support::endian::read16be(In);
  In += 2;
  if ((Header & 0x8f00) != 0x0800 || Header & 0x20 || Header % 31 != 0)
    return false;
  uint32_t Sum = 1;
  for (bool Last = false; !Last;) {
    uint8_t *const Start = Out;
    refill();
    Last = take(1);
    const unsigned Kind = take(2);
    if (Kind == 0) {
      if (!storedBlock())
        return false;
    } else if (Kind == 1) {
      std::array<uint8_t, LiteralSymbols> Lengths;
      std::fill_n(Lengths.begin(), 144, 8);
      std::fill_n(Lengths.begin() + 144, 112, 9);
      std::fill_n(Lengths.begin() + 256, 24, 7);
      std::fill_n(Lengths.begin() + 280, 8, 8);
      std::array<uint8_t, DistanceSymbols> OfDistances;
      OfDistances.fill(5);
      if (!fillTable(Lengths, LiteralMeaning.data(), LiteralBits, false,
                     T.Literals) ||
          !fillTable(OfDistances, DistanceMeaning.data(), DistanceBits, false,
                     T.Distances) ||
          !codedBlock())
        return false;
    } else if (Kind != 2 || !readCodes() || !codedBlock()) {
      return false;
    }
    // While the block's bytes are still near.
    Sum = adler32(llvm::ArrayRef<uint8_t>(Start, Out), Sum);
  }
  return Out == OutEnd && alignToByte() && InEnd - In >= 4 &&
         llvm::support::endian::read32be(In) == Sum;
}

} // namespace

bool inflateZlib(llvm::ArrayRef<uint8_t> Stream,
                 llvm::MutableArrayRef<uint8_t> Out) {
  return Inflater(Stream, Out).run();
}

} // namespace neverd::compression

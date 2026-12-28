//===- AppleCompression.cpp - Apple's compression formats -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// LZFSE, LZVN and LZSS decoders. LZFSE and LZVN follow the format of
/// Apple's reference implementation (github.com/lzfse/lzfse, release 1.0):
/// its block headers, the prefix code of a v2 header's frequency tables,
/// the finite-state entropy tables built from those frequencies, the bit
/// stream read backward from a payload's end, the base values and extra
/// bits of literal lengths, match lengths and distances, and the opcodes of
/// LZVN. LZSS is Okumura's coder as Apple's boot loaders use it. Where the
/// reference only asserts (a state past its table, a match before the
/// output's start, a block that decodes to another size than it says),
/// these decoders fail.
///
//===----------------------------------------------------------------------===//

#include "neverd/support/AppleCompression.h"

#include "neverd/support/ByteScan.h"

#include "llvm/ADT/Twine.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"

#include <array>
#include <cstring>

namespace neverd::compression {
namespace {

using llvm::support::endian::read16le;
using llvm::support::endian::read32le;
using llvm::support::endian::read64le;

llvm::Error failure(const llvm::Twine &Message) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(), Message);
}

// The magic numbers that start each kind of LZFSE block, little-endian.
constexpr uint32_t kEndMagic = 0x24787662;  // "bvx$"
constexpr uint32_t kRawMagic = 0x2d787662;  // "bvx-"
constexpr uint32_t kV1Magic = 0x31787662;   // "bvx1"
constexpr uint32_t kV2Magic = 0x32787662;   // "bvx2"
constexpr uint32_t kLZVNMagic = 0x6e787662; // "bvxn"

// The symbols and states of the four streams of an LZFSE block.
constexpr unsigned kLSymbols = 20, kMSymbols = 20, kDSymbols = 64;
constexpr unsigned kLiteralSymbols = 256;
constexpr unsigned kLStates = 64, kMStates = 64, kDStates = 256;
constexpr unsigned kLiteralStates = 1024;
constexpr unsigned kFrequencies =
    kLSymbols + kMSymbols + kDSymbols + kLiteralSymbols;
constexpr uint32_t kMaxBlockMatches = 10000;
constexpr uint32_t kMaxBlockLiterals = 4 * kMaxBlockMatches;
// A v2 header's fixed part, and a v1 header (its struct's size, padded).
constexpr size_t kV2FixedBytes = 32, kV1HeaderBytes = 772;

// The extra bits and base values of literal and match lengths: lengths
// below 16 are their symbols.
constexpr uint8_t kLExtra[kLSymbols] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                        0, 0, 0, 0, 0, 0, 2, 3, 5, 8};
constexpr int32_t kLBase[kLSymbols] = {0,  1,  2,  3,  4,  5,  6,  7,  8,  9,
                                       10, 11, 12, 13, 14, 15, 16, 20, 28, 60};
constexpr uint8_t kMExtra[kMSymbols] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                        0, 0, 0, 0, 0, 0, 3, 5, 8, 11};
constexpr int32_t kMBase[kMSymbols] = {0,  1,  2,  3,  4,  5,  6,  7,  8,  9,
                                       10, 11, 12, 13, 14, 15, 16, 24, 56, 312};

// A distance symbol S carries S / 4 extra bits; within each group of four
// its base advances by 2^(S / 4), each group starting past the last.
struct DistanceTables {
  std::array<uint8_t, kDSymbols> Extra{};
  std::array<int32_t, kDSymbols> Base{};
  DistanceTables() {
    int32_t Start = 0;
    for (unsigned Group = 0; Group < kDSymbols / 4; ++Group) {
      for (unsigned K = 0; K < 4; ++K) {
        Extra[Group * 4 + K] = uint8_t(Group);
        Base[Group * 4 + K] = Start + int32_t(K << Group);
      }
      Start += int32_t(4u << Group);
    }
  }
};
const DistanceTables &distances() {
  static const DistanceTables Tables;
  return Tables;
}

/// The bits of a payload, read backward from its end: each refill takes
/// whole bytes from below the ones read, into the low end of the
/// accumulator, and each read takes its bits from the high end.
class BitStream {
public:
  explicit BitStream(llvm::ArrayRef<uint8_t> In) : In(In) {}

  /// Start below byte \p End, where the topmost byte holds -\p Unused fewer
  /// bits than eight (\p Unused from -7 to 0), the stream's own bytes
  /// starting at \p Floor.
  llvm::Error start(size_t End, int Unused, size_t Floor) {
    if (Unused < -7 || Unused > 0)
      return failure("an LZFSE bit stream's count of unused bits is " +
                     llvm::Twine(Unused));
    const unsigned Bytes = Unused ? 8 : 7;
    if (End < Floor || End - Floor < Bytes)
      return failure("an LZFSE bit stream is shorter than its first word");
    Next = End - Bytes;
    Accum = 0;
    for (unsigned K = 0; K < Bytes; ++K)
      Accum |= uint64_t(In[Next + K]) << (8 * K);
    Count = unsigned(int(Bytes * 8) + Unused);
    if ((Accum >> Count) != 0)
      return failure("an LZFSE bit stream holds bits past its count");
    return llvm::Error::success();
  }

  /// Take whole bytes until 56 to 63 bits are held.
  llvm::Error fill() {
    const unsigned Bits = (63 - Count) & ~7u;
    if (!Bits)
      return llvm::Error::success();
    const unsigned Bytes = Bits / 8;
    if (Next < Bytes)
      return failure("an LZFSE bit stream runs past the start of its data");
    Next -= Bytes;
    uint64_t Incoming = 0;
    for (unsigned K = 0; K < Bytes; ++K)
      Incoming |= uint64_t(In[Next + K]) << (8 * K);
    Accum = (Accum << Bits) | Incoming;
    Count += Bits;
    return llvm::Error::success();
  }

  /// The next \p N bits; at most what a fill leaves (56), which no read
  /// between two fills exceeds.
  uint64_t pull(unsigned N) {
    if (N > Count) {
      Short = true;
      return 0;
    }
    Count -= N;
    const uint64_t Result = Accum >> Count;
    Accum &= Count ? ~uint64_t(0) >> (64 - Count) : 0;
    return Result;
  }

  bool short_() const { return Short; }

private:
  llvm::ArrayRef<uint8_t> In;
  size_t Next = 0;
  uint64_t Accum = 0;
  unsigned Count = 0;
  bool Short = false;
};

struct LiteralState {
  uint8_t Bits = 0, Symbol = 0;
  uint16_t Next = 0;
};
struct ValueState {
  uint8_t TotalBits = 0, ValueBits = 0;
  uint16_t Next = 0;
  int32_t Base = 0;
};

/// The states of a table of \p NStates (a power of two) from the symbols'
/// frequencies, which sum to at most \p NStates: symbol S of frequency F
/// owns F states after those of the symbols before it, the first J0 of
/// them reading K bits and the rest K - 1, where K brings F << K into
/// [NStates, 2 * NStates).
template <typename Fn>
void buildStates(unsigned NStates, llvm::ArrayRef<uint16_t> Frequencies,
                 Fn Fill) {
  const int NStatesZeros = llvm::countl_zero(uint32_t(NStates));
  unsigned At = 0;
  for (unsigned Symbol = 0; Symbol < Frequencies.size(); ++Symbol) {
    const unsigned F = Frequencies[Symbol];
    if (!F)
      continue;
    const int K = llvm::countl_zero(uint32_t(F)) - NStatesZeros;
    const int J0 = int((2 * NStates) >> K) - int(F);
    for (unsigned J = 0; J < F; ++J, ++At) {
      if (int(J) < J0)
        Fill(At, Symbol, unsigned(K), ((F + J) << K) - NStates);
      else
        Fill(At, Symbol, unsigned(K - 1), unsigned(int(J) - J0) << (K - 1));
    }
  }
}

/// What an LZFSE block header states, as a v1 header holds it.
struct BlockHeader {
  uint32_t RawBytes = 0, Literals = 0, Matches = 0;
  uint32_t LiteralPayload = 0, LMDPayload = 0;
  int32_t LiteralBits = 0, LMDBits = 0;
  uint16_t LiteralState[4] = {};
  uint16_t LState = 0, MState = 0, DState = 0;
  // L, M, D and literal frequencies, in that order.
  std::array<uint16_t, kFrequencies> Frequencies{};
  size_t HeaderBytes = 0;
};

/// The fields of a v2 header and its frequency tables, which a prefix code
/// packs: its low bits say how many bits a value takes and what it is.
llvm::Expected<BlockHeader> readV2Header(llvm::ArrayRef<uint8_t> B) {
  if (B.size() < kV2FixedBytes)
    return failure("an LZFSE block header runs past the stream");
  BlockHeader H;
  H.RawBytes = read32le(B.data() + 4);
  const uint64_t V0 = read64le(B.data() + 8), V1 = read64le(B.data() + 16),
                 V2 = read64le(B.data() + 24);
  const auto Field = [](uint64_t V, unsigned At, unsigned Bits) {
    return uint32_t((V >> At) & ((uint64_t(1) << Bits) - 1));
  };
  H.Literals = Field(V0, 0, 20);
  H.LiteralPayload = Field(V0, 20, 20);
  H.Matches = Field(V0, 40, 20);
  H.LiteralBits = int32_t(Field(V0, 60, 3)) - 7;
  for (unsigned K = 0; K < 4; ++K)
    H.LiteralState[K] = uint16_t(Field(V1, 10 * K, 10));
  H.LMDPayload = Field(V1, 40, 20);
  H.LMDBits = int32_t(Field(V1, 60, 3)) - 7;
  H.HeaderBytes = Field(V2, 0, 32);
  H.LState = uint16_t(Field(V2, 32, 10));
  H.MState = uint16_t(Field(V2, 42, 10));
  H.DState = uint16_t(Field(V2, 52, 10));
  if (H.HeaderBytes < kV2FixedBytes || H.HeaderBytes > B.size())
    return failure("an LZFSE block header of " + llvm::Twine(H.HeaderBytes) +
                   " bytes runs past the stream");
  // No tables at all is a header of its fixed part alone.
  size_t At = kV2FixedBytes;
  if (At == H.HeaderBytes)
    return H;
  uint32_t Accum = 0;
  unsigned Count = 0;
  for (unsigned I = 0; I < kFrequencies; ++I) {
    while (At < H.HeaderBytes && Count + 8 <= 32) {
      Accum |= uint32_t(B[At++]) << Count;
      Count += 8;
    }
    unsigned Bits, Value;
    if ((Accum & 1) == 0) {
      Bits = 2;
      Value = (Accum >> 1) & 1;
    } else if ((Accum & 3) == 1) {
      Bits = 3;
      Value = 2 + ((Accum >> 2) & 1);
    } else if ((Accum & 7) == 3) {
      Bits = 5;
      Value = 4 + ((Accum >> 3) & 3);
    } else if ((Accum & 15) == 7) {
      Bits = 8;
      Value = 8 + ((Accum >> 4) & 15);
    } else {
      Bits = 14;
      Value = 24 + ((Accum >> 4) & 0x3FF);
    }
    if (Bits > Count)
      return failure("an LZFSE block's frequency tables run past its header");
    H.Frequencies[I] = uint16_t(Value);
    Accum >>= Bits;
    Count -= Bits;
  }
  if (Count >= 8 || At != H.HeaderBytes)
    return failure("an LZFSE block's frequency tables end before its header");
  return H;
}

llvm::Expected<BlockHeader> readV1Header(llvm::ArrayRef<uint8_t> B) {
  if (B.size() < kV1HeaderBytes)
    return failure("an LZFSE block header runs past the stream");
  BlockHeader H;
  H.RawBytes = read32le(B.data() + 4);
  H.Literals = read32le(B.data() + 12);
  H.Matches = read32le(B.data() + 16);
  H.LiteralPayload = read32le(B.data() + 20);
  H.LMDPayload = read32le(B.data() + 24);
  if (uint64_t(H.LiteralPayload) + H.LMDPayload != read32le(B.data() + 8))
    return failure("an LZFSE block's payload size is not its two parts'");
  H.LiteralBits = int32_t(read32le(B.data() + 28));
  for (unsigned K = 0; K < 4; ++K)
    H.LiteralState[K] = read16le(B.data() + 32 + 2 * K);
  H.LMDBits = int32_t(read32le(B.data() + 40));
  H.LState = read16le(B.data() + 44);
  H.MState = read16le(B.data() + 46);
  H.DState = read16le(B.data() + 48);
  for (unsigned I = 0; I < kFrequencies; ++I)
    H.Frequencies[I] = read16le(B.data() + 50 + 2 * I);
  H.HeaderBytes = kV1HeaderBytes;
  return H;
}

/// Decode the LZFSE block at \p At, its header \p H read, onto \p Out.
llvm::Error decodeLZFSEBlock(llvm::ArrayRef<uint8_t> In, size_t At,
                             const BlockHeader &H, std::vector<uint8_t> &Out) {
  if (H.Literals > kMaxBlockLiterals || H.Matches > kMaxBlockMatches)
    return failure("an LZFSE block of " + llvm::Twine(H.Literals) +
                   " literals and " + llvm::Twine(H.Matches) +
                   " matches holds more than a block may");
  for (unsigned K = 0; K < 4; ++K)
    if (H.LiteralState[K] >= kLiteralStates)
      return failure("an LZFSE block's literal state lies past its table");
  if (H.LState >= kLStates || H.MState >= kMStates || H.DState >= kDStates)
    return failure("an LZFSE block's length or distance state lies past its "
                   "table");
  const llvm::ArrayRef<uint16_t> Frequencies(H.Frequencies);
  const llvm::ArrayRef<uint16_t> L = Frequencies.slice(0, kLSymbols),
                                 M = Frequencies.slice(kLSymbols, kMSymbols),
                                 D = Frequencies.slice(kLSymbols + kMSymbols,
                                                       kDSymbols),
                                 Lit = Frequencies.slice(kLSymbols + kMSymbols +
                                                         kDSymbols);
  for (auto [Table, States] :
       {std::pair{L, kLStates}, std::pair{M, kMStates}, std::pair{D, kDStates},
        std::pair{Lit, kLiteralStates}}) {
    unsigned Sum = 0;
    for (uint16_t F : Table)
      Sum += F;
    if (Sum > States)
      return failure("an LZFSE block's frequencies sum past their table");
  }
  const size_t Payload = At + H.HeaderBytes;
  const size_t LiteralEnd = Payload + H.LiteralPayload;
  const size_t LMDEnd = LiteralEnd + H.LMDPayload;
  if (LMDEnd > In.size())
    return failure("an LZFSE block's payload runs past the stream");

  // The literals, four interleaved streams of one table.
  std::array<LiteralState, kLiteralStates> LiteralTable{};
  buildStates(kLiteralStates, Lit,
              [&](unsigned S, unsigned Symbol, unsigned Bits, unsigned Next) {
                LiteralTable[S] = {uint8_t(Bits), uint8_t(Symbol),
                                   uint16_t(Next)};
              });
  const uint32_t Decoded = (H.Literals + 3) & ~3u;
  std::vector<uint8_t> Literals(Decoded);
  {
    BitStream Bits(In);
    if (llvm::Error E = Bits.start(LiteralEnd, H.LiteralBits, 0))
      return E;
    uint16_t State[4] = {H.LiteralState[0], H.LiteralState[1],
                         H.LiteralState[2], H.LiteralState[3]};
    for (uint32_t I = 0; I < Decoded; I += 4) {
      if (llvm::Error E = Bits.fill())
        return E;
      for (unsigned K = 0; K < 4; ++K) {
        const LiteralState &S = LiteralTable[State[K]];
        Literals[I + K] = S.Symbol;
        State[K] = uint16_t(S.Next + Bits.pull(S.Bits));
        if (State[K] >= kLiteralStates)
          return failure("an LZFSE literal stream reaches a state past its "
                         "table");
      }
    }
    if (Bits.short_())
      return failure("an LZFSE literal stream reads more bits than it holds");
  }

  // The literal lengths, match lengths and distances.
  std::array<ValueState, kLStates> LTable{};
  std::array<ValueState, kMStates> MTable{};
  std::array<ValueState, kDStates> DTable{};
  const auto Values = [](auto &Table, const uint8_t *Extra,
                         const int32_t *Base) {
    return [&Table, Extra, Base](unsigned S, unsigned Symbol, unsigned Bits,
                                 unsigned Next) {
      Table[S] = {uint8_t(Bits + Extra[Symbol]), Extra[Symbol], uint16_t(Next),
                  Base[Symbol]};
    };
  };
  buildStates(kLStates, L, Values(LTable, kLExtra, kLBase));
  buildStates(kMStates, M, Values(MTable, kMExtra, kMBase));
  buildStates(
      kDStates, D,
      Values(DTable, distances().Extra.data(), distances().Base.data()));
  BitStream Bits(In);
  if (llvm::Error E = Bits.start(LMDEnd, H.LMDBits, LiteralEnd))
    return E;
  const auto Value = [&](auto &Table, uint16_t &State, unsigned States) {
    const ValueState &S = Table[State];
    const uint32_t Read = uint32_t(Bits.pull(S.TotalBits));
    State = uint16_t(S.Next + (Read >> S.ValueBits));
    if (State >= States)
      State = uint16_t(States); // past the table: reported below
    return int64_t(S.Base) + (Read & ((uint32_t(1) << S.ValueBits) - 1));
  };
  uint16_t LState = H.LState, MState = H.MState, DState = H.DState;
  const size_t Start = Out.size();
  int64_t Distance = -1;
  uint32_t Used = 0;
  for (uint32_t I = 0; I < H.Matches; ++I) {
    if (llvm::Error E = Bits.fill())
      return E;
    const int64_t Length = Value(LTable, LState, kLStates);
    const int64_t Match = Value(MTable, MState, kMStates);
    const int64_t NewDistance = Value(DTable, DState, kDStates);
    if (LState >= kLStates || MState >= kMStates || DState >= kDStates)
      return failure("an LZFSE length or distance stream reaches a state "
                     "past its table");
    if (NewDistance)
      Distance = NewDistance;
    if (Used + Length > Decoded)
      return failure("an LZFSE block's matches take more literals than it "
                     "holds");
    if (Out.size() - Start + Length + Match > H.RawBytes)
      return failure("an LZFSE block decodes to more than its " +
                     llvm::Twine(H.RawBytes) + " bytes");
    if (Distance < 1 || uint64_t(Distance) > Out.size() + Length)
      return failure("an LZFSE match reaches before the output's start");
    Out.insert(Out.end(), Literals.begin() + Used,
               Literals.begin() + Used + Length);
    Used += uint32_t(Length);
    for (int64_t K = 0; K < Match; ++K)
      Out.push_back(Out[Out.size() - Distance]);
  }
  if (Bits.short_())
    return failure("an LZFSE match stream reads more bits than it holds");
  if (Out.size() - Start != H.RawBytes)
    return failure("an LZFSE block decodes to " +
                   llvm::Twine(Out.size() - Start) + " bytes, not its " +
                   llvm::Twine(H.RawBytes));
  return llvm::Error::success();
}

/// Decode the LZVN stream \p In onto \p Out, its \p RawBytes bytes past
/// what \p Out holds: a match may reach into what \p Out held before.
llvm::Error decodeLZVNOnto(llvm::ArrayRef<uint8_t> In, uint64_t RawBytes,
                           std::vector<uint8_t> &Out) {
  enum Kind : uint8_t {
    SmallDistance,
    MediumDistance,
    LargeDistance,
    PreviousDistance,
    SmallMatch,
    LargeMatch,
    SmallLiteral,
    LargeLiteral,
    Nop,
    EndOfStream,
    Undefined
  };
  const auto KindOf = [](uint8_t Op) -> Kind {
    if (Op >= 0xF0)
      return Op == 0xF0 ? LargeMatch : SmallMatch;
    if (Op >= 0xE0)
      return Op == 0xE0 ? LargeLiteral : SmallLiteral;
    if ((Op >= 0x70 && Op < 0x80) || (Op >= 0xD0 && Op < 0xE0))
      return Undefined;
    if (Op >= 0xA0 && Op < 0xC0)
      return MediumDistance;
    switch (Op & 7) {
    case 7:
      return LargeDistance;
    case 6:
      if (Op < 0x40)
        return Op == 0x06                 ? EndOfStream
               : Op == 0x0E || Op == 0x16 ? Nop
                                          : Undefined;
      return PreviousDistance;
    default:
      return SmallDistance;
    }
  };
  const uint64_t Limit = Out.size() + RawBytes;
  uint64_t Distance = 0;
  size_t P = 0;
  const auto Match = [&](uint64_t Length) -> llvm::Error {
    if (Distance == 0 || Distance > Out.size())
      return failure("an LZVN match reaches before the output's start");
    if (Out.size() + Length > Limit)
      return failure("an LZVN stream decodes to more than its " +
                     llvm::Twine(RawBytes) + " bytes");
    for (uint64_t K = 0; K < Length; ++K)
      Out.push_back(Out[Out.size() - Distance]);
    return llvm::Error::success();
  };
  const auto Literal = [&](size_t From, uint64_t Length) -> llvm::Error {
    if (Out.size() + Length > Limit)
      return failure("an LZVN stream decodes to more than its " +
                     llvm::Twine(RawBytes) + " bytes");
    Out.insert(Out.end(), In.begin() + From, In.begin() + From + Length);
    return llvm::Error::success();
  };
  while (true) {
    if (P >= In.size())
      return failure("an LZVN stream ends without its end-of-stream opcode");
    const uint8_t Op = In[P];
    const size_t Left = In.size() - P;
    // Every opcode but the end leaves at least one byte for the next.
    switch (KindOf(Op)) {
    case EndOfStream:
      if (Left < 8)
        return failure("an LZVN stream's end-of-stream opcode is cut short");
      if (Left != 8)
        return failure("an LZVN stream holds bytes past its end");
      if (Out.size() != Limit)
        return failure("an LZVN stream decodes to " +
                       llvm::Twine(Out.size() + RawBytes - Limit) +
                       " bytes, not its " + llvm::Twine(RawBytes));
      return llvm::Error::success();
    case Nop:
      if (Left <= 1)
        return failure("an LZVN stream ends without its end-of-stream opcode");
      ++P;
      break;
    case Undefined:
      return failure("an LZVN stream holds the undefined opcode 0x" +
                     llvm::Twine::utohexstr(Op));
    case SmallLiteral:
    case LargeLiteral: {
      const size_t Length = Op == 0xE0 ? 0 : Op & 0xF;
      const size_t OpBytes = Op == 0xE0 ? 2 : 1;
      if (Left <= OpBytes)
        return failure("an LZVN literal opcode is cut short");
      const size_t Count = Op == 0xE0 ? size_t(In[P + 1]) + 16 : Length;
      if (Left <= OpBytes + Count)
        return failure("an LZVN literal runs past the stream");
      if (llvm::Error E = Literal(P + OpBytes, Count))
        return E;
      P += OpBytes + Count;
      break;
    }
    case SmallMatch:
    case LargeMatch: {
      const size_t OpBytes = Op == 0xF0 ? 2 : 1;
      if (Left <= OpBytes)
        return failure("an LZVN match opcode is cut short");
      const uint64_t Length = Op == 0xF0 ? uint64_t(In[P + 1]) + 16 : Op & 0xF;
      P += OpBytes;
      if (llvm::Error E = Match(Length))
        return E;
      break;
    }
    default: {
      // A literal of 0 to 3 bytes, then a match.
      const Kind K = KindOf(Op);
      size_t OpBytes;
      uint64_t Length, MatchLength, NewDistance = Distance;
      if (K == MediumDistance) {
        OpBytes = 3;
        Length = (Op >> 3) & 3;
        if (Left <= OpBytes + Length)
          return failure("an LZVN opcode and its literal run past the stream");
        const uint16_t Word = read16le(In.data() + P + 1);
        MatchLength = (((Op & 7u) << 2) | (Word & 3u)) + 3;
        NewDistance = Word >> 2;
      } else {
        OpBytes = K == SmallDistance ? 2 : K == LargeDistance ? 3 : 1;
        Length = Op >> 6;
        MatchLength = ((Op >> 3) & 7u) + 3;
        if (Left <= OpBytes + Length)
          return failure("an LZVN opcode and its literal run past the stream");
        if (K == SmallDistance)
          NewDistance = (uint64_t(Op & 7) << 8) | In[P + 1];
        else if (K == LargeDistance)
          NewDistance = read16le(In.data() + P + 1);
      }
      if (llvm::Error E = Literal(P + OpBytes, Length))
        return E;
      P += OpBytes + Length;
      Distance = NewDistance;
      if (llvm::Error E = Match(MatchLength))
        return E;
      break;
    }
    }
  }
}

} // namespace

bool isLZFSE(llvm::ArrayRef<uint8_t> Bytes) {
  if (Bytes.size() < 4)
    return false;
  const uint32_t Magic = read32le(Bytes.data());
  return Magic == kEndMagic || Magic == kRawMagic || Magic == kV1Magic ||
         Magic == kV2Magic || Magic == kLZVNMagic;
}

llvm::Expected<std::vector<uint8_t>>
decodeLZFSE(llvm::ArrayRef<uint8_t> Bytes, uint64_t MaxOut,
            llvm::ArrayRef<uint8_t> *Rest) {
  std::vector<uint8_t> Out;
  size_t At = 0;
  while (true) {
    if (Bytes.size() - At < 4)
      return failure("an LZFSE stream ends without its end marker");
    const uint32_t Magic = read32le(Bytes.data() + At);
    const llvm::ArrayRef<uint8_t> Block = Bytes.drop_front(At);
    if (Magic == kEndMagic) {
      At += 4;
      if (Rest)
        *Rest = Bytes.drop_front(At);
      else if (At != Bytes.size())
        return failure("an LZFSE stream holds bytes past its end marker");
      return Out;
    }
    if (Magic == kRawMagic || Magic == kLZVNMagic) {
      const size_t HeaderBytes = Magic == kRawMagic ? 8 : 12;
      if (Block.size() < HeaderBytes)
        return failure("an LZFSE block header runs past the stream");
      const uint32_t RawBytes = read32le(Block.data() + 4);
      const uint64_t Payload =
          Magic == kRawMagic ? RawBytes : read32le(Block.data() + 8);
      if (Block.size() - HeaderBytes < Payload)
        return failure("an LZFSE block's payload runs past the stream");
      if (RawBytes > MaxOut - Out.size())
        return failure("an LZFSE stream decodes to more than " +
                       llvm::Twine(MaxOut) + " bytes");
      const llvm::ArrayRef<uint8_t> Data =
          Block.slice(HeaderBytes, size_t(Payload));
      if (Magic == kRawMagic)
        Out.insert(Out.end(), Data.begin(), Data.end());
      else if (llvm::Error E = decodeLZVNOnto(Data, RawBytes, Out))
        return std::move(E);
      At += HeaderBytes + size_t(Payload);
      continue;
    }
    if (Magic != kV1Magic && Magic != kV2Magic)
      return failure("an LZFSE stream holds no block magic at byte " +
                     llvm::Twine(At));
    llvm::Expected<BlockHeader> Header =
        Magic == kV2Magic ? readV2Header(Block) : readV1Header(Block);
    if (!Header)
      return Header.takeError();
    if (Header->RawBytes > MaxOut - Out.size())
      return failure("an LZFSE stream decodes to more than " +
                     llvm::Twine(MaxOut) + " bytes");
    Out.reserve(Out.size() + Header->RawBytes);
    if (llvm::Error E = decodeLZFSEBlock(Bytes, At, *Header, Out))
      return std::move(E);
    At += Header->HeaderBytes + size_t(Header->LiteralPayload) +
          Header->LMDPayload;
  }
}

llvm::Expected<std::vector<uint8_t>> decodeLZVN(llvm::ArrayRef<uint8_t> Bytes,
                                                uint64_t RawBytes) {
  std::vector<uint8_t> Out;
  if (llvm::Error E = decodeLZVNOnto(Bytes, RawBytes, Out))
    return std::move(E);
  return Out;
}

llvm::Expected<std::vector<uint8_t>> decodeLZSS(llvm::ArrayRef<uint8_t> Bytes,
                                                uint64_t RawBytes) {
  // The ring of 4096 bytes, its first 4078 spaces; writing starts past them.
  constexpr unsigned kRing = 4096, kLongest = 18, kShortest = 3;
  std::array<uint8_t, kRing> Ring;
  Ring.fill(0);
  std::memset(Ring.data(), ' ', kRing - kLongest);
  unsigned Write = kRing - kLongest;
  std::vector<uint8_t> Out;
  const auto Put = [&](uint8_t C) {
    Out.push_back(C);
    Ring[Write] = C;
    Write = (Write + 1) & (kRing - 1);
  };
  size_t P = 0;
  unsigned Flags = 0, FlagsLeft = 0;
  while (Out.size() < RawBytes) {
    if (!FlagsLeft) {
      if (P >= Bytes.size())
        return failure("an LZSS stream decodes to " + llvm::Twine(Out.size()) +
                       " bytes, not its " + llvm::Twine(RawBytes));
      Flags = Bytes[P++];
      FlagsLeft = 8;
    }
    const bool Literal = Flags & 1;
    Flags >>= 1;
    --FlagsLeft;
    if (Literal) {
      if (P >= Bytes.size())
        return failure("an LZSS literal runs past the stream");
      Put(Bytes[P++]);
      continue;
    }
    if (Bytes.size() - P < 2)
      return failure("an LZSS match runs past the stream");
    const unsigned Position = Bytes[P] | ((Bytes[P + 1] & 0xF0u) << 4);
    const unsigned Length = (Bytes[P + 1] & 0xFu) + kShortest;
    P += 2;
    if (Out.size() + Length > RawBytes)
      return failure("an LZSS stream decodes to more than its " +
                     llvm::Twine(RawBytes) + " bytes");
    for (unsigned K = 0; K < Length; ++K) {
      const unsigned From = (Position + K) & (kRing - 1);
      // The last 18 bytes of the ring hold nothing until written.
      if (From >= kRing - kLongest && Out.size() < kLongest &&
          From - (kRing - kLongest) >= Out.size())
        return failure("an LZSS match reads the ring where nothing was "
                       "written");
      Put(Ring[From]);
    }
  }
  return Out;
}

uint32_t adler32(llvm::ArrayRef<uint8_t> Bytes, uint32_t Sum) {
  constexpr uint32_t Modulus = 65521;
  // The most bytes after which neither sum has left its 32 bits.
  constexpr size_t Unreduced = 5552;
  constexpr uint32_t Step = 32;
  uint32_t A = Sum & 0xffff, B = Sum >> 16;
  while (!Bytes.empty()) {
    llvm::ArrayRef<uint8_t> Now = Bytes.take_front(Unreduced);
    Bytes = Bytes.drop_front(Now.size());
    Now = Now.drop_front(
        strings::detail::addAdlerSums(Now.data(), Now.size(), A, B));
    for (; Now.size() >= Step; Now = Now.drop_front(Step)) {
      const uint8_t *const At = Now.data();
      uint32_t Plain = 0, Weighted = 0;
      for (uint32_t I = 0; I < Step; ++I) {
        Plain += At[I];
        Weighted += (Step - I) * At[I];
      }
      B += Step * A + Weighted;
      A += Plain;
    }
    for (const uint8_t Byte : Now) {
      A += Byte;
      B += A;
    }
    A %= Modulus;
    B %= Modulus;
  }
  return B << 16 | A;
}

} // namespace neverd::compression

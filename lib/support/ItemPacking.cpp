//===- ItemPacking.cpp - Arrays of plain items in less room ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A group of four words at once where the processor can gather bytes by a
/// table, and one word after another everywhere else, to the same form.
///
//===----------------------------------------------------------------------===//

#include "neverd/support/ItemPacking.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>

#if NEVERD_USE_HIGHWAY
#undef HWY_TARGET_INCLUDE
#define HWY_TARGET_INCLUDE "ItemPacking.cpp"
#include "hwy/foreach_target.h"
#include "hwy/highway.h"
#endif

#ifndef NEVERD_SUPPORT_ITEMPACKING_TABLES
#define NEVERD_SUPPORT_ITEMPACKING_TABLES
namespace neverd::packing::detail {

/// A length byte has the length of word I in its bits I and I + 4: a word that
/// takes one byte sets the first, two the second, and four both.
constexpr unsigned lengthOf(unsigned Lengths, unsigned Word) {
  const unsigned Code =
      ((Lengths >> Word) & 1) | ((Lengths >> (Word + kGroupWords)) & 1) << 1;
  return Code == 3 ? 4 : Code;
}

/// By length byte: which byte of the group each packed byte is, and the other
/// way around, with OutOfRange where there is none; and how many there are.
struct GroupTables {
  static constexpr uint8_t OutOfRange = 0x80;
  alignas(16) uint8_t Gather[256][16];
  alignas(16) uint8_t Scatter[256][16];
  uint8_t Bytes[256];
};

constexpr GroupTables groupTables() {
  GroupTables T{};
  for (unsigned Lengths = 0; Lengths < 256; ++Lengths) {
    for (unsigned I = 0; I < 16; ++I)
      T.Gather[Lengths][I] = T.Scatter[Lengths][I] = GroupTables::OutOfRange;
    unsigned At = 0;
    for (unsigned Word = 0; Word < kGroupWords; ++Word)
      for (unsigned Byte = 0; Byte < lengthOf(Lengths, Word); ++Byte) {
        const unsigned Whole = Word * sizeof(uint32_t) + Byte;
        T.Gather[Lengths][At] = static_cast<uint8_t>(Whole);
        T.Scatter[Lengths][Whole] = static_cast<uint8_t>(At++);
      }
    T.Bytes[Lengths] = static_cast<uint8_t>(At);
  }
  return T;
}

inline constexpr GroupTables Tables = groupTables();

/// Word \p Word of \p Items; and the one it is compared with, zero in the
/// groups that have words before the first \p Back.
inline uint32_t wordAt(const std::byte *Items, size_t Word) {
  uint32_t V;
  std::memcpy(&V, Items + Word * sizeof(V), sizeof(V));
  return V;
}
inline uint32_t wordBefore(const std::byte *Items, size_t Word, size_t Back) {
  return Word / kGroupWords * kGroupWords >= Back ? wordAt(Items, Word - Back)
                                                  : 0;
}

/// Packs the words from \p Word up to \p End, of one group.
inline std::byte *packGroup(const std::byte *Items, size_t Word, size_t End,
                            size_t Back, std::byte &Lengths, std::byte *Into) {
  unsigned Codes = 0;
  for (unsigned I = 0; Word < End; ++I, ++Word) {
    const uint32_t Changed =
        wordAt(Items, Word) ^ wordBefore(Items, Word, Back);
    const unsigned Code =
        (Changed != 0) + (Changed > 0xff) + (Changed > 0xffff);
    Codes |= (Code & 1) << I | (Code >> 1) << (I + kGroupWords);
    // The slack takes what is written past the length.
    for (unsigned Byte = 0; Byte < sizeof(Changed); ++Byte)
      Into[Byte] = static_cast<std::byte>(Changed >> (8 * Byte));
    Into += Code + (Code == 3);
  }
  Lengths = static_cast<std::byte>(Codes);
  return Into;
}

inline const std::byte *unpackGroup(const std::byte *From, std::byte Lengths,
                                    size_t Word, size_t End, size_t Back,
                                    std::byte *Items) {
  for (unsigned I = 0; Word < End; ++I, ++Word) {
    uint32_t V = wordBefore(Items, Word, Back);
    const unsigned Length = lengthOf(std::to_integer<unsigned>(Lengths), I);
    for (unsigned Byte = 0; Byte < Length; ++Byte)
      V ^= std::to_integer<uint32_t>(*From++) << (8 * Byte);
    std::memcpy(Items + Word * sizeof(V), &V, sizeof(V));
  }
  return From;
}

} // namespace neverd::packing::detail
#endif // NEVERD_SUPPORT_ITEMPACKING_TABLES

#if NEVERD_USE_HIGHWAY
HWY_BEFORE_NAMESPACE();
namespace neverd::packing::detail {
namespace HWY_NAMESPACE {
namespace hn = hwy::HWY_NAMESPACE;

// Bytes are gathered in the order a little-endian processor keeps a word in.
#define NEVERD_PACK_BY_TABLE                                                   \
  (HWY_TARGET != HWY_SCALAR && HWY_MAX_BYTES <= 64 && HWY_IS_LITTLE_ENDIAN)

// The whole groups of the words before End.
std::byte *packGroups(const std::byte *Items, size_t End, size_t Back,
                      std::byte *Lengths, std::byte *Into) {
#if NEVERD_PACK_BY_TABLE
  const hn::Full128<uint32_t> D;
  const hn::Full128<uint8_t> Bytes;
  const auto Zero = hn::Zero(D);
  const auto Bits = [&](auto V) HWY_ATTR {
    return static_cast<unsigned>(hn::BitsFromMask(D, hn::Eq(V, Zero)));
  };
  const auto Load = [&](const std::byte *At) HWY_ATTR {
    return hn::BitCast(D,
                       hn::LoadU(Bytes, reinterpret_cast<const uint8_t *>(At)));
  };
  const auto Put = [&](auto Changed) HWY_ATTR {
    const unsigned None = Bits(Changed);
    const unsigned One = Bits(hn::ShiftRight<8>(Changed));
    const unsigned Two = Bits(hn::ShiftRight<16>(Changed));
    // The first bit for one byte or four, the second for two or four.
    const unsigned Codes = (((One & ~None) | ~Two) & 0xf) | (~One & 0xf)
                                                                << kGroupWords;
    hn::StoreU(hn::TableLookupBytesOr0(hn::BitCast(Bytes, Changed),
                                       hn::Load(Bytes, Tables.Gather[Codes])),
               Bytes, reinterpret_cast<uint8_t *>(Into));
    *Lengths++ = static_cast<std::byte>(Codes);
    Into += Tables.Bytes[Codes];
  };
  const std::byte *At = Items;
  const std::byte *const Last = Items + End * sizeof(uint32_t);
  const std::byte *const Compared =
      Items +
      std::min(End, (Back + kGroupWords - 1) / kGroupWords * kGroupWords) *
          sizeof(uint32_t);
  for (; At != Compared; At += 16)
    Put(Load(At));
  for (; At != Last; At += 16)
    Put(hn::Xor(Load(At), Load(At - Back * sizeof(uint32_t))));
#else
  for (size_t Word = 0; Word != End; Word += kGroupWords)
    Into = packGroup(Items, Word, Word + kGroupWords, Back, *Lengths++, Into);
#endif
  return Into;
}

const std::byte *unpackGroups(const std::byte *From, const std::byte *Lengths,
                              size_t End, size_t Back, std::byte *Items) {
#if NEVERD_PACK_BY_TABLE
  const hn::Full128<uint8_t> Bytes;
  const auto Load = [&](const std::byte *At) HWY_ATTR {
    return hn::LoadU(Bytes, reinterpret_cast<const uint8_t *>(At));
  };
  const auto Get = [&]() HWY_ATTR {
    const unsigned Codes = std::to_integer<unsigned>(*Lengths++);
    const auto Changed = hn::TableLookupBytesOr0(
        Load(From), hn::Load(Bytes, Tables.Scatter[Codes]));
    From += Tables.Bytes[Codes];
    return Changed;
  };
  const auto Store = [&](auto V, std::byte *At) HWY_ATTR {
    hn::StoreU(V, Bytes, reinterpret_cast<uint8_t *>(At));
  };
  std::byte *At = Items;
  std::byte *const Last = Items + End * sizeof(uint32_t);
  std::byte *const Compared =
      Items +
      std::min(End, (Back + kGroupWords - 1) / kGroupWords * kGroupWords) *
          sizeof(uint32_t);
  for (; At != Compared; At += 16)
    Store(Get(), At);
  for (; At != Last; At += 16)
    Store(hn::Xor(Get(), Load(At - Back * sizeof(uint32_t))), At);
#else
  for (size_t Word = 0; Word != End; Word += kGroupWords)
    From = unpackGroup(From, *Lengths++, Word, Word + kGroupWords, Back, Items);
#endif
  return From;
}

} // namespace HWY_NAMESPACE
} // namespace neverd::packing::detail
HWY_AFTER_NAMESPACE();
#endif

#if !NEVERD_USE_HIGHWAY || HWY_ONCE
namespace neverd::packing {
#if NEVERD_USE_HIGHWAY
namespace detail {
HWY_EXPORT(packGroups);
HWY_EXPORT(unpackGroups);
} // namespace detail
#endif

std::byte *detail::pack(const std::byte *Items, size_t Bytes, size_t Back,
                        std::byte *Into) {
  const size_t Words = Bytes / sizeof(uint32_t);
  const size_t Whole = Words / kGroupWords * kGroupWords;
  std::byte *Lengths = Into;
  Into += (Words + kGroupWords - 1) / kGroupWords;
#if NEVERD_USE_HIGHWAY
  if (Whole)
    Into = HWY_DYNAMIC_DISPATCH(packGroups)(Items, Whole, Back, Lengths, Into);
#else
  for (size_t Word = 0; Word != Whole; Word += kGroupWords)
    Into = packGroup(Items, Word, Word + kGroupWords, Back,
                     Lengths[Word / kGroupWords], Into);
#endif
  if (Whole != Words)
    Into = packGroup(Items, Whole, Words, Back, Lengths[Whole / kGroupWords],
                     Into);
  return std::copy_n(Items + Words * sizeof(uint32_t), Bytes % sizeof(uint32_t),
                     Into);
}

const std::byte *detail::unpack(const std::byte *From, size_t Bytes,
                                size_t Back, std::byte *Items) {
  const size_t Words = Bytes / sizeof(uint32_t);
  const size_t Whole = Words / kGroupWords * kGroupWords;
  const std::byte *Lengths = From;
  From += (Words + kGroupWords - 1) / kGroupWords;
#if NEVERD_USE_HIGHWAY
  if (Whole)
    From =
        HWY_DYNAMIC_DISPATCH(unpackGroups)(From, Lengths, Whole, Back, Items);
#else
  for (size_t Word = 0; Word != Whole; Word += kGroupWords)
    From = unpackGroup(From, Lengths[Word / kGroupWords], Word,
                       Word + kGroupWords, Back, Items);
#endif
  if (Whole != Words)
    From = unpackGroup(From, Lengths[Whole / kGroupWords], Whole, Words, Back,
                       Items);
  const size_t Rest = Bytes % sizeof(uint32_t);
  std::copy_n(From, Rest, Items + Words * sizeof(uint32_t));
  return From + Rest;
}

std::unique_ptr<std::byte[]> Packer::copy() const {
  auto Copy = std::make_unique_for_overwrite<std::byte[]>(size());
  std::copy_n(data(), size(), Copy.get());
  return Copy;
}

void Packer::grow(size_t Bytes) {
  const size_t Wider = std::bit_ceil(Bytes);
  auto Room = std::make_unique_for_overwrite<std::byte[]>(Wider);
  std::copy_n(this->Room.get(), Used, Room.get());
  this->Room = std::move(Room);
  Capacity = Wider;
}

std::byte *Unpacker::Buffer::atLeast(size_t Bytes) {
  if (Bytes > Capacity) {
    Capacity = std::bit_ceil(Bytes);
    Room = std::make_unique_for_overwrite<std::byte[]>(Capacity);
  }
  return Room.get();
}

} // namespace neverd::packing
#endif

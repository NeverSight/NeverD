//===- ItemPacking.h - Arrays of plain items in less room ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Arrays of plain items, put aside in less room to be taken up again soon.
/// The items of one array are much alike. So each 32-bit word of an item is
/// kept as the bits it differs in from the same word of the item before it, in
/// none, one, two or four bytes. Four such lengths share a byte; those bytes
/// lie before the words of their array. The bytes come back exactly as they
/// were. The form belongs to the running process and is never stored.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SUPPORT_ITEMPACKING_H
#define NEVERD_SUPPORT_ITEMPACKING_H

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <type_traits>

namespace neverd::packing {

/// Bytes past the last packed one that both directions may touch.
inline constexpr size_t kSlackBytes = 16;

namespace detail {
/// The words of one length byte.
inline constexpr size_t kGroupWords = 4;

/// What \p Bytes bytes of one array take at most.
constexpr size_t boundOf(size_t Bytes) {
  return Bytes + (Bytes / sizeof(uint32_t) + kGroupWords - 1) / kGroupWords;
}

/// How many words before a word the one lies it is compared with: that of the
/// item before, but always one of an earlier group.
template <typename Item> constexpr size_t wordsBack() {
  constexpr size_t Words = sizeof(Item) / sizeof(uint32_t);
  return sizeof(Item) % sizeof(uint32_t) == 0 && Words > kGroupWords
             ? Words
             : kGroupWords;
}

/// Packs the \p Bytes bytes at \p Items to \p Into; returns where they end.
std::byte *pack(const std::byte *Items, size_t Bytes, size_t Back,
                std::byte *Into);
/// The reverse; returns where the packed form of the array ends.
const std::byte *unpack(const std::byte *From, size_t Bytes, size_t Back,
                        std::byte *Items);
} // namespace detail

/// Packs one array after another into room of its own, which the next use
/// takes over.
class Packer {
public:
  void clear() { Used = 0; }

  template <typename Item> void add(std::span<const Item> Array) {
    static_assert(std::is_trivially_copyable_v<Item>);
    if (Array.empty())
      return;
    const size_t Most = Used + detail::boundOf(Array.size_bytes());
    if (Most + kSlackBytes > Capacity)
      grow(Most + kSlackBytes);
    Used = static_cast<size_t>(
        detail::pack(std::as_bytes(Array).data(), Array.size_bytes(),
                     detail::wordsBack<Item>(), Room.get() + Used) -
        Room.get());
  }

  /// What was added since clear() takes, with the slack an Unpacker needs.
  size_t size() const { return Used + kSlackBytes; }
  const std::byte *data() const { return Room.get(); }
  /// A copy of it at its own length.
  std::unique_ptr<std::byte[]> copy() const;

private:
  void grow(size_t Bytes);

  std::unique_ptr<std::byte[]> Room;
  size_t Capacity = 0;
  size_t Used = 0;
};

/// Gives back the arrays of a Packer's copy, in the order they were added.
class Unpacker {
public:
  /// Reads the copy at \p From. The room for one array is \p Room's.
  class Buffer {
  public:
    std::byte *atLeast(size_t Bytes);

  private:
    std::unique_ptr<std::byte[]> Room;
    size_t Capacity = 0;
  };
  Unpacker(const std::byte *From, Buffer &Room) : From(From), Room(Room) {}

  /// The next array, of \p Count items, until the next call.
  template <typename Item> std::span<const Item> next(size_t Count) {
    static_assert(std::is_trivially_copyable_v<Item> &&
                  alignof(Item) <= __STDCPP_DEFAULT_NEW_ALIGNMENT__);
    if (Count == 0)
      return {};
    const size_t Bytes = Count * sizeof(Item);
    std::byte *Items = Room.atLeast(Bytes);
    From = detail::unpack(From, Bytes, detail::wordsBack<Item>(), Items);
    return {reinterpret_cast<const Item *>(Items), Count};
  }

private:
  const std::byte *From;
  Buffer &Room;
};

} // namespace neverd::packing

#endif // NEVERD_SUPPORT_ITEMPACKING_H

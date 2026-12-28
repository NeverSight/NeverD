//===- ItemPackingTests.cpp - Packed arrays of plain items ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Arrays of every small length and of items narrower and wider than a group
/// of words come back as they were, take the same form on every supported
/// SIMD target, and are read no further than they go.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/support/ItemPacking.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <span>
#include <vector>

#if NEVERD_TEST_HIGHWAY
#include "hwy/targets.h"
#endif
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

using namespace neverd;

namespace {
/// Runs \p Check for every target, and with the kernels' own choice last.
void onEveryTarget(const std::function<void()> &Check) {
#if NEVERD_TEST_HIGHWAY
  struct Reset {
    ~Reset() { hwy::SetSupportedTargetsForTest(0); }
  } Restore;
  for (const auto Target : hwy::SupportedAndGeneratedTargets()) {
    SCOPED_TRACE(hwy::TargetName(Target));
    hwy::SetSupportedTargetsForTest(Target);
    Check();
  }
#endif
  Check();
}

/// One page of memory with an inaccessible one after it.
class GuardedPage {
public:
  GuardedPage() {
#ifdef _WIN32
    SYSTEM_INFO Info{};
    GetSystemInfo(&Info);
    Bytes = Info.dwPageSize;
    void *At = VirtualAlloc(nullptr, 2 * Bytes, MEM_COMMIT | MEM_RESERVE,
                            PAGE_READWRITE);
    DWORD Old;
    if (At && VirtualProtect(static_cast<std::byte *>(At) + Bytes, Bytes,
                             PAGE_NOACCESS, &Old))
      Begin = static_cast<std::byte *>(At);
#else
    Bytes = static_cast<size_t>(sysconf(_SC_PAGESIZE));
    void *At = mmap(nullptr, 2 * Bytes, PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANON, -1, 0);
    if (At != MAP_FAILED &&
        mprotect(static_cast<std::byte *>(At) + Bytes, Bytes, PROT_NONE) == 0)
      Begin = static_cast<std::byte *>(At);
#endif
  }
  GuardedPage(const GuardedPage &) = delete;
  GuardedPage &operator=(const GuardedPage &) = delete;
  ~GuardedPage() {
    if (!Begin)
      return;
#ifdef _WIN32
    VirtualFree(Begin, 0, MEM_RELEASE);
#else
    munmap(Begin, 2 * Bytes);
#endif
  }
  explicit operator bool() const { return Begin; }
  size_t size() const { return Bytes; }
  /// The last \p Count bytes before the inaccessible page.
  std::byte *last(size_t Count) const { return Begin + Bytes - Count; }

private:
  std::byte *Begin = nullptr;
  size_t Bytes = 0;
};

template <size_t Bytes> using Plain = std::array<std::byte, Bytes>;

/// \p Count items each like the one before but in a few bytes, chosen by
/// \p State: some words stay, some change in their low bytes, some wholly.
template <typename Item>
std::vector<Item> likeItems(size_t Count, uint32_t State) {
  const auto Next = [&] {
    State ^= State << 13;
    State ^= State >> 17;
    return State ^= State << 5;
  };
  std::vector<Item> Items(Count);
  Item Last{};
  for (Item &I : Items) {
    for (std::byte &Byte : Last)
      if (Next() % 3 == 0)
        Byte = static_cast<std::byte>(Next());
    I = Last;
  }
  return Items;
}

/// Packs \p Items between two other arrays, compares all with what comes
/// back, and appends the packed bytes to \p Form.
template <typename Item>
void roundTrip(packing::Packer &Room, packing::Unpacker::Buffer &Items,
               const std::vector<Item> &Array, std::vector<std::byte> &Form) {
  const std::vector<uint32_t> Around = {7, 7, 0x12345, ~0u, 0};
  Room.clear();
  Room.add(std::span<const uint32_t>(Around));
  Room.add(std::span<const Item>(Array));
  Room.add(std::span<const uint32_t>(Around));
  const auto Copy = Room.copy();
  Form.insert(Form.end(), Copy.get(),
              Copy.get() + Room.size() - packing::kSlackBytes);
  packing::Unpacker From(Copy.get(), Items);
  const auto Same = [](auto Got, const auto &Want) {
    return Got.size() == Want.size() &&
           (Want.empty() ||
            std::memcmp(Got.data(), Want.data(), Got.size_bytes()) == 0);
  };
  EXPECT_TRUE(Same(From.next<uint32_t>(Around.size()), Around));
  EXPECT_TRUE(Same(From.next<Item>(Array.size()), Array)) << Array.size();
  EXPECT_TRUE(Same(From.next<uint32_t>(Around.size()), Around));
}

template <size_t... Bytes> void everySize(std::index_sequence<Bytes...>) {
  std::vector<std::byte> First;
  onEveryTarget([&] {
    std::vector<std::byte> Form;
    packing::Packer Room;
    packing::Unpacker::Buffer Items;
    for (size_t Count = 0; Count < 20; ++Count)
      (roundTrip(Room, Items,
                 likeItems<Plain<Bytes + 1>>(
                     Count, static_cast<uint32_t>(Count * 64 + Bytes + 1)),
                 Form),
       ...);
    if (First.empty())
      First = Form;
    EXPECT_EQ(Form, First);
  });
}
} // namespace

TEST(ItemPacking, GivesBackArraysOfEveryLengthAndItemSize) {
  everySize(std::make_index_sequence<72>());
}

TEST(ItemPacking, GivesBackWordsOfEveryLength) {
  // Each word next to one it differs from in none, one, two, three or four
  // of its bytes, at the ends of what each length holds.
  const std::vector<uint32_t> Changes = {
      0,          1,          0xff,       0x100,      0xffff,
      0x10000,    0xffffff,   0x1000000,  0x80000000, 0xffffffff,
      0xff00ff00, 0x00ff00ff, 0x0000ff00, 0x7f,       0x80};
  std::vector<uint32_t> Words(4);
  for (uint32_t A : Changes)
    for (uint32_t B : Changes)
      for (uint32_t Changed : {A, B, A, A ^ B})
        Words.push_back(Words[Words.size() - 4] ^ Changed);
  std::vector<std::byte> First;
  onEveryTarget([&] {
    std::vector<std::byte> Form;
    packing::Packer Room;
    packing::Unpacker::Buffer Items;
    roundTrip(Room, Items, Words, Form);
    if (First.empty())
      First = Form;
    EXPECT_EQ(Form, First);
  });
}

TEST(ItemPacking, StaysInsideWhatItReads) {
  const GuardedPage Items, Packed;
  ASSERT_TRUE(Items && Packed);
  onEveryTarget([&] {
    packing::Packer Room;
    packing::Unpacker::Buffer Out;
    for (size_t Count = 1; Count < 100; ++Count) {
      const auto Array =
          likeItems<Plain<7>>(Count, static_cast<uint32_t>(Count));
      const size_t Bytes = Count * sizeof(Array[0]);
      std::memcpy(Items.last(Bytes), Array.data(), Bytes);
      Room.clear();
      Room.add(std::span<const Plain<7>>(
          reinterpret_cast<const Plain<7> *>(Items.last(Bytes)), Count));
      ASSERT_LE(Room.size(), Packed.size());
      std::memcpy(Packed.last(Room.size()), Room.data(), Room.size());
      packing::Unpacker From(Packed.last(Room.size()), Out);
      const auto Got = From.next<Plain<7>>(Count);
      EXPECT_EQ(std::memcmp(Got.data(), Array.data(), Bytes), 0) << Count;
    }
  });
}

TEST(ItemPacking, TakesLittleRoomForLikeItems) {
  struct Instruction {
    uint64_t Address;
    uint64_t Target;
    uint32_t Size;
    uint32_t Kind;
  };
  std::vector<Instruction> Items;
  for (uint64_t I = 0; I < 1000; ++I)
    Items.push_back({0x140001000 + 4 * I, ~uint64_t(0), 4, 0});
  packing::Packer Room;
  Room.add(std::span<const Instruction>(Items));
  // Two length bits for each of six words, and a byte or two for the one
  // that changes.
  EXPECT_LT(Room.size(), Items.size() * 3);
}

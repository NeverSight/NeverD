//===- ConstantNames.h - Names of constant tables ---------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Texts of constant tables and lookup by name in them, laid out whole by the
/// compiler. Each part of a table is a constant of its own, since compilers
/// bound the steps they take to evaluate one.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SUPPORT_CONSTANTNAMES_H
#define NEVERD_SUPPORT_CONSTANTNAMES_H

#include "neverd/support/Limits.h"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string_view>

namespace neverd {

/// FNV-1a, which mixes names that differ in their last character alone.
constexpr uint32_t constantNameHash(std::string_view Name) {
  uint32_t Hash = 0x811c9dc5;
  for (const char C : Name)
    Hash = (Hash ^ static_cast<uint8_t>(C)) * 0x01000193;
  return Hash ^ (Hash >> 16);
}

/// The text \p TextOf gives for each row of \p Rows, a constant array.
///
/// The compiler lays the characters out whole, a NUL after each text, and the
/// table holds no pointer: an array of strings is written over by relocation,
/// page after page, every time a program that has it starts, whoever reads it.
template <const auto &Rows, typename TextOf> class ConstantTexts {
protected:
  static constexpr size_t RowCount = std::size(Rows);

private:
  /// Where the text of each row starts, and where one after the last would.
  static constexpr auto Starts = [] {
    std::array<uint32_t, RowCount + 1> Table{};
    uint32_t At = 0;
    for (size_t Row = 0; Row < RowCount; ++Row) {
      At += static_cast<uint32_t>(std::string_view(TextOf{}(Rows[Row])).size());
      Table[Row + 1] = ++At;
    }
    return Table;
  }();

  static constexpr auto Characters = [] {
    std::array<char, Starts[RowCount]> Table{};
    char *At = Table.data();
    for (const auto &Row : Rows) {
      for (const char C : std::string_view(TextOf{}(Row)))
        *At++ = C;
      *At++ = '\0';
    }
    return Table;
  }();

public:
  static constexpr size_t size() { return RowCount; }

  static constexpr std::string_view at(size_t Row) {
    return {cString(Row), Starts[Row + 1] - Starts[Row] - 1};
  }
  static constexpr const char *cString(size_t Row) {
    return Characters.data() + Starts[Row];
  }
};

/// The names of \p Rows, a constant array, as \p NameOf gives each row's,
/// and the row each one finds, by a hash index the compiler lays out as well:
/// a run builds nothing before its first lookup.
template <const auto &Rows, typename NameOf>
class ConstantNames : public ConstantTexts<Rows, NameOf> {
  using Texts = ConstantTexts<Rows, NameOf>;
  using Texts::RowCount;

  static constexpr size_t SlotCount =
      std::bit_ceil(RowCount * limits::support::kConstantNameSlotsPerRow + 1);
  static_assert(RowCount < std::numeric_limits<uint16_t>::max());

  /// One more than the row a slot finds, or zero. A name that several rows
  /// have finds the first of them.
  static constexpr auto Slots = [] {
    std::array<uint16_t, SlotCount> Table{};
    for (size_t Row = 0; Row < RowCount; ++Row) {
      const std::string_view Name = NameOf{}(Rows[Row]);
      size_t Slot = constantNameHash(Name) & (SlotCount - 1);
      while (Table[Slot] &&
             std::string_view(NameOf{}(Rows[Table[Slot] - 1])) != Name)
        Slot = (Slot + 1) & (SlotCount - 1);
      if (!Table[Slot])
        Table[Slot] = static_cast<uint16_t>(Row + 1);
    }
    return Table;
  }();

public:
  /// The row \p Name finds, or size() where no row has it.
  static constexpr size_t find(std::string_view Name) {
    size_t Slot = constantNameHash(Name) & (SlotCount - 1);
    while (Slots[Slot] && Texts::at(Slots[Slot] - 1) != Name)
      Slot = (Slot + 1) & (SlotCount - 1);
    return Slots[Slot] ? Slots[Slot] - 1 : RowCount;
  }

  static constexpr bool contains(std::string_view Name) {
    return find(Name) != RowCount;
  }
};

/// The names of \p Rows, a constant array, as \p NameOf gives each row's.
template <const auto &Rows, typename NameOf>
constexpr ConstantNames<Rows, NameOf> constantNames(NameOf) {
  return {};
}

/// The names of \p Rows, whose rows keep theirs in `Name`.
template <const auto &Rows> constexpr auto constantNames() {
  return constantNames<Rows>([](const auto &Row) { return Row.Name; });
}

/// The text \p TextOf gives for each row of \p Rows, a constant array.
template <const auto &Rows, typename TextOf>
constexpr ConstantTexts<Rows, TextOf> constantTexts(TextOf) {
  return {};
}

/// What \p ValueOf gives for each row of \p Rows, for the columns a table
/// keeps beside its ConstantNames.
template <const auto &Rows, typename Fn>
constexpr auto constantColumn(Fn ValueOf) {
  std::array<decltype(ValueOf(Rows[0])), std::size(Rows)> Column{};
  for (size_t Row = 0; Row < std::size(Rows); ++Row)
    Column[Row] = ValueOf(Rows[Row]);
  return Column;
}

/// The rows of several constant arrays, in order.
template <typename Row, size_t... Sizes>
constexpr auto joinedRows(const std::array<Row, Sizes> &...Tables) {
  std::array<Row, (Sizes + ...)> Rows{};
  size_t At = 0;
  const auto Append = [&](const auto &Table) {
    for (const Row &From : Table)
      Rows[At++] = From;
  };
  (Append(Tables), ...);
  return Rows;
}

} // namespace neverd

#endif // NEVERD_SUPPORT_CONSTANTNAMES_H

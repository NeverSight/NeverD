//===- NECodeFixture.h - A segmented x86 test program ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Construct an in-memory NE module for listing and word recovery tests.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_UNITTESTS_LOADER_NECODEFIXTURE_H
#define NEVERD_UNITTESTS_LOADER_NECODEFIXTURE_H

#include "neverd/loader/NE/NEModule.h"

#include "llvm/ADT/StringRef.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace neverd::ne::fixture {

using Bytes = std::vector<uint8_t>;

inline void put16(Bytes &B, size_t At, uint16_t Value) {
  B[At] = static_cast<uint8_t>(Value);
  B[At + 1] = static_cast<uint8_t>(Value >> 8);
}

inline void put32(Bytes &B, size_t At, uint32_t Value) {
  put16(B, At, static_cast<uint16_t>(Value));
  put16(B, At + 2, static_cast<uint16_t>(Value >> 16));
}

inline void add16(Bytes &B, uint16_t Value) {
  B.push_back(static_cast<uint8_t>(Value));
  B.push_back(static_cast<uint8_t>(Value >> 8));
}

inline void addCounted(Bytes &B, llvm::StringRef Text) {
  B.push_back(static_cast<uint8_t>(Text.size()));
  B.insert(B.end(), Text.begin(), Text.end());
}

constexpr unsigned kAlignShift = 4;

/// The relocation records of segment 1, as the format writes them.
struct Record {
  uint8_t Source = 0;
  uint8_t Flags = 0;
  uint16_t At = 0;
  uint16_t First = 0;
  uint16_t Second = 0;
};

/// A far pointer to KERNEL.@Ordinal at \p At, the location of a far call's
/// operand, which ends its chain.
inline Record importCall(uint16_t At, uint16_t Ordinal) {
  return {/*Source=*/3, /*Flags=*/1, At, /*Module=*/1, Ordinal};
}

/// A program for Windows with a code segment 1 and a data segment 2.  The
/// program starts at 1:Start; its fixed entries in segment 1 take ordinals
/// from 1 in order.
struct Program {
  Bytes Code;
  std::vector<Record> Relocations;
  struct Export {
    uint16_t Offset = 0;
    bool Exported = true;
  };
  std::vector<Export> Entries;
  uint16_t Start = 0;
  uint16_t CodeFlags = 0;
};

inline Bytes build(const Program &P) {
  Bytes F(0x40, 0);
  F[0] = 'M';
  F[1] = 'Z';
  const size_t H = 0x40;
  put32(F, 0x3C, static_cast<uint32_t>(H));
  F.resize(H + 0x40, 0);
  const auto Relative = [&] { return static_cast<uint16_t>(F.size() - H); };

  const uint16_t SegmentTable = Relative();
  const size_t SegmentTableAt = F.size();
  F.resize(F.size() + 2 * 8, 0);

  const uint16_t ResidentNames = Relative();
  addCounted(F, "TEST");
  add16(F, 0);
  F.push_back(0);

  const uint16_t ModuleTable = Relative();
  add16(F, 1);

  const uint16_t ImportedNames = Relative();
  F.push_back(0);
  addCounted(F, "KERNEL");

  const uint16_t EntryTable = Relative();
  const size_t EntryTableAt = F.size();
  for (const Program::Export &E : P.Entries) {
    F.push_back(1);
    F.push_back(1);
    F.push_back(E.Exported ? entry_flags::Exported : 0);
    add16(F, E.Offset);
  }
  F.push_back(0);
  const uint16_t EntryBytes = static_cast<uint16_t>(F.size() - EntryTableAt);

  const uint32_t NonResident = static_cast<uint32_t>(F.size());
  addCounted(F, "Test program");
  add16(F, 0);
  F.push_back(0);
  const uint16_t NonResidentBytes =
      static_cast<uint16_t>(F.size() - NonResident);

  const auto Align = [&] {
    F.resize((F.size() + (1u << kAlignShift) - 1) &
                 ~size_t((1u << kAlignShift) - 1),
             0);
  };
  Align();
  const size_t CodeAt = F.size();
  F.insert(F.end(), P.Code.begin(), P.Code.end());
  uint16_t CodeFlags = P.CodeFlags;
  if (!P.Relocations.empty()) {
    CodeFlags |= segment_flags::Relocations;
    add16(F, static_cast<uint16_t>(P.Relocations.size()));
    for (const Record &R : P.Relocations) {
      F.push_back(R.Source);
      F.push_back(R.Flags);
      add16(F, R.At);
      add16(F, R.First);
      add16(F, R.Second);
    }
  }
  Align();
  const size_t DataAt = F.size();
  F.resize(F.size() + 0x10, 0x5A);

  const auto SegmentEntry = [&](unsigned Index, size_t Data, uint16_t Length,
                                uint16_t Flags) {
    const size_t At = SegmentTableAt + Index * 8;
    put16(F, At, static_cast<uint16_t>(Data >> kAlignShift));
    put16(F, At + 2, Length);
    put16(F, At + 4, Flags);
    put16(F, At + 6, Length);
  };
  SegmentEntry(0, CodeAt, static_cast<uint16_t>(P.Code.size()), CodeFlags);
  SegmentEntry(1, DataAt, 0x10, segment_flags::Data);

  F[H] = 'N';
  F[H + 1] = 'E';
  F[H + 2] = 5;
  F[H + 3] = 10;
  put16(F, H + 0x04, EntryTable);
  put16(F, H + 0x06, EntryBytes);
  put16(F, H + 0x0C, module_flags::SingleData);
  put16(F, H + 0x0E, 2);
  put16(F, H + 0x10, 0x0400);
  put16(F, H + 0x12, 0x1000);
  put32(F, H + 0x14, (1u << 16) | P.Start);
  put32(F, H + 0x18, (2u << 16) | 0);
  put16(F, H + 0x1C, 2);
  put16(F, H + 0x1E, 1);
  put16(F, H + 0x20, NonResidentBytes);
  put16(F, H + 0x22, SegmentTable);
  put16(F, H + 0x24, ResidentNames);
  put16(F, H + 0x26, ResidentNames);
  put16(F, H + 0x28, ModuleTable);
  put16(F, H + 0x2A, ImportedNames);
  put32(F, H + 0x2C, NonResident);
  put16(F, H + 0x32, kAlignShift);
  F[H + 0x36] = static_cast<uint8_t>(TargetSystem::Windows);
  put16(F, H + 0x3E, 0x030A);
  return F;
}

} // namespace neverd::ne::fixture

#endif // NEVERD_UNITTESTS_LOADER_NECODEFIXTURE_H

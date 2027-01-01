//===- VitaModuleFixture.h - A PlayStation Vita module to test --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A small module of the PlayStation Vita. It starts in Thumb code, calls a
/// function of the system and one of its own in ARM code. That one reads a
/// variable of the system and goes on to a second function there. Only a
/// pointer in the data names a fourth function. The module exports two
/// functions and a variable besides what the system asks for.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_UNITTESTS_LOADER_VITAMODULEFIXTURE_H
#define NEVERD_UNITTESTS_LOADER_VITAMODULEFIXTURE_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/BinaryFormat/ELF.h"

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace neverd::vita_test {

using Bytes = std::vector<uint8_t>;

// Where the parts of the program are.
inline constexpr uint32_t kText = 0x81000000, kStop = kText + 0x28,
                          kNotify = kText + 0x2C, kScale = kText + 0x30,
                          kMessage = kText + 0x44, kNames = kText + 0x4E,
                          kPrint = kText + 0x58, kReport = kText + 0x68,
                          kIndex = kText + 0x78, kIndexEnd = kIndex + 0x28,
                          kData = 0x81010000, kTotal = kData + 8;
/// Set in the address of a function in Thumb code.
inline constexpr uint32_t kThumb = 1;

// Numbers the system gives its own symbols.
inline constexpr uint32_t kModuleStart = 0x935CD196, kModuleStop = 0x79F8E492,
                          kModuleInformation = 0x6C2224BA;

inline void add16(Bytes &B, uint16_t Value) {
  B.push_back(static_cast<uint8_t>(Value));
  B.push_back(static_cast<uint8_t>(Value >> 8));
}

inline void add32(Bytes &B, uint32_t Value) {
  add16(B, static_cast<uint16_t>(Value));
  add16(B, static_cast<uint16_t>(Value >> 16));
}

inline void add64(Bytes &B, uint64_t Value) {
  add32(B, static_cast<uint32_t>(Value));
  add32(B, static_cast<uint32_t>(Value >> 32));
}

inline void put16(Bytes &B, size_t At, uint16_t Value) {
  B[At] = static_cast<uint8_t>(Value);
  B[At + 1] = static_cast<uint8_t>(Value >> 8);
}

inline void put32(Bytes &B, size_t At, uint32_t Value) {
  put16(B, At, static_cast<uint16_t>(Value));
  put16(B, At + 2, static_cast<uint16_t>(Value >> 16));
}

inline Bytes words(llvm::ArrayRef<uint32_t> Values) {
  Bytes B;
  for (const uint32_t Value : Values)
    add32(B, Value);
  return B;
}

inline void align(Bytes &B, size_t To) {
  while (B.size() % To)
    B.push_back(0);
}

struct TestSegment {
  uint32_t Address = 0;
  uint32_t Flags = 0;
  Bytes Data;
  /// The bytes behind Data, which are not in the file.
  uint32_t ZeroFill = 0;

  uint32_t size() const { return static_cast<uint32_t>(Data.size()); }
  bool holds(uint32_t At) const {
    return At >= Address && At - Address < size() + ZeroFill;
  }
};

/// A place in the module that has, or counts the distance to, an address.
struct TestRelocation {
  uint32_t Address = 0;
  uint8_t Type = 0;
  uint32_t Target = 0;
  /// 0 or 1. The others count from the entry before them.
  uint8_t Format = 0;
};

struct TestUse {
  uint32_t Address = 0;
  uint8_t Type = 0;
  int32_t Addend = 0;
  uint8_t Form = 1;
};

struct TestSymbol {
  uint32_t NID = 0;
  /// Where an exported symbol is, or the stub of a function to import.
  uint32_t Address = 0;
  std::vector<TestUse> Uses = {};
};

struct TestLibrary {
  std::string Name;
  uint32_t NID = 0;
  std::vector<TestSymbol> Functions = {};
  std::vector<TestSymbol> Variables = {};
  std::vector<TestSymbol> ThreadLocals = {};
  uint16_t Attributes = 0;
};

struct TestModule {
  /// The first holds the code, and the records behind it.
  std::vector<TestSegment> Segments;
  std::vector<TestRelocation> Relocations;
  /// More of them, as they stand in the file.
  Bytes StoredRelocations;
  std::vector<TestLibrary> Exports;
  std::vector<TestLibrary> Imports;
  std::string Name = "sample";
  uint16_t Type = 0xFE04;
  uint16_t Machine = llvm::ELF::EM_ARM;
  /// The version of the record on the module, and the sizes of those on the
  /// libraries.
  uint8_t Version = 6;
  uint8_t ExportBytes = 0x20;
  uint8_t ImportBytes = 0x34;
  std::optional<uint32_t> Start, Stop;
  uint32_t IndexBegin = 0, IndexEnd = 0;
  /// What a thread's own variables start as, and the size of all of them.
  uint32_t ThreadImage = 0, ThreadImageBytes = 0, ThreadBytes = 0;

  /// The ELF file.
  Bytes file() const { return linked().File; }

  /// The ELF file inside a signed one, with its segments deflated or not,
  /// and marked as encrypted or not.
  Bytes signedFile(bool IsCompressed = false, bool IsEncrypted = false) const;

  /// Where the record on the module is.
  uint32_t recordAt() const { return linked().Record; }

private:
  struct Linked {
    Bytes File;
    uint32_t Record = 0;
    /// Where the bytes of each segment are in File, and their size.
    std::vector<std::pair<uint32_t, uint32_t>> Stored;
  };
  Linked linked() const;
};

/// \p Data as a zlib stream of stored blocks.
inline Bytes deflated(const Bytes &Data) {
  constexpr size_t kBlock = 0xFFFF;
  Bytes B = {0x78, 0x01};
  size_t At = 0;
  do {
    const size_t Size = std::min(Data.size() - At, kBlock);
    B.push_back(At + Size == Data.size());
    add16(B, static_cast<uint16_t>(Size));
    add16(B, static_cast<uint16_t>(~Size));
    B.insert(B.end(), Data.begin() + At, Data.begin() + At + Size);
    At += Size;
  } while (At != Data.size());
  uint32_t Low = 1, High = 0;
  for (const uint8_t Byte : Data) {
    Low = (Low + Byte) % 65521;
    High = (High + Low) % 65521;
  }
  const uint32_t Sum = High << 16 | Low;
  for (unsigned Shift = 32; Shift; Shift -= 8)
    B.push_back(static_cast<uint8_t>(Sum >> (Shift - 8)));
  return B;
}

inline TestModule::Linked TestModule::linked() const {
  using namespace llvm::ELF;
  Linked Out;
  std::vector<TestSegment> All = Segments;
  std::vector<TestRelocation> Places = Relocations;
  TestSegment &Text = All.front();
  const auto Here = [&] {
    align(Text.Data, 4);
    return Text.Address + Text.size();
  };
  const auto Put = [&](uint32_t At, uint32_t Value) {
    put32(Text.Data, At - Text.Address, Value);
  };
  // Every address in a record has a relocation of its own.
  const auto PutAddress = [&](uint32_t At, uint32_t Value) {
    Put(At, Value);
    if (Value)
      Places.push_back({At, R_ARM_ABS32, Value});
  };
  const auto PlaceOf = [&](uint32_t At) -> std::pair<uint32_t, uint32_t> {
    for (size_t I = 0; I < All.size(); ++I)
      if (All[I].holds(At))
        return {static_cast<uint32_t>(I), At - All[I].Address};
    return {15, At};
  };
  /// An address as the record on the module has it.
  const auto Packed = [&](uint32_t At) {
    const auto [Segment, Offset] = PlaceOf(At);
    return Segment << 30 | Offset;
  };
  const auto AddUses = [&](const std::vector<TestUse> &Uses) {
    const uint32_t List = Here();
    Bytes Entries;
    for (const TestUse &U : Uses) {
      const auto [Segment, Offset] = PlaceOf(U.Address);
      const uint32_t Head = U.Form | Segment << 4 | uint32_t(U.Type) << 8;
      add32(Entries, U.Form == 1 ? Head | uint32_t(U.Addend) << 16 : Head);
      add32(Entries, Offset);
      if (U.Form != 1)
        add32(Entries, static_cast<uint32_t>(U.Addend));
    }
    add32(Text.Data, static_cast<uint32_t>(Entries.size() + 4) << 4);
    Text.Data.insert(Text.Data.end(), Entries.begin(), Entries.end());
    return List;
  };
  const auto AddLibraries = [&](const std::vector<TestLibrary> &Libraries,
                                bool IsImport) {
    const unsigned Row = IsImport ? ImportBytes : ExportBytes;
    const bool HasNID = Row != 0x1C && Row != 0x2C;
    const unsigned NIDAt = Row == 0x24 ? 0x0C : 0x10;
    const unsigned NameAt = Row == 0x20 || Row == 0x34 ? 0x14 : 0x10;
    const unsigned TablesAt = Row == 0x34 ? 0x1C : Row == 0x20 ? 0x18 : 0x14;
    const unsigned Pairs = !IsImport ? 1 : Row == 0x24 ? 2 : 3;
    // The rows stand together, and what they point to is behind them.
    const uint32_t Rows = Here();
    Text.Data.resize(Text.Data.size() + Row * Libraries.size());
    for (size_t I = 0; I < Libraries.size(); ++I) {
      const TestLibrary &L = Libraries[I];
      const uint32_t At = Rows + static_cast<uint32_t>(Row * I);
      const std::vector<TestSymbol> *Kinds[] = {&L.Functions, &L.Variables,
                                                &L.ThreadLocals};
      Put(At, Row | 1u << 16);
      Put(At + 4, L.Attributes | uint32_t(L.Functions.size()) << 16);
      Put(At + 8, uint32_t(L.Variables.size()) | uint32_t(L.ThreadLocals.size())
                                                     << 16);
      if (HasNID)
        Put(At + NIDAt, L.NID);
      if (!L.Name.empty()) {
        PutAddress(At + NameAt, Here());
        Text.Data.insert(Text.Data.end(), L.Name.begin(), L.Name.end());
        Text.Data.push_back(0);
      }
      for (unsigned Pair = 0; Pair < Pairs; ++Pair) {
        std::vector<TestSymbol> Held = *Kinds[Pair];
        for (unsigned K = Pair + 1; Pair + 1 == Pairs && K < 3; ++K)
          Held.insert(Held.end(), Kinds[K]->begin(), Kinds[K]->end());
        if (Held.empty())
          continue;
        for (TestSymbol &S : Held)
          if (!S.Uses.empty()) {
            const uint32_t List = AddUses(S.Uses);
            if (S.Address)
              PutAddress(S.Address + 12, List);
            else
              S.Address = List;
          }
        const uint32_t NIDs = Here();
        PutAddress(At + TablesAt + Pair * 8, NIDs);
        for (const TestSymbol &S : Held)
          add32(Text.Data, S.NID);
        const uint32_t Addresses = Here();
        PutAddress(At + TablesAt + Pair * 8 + 4, Addresses);
        Text.Data.resize(Text.Data.size() + 4 * Held.size());
        for (size_t H = 0; H < Held.size(); ++H)
          PutAddress(Addresses + static_cast<uint32_t>(4 * H), Held[H].Address);
      }
    }
    return std::pair(Rows,
                     Rows + static_cast<uint32_t>(Row * Libraries.size()));
  };

  // The module exports its own record too.
  std::vector<TestLibrary> Exported = Exports;
  constexpr unsigned kRecordBytes = 0x5C;
  Out.Record = Here();
  Text.Data.resize(Text.Data.size() + kRecordBytes);
  for (TestLibrary &L : Exported)
    for (TestSymbol &S : L.Variables)
      if (S.NID == kModuleInformation)
        S.Address = Out.Record;
  const auto [ExportsBegin, ExportsEnd] = AddLibraries(Exported, false);
  const auto [ImportsBegin, ImportsEnd] = AddLibraries(Imports, true);
  Put(Out.Record, 1u << 16 | 2u << 24);
  for (size_t I = 0; I < Name.size(); ++I)
    Text.Data[Out.Record - Text.Address + 4 + I] =
        static_cast<uint8_t>(Name[I]);
  Text.Data[Out.Record - Text.Address + 0x1F] = Version;
  Put(Out.Record + 0x24, Packed(ExportsBegin));
  Put(Out.Record + 0x28, Packed(ExportsEnd - 1) + 1);
  Put(Out.Record + 0x2C, Packed(ImportsBegin));
  Put(Out.Record + 0x30, Packed(ImportsEnd - 1) + 1);
  Put(Out.Record + 0x34, 0x0BADF00D);
  const unsigned StartAt = Version == 0 ? 0 : Version == 6 ? 0x44 : 0x38;
  if (StartAt) {
    Put(Out.Record + StartAt, Start ? Packed(*Start) : ~0u);
    Put(Out.Record + StartAt + 4, Stop ? Packed(*Stop) : ~0u);
  }
  if (Version >= 2 && IndexEnd) {
    Put(Out.Record + StartAt + 8, Packed(IndexBegin));
    Put(Out.Record + StartAt + 12, Packed(IndexEnd - 1) + 1);
  }
  if (Version >= 3 && ThreadBytes) {
    const uint32_t At = Out.Record + (Version == 6 ? 0x38 : 0x48);
    Put(At, ThreadImageBytes ? Packed(ThreadImage) : 0);
    Put(At + 4, ThreadImageBytes);
    Put(At + 8, ThreadBytes);
  }

  Bytes Entries;
  for (const TestRelocation &R : Places) {
    const auto [In, At] = PlaceOf(R.Address);
    const auto [Of, Offset] = PlaceOf(R.Target);
    const uint32_t Head = R.Format | Of << 4 | uint32_t(R.Type) << 8 | In << 16;
    if (R.Format == 0) {
      add32(Entries, Head);
      add32(Entries, Offset);
      add32(Entries, At);
    } else {
      add32(Entries, Head | At << 20);
      add32(Entries, At >> 12 | Offset << 10);
    }
  }
  Entries.insert(Entries.end(), StoredRelocations.begin(),
                 StoredRelocations.end());

  // The header, those of the segments, and the segments, each at an offset
  // that agrees with its address.
  constexpr uint32_t kPage = 0x1000;
  const uint32_t Count = static_cast<uint32_t>(All.size() + !Entries.empty());
  Bytes &File = Out.File;
  File = {0x7F, 'E', 'L', 'F', ELFCLASS32, ELFDATA2LSB, EV_CURRENT};
  File.resize(EI_NIDENT);
  add16(File, Type);
  add16(File, Machine);
  add32(File, EV_CURRENT);
  add32(File, Type == 0xFE00 ? Out.Record - Text.Address : Packed(Out.Record));
  add32(File, sizeof(Elf32_Ehdr));
  add32(File, 0);
  add32(File, EF_ARM_EABI_VER5);
  add16(File, sizeof(Elf32_Ehdr));
  add16(File, sizeof(Elf32_Phdr));
  add16(File, static_cast<uint16_t>(Count));
  add16(File, 0);
  add16(File, 0);
  add16(File, 0);
  const uint32_t Headers = static_cast<uint32_t>(File.size());
  File.resize(Headers + Count * sizeof(Elf32_Phdr));
  const auto AddSegment = [&](uint32_t Kind, uint32_t Address,
                              const Bytes &Data, uint32_t MemorySize,
                              uint32_t Flags) {
    align(File, kPage);
    const uint32_t At = static_cast<uint32_t>(File.size());
    const uint32_t Fields[] = {
        Kind,       At,    Address, 0, static_cast<uint32_t>(Data.size()),
        MemorySize, Flags, kPage};
    for (size_t F = 0; F < std::size(Fields); ++F)
      put32(File, Headers + Out.Stored.size() * sizeof(Elf32_Phdr) + F * 4,
            Fields[F]);
    Out.Stored.emplace_back(At, static_cast<uint32_t>(Data.size()));
    File.insert(File.end(), Data.begin(), Data.end());
  };
  for (const TestSegment &S : All)
    AddSegment(PT_LOAD, S.Address, S.Data, S.size() + S.ZeroFill, S.Flags);
  if (!Entries.empty())
    AddSegment(0x60000000, 0, Entries, 0, 0);
  return Out;
}

inline Bytes TestModule::signedFile(bool IsCompressed, bool IsEncrypted) const {
  using namespace llvm::ELF;
  const Linked Inner = linked();
  constexpr uint32_t kSignature = 0x80, kHeader = 0xA0, kSegments = 0xE0;
  const size_t HeaderBytes = Inner.Stored.size() * sizeof(Elf32_Phdr);
  const size_t Places = kSegments + HeaderBytes;
  Bytes File = {'S', 'C', 'E', 0};
  add32(File, 3);
  add32(File, 1u << 16 | 0xC0);
  add32(File, 0);
  add64(File, 0x1000);
  add64(File, Inner.File.size());
  add64(File, 0);
  add64(File, 0);
  add64(File, 4);
  add64(File, kSignature);
  add64(File, kHeader);
  add64(File, kSegments);
  add64(File, 0);
  add64(File, Places);
  File.resize(kSignature);
  add64(File, 0x2F00000000000001);
  add32(File, 0);
  add32(File, 8);
  add64(File, 0x0001000000000000);
  File.resize(kHeader);
  File.insert(File.end(), Inner.File.begin(),
              Inner.File.begin() + sizeof(Elf32_Ehdr));
  File.resize(kSegments);
  File.insert(File.end(), Inner.File.begin() + sizeof(Elf32_Ehdr),
              Inner.File.begin() + sizeof(Elf32_Ehdr) + HeaderBytes);
  File.resize(0x1000);
  for (size_t I = 0; I < Inner.Stored.size(); ++I) {
    const auto [At, Size] = Inner.Stored[I];
    const Bytes Plain(Inner.File.begin() + At, Inner.File.begin() + At + Size);
    const Bytes Stored = IsCompressed ? deflated(Plain) : Plain;
    align(File, 16);
    const uint32_t Row[] = {static_cast<uint32_t>(File.size()),
                            0,
                            static_cast<uint32_t>(Stored.size()),
                            0,
                            IsCompressed ? 2u : 1u,
                            0,
                            IsEncrypted ? 1u : 2u,
                            0};
    for (size_t F = 0; F < std::size(Row); ++F)
      put32(File, Places + I * sizeof(Row) + F * 4, Row[F]);
    File.insert(File.end(), Stored.begin(), Stored.end());
  }
  return File;
}

/// The unwind index of functions at \p Starts, by address, from \p At on. The
/// last one is where the code ends.
inline Bytes unwindIndex(uint32_t At, std::initializer_list<uint32_t> Starts) {
  Bytes B;
  for (const uint32_t Start : Starts) {
    add32(B, (Start - (At + static_cast<uint32_t>(B.size()))) & 0x7FFFFFFF);
    const bool IsEnd = Start == *std::prev(Starts.end());
    // Nothing to restore, or r4 and lr for the first.
    add32(B, IsEnd ? 1u : Start == *Starts.begin() ? 0x80A8B0B0 : 0x80B0B0B0);
  }
  return B;
}

inline TestModule program() {
  using namespace llvm::ELF;
  TestModule M;
  Bytes Text = words({
      // start: push {r4, lr}; mov r4, r0; movw r0, message; movt r0, message;
      // mov r1, r4; blx print; movw r3, total; movt r3, total; ldr r2, [r3];
      // add r2, r4; str r2, [r3]; mov r0, r4; blx scale; pop {r4, pc}
      0x4604B510,
      0x0044F240,
      0x1000F2C8,
      0xF0004621,
      0xF240E824,
      0xF2C80308,
      0x681A1301,
      0x601A4422,
      0xF0004620,
      0xBD10E806,
      // stop: movs r0, #0; bx lr
      0x47702000,
      // notify: adds r0, #1; bx lr
      0x47703001,
      // scale: movw r1, factor; movt r1, factor; ldr r1, [r1];
      // mul r0, r0, r1; b report
      0xE3001000,
      0xE3401000,
      0xE5911000,
      0xE0000190,
      0xEA000008,
  });
  const std::string Strings("total %d\n\0one\0two\0\0", 20);
  Text.insert(Text.end(), Strings.begin(), Strings.end());
  // print, report: mvn r0, #0; bx lr; mvn r0, #0, and a place for the list
  // of other uses.
  for (unsigned Stub = 0; Stub < 2; ++Stub)
    for (const uint32_t Word : {0xE3E00000u, 0xE12FFF1Eu, 0xE3E00000u, 0u})
      add32(Text, Word);
  const Bytes Index =
      unwindIndex(kIndex, {kText, kStop, kNotify, kScale, kMessage});
  Text.insert(Text.end(), Index.begin(), Index.end());
  M.Segments = {{kText, PF_R | PF_X, std::move(Text)},
                {kData, PF_R | PF_W, words({kNotify | kThumb, kNames + 5, 5}),
                 /*ZeroFill=*/0x10}};
  // What a branch counts to is its target less what the processor adds.
  M.Relocations = {
      {kText + 0x04, R_ARM_THM_MOVW_ABS_NC, kMessage},
      {kText + 0x08, R_ARM_THM_MOVT_ABS, kMessage},
      {kText + 0x0E, R_ARM_THM_CALL, kPrint - 2},
      {kText + 0x12, R_ARM_THM_MOVW_ABS_NC, kTotal},
      {kText + 0x16, R_ARM_THM_MOVT_ABS, kTotal},
      {kText + 0x22, R_ARM_THM_CALL, kScale - 2},
      {kText + 0x40, R_ARM_JUMP24, kReport - 8},
      {kIndex, R_ARM_PREL31, kText},
      {kIndex + 8, R_ARM_PREL31, kStop},
      {kIndex + 16, R_ARM_PREL31, kNotify},
      {kIndex + 24, R_ARM_PREL31, kScale},
      {kIndex + 32, R_ARM_PREL31, kMessage},
      {kData, R_ARM_ABS32, kNotify | kThumb},
      {kData + 4, R_ARM_ABS32, kNames + 5},
  };
  M.Exports = {
      {"",
       0,
       {{kModuleStart, kText | kThumb}, {kModuleStop, kStop | kThumb}},
       {{kModuleInformation}},
       {},
       0x8000},
      {"sample", 0x1234ABCD, {{0x000000A5, kScale}}, {{0xB6, kTotal}}}};
  M.Imports = {{"SceLibKernel",
                0xCAE9ACE6,
                {{0xFA26BC62, kPrint}, {0x0000ABBA, kReport}},
                {{0x4458BCF3,
                  0,
                  {{kText + 0x30, R_ARM_MOVW_ABS_NC},
                   {kText + 0x34, R_ARM_MOVT_ABS}}}}}};
  M.Start = kText | kThumb;
  M.Stop = kStop | kThumb;
  M.IndexBegin = kIndex;
  M.IndexEnd = kIndexEnd;
  return M;
}

} // namespace neverd::vita_test

#endif // NEVERD_UNITTESTS_LOADER_VITAMODULEFIXTURE_H

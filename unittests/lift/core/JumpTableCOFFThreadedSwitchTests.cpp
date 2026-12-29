//===- JumpTableCOFFThreadedSwitchTests.cpp - Switches behind a switch ----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Two x64 switches over one value, where the compiler lets cases of the first
/// enter the second behind its range check:
///
///           cmp ecx, 15; ja default
///           movsxd rax, ecx; mov r9d, [r11+rax*4+first]; add r9, r11; jmp r9
///   passes: sub ecx, 4; jmp second
///   checks: sub ecx, 4; cmp ecx, 11; ja default
///   second: movsxd rax, ecx; mov r9d, [r11+rax*4+table]; add r9, r11; jmp r9
///
/// No check bounds the second index on the way through `passes`.  Where the
/// value stays the same, the first check does, through the sign extension that
/// both dispatches use.  Where the case takes a number off, only the entries
/// that lead to the case tell its values.  A second table may also be shorter
/// than the range of the first check: the entries then tell where it ends.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/decode/Decoder.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/STLExtras.h"

#include <cstdint>
#include <initializer_list>
#include <set>
#include <utility>
#include <vector>

namespace {
using namespace neverd;

constexpr va_t ImageBase = 0x140000000;
constexpr va_t Entry = ImageBase + 0x1000;
constexpr unsigned FirstEntries = 16;
constexpr unsigned Taken = 4;

enum class Shape {
  Same,        // the second switch takes the value itself
  Shorter,     // it does, and has fewer entries than the first
  Counted,     // every case takes four off
  Loaded,      // and the value is a byte the function reads
  Uncounted,   // the case behind the check does not
  Overwritten, // the case behind the check reads another value
};

/// The values of the first switch whose case enters the second behind its
/// check.  Without the numbers of its entries the case could have any value.
bool passes(Shape S, unsigned Value) {
  return Value == 9 || Value == 10 || (Value == 15 && S != Shape::Shorter);
}

/// The values that never reach a second switch with a shorter table.  Its
/// index then takes no single range of values.
bool leaves(Shape S, unsigned Value) {
  return S == Shape::Shorter && (Value == 2 || Value == 3 || Value == 15);
}

struct Writer {
  std::vector<uint8_t> Code;
  va_t here() const { return Entry + Code.size(); }
  void put(std::initializer_list<uint8_t> Bytes) {
    Code.insert(Code.end(), Bytes);
  }
  size_t u32(uint32_t Value) {
    const size_t At = Code.size();
    for (unsigned I = 0; I < 4; ++I)
      Code.push_back(static_cast<uint8_t>(Value >> (8 * I)));
    return At;
  }
  void patch(size_t At, uint32_t Value) {
    for (unsigned I = 0; I < 4; ++I)
      Code[At + I] = static_cast<uint8_t>(Value >> (8 * I));
  }
  void jumpTo(size_t At, va_t Target) {
    patch(At, static_cast<uint32_t>(Target - (Entry + At + 4)));
  }
  /// Dispatches on ECX and returns where the table's address goes.
  std::pair<va_t, size_t> dispatch() {
    put({0x48, 0x63, 0xc1});       // movsxd rax, ecx
    put({0x45, 0x8b, 0x8c, 0x83}); // mov r9d, [r11+rax*4+table]
    const size_t Table = u32(0);
    put({0x4d, 0x01, 0xd9}); // add r9, r11
    const va_t Branch = here();
    put({0x41, 0xff, 0xe1}); // jmp r9
    return {Branch, Table};
  }
};

struct Fixture {
  BinaryImage Image;
  va_t First = InvalidVA;
  va_t Second = InvalidVA;
  std::vector<va_t> Cases;
};

Fixture makeFixture(Shape S) {
  const unsigned Off = S == Shape::Same || S == Shape::Shorter ? 0 : Taken;
  const unsigned Entries = FirstEntries - (S == Shape::Same ? 0 : Taken);
  Writer W;
  W.put({0x4c, 0x8d, 0x1d}); // lea r11, [rip + __ImageBase]
  W.u32(static_cast<uint32_t>(ImageBase - (W.here() + 4)));
  if (S == Shape::Loaded)
    W.put({0x0f, 0xb6, 0x09}); // movzx ecx, byte ptr [rcx]
  W.put({0x83, 0xf9, FirstEntries - 1, 0x0f, 0x87}); // cmp ecx, 15; ja default
  const size_t FirstDefault = W.u32(0);
  const auto [First, FirstTable] = W.dispatch();

  const va_t Passes = W.here();
  W.put({0xc6, 0x02, 0x01}); // mov byte ptr [rdx], 1
  if (S == Shape::Overwritten)
    W.put({0x41, 0x8b, 0x08}); // mov ecx, [r8]
  else if (S == Shape::Counted || S == Shape::Loaded)
    W.put({0x83, 0xe9, Taken}); // sub ecx, 4
  W.put({0xe9});                // jmp second
  const size_t ToSecond = W.u32(0);

  const va_t Checks = W.here();
  W.put({0xc6, 0x02, 0x02}); // mov byte ptr [rdx], 2
  if (Off)
    W.put({0x83, 0xe9, Taken}); // sub ecx, 4
  W.put({0x83, 0xf9, static_cast<uint8_t>(Entries - 1), 0x0f, 0x87});
  const size_t SecondDefault = W.u32(0); // cmp ecx, 11; ja default
  W.jumpTo(ToSecond, W.here());
  const auto [Second, SecondTable] = W.dispatch();

  std::vector<va_t> Cases;
  for (unsigned Case = 0; Case < Entries; ++Case) {
    Cases.push_back(W.here());
    W.put({0xb8}); // mov eax, case + 1; ret
    W.u32(Case + 1);
    W.put({0xc3});
  }
  const va_t Default = W.here();
  W.jumpTo(FirstDefault, Default);
  W.jumpTo(SecondDefault, Default);
  W.put({0x31, 0xc0, 0xc3}); // xor eax, eax; ret
  const size_t CodeEnd = W.Code.size();
  while (W.Code.size() % 4)
    W.put({0xcc});
  W.patch(FirstTable, static_cast<uint32_t>(W.here() - ImageBase));
  for (unsigned Value = 0; Value < FirstEntries; ++Value)
    W.u32(static_cast<uint32_t>((passes(S, Value)   ? Passes
                                 : leaves(S, Value) ? Default
                                                    : Checks) -
                                ImageBase));
  W.patch(SecondTable, static_cast<uint32_t>(W.here() - ImageBase));
  for (va_t Case : Cases)
    W.u32(static_cast<uint32_t>(Case - ImageBase));
  for (unsigned Slot = Entries; Slot < FirstEntries; ++Slot)
    W.u32(0xcccccccc); // no entry of the table

  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  Image.Base = ImageBase;
  Image.Entry = Entry;
  Segment Text;
  Text.Name = ".text";
  Text.VA = Entry;
  Text.Size = Text.FileSz = W.Code.size();
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data = W.Code;
  Image.Segments.push_back(std::move(Text));
  Section Sec;
  Sec.Name = ".text";
  Sec.VA = Entry;
  Sec.Size = W.Code.size();
  Sec.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Image.Sections.push_back(std::move(Sec));
  Image.Symbols.push_back(Symbol::makeFunc(Entry, CodeEnd));
  Image.Symbols.front().Name = "threaded_switch_fixture";
  Image.KnownCodeRanges.emplace_back(Entry, Entry + CodeEnd);
  return {std::move(Image), First, Second, std::move(Cases)};
}

LowFunc recover(const Fixture &F) {
  Decoder D;
  EXPECT_TRUE(D.init(F.Image.Arch, F.Image.Mode));
  CFGBuilder Builder;
  std::set<va_t> Entries{Entry};
  Builder.setKnownFuncEntries(&Entries);
  return Builder.build(F.Image, D, Entry, "threaded_switch_fixture");
}

/// The proved table of the jump at \p Branch.
const JumpTable *tableAt(const LowFunc &Low, va_t Branch) {
  const auto Table = llvm::find_if(Low.JumpTables, [&](const JumpTable &T) {
    return T.InsnAddr == Branch && !T.AnalysisOnly;
  });
  return Table == Low.JumpTables.end() ? nullptr : &*Table;
}

TEST(COFFThreadedSwitch, ACaseEntersTheNextSwitchBehindItsCheck) {
  for (const Shape S :
       {Shape::Same, Shape::Shorter, Shape::Counted, Shape::Loaded}) {
    SCOPED_TRACE(static_cast<int>(S));
    const Fixture F = makeFixture(S);
    const LowFunc Low = recover(F);
    EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
    const JumpTable *First = tableAt(Low, F.First);
    const JumpTable *Second = tableAt(Low, F.Second);
    ASSERT_NE(First, nullptr);
    ASSERT_NE(Second, nullptr);
    EXPECT_EQ(First->Targets.size(), FirstEntries);
    EXPECT_EQ(Second->Targets, F.Cases);
  }
}

// A value that the first jump says nothing of, or that is past the table, is
// a way into the second jump without a bound.
TEST(COFFThreadedSwitch, AnIndexTheCaseDoesNotTellStaysUnresolved) {
  for (const Shape S : {Shape::Uncounted, Shape::Overwritten}) {
    SCOPED_TRACE(static_cast<int>(S));
    const Fixture F = makeFixture(S);
    const LowFunc Low = recover(F);
    EXPECT_EQ(tableAt(Low, F.Second), nullptr);
  }
}

} // namespace

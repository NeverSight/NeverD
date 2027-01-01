//===- CFrameRecordTests.cpp - The members of a frame's C record ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Check where a frame's record places its members and what it says of the
/// bytes between them.
//===----------------------------------------------------------------------===//

#include "../../../lib/backend/c/CFrameRecord.h"
#include "SourceCallExecution.h"
#include "gtest/gtest.h"

#include "neverd/ir/FrameRegion.h"
#include "neverd/ir/NdTypes.h"
#include "neverd/ir/TargetRegInfo.h"

#include "llvm/ADT/StringRef.h"

#include <cstdint>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace {

using namespace neverd;

TypeRef integer(uint16_t Bytes) { return NdType::makeInt(Bytes, false); }

// A gap that a member's alignment makes on its own prints as nothing, so every
// compiler of the target has to make it.
TEST(CFrameRecordLayout, ItsPaddingIsTheCompilers) {
  const struct {
    Arch TheArch;
    BinaryFormat Format;
    const char *Triple;
  } Targets[] = {
      {Arch::X64, BinaryFormat::COFF, "x86_64-pc-windows-msvc"},
      {Arch::X64, BinaryFormat::COFF, "x86_64-w64-windows-gnu"},
      {Arch::X64, BinaryFormat::ELF, "x86_64-linux-gnu"},
      {Arch::X64, BinaryFormat::MachO, "x86_64-apple-macosx"},
      {Arch::AArch64, BinaryFormat::COFF, "aarch64-pc-windows-msvc"},
      {Arch::AArch64, BinaryFormat::ELF, "aarch64-linux-gnu"},
      {Arch::AArch64, BinaryFormat::MachO, "arm64-apple-macosx"},
      {Arch::X86, BinaryFormat::COFF, "i686-pc-windows-msvc"},
      {Arch::X86, BinaryFormat::COFF, "i686-w64-windows-gnu"},
      {Arch::X86, BinaryFormat::ELF, "i686-linux-gnu"},
      {Arch::X86, BinaryFormat::MachO, "i386-apple-macosx"},
      {Arch::ARM, BinaryFormat::ELF, "armv7-linux-gnueabihf"},
      {Arch::ARM, BinaryFormat::COFF, "thumbv7-pc-windows-msvc"},
      {Arch::ARM, BinaryFormat::MachO, "armv7-apple-ios"},
      {Arch::MIPS32, BinaryFormat::ELF, "mips-linux-gnu"},
      {Arch::MIPS64, BinaryFormat::ELF, "mips64-linux-gnuabi64"},
      {Arch::RISCV32, BinaryFormat::ELF, "riscv32-linux-gnu"},
      {Arch::RISCV64, BinaryFormat::ELF, "riscv64-linux-gnu"},
      {Arch::PPC32, BinaryFormat::ELF, "powerpc-linux-gnu"},
      {Arch::PPC64LE, BinaryFormat::ELF, "powerpc64le-linux-gnu"},
      {Arch::SPARC32, BinaryFormat::ELF, "sparc-linux-gnu"},
      {Arch::SPARC64, BinaryFormat::ELF, "sparcv9-linux-gnu"},
      {Arch::AVR, BinaryFormat::ELF, "avr"},
      {Arch::M68K, BinaryFormat::ELF, "m68k-linux-gnu"},
  };
  struct Member {
    const char *Type;
    const char *Count;
    TypeRef Is;
  };
  const auto Int = [](uint16_t Bytes) { return NdType::makeInt(Bytes, false); };
  for (const auto &Target : Targets) {
    SCOPED_TRACE(Target.Triple);
    const TypeRef Pointer = NdType::makePtr();
    Pointer->Size = getTargetRegInfo(Target.TheArch).PointerSize;
    std::vector<Member> Members{
        {"unsigned char", "", Int(1)},
        {"unsigned char", "[3]", NdType::makeArray(Int(1), 3, 3)},
        {"unsigned short", "", Int(2)},
        {"__UINT32_TYPE__", "", Int(4)},
        {"__UINT32_TYPE__", "[3]", NdType::makeArray(Int(4), 3, 12)},
        {"__UINT64_TYPE__", "", Int(8)},
        {"float", "", NdType::makeFloat(4)},
        {"void *", "", Pointer},
        // Only its definition tells how a compiler aligns it.
        {"struct outer", "", NdType::makeNamedRecord("outer", 8)},
    };
    if (Target.TheArch != Arch::AVR)
      Members.push_back({"double", "", NdType::makeFloat(8)});
    if (Pointer->Size == 8)
      Members.push_back({"unsigned __int128", "", Int(16)});
    std::string Text = "struct outer { __UINT64_TYPE__ a; };\n";
    unsigned Records = 0, Padded = 0;
    for (const Member &A : Members)
      for (const Member &B : Members) {
        const std::string Name = "struct r" + std::to_string(Records++);
        const auto Expect = [&](const std::string &Value, uint64_t Is) {
          Text += "_Static_assert(" + Value + " == " + std::to_string(Is) +
                  ", \"" + Name + "\");\n";
        };
        Text += Name + " { " + A.Type + " a" + A.Count + "; " + B.Type + " b" +
                B.Count + "; };\n";
        const uint64_t Behind = A.Is->Size;
        CFrameRecordLayout Both(Target.TheArch, Target.Format);
        Both.add(A.Is, Behind);
        Both.add(B.Is, Behind + B.Is->Size);
        for (const unsigned Wanted : {1, 2, 4, 8, 16}) {
          const std::string Object =
              "o" + std::to_string(Records) + "_" + std::to_string(Wanted);
          Text += Both.alignedTo(Wanted) + Name + " " + Object + ";\n";
          Text += "_Static_assert(__alignof__(" + Object +
                  ") >= " + std::to_string(Wanted) + ", \"" + Object + "\");\n";
        }
        for (uint64_t At = Behind + 1; At < Behind + 16; ++At) {
          CFrameRecordLayout Record(Target.TheArch, Target.Format);
          Record.add(A.Is, Behind);
          if (!Record.pads(At, B.Is))
            continue;
          ++Padded;
          Expect("__builtin_offsetof(" + Name + ", b)", At);
          Record.add(B.Is, At + B.Is->Size);
          for (uint64_t Size = Record.end() + 1; Size < Record.end() + 16;
               ++Size)
            if (Record.rounds(Size))
              Expect("sizeof(" + Name + ")", Size);
        }
      }
    // A byte before two, four and eight, at least.
    EXPECT_EQ(Padded >= 3, Target.TheArch != Arch::AVR) << Padded;
    const std::string Option = std::string("--target=") + Target.Triple;
    source_call_execution_test::checkSyntax(
        Text, {Option, "-ffreestanding", "-Wno-everything"});
  }
}

TEST(CFrameRecordLayout, M68KElidesOnlyCommonCompilerPadding) {
  CFrameRecordLayout Layout(Arch::M68K, BinaryFormat::ELF);
  Layout.add(integer(1), 1);
  EXPECT_TRUE(Layout.pads(2, integer(2)));
  EXPECT_FALSE(Layout.pads(4, integer(2)));
  for (const auto &Type :
       {integer(8), NdType::makeFloat(4), NdType::makeFloat(8)}) {
    EXPECT_FALSE(Layout.pads(2, Type));
    EXPECT_FALSE(Layout.pads(Type->Size, Type));
  }
  Layout.add(integer(2), 4);
  Layout.add(integer(1), 5);
  EXPECT_TRUE(Layout.rounds(6));
}

TEST(CFrameRecordLayout, MemberAndTailPaddingMustAgreeAcrossCompilers) {
  auto Pointer = NdType::makePtr();
  Pointer->Size = 4;
  const auto TwoBytes = NdType::makeArray(integer(1), 2, 2);
  for (const auto &Type :
       {integer(4), Pointer, NdType::makeArray(integer(4), 3, 12)}) {
    CFrameRecordLayout Layout(Arch::M68K, BinaryFormat::ELF);
    // After one byte the compiler can place the member at two or four.
    // After three bytes both alignments put it at four.
    Layout.add(integer(1), 1);
    EXPECT_FALSE(Layout.pads(2, Type));
    EXPECT_FALSE(Layout.pads(4, Type));
    Layout.add(TwoBytes, 3);
    EXPECT_TRUE(Layout.pads(4, Type));

    const uint64_t End = 4 + Type->Size;
    Layout.add(Type, End);
    Layout.add(integer(1), End + 1);
    EXPECT_FALSE(Layout.rounds(End + 2));
    EXPECT_FALSE(Layout.rounds(End + 4));
    Layout.add(TwoBytes, End + 3);
    EXPECT_TRUE(Layout.rounds(End + 4));
  }
}

TEST(CFrameRecordLayout, OnlyWhatEveryCompilerAlignsIsLeftOut) {
  // Behind one byte.
  const auto Pads = [](uint64_t Offset, const TypeRef &Type) {
    CFrameRecordLayout Layout(Arch::X64, BinaryFormat::ELF);
    Layout.add(integer(1), 1);
    return Layout.pads(Offset, Type);
  };
  EXPECT_TRUE(Pads(8, integer(8)));
  EXPECT_TRUE(Pads(8, NdType::makeArray(integer(8), 2, 16)));
  EXPECT_FALSE(Pads(3, integer(3)));
  EXPECT_FALSE(Pads(4, integer(3)));
  // Its definition may ask for less than its size.
  EXPECT_FALSE(Pads(8, NdType::makeNamedRecord("Pair", 8)));
}

TEST(CFrameRecordLayout, AnObjectIsAlignedAsItsMembersMayNeed) {
  // C refuses an alignment below the one a member has.
  const auto Aligned = [](const TypeRef &Type, uint64_t Bytes,
                          uint64_t Wanted) {
    CFrameRecordLayout Layout(Arch::X64, BinaryFormat::ELF);
    Layout.add(Type, Bytes);
    return Layout.alignedTo(Wanted);
  };
  EXPECT_EQ(Aligned(nullptr, 3, 2), "_Alignas(2) ");
  EXPECT_EQ(Aligned(NdType::makeArray(integer(1), 16, 16), 16, 8),
            "_Alignas(8) ");
  EXPECT_EQ(Aligned(integer(32), 32, 8), "_Alignas(16) ");
  // An x87 number needs more than its bytes tell.
  EXPECT_EQ(Aligned(NdType::makeFloat(10), 16, 8), "_Alignas(16) ");
  // What a record needs is known from its definition, or else from its size.
  const TypeRef Words = NdType::makeNamedRecord("Words", 16);
  EXPECT_EQ(Aligned(Words, 16, 8), "_Alignas(16) ");
  Words->Alignment = 4;
  EXPECT_EQ(Aligned(Words, 16, 8), "_Alignas(8) ");
}

/// A record whose first byte lies \p Below the entry stack pointer.
struct Record {
  FrameByteSet Used, Reached;
  int64_t Below;
  CFrameRecordMembers Members;

  explicit Record(int64_t Below, std::set<std::string> Names = {})
      : Below(Below),
        Members(
            Arch::X64, BinaryFormat::ELF, std::move(Names),
            [this](uint64_t At, uint64_t End) -> CFrameBytes {
              auto [Uses, Until] = Used.from(At, End);
              bool Reaches = false;
              if (!Uses)
                std::tie(Reaches, Until) = Reached.from(At, Until);
              return {Uses, Reaches, static_cast<uint64_t>(Until)};
            },
            [this](uint64_t At) {
              return frameSlotName(static_cast<int64_t>(At) - this->Below);
            }) {}

  Record &has(uint64_t Offset, uint16_t Bytes, const std::string &Name) {
    Members.add(Offset, integer(Bytes), Bytes,
                "uint" + std::to_string(8 * Bytes) + "_t " + Name);
    return *this;
  }
  /// The declarations of all \p Size bytes, in one line.
  std::string text(uint64_t Size) {
    Members.finish(Size);
    return llvm::StringRef(Members.text(" ")).rtrim().str();
  }
};

TEST(CFrameRecordMembers, OnlyIdleBytesAreAGap) {
  // Nothing uses the bytes behind `a` and `c`. The compiler aligns `b`, and
  // the size, by itself.
  EXPECT_EQ(Record(32).has(0, 4, "a").has(8, 8, "b").has(16, 4, "c").text(24),
            " uint32_t a;\n uint64_t b;\n uint32_t c;");
  // Bytes it does not leave out have to print.
  EXPECT_EQ(Record(48).has(0, 4, "a").has(16, 8, "b").has(24, 4, "c").text(40),
            " uint32_t a;\n uint8_t gap4[12];\n uint64_t b;\n uint32_t c;\n"
            " uint8_t gap1C[12];");
  // So do those a record of nothing else begins and ends with.
  EXPECT_EQ(Record(32).has(8, 8, "b").text(32),
            " uint8_t gap0[8];\n uint64_t b;\n uint8_t gap10[16];");
  EXPECT_EQ(Record(32).text(16), " uint8_t gap0[16];");
  EXPECT_TRUE(Record(32).Members.empty());
}

TEST(CFrameRecordMembers, TheProgramsBytesGoByTheirPlace) {
  // A callee can write behind an address it is handed, which a gap would
  // deny. Padding is as large as the bytes are.
  Record Handed(32);
  Handed.Reached.add(4, 16);
  EXPECT_EQ(Handed.has(0, 4, "a").has(16, 8, "b").text(24),
            " uint32_t a;\n uint8_t var_m1C[12];\n uint64_t b;");
  Record Padded(32);
  Padded.Reached.add(4, 8);
  EXPECT_EQ(Padded.has(0, 4, "a").has(8, 8, "b").text(16),
            " uint32_t a;\n uint64_t b;");
  // An access of the function's own needs a name for them all the same.
  Record Read(32);
  Read.Used.add(6, 7);
  EXPECT_EQ(Read.has(0, 4, "a").has(8, 8, "b").text(16),
            " uint32_t a;\n uint8_t gap4[2];\n uint8_t var_m1A[1];\n"
            " uint64_t b;");
  // Runs of different use stay apart, and idle ones that adjoin do not.
  Record Mixed(64);
  Mixed.Used.add(8, 12);
  Mixed.Reached.add(8, 24);
  EXPECT_EQ(Mixed.has(0, 8, "a").has(48, 8, "b").text(56),
            " uint64_t a;\n uint8_t var_m38[4];\n uint8_t var_m34[12];\n"
            " uint8_t gap18[24];\n uint64_t b;");
  Record Behind(64);
  Behind.Reached.add(32, 48);
  EXPECT_EQ(Behind.has(0, 8, "a").has(48, 8, "b").text(56),
            " uint64_t a;\n uint8_t gap8[24];\n uint8_t var_m20[16];\n"
            " uint64_t b;");
}

TEST(CFrameRecordMembers, IdleRunsAreOneGap) {
  // A record of several pieces tells of the bytes between them on their own.
  CFrameRecordMembers Members(
      Arch::X64, BinaryFormat::ELF, {},
      [](uint64_t At, uint64_t End) -> CFrameBytes {
        return {At == 24, false, std::min(End, At + 8)};
      },
      [](uint64_t At) { return "at" + std::to_string(At); });
  Members.finish(40);
  EXPECT_EQ(Members.text(""),
            "uint8_t gap0[24];\nuint8_t at24[8];\nuint8_t gap20[8];\n");
}

TEST(CFrameRecordMembers, NoTwoMembersShareAName) {
  Record Taken(32, {"gap4", "gap4_", "var_m8"});
  Taken.Used.add(24, 32);
  EXPECT_EQ(Taken.has(0, 4, "gap4_").has(16, 8, "gap4").text(32),
            " uint32_t gap4_;\n uint8_t gap4__[12];\n uint64_t gap4;\n"
            " uint8_t var_m8_[8];");
}

TEST(CFrameRecordMembers, ARecordIsAlignedAsItsPlaceIs) {
  const auto Aligned = [](uint16_t Bytes, uint64_t Wanted) {
    Record R(32);
    R.has(0, Bytes, "a");
    return R.Members.alignedTo(Wanted);
  };
  EXPECT_EQ(Aligned(8, 8), "");
  EXPECT_EQ(Aligned(4, 8), "_Alignas(8) ");
  EXPECT_EQ(Aligned(8, 16), "_Alignas(16) ");
  EXPECT_EQ(Aligned(16, 8), "");
}

TEST(FrameByteSet, KeepsWhatWasAddedFirst) {
  using Run = std::pair<bool, int64_t>;
  FrameByteSet Set;
  EXPECT_EQ(Set.from(0, 8), Run(false, 8));
  Set.add(-8, -4);
  Set.add(4, 8);
  EXPECT_EQ(Set.from(-8, 8), Run(true, -4));
  EXPECT_EQ(Set.from(-6, 8), Run(true, -4));
  EXPECT_EQ(Set.from(-6, -5), Run(true, -5));
  EXPECT_EQ(Set.from(-4, 8), Run(false, 4));
  EXPECT_EQ(Set.from(-4, 0), Run(false, 0));
  EXPECT_EQ(Set.from(8, 16), Run(false, 16));
  // Only what is missing between the two is added.
  Set.add(-6, 12);
  EXPECT_EQ(Set.from(-8, 16), Run(true, -4));
  EXPECT_EQ(Set.from(-4, 16), Run(true, 4));
  EXPECT_EQ(Set.from(4, 16), Run(true, 8));
  EXPECT_EQ(Set.from(8, 16), Run(true, 12));
  EXPECT_EQ(Set.from(12, 16), Run(false, 16));
  Set.clear();
  EXPECT_EQ(Set.from(-8, 16), Run(false, 16));
}

} // namespace

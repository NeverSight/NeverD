//===- FastJumpTableTests.cpp - Tables whose index nothing checks --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Where the fast decompile route takes a jump table to end whose index no
/// test bounds, as an interpreter's by the operation field of the
/// instruction it read: the field can hold more values than the table has
/// entries, and what lies past the table is no case of the function. And
/// what it makes of a table several jumps go by, and of one jump several
/// reads of a table lead to.
///
//===----------------------------------------------------------------------===//

#include "FastTestImage.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Support/Endian.h"

#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using namespace neverd;
using fasttest::functionText;

namespace {

constexpr va_t Text = 0x401000, Table = 0x402000;

//   step:    movzbl (%rdi), %eax; andl $7, %eax; jmpq *Table(,%rax,8);
//            movl $10, %eax; ret; movl $20, %eax; ret; movl $30, %eax; ret
//   other:   movl $40, %eax; ret
constexpr uint8_t Code[] = {0x0f, 0xb6, 0x07, 0x83, 0xe0, 0x07, 0xff, 0x24,
                            0xc5, 0x00, 0x20, 0x40, 0x00, 0xb8, 0x0a, 0x00,
                            0x00, 0x00, 0xc3, 0xb8, 0x14, 0x00, 0x00, 0x00,
                            0xc3, 0xb8, 0x1e, 0x00, 0x00, 0x00, 0xc3, 0x90,
                            0xb8, 0x28, 0x00, 0x00, 0x00, 0xc3};
constexpr va_t First = Text + 0xd, Second = Text + 0x13, Third = Text + 0x19;
constexpr va_t Other = Text + 0x20;

/// Adds a record of \p Size bytes of code of one function at \p Begin, as
/// unwind tables keep it.
void describe(BinaryImage &Image, va_t Begin, uint64_t Size) {
  ExceptionFunction Record;
  Record.CodeRange = {Begin, Begin + Size};
  Record.Encoding = ExceptionEncoding::DwarfFDE;
  Image.ExceptionMetadata.Functions.push_back(Record);
  Image.ExceptionMetadata.rebuildIndex();
}

/// What the memory of the table is once the image is loaded. An object file
/// is loaded by linking it, which its relocations tell how to do.
enum class TableMemory { ReadOnly, DeclaredReadOnly, Writable, OfAnObject };

/// Makes \p Image an object file whose relocations write \p Bytes bytes at
/// \p Slots, which are in \p Known where the loader knows what they name.
void relocate(BinaryImage &Image, llvm::ArrayRef<va_t> Slots, unsigned Bytes,
              std::set<uint64_t> &Known) {
  Image.IsRelocatable = true;
  Image.LoadsAtLinkAddress = false;
  if (!Image.ObjectRelocationWriteBytes)
    Image.ObjectRelocationWriteBytes.emplace();
  for (va_t Slot : Slots) {
    Known.insert(Slot);
    for (unsigned I = 0; I < Bytes; ++I)
      Image.ObjectRelocationWriteBytes->insert(Slot + I);
  }
}

/// The text of a fixed ELF image whose table holds \p Entries, with a record
/// of where the code of `step` ends where \p Described is set.
std::string textWith(std::initializer_list<uint64_t> Entries,
                     TableMemory Memory = TableMemory::ReadOnly,
                     bool Described = false) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.LoadsAtLinkAddress = true;
  Image.Base = 0x400000;
  Image.Entry = Text;
  fasttest::mapBytes(Image, ".text", Text,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  std::vector<uint8_t> Bytes(Entries.size() * sizeof(uint64_t));
  uint8_t *At = Bytes.data();
  for (uint64_t Entry : Entries) {
    llvm::support::endian::write64le(At, Entry);
    At += sizeof(uint64_t);
  }
  const bool Written = Memory == TableMemory::DeclaredReadOnly ||
                       Memory == TableMemory::Writable;
  fasttest::mapBytes(Image, Written ? ".data.rel.ro" : ".rodata", Table,
                     Written ? SegmentFlags::Readable | SegmentFlags::Writable
                             : SegmentFlags::Readable,
                     Bytes.data(), Bytes.data() + Bytes.size());
  if (Memory == TableMemory::DeclaredReadOnly) {
    ELFProgramHeader Declared;
    Declared.Type = llvm::ELF::PT_GNU_RELRO;
    Declared.VirtualAddress = Table;
    Declared.MemorySize = Bytes.size();
    Image.ELFMetadata.emplace().ProgramHeaders.push_back(Declared);
  }
  if (Memory == TableMemory::OfAnObject) {
    std::vector<va_t> Slots;
    for (size_t I = 0; I < Entries.size(); ++I)
      if (std::data(Entries)[I] >= Text)
        Slots.push_back(Table + I * sizeof(uint64_t));
    relocate(Image, Slots, sizeof(uint64_t), Image.CodePtrRelocSlots);
  }
  if (Described)
    describe(Image, Text, 0x1f);
  return fasttest::decompile(Image, {{Text, "step"}, {Other, "other"}});
}

void expectThreeCases(const std::string &Whole) {
  const std::string Step = functionText(Whole, "step");
  for (const char *Part :
       {"case 0:", "case 1:", "case 2:", "return 0xa;", "return 0x14;",
        "return 0x1e;",
        "default:", "// nothing bounds the index; its table ends after 2"})
    EXPECT_NE(Step.find(Part), std::string::npos) << Part << "\n" << Whole;
  for (const char *Part : {"case 3:", "0x28", "goto"})
    EXPECT_EQ(Step.find(Part), std::string::npos) << Part << "\n" << Whole;
}

// The table ends where a slot holds no address of code, where the memory
// the image maps ends, and where a slot holds the entry of a function.
TEST(FastJumpTables, ATableNothingBoundsEndsAtWhatIsNoCase) {
  expectThreeCases(textWith({First, Second, Third, 0x1234, First}));
  expectThreeCases(textWith({First, Second, Third}));
  expectThreeCases(textWith({First, Second, Third, Other, 5}));
}

// A table the linker declares read-only once it is loaded is one, wherever in
// a page it ends; one in memory the program writes is not known for good.
TEST(FastJumpTables, ATableDeclaredReadOnlyIsReadAsSuch) {
  expectThreeCases(
      textWith({First, Second, Third}, TableMemory::DeclaredReadOnly));
  const std::string Whole =
      textWith({First, Second, Third}, TableMemory::Writable);
  EXPECT_NE(Whole.find("// step at 0x401000 is left out: the computed jump at "
                       "0x401006: an entry of its jump table at 0x402000 is "
                       "not in memory that is read-only once loaded"),
            std::string::npos)
      << Whole;
}

// The addresses in a table of an object file are those its relocations put
// there, and it ends at a slot they write no address of code to.
TEST(FastJumpTables, ATableOfAnObjectHoldsWhatItsRelocationsWrite) {
  expectThreeCases(textWith({First, Second, Third}, TableMemory::OfAnObject));
  expectThreeCases(
      textWith({First, Second, Third, 0x1234, First}, TableMemory::OfAnObject));
}

// As many entries as the index has values: the table is whole.
TEST(FastJumpTables, ATableAsLongAsItsIndexEndsNowhere) {
  const std::string Whole = textWith(
      {First, Second, Third, First, Second, Third, First, Second, Other});
  const std::string Step = functionText(Whole, "step");
  EXPECT_NE(Step.find("case 7:"), std::string::npos) << Whole;
  EXPECT_EQ(Step.find("default:"), std::string::npos) << Whole;
}

// One case is no table: a slot that holds no code after it leaves the
// function out, as before it does.
TEST(FastJumpTables, OneCaseIsNoTable) {
  for (const std::string &Whole :
       {textWith({First, 0x1234, Third}), textWith({0x1234, Second, Third})})
    EXPECT_NE(Whole.find("// step at 0x401000 is left out: the computed jump "
                         "at 0x401006: the entry of its jump table at "),
              std::string::npos)
        << Whole;
}

// Functions that go by one table at more than one place:
//
//   0x00 two_ways: movzbl (%rdi), %eax; test %rsi, %rsi; je 1f;
//                  andl $1, %eax; jmpq *Four(,%rax,8);
//                  1: andl $3, %eax; jmpq *Four(,%rax,8);
//                  movl $10, %eax; ret; and so with 20, 30 and 40
//   0x40 runs:     xorl %edx, %edx; movzbl (%rdi), %eax; andl $3, %eax;
//                  movq Ops(,%rax,8), %rax; jmp 9f;
//                  op 0: addl $1, %edx; incq %rdi; movzbl (%rdi), %eax;
//                        andl $3, %eax; movq Ops(,%rax,8), %rax; jmp 9f;
//                  op 1: addl $2, %edx; the same;
//                  op 2: shll $1, %edx; the same without the jump;
//                  9: jmpq *%rax; op 3: movl %edx, %eax; ret
//   0xa0 strays:   xorl %edx, %edx; movzbl (%rdi), %eax; andl $1, %eax;
//                  movq Odd(,%rax,8), %rax; jmp 9f;
//                  op 0: addl $1, %edx; movq 8(%rdi), %rax;
//                  9: jmpq *%rax; op 1: movl %edx, %eax; ret
constexpr uint8_t SharedCode[] = {
    0x0f, 0xb6, 0x07, 0x48, 0x85, 0xf6, 0x74, 0x0a, 0x83, 0xe0, 0x01, 0xff,
    0x24, 0xc5, 0x00, 0x20, 0x40, 0x00, 0x83, 0xe0, 0x03, 0xff, 0x24, 0xc5,
    0x00, 0x20, 0x40, 0x00, 0xb8, 0x0a, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x14,
    0x00, 0x00, 0x00, 0xc3, 0xb8, 0x1e, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x28,
    0x00, 0x00, 0x00, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x31, 0xd2, 0x0f, 0xb6, 0x07, 0x83, 0xe0, 0x03,
    0x48, 0x8b, 0x04, 0xc5, 0x20, 0x20, 0x40, 0x00, 0xeb, 0x3f, 0x83, 0xc2,
    0x01, 0x48, 0xff, 0xc7, 0x0f, 0xb6, 0x07, 0x83, 0xe0, 0x03, 0x48, 0x8b,
    0x04, 0xc5, 0x20, 0x20, 0x40, 0x00, 0xeb, 0x29, 0x83, 0xc2, 0x02, 0x48,
    0xff, 0xc7, 0x0f, 0xb6, 0x07, 0x83, 0xe0, 0x03, 0x48, 0x8b, 0x04, 0xc5,
    0x20, 0x20, 0x40, 0x00, 0xeb, 0x13, 0xd1, 0xe2, 0x48, 0xff, 0xc7, 0x0f,
    0xb6, 0x07, 0x83, 0xe0, 0x03, 0x48, 0x8b, 0x04, 0xc5, 0x20, 0x20, 0x40,
    0x00, 0xff, 0xe0, 0x89, 0xd0, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x31, 0xd2, 0x0f, 0xb6, 0x07, 0x83, 0xe0, 0x01,
    0x48, 0x8b, 0x04, 0xc5, 0x40, 0x20, 0x40, 0x00, 0xeb, 0x07, 0x83, 0xc2,
    0x01, 0x48, 0x8b, 0x47, 0x08, 0xff, 0xe0, 0x89, 0xd0, 0xc3};
/// The tables Four, Ops and Odd, one after the other.
constexpr uint64_t SharedTables[] = {
    Text + 0x1c, Text + 0x22, Text + 0x28, Text + 0x2e, Text + 0x52,
    Text + 0x68, Text + 0x7e, Text + 0x93, Text + 0xb2, Text + 0xbb};

std::string sharedText() {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.LoadsAtLinkAddress = true;
  Image.Base = 0x400000;
  fasttest::mapBytes(Image, ".text", Text,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(SharedCode), std::end(SharedCode));
  uint8_t Bytes[sizeof(SharedTables)];
  for (size_t I = 0; I < std::size(SharedTables); ++I)
    llvm::support::endian::write64le(Bytes + I * sizeof(uint64_t),
                                     SharedTables[I]);
  fasttest::mapBytes(Image, ".rodata", Table, SegmentFlags::Readable,
                     std::begin(Bytes), std::end(Bytes));
  return fasttest::decompile(
      Image,
      {{Text, "two_ways"}, {Text + 0x40, "runs"}, {Text + 0xa0, "strays"}});
}

// Each jump has the cases its own index can name.
TEST(FastJumpTables, JumpsByOneTableEachHaveTheirOwnCases) {
  const std::string Whole = sharedText();
  const std::string Ways = functionText(Whole, "two_ways");
  const size_t Wide = Ways.find("switch ((uint32_t)rax & 3) {");
  const size_t Narrow = Ways.find("switch ((uint32_t)rax & 1) {");
  ASSERT_NE(Wide, std::string::npos) << Whole;
  ASSERT_NE(Narrow, std::string::npos) << Whole;
  const auto Cases = [&](size_t From) {
    unsigned Count = 0;
    const size_t End = Ways.find("    }\n    }\n", From);
    for (size_t At = From;
         (At = Ways.find("case ", At + 1)) != std::string::npos && At < End;)
      ++Count;
    return Count;
  };
  EXPECT_EQ(Cases(Wide), 4u) << Ways;
  EXPECT_EQ(Cases(Narrow), 2u) << Ways;
}

// Every operation of an interpreter leaves in one register where the next
// one starts and goes to the one jump they share: the register is what the
// jump goes by, and the operations are its cases.
TEST(FastJumpTables, AJumpEveryOperationSharesGoesByTheAddress) {
  const std::string Whole = sharedText();
  const std::string Runs = functionText(Whole, "runs");
  for (const char *Part : {"uint32_t runs(uint8_t *rdi)\n", "switch (rax) {",
                           "case 0x401052:", "case 0x401068:", "case 0x40107e:",
                           "case 0x401093:", "return (uint32_t)rdx;"})
    EXPECT_NE(Runs.find(Part), std::string::npos) << Part << "\n" << Whole;
  EXPECT_EQ(Runs.find("goto"), std::string::npos) << Runs;
}

// Where one of the ways there brings something else, the jump may leave the
// function's code for anywhere.
TEST(FastJumpTables, AJumpOneWayBringsAnotherAddressToStaysOpen) {
  const std::string Strays = functionText(sharedText(), "strays");
  EXPECT_EQ(Strays.find("switch"), std::string::npos) << Strays;
  EXPECT_NE(Strays.find("runtime target, not followed at 0x4010b9"),
            std::string::npos)
      << Strays;
}

/// An ELF image of \p Code with \p Tables behind it.
BinaryImage elfImage(llvm::ArrayRef<uint8_t> Code,
                     llvm::ArrayRef<uint8_t> Tables) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.LoadsAtLinkAddress = true;
  Image.Base = 0x400000;
  fasttest::mapBytes(Image, ".text", Text,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Code.begin(), Code.end());
  fasttest::mapBytes(Image, ".rodata", Table, SegmentFlags::Readable,
                     Tables.begin(), Tables.end());
  return Image;
}

/// The cases of the switch \p From starts in \p Of, by their label.
std::vector<unsigned> casesFrom(const std::string &Of, size_t From) {
  std::vector<unsigned> Cases;
  const size_t Column = From - (Of.rfind('\n', From) + 1);
  const std::string Label = "\n" + std::string(Column, ' ') + "case ";
  const size_t End = Of.find("\n" + std::string(Column, ' ') + "}\n", From);
  for (size_t At = Of.find(Label, From); At < End; At = Of.find(Label, At + 1))
    Cases.push_back(std::stoul(Of.substr(At + Label.size())));
  return Cases;
}

// The index is given 0, 1 and 3 on the ways to a check of its low half:
//
//   checked: xorl %eax, %eax; testl %edi, %edi; je 1f; movl $3, %eax;
//            testl %esi, %esi; je 1f; movl $1, %eax;
//            1: cmpl $1, %eax; ja 2f; leaq Table(%rip), %rcx;
//            movslq (%rcx,%rax,4), %rax; addq %rcx, %rax; jmpq *%rax;
//            movl $20, %eax; ret; movl $21, %eax; ret;
//            2: movl $22, %eax; ret
//   other:   movl $23, %eax; ret
//
// Two entries lie behind those of the two cases, each the offset of `other`.
constexpr uint8_t CheckedCode[] = {
    0x31, 0xc0, 0x85, 0xff, 0x74, 0x0e, 0xb8, 0x03, 0x00, 0x00, 0x00, 0x85,
    0xf6, 0x74, 0x05, 0xb8, 0x01, 0x00, 0x00, 0x00, 0x83, 0xf8, 0x01, 0x77,
    0x1c, 0x48, 0x8d, 0x0d, 0xe0, 0x0f, 0x00, 0x00, 0x48, 0x63, 0x04, 0x81,
    0x48, 0x01, 0xc8, 0xff, 0xe0, 0xb8, 0x14, 0x00, 0x00, 0x00, 0xc3, 0xb8,
    0x15, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x16, 0x00, 0x00, 0x00, 0xc3, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xb8, 0x17, 0x00, 0x00, 0x00, 0xc3};
constexpr uint8_t CheckedTable[] = {0x29, 0xf0, 0xff, 0xff, 0x2f, 0xf0,
                                    0xff, 0xff, 0x40, 0xf0, 0xff, 0xff,
                                    0x40, 0xf0, 0xff, 0xff};

// A check of a register's low half bounds the register where every way there
// clears the rest, whatever larger values the ways give it.
TEST(FastJumpTables, ACheckOfTheLowHalfBoundsTheWholeRegister) {
  const std::string Whole =
      fasttest::decompile(elfImage(CheckedCode, CheckedTable),
                          {{Text, "checked"}, {Text + 0x40, "other"}});
  const std::string Checked = functionText(Whole, "checked");
  const size_t Switch = Checked.find("switch (");
  ASSERT_NE(Switch, std::string::npos) << Whole;
  EXPECT_EQ(casesFrom(Checked, Switch), (std::vector<unsigned>{0, 1})) << Whole;
  EXPECT_EQ(Checked.find("0x17"), std::string::npos) << Whole;
  EXPECT_NE(Checked.find("return 0x16;"), std::string::npos) << Whole;
}

// One way to the same check sets bit 32. Both values pass the check of
// %eax, but the load addresses the table with all of %rax.
TEST(FastJumpTables, ACheckOfTheLowHalfLeavesAnUpperBitUnchecked) {
  const auto Render = [](BinaryFormat Format, uint8_t Upper) {
    // movabsq $(Upper << 32), %rax; testq %rsi, %rsi; je 1f; movl $1, %eax
    std::vector<uint8_t> Body{0x48, 0xb8, 0, 0,    0,    0,    Upper,
                              0,    0,    0, 0x48, 0x85, 0xf6, 0x74,
                              0x05, 0xb8, 1, 0,    0,    0};
    Body.insert(Body.end(), std::begin(CheckedCode) + Body.size(),
                std::end(CheckedCode));
    BinaryImage Image = elfImage(Body, CheckedTable);
    Image.Format = Format;
    return fasttest::decompile(Image,
                               {{Text, "checked"}, {Text + 0x40, "other"}});
  };
  for (BinaryFormat Format : {BinaryFormat::ELF, BinaryFormat::COFF}) {
    SCOPED_TRACE(static_cast<int>(Format));
    const std::string Low = functionText(Render(Format, 0), "checked");
    const size_t Switch = Low.find("switch (");
    ASSERT_NE(Switch, std::string::npos) << Low;
    EXPECT_EQ(casesFrom(Low, Switch), (std::vector<unsigned>{0, 1})) << Low;

    const std::string Wide = Render(Format, 1);
    EXPECT_EQ(Wide.find("switch ("), std::string::npos) << Wide;
    EXPECT_NE(Wide.find("its jump table would have more than"),
              std::string::npos)
        << Wide;
  }
}

// So are the distances in a table of an object file, where the loader knows
// that a relocation writes one to code.
TEST(FastJumpTables, ATableOfDistancesInAnObjectIsReadThroughItsRelocations) {
  const auto Decompiled = [](bool ToCode) {
    BinaryImage Image = elfImage(CheckedCode, CheckedTable);
    std::set<uint64_t> Other;
    relocate(Image, {Table, Table + 4, Table + 8, Table + 12}, sizeof(int32_t),
             ToCode ? Image.RelCodeRelocSlots : Other);
    return fasttest::decompile(Image,
                               {{Text, "checked"}, {Text + 0x40, "other"}});
  };
  const std::string Whole = Decompiled(/*ToCode=*/true);
  const std::string Checked = functionText(Whole, "checked");
  const size_t Switch = Checked.find("switch (");
  ASSERT_NE(Switch, std::string::npos) << Whole;
  EXPECT_EQ(casesFrom(Checked, Switch), (std::vector<unsigned>{0, 1})) << Whole;
  EXPECT_NE(Checked.find("return 0x16;"), std::string::npos) << Whole;

  const std::string Unknown = Decompiled(/*ToCode=*/false);
  EXPECT_NE(Unknown.find("an entry of its jump table at 0x402000 is not in "
                         "memory that is read-only once loaded"),
            std::string::npos)
      << Unknown;
}

// Functions that go by tables their code checks no index of. Each but the
// one said to starts `movl %edi, %eax` and goes on with
//
//   leaq T(%rip), %rcx; movslq (%rcx,%rax,4), %rax; addq %rcx, %rax;
//   jmpq *%rax
//
// and every case but one returns a number of its own. The tables lie in the
// order of the jumps.
//
//   0x000 inner:    three cases, of which the second goes on by %esi and a
//                   table of two cases
//   0x040 near:     eight cases, which this function's neighbour is closer to
//                   than its table is long
//   0x090 after:    two cases
//   0x0b0 data:     two cases; 1.0f lies behind the table
//   0x0d0 unused:   three values, of which the second names the end of the
//                   function, where the next one starts
//   0x0f0 bytes:    three cases, by movzbl (%rdi), %eax
//   0x120 masked:   three cases, by andl $7, %eax
//   0x150 answers:  returns 0, 1 or 4, by %edi and %esi
//   0x170 asks:     two cases, by what `answers` returns
//   0x1a0 spare:    three values, behind cmpl $2, %edi; ja: the second names
//                   the end of the function
//   0x1d0 absolute: two cases, by jmpq *T(,%rax,8)
//   0x1f0 part:     two cases; behind the table lie the offset of `apart` and
//                   the second case once more
//   0x210 apart:    returns 72
//   0x220 last:     two cases, at the end of the section
constexpr uint8_t OpenCode[] = {
    0x89, 0xf8, 0x48, 0x8d, 0x0d, 0xf7, 0x0f, 0x00, 0x00, 0x48, 0x63, 0x04,
    0x81, 0x48, 0x01, 0xc8, 0xff, 0xe0, 0xb8, 0x0a, 0x00, 0x00, 0x00, 0xc3,
    0x89, 0xf0, 0x48, 0x8d, 0x0d, 0xeb, 0x0f, 0x00, 0x00, 0x48, 0x63, 0x04,
    0x81, 0x48, 0x01, 0xc8, 0xff, 0xe0, 0xb8, 0x0c, 0x00, 0x00, 0x00, 0xc3,
    0xb8, 0x0d, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x0e, 0x00, 0x00, 0x00, 0xc3,
    0xcc, 0xcc, 0xcc, 0xcc, 0x89, 0xf8, 0x48, 0x8d, 0x0d, 0xcb, 0x0f, 0x00,
    0x00, 0x48, 0x63, 0x04, 0x81, 0x48, 0x01, 0xc8, 0xff, 0xe0, 0xb8, 0x14,
    0x00, 0x00, 0x00, 0xc3, 0xb8, 0x15, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x16,
    0x00, 0x00, 0x00, 0xc3, 0xb8, 0x17, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x18,
    0x00, 0x00, 0x00, 0xc3, 0xb8, 0x19, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x1a,
    0x00, 0x00, 0x00, 0xc3, 0xb8, 0x1b, 0x00, 0x00, 0x00, 0xc3, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x89, 0xf8, 0x48, 0x8d, 0x0d, 0x9b, 0x0f, 0x00, 0x00, 0x48, 0x63, 0x04,
    0x81, 0x48, 0x01, 0xc8, 0xff, 0xe0, 0xb8, 0x1e, 0x00, 0x00, 0x00, 0xc3,
    0xb8, 0x1f, 0x00, 0x00, 0x00, 0xc3, 0xcc, 0xcc, 0x89, 0xf8, 0x48, 0x8d,
    0x0d, 0x83, 0x0f, 0x00, 0x00, 0x48, 0x63, 0x04, 0x81, 0x48, 0x01, 0xc8,
    0xff, 0xe0, 0xb8, 0x28, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x29, 0x00, 0x00,
    0x00, 0xc3, 0xcc, 0xcc, 0x89, 0xf8, 0x48, 0x8d, 0x0d, 0x6f, 0x0f, 0x00,
    0x00, 0x48, 0x63, 0x04, 0x81, 0x48, 0x01, 0xc8, 0xff, 0xe0, 0xb8, 0x32,
    0x00, 0x00, 0x00, 0xc3, 0xb8, 0x34, 0x00, 0x00, 0x00, 0xc3, 0x90, 0x90,
    0x0f, 0xb6, 0x07, 0x48, 0x8d, 0x0d, 0x5a, 0x0f, 0x00, 0x00, 0x48, 0x63,
    0x04, 0x81, 0x48, 0x01, 0xc8, 0xff, 0xe0, 0xb8, 0x3c, 0x00, 0x00, 0x00,
    0xc3, 0xb8, 0x3d, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x3e, 0x00, 0x00, 0x00,
    0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x89, 0xf8, 0x83, 0xe0, 0x07, 0x48, 0x8d, 0x0d, 0x34, 0x0f, 0x00, 0x00,
    0x48, 0x63, 0x04, 0x81, 0x48, 0x01, 0xc8, 0xff, 0xe0, 0xb8, 0x3f, 0x00,
    0x00, 0x00, 0xc3, 0xb8, 0x40, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x41, 0x00,
    0x00, 0x00, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x31, 0xc0, 0x85, 0xff, 0x74, 0x0e, 0xb8, 0x04, 0x00, 0x00, 0x00, 0x85,
    0xf6, 0x74, 0x05, 0xb8, 0x01, 0x00, 0x00, 0x00, 0xc3, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x50, 0xe8, 0xda, 0xff,
    0xff, 0xff, 0x89, 0xc0, 0x59, 0x48, 0x8d, 0x0d, 0xec, 0x0e, 0x00, 0x00,
    0x48, 0x63, 0x04, 0x81, 0x48, 0x01, 0xc8, 0xff, 0xe0, 0xb8, 0x42, 0x00,
    0x00, 0x00, 0xc3, 0xb8, 0x43, 0x00, 0x00, 0x00, 0xc3, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x89, 0xf8, 0x83, 0xff,
    0x02, 0x77, 0x16, 0x48, 0x8d, 0x0d, 0xc6, 0x0e, 0x00, 0x00, 0x48, 0x63,
    0x04, 0x81, 0x48, 0x01, 0xc8, 0xff, 0xe0, 0xb8, 0x49, 0x00, 0x00, 0x00,
    0xc3, 0xb8, 0x4a, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x4b, 0x00, 0x00, 0x00,
    0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x89, 0xf8, 0xff, 0x24,
    0xc5, 0x80, 0x20, 0x40, 0x00, 0xb8, 0x44, 0x00, 0x00, 0x00, 0xc3, 0xb8,
    0x45, 0x00, 0x00, 0x00, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x89, 0xf8, 0x48, 0x8d, 0x0d, 0x97, 0x0e, 0x00,
    0x00, 0x48, 0x63, 0x04, 0x81, 0x48, 0x01, 0xc8, 0xff, 0xe0, 0xb8, 0x46,
    0x00, 0x00, 0x00, 0xc3, 0xb8, 0x47, 0x00, 0x00, 0x00, 0xc3, 0xcc, 0xcc,
    0xb8, 0x48, 0x00, 0x00, 0x00, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x89, 0xf8, 0x48, 0x8d, 0x0d, 0x77, 0x0e, 0x00,
    0x00, 0x48, 0x63, 0x04, 0x81, 0x48, 0x01, 0xc8, 0xff, 0xe0, 0xb8, 0x50,
    0x00, 0x00, 0x00, 0xc3, 0xb8, 0x51, 0x00, 0x00, 0x00, 0xc3};
constexpr uint8_t OpenTables[] = {
    0x12, 0xf0, 0xff, 0xff, 0x18, 0xf0, 0xff, 0xff, 0x2a, 0xf0, 0xff, 0xff,
    0x24, 0xf0, 0xff, 0xff, 0x2a, 0xf0, 0xff, 0xff, 0x3e, 0xf0, 0xff, 0xff,
    0x44, 0xf0, 0xff, 0xff, 0x4a, 0xf0, 0xff, 0xff, 0x50, 0xf0, 0xff, 0xff,
    0x56, 0xf0, 0xff, 0xff, 0x5c, 0xf0, 0xff, 0xff, 0x62, 0xf0, 0xff, 0xff,
    0x68, 0xf0, 0xff, 0xff, 0x6e, 0xf0, 0xff, 0xff, 0x74, 0xf0, 0xff, 0xff,
    0x86, 0xf0, 0xff, 0xff, 0x8c, 0xf0, 0xff, 0xff, 0x00, 0x00, 0x80, 0x3f,
    0x9a, 0xf0, 0xff, 0xff, 0xa8, 0xf0, 0xff, 0xff, 0xa0, 0xf0, 0xff, 0xff,
    0xaf, 0xf0, 0xff, 0xff, 0xb5, 0xf0, 0xff, 0xff, 0xbb, 0xf0, 0xff, 0xff,
    0xd5, 0xf0, 0xff, 0xff, 0xdb, 0xf0, 0xff, 0xff, 0xe1, 0xf0, 0xff, 0xff,
    0x1d, 0xf1, 0xff, 0xff, 0x23, 0xf1, 0xff, 0xff, 0x43, 0xf1, 0xff, 0xff,
    0x55, 0xf1, 0xff, 0xff, 0x4f, 0xf1, 0xff, 0xff, 0xd9, 0x11, 0x40, 0x00,
    0x00, 0x00, 0x00, 0x00, 0xdf, 0x11, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x72, 0xf1, 0xff, 0xff, 0x78, 0xf1, 0xff, 0xff, 0x80, 0xf1, 0xff, 0xff,
    0x78, 0xf1, 0xff, 0xff, 0x92, 0xf1, 0xff, 0xff, 0x98, 0xf1, 0xff, 0xff};

struct Span {
  va_t Begin;
  uint64_t Size;
  const char *Name;
};
constexpr Span OpenFunctions[] = {{Text, 0x3c, "inner"},
                                  {Text + 0x40, 0x42, "near"},
                                  {Text + 0x90, 0x1e, "after"},
                                  {Text + 0xb0, 0x1e, "data"},
                                  {Text + 0xd0, 0x20, "unused"},
                                  {Text + 0xf0, 0x25, "bytes"},
                                  {Text + 0x120, 0x27, "masked"},
                                  {Text + 0x150, 0x15, "answers"},
                                  {Text + 0x170, 0x25, "asks"},
                                  {Text + 0x1a0, 0x29, "spare"},
                                  {Text + 0x1d0, 0x15, "absolute"},
                                  {Text + 0x1f0, 0x1e, "part"},
                                  {Text + 0x210, 0x6, "apart"},
                                  {Text + 0x220, 0x1e, "last"}};

/// The image of the functions above, with a record of each one's code as
/// unwind tables keep it where \p Described is set.
BinaryImage openImage(bool Described) {
  BinaryImage Image = elfImage(OpenCode, OpenTables);
  if (Described)
    for (const Span &F : OpenFunctions)
      describe(Image, F.Begin, F.Size);
  return Image;
}

std::vector<std::pair<va_t, std::string>> openListed() {
  std::vector<std::pair<va_t, std::string>> All;
  for (const Span &F : OpenFunctions)
    All.emplace_back(F.Begin, F.Name);
  return All;
}

// A table nothing bounds ends where the next one starts, which the function
// it belongs to names, whichever function that is and whatever the entries
// there would mean for the first; at what leads to no code; and with its
// section.
TEST(FastJumpTables, ATableNoCodeChecksEndsWhereAnotherStarts) {
  const std::string Whole = fasttest::decompile(openImage(true), openListed());
  const std::vector<std::pair<const char *, unsigned>> Entries = {
      {"inner", 3}, {"near", 8},   {"after", 2}, {"data", 2},
      {"bytes", 3}, {"masked", 3}, {"asks", 2},  {"last", 2}};
  for (const auto &[Name, Count] : Entries) {
    const std::string Function = functionText(Whole, Name);
    const size_t Switch = Function.find("switch (");
    ASSERT_NE(Switch, std::string::npos) << Name << "\n" << Whole;
    std::vector<unsigned> All;
    for (unsigned I = 0; I < Count; ++I)
      All.push_back(I);
    EXPECT_EQ(casesFrom(Function, Switch), All) << Function;
    EXPECT_NE(Function.find("default:\n"
                            "        __builtin_trap(); // nothing bounds the "
                            "index; its table ends after " +
                            std::to_string(Count - 1) + "\n"),
              std::string::npos)
        << Function;
    EXPECT_EQ(Function.find("runtime target"), std::string::npos) << Function;
  }
  const std::string Inner = functionText(Whole, "inner");
  EXPECT_NE(Inner.find("uint32_t inner(uint32_t rdi, uint32_t rsi)"),
            std::string::npos)
      << Inner;
  const size_t Second = Inner.find("switch (", Inner.find("switch (") + 1);
  ASSERT_NE(Second, std::string::npos) << Inner;
  EXPECT_EQ(casesFrom(Inner, Second), (std::vector<unsigned>{0, 1})) << Inner;
}

// An entry that names the end of the function stands for a value the
// compiler knew the index never to have, not for the function there: in a
// table nothing bounds, in one a guard does, and in one of addresses.
TEST(FastJumpTables, AnEntryForTheEndOfTheFunctionIsNoCase) {
  const std::string Whole = fasttest::decompile(openImage(true), openListed());
  const std::string Addresses = textWith({First, Text + 0x1f, Third, 0x1234},
                                         TableMemory::ReadOnly, true);
  for (const auto &[Name, Text, Note] : std::initializer_list<
           std::tuple<const char *, const std::string &, const char *>>{
           {"unused", Whole,
            "nothing bounds the index; its table ends after 2 and has no code "
            "for 1"},
           {"spare", Whole, "its table has no code for 1"},
           {"step", Addresses,
            "nothing bounds the index; its table ends after 2 and has no code "
            "for 1"}}) {
    const std::string Function = functionText(Text, Name);
    const size_t Switch = Function.find("switch (");
    ASSERT_NE(Switch, std::string::npos) << Name << "\n" << Text;
    EXPECT_EQ(casesFrom(Function, Switch), (std::vector<unsigned>{0, 2}))
        << Function;
    EXPECT_NE(Function.find("__builtin_trap(); // " + std::string(Note) + "\n"),
              std::string::npos)
        << Function;
  }
}

// What leads into another function that names no table there may be a case
// put apart from the others, a table of addresses is named in ways nothing
// looks for, and without a record of the function's code an entry may be a
// case or not: where the jump goes stays unknown.
TEST(FastJumpTables, ATableWhoseEndIsNotShownStaysOpen) {
  constexpr const char *Open = "(no guard bounds the index of its jump table)";
  const std::string Whole = fasttest::decompile(openImage(true), openListed());
  const std::string Bare = fasttest::decompile(openImage(false), openListed());
  for (const auto &[Name, Text] :
       std::initializer_list<std::pair<const char *, const std::string &>>{
           {"part", Whole},
           {"absolute", Whole},
           {"inner", Bare},
           {"near", Bare},
           {"after", Bare},
           {"data", Bare},
           {"unused", Bare},
           {"bytes", Bare},
           {"absolute", Bare},
           {"part", Bare},
           {"last", Bare}}) {
    const std::string Function = functionText(Text, Name);
    EXPECT_EQ(Function.find("switch"), std::string::npos) << Function;
    EXPECT_NE(Function.find(Open), std::string::npos) << Name << "\n" << Text;
  }
}

// Functions that jump through a table by leaq table(%rip), %rcx;
// jmpq *(%rcx,index,8). The index is a byte at (%rdi), or %edx.
//
//   0x00 adds:    movq (%rdi), %rax; addq %rsi, %rax; ret
//   0x10 subs:    movq (%rdi), %rax; subq %rsi, %rax; ret
//   0x20 step:    through `Operations`
//   0x30 checked: the same behind cmpl $3, %edx; ja, which returns 0
//   0x50 masked:  the same with %edx & 7
//   0x60 written: through a table the program may write
//   0x70 bound:   through words the loader binds to symbols
//   0x80 mixed:   through one with the address of its own movl $71, %eax; ret
//   0xa0 beyond:  as checked, behind cmpl $4
//   0xc0 framed:  as step, with a register it pushed still on the stack
constexpr uint8_t LeavingCode[] = {
    0x48, 0x8b, 0x07, 0x48, 0x01, 0xf0, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x48, 0x8b, 0x07, 0x48, 0x29, 0xf0, 0xc3, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x0f, 0xb6, 0x07, 0x48,
    0x8d, 0x0d, 0xd6, 0x0f, 0x00, 0x00, 0xff, 0x24, 0xc1, 0x90, 0x90, 0x90,
    0x83, 0xfa, 0x03, 0x77, 0x0c, 0x89, 0xd2, 0x48, 0x8d, 0x0d, 0xc2, 0x0f,
    0x00, 0x00, 0xff, 0x24, 0xd1, 0x31, 0xc0, 0xc3, 0x90, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x83, 0xe2, 0x07, 0x48,
    0x8d, 0x0d, 0xa6, 0x0f, 0x00, 0x00, 0xff, 0x24, 0xd1, 0x90, 0x90, 0x90,
    0x0f, 0xb6, 0x07, 0x48, 0x8d, 0x0d, 0x96, 0x1f, 0x00, 0x00, 0xff, 0x24,
    0xc1, 0x90, 0x90, 0x90, 0x0f, 0xb6, 0x07, 0x48, 0x8d, 0x0d, 0xae, 0x0f,
    0x00, 0x00, 0xff, 0x24, 0xc1, 0x90, 0x90, 0x90, 0x0f, 0xb6, 0x07, 0x48,
    0x8d, 0x0d, 0xb6, 0x0f, 0x00, 0x00, 0xff, 0x24, 0xc1, 0xb8, 0x47, 0x00,
    0x00, 0x00, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x83, 0xfa, 0x04, 0x77, 0x0c, 0x89, 0xd2, 0x48,
    0x8d, 0x0d, 0x52, 0x0f, 0x00, 0x00, 0xff, 0x24, 0xd1, 0x31, 0xc0, 0xc3,
    0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x53, 0x0f, 0xb6, 0x07, 0x48, 0x8d, 0x0d, 0x35, 0x0f, 0x00, 0x00, 0xff,
    0x24, 0xc1};

constexpr Span LeavingFunctions[] = {
    {Text, 0x7, "adds"},           {Text + 0x10, 0x7, "subs"},
    {Text + 0x20, 0xd, "step"},    {Text + 0x30, 0x14, "checked"},
    {Text + 0x50, 0xd, "masked"},  {Text + 0x60, 0xd, "written"},
    {Text + 0x70, 0xd, "bound"},   {Text + 0x80, 0x13, "mixed"},
    {Text + 0xa0, 0x14, "beyond"}, {Text + 0xc0, 0xe, "framed"}};

/// The text of these functions; with no record of their code unless
/// \p Described.
std::string leavingText(bool Described = true) {
  constexpr uint64_t Adds = Text, Subs = Text + 0x10, Step = Text + 0x20;
  const auto Words = [](std::initializer_list<uint64_t> List) {
    std::vector<uint8_t> Bytes(List.size() * sizeof(uint64_t));
    uint8_t *At = Bytes.data();
    for (const uint64_t Word : List) {
      llvm::support::endian::write64le(At, Word);
      At += sizeof(Word);
    }
    return Bytes;
  };
  // An operation of the first may go on with the next one itself, and one
  // it does not have is zero. The next words are the loader's, and the last
  // ones name code of `mixed`.
  BinaryImage Image = elfImage(LeavingCode, Words({Adds, Subs, 0, Step, 5, //
                                                   0, 0, 5,                //
                                                   Adds, Subs, Text + 0x8d}));
  for (const va_t Slot : {Table + 0x28, Table + 0x30}) {
    RelocationEntry Binding;
    Binding.Address = Slot;
    Binding.SymbolName = "operation";
    Image.Relocations.push_back(Binding);
  }
  const std::vector<uint8_t> Written = Words({Adds, Subs, 5});
  fasttest::mapBytes(Image, ".data", Table + 0x1000,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     Written.data(), Written.data() + Written.size());
  std::vector<std::pair<va_t, std::string>> Listed;
  for (const Span &F : LeavingFunctions) {
    Listed.emplace_back(F.Begin, F.Name);
    if (Described)
      describe(Image, F.Begin, F.Size);
  }
  return fasttest::decompile(Image, Listed);
}

// REL32 on MIPS can name a symbol. Only a symbol-free runtime REL
// of the exact pointer width leaves the linked value at this address.
TEST(FastJumpTables, ReadsAnImageRelativeMIPSCodePointer) {
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    SCOPED_TRACE(getArchName(A));
    const bool Wide = isMIPS64(A);
    BinaryImage Image;
    Image.Arch = A;
    Image.Format = BinaryFormat::ELF;
    Image.Bits = Wide ? Bitness::Bits64 : Bitness::Bits32;
    Image.Base = 0x400000;
    Image.Entry = Text;
    const auto Append = [&](std::vector<uint8_t> &To, uint64_t X, unsigned N) {
      for (unsigned I = 0; I != N; ++I)
        To.push_back(uint8_t(X >> (8 * (archLittleEndian(A) ? I : N - I - 1))));
    };
    std::vector<uint8_t> Insns, Bytes;
    for (uint32_t Word : {0x3c080040u, Wide ? 0xdd192000u : 0x8d192000u,
                          0x03200008u, 0u, 0x03e00008u, 0x24020007u})
      Append(Insns, Word, 4);
    Append(Bytes, Text + 16, Image.getPointerSize());
    fasttest::mapBytes(Image, ".text", Text,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       Insns.data(), Insns.data() + Insns.size());
    fasttest::mapBytes(Image, ".rodata", Table, SegmentFlags::Readable,
                       Bytes.data(), Bytes.data() + Bytes.size());
    RelocationEntry R;
    R.Address = Table;
    R.Type = llvm::ELF::R_MIPS_REL32;
    if (Wide)
      R.Type |= llvm::ELF::R_MIPS_64 << 8;
    R.ELF.emplace();
    R.ELF->Source = ELFRelocationSource::ProgramDynamicTable;
    Image.Relocations.push_back(R);
    Image.CodePtrRelocSlots.insert(Table);
    const auto Read = [&] {
      const auto Whole =
          fasttest::decompile(Image, {{Text, "relay"}, {Text + 16, "seven"}});
      return functionText(Whole, "relay");
    };
    const auto Good = Read();
    EXPECT_NE(Good.find("seven("), std::string::npos) << Good;
    Image.Relocations[0].SymbolIndex = 1;
    const auto Bound = Read();
    EXPECT_EQ(Bound.find("seven("), std::string::npos) << Bound;
    Image.Relocations[0] = R;
    Image.Relocations.push_back(R);
    const auto Twice = Read();
    EXPECT_EQ(Twice.find("seven("), std::string::npos) << Twice;
  }
}

TEST(FastJumpTables, AnN32CodePointerIsASignExtendedWord) {
  for (Arch A : {Arch::MIPS64N32, Arch::MIPS64N32EL}) {
    SCOPED_TRACE(getArchName(A));
    const auto Read = [&](uint32_t Load, bool WidenSlot, bool High) {
      BinaryImage Image;
      Image.Arch = A;
      Image.Format = BinaryFormat::ELF;
      Image.Bits = Bitness::Bits32;
      Image.MIPS.emplace();
      Image.MIPS->ABI = MIPSABI::N32;
      Image.Base = High ? 0x80000000u : 0x400000u;
      Image.Entry = Image.Base + 0x1000;
      const va_t Slot = Image.Base + 0x2000;
      std::vector<uint8_t> Insns, Bytes;
      const auto Append = [&](std::vector<uint8_t> &To, uint32_t X) {
        for (unsigned I = 0; I != sizeof(X); ++I)
          To.push_back(uint8_t(X >> (8 * (archLittleEndian(A) ? I : 3 - I))));
      };
      Append(Insns, 0x3c080000 | uint32_t(Image.Base >> 16));
      if (WidenSlot) {
        Append(Insns, 0x0008403c); // dsll32 $8, $8, 0
        Append(Insns, 0x0008403e); // dsrl32 $8, $8, 0
      }
      Append(Insns, Load);
      Append(Insns, 0x03200008);
      Append(Insns, 0);
      const va_t Target = Image.Entry + Insns.size();
      Append(Insns, 0x03e00008);
      Append(Insns, 0x24020007);
      Append(Bytes, static_cast<uint32_t>(Target));
      Append(Bytes, 0);
      fasttest::mapBytes(Image, ".text", Image.Entry,
                         SegmentFlags::Readable | SegmentFlags::Executable,
                         Insns.data(), Insns.data() + Insns.size());
      fasttest::mapBytes(Image, ".rodata", Slot, SegmentFlags::Readable,
                         Bytes.data(), Bytes.data() + Bytes.size());
      RelocationEntry R;
      R.Address = Slot;
      R.Type = llvm::ELF::R_MIPS_REL32;
      R.ELF.emplace();
      R.ELF->Source = ELFRelocationSource::ProgramDynamicTable;
      Image.Relocations.push_back(R);
      Image.CodePtrRelocSlots.insert(Slot);
      return functionText(fasttest::decompile(Image, {{Image.Entry, "relay"},
                                                      {Target, "seven"}}),
                          "relay");
    };
    for (bool High : {false, true}) {
      auto Good = Read(0x8d192000, false, High); // lw
      EXPECT_NE(Good.find("seven("), std::string::npos) << Good;
      auto WrongWidth = Read(0xdd192000, false, High); // ld
      EXPECT_EQ(WrongWidth.find("seven("), std::string::npos) << WrongWidth;
    }
    auto ZeroTarget = Read(0x9d192000, false, true); // lwu
    EXPECT_EQ(ZeroTarget.find("seven("), std::string::npos) << ZeroTarget;
    auto ZeroSlot = Read(0x8d192000, true, true);
    EXPECT_EQ(ZeroSlot.find("seven("), std::string::npos) << ZeroSlot;
  }
}

// A jump through a table of functions leaves for one of them, whether or not
// a check bounds the index: the table may have none for an operation, change
// as the program runs, or be filled in by the loader.
TEST(FastJumpTables, AJumpThroughATableOfFunctionsLeavesForOne) {
  const std::string Whole = leavingText();
  for (const char *Name : {"step", "checked", "masked", "written", "bound"}) {
    const std::string Function = functionText(Whole, Name);
    EXPECT_NE(Function.find("    return (*"), std::string::npos) << Name << "\n"
                                                                 << Whole;
    EXPECT_NE(Function.find("; // jumps there\n"), std::string::npos)
        << Name << "\n"
        << Whole;
    EXPECT_EQ(Function.find("Partial listing"), std::string::npos) << Function;
  }
}

// Not where the table has code of the function itself or, among what a check
// lets through, something that is no function, nor with the frame in place:
// a function never leaves so. Without a record of its code the function
// may have any of the entries.
TEST(FastJumpTables, OtherTablesOfAddressesDoNotLeaveTheFunction) {
  const std::string Whole = leavingText();
  for (const char *Name : {"mixed", "beyond", "framed"})
    EXPECT_EQ(functionText(Whole, Name).find("jumps there"), std::string::npos)
        << Name << "\n"
        << Whole;
  const std::string Bare = leavingText(/*Described=*/false);
  for (const char *Name : {"step", "checked", "masked", "written", "bound"})
    EXPECT_EQ(functionText(Bare, Name).find("jumps there"), std::string::npos)
        << Name << "\n"
        << Bare;
}

// Functions that jump through a table an object at (%rdi) names, by
// movq (%rdi), %rax; movq 8(%rdi), %rdx; jmpq *(%rax,%rdx,8):
//
//   0x00 plain:  from the third entry on
//   0x10 makes:  leaq 1f(%rip), %rcx; movq %rcx, 16(%rdi) first, where 1f is
//                its own movl $71, %eax; ret
//   0x30 kept:   movl $72, %eax; ret follows, and a word of the image names it
//   0x40 parted: one names its other part, at 0x70: movl $73, %eax; ret
//   0x50 again:  as makes, with the address of the function itself
constexpr uint8_t HeldCode[] = {
    0x48, 0x8b, 0x07, 0x48, 0x8b, 0x57, 0x08, 0xff, 0x64, 0xd0, 0x10, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x48, 0x8d, 0x0d, 0x0e, 0x00, 0x00, 0x00, 0x48,
    0x89, 0x4f, 0x10, 0x48, 0x8b, 0x07, 0x48, 0x8b, 0x57, 0x08, 0xff, 0x24,
    0xd0, 0xb8, 0x47, 0x00, 0x00, 0x00, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x48, 0x8b, 0x07, 0x48, 0x8b, 0x57, 0x08, 0xff, 0x24, 0xd0, 0xb8, 0x48,
    0x00, 0x00, 0x00, 0xc3, 0x48, 0x8b, 0x07, 0x48, 0x8b, 0x57, 0x08, 0xff,
    0x24, 0xd0, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x48, 0x8d, 0x0d, 0xf9,
    0xff, 0xff, 0xff, 0x48, 0x89, 0x4f, 0x10, 0x48, 0x8b, 0x07, 0x48, 0x8b,
    0x57, 0x08, 0xff, 0x24, 0xd0, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0xb8, 0x49, 0x00, 0x00, 0x00, 0xc3};

constexpr Span HeldFunctions[] = {{Text, 0xb, "plain"},
                                  {Text + 0x10, 0x1b, "makes"},
                                  {Text + 0x30, 0x10, "kept"},
                                  {Text + 0x40, 0xa, "parted"},
                                  {Text + 0x50, 0x15, "again"}};

/// The text of these functions in an image the loader may move if \p Moves,
/// with a record of their code if \p Described.
std::string heldText(bool Moves, bool Described) {
  const uint64_t Words[] = {Text, Text + 0x3a, Text + 0x70};
  uint8_t Bytes[sizeof(Words)];
  for (size_t I = 0; I < std::size(Words); ++I)
    llvm::support::endian::write64le(Bytes + I * sizeof(uint64_t), Words[I]);
  BinaryImage Image = elfImage(HeldCode, Bytes);
  Image.LoadsAtLinkAddress = !Moves;
  if (Moves)
    for (size_t I = 0; I < std::size(Words); ++I)
      Image.CodePtrRelocSlots.insert(Table + I * sizeof(uint64_t));
  std::vector<std::pair<va_t, std::string>> Listed;
  for (const Span &F : HeldFunctions) {
    Listed.emplace_back(F.Begin, F.Name);
    if (!Described)
      continue;
    describe(Image, F.Begin, F.Size);
    if (llvm::StringRef(F.Name) == "parted")
      Image.ExceptionMetadata.Functions.back().FragmentRanges.push_back(
          {Text + 0x70, Text + 0x76});
  }
  return fasttest::decompile(Image, Listed);
}

// A pointer out of a table an object holds names another function where no
// address inside this one is a value: neither a word of the image holds one
// nor the function's code makes one. The image has to say which of its words
// are addresses, and a record what the function's code is.
TEST(FastJumpTables, AJumpThroughATableOfAnObjectLeavesWithoutLabels) {
  const std::string Whole = heldText(/*Moves=*/true, /*Described=*/true);
  for (const char *Name : {"plain", "again"}) {
    const std::string Function = functionText(Whole, Name);
    EXPECT_NE(Function.find("; // jumps there\n"), std::string::npos)
        << Name << "\n"
        << Whole;
    EXPECT_EQ(Function.find("Partial listing"), std::string::npos) << Function;
  }
  const std::string Fixed = heldText(/*Moves=*/false, /*Described=*/true);
  const std::string Bare = heldText(/*Moves=*/true, /*Described=*/false);
  for (const auto &[Name, Text] :
       std::initializer_list<std::pair<const char *, const std::string &>>{
           {"makes", Whole},
           {"kept", Whole},
           {"parted", Whole},
           {"plain", Fixed},
           {"again", Fixed},
           {"plain", Bare},
           {"again", Bare}}) {
    const std::string Function = functionText(Text, Name);
    EXPECT_NE(Function.find("(its destination is not known to be another "
                            "function)"),
              std::string::npos)
        << Name << "\n"
        << Text;
    EXPECT_EQ(Function.find("jumps there"), std::string::npos) << Function;
  }
}

} // namespace

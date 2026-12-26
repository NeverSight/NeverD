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

#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Support/Endian.h"

#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <string>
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

/// What the memory of the table is once the image is loaded.
enum class TableMemory { ReadOnly, DeclaredReadOnly, Writable };

/// The text of a fixed ELF image whose table holds \p Entries.
std::string textWith(std::initializer_list<uint64_t> Entries,
                     TableMemory Memory = TableMemory::ReadOnly) {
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
  const bool Written = Memory != TableMemory::ReadOnly;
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

} // namespace

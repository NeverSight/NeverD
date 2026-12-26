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
/// entries, and what lies past the table is no case of the function.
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

} // namespace

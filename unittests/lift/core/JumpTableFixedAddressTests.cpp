//===- JumpTableFixedAddressTests.cpp - Unrelocated absolute tables ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/ArchSupport.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/high/HighIR.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/IR/LLVMContext.h"

#include <algorithm>
#include <cstdint>
#include <numeric>
#include <optional>
#include <vector>

using namespace neverd;

namespace {
constexpr va_t Entry = 0x401000;
constexpr va_t Table = 0x402010;

void addWord(std::vector<uint8_t> &Code, uint32_t Word, bool Little = true) {
  for (unsigned Byte = 0; Byte < sizeof(Word); ++Byte)
    Code.push_back(
        static_cast<uint8_t>(Word >> (8 * (Little ? Byte : 3 - Byte))));
}

/// mov eax, Value; ret
std::vector<uint8_t> returnX86(uint8_t Value) {
  return {0xb8, Value, 0, 0, 0, 0xc3};
}

/// mov r0, #Value; bx lr
std::vector<uint8_t> returnARM(uint8_t Value) {
  std::vector<uint8_t> Code;
  addWord(Code, 0xe3a00000 | Value);
  addWord(Code, 0xe12fff1e);
  return Code;
}

/// movs r0, #Value; bx lr
std::vector<uint8_t> returnThumb(uint8_t Value) {
  return {Value, 0x20, 0x70, 0x47};
}

/// jr $31; addiu $2, $zero, Value
template <bool Little> std::vector<uint8_t> returnMIPS(uint8_t Value) {
  std::vector<uint8_t> Code;
  addWord(Code, 0x03e00008, Little);
  addWord(Code, 0x24020000 | Value, Little);
  return Code;
}

/// addi a0, zero, Value; c.ret
std::vector<uint8_t> returnRISCV(uint8_t Value) {
  std::vector<uint8_t> Code;
  addWord(Code, 0x00000513 | uint32_t{Value} << 20);
  Code.insert(Code.end(), {0x82, 0x80});
  return Code;
}

/// A word of the code that holds the table's address.
const std::vector<uint8_t> TableWord = {0x10, 0x20, 0x40, 0x00};

/// A machine with a compiler's code for the head of a switch in a program
/// linked at a fixed address.
struct Machine {
  const char *Name;
  Arch TheArch;
  Bitness Bits;
  /// How many bytes an entry of the table has. An entry of one byte counts
  /// the instructions behind the address that the jump reads PC as.
  unsigned EntryBytes;
  /// The code that returns a number.
  std::vector<uint8_t> (*Return)(uint8_t);
  /// The check of the selector and the jump through the table.
  std::vector<uint8_t> Head;
  /// Where the jump starts in them.
  unsigned Jump;
  /// What the first entry is for: the selector itself, or the selector less
  /// 10 where the code keeps that in the frame and reads it back, its entries
  /// count instructions, or more than one way brings it.
  uint64_t First = 10;
  unsigned SelectorBits = 32;
  InstructionMode Mode = InstructionMode::Default;
  /// What stands behind the code.
  std::vector<uint8_t> Tail = {};

  va_t dispatch() const { return Entry + Jump; }
  size_t codeSize() const { return Head.size() + 8 * Return(0).size(); }
  /// What the table holds: the code of the seven cases follows the head, then
  /// the code for every other value.
  std::vector<va_t> targets() const {
    const va_t Size = Return(0).size();
    const va_t Cases = Entry + Head.size();
    const va_t Default = Cases + 7 * Size;
    return {Cases,   Cases + Size,     Cases + 2 * Size,
            Default, Cases + 3 * Size, Cases + 4 * Size,
            Default, Cases + 5 * Size, Cases + 6 * Size};
  }
  /// The bytes of the table's entry for a target.
  std::vector<uint8_t> entry(va_t Target) const {
    if (EntryBytes == 1)
      return {static_cast<uint8_t>((Target - (dispatch() + 8)) / 4)};
    std::vector<uint8_t> Bytes;
    for (unsigned Byte = 0; Byte < EntryBytes; ++Byte)
      Bytes.push_back(static_cast<uint8_t>(
          Target >>
          (8 * (archLittleEndian(TheArch) ? Byte : EntryBytes - 1 - Byte))));
    return Bytes;
  }
};

const Machine Machines[] = {
    // sub edi,10; cmp edi,8; ja default; jmp [rdi*8 + Table]
    {"x86-64",
     Arch::X64,
     Bitness::Bits64,
     8,
     returnX86,
     {0x83, 0xef, 0x0a, 0x83, 0xff, 0x08, 0x77, 0x31, 0xff, 0x24, 0xfd, 0x10,
      0x20, 0x40, 0x00},
     8},
    // Unoptimized: the selector is kept at [rsp-16] across the check, then
    // mov rax,[rsp-16]; mov rax,[rax*8 + Table]; jmp rax
    {"x86-64 with a load of its own",
     Arch::X64,
     Bitness::Bits64,
     8,
     returnX86,
     {0x89, 0x7c, 0x24, 0xfc, 0x8b, 0x44, 0x24, 0xfc, 0x83, 0xe8, 0x0a, 0x48,
      0x89, 0x44, 0x24, 0xf0, 0x83, 0xe8, 0x08, 0x77, 0x39, 0x48, 0x8b, 0x44,
      0x24, 0xf0, 0x48, 0x8b, 0x04, 0xc5, 0x10, 0x20, 0x40, 0x00, 0xff, 0xe0},
     34,
     /*First=*/0,
     /*SelectorBits=*/64},
    // mov eax,[esp+4]; sub eax,10; cmp eax,8; ja default;
    // jmp [eax*4 + Table]
    {"i386",
     Arch::X86,
     Bitness::Bits32,
     4,
     returnX86,
     {0x8b, 0x44, 0x24, 0x04, 0x83, 0xe8, 0x0a, 0x83, 0xf8, 0x08, 0x77, 0x31,
      0xff, 0x24, 0x85, 0x10, 0x20, 0x40, 0x00},
     12},
    // Unoptimized: the selector is kept at [esp-4] across the check, then
    // mov eax,[esp-4]; mov eax,[eax*4 + Table]; jmp eax
    {"i386 with a load of its own",
     Arch::X86,
     Bitness::Bits32,
     4,
     returnX86,
     {0x8b, 0x44, 0x24, 0x04, 0x83, 0xe8, 0x0a, 0x89, 0x44, 0x24,
      0xfc, 0x83, 0xe8, 0x08, 0x77, 0x37, 0x8b, 0x44, 0x24, 0xfc,
      0x8b, 0x04, 0x85, 0x10, 0x20, 0x40, 0x00, 0xff, 0xe0},
     27,
     /*First=*/0},
    // sub r0,r0,#10; cmp r0,#8; bhi default; movw r1,#0x2010; movt r1,#0x40;
    // ldr pc,[r1,r0,lsl #2]
    {"ARM",
     Arch::ARM,
     Bitness::Bits32,
     4,
     returnARM,
     {0x0a, 0x00, 0x40, 0xe2, 0x08, 0x00, 0x50, 0xe3, 0x10, 0x00, 0x00, 0x8a,
      0x10, 0x10, 0x02, 0xe3, 0x40, 0x10, 0x40, 0xe3, 0x00, 0xf1, 0x91, 0xe7},
     20,
     /*First=*/10,
     /*SelectorBits=*/32,
     InstructionMode::ARM},
    // The same with ldr r1,[pc,#64], which reads the table's address from a
    // word behind the code.
    {"ARM with the table's address in a word",
     Arch::ARM,
     Bitness::Bits32,
     4,
     returnARM,
     {0x0a, 0x00, 0x40, 0xe2, 0x08, 0x00, 0x50, 0xe3, 0x0f, 0x00,
      0x00, 0x8a, 0x40, 0x10, 0x9f, 0xe5, 0x00, 0xf1, 0x91, 0xe7},
     16,
     /*First=*/10,
     /*SelectorBits=*/32,
     InstructionMode::ARM,
     TableWord},
    // ldr r1,[pc,#72]; ldrb r1,[r1,r0]; add pc,pc,r1,lsl #2; nop
    {"ARM with entries of a byte",
     Arch::ARM,
     Bitness::Bits32,
     1,
     returnARM,
     {0x0a, 0x00, 0x40, 0xe2, 0x08, 0x00, 0x50, 0xe3, 0x11, 0x00,
      0x00, 0x8a, 0x48, 0x10, 0x9f, 0xe5, 0x00, 0x10, 0xd1, 0xe7,
      0x01, 0xf1, 0x8f, 0xe0, 0x00, 0xf0, 0x20, 0xe3},
     20,
     /*First=*/0,
     /*SelectorBits=*/32,
     InstructionMode::ARM,
     TableWord},
    // subs r0,#10; cmp r0,#8; bhi default; lsls r0,r0,#2; ldr r1,[pc,#36];
    // ldr r0,[r1,r0]; mov pc,r0
    {"Thumb",
     Arch::ARM,
     Bitness::Bits32,
     4,
     returnThumb,
     {0x0a, 0x38, 0x08, 0x28, 0x11, 0xd8, 0x80, 0x00, 0x09, 0x49, 0x08, 0x58,
      0x87, 0x46},
     12,
     /*First=*/10,
     /*SelectorBits=*/32,
     InstructionMode::Thumb,
     {0xc0, 0x46, 0x10, 0x20, 0x40, 0x00}},
    // sub sp,#8; add r7,sp,#0; subs r0,#10; str r0,[r7,#4]; ldr r3,[r7,#4];
    // cmp r3,#8; bhi default; ldr r3,[r7,#4]; lsls r2,r3,#2; ldr r3,[pc,#40];
    // adds r3,r2,r3; ldr r3,[r3]; mov pc,r3
    {"Thumb with a load of its own",
     Arch::ARM,
     Bitness::Bits32,
     4,
     returnThumb,
     {0x82, 0xb0, 0x00, 0xaf, 0x0a, 0x38, 0x78, 0x60, 0x7b,
      0x68, 0x08, 0x2b, 0x13, 0xd8, 0x7b, 0x68, 0x9a, 0x00,
      0x0a, 0x4b, 0xd3, 0x18, 0x1b, 0x68, 0x9f, 0x46},
     24,
     /*First=*/0,
     /*SelectorBits=*/32,
     InstructionMode::Thumb,
     {0xc0, 0x46, 0x10, 0x20, 0x40, 0x00}},
    // addiu $4,$4,-10; sltiu $2,$4,9; beqz $2,default; sll $4,$4,2;
    // lui $2,0x40; addu $2,$2,$4; lw $2,0x2010($2); jr $2; nop
    {"MIPS",
     Arch::MIPS32,
     Bitness::Bits32,
     4,
     returnMIPS<false>,
     {0x24, 0x84, 0xff, 0xf6, 0x2c, 0x82, 0x00, 0x09, 0x10, 0x40, 0x00, 0x14,
      0x00, 0x04, 0x20, 0x80, 0x3c, 0x02, 0x00, 0x40, 0x00, 0x44, 0x10, 0x21,
      0x8c, 0x42, 0x20, 0x10, 0x00, 0x40, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00},
     28},
    {"little-endian MIPS",
     Arch::MIPS32EL,
     Bitness::Bits32,
     4,
     returnMIPS<true>,
     {0xf6, 0xff, 0x84, 0x24, 0x09, 0x00, 0x82, 0x2c, 0x14, 0x00, 0x40, 0x10,
      0x80, 0x20, 0x04, 0x00, 0x40, 0x00, 0x02, 0x3c, 0x21, 0x10, 0x44, 0x00,
      0x10, 0x20, 0x42, 0x8c, 0x08, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00},
     28},
    // addi a0,a0,-10; li a5,8; bltu a5,a0,default; slli a0,a0,2;
    // lui a5,0x402; addi a5,a5,0x10; add a0,a0,a5; lw a0,0(a0); jr a0
    {"32-bit RISC-V",
     Arch::RISCV32,
     Bitness::Bits32,
     4,
     returnRISCV,
     {0x59, 0x15, 0xa1, 0x47, 0x63, 0xef, 0xa7, 0x02, 0x0a, 0x05, 0xb7, 0x27,
      0x40, 0x00, 0x93, 0x87, 0x07, 0x01, 0x3e, 0x95, 0x08, 0x41, 0x02, 0x85},
     22},
    // The same with addiw a0,a0,-10 and slli a0,a0,32; srli a0,a0,30, which
    // extends the low half of a0 and scales it. The code lies below 2 GiB, so
    // four bytes that `lw` extends hold an address.
    {"64-bit RISC-V",
     Arch::RISCV64,
     Bitness::Bits64,
     4,
     returnRISCV,
     {0x59, 0x35, 0xa1, 0x47, 0x63, 0xe0, 0xa7, 0x04, 0x02,
      0x15, 0x79, 0x81, 0xb7, 0x27, 0x40, 0x00, 0x93, 0x87,
      0x07, 0x01, 0x3e, 0x95, 0x08, 0x41, 0x02, 0x85},
     24},
    // slli a0,a0,32; srli a0,a0,32; slli a0,a0,2
    {"64-bit RISC-V that extends and scales apart",
     Arch::RISCV64,
     Bitness::Bits64,
     4,
     returnRISCV,
     {0x59, 0x35, 0xa1, 0x47, 0x63, 0xe1, 0xa7, 0x04, 0x02, 0x15,
      0x01, 0x91, 0x0a, 0x05, 0xb7, 0x27, 0x40, 0x00, 0x93, 0x87,
      0x07, 0x01, 0x3e, 0x95, 0x08, 0x41, 0x02, 0x85},
     26},
    // li a3,8; beqz a1,1f; addi a2,a2,1; 1: addiw a0,a0,-10;
    // bltu a3,a0,default and the rest of the first of these. A loop sets the
    // bound this way, once before its first turn.
    {"64-bit RISC-V with the bound of an earlier block",
     Arch::RISCV64,
     Bitness::Bits64,
     4,
     returnRISCV,
     {0xa1, 0x46, 0x91, 0xc1, 0x05, 0x06, 0x59, 0x35, 0x63, 0xe0,
      0xa6, 0x04, 0x02, 0x15, 0x79, 0x81, 0xb7, 0x27, 0x40, 0x00,
      0x93, 0x87, 0x07, 0x01, 0x3e, 0x95, 0x08, 0x41, 0x02, 0x85},
     28},
    // li a5,8; 1: addi a3,a3,-1; bnez a3,1b; beqz a1,2f; addiw a0,a0,-10;
    // bgeu a5,a0,3f; j default; 2: addiw a0,a2,-10; bltu a5,a0,default;
    // 3: and the rest of the first of these. Each way brings an index of its
    // own and checks it, with a bound that a loop only keeps.
    {"64-bit RISC-V with a check on each way",
     Arch::RISCV64,
     Bitness::Bits64,
     4,
     returnRISCV,
     {0xa1, 0x47, 0xfd, 0x16, 0xfd, 0xfe, 0x89, 0xc5, 0x59, 0x35, 0x63,
      0xf7, 0xa7, 0x00, 0x99, 0xa0, 0x1b, 0x05, 0x66, 0xff, 0x63, 0xe0,
      0xa7, 0x04, 0x02, 0x15, 0x79, 0x81, 0xb7, 0x27, 0x40, 0x00, 0x93,
      0x87, 0x07, 0x01, 0x3e, 0x95, 0x08, 0x41, 0x02, 0x85},
     40,
     /*First=*/0,
     /*SelectorBits=*/64},
};

const Machine &machine(llvm::StringRef Name) {
  return *llvm::find_if(Machines,
                        [&](const Machine &M) { return Name == M.Name; });
}

/// `switch (c)` over cases 10, 11, 12, 14, 15, 17 and 18. The executable is
/// linked at a fixed address, so no relocation names the table or its entries.
BinaryImage fixedAddressSwitch(const Machine &M = Machines[0],
                               bool LoadsAtLinkAddress = true) {
  BinaryImage Image;
  Image.Format = BinaryFormat::ELF;
  Image.Arch = M.TheArch;
  Image.Bits = M.Bits;
  Image.Mode = M.Mode;
  Image.Entry = Entry;
  Image.LoadsAtLinkAddress = LoadsAtLinkAddress;
  Image.RISCV.Compressed = true;
  if (M.TheArch == Arch::MIPS32 || M.TheArch == Arch::MIPS32EL) {
    Image.MIPS.emplace();
    Image.MIPS->ABI = MIPSABI::O32;
    Image.MIPS->ISARevision = 2;
  }
  Segment Text;
  Text.VA = Entry;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data = M.Head;
  // Each case returns 100 and its position, the default 99.
  for (uint8_t Value : {100, 101, 102, 104, 105, 107, 108, 99})
    llvm::append_range(Text.Data, M.Return(Value));
  llvm::append_range(Text.Data, M.Tail);
  Text.Size = Text.FileSz = Text.Data.size();
  Image.Symbols.push_back(Symbol::makeFunc(Text.VA, Text.Size));
  Section Code;
  Code.Name = ".text";
  Code.VA = Text.VA;
  Code.Size = Code.FileSz = Text.Size;
  Code.Flags = Text.Flags;
  Image.Sections.push_back(Code);
  Image.Segments.push_back(std::move(Text));
  Segment Constants;
  Constants.VA = Table;
  Constants.Flags = SegmentFlags::Readable;
  for (va_t Target : M.targets())
    llvm::append_range(Constants.Data, M.entry(Target));
  Constants.Size = Constants.FileSz = Constants.Data.size();
  Section ReadOnly;
  ReadOnly.Name = ".rodata";
  ReadOnly.VA = Constants.VA;
  ReadOnly.Size = ReadOnly.FileSz = Constants.Size;
  ReadOnly.Flags = Constants.Flags;
  Image.Sections.push_back(ReadOnly);
  Image.Segments.push_back(std::move(Constants));
  return Image;
}

/// The function's operations, or none where the machine has no decoder.
LowFunc lift(const BinaryImage &Image) {
  Decoder Dec;
  if (!Dec.init(Image)) {
    ADD_FAILURE() << "no decoder";
    return {};
  }
  return CFGBuilder().build(Image, Dec, Entry);
}

/// The labels of the switch that the pipeline makes of a machine's jump.
std::optional<HighFunc::SwitchLabels> switchLabels(const Machine &M) {
  BinaryImage Image = fixedAddressSwitch(M);
  llvm::LLVMContext Context;
  PipelineOptions Options;
  Options.EmitDumpOutput = false;
  Options.OnlyFunctionEntries = {Entry};
  const auto Result = Pipeline().run(Image, Context, Options);
  EXPECT_TRUE(Result.Success) << Result.Error;
  for (const HighFunc &Func : Result.HighFuncs)
    if (Func.Entry == Entry)
      if (const auto At = Func.SwitchLabelsByJump.find(M.dispatch());
          At != Func.SwitchLabelsByJump.end())
        return At->second;
  return std::nullopt;
}
} // namespace

TEST(JumpTableFixedAddress, UnrelocatedAbsoluteTableResolves) {
  for (const Machine &M : Machines) {
    SCOPED_TRACE(M.Name);
    const LowFunc Low = lift(fixedAddressSwitch(M));
    EXPECT_EQ(Low.JumpTables.size(), 1U);
    if (Low.JumpTables.empty())
      continue;
    EXPECT_EQ(Low.JumpTables.front().InsnAddr, M.dispatch());
    EXPECT_EQ(Low.JumpTables.front().Targets, M.targets());
    EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
  }
}

TEST(JumpTableFixedAddress, RelocatableImageNeedsARelocation) {
  // The same bytes in an image the loader may move: the displacement is a
  // number until a relocation says otherwise, so the jump stays unresolved.
  for (const Machine &M : Machines) {
    SCOPED_TRACE(M.Name);
    EXPECT_TRUE(lift(fixedAddressSwitch(M, /*LoadsAtLinkAddress=*/false))
                    .JumpTables.empty());
  }
}

TEST(JumpTableFixedAddress, AnEntryThatNamesNoCodeLeavesTheJumpUnresolved) {
  // Six entries are right, so a reader that made up the others would look
  // convincing.
  for (const Machine &M : Machines) {
    SCOPED_TRACE(M.Name);
    BinaryImage Image = fixedAddressSwitch(M);
    llvm::copy(M.entry(M.EntryBytes == 1 ? Entry + 0x400 : Table),
               Image.Segments.back().Data.begin() + 6 * M.EntryBytes);
    EXPECT_TRUE(lift(Image).JumpTables.empty());
  }
}

TEST(JumpTableFixedAddress, AnImageWithBothStatesReadsTheTablesOfEach) {
  for (const Machine &M : Machines) {
    if (M.TheArch != Arch::ARM)
      continue;
    SCOPED_TRACE(M.Name);
    BinaryImage Image = fixedAddressSwitch(M);
    Image.Mode = InstructionMode::MixedARMThumb;
    const va_t End = Entry + M.codeSize();
    Image.ARMCodeRegions = {{Entry, End,
                             M.Mode == InstructionMode::Thumb
                                 ? ARMCodeRegionKind::Thumb
                                 : ARMCodeRegionKind::ARM}};
    if (!M.Tail.empty())
      Image.ARMCodeRegions.push_back(
          {End, End + M.Tail.size(), ARMCodeRegionKind::Data});
    const LowFunc Low = lift(Image);
    EXPECT_EQ(Low.JumpTables.size(), 1U);
    if (!Low.JumpTables.empty())
      EXPECT_EQ(Low.JumpTables.front().Targets, M.targets());
  }
}

TEST(JumpTableFixedAddress, OnlyAJumpThatTakesTheStateReadsBitZero) {
  // `ldr pc` would enter Thumb code at an odd address, where this function has
  // none. A Thumb `mov pc, r0` stays in Thumb code whatever the bit says.
  for (const Machine &M : Machines) {
    if (M.TheArch != Arch::ARM || M.EntryBytes != 4)
      continue;
    SCOPED_TRACE(M.Name);
    BinaryImage Image = fixedAddressSwitch(M);
    auto &Entries = Image.Segments.back().Data;
    for (size_t At = 0; At < Entries.size(); At += 4)
      Entries[At] |= 1;
    const LowFunc Low = lift(Image);
    if (M.Mode == InstructionMode::ARM) {
      EXPECT_TRUE(Low.JumpTables.empty());
      continue;
    }
    EXPECT_EQ(Low.JumpTables.size(), 1U);
    if (!Low.JumpTables.empty())
      EXPECT_EQ(Low.JumpTables.front().Targets, M.targets());
  }
}

TEST(JumpTableFixedAddress, ABoundOfAnEarlierBlockHoldsOnEveryWay) {
  // The second instruction of the row's beqz block, in place of addi a2,a2,1.
  Machine M = machine("64-bit RISC-V with the bound of an earlier block");
  const std::vector<uint8_t> Unchanged = M.Head;
  auto Between = [&](std::vector<uint8_t> Code) {
    M.Head = Unchanged;
    llvm::copy(Code, M.Head.begin() + 4);
    return lift(fixedAddressSwitch(M));
  };
  // li a3,20: one of the ways lets values through that no entry is for.
  EXPECT_TRUE(Between({0xd1, 0x46}).JumpTables.empty());
  // jalr a2: the routine may leave any number in a3.
  EXPECT_TRUE(Between({0x02, 0x96}).JumpTables.empty());
  // li a3,8: both ways bring the same number.
  EXPECT_EQ(Between({0xa1, 0x46}).JumpTables.size(), 1U);

  // The same call with the bound in s0, which every routine gives back:
  // li s0,8 in front, bltu s0,a0,default behind.
  M.Head = Unchanged;
  M.Head[0] = 0x21, M.Head[1] = 0x44;
  M.Head[4] = 0x02, M.Head[5] = 0x96;
  M.Head[9] = 0x60, M.Head[10] = 0xa4;
  const LowFunc Low = lift(fixedAddressSwitch(M));
  ASSERT_EQ(Low.JumpTables.size(), 1U);
  EXPECT_EQ(Low.JumpTables.front().Targets, M.targets());
}

TEST(JumpTableFixedAddress, EveryWayIntoTheJumpChecksTheIndex) {
  Machine M = machine("64-bit RISC-V with a check on each way");
  auto Resolves = [&](std::vector<uint8_t> Head) {
    M.Jump = Head.size() - 2;
    M.Head = std::move(Head);
    return !lift(fixedAddressSwitch(M)).JumpTables.empty();
  };
  EXPECT_TRUE(Resolves(M.Head));
  // beqz a1,.+4; addi a2,a2,1 behind the loop: two ways bring the bound, and
  // it is the same number on both.
  auto WithTwoWays = [&](std::vector<uint8_t> OnOneWay) {
    std::vector<uint8_t> Head =
        machine("64-bit RISC-V with a check on each way").Head;
    OnOneWay.insert(OnOneWay.begin(), {0x91, 0xc1});
    Head.insert(Head.begin() + 6, OnOneWay.begin(), OnOneWay.end());
    return Head;
  };
  EXPECT_TRUE(Resolves(WithTwoWays({0x05, 0x06})));
  // li a5,20 on one of them.
  EXPECT_FALSE(Resolves(WithTwoWays({0xd1, 0x47})));
  // The first way sets the bound to 20 before its check.
  EXPECT_FALSE(Resolves({0xa1, 0x47, 0xfd, 0x16, 0xfd, 0xfe, 0x91, 0xc5, 0x59,
                         0x35, 0xd1, 0x47, 0x63, 0xf7, 0xa7, 0x00, 0x99, 0xa0,
                         0x1b, 0x05, 0x66, 0xff, 0x63, 0xe0, 0xa7, 0x04, 0x02,
                         0x15, 0x79, 0x81, 0xb7, 0x27, 0x40, 0x00, 0x93, 0x87,
                         0x07, 0x01, 0x3e, 0x95, 0x08, 0x41, 0x02, 0x85}));
  // The loop adds one to the bound in every turn.
  EXPECT_FALSE(Resolves({0xa1, 0x47, 0xfd, 0x16, 0x85, 0x07, 0xf5, 0xfe, 0x89,
                         0xc5, 0x59, 0x35, 0x63, 0xf7, 0xa7, 0x00, 0x99, 0xa0,
                         0x1b, 0x05, 0x66, 0xff, 0x63, 0xe0, 0xa7, 0x04, 0x02,
                         0x15, 0x79, 0x81, 0xb7, 0x27, 0x40, 0x00, 0x93, 0x87,
                         0x07, 0x01, 0x3e, 0x95, 0x08, 0x41, 0x02, 0x85}));
  // The first way goes to the jump with an index it did not check.
  EXPECT_FALSE(
      Resolves({0xa1, 0x47, 0xfd, 0x16, 0xfd, 0xfe, 0x99, 0xc1, 0x59, 0x35,
                0x29, 0xa0, 0x1b, 0x05, 0x66, 0xff, 0x63, 0xe0, 0xa7, 0x04,
                0x02, 0x15, 0x79, 0x81, 0xb7, 0x27, 0x40, 0x00, 0x93, 0x87,
                0x07, 0x01, 0x3e, 0x95, 0x08, 0x41, 0x02, 0x85}));
}

TEST(JumpTableFixedAddress, ALargeFunctionKeepsTheTableAddressInARegister) {
  using Bytes = std::vector<uint8_t>;
  // lui s1,0x402; addi s1,s1,0x10; 1: addi a3,a3,-1; bnez a3,1b; then much
  // other code and addiw a0,a0,-10; li a5,8; bltu a5,a0,default;
  // slli a0,a0,32; srli a0,a0,30; add a0,a0,s1; lw a0,0(a0); jr a0.
  Machine M = machine("64-bit RISC-V");
  auto Targets = [&](bool InFrameRegister, Bytes Front, const Bytes &Unit,
                     unsigned Count) {
    M.Head = std::move(Front);
    // The two instructions that set s1, or the same ones for s0.
    llvm::append_range(M.Head,
                       InFrameRegister
                           ? Bytes{0x37, 0x24, 0x40, 0x00, 0x13, 0x04, 0x04}
                           : Bytes{0xb7, 0x24, 0x40, 0x00, 0x93, 0x84, 0x04});
    llvm::append_range(M.Head, Bytes{0x01, 0xfd, 0x16, 0xfd, 0xfe});
    for (unsigned I = 0; I < Count; ++I)
      llvm::append_range(M.Head, Unit);
    llvm::append_range(M.Head, Bytes{0x59, 0x35, 0xa1, 0x47, 0x63, 0xec, 0xa7,
                                     0x02, 0x02, 0x15, 0x79, 0x81,
                                     uint8_t(InFrameRegister ? 0x22 : 0x26),
                                     0x95, 0x08, 0x41, 0x02, 0x85});
    M.Jump = M.Head.size() - 2;
    const LowFunc Low = lift(fixedAddressSwitch(M));
    return Low.JumpTables.empty() ? std::vector<va_t>()
                                  : Low.JumpTables.front().Targets;
  };
  // s0 is the frame pointer of a function that keeps one. This one does not.
  for (bool InFrameRegister : {false, true}) {
    SCOPED_TRACE(InFrameRegister);
    // beqz a1,.+4; addi a2,a2,1: two blocks that leave the register alone.
    auto Actual = Targets(InFrameRegister, {}, {0x91, 0xc1, 0x05, 0x06}, 400);
    EXPECT_EQ(Actual, M.targets());
    // addi a2,a2,1
    Actual = Targets(InFrameRegister, {}, {0x05, 0x06}, 1900);
    EXPECT_EQ(Actual, M.targets());
  }
  // The same with a frame, to which much of the code writes:
  // addi sp,sp,-32; sd ra,24(sp) in front, then beqz a1,.+4; sd a2,8(sp).
  const auto Framed =
      Targets(true, {0x01, 0x11, 0x06, 0xec}, {0x91, 0xc1, 0x32, 0xe4}, 600);
  EXPECT_EQ(Framed, M.targets());
}

TEST(JumpTableFixedAddress, ABranchTableBehindTheJumpHasNoAddressInARegister) {
  using Bytes = std::vector<uint8_t>;
  // cmp r0,#3; bhi default; tbb [pc,r0] with the distances of the code for
  // 0 to 2 and of the default. The table is where the jump ends, so what r0
  // holds is no question, however much code answers it.
  auto TargetsAreRead = [](Bytes Code, Bytes First) {
    const va_t Jump = Entry + Code.size() + 4;
    llvm::append_range(Code, Bytes{0x03, 0x28, 0x09, 0xd8, 0xdf, 0xe8, 0x00,
                                   0xf0, 2, 4, 6, 8});
    llvm::append_range(Code, First);
    for (uint8_t Value : {101, 102, 99})
      llvm::append_range(Code, returnThumb(Value));
    BinaryImage Image = fixedAddressSwitch(machine("Thumb"));
    Segment &Text = Image.Segments.front();
    Text.Data = Code;
    Text.Size = Text.FileSz = Code.size();
    Section &Section = Image.Sections.front();
    Section.Size = Section.FileSz = Code.size();
    Image.Symbols.front().Size = Code.size();
    const LowFunc Low = lift(Image);
    ASSERT_EQ(Low.JumpTables.size(), 1U);
    EXPECT_EQ(Low.JumpTables.front().InsnAddr, Jump);
    const va_t Cases = Jump + 8;
    EXPECT_EQ(Low.JumpTables.front().Targets,
              (std::vector<va_t>{Cases, Cases + 4, Cases + 8, Cases + 12}));
  };
  // adds r0,#1, 100 times
  Bytes Sum;
  for (unsigned I = 0; I < 100; ++I)
    llvm::append_range(Sum, Bytes{0x01, 0x30});
  TargetsAreRead(Sum, returnThumb(100));
  // A loop over characters: cbz r3,.+4; adds r2,#1 200 times, then
  // ldrb r0,[r1]; adds r1,#1. The code for 0 goes back to its start.
  Bytes Loop;
  for (unsigned I = 0; I < 200; ++I)
    llvm::append_range(Loop, Bytes{0x03, 0xb1, 0x01, 0x32});
  llvm::append_range(Loop, Bytes{0x08, 0x78, 0x01, 0x31});
  const uint16_t Back = 0xe000 | (-int(Loop.size() + 16) / 2 & 0x7ff);
  TargetsAreRead(Loop, {uint8_t(Back), uint8_t(Back >> 8), 0x00, 0xbf});
}

TEST(JumpTableFixedAddress, ACheckOfAByteBoundsNoWiderIndex) {
  // addiw a0,a0,-10; li a5,8; andi a4,a0,255; bltu a5,a4,default, then the
  // table is read with all 32 bits of a0.
  Machine M = machine("64-bit RISC-V");
  M.Head = {0x59, 0x35, 0xa1, 0x47, 0x13, 0x77, 0xf5, 0x0f, 0x63, 0xe0,
            0xe7, 0x04, 0x02, 0x15, 0x79, 0x81, 0xb7, 0x27, 0x40, 0x00,
            0x93, 0x87, 0x07, 0x01, 0x3e, 0x95, 0x08, 0x41, 0x02, 0x85};
  M.Jump = 28;
  EXPECT_TRUE(lift(fixedAddressSwitch(M)).JumpTables.empty());
}

TEST(JumpTableFixedAddress, AnIndexScaledOnOneWayOnlyIsNoIndex) {
  // addiu $4,$4,-10; sltiu $2,$4,9; beqz $5,1f; nop; bnez $2,2f; nop;
  // b default; nop; 1: beqz $2,default; sll $4,$4,2; 2: and the rest of the
  // row. Both ways check the index, but one brings it as it was.
  Machine M = machine("MIPS");
  M.Head = {0x24, 0x84, 0xff, 0xf6, 0x2c, 0x82, 0x00, 0x09, 0x10, 0xa0,
            0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x14, 0x40, 0x00, 0x05,
            0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x16, 0x00, 0x00,
            0x00, 0x00, 0x10, 0x40, 0x00, 0x14, 0x00, 0x04, 0x20, 0x80,
            0x3c, 0x02, 0x00, 0x40, 0x00, 0x44, 0x10, 0x21, 0x8c, 0x42,
            0x20, 0x10, 0x00, 0x40, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00};
  M.Jump = 52;
  EXPECT_TRUE(lift(fixedAddressSwitch(M)).JumpTables.empty());
}

TEST(JumpTableFixedAddress, FieldOffsetOfAScaledPointerStaysANumber) {
  // `mov 0x40(,%rdi,8), %rax` reads field 0x40 of a pointer kept shifted
  // right by 3. Even in a fixed image the offset lands in no segment, so it
  // must not become an address the backends would rebase.
  BinaryImage Image = fixedAddressSwitch();
  auto &Text = Image.Segments.front();
  // mov rax, [rdi*8 + 0x40]; ret
  const std::vector<uint8_t> Code = {0x48, 0x8b, 0x04, 0xfd, 0x40,
                                     0x00, 0x00, 0x00, 0xc3};
  std::copy(Code.begin(), Code.end(), Text.Data.begin());
  const LowFunc Low = lift(Image);
  bool SawOffset = false;
  for (const LowBlock &Block : Low.Blocks)
    for (const LowOp &Op : Block.Ops)
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        if (Op.Inputs[I].isConst() && Op.Inputs[I].Offset == 0x40) {
          SawOffset = true;
          EXPECT_EQ(Op.Inputs[I].Provenance, ConstantAddressProvenance::Scalar);
        }
  EXPECT_TRUE(SawOffset);
}

TEST(JumpTableFixedAddress, SwitchPublishesTheSourceCaseOfEachEntry) {
  for (const Machine &M : Machines) {
    SCOPED_TRACE(M.Name);
    const auto Labels = switchLabels(M);
    EXPECT_TRUE(Labels);
    if (!Labels)
      continue;
    std::vector<uint64_t> Values(9);
    std::iota(Values.begin(), Values.end(), M.First);
    EXPECT_EQ(Labels->Values, Values);
    EXPECT_EQ(Labels->DefaultPosition, 3);
    EXPECT_EQ(Labels->SelectorBits, M.SelectorBits);
  }
}

TEST(JumpTableFixedAddress, ACheckThatSkipsToTheJumpNamesTheDefault) {
  // The x86-64 row with jbe .+2; jmp default in place of ja default.
  Machine M = Machines[0];
  M.Head = {0x83, 0xef, 0x0a, 0x83, 0xff, 0x08, 0x76, 0x02, 0xeb,
            0x31, 0xff, 0x24, 0xfd, 0x10, 0x20, 0x40, 0x00};
  M.Jump = 10;
  const auto Labels = switchLabels(M);
  ASSERT_TRUE(Labels);
  EXPECT_EQ(Labels->DefaultPosition, 3);
}

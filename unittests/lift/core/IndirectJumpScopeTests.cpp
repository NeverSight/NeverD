//===- IndirectJumpScopeTests.cpp - Jumps that are no tail calls ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "IndirectJumpScope.h"
#include "gtest/gtest.h"

#include "neverd/ArchSupport.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/BinaryFormat/ELF.h"

#include <cstdint>
#include <initializer_list>
#include <set>
#include <vector>

using namespace neverd;

namespace {
constexpr va_t Entry = 0x401000;
constexpr va_t Other = 0x401100;
constexpr va_t Table = 0x402010;
constexpr va_t LinkageTable = 0x403000;

/// Code with an indirect jump that nothing resolves.
struct Routine {
  const char *Name;
  Arch TheArch;
  std::vector<uint8_t> Code;
};

/// The routine at Entry of an executable. It has room for a table of \p Words
/// in read-only memory, and for a linkage table whose third word leads to the
/// lazy binding resolver.
BinaryImage image(const Routine &R, const std::vector<uint64_t> &Words = {}) {
  BinaryImage Image;
  Image.Format = BinaryFormat::ELF;
  Image.Arch = R.TheArch;
  Image.Bits = R.TheArch == Arch::RISCV64 || R.TheArch == Arch::PPC64LE
                   ? Bitness::Bits64
                   : Bitness::Bits32;
  Image.Mode =
      R.TheArch == Arch::ARM ? InstructionMode::ARM : InstructionMode::Default;
  Image.Entry = Entry;
  Image.LoadsAtLinkAddress = true;
  Image.RISCV.Compressed = true;
  if (isMIPS(R.TheArch)) {
    Image.MIPS.emplace();
    Image.MIPS->ABI = MIPSABI::O32;
    Image.MIPS->ISARevision = 2;
    Image.MIPS->ELFFlags = llvm::ELF::EF_MIPS_CPIC;
  }
  const auto Map = [&](const char *Name, va_t At, std::vector<uint8_t> Bytes,
                       SegmentFlags Flags) {
    Segment Memory;
    Memory.VA = At;
    Memory.Flags = Flags;
    Memory.Data = std::move(Bytes);
    Memory.Size = Memory.FileSz = Memory.Data.size();
    Section Part;
    Part.Name = Name;
    Part.VA = At;
    Part.Size = Part.FileSz = Memory.Size;
    Part.Flags = Flags;
    Image.Sections.push_back(Part);
    Image.Segments.push_back(std::move(Memory));
  };
  Map(".text", Entry, R.Code,
      SegmentFlags::Readable | SegmentFlags::Executable);
  Image.Symbols.push_back(Symbol::makeFunc(Entry, R.Code.size()));
  const unsigned Pointer = Image.getPointerSize();
  std::vector<uint8_t> Constants;
  for (uint64_t Word : Words)
    for (unsigned Byte = 0; Byte < Pointer; ++Byte)
      Constants.push_back(static_cast<uint8_t>(
          Word >>
          (8 * (archLittleEndian(R.TheArch) ? Byte : Pointer - 1 - Byte))));
  if (!Constants.empty())
    Map(".rodata", Table, std::move(Constants), SegmentFlags::Readable);
  if (R.TheArch == Arch::X86 || R.TheArch == Arch::ARM) {
    // The fourth word is an import's slot, which first names the instruction
    // behind the jump of its stub.
    std::vector<uint8_t> Slots(16);
    Slots[12] = 0x03;
    Slots[13] = 0x10;
    Slots[14] = 0x40;
    Map(".got.plt", LinkageTable, std::move(Slots),
        SegmentFlags::Readable | SegmentFlags::Writable);
    Image.DynInfo.PltGotAddr = LinkageTable;
    EXPECT_TRUE(Image.recordRuntimeCallablePointerSlot(
        LinkageTable + 8, RuntimeCallablePointerSlotKind::ELFLazyResolver));
  }
  return Image;
}

/// Where the routine still jumps through a register, and where it calls
/// through one: a jump that is taken for a tail call becomes a call.
struct IndirectTransfers {
  std::set<va_t> Jumps, Calls;
};

IndirectTransfers transfersOf(const BinaryImage &Image) {
  IndirectTransfers Found;
  Decoder Dec;
  if (!Dec.init(Image)) {
    ADD_FAILURE() << "no decoder";
    return Found;
  }
  const std::set<va_t> Entries = {Entry, Other};
  CFGBuilder Builder;
  Builder.setKnownFuncEntries(&Entries);
  const LowFunc Low = Builder.build(Image, Dec, Entry);
  for (const LowBlock &Block : Low.Blocks)
    for (const LowOp &Op : Block.Ops) {
      if (Op.Opcode == NdOp::INDIR_BR)
        Found.Jumps.insert(Op.Addr);
      else if (Op.Opcode == NdOp::INDIR_CALL)
        Found.Calls.insert(Op.Addr);
    }
  return Found;
}

/// Whether the only jump stays a branch.
bool staysInside(const BinaryImage &Image) {
  const IndirectTransfers Found = transfersOf(Image);
  EXPECT_EQ(Found.Jumps.size() + Found.Calls.size(), 1U);
  return Found.Jumps.size() == 1;
}

/// An image of \p R whose table holds relocated pointers to \p Labels, which
/// are all that names those places.
BinaryImage interpreter(const Routine &R, const std::vector<uint64_t> &Labels) {
  BinaryImage Image = image(R, Labels);
  Image.LoadsAtLinkAddress = false;
  for (size_t Index = 0; Index != Labels.size(); ++Index)
    Image.CodePtrRelocSlots.insert(Table + Index * Image.getPointerSize());
  return Image;
}

void expect(bool Stays, std::initializer_list<Routine> Routines,
            const std::vector<uint64_t> &Words = {}) {
  for (const Routine &R : Routines) {
    SCOPED_TRACE(R.Name);
    EXPECT_EQ(staysInside(image(R, Words)), Stays);
  }
}
} // namespace

// The callee of a tail call returns to the caller of this function, and
// expects the stack pointer where the entry had it.
TEST(IndirectJumpScope, AFrameThatStandsKeepsTheJump) {
  expect(true,
         {
             // addi sp,sp,-32; ld a5,0(a0); jr a5
             {"RISC-V", Arch::RISCV64, {0x01, 0x11, 0x1c, 0x61, 0x82, 0x87}},
             // addiu $sp,$sp,-32; lw $25,0($4); jr $25; nop
             {"MIPS",
              Arch::MIPS32EL,
              {0xe0, 0xff, 0xbd, 0x27, 0x00, 0x00, 0x99, 0x8c, 0x08, 0x00, 0x20,
               0x03, 0x00, 0x00, 0x00, 0x00}},
             // stwu 1,-32(1); lwz 9,0(3); mtctr 9; bctr
             {"PowerPC",
              Arch::PPC32,
              {0x94, 0x21, 0xff, 0xe0, 0x81, 0x23, 0x00, 0x00, 0x7d, 0x29, 0x03,
               0xa6, 0x4e, 0x80, 0x04, 0x20}},
             // push {r4,lr}; ldr r3,[r0]; bx r3
             {"ARM",
              Arch::ARM,
              {0x10, 0x40, 0x2d, 0xe9, 0x00, 0x30, 0x90, 0xe5, 0x13, 0xff, 0x2f,
               0xe1}},
             // sub $12,%esp; mov (%edx),%eax; jmp *%eax
             {"i386", Arch::X86, {0x83, 0xec, 0x0c, 0x8b, 0x02, 0xff, 0xe0}},
         });
}

TEST(IndirectJumpScope, AFrameGivenBackLeavesTheTailCall) {
  expect(
      false,
      {
          // addi sp,sp,-32; ld a5,0(a0); addi sp,sp,32; jr a5
          {"RISC-V",
           Arch::RISCV64,
           {0x01, 0x11, 0x1c, 0x61, 0x05, 0x61, 0x82, 0x87}},
          // The delay slot of the jump gives the frame back:
          // addiu $sp,$sp,-32; lw $25,0($4); jr $25; addiu $sp,$sp,32
          {"MIPS",
           Arch::MIPS32EL,
           {0xe0, 0xff, 0xbd, 0x27, 0x00, 0x00, 0x99, 0x8c, 0x08, 0x00, 0x20,
            0x03, 0x20, 0x00, 0xbd, 0x27}},
          // stwu 1,-32(1); lwz 9,0(3); mtctr 9; addi 1,1,32; bctr
          {"PowerPC", Arch::PPC32, {0x94, 0x21, 0xff, 0xe0, 0x81, 0x23, 0x00,
                                    0x00, 0x7d, 0x29, 0x03, 0xa6, 0x38, 0x21,
                                    0x00, 0x20, 0x4e, 0x80, 0x04, 0x20}},
          // push {r4,lr}; ldr r3,[r0]; pop {r4,lr}; bx r3
          {"ARM",
           Arch::ARM,
           {0x10, 0x40, 0x2d, 0xe9, 0x00, 0x30, 0x90, 0xe5, 0x10, 0x40, 0xbd,
            0xe8, 0x13, 0xff, 0x2f, 0xe1}},
          // push %ebp; mov %esp,%ebp; sub $24,%esp; mov (%edx),%eax; leave;
          // jmp *%eax
          {"i386",
           Arch::X86,
           {0x55, 0x89, 0xe5, 0x83, 0xec, 0x18, 0x8b, 0x02, 0xc9, 0xff, 0xe0}},
      });
}

// A stack pointer from memory may be the caller's, or another stack's: the
// jump breaks no rule that can be seen.
TEST(IndirectJumpScope, AStackPointerReadFromMemoryLeavesTheTailCall) {
  expect(false,
         {
             // addi sp,sp,-32; ld sp,0(a0); ld a5,8(a0); jr a5
             {"RISC-V",
              Arch::RISCV64,
              {0x01, 0x11, 0x03, 0x31, 0x05, 0x00, 0x1c, 0x65, 0x82, 0x87}},
             // stwu 1,-32(1); lwz 9,0(3); mtctr 9; lwz 1,0(1); bctr
             {"PowerPC", Arch::PPC32, {0x94, 0x21, 0xff, 0xe0, 0x81, 0x23, 0x00,
                                       0x00, 0x7d, 0x29, 0x03, 0xa6, 0x80, 0x21,
                                       0x00, 0x00, 0x4e, 0x80, 0x04, 0x20}},
         });
}

// popeq {r4,pc} gives the frame back where it returns, and has no effect on
// the way to the jump.
TEST(IndirectJumpScope, AReturnUnderAConditionGivesNoFrameBack) {
  // push {r4,lr}; cmp r0,#0; popeq {r4,pc}; ldr r3,[r0]; bx r3
  expect(true, {{"live", Arch::ARM, {0x10, 0x40, 0x2d, 0xe9, 0x00, 0x00, 0x50,
                                     0xe3, 0x10, 0x80, 0xbd, 0x08, 0x00, 0x30,
                                     0x90, 0xe5, 0x13, 0xff, 0x2f, 0xe1}}});
  // The same with pop {r4,lr} before the jump.
  expect(false,
         {{"given back", Arch::ARM, {0x10, 0x40, 0x2d, 0xe9, 0x00, 0x00,
                                     0x50, 0xe3, 0x10, 0x80, 0xbd, 0x08,
                                     0x00, 0x30, 0x90, 0xe5, 0x10, 0x40,
                                     0xbd, 0xe8, 0x13, 0xff, 0x2f, 0xe1}}});
}

// Position-independent MIPS code and the second PowerPC64 ELF ABI pass a
// callee its own address in $25 and r12.
TEST(IndirectJumpScope, ATailCallPassesTheAddressInTheConventionsRegister) {
  // lw $2,0($4); jr $2; nop
  const Routine Plain = {
      "MIPS through $2",
      Arch::MIPS32EL,
      {0x00, 0x00, 0x82, 0x8c, 0x08, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00}};
  expect(true, {Plain,
                // ld 9,0(3); mtctr 9; bctr
                {"PowerPC64 through r9",
                 Arch::PPC64LE,
                 {0x00, 0x00, 0x23, 0xe9, 0xa6, 0x03, 0x29, 0x7d, 0x20, 0x04,
                  0x80, 0x4e}}});
  expect(false, {// lw $2,0($4); jr $2; move $25,$2
                 {"MIPS with a copy in the delay slot",
                  Arch::MIPS32EL,
                  {0x00, 0x00, 0x82, 0x8c, 0x08, 0x00, 0x40, 0x00, 0x25, 0xc8,
                   0x40, 0x00}},
                 // ld 12,0(3); mtctr 12; bctr
                 {"PowerPC64 through r12",
                  Arch::PPC64LE,
                  {0x00, 0x00, 0x83, 0xe9, 0xa6, 0x03, 0x89, 0x7d, 0x20, 0x04,
                   0x80, 0x4e}},
                 // ld 9,0(3); mtctr 9; mr 12,9; bctr
                 {"PowerPC64 with a copy",
                  Arch::PPC64LE,
                  {0x00, 0x00, 0x23, 0xe9, 0xa6, 0x03, 0x29, 0x7d, 0x78, 0x4b,
                   0x2c, 0x7d, 0x20, 0x04, 0x80, 0x4e}}});
  // Other MIPS code has no such register.
  BinaryImage Image = image(Plain);
  Image.MIPS->ELFFlags = 0;
  EXPECT_FALSE(staysInside(Image));
}

// The jump may leave a function that has no frame, but not where its target
// comes from the function's own code.
TEST(IndirectJumpScope, ATableOfTheFunctionsOwnCodeKeepsTheJump) {
  // slli a0,a0,3; lui a1,0x402; add a0,a0,a1; ld a0,16(a0); jr a0;
  // li a0,1; ret; li a0,2; ret
  const Routine R = {
      "RISC-V", Arch::RISCV64, {0x0e, 0x05, 0xb7, 0x25, 0x40, 0x00, 0x2e, 0x95,
                                0x03, 0x35, 0x05, 0x01, 0x02, 0x85, 0x05, 0x45,
                                0x82, 0x80, 0x09, 0x45, 0x82, 0x80}};
  const std::vector<uint64_t> Labels = {Entry + 14, Entry + 18};
  expect(true, {R}, Labels);
  // A table of functions, this one among them, is one of callees.
  expect(false, {R}, {Other, Entry});
  // A program may keep the labels of its computed gotos in writable memory.
  BinaryImage Image = image(R, Labels);
  Image.Segments.back().Flags =
      Image.Segments.back().Flags | SegmentFlags::Writable;
  EXPECT_TRUE(staysInside(Image));
  // Where a loader moves the image, those numbers are no addresses.
  Image = image(R, Labels);
  Image.LoadsAtLinkAddress = false;
  EXPECT_FALSE(staysInside(Image));
}

// lui a1,0x402; addi a1,a1,16; ld a4,0(a3); beqz a2,2f; 1: jr a4;
// 2: addi a0,a0,1; slli a4,a0,3; add a4,a4,a1; ld a4,0(a4); j 1b;
// li a0,1; ret; li a0,2; ret
TEST(IndirectJumpScope, ALabelFromTheLatchOfALoopKeepsTheJump) {
  // The other way into the loop brings an address of unknown origin.
  const Routine R = {"RISC-V",
                     Arch::RISCV64,
                     {0xb7, 0x25, 0x40, 0x00, 0x93, 0x85, 0x05, 0x01, 0x98,
                      0x62, 0x11, 0xc2, 0x02, 0x87, 0x05, 0x05, 0x13, 0x17,
                      0x35, 0x00, 0x2e, 0x97, 0x18, 0x63, 0xd5, 0xbf, 0x05,
                      0x45, 0x82, 0x80, 0x09, 0x45, 0x82, 0x80}};
  expect(true, {R}, {Entry + 26, Entry + 30});
  expect(false, {R}, {Other, Entry});
}

// adr r2,1f; add r3,r2,r0,lsl #3; mov pc,r3; 1: mov r0,#1; bx lr; ...
TEST(IndirectJumpScope, AnAddressOfTheFunctionsOwnCodeKeepsTheJump) {
  expect(true,
         {{"ARM", Arch::ARM, {0x04, 0x20, 0x8f, 0xe2, 0x80, 0x31, 0x82,
                              0xe0, 0x03, 0xf0, 0xa0, 0xe1, 0x01, 0x00,
                              0xa0, 0xe3, 0x1e, 0xff, 0x2f, 0xe1, 0x02,
                              0x00, 0xa0, 0xe3, 0x1e, 0xff, 0x2f, 0xe1}}});
}

// Position-independent i386 code counts the entries from the global offset
// table: mov 4(%esp),%eax; mov 8(%esp),%ecx; mov
// Table@GOTOFF(%ecx,%eax,4),%eax; add %ecx,%eax; jmp *%eax; mov $1,%eax; ret;
// mov $2,%eax; ret
TEST(IndirectJumpScope, AnEntryCountedFromTheLinkageTableIsNoCallee) {
  const Routine R = {
      "i386", Arch::X86, {0x8b, 0x44, 0x24, 0x04, 0x8b, 0x4c, 0x24, 0x08,
                          0x8b, 0x84, 0x81, 0x10, 0xf0, 0xff, 0xff, 0x01,
                          0xc8, 0xff, 0xe0, 0xb8, 0x01, 0x00, 0x00, 0x00,
                          0xc3, 0xb8, 0x02, 0x00, 0x00, 0x00, 0xc3}};
  expect(true, {R}, {Entry + 19 - LinkageTable, Entry + 25 - LinkageTable});
  expect(false, {R}, {Other - LinkageTable, Other + 16 - LinkageTable});
}

// The thunk that reads the program counter gives the linkage table's address
// as a number, in an image a loader moves as well.
TEST(IndirectJumpScope, TheAddressOfTheLinkageTableIsNoPlainNumber) {
  // mov $0x401005,%ebx; add $0x1ffb,%ebx; mov 4(%esp),%eax;
  // mov -0xff0(%ebx,%eax,4),%eax; add %ebx,%eax; jmp *%eax;
  // mov $1,%eax; ret; mov $2,%eax; ret
  const Routine R = {
      "i386", Arch::X86, {0xbb, 0x05, 0x10, 0x40, 0x00, 0x81, 0xc3, 0xfb,
                          0x1f, 0x00, 0x00, 0x8b, 0x44, 0x24, 0x04, 0x8b,
                          0x84, 0x83, 0x10, 0xf0, 0xff, 0xff, 0x01, 0xd8,
                          0xff, 0xe0, 0xb8, 0x01, 0x00, 0x00, 0x00, 0xc3,
                          0xb8, 0x02, 0x00, 0x00, 0x00, 0xc3}};
  BinaryImage Own =
      image(R, {Entry + 26 - LinkageTable, Entry + 32 - LinkageTable});
  Own.LoadsAtLinkAddress = false;
  EXPECT_TRUE(staysInside(Own));
  BinaryImage Callees =
      image(R, {Other - LinkageTable, Other + 16 - LinkageTable});
  Callees.LoadsAtLinkAddress = false;
  EXPECT_FALSE(staysInside(Callees));
}

// A compiler may put the unlikely part of a function far from the rest.  A
// function between the two that nobody listed is still no part of it.
TEST(IndirectJumpScope, WhatStandsBeforeAFarPartIsNotTheFunctions) {
  // mov 4(%esp),%eax; cmp $9,%eax; je Far; jmp *Table(,%eax,4)
  std::vector<uint8_t> Code = {0x8b, 0x44, 0x24, 0x04, 0x83, 0xf8, 0x09,
                               0x0f, 0x84, 0xf3, 0x01, 0x00, 0x00, 0xff,
                               0x24, 0x85, 0x10, 0x20, 0x40, 0x00};
  const size_t Near = Code.size();
  Code.resize(0x200, 0xcc);
  // Far: xor %eax,%eax; ret
  Code.insert(Code.end(), {0x31, 0xc0, 0xc3});
  BinaryImage Image =
      image({"i386", Arch::X86, std::move(Code)}, {Other + 64, Other + 96});
  Image.Symbols = {Symbol::makeFunc(Entry, Near)};
  EXPECT_FALSE(staysInside(Image));
}

// The first stub of a linkage table leaves a word for the resolver on the
// stack, and the others jump through slots that first name their own code.
TEST(IndirectJumpScope, TheStubsOfALinkageTableLeave) {
  expect(
      false,
      {// push 4(%ebx); jmp *8(%ebx)
       {"i386, first stub", Arch::X86, {0xff, 0x73, 0x04, 0xff, 0x63, 0x08}},
       // jmp *12(%ebx); push $0; jmp Other
       {"i386, stub of an import",
        Arch::X86,
        {0xff, 0x63, 0x0c, 0x6a, 0x00, 0xe9, 0xf6, 0x00, 0x00, 0x00}},
       // str lr,[sp,#-4]!; ldr lr,1f; add lr,pc,lr;
       // ldr pc,[lr,#8]!; 1: .word LinkageTable - .
       {"ARM, first stub", Arch::ARM, {0x04, 0xe0, 0x2d, 0xe5, 0x04, 0xe0, 0x9f,
                                       0xe5, 0x0e, 0xe0, 0x8f, 0xe0, 0x08, 0xf0,
                                       0xbe, 0xe5, 0xf0, 0x1f, 0x00, 0x00}}});
}

// Thumb code reaches ARM code through `bx pc`, in front of an import's stub or
// of a branch to another function. The walk follows a tail call there, and what
// stands behind the jump is no part of the function for that.
TEST(IndirectJumpScope, AVeneerToARMCodeLeaves) {
  // cbnz r0,1f; nop; bx pc; nop; b Other (ARM); 1: movs r0,#0; bx lr
  const Routine R = {"ARM",
                     Arch::ARM,
                     {0x20, 0xb9, 0x00, 0xbf, 0x78, 0x47, 0xc0, 0x46, 0x3c,
                      0x00, 0x00, 0xea, 0x00, 0x20, 0x70, 0x47}};
  // The symbol names the bytes that are the function's.
  const auto Leaves = [&](size_t Size, bool ImportStub) {
    BinaryImage Image = image(R);
    Image.Mode = InstructionMode::Thumb;
    Image.Symbols = {Symbol::makeFunc(Entry, Size)};
    if (ImportStub) {
      Import Taken;
      Taken.Name = "taken";
      Taken.IATAddr = LinkageTable + 12;
      Image.Imports.push_back(Taken);
      EXPECT_TRUE(Image.recordImportStub(Entry + 8, 0));
    }
    return !staysInside(Image);
  };
  EXPECT_TRUE(Leaves(4, /*ImportStub=*/false));
  EXPECT_TRUE(Leaves(4, /*ImportStub=*/true));
  // A function may go on in ARM code itself.
  EXPECT_FALSE(Leaves(R.Code.size(), /*ImportStub=*/false));
}

// An interpreter goes from each case to the next through its table of labels.
// No branch leads to a case, and only the code before the first jump puts the
// address of the table into a register.
TEST(IndirectJumpScope, ACaseOfAnInterpreterFindsTheTableInItsRegister) {
  // auipc a5,1; addi a5,a5,16; lbu a4,0(a0); slli a4,a4,3; add a4,a4,a5;
  // ld a4,0(a4); jr a4; one: addi a1,a1,1; addi a0,a0,1; lbu a4,0(a0);
  // slli a4,a4,3; add a4,a4,a5; ld a4,0(a4); jr a4; two: mv a0,a1; ret
  const Routine RISCV = {
      "RISC-V", Arch::RISCV64, {0x97, 0x17, 0x00, 0x00, 0xc1, 0x07, 0x03, 0x47,
                                0x05, 0x00, 0x0e, 0x07, 0x3e, 0x97, 0x18, 0x63,
                                0x02, 0x87, 0x85, 0x05, 0x05, 0x05, 0x03, 0x47,
                                0x05, 0x00, 0x0e, 0x07, 0x3e, 0x97, 0x18, 0x63,
                                0x02, 0x87, 0x2e, 0x85, 0x82, 0x80}};
  // add r3,pc,#0x1000; add r3,r3,#8; ldrb r2,[r0]; ldr r2,[r3,r2,lsl #2];
  // bx r2; one: add r1,r1,#1; add r0,r0,#1; ldrb r2,[r0];
  // ldr r2,[r3,r2,lsl #2]; bx r2; two: mov r0,r1; bx lr
  const Routine ARM = {
      "ARM",
      Arch::ARM,
      {0x01, 0x3a, 0x8f, 0xe2, 0x08, 0x30, 0x83, 0xe2, 0x00, 0x20, 0xd0, 0xe5,
       0x02, 0x21, 0x93, 0xe7, 0x12, 0xff, 0x2f, 0xe1, 0x01, 0x10, 0x81, 0xe2,
       0x01, 0x00, 0x80, 0xe2, 0x00, 0x20, 0xd0, 0xe5, 0x02, 0x21, 0x93, 0xe7,
       0x12, 0xff, 0x2f, 0xe1, 0x01, 0x00, 0xa0, 0xe1, 0x1e, 0xff, 0x2f, 0xe1}};
  // mov $0x401005,%ebx; add $0x1ffb,%ebx; mov 4(%esp),%edx;
  // movzbl (%edx),%eax; jmp *-0xff0(%ebx,%eax,4); one: inc %ecx; inc %edx;
  // movzbl (%edx),%eax; jmp *-0xff0(%ebx,%eax,4); two: mov %ecx,%eax; ret
  const Routine X86 = {
      "i386", Arch::X86, {0xbb, 0x05, 0x10, 0x40, 0x00, 0x81, 0xc3, 0xfb,
                          0x1f, 0x00, 0x00, 0x8b, 0x54, 0x24, 0x04, 0x0f,
                          0xb6, 0x02, 0xff, 0xa4, 0x83, 0x10, 0xf0, 0xff,
                          0xff, 0x41, 0x42, 0x0f, 0xb6, 0x02, 0xff, 0xa4,
                          0x83, 0x10, 0xf0, 0xff, 0xff, 0x89, 0xc8, 0xc3}};
  struct Case {
    Routine R;
    va_t First, One, Second, Two;
  };
  for (const Case &C : {Case{RISCV, 16, 18, 32, 34}, Case{ARM, 16, 20, 36, 40},
                        Case{X86, 18, 25, 30, 37}}) {
    SCOPED_TRACE(C.R.Name);
    const IndirectTransfers Found =
        transfersOf(interpreter(C.R, {Entry + C.One, Entry + C.Two}));
    EXPECT_EQ(Found.Jumps, (std::set<va_t>{Entry + C.First, Entry + C.Second}));
    EXPECT_EQ(Found.Calls, std::set<va_t>());
  }
}

// `mov pc, rN` keeps the state, so the table of a Thumb function holds the
// addresses alone. They are no addresses of ARM code.
TEST(IndirectJumpScope, TheTableOfAThumbInterpreterHoldsEvenAddresses) {
  // movw r3,#0x1004; movt r3,#0; add r3,pc; ldrb r2,[r0];
  // ldr.w r2,[r3,r2,lsl #2]; mov pc,r2; one: adds r1,#1; adds r0,#1;
  // ldrb r2,[r0]; ldr.w r2,[r3,r2,lsl #2]; mov pc,r2; two: mov r0,r1; bx lr
  BinaryImage Image = interpreter(
      {"Thumb",
       Arch::ARM,
       {0x41, 0xf2, 0x04, 0x03, 0xc0, 0xf2, 0x00, 0x03, 0x7b, 0x44, 0x02, 0x78,
        0x53, 0xf8, 0x22, 0x20, 0x97, 0x46, 0x01, 0x31, 0x01, 0x30, 0x02, 0x78,
        0x53, 0xf8, 0x22, 0x20, 0x97, 0x46, 0x08, 0x46, 0x70, 0x47}},
      {Entry + 18, Entry + 30});
  Image.Mode = InstructionMode::Thumb;
  const IndirectTransfers Found = transfersOf(Image);
  EXPECT_EQ(Found.Jumps, (std::set<va_t>{Entry + 16, Entry + 28}));
  EXPECT_EQ(Found.Calls, std::set<va_t>());
}

// The address of a table and a pointer in it have no sum that means anything.
// Nothing but the code's end stands behind the last function to rule it out.
TEST(IndirectJumpScope, ATableOfFunctionsIsNoTableOfDistances) {
  // The jump of a function at Run: *Slots[a0 & 1](a1).
  const auto Leaves = [](const BinaryImage &Image, va_t First, va_t Run) {
    Decoder Dec;
    if (!Dec.init(Image))
      return false;
    const std::set<va_t> Entries = {First, First + 4, Run};
    CFGBuilder Builder;
    Builder.setKnownFuncEntries(&Entries);
    unsigned Calls = 0;
    for (const LowBlock &Block : Builder.build(Image, Dec, Run).Blocks)
      for (const LowOp &Op : Block.Ops) {
        EXPECT_NE(Op.Opcode, NdOp::INDIR_BR);
        Calls += Op.Opcode == NdOp::INDIR_CALL;
      }
    return Calls == 1;
  };
  // li a0,1; ret; li a0,2; ret; auipc a5,1; addi a5,a5,8; andi a0,a0,1;
  // slli a0,a0,3; add a0,a0,a5; ld a5,0(a0); mv a0,a1; jr a5
  BinaryImage Moved = interpreter(
      {"RISC-V", Arch::RISCV64, {0x05, 0x45, 0x82, 0x80, 0x09, 0x45, 0x82,
                                 0x80, 0x97, 0x17, 0x00, 0x00, 0xa1, 0x07,
                                 0x05, 0x89, 0x0e, 0x05, 0x3e, 0x95, 0x1c,
                                 0x61, 0x2e, 0x85, 0x82, 0x87}},
      {Entry, Entry + 4});
  Moved.Symbols = {Symbol::makeFunc(Entry, 4), Symbol::makeFunc(Entry + 4, 4)};
  EXPECT_TRUE(Leaves(Moved, Entry, Entry + 8));

  // Firmware near address zero, with the table among its code:
  // auipc a5,0xfffff; addi a5,a5,8; andi a0,a0,1; slli a0,a0,3; add a0,a0,a5;
  // ld a5,0(a0); mv a0,a1; jr a5
  constexpr va_t Low = 0x1000, Slots = 0x1108, Run = 0x2100;
  BinaryImage Fixed = image({"RISC-V",
                             Arch::RISCV64,
                             {0x05, 0x45, 0x82, 0x80, 0x09, 0x45, 0x82, 0x80}});
  Fixed.Symbols.clear();
  Fixed.Entry = Fixed.Sections[0].VA = Fixed.Segments[0].VA = Low;
  std::vector<uint8_t> &Bytes = Fixed.Segments[0].Data;
  Bytes.resize(Run - Low);
  Bytes[Slots - Low + 1] = Bytes[Slots - Low + 9] = Low >> 8;
  Bytes[Slots - Low + 8] = 4;
  Bytes.insert(Bytes.end(),
               {0x97, 0xf7, 0xff, 0xff, 0xa1, 0x07, 0x05, 0x89, 0x0e, 0x05,
                0x3e, 0x95, 0x1c, 0x61, 0x2e, 0x85, 0x82, 0x87});
  for (uint64_t *Size : {&Fixed.Segments[0].Size, &Fixed.Segments[0].FileSz,
                         &Fixed.Sections[0].Size, &Fixed.Sections[0].FileSz})
    *Size = Bytes.size();
  // As distances from the table both would lead into that function.
  ASSERT_GT(Slots + Low, Run);
  ASSERT_LT(Slots + Low + 4, Low + Bytes.size());
  EXPECT_TRUE(Leaves(Fixed, Low, Run));
}

TEST(IndirectJumpScope, ALabelFindsWhatEveryJumpToItLeft) {
  // auipc a5,1; addi a5,a5,16; bnez a2,1f; auipc a6,0; addi a6,a6,248;
  // li a5,0; jr a6; 1: lbu a4,0(a0); slli a4,a4,3; add a4,a4,a5; ld a4,0(a4);
  // jr a4; one: addi a1,a1,1; addi a0,a0,1; lbu a4,0(a0); slli a4,a4,3;
  // add a4,a4,a5; ld a4,0(a4); jr a4; two: mv a0,a1; ret
  const Routine TailCall = {
      "a call of another function",
      Arch::RISCV64,
      {0x97, 0x17, 0x00, 0x00, 0xc1, 0x07, 0x19, 0xe6, 0x17, 0x08, 0x00,
       0x00, 0x13, 0x08, 0x88, 0x0f, 0x81, 0x47, 0x02, 0x88, 0x03, 0x47,
       0x05, 0x00, 0x0e, 0x07, 0x3e, 0x97, 0x18, 0x63, 0x02, 0x87, 0x85,
       0x05, 0x05, 0x05, 0x03, 0x47, 0x05, 0x00, 0x0e, 0x07, 0x3e, 0x97,
       0x18, 0x63, 0x02, 0x87, 0x2e, 0x85, 0x82, 0x80}};
  // A jump that names another function leads to no label, whatever it leaves
  // in the register.
  EXPECT_TRUE(transfersOf(interpreter(TailCall, {Entry + 32, Entry + 48}))
                  .Jumps.count(Entry + 46));
  // auipc a5,1; addi a5,a5,16; bnez a2,1f; mv a5,a3; ld a4,0(a5); jr a4;
  // 1: as above
  const Routine OtherTable = {
      "a jump through a table of unknown origin",
      Arch::RISCV64,
      {0x97, 0x17, 0x00, 0x00, 0xc1, 0x07, 0x01, 0xe6, 0xb6, 0x87, 0x98, 0x63,
       0x02, 0x87, 0x03, 0x47, 0x05, 0x00, 0x0e, 0x07, 0x3e, 0x97, 0x18, 0x63,
       0x02, 0x87, 0x85, 0x05, 0x05, 0x05, 0x03, 0x47, 0x05, 0x00, 0x0e, 0x07,
       0x3e, 0x97, 0x18, 0x63, 0x02, 0x87, 0x2e, 0x85, 0x82, 0x80}};
  const IndirectTransfers Found =
      transfersOf(interpreter(OtherTable, {Entry + 26, Entry + 42}));
  // That one may come to a label too, and then the register holds its table.
  EXPECT_TRUE(Found.Jumps.count(Entry + 24));
  EXPECT_FALSE(Found.Jumps.count(Entry + 40));
}

// A tail call that is taken for a branch is refused, and the other way round
// nothing shows the mistake.
TEST(IndirectJumpScope, AFunctionTooLargeToFollowKeepsItsJumps) {
  // jr a0
  const BinaryImage Image = image({"RISC-V", Arch::RISCV64, {0x02, 0x85}});
  LowOp Jump;
  Jump.Addr = Entry;
  Jump.Opcode = NdOp::INDIR_BR;
  Jump.addInput(NdVar::reg(10 * 8, 8));
  LowBlock Block;
  Block.Id = 0;
  Block.StartAddr = Entry;
  Block.EndAddr = Entry + 2;
  Block.Ops = {Jump};
  Block.InstructionBoundaries = {{Entry, 2, 0, 1, InstructionMode::Default,
                                  LowInstructionControl::Branch,
                                  LowInstructionControlFlag::Branch |
                                      LowInstructionControlFlag::Indirect}};
  LowFunc Function;
  Function.Entry = Entry;
  Function.Blocks = {Block};
  EXPECT_EQ(indirectJumpsWithin(Function, Image, {}, nullptr),
            std::set<va_t>());
  EXPECT_EQ(
      indirectJumpsWithin(Function, Image, {}, nullptr, {}, /*MaxWork=*/1),
      std::set<va_t>{Entry});
}

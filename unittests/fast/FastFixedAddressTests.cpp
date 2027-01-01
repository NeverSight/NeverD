//===- FastFixedAddressTests.cpp - Numbers that are addresses ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Which numbers in the code of an image that no loader moves the fast text
/// writes as addresses: by what the image has there, and by what the function
/// does with them. A number that a count, a flag or a line of a source file is
/// stays one, though the image has memory there too.
///
//===----------------------------------------------------------------------===//

#include "FastTestImage.h"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <string>
#include <vector>

using namespace neverd;
using fasttest::functionText;

namespace {

const SegmentFlags ReadExecute =
    SegmentFlags::Readable | SegmentFlags::Executable;
const SegmentFlags ReadWrite = SegmentFlags::Readable | SegmentFlags::Writable;

// A firmware image, whose read-only data lies in the section of its Thumb code
// at 0x08008000 and whose variables start at 0x20000100:
//
//   show:    ldrb r0, [r0]; bx lr
//   tell:    push {r3, lr}; ldr r0, =0x080080a0; bl show;
//            ldr r2, =0x08008031; ldr r3, =0x20000104; str r2, [r3];
//            pop {r3, pc}
//   pick:    ldr r3, =0x080080b0; ldrh.w r0, [r3, r0, lsl #1]; bx lr
//   flagged: ldr r3, =0x20000800; ands r0, r3; bx lr
//   count:   ldr r3, =0x20000200; ldr r0, [r3]; adds r0, #1; str r0, [r3];
//            bx lr
//   where:   ldr r0, =0x080080b4; bx lr
//   device:  ldr r3, =0x40021018; str r0, [r3, #4]; bx lr
//   0x080080a0: "no such file"
//   0x080080b0: halfwords
constexpr uint8_t Firmware[] = {
    0x00, 0x78, 0x70, 0x47, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x08, 0xb5, 0x03, 0x48, 0xff, 0xf7, 0xf4, 0xff,
    0x02, 0x4a, 0x03, 0x4b, 0x1a, 0x60, 0x08, 0xbd, 0xa0, 0x80, 0x00, 0x08,
    0x31, 0x80, 0x00, 0x08, 0x04, 0x01, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x4b, 0x33, 0xf8, 0x10, 0x00, 0x70, 0x47, 0xb0, 0x80, 0x00, 0x08,
    0x00, 0x00, 0x00, 0x00, 0x01, 0x4b, 0x18, 0x40, 0x70, 0x47, 0x00, 0xbf,
    0x00, 0x08, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00, 0x02, 0x4b, 0x18, 0x68,
    0x01, 0x30, 0x18, 0x60, 0x70, 0x47, 0x00, 0xbf, 0x00, 0x02, 0x00, 0x20,
    0x00, 0x48, 0x70, 0x47, 0xb4, 0x80, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x01, 0x4b, 0x58, 0x60, 0x70, 0x47, 0x00, 0xbf,
    0x18, 0x10, 0x02, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x6e, 0x6f, 0x20, 0x73, 0x75, 0x63, 0x68, 0x20,
    0x66, 0x69, 0x6c, 0x65, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x05, 0x00,
    0x34, 0x12, 0x76, 0x98, 0x01, 0x80, 0x07, 0x00, 0x09, 0x00, 0x21, 0x43,
};

BinaryImage firmware() {
  BinaryImage Image;
  Image.Arch = Arch::ARM;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Mode = InstructionMode::Thumb;
  Image.Base = 0x08008000;
  Image.Entry = 0x08008010;
  Image.LoadsAtLinkAddress = true;
  fasttest::mapBytes(Image, ".text", 0x08008000, ReadExecute,
                     std::begin(Firmware), std::end(Firmware));
  const std::vector<uint8_t> Variables(0x1000);
  fasttest::mapBytes(Image, ".data", 0x20000100, ReadWrite, Variables.data(),
                     Variables.data() + Variables.size());
  return Image;
}

std::string firmwareText(const BinaryImage &Image) {
  return fasttest::decompile(Image, {{0x08008000, "show"},
                                     {0x08008010, "tell"},
                                     {0x08008030, "pick"},
                                     {0x08008040, "flagged"},
                                     {0x08008050, "count"},
                                     {0x08008060, "where"},
                                     {0x08008070, "device"}});
}

// A program at 0x10000, where line numbers, dates and counts are as large as
// its addresses. RISC-V code at 0x11000:
//
//   show:   lbu a0, 0(a0); ret
//   tell:   lui a0, 0x12; addi a0, a0, 0x114; j show
//   line:   lui a1, 0x12; addi a1, a1, 0x104; j fail
//   middle: lui a1, 0x12; addi a1, a1, 0x117; j fail
//   fail:   subw a0, a0, a1; ret
//   item:   slli a0, a0, 2; lui a5, 0x12; add a0, a0, a5; lw a0, 0x124(a0);
//           ret
//   total:  lui a0, 0x13; addi a0, a0, 0x18; ret
constexpr uint8_t Low[] = {
    0x03, 0x45, 0x05, 0x00, 0x67, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x37, 0x25, 0x01, 0x00, 0x13, 0x05, 0x45, 0x11,
    0x6f, 0xf0, 0x9f, 0xfe, 0x00, 0x00, 0x00, 0x00, 0xb7, 0x25, 0x01, 0x00,
    0x93, 0x85, 0x45, 0x10, 0x6f, 0x00, 0x80, 0x01, 0x00, 0x00, 0x00, 0x00,
    0xb7, 0x25, 0x01, 0x00, 0x93, 0x85, 0x75, 0x11, 0x6f, 0x00, 0x80, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x3b, 0x05, 0xb5, 0x40, 0x67, 0x80, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x13, 0x15, 0x25, 0x00,
    0xb7, 0x27, 0x01, 0x00, 0x33, 0x05, 0xf5, 0x00, 0x03, 0x25, 0x45, 0x12,
    0x67, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x37, 0x35, 0x01, 0x00, 0x13, 0x05, 0x85, 0x01,
    0x67, 0x80, 0x00, 0x00,
};

BinaryImage lowProgram() {
  BinaryImage Image;
  Image.Arch = Arch::RISCV64D;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x10000;
  Image.Entry = 0x11010;
  Image.RISCV.Multiply = Image.RISCV.Atomic = Image.RISCV.Compressed = true;
  Image.RISCV.SingleFloat = Image.RISCV.DoubleFloat = true;
  Image.LoadsAtLinkAddress = true;
  fasttest::mapBytes(Image, ".text", 0x11000, ReadExecute, std::begin(Low),
                     std::end(Low));
  // Numbers, then a string at 0x12114, then numbers from 0x12124.
  std::vector<uint8_t> ReadOnly(0x140, 0);
  for (size_t I = 0; I < 0x100; ++I)
    ReadOnly[I] = static_cast<uint8_t>(0x80 + I);
  const std::string Message = "no such file";
  std::copy(Message.begin(), Message.end(), ReadOnly.begin() + 0x114);
  fasttest::mapBytes(Image, ".rodata", 0x12000, SegmentFlags::Readable,
                     ReadOnly.data(), ReadOnly.data() + ReadOnly.size());
  const std::vector<uint8_t> Variables(0x100);
  fasttest::mapBytes(Image, ".data", 0x13000, ReadWrite, Variables.data(),
                     Variables.data() + Variables.size());
  return Image;
}

std::string lowText(const BinaryImage &Image) {
  return fasttest::decompile(Image, {{0x11000, "show"},
                                     {0x11010, "tell"},
                                     {0x11020, "line"},
                                     {0x11030, "middle"},
                                     {0x11040, "fail"},
                                     {0x11050, "item"},
                                     {0x11070, "total"}});
}

// A program at 0x400000. x86-64 code at 0x401000:
//
//   show:  movzx eax, byte ptr [rdi]; ret
//   tell:  mov edi, 0x402110; jmp show
//   hook:  mov qword ptr [rdi], 0x401000; ret
//   where: mov eax, 0x402124; ret
//   page:  mov eax, 0x402000; add rax, rdi; ret
//   flags: mov rax, rdi; or rax, 0x402000; ret
constexpr uint8_t Wide[] = {
    0x0f, 0xb6, 0x07, 0xc3, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0xbf, 0x10, 0x21, 0x40, 0x00, 0xeb, 0xe9, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x48, 0xc7, 0x07, 0x00,
    0x10, 0x40, 0x00, 0xc3, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xb8, 0x24, 0x21, 0x40, 0x00, 0xc3, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0xb8, 0x00, 0x20, 0x40, 0x00, 0x48, 0x01, 0xf8,
    0xc3, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x48, 0x89, 0xf8, 0x48,
    0x0d, 0x00, 0x20, 0x40, 0x00, 0xc3,
};

BinaryImage program() {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401010;
  Image.LoadsAtLinkAddress = true;
  fasttest::mapBytes(Image, ".text", 0x401000, ReadExecute, std::begin(Wide),
                     std::end(Wide));
  std::vector<uint8_t> ReadOnly(0x140, 0);
  const std::string Message = "no such file";
  std::copy(Message.begin(), Message.end(), ReadOnly.begin() + 0x110);
  ReadOnly[0x124] = 0x90;
  fasttest::mapBytes(Image, ".rodata", 0x402000, SegmentFlags::Readable,
                     ReadOnly.data(), ReadOnly.data() + ReadOnly.size());
  return Image;
}

std::string programText(const BinaryImage &Image) {
  return fasttest::decompile(Image, {{0x401000, "show"},
                                     {0x401010, "tell"},
                                     {0x401020, "hook"},
                                     {0x401030, "where"},
                                     {0x401040, "page"},
                                     {0x401050, "flags"}});
}

} // namespace

TEST(FastFixedAddress, FirmwareNamesItsStringsFunctionsAndVariables) {
  const std::string Text = firmwareText(firmware());
  const std::string Tell = functionText(Text, "tell");
  EXPECT_NE(Tell.find("show(\"no such file\")"), std::string::npos) << Text;
  EXPECT_NE(Tell.find("dword_20000104 = "), std::string::npos) << Text;
  EXPECT_NE(Tell.find("&pick;"), std::string::npos) << Text;
  // The table is what the element is counted from, and the parameter its index.
  const std::string Pick = functionText(Text, "pick");
  EXPECT_NE(Pick.find("&g_80080b0"), std::string::npos) << Text;
  EXPECT_NE(Text.find(" pick(uint32_t r0)"), std::string::npos) << Text;
  EXPECT_NE(functionText(Text, "where").find("return &g_80080b4;"),
            std::string::npos)
      << Text;
}

TEST(FastFixedAddress, FlagsAndDevicesKeepTheirNumbers) {
  const std::string Text = firmwareText(firmware());
  // Two bits of a flag word are also a variable's address. What the function
  // does with a number like that says which it is.
  EXPECT_NE(functionText(Text, "flagged").find("0x20000800"), std::string::npos)
      << Text;
  EXPECT_NE(functionText(Text, "count").find("dword_20000200"),
            std::string::npos)
      << Text;
  EXPECT_NE(functionText(Text, "device").find("*(uint32_t *)0x4002101c"),
            std::string::npos)
      << Text;
}

TEST(FastFixedAddress, NumbersOfAnImageALoaderMayMoveStayNumbers) {
  BinaryImage Image = program();
  EXPECT_NE(functionText(programText(Image), "tell").find("no such file"),
            std::string::npos);
  Image.LoadsAtLinkAddress = false;
  const std::string Text = programText(Image);
  EXPECT_NE(functionText(Text, "tell").find("0x402110"), std::string::npos)
      << Text;
  EXPECT_NE(functionText(Text, "hook").find("0x401000"), std::string::npos)
      << Text;
}

TEST(FastFixedAddress, ALineNumberIsNoAddressOfASmallProgram) {
  const std::string Text = lowText(lowProgram());
  EXPECT_NE(functionText(Text, "tell").find("show(\"no such file\")"),
            std::string::npos)
      << Text;
  // Neither is a place in the read-only data nor one inside a string.
  EXPECT_NE(functionText(Text, "line").find("0x12104"), std::string::npos)
      << Text;
  EXPECT_NE(functionText(Text, "middle").find("0x12117"), std::string::npos)
      << Text;
  EXPECT_NE(functionText(Text, "total").find("return &g_13018;"),
            std::string::npos)
      << Text;
}

TEST(FastFixedAddress, WhatMemoryIsCountedFromIsAnAddress) {
  const std::string Text = lowText(lowProgram());
  EXPECT_NE(functionText(Text, "item").find("&g_12124"), std::string::npos)
      << Text;
}

TEST(FastFixedAddress, AnAddressOfAPageNeedsAnAccessToBeOne) {
  const std::string Text = programText(program());
  EXPECT_NE(functionText(Text, "where").find("return &g_402124;"),
            std::string::npos)
      << Text;
  EXPECT_NE(functionText(Text, "page").find("0x402000"), std::string::npos)
      << Text;
  EXPECT_NE(functionText(Text, "flags").find("0x402000"), std::string::npos)
      << Text;
}

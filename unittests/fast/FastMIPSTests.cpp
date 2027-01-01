//===- FastMIPSTests.cpp - Fast decompile route on MIPS -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The fast decompile route on a small hand-assembled image of 32-bit MIPS
/// code, little-endian and the same code big-endian: what differs there
/// from the other machines. A transfer
/// carries the instruction after it along; a function is called with its
/// own address in t9 and takes the addresses it needs from the global
/// offset table; a call may link under a condition; every memory access
/// traps on an address that is not aligned, which the text leaves out; and
/// the result registers are named as the text's own variables are
/// elsewhere.
///
//===----------------------------------------------------------------------===//

#include "FastTestImage.h"

#include "neverd/fast/Limits.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/BinaryFormat/ELF.h"

#include <cstdint>
#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;
using fasttest::functionText;

namespace {

// The image's code, at 0x401000:
//
//   add_one:    jr ra; addiu v0, a0, 1
//   keeps:      addiu sp, sp, -24; sw ra, 20(sp); sw s0, 16(sp);
//               jal add_one; move s0, a1; addu v0, v0, s0; lw ra, 20(sp);
//               lw s0, 16(sp); jr ra; addiu sp, sp, 24
//   slot:       addiu sp, sp, -24; sw ra, 20(sp); jal add_one;
//               addiu a0, a0, 5; lw ra, 20(sp); jr ra; addiu sp, sp, 24
//   through:    lui gp, 1; addiu gp, gp, -0x7070; addu gp, gp, t9;
//               lw t9, -0x7fe8(gp); jr t9; nop
//   links:      addiu sp, sp, -24; sw ra, 20(sp); bgezal a0, add_one; nop;
//               bal add_one; move a0, v0; lw ra, 20(sp); jr ra;
//               addiu sp, sp, 24
//   loads:      lw v0, 4(a0); jr ra; nop
//
// and at 0x402000 the global offset table: its two reserved entries, then
// the address of add_one, which through reads at gp - 0x7fe8 once it has
// made gp from its own address.
constexpr uint8_t Code[] = {
    0x08, 0x00, 0xe0, 0x03, 0x01, 0x00, 0x82, 0x24, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0xe8, 0xff, 0xbd, 0x27, 0x14, 0x00, 0xbf, 0xaf,
    0x10, 0x00, 0xb0, 0xaf, 0x28, 0x80, 0x99, 0x8f, 0xf7, 0xff, 0x11, 0x04,
    0x25, 0x80, 0xa0, 0x00, 0x21, 0x10, 0x50, 0x00, 0x14, 0x00, 0xbf, 0x8f,
    0x10, 0x00, 0xb0, 0x8f, 0x08, 0x00, 0xe0, 0x03, 0x18, 0x00, 0xbd, 0x27,
    0x00, 0x00, 0x00, 0x00, 0xe8, 0xff, 0xbd, 0x27, 0x14, 0x00, 0xbf, 0xaf,
    0x28, 0x80, 0x99, 0x8f, 0xec, 0xff, 0x11, 0x04, 0x05, 0x00, 0x84, 0x24,
    0x14, 0x00, 0xbf, 0x8f, 0x08, 0x00, 0xe0, 0x03, 0x18, 0x00, 0xbd, 0x27,
    0x01, 0x00, 0x1c, 0x3c, 0x90, 0x8f, 0x9c, 0x27, 0x21, 0xe0, 0x99, 0x03,
    0x18, 0x80, 0x99, 0x8f, 0x08, 0x00, 0x20, 0x03, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xe8, 0xff, 0xbd, 0x27,
    0x14, 0x00, 0xbf, 0xaf, 0xdd, 0xff, 0x91, 0x04, 0x00, 0x00, 0x00, 0x00,
    0xdb, 0xff, 0x11, 0x04, 0x25, 0x20, 0x40, 0x00, 0x14, 0x00, 0xbf, 0x8f,
    0x08, 0x00, 0xe0, 0x03, 0x18, 0x00, 0xbd, 0x27, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x82, 0x8c,
    0x08, 0x00, 0xe0, 0x03, 0x00, 0x00, 0x00, 0x00,
};
constexpr uint8_t Table[] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x00, 0x10, 0x40, 0x00,
};

// The same code and table with the bytes of each word the other way round.
constexpr uint8_t BigCode[] = {
    0x03, 0xe0, 0x00, 0x08, 0x24, 0x82, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x27, 0xbd, 0xff, 0xe8, 0xaf, 0xbf, 0x00, 0x14,
    0xaf, 0xb0, 0x00, 0x10, 0x8f, 0x99, 0x80, 0x28, 0x04, 0x11, 0xff, 0xf7,
    0x00, 0xa0, 0x80, 0x25, 0x00, 0x50, 0x10, 0x21, 0x8f, 0xbf, 0x00, 0x14,
    0x8f, 0xb0, 0x00, 0x10, 0x03, 0xe0, 0x00, 0x08, 0x27, 0xbd, 0x00, 0x18,
    0x00, 0x00, 0x00, 0x00, 0x27, 0xbd, 0xff, 0xe8, 0xaf, 0xbf, 0x00, 0x14,
    0x8f, 0x99, 0x80, 0x28, 0x04, 0x11, 0xff, 0xec, 0x24, 0x84, 0x00, 0x05,
    0x8f, 0xbf, 0x00, 0x14, 0x03, 0xe0, 0x00, 0x08, 0x27, 0xbd, 0x00, 0x18,
    0x3c, 0x1c, 0x00, 0x01, 0x27, 0x9c, 0x8f, 0x90, 0x03, 0x99, 0xe0, 0x21,
    0x8f, 0x99, 0x80, 0x18, 0x03, 0x20, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x27, 0xbd, 0xff, 0xe8,
    0xaf, 0xbf, 0x00, 0x14, 0x04, 0x91, 0xff, 0xdd, 0x00, 0x00, 0x00, 0x00,
    0x04, 0x11, 0xff, 0xdb, 0x00, 0x40, 0x20, 0x25, 0x8f, 0xbf, 0x00, 0x14,
    0x03, 0xe0, 0x00, 0x08, 0x27, 0xbd, 0x00, 0x18, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x8c, 0x82, 0x00, 0x04,
    0x03, 0xe0, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00,
};
constexpr uint8_t BigTable[] = {
    0x00, 0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00, 0x40, 0x10, 0x00,
};

constexpr va_t AddOne = 0x401000, Keeps = 0x401010, Slot = 0x401040;
constexpr va_t Through = 0x401060, Links = 0x401080, Loads = 0x4010b0;

BinaryImage fixtureImage(bool Big = false) {
  BinaryImage Image;
  Image.Arch = Big ? Arch::MIPS32 : Arch::MIPS32EL;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = AddOne;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Big ? std::begin(BigCode) : std::begin(Code),
                     Big ? std::end(BigCode) : std::end(Code));
  fasttest::mapBytes(Image, ".got", 0x402000,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     Big ? std::begin(BigTable) : std::begin(Table),
                     Big ? std::end(BigTable) : std::end(Table));
  return Image;
}

std::string decompile(bool Big = false) {
  return fasttest::decompile(fixtureImage(Big), {{AddOne, "add_one"},
                                                 {Keeps, "keeps"},
                                                 {Slot, "slot"},
                                                 {Through, "through"},
                                                 {Links, "links"},
                                                 {Loads, "loads"}});
}

// The 64-bit image's code, at 0x401000, of the n64 convention: each
// function makes gp, 0x417ff0, from its own address in t9, and goes through
// a table of offsets from gp at a page the global offset table's third
// entry gives, as GCC writes a switch:
//
//   f_arg:   lui at, 1; daddu at, at, t9; daddiu gp, at, 0x6ff0;
//            sltiu at, a0, 3; beqz at, 9f; nop; dext at, a0, 0, 32;
//            dsll at, at, 3; ld v1, -0x7fe0(gp); daddu at, at, v1;
//            ld at, 0x100(at); daddu at, gp, at; jr at; nop;
//            jr ra; daddiu v0, zero, 10 (and 20, 30); 9: jr ra; move v0, zero
//   f_add:   the same with addiu a0, a0, -4 first, and its table at 0x118
//   f_byte:  the same with lbu at, 0(a0); andi v1, at, 0x3f; sll at, v1, 0;
//            sltiu at, at, 3 for the guard, dsll at, v1, 3 for the index,
//            and its table at 0x130
//   f_wide:  addiu v0, a0, -4; jr ra; dext v0, v0, 0, 32
//
// and at 0x410000 the global offset table, at 0x420000 the tables.
constexpr uint8_t Code64[] = {
    0x01, 0x00, 0x01, 0x3c, 0x2d, 0x08, 0x39, 0x00, 0xf0, 0x6f, 0x3c, 0x64,
    0x03, 0x00, 0x81, 0x2c, 0x0f, 0x00, 0x20, 0x10, 0x00, 0x00, 0x00, 0x00,
    0x03, 0xf8, 0x81, 0x7c, 0xf8, 0x08, 0x01, 0x00, 0x20, 0x80, 0x83, 0xdf,
    0x2d, 0x08, 0x23, 0x00, 0x00, 0x01, 0x21, 0xdc, 0x2d, 0x08, 0x81, 0x03,
    0x08, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0xe0, 0x03,
    0x0a, 0x00, 0x02, 0x64, 0x08, 0x00, 0xe0, 0x03, 0x14, 0x00, 0x02, 0x64,
    0x08, 0x00, 0xe0, 0x03, 0x1e, 0x00, 0x02, 0x64, 0x08, 0x00, 0xe0, 0x03,
    0x25, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x01, 0x3c, 0x2d, 0x08, 0x39, 0x00, 0x90, 0x6f, 0x3c, 0x64,
    0xfc, 0xff, 0x84, 0x24, 0x03, 0x00, 0x81, 0x2c, 0x0f, 0x00, 0x20, 0x10,
    0x00, 0x00, 0x00, 0x00, 0x03, 0xf8, 0x81, 0x7c, 0xf8, 0x08, 0x01, 0x00,
    0x20, 0x80, 0x83, 0xdf, 0x2d, 0x08, 0x23, 0x00, 0x18, 0x01, 0x21, 0xdc,
    0x2d, 0x08, 0x81, 0x03, 0x08, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x08, 0x00, 0xe0, 0x03, 0x0a, 0x00, 0x02, 0x64, 0x08, 0x00, 0xe0, 0x03,
    0x14, 0x00, 0x02, 0x64, 0x08, 0x00, 0xe0, 0x03, 0x1e, 0x00, 0x02, 0x64,
    0x08, 0x00, 0xe0, 0x03, 0x25, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x01, 0x3c, 0x2d, 0x08, 0x39, 0x00, 0x30, 0x6f, 0x3c, 0x64,
    0x00, 0x00, 0x81, 0x90, 0x3f, 0x00, 0x23, 0x30, 0x00, 0x08, 0x03, 0x00,
    0x03, 0x00, 0x21, 0x2c, 0x0e, 0x00, 0x20, 0x10, 0x00, 0x00, 0x00, 0x00,
    0xf8, 0x08, 0x03, 0x00, 0x20, 0x80, 0x83, 0xdf, 0x2d, 0x08, 0x23, 0x00,
    0x30, 0x01, 0x21, 0xdc, 0x2d, 0x08, 0x81, 0x03, 0x08, 0x00, 0x20, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0xe0, 0x03, 0x0a, 0x00, 0x02, 0x64,
    0x08, 0x00, 0xe0, 0x03, 0x14, 0x00, 0x02, 0x64, 0x08, 0x00, 0xe0, 0x03,
    0x1e, 0x00, 0x02, 0x64, 0x08, 0x00, 0xe0, 0x03, 0x25, 0x10, 0x00, 0x00,
    0xfc, 0xff, 0x82, 0x24, 0x08, 0x00, 0xe0, 0x03, 0x03, 0xf8, 0x42, 0x7c,
};
constexpr uint8_t Got64[] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x42, 0x00, 0x00, 0x00, 0x00, 0x00,
};
constexpr uint8_t Tables64[] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x48, 0x90, 0xfe, 0xff, 0xff, 0xff, 0xff, 0xff,
    0x50, 0x90, 0xfe, 0xff, 0xff, 0xff, 0xff, 0xff, 0x58, 0x90, 0xfe, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xac, 0x90, 0xfe, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xb4, 0x90, 0xfe, 0xff, 0xff, 0xff, 0xff, 0xff, 0xbc, 0x90, 0xfe, 0xff,
    0xff, 0xff, 0xff, 0xff, 0x10, 0x91, 0xfe, 0xff, 0xff, 0xff, 0xff, 0xff,
    0x18, 0x91, 0xfe, 0xff, 0xff, 0xff, 0xff, 0xff, 0x20, 0x91, 0xfe, 0xff,
    0xff, 0xff, 0xff, 0xff,
};

constexpr va_t SwitchArgument = 0x401000, SwitchAdded = 0x401060,
               SwitchByte = 0x4010c0, WordWidened = 0x401120;

std::string decompile64() {
  BinaryImage Image;
  Image.Arch = Arch::MIPS64EL;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = SwitchArgument;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code64), std::end(Code64));
  fasttest::mapBytes(Image, ".got", 0x410000,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Got64), std::end(Got64));
  fasttest::mapBytes(Image, ".rodata", 0x420000, SegmentFlags::Readable,
                     std::begin(Tables64), std::end(Tables64));
  return fasttest::decompile(Image, {{SwitchArgument, "f_arg"},
                                     {SwitchAdded, "f_add"},
                                     {SwitchByte, "f_byte"},
                                     {WordWidened, "f_wide"}});
}

// The instruction after a return or a call runs before the transfer does.
// o32 FPXX code at 0x401000, little-endian, of an image whose floating ABI
// is FPXX and leaves the odd single-precision registers alone:
//
//   twice: ldc1 $f0, 0($a0); add.d $f0, $f0, $f0; jr $ra; nop
//   odd:   lwc1 $f1, 0($a0); mfc1 $v0, $f1; jr $ra; nop
constexpr uint8_t FPXXCode[] = {
    0x00, 0x00, 0x80, 0xd4, 0x00, 0x00, 0x20, 0x46, 0x08, 0x00, 0xe0,
    0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x81, 0xc4, 0x00, 0x08,
    0x02, 0x44, 0x08, 0x00, 0xe0, 0x03, 0x00, 0x00, 0x00, 0x00,
};

std::string decompileFPXX(std::optional<uint8_t> FloatingABI,
                          bool OddSingles = false) {
  BinaryImage Image;
  Image.Arch = Arch::MIPS32EL;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  Image.MIPS.emplace();
  Image.MIPS->HasABIFlags = true;
  Image.MIPS->FPABI = FloatingABI;
  Image.MIPS->OddSingleRegisters = OddSingles;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(FPXXCode), std::end(FPXXCode));
  return fasttest::decompile(Image, {{0x401000, "twice"}, {0x401010, "odd"}});
}

// N64 passes the arguments past its eight positions in words of eight
// bytes from the stack pointer: a function takes the words it reads, and a
// call passes them.
TEST(FastMIPS, AnN64FunctionTakesTheStackWordsItReads) {
  constexpr uint32_t Words[] = {
      0xdfa20000, // 0x401000 takes: ld $v0, 0($sp)
      0x03e00008, //   jr $ra
      0x0044102d, //   daddu $v0, $v0, $a0
      0x00000000, //   nop
      0x67bdffe0, // 0x401010 calls: daddiu $sp, $sp, -32
      0xffbf0018, //   sd $ra, 24($sp)
      0x240c0007, //   li $t0, 7
      0xffac0000, //   sd $t0, 0($sp)
      0x24040001, //   li $a0, 1
      0x0c100400, //   jal takes
      0x00000000, //   nop
      0xdfbf0018, //   ld $ra, 24($sp)
      0x03e00008, //   jr $ra
      0x67bd0020, //   daddiu $sp, $sp, 32
  };
  std::vector<uint8_t> Code;
  for (uint32_t Word : Words)
    for (unsigned K = 0; K < 4; ++K)
      Code.push_back(static_cast<uint8_t>(Word >> (8 * K)));
  BinaryImage Image;
  Image.Arch = Arch::MIPS64EL;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Code.data(), Code.data() + Code.size());
  const std::string Out =
      fasttest::decompile(Image, {{0x401000, "takes"}, {0x401010, "calls"}});
  EXPECT_NE(Out.find("takes(uint64_t a0, uint64_t stack_0)"), std::string::npos)
      << Out;
  const std::string Calls = functionText(Out, "calls");
  EXPECT_NE(Calls.find("takes(1, 7)"), std::string::npos) << Out;
  EXPECT_FALSE(fasttest::namesFrameSlot(Calls)) << Out;
}

// O32 passes the arguments past a0 to a3 in words from 16 bytes above the
// stack pointer, an argument of two words from an even one: a function
// takes the words it reads, and a call passes them, the last stored in the
// call's delay slot.
TEST(FastMIPS, AFunctionTakesTheStackWordsItReadsPastTheHomeArea) {
  constexpr uint32_t Words[] = {
      0x8fa20010, // 0x401000 takes: lw $v0, 16($sp)
      0x8fa30018, //   lw $v1, 24($sp)
      0x03e00008, //   jr $ra
      0x00431021, //   addu $v0, $v0, $v1
      0x27bdffd8, // 0x401010 calls: addiu $sp, $sp, -40
      0xafbf0024, //   sw $ra, 36($sp)
      0x24080005, //   li $t0, 5
      0xafa80010, //   sw $t0, 16($sp)
      0x24080007, //   li $t0, 7
      0x0c100400, //   jal takes
      0xafa80018, //   sw $t0, 24($sp)
      0x8fbf0024, //   lw $ra, 36($sp)
      0x03e00008, //   jr $ra
      0x27bd0028, //   addiu $sp, $sp, 40
  };
  std::vector<uint8_t> Code;
  for (uint32_t Word : Words)
    for (unsigned K = 0; K < 4; ++K)
      Code.push_back(static_cast<uint8_t>(Word >> (8 * K)));
  BinaryImage Image;
  Image.Arch = Arch::MIPS32EL;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Code.data(), Code.data() + Code.size());
  const std::string Out =
      fasttest::decompile(Image, {{0x401000, "takes"}, {0x401010, "calls"}});
  EXPECT_NE(Out.find("takes(uint32_t stack_10, uint32_t stack_18)"),
            std::string::npos)
      << Out;
  const std::string Calls = functionText(Out, "calls");
  EXPECT_NE(Calls.find("takes(5, /* stack_18 */ 7)"), std::string::npos) << Out;
  EXPECT_FALSE(fasttest::namesFrameSlot(Calls)) << Out;
}

TEST(FastMIPS, RunsTheInstructionAfterATransferBeforeIt) {
  const std::string Text = decompile();
  const std::string Callee = functionText(Text, "add_one");
  EXPECT_NE(Callee.find("add_one(uint32_t a0)"), std::string::npos) << Callee;
  EXPECT_NE(Callee.find("return a0 + 1;"), std::string::npos) << Callee;
  const std::string Caller = functionText(Text, "slot");
  EXPECT_NE(Caller.find("add_one(a0 + 5)"), std::string::npos) << Caller;
}

// v0 and v1 are registers here: the text's own variables are named with
// another letter.
TEST(FastMIPS, NamesItsOwnVariablesApartFromTheResultRegisters) {
  const std::string Function = functionText(decompile(), "keeps");
  EXPECT_NE(Function.find("keeps(uint32_t a0, uint32_t a1)"), std::string::npos)
      << Function;
  // A call the return reads is written in it, and needs no name.
  EXPECT_NE(Function.find("return add_one(a0) + a1;"), std::string::npos)
      << Function;
  for (const char *Absent : {"ra", "local_", "var_", "v1 ="})
    EXPECT_EQ(Function.find(Absent), std::string::npos) << Function;
}

// The function makes gp from the address it is called with, in t9, and
// reads where it goes from the global offset table: a slot no import is
// bound to holds the address the file gives it.
TEST(FastMIPS, ReadsAnAddressFromTheGlobalOffsetTable) {
  const std::string Function = functionText(decompile(), "through");
  EXPECT_NE(Function.find("return add_one(a0); // jumps there"),
            std::string::npos)
      << Function;
}

// A call that links under a condition is a call under a test; one whose
// condition is written with constants is a plain call.
TEST(FastMIPS, ReadsACallThatLinksUnderACondition) {
  const std::string Function = functionText(decompile(), "links");
  const size_t Test = Function.find("if ((int32_t)a0 >= 0) {");
  const size_t First = Function.find("add_one(", Test);
  const size_t End = Function.find("}", Test);
  const size_t Second = Function.find("add_one(", End);
  ASSERT_NE(Test, std::string::npos) << Function;
  ASSERT_NE(First, std::string::npos) << Function;
  ASSERT_NE(Second, std::string::npos) << Function;
  EXPECT_LT(First, End) << Function;
  EXPECT_EQ(Function.find("if (", End), std::string::npos) << Function;
}

// Every memory access traps on an address that is not aligned: the text
// leaves the checks out and says so once.
TEST(FastMIPS, LeavesOutTheAlignmentTrapsAndSaysSo) {
  const std::string Text = decompile();
  EXPECT_NE(Text.find("// The trap of a memory access whose address is not "
                      "aligned is left out"),
            std::string::npos)
      << Text;
  const std::string Function = functionText(Text, "loads");
  EXPECT_NE(Function.find("return *(uint32_t *)(a0 + 4);"), std::string::npos)
      << Function;
  EXPECT_EQ(Text.find("__neverd_require_aligned"), std::string::npos) << Text;
}

constexpr Arch ClassicProfiles[] = {Arch::MIPS32,    Arch::MIPS32EL,
                                    Arch::MIPS64,    Arch::MIPS64EL,
                                    Arch::MIPS64N32, Arch::MIPS64N32EL};

BinaryImage classicImage(Arch A, llvm::ArrayRef<uint32_t> Words) {
  std::vector<uint8_t> Code;
  for (uint32_t Word : Words)
    for (unsigned K = 0; K < 4; ++K)
      Code.push_back(uint8_t(Word >> (8 * (archLittleEndian(A) ? K : 3 - K))));
  BinaryImage Image;
  Image.Arch = A;
  Image.Bits = isMIPS64(A) && !isMIPSN32(A) ? Bitness::Bits64 : Bitness::Bits32;
  if (isMIPSN32(A)) {
    Image.MIPS.emplace();
    Image.MIPS->ABI = MIPSABI::N32;
  }
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", Image.Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Code.data(), Code.data() + Code.size());
  return Image;
}

std::string classicBody(Arch A, llvm::ArrayRef<uint32_t> Words) {
  auto Image = classicImage(A, Words);
  const auto Text = fasttest::decompile(Image, {{Image.Entry, "checked"}});
  return functionText(Text, "checked");
}

TEST(FastMIPS, PlacesTheOffsetAndOriginOfLargeFileSeek) {
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL}) {
    SCOPED_TRACE(getArchName(A));
    const auto Read = [&](const char *Name) {
      auto Image = classicImage(
          A, {0x27bdffe0, 0xafbf001c, // frame and saved link
              0x3c190040, 0x8f392010, // load t9 from the import slot
              0x24040005, 0x24050008, // descriptor and padding
              0x24060007, 0x24070009, // two words of the offset
              0x24080002, 0xafa80010, // origin at sp+16
              0x0320f809, 0,          // jalr t9; nop
              0x00431026, 0x8fbf001c, // xor v0,v0,v1; restore link
              0x03e00008, 0x27bd0020});
      Image.LoadsAtLinkAddress = true;
      const uint8_t Slots[32] = {};
      fasttest::mapBytes(Image, ".got", 0x402000,
                         SegmentFlags::Readable | SegmentFlags::Writable,
                         std::begin(Slots), std::end(Slots));
      fasttest::bindImport(Image, Name, 0x402010);
      return fasttest::decompile(Image, {{Image.Entry, "seeks"}});
    };
    const std::string Seek = Read("lseek64");
    EXPECT_NE(Seek.find("lseek64(5, "), std::string::npos) << Seek;
    EXPECT_NE(Seek.find(archLittleEndian(A)
                            ? "(uint64_t)(uint32_t)(9) << 32 | (uint32_t)(7)"
                            : "(uint64_t)(uint32_t)(7) << 32 | (uint32_t)(9)"),
              std::string::npos)
        << Seek;
    EXPECT_NE(Seek.find(", 2);"), std::string::npos) << Seek;
    EXPECT_EQ(Seek.find(", 8,"), std::string::npos) << Seek;
    const std::string Other = Read("other");
    EXPECT_NE(Other.find("other(5, 8, 7, 9"), std::string::npos) << Other;
  }
}

TEST(FastMIPS, N32UsesSignedPointersForLinkedImportsAndTheFrame) {
  for (Arch A : {Arch::MIPS64N32, Arch::MIPS64N32EL}) {
    SCOPED_TRACE(getArchName(A));
    const auto Read = [&](uint32_t Load, uint32_t Base, bool High = false) {
      const uint32_t Page = High ? 0x80402000 : 0x402000;
      auto Image = classicImage(
          A, {0x27bdfff0, 0xffbf0008, 0xffbc0000, // frame, save ra and gp
              High ? 0x3c018001u : 0x3c010001u, Base, 0x243c9000, 0x24040005,
              0x24050007,                   // fd and offset in full registers
              Load, 0x0320f809, 0x24060002, // jalr t9; set origin
              0xdfbc0000, 0xdfbf0008, 0x03e00008, 0x27bd0010});
      const uint8_t Slots[32] = {};
      fasttest::mapBytes(Image, ".got", Page,
                         SegmentFlags::Readable | SegmentFlags::Writable,
                         std::begin(Slots), std::end(Slots));
      fasttest::bindImport(Image, "lseek64", Page + 16);
      fasttest::bindImport(Image, "other", (Page ^ 0x80000000) + 16);
      return fasttest::decompile(Image, {{Image.Entry, "seeks"}});
    };
    constexpr uint32_t AddEntry = 0x00390821;      // addu at,at,t9
    const auto Exact = Read(0x8f998010, AddEntry); // lw t9,-32752(gp)
    EXPECT_NE(Exact.find("lseek64(5, 7, 2)"), std::string::npos) << Exact;
    EXPECT_EQ(Exact.find("stack_"), std::string::npos) << Exact;
    EXPECT_EQ(Exact.find(" = ra;"), std::string::npos) << Exact;
    const auto High = Read(0x8f998010, AddEntry, true);
    EXPECT_NE(High.find("lseek64(5, 7, 2)"), std::string::npos) << High;
    EXPECT_EQ(High.find("other("), std::string::npos) << High;
    for (const uint32_t Load :
         {0x9f998010u, 0xdf998010u, 0x8f998014u}) { // lwu, ld, other slot
      const auto Other = Read(Load, AddEntry);
      EXPECT_EQ(Other.find("lseek64("), std::string::npos) << Other;
    }
    const auto Unknown = Read(0x8f998010, 0x00240821); // addu at,at,a0
    EXPECT_EQ(Unknown.find("lseek64("), std::string::npos) << Unknown;
  }
}

TEST(FastMIPS, NamesOnlyTheImportObservedOnAllEdgesBeforeTheCall) {
  enum class Path {
    Before,
    Delay,
    Join,
    Mixed,
    Missing,
    Replaced,
    Changed,
    EdgeStore,
    JoinStore,
    NewT9,
    InCall
  };
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64N32,
                 Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    SCOPED_TRACE(getArchName(A));
    const bool Wide = isMIPS64(A);
    const bool Word = !isMIPSN64(A);
    const uint32_t Load = Word ? 0x8f998010 : 0xdf998010;
    const uint32_t Store = Word ? 0xaf878010 : 0xff878010;
    for (Path P :
         {Path::Before, Path::Delay, Path::Join, Path::Mixed, Path::Missing,
          Path::Replaced, Path::Changed, Path::EdgeStore, Path::JoinStore,
          Path::NewT9, Path::InCall}) {
      SCOPED_TRACE(int(P));
      std::vector<uint32_t> Code{Word ? 0x27bdffe0u : 0x67bdffe0u,
                                 Wide ? 0xffbf0018u : 0xafbf0018u,
                                 Wide ? 0xffbc0010u : 0u, // save ra and gp
                                 0x3c010001,
                                 Word ? 0x00390821u : 0x0039082du,
                                 Word ? 0x243c9000u
                                      : 0x643c9000u, // gp = t9 + 0x9000
                                 0x24040005,
                                 0x24050007,
                                 0x24060002};
      const bool Split = P == Path::Join || P == Path::Mixed ||
                         P == Path::Missing || P == Path::EdgeStore ||
                         P == Path::JoinStore || P == Path::NewT9;
      if (Split) {
        const uint32_t Other = P == Path::Missing ? 0u
                               : P == Path::Mixed ? Load + 8
                                                  : Load;
        Code.insert(Code.end(), {0x10e00004, 0, Load, 0x10000002,
                                 P == Path::EdgeStore ? Store : 0u, Other});
        if (P == Path::JoinStore)
          Code.push_back(Store);
      } else if (P == Path::InCall) {
        Code.push_back(Load);
      } else {
        Code.insert(Code.end(), {P == Path::Before ? Load : 0u, 0x10e00004,
                                 P == Path::Before ? 0u : Load, // beqz a3,skip
                                 P == Path::Replaced  ? 0x00e0c825u
                                 : P == Path::Changed ? Store
                                                      : 0u});
      }
      // A write in the call's delay slot happens after the target snapshot.
      const uint32_t Delay = P == Path::InCall  ? Store
                             : P == Path::NewT9 ? 0x00e0c825u
                                                : 0u;
      Code.insert(Code.end(), {0x0320f809, Delay, Wide ? 0xdfbc0010u : 0u,
                               Wide ? 0xdfbf0018u : 0x8fbf0018u, 0x03e00008,
                               Word ? 0x27bd0020u : 0x67bd0020u});
      auto Image = classicImage(A, Code);
      const uint8_t Slots[32] = {};
      fasttest::mapBytes(Image, ".got", 0x402000,
                         SegmentFlags::Readable | SegmentFlags::Writable,
                         std::begin(Slots), std::end(Slots));
      fasttest::bindImport(Image, "lseek", 0x402010);
      fasttest::bindImport(Image, "other", 0x402018);
      const auto Text =
          fasttest::decompile(Image, {{Image.Entry, "seek_on_edge"}});
      EXPECT_NE(Text.find("seek_on_edge("), std::string::npos) << Text;
      const bool Named = P == Path::Before || P == Path::Delay ||
                         P == Path::Join || P == Path::NewT9;
      EXPECT_EQ(Text.find("lseek(") != std::string::npos, Named) << Text;
      EXPECT_EQ(Text.find("other("), std::string::npos) << Text;
      if (P == Path::InCall) {
        const auto Write = Text.find("&__imp_lseek = ");
        const auto Indirect = Text.find("return (*");
        EXPECT_LT(Text.find(Word && Wide ? "&__imp_lseek;" : "&lseek;"), Write)
            << Text;
        EXPECT_LT(Write, Indirect) << Text;
        EXPECT_NE(Indirect, std::string::npos) << Text;
      }
    }
  }
}

TEST(FastMIPS, VoidImportLeavesNoResultToForward) {
  enum class Edit {
    None,
    Caller,
    Slot,
    Constant,
    SeparateAddress,
    Observe,
    Definition,
    High,
    OtherHigh
  };
  for (Arch A : ClassicProfiles) {
    SCOPED_TRACE(getArchName(A));
    const bool Wide = isMIPS64(A);
    const bool Word = !isMIPSN64(A);
    const auto Read = [&](const char *Name, bool Conditional, bool Set,
                          Edit Change = Edit::None) {
      std::vector<uint32_t> Code{Word ? 0x27bdffe0u : 0x67bdffe0u,
                                 Wide ? 0xffbf0018u : 0xafbf0018u,
                                 Wide ? 0xffbc0010u : 0u};
      if (Change == Edit::High || Change == Edit::OtherHigh) {
        // The high half of the displacement, before adding t9, stands
        // alone in the delay slot. Only the call path finishes gp.
        Code.insert(Code.end(),
                    {0x10800006, 0x3c020001, Word ? 0x00591021u : 0x0059102du,
                     Word ? 0x245c9000u : 0x645c9000u});
      } else if (Change == Edit::Constant || Change == Edit::SeparateAddress) {
        // A separate register carries the address used by the call. The
        // value left in v0 is never read for the global pointer.
        Code.insert(Code.end(),
                    {0x3c080001, Word ? 0x01194021u : 0x0119402du, 0x10800005,
                     Change == Edit::Constant ? 0x24020007u : 0x01001025u,
                     Word ? 0x251c9000u : 0x651c9000u});
      } else {
        Code.insert(Code.end(),
                    {0x3c020001, Conditional ? 0x10800005u : 0u,
                     Word ? 0x00591021u : 0x0059102du,   // v0 on both paths
                     Word ? 0x245c9000u : 0x645c9000u}); // gp = t9 + 0x9000
      }
      Code.insert(Code.end(),
                  {Word ? 0x8f998010u : 0xdf998010u, 0x0320f809, 0, // jalr t9
                   Wide ? 0xdfbc0010u : 0u, Wide ? 0xdfbf0018u : 0x8fbf0018u,
                   Set ? 0x24020007u : 0u, 0x03e00008,
                   Word ? 0x27bd0020u : 0x67bd0020u});
      const size_t Size = Code.size() * sizeof(uint32_t);
      if (Change == Edit::Definition)
        Code.insert(Code.end(),
                    {0x03e00008, 0x24020002}); // local free returns two
      if (Change == Edit::Observe)
        Code.insert(Code.end(), {Word ? 0x27bdffe0u : 0x67bdffe0u,
                                 Wide ? 0xffbf0018u : 0xafbf0018u, 0x0c100400,
                                 0, // jal release
                                 Wide ? 0xdfbf0018u : 0x8fbf0018u,
                                 0x24420001, // use v0
                                 0x03e00008, Word ? 0x27bd0020u : 0x67bd0020u});
      auto Image = classicImage(A, Code);
      const va_t Entry = Image.Entry;
      Image.Entry = 0;
      const uint8_t Slots[32] = {};
      fasttest::mapBytes(Image, ".got", 0x402000,
                         SegmentFlags::Readable | SegmentFlags::Writable,
                         std::begin(Slots), std::end(Slots));
      fasttest::bindImport(Image, Name, 0x402010);
      if (Change == Edit::Slot)
        Image.BytePatchRanges.emplace_back(0x402010 + (Word ? 3 : 7), 1);
      if (Change == Edit::Caller)
        Image.BytePatchRanges.emplace_back(Entry + 4, 1);
      if (Change == Edit::High || Change == Edit::OtherHigh) {
        if (!Image.MIPS)
          Image.MIPS.emplace();
        Image.MIPS->PICGP = Change == Edit::High ? 0x40a000 : 0x41a000;
      }
      std::vector<std::pair<va_t, std::string>> Functions{{Entry, "release"}};
      if (Change == Edit::Definition)
        Functions.emplace_back(Entry + Size, "free");
      if (Change == Edit::Observe)
        Functions.emplace_back(Entry + Size, "observer");
      return fasttest::decompile(Image, Functions);
    };
    for (bool Conditional : {false, true}) {
      SCOPED_TRACE(Conditional);
      const auto Text = Read("free", Conditional, false);
      EXPECT_NE(Text.find("void release("), std::string::npos) << Text;
      EXPECT_NE(Text.find("free(a0);"), std::string::npos) << Text;
      EXPECT_EQ(Text.find("return free("), std::string::npos) << Text;
      EXPECT_EQ(Text.find("= free("), std::string::npos) << Text;
      const auto Value = Read("free", Conditional, true);
      EXPECT_NE(Value.find("return 7;"), std::string::npos) << Value;
    }
    for (const char *Name : {"strlen", "free_other"}) {
      const auto Value = Read(Name, false, false);
      EXPECT_NE(Value.find(std::string("return ") + Name + "("),
                std::string::npos)
          << Value;
    }
    const auto High = Read("free", true, false, Edit::High);
    EXPECT_NE(High.find("void release("), std::string::npos) << High;
    for (Edit Change :
         {Edit::Caller, Edit::Slot, Edit::Constant, Edit::SeparateAddress,
          Edit::Observe, Edit::Definition, Edit::OtherHigh}) {
      SCOPED_TRACE(int(Change));
      const auto Text = Read("free", true, false, Change);
      EXPECT_NE(Text.find(" release("), std::string::npos) << Text;
      EXPECT_EQ(Text.find("void release("), std::string::npos) << Text;
    }
  }
}

TEST(FastMIPS, VoidImportAfterALocalCallNeedsTheSavedBase) {
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL}) {
    SCOPED_TRACE(getArchName(A));
    const auto Read = [&](uint32_t Leaf) {
      auto Image = classicImage(
          A, {0x27bdffe0, 0xafbf001c, 0xafb00018, 0x00808025, // s0 = a0
              0x3c1c0040, 0xafbc0010,             // save gp at sp+16
              0x0411000d, 0,                      // bal leaf
              0x12000005, 0x8fbc0010,             // beqz s0,restore
              0x8f992010, 0x0320f809, 0x8e040000, // free(*s0)
              0x8fbc0010, 0x8fbf001c, 0x02002025, 0x8f992010,
              0x8fb00018, 0x03200008, 0x27bd0020, // tail free
              0x03e00008, Leaf});
      Image.Entry = 0;
      Image.LoadsAtLinkAddress = true;
      const uint8_t Slots[32] = {};
      fasttest::mapBytes(Image, ".got", 0x402000,
                         SegmentFlags::Readable | SegmentFlags::Writable,
                         std::begin(Slots), std::end(Slots));
      fasttest::bindImport(Image, "free", 0x402010);
      return functionText(fasttest::decompile(Image, {{0x401000, "release"},
                                                      {0x401050, "leaf"}}),
                          "release");
    };
    const auto Text = Read(0x24020001); // leaf returns one
    EXPECT_NE(Text.find("void release("), std::string::npos) << Text;
    EXPECT_NE(Text.find("free(s0);"), std::string::npos) << Text;
    EXPECT_EQ(Text.find("return free("), std::string::npos) << Text;
    const auto Fifth = Read(0x8fa20010); // leaf takes the word at sp+16
    EXPECT_NE(Fifth.find(" release("), std::string::npos) << Fifth;
    EXPECT_EQ(Fifth.find("free(s0);"), std::string::npos) << Fifth;
  }
}

TEST(FastMIPS, KeepsANonReturningImportAcrossADisjointDelayStore) {
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64N32,
                 Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    SCOPED_TRACE(getArchName(A));
    const bool Word = !isMIPSN64(A);
    const uint32_t Bytes = Word ? 4 : 8;
    // The slot starts at gp - 0x7ff0. Check both adjacent stores and
    // stores to the first and last byte. An unknown address may alias it.
    const uint32_t Byte = 0xa3878010;    // sb a3,-0x7ff0(gp)
    const uint32_t Before = 0xaf87800c;  // sw a3,-0x7ff4(gp)
    const uint32_t Unknown = 0xac870000; // sw a3,0(a0)
    for (uint32_t Store :
         {Before, Byte + Bytes, Byte, Byte + Bytes - 1, Unknown}) {
      SCOPED_TRACE(Store);
      auto Image =
          classicImage(A, {0x3c010001, Word ? 0x00390821u : 0x0039082du,
                           Word ? 0x243c9000u : 0x643c9000u,
                           Word ? 0x8f998010u : 0xdf998010u, 0x24050001,
                           0x0320f809, Store, 0x03e00008, 0x2402000b});
      const uint8_t Slots[32] = {};
      fasttest::mapBytes(Image, ".got", 0x402000,
                         SegmentFlags::Readable | SegmentFlags::Writable,
                         std::begin(Slots), std::end(Slots));
      fasttest::bindImport(Image, "__longjmp_chk", 0x402010);
      const auto Text =
          fasttest::decompile(Image, {{Image.Entry, "jump_after_store"}});
      ASSERT_NE(Text.find("jump_after_store("), std::string::npos) << Text;
      const bool Disjoint = Store == Before || Store == Byte + Bytes;
      EXPECT_EQ(Text.find("__longjmp_chk(") != std::string::npos, Disjoint)
          << Text;
      EXPECT_EQ(Text.find("does not return") != std::string::npos, Disjoint)
          << Text;
      // A separate entry right after the delay slot was never part of
      // this walk. Proving the target changes only the call's exit.
      const auto Split =
          fasttest::decompile(Image, {{Image.Entry, "jump_after_store"},
                                      {Image.Entry + 28, "next"}});
      const auto First = functionText(Split, "jump_after_store");
      EXPECT_EQ(First.find("does not return") != std::string::npos, Disjoint)
          << Split;
      EXPECT_EQ(First.find("goto next") == std::string::npos, Disjoint)
          << Split;
      EXPECT_NE(functionText(Split, "next").find("return 0xb;"),
                std::string::npos)
          << Split;
    }
  }
}

TEST(FastMIPS, PairedMultiplyRegisterWritesReplaceAllIncomingBits) {
  for (Arch A : ClassicProfiles) {
    SCOPED_TRACE(getArchName(A));
    // MTHI a2 and MTLO a3 supply the entire accumulator. Neither its old
    // contents nor the history of its last producer can reach this MSUB.
    for (uint32_t Read : {0x00001010, 0x00001012}) {
      const auto Text = classicBody(
          A, {0x00c00011, 0x00e00013, 0x70850004, Read, 0x03e00008, 0});
      ASSERT_NE(Text.find("return "), std::string::npos) << Text;
      EXPECT_NE(Text.find("a3"), std::string::npos) << Text;
      EXPECT_EQ(Text.find("unknown_mips_register"), std::string::npos) << Text;
      EXPECT_EQ(Text.find("accumulator_after_write"), std::string::npos)
          << Text;
    }
    // MTHI alone cannot establish whether the old LO is usable.
    const auto Partial =
        classicBody(A, {0x00c00011, 0x00001012, 0x03e00008, 0});
    EXPECT_NE(Partial.find("accumulator_after_write"), std::string::npos)
        << Partial;
    // An unread MULT product makes the companion unpredictable.
    const auto Pending =
        classicBody(A, {0x00850018, 0x00c00011, 0x00001012, 0x03e00008, 0});
    EXPECT_NE(Pending.find("accumulator_after_write"), std::string::npos)
        << Pending;
  }
}

TEST(FastMIPS, ShowsTheTrapBeforeTheEffectOnTheContinuingPath) {
  for (Arch A : ClassicProfiles) {
    SCOPED_TRACE(getArchName(A));
    const uint32_t Words[] = {
        0x00a001f4, // teq a1,zero,7
        0xacc40000, // sw a0,0(a2)
        0x03e00008, // jr ra
        0x24020007, // addiu v0,zero,7
    };
    const auto Body = classicBody(A, Words);
    const auto Trap = Body.find("if (a1 == 0) __builtin_trap();");
    const auto Store = Body.find("a2 = a0;");
    EXPECT_LT(Trap, Store) << Body;
    EXPECT_LT(Store, Body.find("return 7;")) << Body;
    EXPECT_EQ(Body.find("mips_trap_if"), std::string::npos) << Body;
  }
}

TEST(FastMIPS, ReadsOnlyDivisionsCheckedOnTheirOwnDivisor) {
  for (Arch A : ClassicProfiles)
    for (bool Unsigned : {false, true})
      for (bool Remainder : {false, true})
        for (bool Early : {false, true}) {
          SCOPED_TRACE(testing::Message()
                       << getArchName(A) << Unsigned << Remainder << Early);
          const auto Divide = Unsigned ? 0x0085001bu : 0x0085001au;
          const auto Read = Remainder ? 0x00001010u : 0x00001012u;
          std::vector<uint32_t> Words{Divide, 0x00a001f4, 0x03e00008, Read};
          if (Early)
            std::swap(Words[0], Words[1]);
          const auto Body = classicBody(A, Words);
          EXPECT_EQ(Body.find("mips_div"), std::string::npos) << Body;
          const auto At = Body.find(Remainder ? " % " : " / ");
          EXPECT_NE(At, std::string::npos) << Body;
          EXPECT_LT(Body.find("__builtin_trap()"), At) << Body;
          EXPECT_EQ(Body.find(Remainder ? " / " : " % "), std::string::npos)
              << Body;
          Words[Early ? 0 : 1] = 0x008001f4; // teq a0,zero,7
          const auto Other = classicBody(A, Words);
          EXPECT_NE(Other.find("mips_div"), std::string::npos) << Other;
          Words[Early ? 0 : 1] = 0x00a001f4;
          Words.insert(Words.begin() + 1, 0x38a50001); // xori a1,a1,1
          const auto Changed = classicBody(A, Words);
          EXPECT_NE(Changed.find("mips_div"), std::string::npos) << Changed;
        }
}

TEST(FastMIPS, KeepsSignedOverflowDefinedWhenBothHalvesAreRead) {
  for (Arch A : ClassicProfiles) {
    SCOPED_TRACE(getArchName(A));
    const auto Body = classicBody(A, {
                                         0x0085001a, // div zero,a0,a1
                                         0x00a001f4, // teq a1,zero,7
                                         0x00001010, // mfhi v0
                                         0xacc20000, // sw v0,0(a2)
                                         0x03e00008, // jr ra
                                         0x00001012, // mflo v0
                                     });
    const auto Trap = Body.find("__builtin_trap()");
    const auto Guard = Body.find("? 1 :");
    EXPECT_LT(Trap, Guard) << Body;
    EXPECT_LT(Guard, Body.find(" % ")) << Body;
    EXPECT_LT(Guard, Body.find(" / ")) << Body;
    EXPECT_NE(Body.find(" % "), std::string::npos) << Body;
    EXPECT_NE(Body.find(" / "), std::string::npos) << Body;
    EXPECT_EQ(Body.find("mips_div"), std::string::npos) << Body;
  }
}

// Big-endian code reads the same: the instruction words and the table's
// addresses are read in the image's byte order.
TEST(FastMIPS, ReadsBigEndianCode) {
  const std::string Text = decompile(/*Big=*/true);
  const std::string Callee = functionText(Text, "add_one");
  EXPECT_NE(Callee.find("return a0 + 1;"), std::string::npos) << Callee;
  const std::string Function = functionText(Text, "through");
  EXPECT_NE(Function.find("return add_one(a0); // jumps there"),
            std::string::npos)
      << Function;
  EXPECT_EQ(Text, decompile());
}

TEST(FastMIPS, AcceptsTheRegisterModelOfTheLoadedImage) {
  EXPECT_EQ(fast::fastDecompileRefusal(fixtureImage()), std::nullopt);
  EXPECT_EQ(fast::fastDecompileRefusal(fixtureImage(/*Big=*/true)),
            std::nullopt);
  BinaryImage Other = fixtureImage();
  Other.Format = BinaryFormat::COFF;
  EXPECT_EQ(fast::fastDecompileRefusal(Other), std::nullopt);
}

TEST(FastMIPS, ReadsWideRegistersWith32BitPointers) {
  for (Arch Target : {Arch::MIPS64N32, Arch::MIPS64N32EL, Arch::MIPS64O32,
                      Arch::MIPS64O32EL}) {
    const bool Little = archLittleEndian(Target);
    BinaryImage Image = fixtureImage(!Little);
    Image.Arch = Target;
    Image.MIPS.emplace();
    if (isMIPS64O32(Target)) {
      Image.MIPS->ISARevision = 0;
      Image.MIPS->HistoricalISA = 3;
    } else {
      Image.MIPS->ABI = MIPSABI::N32;
    }
    SCOPED_TRACE(getArchName(Target));
    ASSERT_EQ(fast::fastDecompileRefusal(Image), std::nullopt);
    const std::string Text = fasttest::decompile(Image, {{AddOne, "add_one"}});
    const std::string Body = functionText(Text, "add_one");
    EXPECT_NE(Body.find("a0"), std::string::npos) << Text;
    EXPECT_NE(Body.find("+ 1"), std::string::npos) << Text;
    EXPECT_NE(Body.find("return "), std::string::npos) << Text;
  }
}

// The R5900's multimedia lanes are joined one lane at a time, through
// values of 3, 5, 6 and 7 bytes, which C names no type of: the text holds
// such a value in the type C computes it in, with nothing above its bytes.
TEST(FastMIPS, HoldsAValueOfAWidthCHasNoTypeOfInTheTypeItIsComputedIn) {
  BinaryImage Image;
  Image.Arch = Arch::MIPS64EABIEL;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = AddOne;
  Image.MIPS.emplace();
  Image.MIPS->ABI = MIPSABI::EABI64;
  Image.MIPS->ISARevision = 0;
  Image.MIPS->HistoricalISA = 3;
  Image.MIPS->R5900 = true;
  // pcpyld v0, a0, a1; pcpyld v1, a2, a3; paddb t1, v0, v1; sq t1, 0(t0);
  // jr ra; nop
  constexpr uint8_t Bytes[] = {0x89, 0x13, 0x85, 0x70, 0x89, 0x1b, 0xc7, 0x70,
                               0x08, 0x4a, 0x43, 0x70, 0x00, 0x00, 0x09, 0x7d,
                               0x08, 0x00, 0xe0, 0x03, 0x00, 0x00, 0x00, 0x00};
  fasttest::mapBytes(Image, ".text", AddOne,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Bytes), std::end(Bytes));
  ASSERT_EQ(fast::fastDecompileRefusal(Image), std::nullopt);
  const auto Text = fasttest::decompile(Image, {{AddOne, "bytes"}});
  const std::string Body = functionText(Text, "bytes");
  ASSERT_NE(Body.find("+ (uint8_t)(a3 >> 48)"), std::string::npos) << Text;
  for (const char *Missing : {"int24_t", "int40_t", "int48_t", "int56_t"})
    EXPECT_EQ(Body.find(Missing), std::string::npos) << Missing << Text;
}

// The R5900's floating-point arithmetic is not IEEE 754's: the text names
// each instruction's native operation rather than writing C's.
TEST(FastMIPS, NamesTheR5900sFloatingArithmetic) {
  BinaryImage Image;
  Image.Arch = Arch::MIPS64EABIEL;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = AddOne;
  Image.MIPS.emplace();
  Image.MIPS->ABI = MIPSABI::EABI64;
  Image.MIPS->ISARevision = 0;
  Image.MIPS->HistoricalISA = 3;
  Image.MIPS->R5900 = true;
  // lwc1 $f0, 0(a0); lwc1 $f1, 0(a1); add.s $f2, $f0, $f1; swc1 $f2, 0(a2);
  // jr ra; nop
  constexpr uint8_t Bytes[] = {0x00, 0x00, 0x80, 0xc4, 0x00, 0x00, 0xa1, 0xc4,
                               0x80, 0x00, 0x01, 0x46, 0x00, 0x00, 0xc2, 0xe4,
                               0x08, 0x00, 0xe0, 0x03, 0x00, 0x00, 0x00, 0x00};
  fasttest::mapBytes(Image, ".text", AddOne,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Bytes), std::end(Bytes));
  ASSERT_EQ(fast::fastDecompileRefusal(Image), std::nullopt);
  const auto Text = fasttest::decompile(Image, {{AddOne, "sum"}});
  const std::string Body = functionText(Text, "sum");
  EXPECT_NE(Body.find("__neverd_r5900_add_s("), std::string::npos) << Text;
  EXPECT_EQ(Body.find(" + "), std::string::npos) << Text;
}

TEST(FastMIPS, N32ReturnsItsFullWidthFifthArgument) {
  BinaryImage Image;
  Image.Arch = Arch::MIPS64N32EL;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = AddOne;
  Image.MIPS.emplace();
  Image.MIPS->ABI = MIPSABI::N32;
  // jr ra; daddiu v0, a4, 1
  constexpr uint8_t Bytes[] = {0x08, 0x00, 0xe0, 0x03, 0x01, 0x00, 0x02, 0x65};
  fasttest::mapBytes(Image, ".text", AddOne,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Bytes), std::end(Bytes));
  const auto Text = fasttest::decompile(Image, {{AddOne, "fifth"}});
  EXPECT_NE(Text.find("uint64_t a4"), std::string::npos) << Text;
  EXPECT_NE(Text.find("return a4 + 1;"), std::string::npos) << Text;
}

// The default path reaches abort before the switch has been followed.
// One case calls getpid and reloads gp from the frame before that same
// call. Its target must still be proved after all the cases have joined.
TEST(FastMIPS, RechecksAnEndingCallThroughTheSavedGP) {
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL}) {
    SCOPED_TRACE(getArchName(A));
    const auto Read = [&](uint32_t BeforeReload, unsigned Save = 16,
                          const char *Called = "getpid", uint32_t Delay = 0) {
      std::vector<uint32_t> Words = {
          0x27bdffe0,
          0xafbf001c,
          0x3c1c0040,
          0xafbc0000u + Save, // save ra and gp
          0x2c820004,
          0x10400013,
          0x00042080, // default to 0x401064
          0x3c020040,
          0x24422000,
          0x00822021,
          0x8c820000,
          0x00400008,
          0x00000000, // jr v0
          0x8f993014,
          Called ? 0x0320f809u : 0x0411000du,
          Delay, // returning call
          BeforeReload,
          0x8fbc0000u + Save,
          0x10000006,
          0, // reload gp, join
          0x03e00008,
          0x27bd0020,
          0x03e00008,
          0x27bd0020,
          0,
          0x8f993010,
          0x0320f809,
          0, // abort()
      };
      if (!Called)
        Words.insert(Words.end(), {0x03e00008, 0x24020001}); // a local leaf
      BinaryImage Image = classicImage(A, Words);
      Image.LoadsAtLinkAddress = true;
      std::vector<uint8_t> Table;
      for (uint32_t Target : {0x401034, 0x401050, 0x401058, 0x401050})
        for (unsigned K = 0; K < 4; ++K)
          Table.push_back(
              uint8_t(Target >> (8 * (archLittleEndian(A) ? K : 3 - K))));
      fasttest::mapBytes(Image, ".rodata", 0x402000, SegmentFlags::Readable,
                         Table.data(), Table.data() + Table.size());
      const uint8_t Slots[32] = {};
      fasttest::mapBytes(Image, ".got", 0x403000,
                         SegmentFlags::Readable | SegmentFlags::Writable,
                         std::begin(Slots), std::end(Slots));
      fasttest::bindImport(Image, "abort", 0x403010);
      if (!Called)
        return fasttest::decompile(Image,
                                   {{0x401000, "pick"}, {0x401070, "leaf"}});
      fasttest::bindImport(Image, Called, 0x403014);
      return fasttest::decompile(Image, {{0x401000, "pick"}});
    };
    for (uint32_t Word : {0u, 0xafa20014u}) {
      const auto Out = Read(Word); // an unrelated store at 20(sp) is harmless
      const auto Text = functionText(Out, "pick");
      EXPECT_NE(Text.find("switch ("), std::string::npos) << Out;
      EXPECT_NE(Text.find("getpid()"), std::string::npos) << Out;
      EXPECT_NE(Text.find("abort(); // does not return"), std::string::npos)
          << Out;
    }
    const auto Reject = [](const std::string &Out) {
      EXPECT_EQ(Out.find("abort(); // does not return"), std::string::npos)
          << Out;
      EXPECT_NE(Out.find("is left out"), std::string::npos) << Out;
    };
    for (uint32_t Word : {0xafa20010u, 0xa7a20012u, 0xafa40010u})
      Reject(Read(Word));           // replace all or part of the saved gp
    Reject(Read(0, 12));            // the callee owns the register home area
    Reject(Read(0, 16, "lseek64")); // the fifth argument word
    Reject(Read(0, 16, "puts", 0x27a40010)); // pass the address of the slot
    // A store immediately before an unknown call may pass a fifth word.
    // A fixed prototype or the local callee's body rules that out.
    Reject(Read(0, 16, "other", 0xafbc0010));
    for (const char *Called : {"getpid", static_cast<const char *>(nullptr)}) {
      const auto Out = Read(0, 16, Called, 0xafbc0010);
      EXPECT_NE(Out.find("abort(); // does not return"), std::string::npos)
          << Out;
    }
  }
}

TEST(FastMIPS, RechecksACallThatWouldFallIntoTheNextProcedure) {
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL}) {
    SCOPED_TRACE(getArchName(A));
    const auto Read = [&](const char *Last, uint32_t BeforeLoad,
                          std::optional<uint32_t> Back = std::nullopt,
                          bool Padded = false) {
      std::vector<uint32_t> Words = {
          0x27bdffe0, 0xafbf001c, 0x273c2000, 0xafbc0010, // gp = t9 + 0x2000
          0x8f990014, 0x0320f809, 0,                      // getpid()
          0x10000001, BeforeLoad, 0x8fbc0010,             // reload gp
      };
      if (Back) {
        const uint32_t Loop[] = {
            0x10a00008, 0,             // loop: beqz a1,exit
            0x10c0fffd, 0,             // beqz a2,loop
            0x8f990014, 0x0320f809, 0, // getpid()
            0x1000fff8, *Back,         // b loop, reload or change gp
        };
        Words.insert(Words.end(), std::begin(Loop), std::end(Loop));
      }
      Words.insert(Words.end(), {0x8f990010, 0x0320f809, 0}); // exit
      if (Padded)
        Words.push_back(0); // Align the next entry after the delay slot.
      const va_t Next = 0x401000 + Words.size() * sizeof(uint32_t);
      Words.insert(Words.end(),
                   {0x03e00008, 0x8fa20010}); // next reads its fifth word
      BinaryImage Image = classicImage(A, Words);
      Image.LoadsAtLinkAddress = true;
      const uint8_t Slots[32] = {};
      fasttest::mapBytes(Image, ".got", 0x403000,
                         SegmentFlags::Readable | SegmentFlags::Writable,
                         std::begin(Slots), std::end(Slots));
      fasttest::bindImport(Image, Last, 0x403010);
      fasttest::bindImport(Image, "getpid", 0x403014);
      return fasttest::decompile(Image, {{0x401000, "check"}, {Next, "next"}});
    };
    const auto Out = Read("abort", 0);
    const auto Body = functionText(Out, "check");
    EXPECT_NE(Body.find("abort(); // does not return"), std::string::npos)
        << Out;
    EXPECT_EQ(Body.find("goto next"), std::string::npos) << Out;
    EXPECT_EQ(Body.find("stack_10"), std::string::npos) << Out;
    const auto Loop = Read("abort", 0, 0x8fbc0010);
    EXPECT_NE(Loop.find("abort(); // does not return"), std::string::npos)
        << Loop;
    const auto Padded = Read("abort", 0, std::nullopt, true);
    EXPECT_NE(Padded.find("abort(); // does not return"), std::string::npos)
        << Padded;
    EXPECT_EQ(functionText(Padded, "check").find("goto next"),
              std::string::npos)
        << Padded;
    for (const auto &Other : {Read("puts", 0), Read("abort", 0xafa20010),
                              Read("puts", 0, std::nullopt, true),
                              Read("abort", 0xafa20010, std::nullopt, true),
                              Read("abort", 0, 0x0040e025)}) {
      EXPECT_EQ(Other.find("abort(); // does not return"), std::string::npos)
          << Other;
      EXPECT_NE(Other.find("goto next"), std::string::npos) << Other;
    }
  }
}

// The loop writes gp. It has to reproduce the same address on every
// back edge before a call through it can end the function.
TEST(FastMIPS, ChecksTheEndingCallsBaseAroundALoop) {
  for (Arch A : {Arch::MIPS64, Arch::MIPS64EL}) {
    SCOPED_TRACE(getArchName(A));
    const auto Read = [&](uint32_t Back, const char *Last = "abort",
                          unsigned Loops = 1) {
      std::vector<uint32_t> Words;
      for (unsigned I = 0; I < Loops; ++I)
        Words.insert(Words.end(), {
                                      0x673c2000, // daddiu gp,t9,0x2000
                                      0x10a00003,
                                      0x64a5ffff, // loop: beqz a1,done; --a1
                                      0x1000fffd,
                                      Back, // b loop; set gp again
                                  });
      Words.insert(Words.end(), {0xdf990010, 0x0320f809, 0}); // jalr through gp
      const va_t Next = 0x401000 + Words.size() * sizeof(uint32_t);
      Words.insert(Words.end(), {0x03e00008, 0x64020004});
      auto Image = classicImage(A, Words);
      Image.LoadsAtLinkAddress = true;
      const uint8_t Slots[32] = {};
      fasttest::mapBytes(Image, ".got", 0x403000,
                         SegmentFlags::Readable | SegmentFlags::Writable,
                         std::begin(Slots), std::end(Slots));
      fasttest::bindImport(Image, Last, 0x403010);
      fasttest::bindImport(Image, "other", 0x403018);
      return fasttest::decompile(Image, {{0x401000, "check"}, {Next, "next"}});
    };
    const auto Same = Read(0x673c2000);
    EXPECT_NE(Same.find("abort(); // does not return"), std::string::npos)
        << Same;
    EXPECT_EQ(Same.find("goto next"), std::string::npos) << Same;
    // Exhausting the loop checks must keep both the fallthrough and the
    // argument the function reads, including in the summary for callers.
    const auto Exhausted =
        Read(0x673c2008, "abort", fast::limits::kMaxGivenLoopRefusals + 1);
    EXPECT_NE(Exhausted.find("check(uint64_t a0, uint64_t a1)"),
              std::string::npos)
        << Exhausted;
    for (const auto &Other : {Read(0x673c2008), Read(0x0080e025),
                              Read(0x673c2000, "puts"), Exhausted}) {
      EXPECT_EQ(Other.find("abort(); // does not return"), std::string::npos)
          << Other;
      EXPECT_NE(Other.find("goto next"), std::string::npos) << Other;
    }
  }
}

// A call can return to more code in the same procedure. Recover its
// address with the same checks as at the end of the procedure.
TEST(FastMIPS, ChecksATableCallBeforeTheEpilogue) {
  for (Arch A : ClassicProfiles) {
    SCOPED_TRACE(getArchName(A));
    const bool Wide = isMIPS64(A);
    const bool Word = !isMIPSN64(A);
    const auto Read = [&](const char *Target, bool Changed) {
      const uint32_t Base = Word ? 0x273c2000 : 0x673c2000; // gp = t9 + 0x2000
      std::vector<uint32_t> Words{Word ? 0x27bdffe0u : 0x67bdffe0u,
                                  Wide ? 0xffbf0018u : 0xafbf0018u};
      if (Wide) {
        Words.insert(Words.end(), {
                                      0xffbc0010,
                                      Base, // save the incoming gp
                                      0x10a00003,
                                      0x64a5ffff, // loop: beqz a1,done; --a1
                                      0x1000fffd,
                                      Changed ? Base + 8 : Base,
                                  });
      } else {
        Words.insert(Words.end(),
                     {
                         Base,
                         0xafbc0010, // save this function's gp
                         0x8f990018,
                         0x0320f809,
                         0, // getppid()
                         0x10000001,
                         Changed ? 0xafa20010u : 0u, // replace the saved word
                         0x8fbc0010,
                     });
      }
      Words.insert(Words.end(), {
                                    Word ? 0x8f990010u : 0xdf990010u,
                                    0x0320f809,
                                    0,
                                    Wide ? 0xdfbc0010u : 0u,
                                    Wide ? 0xdfbf0018u : 0x8fbf0018u,
                                    0x03e00008,
                                    Word ? 0x27bd0020u : 0x67bd0020u,
                                });
      auto Image = classicImage(A, Words);
      Image.LoadsAtLinkAddress = true;
      const uint8_t Slots[32] = {};
      fasttest::mapBytes(Image, ".got", 0x403000,
                         SegmentFlags::Readable | SegmentFlags::Writable,
                         std::begin(Slots), std::end(Slots));
      fasttest::bindImport(Image, Target, 0x403010);
      fasttest::bindImport(Image, "getppid", 0x403018);
      return fasttest::decompile(Image, {{Image.Entry, "query"}});
    };
    const auto Gets = Read("getpid", false);
    EXPECT_NE(Gets.find("getpid()"), std::string::npos) << Gets;
    EXPECT_NE(Gets.find("return "), std::string::npos) << Gets;
    const auto Ends = Read("abort", false);
    EXPECT_NE(Ends.find("abort(); // does not return"), std::string::npos)
        << Ends;
    const auto Unproved = Read("abort", true);
    EXPECT_EQ(Unproved.find("abort();"), std::string::npos) << Unproved;
    EXPECT_NE(Unproved.find("return "), std::string::npos) << Unproved;
  }
}

// A restored base may feed a load in each predecessor, with only the
// indirect call left at the join. A retry must prove the base and keep the
// original checks on the incoming loads and intervening writes.
TEST(FastMIPS, ChecksASavedBaseForAPointerReadBeforeTheJoin) {
  enum class Change { None, SavedWord, OtherSlot, Store, Missing };
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL}) {
    SCOPED_TRACE(getArchName(A));
    for (Change Edit : {Change::None, Change::SavedWord, Change::OtherSlot,
                        Change::Store, Change::Missing}) {
      SCOPED_TRACE(int(Edit));
      auto Image =
          classicImage(A, {
                              0x27bdffe0,
                              0xafbf0018,
                              0x273c2000,
                              0xafbc0010, // save gp
                              0x8f990018,
                              0x0320f809,
                              0, // getppid()
                              0x10000001,
                              Edit == Change::SavedWord ? 0xafa20010u : 0u,
                              0x8fbc0010, // reload gp
                              0x10400004,
                              0, // beqz v0,other
                              0x8f990010,
                              0x10000002,
                              Edit == Change::Store ? 0xaf820010u : 0u,
                              Edit == Change::OtherSlot ? 0x8f99001cu
                              : Edit == Change::Missing ? 0u
                                                        : 0x8f990010u,
                              0x0320f809,
                              0, // jalr t9
                              0x8fbf0018,
                              0x03e00008,
                              0x27bd0020,
                          });
      Image.LoadsAtLinkAddress = true;
      const uint8_t Slots[32] = {};
      fasttest::mapBytes(Image, ".got", 0x403000,
                         SegmentFlags::Readable | SegmentFlags::Writable,
                         std::begin(Slots), std::end(Slots));
      fasttest::bindImport(Image, "getppid", 0x403018);
      fasttest::bindImport(Image, "getpid", 0x403010);
      fasttest::bindImport(Image, "abort", 0x40301c);
      const auto Text = fasttest::decompile(Image, {{Image.Entry, "query"}});
      EXPECT_NE(Text.find("getppid()"), std::string::npos) << Text;
      EXPECT_EQ(Text.find("getpid()") != std::string::npos,
                Edit == Change::None)
          << Text;
      EXPECT_EQ(Text.find("abort();"), std::string::npos) << Text;
      EXPECT_NE(Text.find("return "), std::string::npos) << Text;
    }
  }
}

// Each row holds a key and a callback. The caller sorts the rows in place,
// walks their keys up to a null sentinel and jumps through the matching row.
// A tail transfer must still read its destination from the live table.
TEST(FastMIPS, CallsThroughASortedRecordWithoutFixingItsOrder) {
  enum class Edit {
    None,
    WrongCount,
    WrongSize,
    NoSort,
    MissingRelocation,
    Overlap,
    LocalLabel,
    Key,
    End,
    Row,
    Cursor,
    Guard,
    Return,
    Write,
    Base,
    InitialRow,
    Symbol,
    Limit,
    Comparator,
    Reload
  };
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    SCOPED_TRACE(getArchName(A));
    const bool Wide = isMIPS64(A);
    const unsigned Word = Wide ? 8 : 4, Stride = 2 * Word;
    const uint32_t Load = Wide ? 0xdc000000 : 0x8c000000;
    const uint32_t Store = Wide ? 0xfc000000 : 0xac000000;
    const uint32_t Add = Wide ? 0x64000000 : 0x24000000;
    for (Edit Change : {Edit::None,
                        Edit::WrongCount,
                        Edit::WrongSize,
                        Edit::NoSort,
                        Edit::MissingRelocation,
                        Edit::Overlap,
                        Edit::LocalLabel,
                        Edit::Key,
                        Edit::End,
                        Edit::Row,
                        Edit::Cursor,
                        Edit::Guard,
                        Edit::Return,
                        Edit::Write,
                        Edit::Base,
                        Edit::InitialRow,
                        Edit::Symbol,
                        Edit::Limit,
                        Edit::Comparator,
                        Edit::Reload}) {
      SCOPED_TRACE(int(Change));
      std::vector<uint32_t> Code{
          Add | 0x03bdffc0,
          Store | 0x03bf0038,
          Store | 0x03b00030,
          Store | 0x03b10028,
          Store | 0x03b20020, // save ra and s0-s2
          0x00809025,
          0x3c100040,
          Add | 0x02102000, // s2 = a0, s0 = table
          0x02002025,
          Change == Edit::WrongCount ? 0x24050001u
          : Change == Edit::Limit    ? 0x24057fffu
                                     : 0x24050002u,
          0x24060000 | (Change == Edit::WrongSize ? Word : Stride),
          Add |
              (Change == Edit::Comparator ? 0x0207f104u
                                          : 0x0207f100u), // compare at 0x401100
          Load | 0x02191000,
          0x0320f809,
          0, // qsort
          Change == Edit::InitialRow ? 0x24110001u : 0x00008825u,
          0x10000004,
          Add | 0x02100000 | (Change == Edit::Base ? Word : Stride), // i = 0
          Load | 0x02080000 | (0x10000 - Stride),                    // next key
          Change == Edit::Guard ? 0x15000010u : 0x11000010u, // null ends search
          Change == Edit::Row ? 0x26310002u : 0x26310001u,
          0x1632fffc, // bne s1,s2,next
          Add | 0x02100000 | (Change == Edit::Cursor ? Word : Stride),
          Wide ? 0x00118938u : 0x001188c0u, // scale index
          0x3c100040,
          Add | 0x02102000,
          Wide ? 0x0211802du : 0x02118021u,
          0x02402025, // pass saved a0
          Change == Edit::Write    ? Store | 0x02040000 | Word
          : Change == Edit::Reload ? Store | 0x03a40038
                                   : 0u,
          Load | 0x02190000 | Word, // t9 = rows[i].callback
      };
      const uint32_t Link =
          Load | (Change == Edit::Return ? 0x03bf0030u : 0x03bf0038u);
      const auto Leave = [&](uint32_t Jump) {
        Code.insert(Code.end(), {Link, Load | 0x03b00030, Load | 0x03b10028,
                                 Load | 0x03b20020, Jump, Add | 0x03bd0040});
      };
      Leave(0x03200008);
      Code.push_back(0x00001025);
      Leave(0x03e00008);
      Code.resize(64);
      for (uint32_t I : {0u, 7u, 9u})
        Code.insert(Code.end(), {0x03e00008, 0x24820000 | I});
      auto Image = classicImage(A, Code);
      Image.LoadsAtLinkAddress = true;
      const uint8_t Slots[8] = {};
      fasttest::mapBytes(Image, ".got", 0x403000,
                         SegmentFlags::Readable | SegmentFlags::Writable,
                         std::begin(Slots), std::end(Slots));
      fasttest::bindImport(Image, Change == Edit::NoSort ? "other" : "qsort",
                           0x403000);
      std::vector<uint8_t> Data;
      auto Append = [&](uint64_t X, bool CodePointer) {
        const va_t At = 0x402000 + Data.size();
        for (unsigned K = 0; K < Word; ++K)
          Data.push_back(
              uint8_t(X >> (8 * (archLittleEndian(A) ? K : Word - K - 1))));
        RelocationEntry R;
        R.Address = At;
        R.Type = llvm::ELF::R_MIPS_REL32;
        if (Wide)
          R.Type |= llvm::ELF::R_MIPS_64 << 8;
        R.ELF.emplace();
        R.ELF->Source = ELFRelocationSource::ProgramDynamicTable;
        if (CodePointer)
          Image.CodePtrRelocSlots.insert(At);
        else
          Image.DataPtrRelocSlots.insert(At);
        if (CodePointer && Change == Edit::Symbol)
          R.SymbolIndex = 1;
        if (!(CodePointer && Change == Edit::MissingRelocation))
          Image.Relocations.push_back(R);
        if (CodePointer && Change == Edit::Overlap) {
          ++R.Address;
          Image.Relocations.push_back(R);
        }
      };
      Append(0x402040, false);
      Append(0x401108, true);
      Append(Change == Edit::Key ? 0 : 0x402048, false);
      Append(Change == Edit::LocalLabel ? 0x401054 : 0x401110, true);
      Data.resize(80);
      if (Change == Edit::End)
        Data[2 * Stride] = 1;
      fasttest::mapBytes(Image, ".data", 0x402000,
                         SegmentFlags::Readable | SegmentFlags::Writable,
                         Data.data(), Data.data() + Data.size());
      const auto Text =
          functionText(fasttest::decompile(Image, {{Image.Entry, "scan"},
                                                   {0x401100, "compare"},
                                                   {0x401108, "seven"},
                                                   {0x401110, "nine"}}),
                       "scan");
      EXPECT_EQ(Text.find("return (*") != std::string::npos,
                Change == Edit::None)
          << Text;
      EXPECT_EQ(Text.find("runtime target") == std::string::npos,
                Change == Edit::None)
          << Text;
      EXPECT_EQ(Text.find("seven("), std::string::npos) << Text;
      EXPECT_EQ(Text.find("nine("), std::string::npos) << Text;
    }
  }
}

TEST(FastMIPS, StartsTheSavedAddressAfterItsStore) {
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL}) {
    SCOPED_TRACE(getArchName(A));
    const auto Read = [&](bool SavedFirst, uint32_t DuringCall) {
      const uint32_t Save = 0xafb00010; // sw s0,16(sp)
      const uint32_t Words[] = {
          0x27bdffe0,
          0xafbf001c,
          0x27302000, // s0 = t9 + 0x2000
          SavedFirst ? Save : 0,
          0x8e190014,
          0x0320f809,
          DuringCall, // getpid()
          0x8fbc0010,
          SavedFirst ? 0 : Save, // lw gp,16(sp)
          0x8f990010,
          0x0320f809,
          0, // call at 0x401028
          0x03e00008,
          0, // next
      };
      BinaryImage Image = classicImage(A, Words);
      Image.LoadsAtLinkAddress = true;
      const uint8_t Slots[32] = {};
      fasttest::mapBytes(Image, ".got", 0x403000,
                         SegmentFlags::Readable | SegmentFlags::Writable,
                         std::begin(Slots), std::end(Slots));
      fasttest::bindImport(Image, "abort", 0x403010);
      fasttest::bindImport(Image, "getpid", 0x403014);
      return fasttest::decompile(Image,
                                 {{0x401000, "check"}, {0x401030, "next"}});
    };
    const auto Exact = Read(true, 0);
    EXPECT_NE(Exact.find("abort(); // does not return"), std::string::npos)
        << Exact;
    EXPECT_EQ(Exact.find("goto next"), std::string::npos) << Exact;
    for (const auto &Other : {Read(false, 0), Read(true, 0xa7a40012)}) {
      EXPECT_EQ(Other.find("abort(); // does not return"), std::string::npos)
          << Other;
      EXPECT_NE(Other.find("goto next"), std::string::npos) << Other;
    }
  }
}

TEST(FastMIPS, AFrameWordCanBeReusedOutsideItsSavedValue) {
  enum class Change {
    Before,
    InDelay,
    After,
    PartialAfter,
    PartialBefore,
    FullBefore,
    LaterRead,
    LoopSave,
    LoopChange,
    OneEdge
  };
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL}) {
    SCOPED_TRACE(getArchName(A));
    for (Change Kind :
         {Change::Before, Change::InDelay, Change::After, Change::PartialAfter,
          Change::PartialBefore, Change::FullBefore, Change::LaterRead,
          Change::OneEdge, Change::LoopSave, Change::LoopChange}) {
      SCOPED_TRACE(int(Kind));
      const bool First = Kind == Change::Before || Kind == Change::InDelay;
      const bool Bypass = Kind == Change::OneEdge;
      const bool Loop = Kind == Change::LoopSave || Kind == Change::LoopChange;
      const uint32_t Save = 0xafb00010;    // sw s0,16(sp)
      const uint32_t Hit = 0xa3a00011;     // sb zero,17(sp)
      const uint32_t Replace = 0xafa20010; // sw v0,16(sp)
      const uint32_t Words[] = {
          0x27bdffe0,
          0xafbf001c,
          0x27302000, // s0 = t9 + 0x2000
          First ? 0xafa00010u : Save,
          Kind == Change::Before ? Save : 0u,
          0x8e190014,
          0x0320f809,
          Kind == Change::InDelay ? Save : 0u,
          Bypass ? 0x14400002u : 0u, // bnez v0,reload
          0,
          Bypass || Kind == Change::PartialBefore ? Hit
          : Kind == Change::FullBefore            ? Replace
                                                  : 0u,
          0x8fbc0010,                           // lw gp,16(sp)
          Loop                    ? 0x1440fff8u // bnez v0,load_getpid
          : Kind == Change::After ? Replace
          : Kind == Change::PartialAfter || Kind == Change::LaterRead ? Hit
                                                                      : 0u,
          Kind == Change::LaterRead    ? 0x8fbc0010u
          : Kind == Change::LoopChange ? Hit
          : Kind == Change::LoopSave   ? Save
                                       : 0u,
          0x8f990010,
          0x0320f809,
          0,
          0x03e00008,
          0};
      BinaryImage Image = classicImage(A, Words);
      Image.LoadsAtLinkAddress = true;
      const uint8_t Slots[32] = {};
      fasttest::mapBytes(Image, ".got", 0x403000,
                         SegmentFlags::Readable | SegmentFlags::Writable,
                         std::begin(Slots), std::end(Slots));
      fasttest::bindImport(Image, "abort", 0x403010);
      fasttest::bindImport(Image, "getpid", 0x403014);
      const auto Text =
          fasttest::decompile(Image, {{0x401000, "check"}, {0x401044, "next"}});
      const bool Valid = First || Kind == Change::After ||
                         Kind == Change::PartialAfter ||
                         Kind == Change::LoopSave;
      EXPECT_EQ(Text.find("abort(); // does not return") != std::string::npos,
                Valid)
          << Text;
      EXPECT_EQ(Text.find("goto next") != std::string::npos, !Valid) << Text;
    }
  }
}

// A scratch word holds an argument before the guard saves a table address
// there. Only an intervening overwrite can invalidate the later reload.
TEST(FastMIPS, TracesAReusedTableSlotFromItsLastSaveOnEveryPath) {
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64N32,
                 Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    SCOPED_TRACE(getArchName(A));
    const bool Wide = isMIPS64(A) && !isMIPSN32(A);
    const auto Read = [&](uint32_t Change, uint32_t Back = 0,
                          uint32_t Load = 0x8c820000) {
      const uint32_t Pop = isMIPS64(A) ? 0x67bd0020 : 0x27bd0020;
      const uint32_t Words[] = {
          isMIPS64(A) ? 0x67bdffe0u : 0x27bdffe0u,
          Wide ? 0xffa60010u : 0xafa60010u, // save a2
          0x10a0001b,
          0,                                // beqz a1,other
          Wide ? 0x67281000u : 0x27281000u, // t0 = t9 + 0x1000
          Wide ? 0xffa80010u : 0xafa80010u, // store the table base
          0x10e00003,
          0, // beqz a3,check
          Change,
          0,
          0x2c820004,
          0x10400012,                       // check: default if a0 >= 4
          Wide ? 0xdfa80010u : 0x8fa80010u, // reload in the slot
          Wide ? 0x000420f8u : 0x00042080u,
          Wide ? 0x0088202du : 0x00882021u,
          Wide ? 0xdc820000u : Load,
          0x00400008,
          0,                                // jr v0
          Back ? 0xa7a60012u : 0x2402000au, // case 0: overwrite half a word
          Back ? Back : 0x03e00008u,
          Back ? 0x00a02025u : Pop, // next index from a1
          0x2402000b,
          0x03e00008,
          Pop,
          0x2402000c,
          0x03e00008,
          Pop,
          0x2402000d,
          0x03e00008,
          Pop,
          0x24020000,
          0x03e00008,
          Pop, // other
      };
      BinaryImage Image = classicImage(A, Words);
      Image.LoadsAtLinkAddress = true;
      std::vector<uint8_t> Table;
      const unsigned Width = Image.getPointerSize();
      for (uint64_t Target : {0x401048, 0x401054, 0x401060, 0x40106c})
        for (unsigned K = 0; K < Width; ++K)
          Table.push_back(uint8_t(
              Target >> (8 * (archLittleEndian(A) ? K : Width - 1 - K))));
      fasttest::mapBytes(Image, ".rodata", 0x402000, SegmentFlags::Readable,
                         Table.data(), Table.data() + Table.size());
      return fasttest::decompile(Image, {{Image.Entry, "pick"}});
    };
    const auto Saved = Read(0);
    EXPECT_NE(Saved.find("case 3:"), std::string::npos) << Saved;
    EXPECT_EQ(Saved.find("runtime target"), std::string::npos) << Saved;
    // A newly discovered case closes the loop. Going back to the save
    // proves the next read. Returning straight to the check does not.
    const auto Restored = Read(0, 0x1000fff0);
    EXPECT_NE(Restored.find("case 3:"), std::string::npos) << Restored;
    EXPECT_EQ(Restored.find("runtime target"), std::string::npos) << Restored;
    const auto Reused = Read(0, 0x1000fff6);
    EXPECT_NE(Reused.find("runtime target"), std::string::npos) << Reused;
    EXPECT_EQ(Reused.find("case 3:"), std::string::npos) << Reused;
    EXPECT_EQ(Reused.find("switch ("), std::string::npos) << Reused;
    if (isMIPSN32(A)) {
      // A zero-extended word need not be an n32 pointer. A doubleword
      // starting at the same place consumes two entries.
      for (uint32_t Other : {0x9c820000u, 0xdc820000u}) {
        const auto Wrong = Read(0, 0, Other);
        EXPECT_EQ(Wrong.find("switch ("), std::string::npos) << Wrong;
        EXPECT_NE(Wrong.find("runtime target"), std::string::npos) << Wrong;
      }
    }
    for (uint32_t Change : {0xa7a60012u, Wide ? 0xffa60010u : 0xafa60010u}) {
      const auto Unproved = Read(Change);
      EXPECT_NE(Unproved.find("runtime target"), std::string::npos) << Unproved;
      EXPECT_EQ(Unproved.find("case 3:"), std::string::npos) << Unproved;
    }
  }
}

// A pointer occupies half a stack argument on n32. A caller storing one
// in an outgoing word cannot rely on it surviving a call.
TEST(FastMIPS, ASpilledN32PointerMustClearTheOutgoingArgument) {
  constexpr unsigned Listed = fast::limits::kMaxStackArguments;
  constexpr unsigned Frame = (Listed + 6) * 8;
  static_assert(Frame < 0x8000);
  for (Arch A : {Arch::MIPS64N32, Arch::MIPS64N32EL})
    for (bool Earlier : {false, true}) {
      SCOPED_TRACE(getArchName(A));
      SCOPED_TRACE(Earlier);
      const auto Read = [&](unsigned Prefix, unsigned Within) {
        const uint32_t Offset = 8 * Prefix + Within;
        const uint32_t Save = 0xafa80000u + Offset;
        const uint32_t Touch = 0x401070 + 4 * Prefix;
        std::vector<uint32_t> Words{
            0x67bd0000u | uint16_t(-Frame),
            0xffbf0000u + Frame - 8,
            0xffb00000u + Frame - 16, // frame, save ra and s0
            0x00808025,
            0x27281000, // s0 = a0, a4 = t9 + 0x1000
        };
        for (unsigned K = 0; K < Prefix; ++K)
          Words.push_back(0xafa60000u + 8 * K);
        const uint32_t Tail[] = {
            0x10a00011,
            Earlier ? Save : 0, // save before entering the call block
            0x0c000000u | (Touch >> 2),
            Earlier ? 0 : Save, // or in the call's slot
            0x2e020002,
            0x1040000c,
            0x8fa80000u + Offset,
            0x00101080,
            0x00481021,
            0x8c420000,
            0x00400008,
            0,
            0x2402000a,
            0x10000005,
            0, // case 0
            0x2402000b,
            0x10000002,
            0,          // case 1
            0x2402ffff, // default
            0xdfb00000u + Frame - 16,
            0xdfbf0000u + Frame - 8,
            0x03e00008,
            0x67bd0000u + Frame,
            0x03e00008,
            0xffa00000u + 8 * Prefix, // overwrite the outgoing word
        };
        Words.insert(Words.end(), std::begin(Tail), std::end(Tail));
        auto Image = classicImage(A, Words);
        Image.LoadsAtLinkAddress = true;
        std::vector<uint8_t> Table;
        for (uint32_t Address : {Touch - 44, Touch - 32})
          for (unsigned K = 0; K < sizeof(Address); ++K)
            Table.push_back(
                uint8_t(Address >> (8 * (archLittleEndian(A) ? K : 3 - K))));
        fasttest::mapBytes(Image, ".rodata", 0x402000, SegmentFlags::Readable,
                           Table.data(), Table.data() + Table.size());
        return fasttest::decompile(Image,
                                   {{Image.Entry, "pick"}, {Touch, "touch"}});
      };
      for (unsigned Prefix : {0u, 1u, Listed}) {
        SCOPED_TRACE(Prefix);
        const auto Local = Read(Prefix, 8);
        EXPECT_NE(Local.find("case 1:"), std::string::npos) << Local;
        for (unsigned Within : {0, 4}) {
          SCOPED_TRACE(Within);
          const auto Outgoing = Read(Prefix, Within);
          EXPECT_EQ(Outgoing.find("switch ("), std::string::npos) << Outgoing;
          EXPECT_NE(Outgoing.find("runtime target"), std::string::npos)
              << Outgoing;
        }
      }
    }
}

// The intermediate sp + 16 lies below the saved base at sp + 24. Only
// the final address is used: sp + 48 plus either a constant or the length of
// the string at sp + 48. A write there cannot reach the saved word.
TEST(FastMIPS, ChecksTheWholeFrameAddressBeforeRejectingASavedBase) {
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL}) {
    SCOPED_TRACE(getArchName(A));
    enum class Path {
      Normal,
      Live,
      Overlap,
      Halfword,
      Unknown,
      Truncated,
      Increment,
      Constant,
      String,
      Gap,
      Linear,
      LinearFolded
    };
    const auto Read = [&](const char *Routine, uint32_t Offset,
                          uint32_t Argument, Path Mode = Path::Normal) {
      std::vector<uint32_t> Code = {
          0x27bdffa0,
          0xafbf005c,
          0xafb00058, // frame, ra, s0
          0x27281000,
          0xafa80018,
          0x00808025, // save the table and index
          0x10a00007,
          0xa3a00030, // constant alternative
          0x273c2000,
          0x8f990010,
          0x0320f809, // call through the GOT
          0x27a40000 | Argument,
          0x10000002,
          0,                   // pass a frame address, join
          0x24020000 | Offset, // v0 = other index
          0x27a30010,
          0x24420030,
          0x00431021, // v0 = sp + 16 + idx + 48
          0xa040fff0, // *(v0 - 16) = 0
          0x2e030002,
          0x1060000c,
          0x8fa80018, // bound and reload
          0x00101080,
          0x00481021,
          0x8c420000, // look up
          0x00400008,
          0, // jump
          0x2402000a,
          0x10000005,
          0, // case 0
          0x2402000b,
          0x10000002,
          0,          // case 1
          0x2402ffff, // default
          0x8fb00058,
          0x8fbf005c,
          0x03e00008,
          0x27bd0060,
      };
      switch (Mode) {
      case Path::Normal:
        break;
      case Path::Live: // v1 remains live after the address calculation.
        Code[19] = 0x2e020002;
        Code[20] = 0x1040000c;
        break;
      case Path::Overlap: // The stored byte may be at the saved base itself.
        Code[16] = 0x24420018;
        break;
      case Path::Halfword: // Widen the write beyond the proven byte.
        Code[18] = 0xa440fff0;
        break;
      case Path::Unknown: // An input register can hold any index.
        Code[14] = 0x00c01025;
        break;
      case Path::Truncated: // Use only a part of the length.
        Code[13] = 0x304200ff;
        break;
      case Path::Increment: // strlen(buf) + 1 can go past the object.
        Code[13] = 0x24420001;
        break;
      case Path::Constant: // Both arms pass a constant instead.
        Code[13] = 0x24020003;
        break;
      case Path::Linear:
      case Path::LinearFolded:
        if (Mode == Path::LinearFolded) {
          Code[15] = 0x27a30030; // the buffer base is already explicit
          Code[16] = 0;
          Code[18] = 0xa0400000;
        }
        Code.resize(19);
        Code.insert(Code.end(), {0x93a20030, 0x8fb00058, 0x8fbf005c, 0x03e00008,
                                 0x27bd0060});
        break;
      case Path::String:
      case Path::Gap:
        // The terminator is in the branch delay slot. One version
        // initializes every preceding byte of this four-byte string.
        Code[7] = 0xa3a00033;
        Code.insert(
            Code.begin() + 6,
            {0xa3a60030, Mode == Path::String ? 0xa3a70031u : 0u, 0xa3a60032});
        break;
      }
      auto Image = classicImage(A, Code);
      Image.LoadsAtLinkAddress = true;
      const uint8_t Slots[32] = {};
      fasttest::mapBytes(Image, ".got", 0x403000,
                         SegmentFlags::Readable | SegmentFlags::Writable,
                         std::begin(Slots), std::end(Slots));
      fasttest::bindImport(Image, Routine, 0x403010);
      if (Mode == Path::Linear || Mode == Path::LinearFolded)
        return fasttest::decompile(Image, {{Image.Entry, "pick"}});
      std::vector<uint8_t> Table;
      const uint32_t First =
          Image.Entry + (Code.size() - 11) * sizeof(uint32_t);
      for (uint32_t Address : {First, First + 12u})
        for (unsigned K = 0; K != sizeof(Address); ++K)
          Table.push_back(
              uint8_t(Address >> (8 * (archLittleEndian(A) ? K : 3 - K))));
      fasttest::mapBytes(Image, ".rodata", 0x402000, SegmentFlags::Readable,
                         Table.data(), Table.data() + Table.size());
      return fasttest::decompile(Image, {{Image.Entry, "pick"}});
    };
    for (const auto &Good :
         {Read("strlen", 1, 48), Read("other", 39, 48, Path::Constant)}) {
      EXPECT_NE(Good.find("case 1:"), std::string::npos) << Good;
      EXPECT_EQ(Good.find("runtime target"), std::string::npos) << Good;
    }
    const auto Range = Read("strlen", 3, 48);
    EXPECT_NE(Range.find("uint8_t local_30[4];"), std::string::npos) << Range;
    EXPECT_NE(Range.find("local_30[0] = 0;"), std::string::npos) << Range;
    EXPECT_EQ(Range.find("local_50"), std::string::npos) << Range;
    const auto String = Read("strlen", 1, 48, Path::String);
    EXPECT_NE(String.find("uint8_t local_30[4];"), std::string::npos) << String;
    EXPECT_NE(String.find("local_30[3] = 0;"), std::string::npos) << String;
    EXPECT_EQ(String.find("local_2d"), std::string::npos) << String;
    for (Path P : {Path::Linear, Path::LinearFolded}) {
      const auto Straight = Read("strlen", 3, 48, P);
      EXPECT_NE(Straight.find("uint8_t local_30[4];"), std::string::npos)
          << Straight;
      EXPECT_NE(Straight.find("local_30[v0] = 0;"), std::string::npos)
          << Straight;
    }
    const auto Gap = Read("strlen", 1, 48, Path::Gap);
    EXPECT_EQ(Gap.find("local_30[4]"), std::string::npos) << Gap;
    for (const auto &Bad :
         {Read("strlen", 0xffe8, 48), Read("strlen", 1, 52),
          Read("other", 1, 48), Read("strlen", 1, 48, Path::Live),
          Read("strlen", 0, 24, Path::Overlap),
          Read("strlen", 1, 48, Path::Halfword),
          Read("strlen", 1, 48, Path::Unknown),
          Read("strlen", 1, 48, Path::Truncated),
          Read("strlen", 1, 48, Path::Increment),
          Read("other", 40, 48, Path::Constant),
          Read("other", 48, 48, Path::Constant)}) {
      EXPECT_EQ(Bad.find("switch ("), std::string::npos) << Bad;
      EXPECT_NE(Bad.find("runtime target"), std::string::npos) << Bad;
    }
  }
}

// Append a byte for each set bit. The address in the delay slot already
// includes a displacement. A later store uses that register, while the
// terminator uses the final count directly.
TEST(FastMIPS, SharesTheCountAcrossConditionalByteAppends) {
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL}) {
    SCOPED_TRACE(getArchName(A));
    std::vector<uint32_t> Code = {
        0x27bdffa0, 0x30830001, 0x10600004, 0x00001025, // v0 = 0
        0x24050041, 0xa3a50020, 0x24020001,             // first byte, v0 = 1
    };
    for (unsigned I = 1; I != 7; ++I)
      Code.insert(Code.end(), {
                                  0x30830000u | (1u << I),
                                  0x10600005,
                                  0x24430030, // v1 = v0 + 48
                                  0x24050041u + I,
                                  0x007d1821,
                                  0x24420001,
                                  0xa065fff0, // append
                              });
    Code.insert(Code.end(), {
                                0x24420030,
                                0x005d1021,
                                0xa040fff0, // buffer[count] = 0
                                0x93a20020,
                                0x03e00008,
                                0x27bd0060,
                            });
    const auto Text = classicBody(A, Code);
    EXPECT_NE(Text.find("uint8_t local_40[8];"), std::string::npos) << Text;
    EXPECT_NE(Text.find("local_40[v0] = 0;"), std::string::npos) << Text;
    EXPECT_EQ(Text.find("local_60"), std::string::npos) << Text;
    // An arm that can decrement a zero count no longer proves the span.
    Code[12] = 0x2442ffff;
    const auto Bad = classicBody(A, Code);
    EXPECT_EQ(Bad.find("local_40[8]"), std::string::npos) << Bad;
  }
}

TEST(FastMIPS, UsesTheComparedIndexOnlyWhereItStillEqualsTheConstant) {
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL}) {
    SCOPED_TRACE(getArchName(A));
    std::vector<uint32_t> Code = {
        0x27bdffa0, 0x00801025, 0x10400002, 0, // v0 = a0, skip if zero
        0x24020003,                            // otherwise v0 = 3
        0x24430030, 0x007d1821, 0x24050051, 0xa065fff0,
        0xa060fff1, // buf[v0] = 'Q', buf[v0+1] = 0
        0x93a20020, 0x03e00008, 0x27bd0060,
    };
    const auto Text = classicBody(A, Code);
    EXPECT_NE(Text.find("uint8_t local_40[5];"), std::string::npos) << Text;
    EXPECT_NE(Text.find("local_40[v0 + 1] = 0;"), std::string::npos) << Text;
    Code[3] = 0x00a01025; // the delay slot replaces the tested value
    const auto Changed = classicBody(A, Code);
    EXPECT_EQ(Changed.find("local_40[5]"), std::string::npos) << Changed;
    Code[3] = 0;
    Code[2] = 0x14400002; // skip on inequality
    const auto Unequal = classicBody(A, Code);
    EXPECT_EQ(Unequal.find("local_40[5]"), std::string::npos) << Unequal;
  }
}

// The index has travelled unchanged through many blocks. Looking all
// the way back for its origin must not hide the immediate table reload.
TEST(FastMIPS, ChecksTheSpilledBaseBeforeTracingDistantIndexSources) {
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL}) {
    SCOPED_TRACE(getArchName(A));
    const auto Read = [&](uint32_t Change) {
      std::vector<uint32_t> Words{
          0x27bdffe0,
          0x27281000,
          0xafa80010, // frame, save the table
      };
      constexpr unsigned Checks = 2 * fast::limits::kMaxAssumptionDepth;
      for (unsigned K = 0; K < Checks; ++K) {
        Words.push_back(0x10a00000u + 2 * (Checks - K) + 14);
        Words.push_back(K == Checks / 2 ? Change : 0);
      }
      const uint32_t Cases = 0x401000 + 4 * (Words.size() + 9);
      const uint32_t Tail[] = {
          0x2c820002, 0x1040000d, 0x8fa80010, // check a0, reload t0
          0x00041080, 0x01021021, 0x8c420000, 0x00400008, 0,
          0,          0x2402000a, 0x03e00008, 0x27bd0020, // case 0
          0x2402000b, 0x03e00008, 0x27bd0020,             // case 1
          0x2402ffff, 0x03e00008, 0x27bd0020,
      };
      Words.insert(Words.end(), std::begin(Tail), std::end(Tail));
      auto Image = classicImage(A, Words);
      Image.LoadsAtLinkAddress = true;
      std::vector<uint8_t> Table;
      for (uint32_t Address : {Cases, Cases + 12})
        for (unsigned K = 0; K < sizeof(Address); ++K)
          Table.push_back(
              uint8_t(Address >> (8 * (archLittleEndian(A) ? K : 3 - K))));
      fasttest::mapBytes(Image, ".rodata", 0x402000, SegmentFlags::Readable,
                         Table.data(), Table.data() + Table.size());
      return fasttest::decompile(Image, {{Image.Entry, "pick"}});
    };
    const auto Saved = Read(0);
    EXPECT_NE(Saved.find("case 1:"), std::string::npos) << Saved;
    EXPECT_EQ(Saved.find("runtime target"), std::string::npos) << Saved;
    const auto Changed = Read(0xa3a60010); // sb a2,16(sp)
    EXPECT_EQ(Changed.find("switch ("), std::string::npos) << Changed;
    EXPECT_NE(Changed.find("runtime target"), std::string::npos) << Changed;
  }
}

// lb supplies a signed index. The unsigned check of its low byte leaves
// only nonnegative inputs, on which signed checks can tighten its limit.
TEST(FastMIPS, IntersectsSignedAndMaskedTestsOfTheSameByte) {
  for (Arch A : ClassicProfiles) {
    SCOPED_TRACE(getArchName(A));
    const bool Wide = isMIPSN64(A);
    enum class Layout {
      Normal,
      ShortFunction,
      PatchedLastSlot,
      AnotherByte,
      ConstantThree
    };
    const auto Read = [&](uint16_t Limit, uint16_t Mask, uint32_t Lower,
                          uint16_t Upper = 4, Layout L = Layout::Normal) {
      const uint32_t Words[] = {
          0x80840000,
          0x28820000u | Limit, // lb a0,0(a0); slti v0,a0,Limit
          0x10400012,
          L == Layout::AnotherByte     ? 0x90a80001u // lbu t0,1(a1)
          : L == Layout::ConstantThree ? 0x24080003u // li t0,3
                                       : 0x30880000u | Mask,
          Lower | 0x10,
          0x2d020000u | Upper, // signed lower test; sltiu v0,t0,Upper
          0x1040000e,
          Wide ? 0x67291000u : 0x27291000u,
          Wide ? 0x000410f8u : 0x00041080u,
          Wide ? 0x0122102du : 0x01221021u,
          Wide ? 0xdc420000u : 0x8c420000u,
          0x00400008,
          0,
          0x03e00008,
          0x2402000a,
          0x03e00008,
          0x2402000b,
          0x03e00008,
          0x2402000c,
          0x03e00008,
          0x2402000d,
          0x03e00008,
          0x2402ffff,
      };
      auto Image = classicImage(A, Words);
      Image.LoadsAtLinkAddress = true;
      const unsigned Width = Image.getPointerSize();
      if (L == Layout::ShortFunction)
        Image.Symbols.push_back(Symbol::makeFunc(Image.Entry, 0x44));
      if (L == Layout::PatchedLastSlot)
        Image.BytePatchRanges.emplace_back(0x402000 + 3 * Width, 1);
      std::vector<uint8_t> Table;
      for (uint64_t Address : {0x401034, 0x40103c, 0x401044, 0x40104c})
        for (unsigned K = 0; K < Width; ++K)
          Table.push_back(uint8_t(
              Address >> (8 * (archLittleEndian(A) ? K : Width - K - 1))));
      fasttest::mapBytes(Image, ".rodata", 0x402000, SegmentFlags::Readable,
                         Table.data(), Table.data() + Table.size());
      return fasttest::decompile(Image, {{Image.Entry, "pick"}});
    };
    const auto All = Read(4, 0xff, 0x04800000); // bltz a0
    EXPECT_NE(All.find("case 3:"), std::string::npos) << All;
    EXPECT_EQ(All.find("runtime target"), std::string::npos) << All;
    const auto Two = Read(2, 0xff, 0x04800000);
    EXPECT_NE(Two.find("case 1:"), std::string::npos) << Two;
    EXPECT_EQ(Two.find("case 2:"), std::string::npos) << Two;
    const auto Positive = Read(4, 0xff, 0x18800000); // blez a0
    EXPECT_NE(Positive.find("case 3:"), std::string::npos) << Positive;
    EXPECT_EQ(Positive.find("case 0:"), std::string::npos) << Positive;
    const auto ClearSign = Read(4, 0x7f, 0x04800000);
    EXPECT_NE(ClearSign.find("case 3:"), std::string::npos) << ClearSign;
    EXPECT_EQ(ClearSign.find("runtime target"), std::string::npos) << ClearSign;

    // (a0 & 1) < 1 admits only the even slots below the signed bound.
    const auto Even = Read(4, 1, 0x04800000, 1);
    EXPECT_NE(Even.find("case 0:"), std::string::npos) << Even;
    EXPECT_NE(Even.find("case 2:"), std::string::npos) << Even;
    EXPECT_EQ(Even.find("case 1:"), std::string::npos) << Even;
    EXPECT_EQ(Even.find("case 3:"), std::string::npos) << Even;

    // A different register's guard is irrelevant. Here the unsigned
    // test on the sign bit alone keeps negative indices out.
    const auto Other = Read(4, 0x80, 0x04a00000, 1);
    EXPECT_NE(Other.find("case 3:"), std::string::npos) << Other;
    EXPECT_EQ(Other.find("runtime target"), std::string::npos) << Other;
    const auto Zero = Read(4, 0, 0x04800000);
    EXPECT_NE(Zero.find("case 3:"), std::string::npos) << Zero;

    const auto Nonzero = Read(4, 0xff, 0x10800000); // beqz a0
    EXPECT_NE(Nonzero.find("case 3:"), std::string::npos) << Nonzero;
    EXPECT_EQ(Nonzero.find("case 0:"), std::string::npos) << Nonzero;
    const auto OnlyZero = Read(4, 0xff, 0x14800000); // bnez a0
    EXPECT_NE(OnlyZero.find("case 0:"), std::string::npos) << OnlyZero;
    EXPECT_EQ(OnlyZero.find("case 1:"), std::string::npos) << OnlyZero;
    // Checking equality with 3 does not imply cases 0 through 2.
    const auto OnlyThree = Read(4, 0, 0x14880000, 4, Layout::ConstantThree);
    EXPECT_NE(OnlyThree.find("case 3:"), std::string::npos) << OnlyThree;
    EXPECT_EQ(OnlyThree.find("case 0:"), std::string::npos) << OnlyThree;
    EXPECT_EQ(OnlyThree.find("case 2:"), std::string::npos) << OnlyThree;

    const auto Dead = Read(0, 0xff, 0x14800000);
    EXPECT_EQ(Dead.find("switch ("), std::string::npos) << Dead;

    // A narrow set of cases still needs evidence for its highest slot.
    const auto Short = Read(4, 1, 0x04800000, 1, Layout::ShortFunction);
    EXPECT_EQ(Short.find("switch ("), std::string::npos) << Short;
    const auto Overrun = Read(153, 0xff, 0x04a00000, 4, Layout::ShortFunction);
    EXPECT_EQ(Overrun.find("switch ("), std::string::npos) << Overrun;
    if (isMIPSN32(A)) {
      const auto Patched =
          Read(4, 0xff, 0x18800000, 4, Layout::PatchedLastSlot);
      EXPECT_EQ(Patched.find("switch ("), std::string::npos) << Patched;
    }

    // A test on a different byte cannot bound the selector.
    const auto Different = Read(153, 0, 0x04800000, 4, Layout::AnotherByte);
    EXPECT_EQ(Different.find("switch ("), std::string::npos) << Different;

    // Masking away the sign bit admits negative indices if a different
    // register is checked or if only negative values reach the load.
    for (const auto &Open : {Read(4, 0x7f, 0x04a00000),    // bltz a1
                             Read(4, 0x7f, 0x04810000)}) { // bgez a0
      EXPECT_EQ(Open.find("switch ("), std::string::npos) << Open;
      EXPECT_NE(Open.find("runtime target"), std::string::npos) << Open;
    }
  }
}

// The call and the computed jump use different slots. A partial
// overwrite of the jump base rules out that assumption only.
TEST(FastMIPS, RechecksAStoredBaseAfterAnotherSlotFails) {
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL}) {
    SCOPED_TRACE(getArchName(A));
    const auto Read = [&](uint32_t Overwrite) {
      const uint32_t Words[] = {
          0x27bdffe0, 0xafbf001c, 0x273c2000, 0xafbc0010, // save gp
          0x27281000, 0xafa80014,                         // save table base
          0x8f990014, 0x0320f809, Overwrite,              // getpid()
          0x2c820004, 0x10400009, 0x00042080,             // default to 0x401050
          0x8fa80014, 0x00882021, 0x8c820000, 0x00400008, 0, // jr v0
          0x8fbf001c, 0x03e00008, 0x27bd0020,                // return
          0x8fbc0010, 0x8f990010, 0x0320f809, 0,             // abort()
          0x03e00008, 0,                                     // next
      };
      BinaryImage Image = classicImage(A, Words);
      Image.LoadsAtLinkAddress = true;
      const uint8_t Slots[32] = {};
      fasttest::mapBytes(Image, ".got", 0x403000,
                         SegmentFlags::Readable | SegmentFlags::Writable,
                         std::begin(Slots), std::end(Slots));
      fasttest::bindImport(Image, "abort", 0x403010);
      fasttest::bindImport(Image, "getpid", 0x403014);
      return fasttest::decompile(Image,
                                 {{0x401000, "branch"}, {0x401060, "next"}});
    };
    const auto One = Read(0xa7a60014);
    EXPECT_NE(One.find("runtime target"), std::string::npos) << One;
    EXPECT_NE(One.find("abort(); // does not return"), std::string::npos)
        << One;
    EXPECT_EQ(One.find("goto next"), std::string::npos) << One;
    const auto Other = Read(0xa7a60010);
    EXPECT_EQ(Other.find("abort(); // does not return"), std::string::npos)
        << Other;
  }
}

// The last function's call through a register is the last code of the image:
// nothing lies where it would come back to. The function's values show that it
// goes to abort, which ends its path. With one that comes back in the slot
// the function is left out for what its path reaches.
//
//   ends: addiu sp, sp, -24; sw ra, 20(sp); lui v0, 0x40;
//         lw t9, 0x2010(v0); jalr t9; nop
TEST(FastMIPS, EndsAPathAtTheCallThatEndsTheCode) {
  const uint8_t Text[] = {0xe8, 0xff, 0xbd, 0x27, 0x14, 0x00, 0xbf, 0xaf,
                          0x40, 0x00, 0x02, 0x3c, 0x10, 0x20, 0x59, 0x8c,
                          0x09, 0xf8, 0x20, 0x03, 0x00, 0x00, 0x00, 0x00};
  const uint8_t Slots[32] = {};
  const auto Read = [&](const char *Called) {
    BinaryImage Image;
    Image.Arch = Arch::MIPS32EL;
    Image.Bits = Bitness::Bits32;
    Image.Format = BinaryFormat::ELF;
    Image.LoadsAtLinkAddress = true;
    Image.Base = 0x400000;
    Image.Entry = 0x401000;
    fasttest::mapBytes(Image, ".text", 0x401000,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       std::begin(Text), std::end(Text));
    fasttest::mapBytes(Image, ".got", 0x402000,
                       SegmentFlags::Readable | SegmentFlags::Writable,
                       std::begin(Slots), std::end(Slots));
    fasttest::bindImport(Image, Called, 0x402010);
    return fasttest::decompile(Image, {{0x401000, "ends"}});
  };
  const std::string Ends = Read("abort");
  EXPECT_NE(functionText(Ends, "ends").find("abort(); // does not return"),
            std::string::npos)
      << Ends;
  const std::string Returns = Read("puts");
  EXPECT_NE(Returns.find("// ends at 0x401000 is left out: the path reaches "
                         "0x401018, which is not code"),
            std::string::npos)
      << Returns;
}

} // namespace

// A 64-bit switch goes through offsets as wide as an address from gp. Its
// guard bounds the index however the index's low word is taken: an
// argument's low word widened with zeros, a word made by a 32-bit addition
// and widened so, and a masked byte whose low word the guard reads
// widened with its sign.
TEST(FastMIPS, N32ReadsGPRelativeWordOffsetsAfterAFullRegisterGuard) {
  enum class Case {
    DelayScale,
    LocalScale,
    Reuse,
    Writable,
    Relocated,
    Truncated,
    OtherGuard,
    OtherBase,
    WrongScale,
    Unaligned,
    Patched,
    BadLast,
    Absolute,
    SeparateBases
  };
  for (Arch A : {Arch::MIPS64N32, Arch::MIPS64N32EL}) {
    SCOPED_TRACE(getArchName(A));
    for (Case C :
         {Case::DelayScale, Case::LocalScale, Case::Reuse, Case::Writable,
          Case::Relocated, Case::Truncated, Case::OtherGuard, Case::OtherBase,
          Case::WrongScale, Case::Unaligned, Case::Patched, Case::BadLast,
          Case::Absolute, Case::SeparateBases}) {
      SCOPED_TRACE(int(C));
      std::vector<uint32_t> Code = {
          0x273c3100,                // gp = t9 + 0x3100
          0x2c810003, 0x1020000c,    // sltiu at,a0,3; beqz at,default
          0x00041880,                // sll v1,a0,2
          0x03831821, 0x8c63ff00,    // addu v1,gp,v1; lw v1,-256(v1)
          0x007c1821, 0x00600008, 0, // addu v1,v1,gp; jr v1
          0x03e00008, 0x2402000a, 0x03e00008, 0x24020014,
          0x03e00008, 0x2402001e, 0x03e00008, 0x24020000};
      if (C == Case::Reuse)
        Code[8] = 0x24030001; // overwrites v1 after jr captures it
      if (C == Case::OtherGuard)
        Code[1] = 0x2ca10003; // test a1
      if (C == Case::OtherBase)
        Code[6] = 0x00651821; // add a1 instead of gp
      if (C == Case::WrongScale)
        Code[3] = 0x00041840;
      if (C == Case::Unaligned)
        ++Code[5];
      if (C == Case::LocalScale) {
        ++Code[2];
        Code.insert(Code.begin() + 3, 0);
      }
      if (C == Case::Absolute)
        Code[6] = 0; // the sign-extended load is the complete target
      if (C == Case::SeparateBases) {
        ++Code[2];
        Code[4] = 0x01031821;                      // addu v1,t0,v1
        Code[5] = 0x8c63fe00;                      // lw v1,-512(v1)
        Code.insert(Code.begin() + 4, 0x27283200); // addiu t0,t9,0x3200
      }
      auto Image = classicImage(A, Code);
      Image.LoadsAtLinkAddress = C == Case::Absolute;
      Image.MIPS->PICGP = 0x404100;
      const va_t Table = 0x404000;
      std::vector<uint8_t> Data;
      for (unsigned I = 0; I < 3; ++I) {
        if (C == Case::Truncated && I == 2)
          break;
        const va_t Target =
            Image.Entry + 0x24 + 8 * I +
            ((C == Case::LocalScale || C == Case::SeparateBases) ? 4 : 0);
        const uint32_t Word = C == Case::Absolute ? uint32_t(Target)
                              : C == Case::BadLast && I == 2
                                  ? 1
                                  : uint32_t(Target - *Image.MIPS->PICGP);
        for (unsigned J = 0; J < 4; ++J)
          Data.push_back(
              uint8_t(Word >> (8 * (archLittleEndian(A) ? J : 3 - J))));
      }
      fasttest::mapBytes(Image, ".rodata", Table,
                         C == Case::Writable
                             ? SegmentFlags::Readable | SegmentFlags::Writable
                             : SegmentFlags::Readable,
                         Data.data(), Data.data() + Data.size());
      if (C == Case::Relocated)
        Image.Relocations.emplace_back().Address = Table + 4;
      if (C == Case::Patched)
        Image.BytePatchRanges.emplace_back(Table + 5, 1);
      const auto Text = fasttest::decompile(Image, {{Image.Entry, "pick"}});
      const bool Complete = C == Case::DelayScale || C == Case::LocalScale ||
                            C == Case::Reuse || C == Case::Absolute ||
                            C == Case::SeparateBases;
      EXPECT_EQ(Text.find("switch (") != std::string::npos, Complete) << Text;
      if (Complete) {
        for (const char *Expected :
             {"case 0:", "case 1:", "case 2:", "return 0xa;", "return 0x14;",
              "return 0x1e;"})
          EXPECT_NE(Text.find(Expected), std::string::npos) << Text;
        EXPECT_EQ(Text.find("runtime jumps"), std::string::npos) << Text;
      }
    }
  }
}

TEST(FastMIPS, ReadsA64BitJumpTableOfOffsetsFromGP) {
  const std::string Text = decompile64();
  for (const char *Name : {"f_arg", "f_add", "f_byte"}) {
    const std::string Function = functionText(Text, Name);
    EXPECT_NE(Function.find("switch ("), std::string::npos) << Function;
    for (const char *Case : {"case 0:", "case 1:", "case 2:", "return 0xa;",
                             "return 0x14;", "return 0x1e;", "return 0;"})
      EXPECT_NE(Function.find(Case), std::string::npos) << Case << "\n"
                                                        << Function;
  }
  // The low word of a word a 32-bit operation made, widened with its sign,
  // is that word widened with zeros.
  const std::string Wide = functionText(Text, "f_wide");
  EXPECT_NE(Wide.find("return a0 - 4;"), std::string::npos) << Wide;
}

// FPXX code means the same under either FR mode, so the route reads it as
// FR=1, where a double is one register of eight bytes; a register of odd
// number is a register of its own under FR=1 and half of a pair under
// FR=0, so a function that names one is left out.
TEST(FastMIPS, ReadsFPXXCodeAsItsEvenRegistersMeanUnderEitherMode) {
  const std::string Text = decompileFPXX(5);
  EXPECT_NE(Text.find("2 functions, 1 left out"), std::string::npos) << Text;
  const std::string Twice = functionText(Text, "twice");
  EXPECT_NE(Twice.find("twice(double *a0)\n"), std::string::npos) << Text;
  EXPECT_NE(Twice.find("double u1 = *a0;"), std::string::npos) << Text;
  EXPECT_NE(Twice.find("return u1 + u1;"), std::string::npos) << Text;
  EXPECT_NE(Text.find("// odd at 0x401010 is left out: unlifted instruction "
                      "at 0x401010: lwc1"),
            std::string::npos)
      << Text;
  // Without a floating ABI the floating registers have no meaning to read,
  // and FPXX code that uses the odd single-precision registers means what
  // the mode makes it.
  const std::string Unknown = decompileFPXX(std::nullopt);
  EXPECT_NE(Unknown.find("2 functions, 2 left out"), std::string::npos)
      << Unknown;
  const std::string OddSingles = decompileFPXX(5, true);
  EXPECT_NE(OddSingles.find("2 functions, 2 left out"), std::string::npos)
      << OddSingles;
}

// n64 floating code at 0x401000, little-endian, of Release 2:
//
//   sum:     ldc1 $f0, 0($a0); ldc1 $f2, 8($a0); add.d $f0, $f0, $f2
//   fused:   madd.d $f0, $f12, $f13, $f14
//   whole:   trunc.w.d $f0, $f12; mfc1 $v0, $f0
//   rounded: round.l.d $f0, $f12; dmfc1 $v0, $f0
//   widened: mtc1 $a0, $f0; cvt.d.w $f0, $f0
//   sensed:  cfc1 $v0, $31; add.d $f0, $f12, $f13
//   negated: neg.d $f0, $f12
//   branchy: c.lt.d $f12, $f13; bc1t 1f; mov.d $f0, $f12;
//            add.d $f0, $f12, $f13; 1:
//   unknown: mtc1 $a0, $f0; sdc1 $f0, 0($a1)
//
// each then jr $ra; nop.
constexpr uint8_t FloatingCode[] = {
    0x00, 0x00, 0x80, 0xd4, 0x08, 0x00, 0x82, 0xd4, 0x00, 0x00, 0x22, 0x46,
    0x08, 0x00, 0xe0, 0x03, 0x00, 0x00, 0x00, 0x00, 0x21, 0x68, 0x8e, 0x4d,
    0x08, 0x00, 0xe0, 0x03, 0x00, 0x00, 0x00, 0x00, 0x0d, 0x60, 0x20, 0x46,
    0x00, 0x00, 0x02, 0x44, 0x08, 0x00, 0xe0, 0x03, 0x00, 0x00, 0x00, 0x00,
    0x08, 0x60, 0x20, 0x46, 0x00, 0x00, 0x22, 0x44, 0x08, 0x00, 0xe0, 0x03,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x84, 0x44, 0x21, 0x00, 0x80, 0x46,
    0x08, 0x00, 0xe0, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0xf8, 0x42, 0x44,
    0x00, 0x60, 0x2d, 0x46, 0x08, 0x00, 0xe0, 0x03, 0x00, 0x00, 0x00, 0x00,
    0x07, 0x60, 0x20, 0x46, 0x08, 0x00, 0xe0, 0x03, 0x00, 0x00, 0x00, 0x00,
    0x3c, 0x60, 0x2d, 0x46, 0x02, 0x00, 0x01, 0x45, 0x06, 0x60, 0x20, 0x46,
    0x00, 0x60, 0x2d, 0x46, 0x08, 0x00, 0xe0, 0x03, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x84, 0x44, 0x00, 0x00, 0xa0, 0xf4, 0x08, 0x00, 0xe0, 0x03,
    0x00, 0x00, 0x00, 0x00,
};

std::string decompileFloating(uint32_t ELFFlags = 0) {
  BinaryImage Image;
  Image.Arch = Arch::MIPS64EL;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  Image.MIPS.emplace();
  Image.MIPS->HasABIFlags = true;
  Image.MIPS->FPABI = 1;
  Image.MIPS->ELFFlags = ELFFlags;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(FloatingCode), std::end(FloatingCode));
  return fasttest::decompile(Image, {{0x401000, "sum"},
                                     {0x401014, "fused"},
                                     {0x401020, "whole"},
                                     {0x401030, "rounded"},
                                     {0x401040, "widened"},
                                     {0x401050, "sensed"},
                                     {0x401060, "negated"},
                                     {0x40106c, "branchy"},
                                     {0x401084, "unknown"}});
}

TEST(FastMIPS, ReadsFloatingInstructionsAsCOperationsWhereTheyMeanTheSame) {
  const std::string Text = decompileFloating();
  EXPECT_NE(Text.find("9 functions, 0 left out"), std::string::npos) << Text;
  const auto Has = [&](const char *Function, const char *Line) {
    EXPECT_NE(functionText(Text, Function).find(Line), std::string::npos)
        << Function << " lacks " << Line << "\n"
        << Text;
  };
  Has("sum", "return *(double *)a0 + *(double *)(a0 + 8);");
  // The product rounded before the sum.
  Has("fused", "return w13_0 * w14_0 + w12_0;");
  // Legacy code gives the largest integer for a NaN and every value out of
  // range, as no LowIR conversion does.
  Has("whole", "__neverd_mips_fp_trunc_w_d(w12_0);");
  Has("rounded", "__neverd_mips_fp_round_l_d(w12_0);");
  Has("widened", "return (double)(int32_t)a0;");
  // A function that reads FCSR sees the flags its floating instructions
  // raise, in their order.
  Has("sensed", "__neverd_mips_fp_add_d(w12_0, w13_0);");
  // Negation before Release 6 signals on a NaN, as C's never does.
  Has("negated", "__neverd_mips_fp_neg_d(w12_0)");
  // A branch on a comparison reads the condition code it writes.
  Has("branchy", "if (!(w12_0 < w13_0)) {");
  Has("branchy", "return w12_0 + w13_0;");
  // A word written to a floating register leaves its upper half
  // unpredictable: said where something reads it, and nowhere else.
  for (const char *Function : {"whole", "widened"})
    EXPECT_EQ(functionText(Text, Function).find("__neverd_mips_unpredictable"),
              std::string::npos)
        << Function << "\n"
        << Text;
  Has("unknown", "uint64_t u1 = __neverd_mips_unpredictable();");
  Has("unknown", "(uint64_t)(uint32_t)u1 << 32 | a0;");
  // Code of the 2008 NaN encoding saturates, as LowIR's conversions do.
  const std::string NaN2008 = decompileFloating(llvm::ELF::EF_MIPS_NAN2008);
  EXPECT_NE(
      functionText(NaN2008, "whole").find("return __saturate_int32(w12_0);"),
      std::string::npos)
      << NaN2008;
  EXPECT_NE(functionText(NaN2008, "rounded")
                .find("return __saturate_int64(__builtin_roundeven(w12_0));"),
            std::string::npos)
      << NaN2008;
}

// n64 code at 0x401000 of Release 2, every function but the last but one
// giving 0 where its branch is taken and 1 where it is not:
//
//   f_ule:     c.ule.s $f12, $f13; bc1f 1f; move $v0, $zero; li $v0, 1
//   f_code:    c.olt.d $fcc3, $f12, $f13; bc1t $fcc3, 1f; the same
//   f_un:      c.un.d $f12, $f13; bc1t 1f; the same
//   f_movt:    li $v0, 7; c.eq.d $f12, $f13; movt $v0, $a0, $fcc0
//   f_false:   c.f.d $f12, $f13; bc1t 1f; the same
//   f_word:    c.lt.d $f12, $f13; cfc1 $v0, $25
//   f_touched: cfc1 $v1, $31; c.lt.d $f12, $f13; bc1t 1f; the same
//   f_paired:  c.olt.ps $f12, $f14; bc1t 1f; the same
//
// each then 1: jr $ra; nop, in the order written.
constexpr uint8_t ConditionCode[] = {
    0x37, 0x60, 0x0d, 0x46, 0x02, 0x00, 0x00, 0x45, 0x25, 0x10, 0x00, 0x00,
    0x01, 0x00, 0x02, 0x24, 0x08, 0x00, 0xe0, 0x03, 0x00, 0x00, 0x00, 0x00,
    0x34, 0x63, 0x2d, 0x46, 0x02, 0x00, 0x0d, 0x45, 0x25, 0x10, 0x00, 0x00,
    0x01, 0x00, 0x02, 0x24, 0x08, 0x00, 0xe0, 0x03, 0x00, 0x00, 0x00, 0x00,
    0x31, 0x60, 0x2d, 0x46, 0x02, 0x00, 0x01, 0x45, 0x25, 0x10, 0x00, 0x00,
    0x01, 0x00, 0x02, 0x24, 0x08, 0x00, 0xe0, 0x03, 0x00, 0x00, 0x00, 0x00,
    0x07, 0x00, 0x02, 0x24, 0x32, 0x60, 0x2d, 0x46, 0x01, 0x10, 0x81, 0x00,
    0x08, 0x00, 0xe0, 0x03, 0x00, 0x00, 0x00, 0x00, 0x30, 0x60, 0x2d, 0x46,
    0x02, 0x00, 0x01, 0x45, 0x25, 0x10, 0x00, 0x00, 0x01, 0x00, 0x02, 0x24,
    0x08, 0x00, 0xe0, 0x03, 0x00, 0x00, 0x00, 0x00, 0x3c, 0x60, 0x2d, 0x46,
    0x00, 0xc8, 0x42, 0x44, 0x08, 0x00, 0xe0, 0x03, 0x00, 0x00, 0x00, 0x00,
    0x00, 0xf8, 0x43, 0x44, 0x3c, 0x60, 0x2d, 0x46, 0x02, 0x00, 0x01, 0x45,
    0x25, 0x10, 0x00, 0x00, 0x01, 0x00, 0x02, 0x24, 0x08, 0x00, 0xe0, 0x03,
    0x00, 0x00, 0x00, 0x00, 0x34, 0x60, 0xce, 0x46, 0x02, 0x00, 0x01, 0x45,
    0x25, 0x10, 0x00, 0x00, 0x01, 0x00, 0x02, 0x24, 0x08, 0x00, 0xe0, 0x03,
    0x00, 0x00, 0x00, 0x00,
};

std::string decompileConditions() {
  BinaryImage Image;
  Image.Arch = Arch::MIPS64EL;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  Image.MIPS.emplace();
  Image.MIPS->HasABIFlags = true;
  Image.MIPS->FPABI = 1;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(ConditionCode), std::end(ConditionCode));
  return fasttest::decompile(Image, {{0x401000, "f_ule"},
                                     {0x401018, "f_code"},
                                     {0x401030, "f_un"},
                                     {0x401048, "f_movt"},
                                     {0x40105c, "f_false"},
                                     {0x401074, "f_word"},
                                     {0x401084, "f_touched"},
                                     {0x4010a0, "f_paired"}});
}

// A comparison writes the condition code it names, as the comparison of
// its operands that its condition's bits say: unordered, equal and less;
// a branch, a conditional move and a read of FCCR read the codes. A
// function that also reads FCSR keeps every floating instruction, the
// comparisons with it.
TEST(FastMIPS, ReadsAComparisonAsTheConditionCodeItWrites) {
  const std::string Text = decompileConditions();
  const auto Has = [&](const char *Function, const char *Line) {
    EXPECT_NE(functionText(Text, Function).find(Line), std::string::npos)
        << Function << " lacks " << Line << "\n"
        << Text;
  };
  // Unordered, less or equal: not greater.
  Has("f_ule", "if (!(__builtin_bit_cast(float, (uint32_t)w13_0) < "
               "__builtin_bit_cast(float, (uint32_t)w12_0))) {");
  Has("f_code", "if (!(w12_0 < w13_0)) {");
  Has("f_un", "if (!__builtin_isnan(w12_0) && !__builtin_isnan(w13_0)) {");
  Has("f_movt", "uint64_t u1 = 7;\n    if (w12_0 == w13_0) u1 = a0;\n"
                "    return u1;");
  Has("f_false", "return 1;");
  // FCCR whole: the code the comparison wrote, and the codes the function
  // was entered with.
  Has("f_word", "return w12_0 < w13_0 | (fcc1 & 1) << 1 | ");
  for (const char *Name : {"f_ule", "f_code", "f_un", "f_movt", "f_false"}) {
    const std::string Function = functionText(Text, Name);
    EXPECT_EQ(Function.find("__neverd_mips"), std::string::npos) << Function;
    EXPECT_EQ(Function.find("fcc"), std::string::npos) << Function;
  }
  // A function that reads FCSR, or has a paired-single comparison, which
  // writes two codes, keeps every floating instruction.
  Has("f_touched", "__neverd_mips_fp_c_lt_d(0, w12_0, w13_0);");
  Has("f_touched", "__neverd_mips_cfc1(0x19);");
  Has("f_paired", "__neverd_mips_fp_c_olt_ps(0, w12_0, w14_0);");
  Has("f_paired", "__neverd_mips_cfc1(0x19);");
}

// n64 floating code of Release 6 at 0x401000, little-endian:
//
//   fused6:    mov.d $f0, $f14; maddf.d $f0, $f12, $f13
//   lessened6: mov.d $f0, $f14; msubf.d $f0, $f12, $f13
//   ordered6:  cmp.lt.d $f0, $f12, $f13
//   whole6:    trunc.w.d $f0, $f12; mfc1 $v0, $f0
//
// each then jr $ra; nop.
constexpr uint8_t Release6FloatingCode[] = {
    0x06, 0x70, 0x20, 0x46, 0x18, 0x60, 0x2d, 0x46, 0x09, 0x00, 0xe0, 0x03,
    0x00, 0x00, 0x00, 0x00, 0x06, 0x70, 0x20, 0x46, 0x19, 0x60, 0x2d, 0x46,
    0x09, 0x00, 0xe0, 0x03, 0x00, 0x00, 0x00, 0x00, 0x04, 0x60, 0xad, 0x46,
    0x09, 0x00, 0xe0, 0x03, 0x00, 0x00, 0x00, 0x00, 0x0d, 0x60, 0x20, 0x46,
    0x00, 0x00, 0x02, 0x44, 0x09, 0x00, 0xe0, 0x03, 0x00, 0x00, 0x00, 0x00,
};

TEST(FastMIPS, ReadsRelease6MultiplyAddsFusedAndKeepsItsComparisons) {
  BinaryImage Image;
  Image.Arch = Arch::MIPS64EL;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  Image.MIPS.emplace();
  Image.MIPS->HasABIFlags = true;
  Image.MIPS->FPABI = 1;
  Image.MIPS->ISARevision = 6;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Release6FloatingCode),
                     std::end(Release6FloatingCode));
  const std::string Text = fasttest::decompile(Image, {{0x401000, "fused6"},
                                                       {0x401010, "lessened6"},
                                                       {0x401020, "ordered6"},
                                                       {0x40102c, "whole6"}});
  EXPECT_NE(Text.find("4 functions, 0 left out"), std::string::npos) << Text;
  // Release 6 code uses the 2008 NaN encoding.
  EXPECT_NE(
      functionText(Text, "whole6").find("return __saturate_int32(w12_0);"),
      std::string::npos)
      << Text;
  EXPECT_NE(functionText(Text, "fused6")
                .find("return __builtin_fma(w12_0, w13_0, w14_0);"),
            std::string::npos)
      << Text;
  EXPECT_NE(functionText(Text, "lessened6")
                .find("return __builtin_fma(-w12_0, w13_0, w14_0);"),
            std::string::npos)
      << Text;
  // Release 6's comparisons take the integer formats.
  EXPECT_NE(functionText(Text, "ordered6")
                .find("__neverd_mips_fp_cmp_lt_d(w12_0, w13_0)"),
            std::string::npos)
      << Text;
}

// Each table reveals one more jump. Proving the call that supplies the
// index must leave the full number of table discoveries available.
TEST(FastMIPS, CountsOnlyNewTableEdgesAgainstTheTableLimit) {
  const auto Read = [](unsigned Count) {
    std::vector<uint32_t> Words = {
        0x27bdffe0, 0xafbf001c, 0x273c2000, 0xafbc0010,
        0x8f990018, 0x0320f809, 0,          // getppid()
        0x10000001, 0,          0x8fbc0010, // reload gp
        0x8f990010, 0x0320f809, 0,          // getpid()
    };
    std::vector<uint8_t> Table;
    const auto Address = [&] {
      return 0x401000u + 4 * static_cast<uint32_t>(Words.size());
    };
    constexpr unsigned JumpWords = 8;
    const uint32_t Other = Address() + Count * JumpWords * 4 + 12;
    for (unsigned I = 0; I < Count; ++I) {
      const uint32_t Jump[] = {
          0x30440001, 0x00042080,          // a0 = (v0 & 1) << 2
          0x3c030040, 0x24632000u + 8 * I, // this table
          0x00832021, 0x8c830000,          0x00600008, 0,
      };
      static_assert(std::size(Jump) == JumpWords);
      Words.insert(Words.end(), std::begin(Jump), std::end(Jump));
      for (uint32_t Target : {Address(), Other})
        for (unsigned K = 0; K < 4; ++K)
          Table.push_back(uint8_t(Target >> (8 * K)));
    }
    const uint32_t Exit[] = {
        0x24020001, 0x10000002, 0, // return 1
        0x24020000,                // other: return 0
        0x8fbf001c, 0x03e00008, 0x27bd0020,
    };
    Words.insert(Words.end(), std::begin(Exit), std::end(Exit));
    auto Image = classicImage(Arch::MIPS32EL, Words);
    Image.LoadsAtLinkAddress = true;
    fasttest::mapBytes(Image, ".rodata", 0x402000, SegmentFlags::Readable,
                       Table.data(), Table.data() + Table.size());
    const uint8_t Slots[32] = {};
    fasttest::mapBytes(Image, ".got", 0x403000,
                       SegmentFlags::Readable | SegmentFlags::Writable,
                       std::begin(Slots), std::end(Slots));
    fasttest::bindImport(Image, "getpid", 0x403010);
    fasttest::bindImport(Image, "getppid", 0x403018);
    return fasttest::decompile(Image, {{Image.Entry, "pick"}});
  };
  const auto Full = Read(fast::limits::kMaxJumpTableRounds);
  EXPECT_NE(Full.find("getpid()"), std::string::npos) << Full;
  EXPECT_NE(Full.find("switch ("), std::string::npos) << Full;
  EXPECT_EQ(Full.find("runtime target"), std::string::npos) << Full;
  const auto TooMany = Read(fast::limits::kMaxJumpTableRounds + 1);
  EXPECT_NE(TooMany.find("its jump tables kept naming new code"),
            std::string::npos)
      << TooMany;
}

// Each predecessor bounds its own choice of index. A zero test of the
// joined register carries that predicate. The larger bound must fit.
TEST(FastMIPS, ReadsJumpTableBoundsFromBothIncomingPredicates) {
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    SCOPED_TRACE(getArchName(A));
    const bool Wide = isMIPS64(A);
    const auto Read = [&](uint32_t Second) {
      const uint32_t Words[] = {
          0x10a00003,
          0, // beqz a1,second
          0x10000003,
          0x2c820004, // b join; sltiu v0,a0,4
          0x00c02025,
          Second,                           // second: move a0,a2; sltiu v0,a0,4
          0x1040000f,                       // join: beqz v0,other
          Wide ? 0x000420f8u : 0x00042080u, // scale a0 in the slot
          0x3c020040,
          0x24422000,
          Wide ? 0x0082202du : 0x00822021u,
          Wide ? 0xdc820000u : 0x8c820000u,
          0x00400008,
          0,
          0x03e00008,
          0x2402000a, // 401038
          0x03e00008,
          0x2402000b,
          0x03e00008,
          0x2402000c,
          0x03e00008,
          0x2402000d,
          0x03e00008,
          0x24020000, // other
      };
      auto Image = classicImage(A, Words);
      std::vector<uint8_t> Table;
      const unsigned Width = Wide ? 8 : 4;
      for (uint64_t Target : {0x401038, 0x401040, 0x401048, 0x401050})
        for (unsigned K = 0; K < Width; ++K)
          Table.push_back(uint8_t(
              Target >> (8 * (archLittleEndian(A) ? K : Width - 1 - K))));
      fasttest::mapBytes(Image, ".rodata", 0x402000, SegmentFlags::Readable,
                         Table.data(), Table.data() + Table.size());
      return fasttest::decompile(Image, {{0x401000, "pick"}});
    };
    for (uint32_t Limit : {0x2c820004u, 0x2c820002u}) {
      const auto Exact = Read(Limit);
      EXPECT_NE(Exact.find("switch ("), std::string::npos) << Exact;
      EXPECT_NE(Exact.find("case 3:"), std::string::npos) << Exact;
      EXPECT_EQ(Exact.find("runtime target"), std::string::npos) << Exact;
    }
    // Another register, a constant, and signed order.
    for (uint32_t Other : {0x2ca20004u, 0x24020001u, 0x28820004u}) {
      const auto Unproved = Read(Other);
      EXPECT_EQ(Unproved.find("switch ("), std::string::npos) << Unproved;
      EXPECT_NE(Unproved.find("runtime target"), std::string::npos) << Unproved;
    }
    const auto TooLarge = Read(0x2c820005);
    EXPECT_EQ(TooLarge.find("switch ("), std::string::npos) << TooLarge;
    EXPECT_NE(TooLarge.find(Wide ? "an entry of its jump table at 0x402020"
                                 : "an entry of its jump table at 0x402010"),
              std::string::npos)
        << TooLarge;
  }
}

// GCC fills the delay slot of the branch that guards a jump table with the
// shift that scales the index: the jump's block adds the offset alone. The
// table is read with the index the guard bounds, the offset over four.
TEST(FastMIPS, ReadsAJumpTableWhoseIndexADelaySlotScales) {
  constexpr uint32_t Words[] = {
      0x2c820004, // 0x401000 pick: sltu $v0, $a0, 4
      0x1040000f, //   beqz $v0, other
      0x00042080, //   sll $a0, $a0, 2
      0x3c020040, //   lui $v0, 0x40
      0x24422000, //   addiu $v0, $v0, 0x2000
      0x00822021, //   addu $a0, $a0, $v0
      0x8c820000, //   lw $v0, 0($a0)
      0x00400008, //   jr $v0
      0x00000000, //   nop
      0x03e00008, // 0x401024: jr $ra
      0x2402000a, //   li $v0, 10
      0x03e00008, // 0x40102c: jr $ra
      0x2402000b, //   li $v0, 11
      0x03e00008, // 0x401034: jr $ra
      0x2402000c, //   li $v0, 12
      0x03e00008, // 0x40103c: jr $ra
      0x2402000d, //   li $v0, 13
      0x03e00008, // other: jr $ra
      0x24020000, //   li $v0, 0
  };
  constexpr uint32_t Table[] = {0x401024, 0x40102c, 0x401034, 0x40103c};
  const auto Bytes = [](const auto &Values) {
    std::vector<uint8_t> Out;
    for (uint32_t Value : Values)
      for (unsigned K = 0; K < 4; ++K)
        Out.push_back(static_cast<uint8_t>(Value >> (8 * K)));
    return Out;
  };
  const std::vector<uint8_t> Code = Bytes(Words), Data = Bytes(Table);
  BinaryImage Image;
  Image.Arch = Arch::MIPS32EL;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Code.data(), Code.data() + Code.size());
  fasttest::mapBytes(Image, ".rodata", 0x402000, SegmentFlags::Readable,
                     Data.data(), Data.data() + Data.size());
  const std::string Out = fasttest::decompile(Image, {{0x401000, "pick"}});
  const std::string Text = functionText(Out, "pick");
  EXPECT_NE(Text.find("switch (a0 >> 2) {"), std::string::npos) << Out;
  EXPECT_NE(Text.find("case 3:\n        return 0xd;"), std::string::npos)
      << Out;
  EXPECT_EQ(Text.find("runtime target"), std::string::npos) << Out;
}

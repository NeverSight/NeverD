//===- FastAArch64Tests.cpp - Fast decompile route on AArch64 -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The fast decompile route on a small hand-assembled AArch64 image: what
/// differs there from x86-64. A call leaves its return address in a
/// register, which may be signed; a load or store may take its address from
/// two registers; a result may go to an address passed in a register of
/// its own; the stack guard is a variable of another image; and a jump
/// table counts instructions.
///
//===----------------------------------------------------------------------===//

#include "../../lib/fast/FastExplore.h"
#include "../../lib/fast/FastRegisters.h"
#include "../lift/language/GoRuntimeEHTestsDetail.h"
#include "FastTestImage.h"

#include "neverd/fast/Limits.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/ExecutableCodeOwnerIndex.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/Parallel.h"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;
using fasttest::functionText;

namespace {

// The image's code, at 0x401000:
//
//   add_one:    add w0, w0, #1; ret
//   keeps:      paciasp; stp x29, x30, [sp, #-32]!; mov x29, sp;
//               str x19, [sp, #16]; mov x19, x1; bl add_one;
//               add x0, x0, x19; ldr x19, [sp, #16];
//               ldp x29, x30, [sp], #32; autiasp; ret
//   indexed:    ldrb w3, [x0, w1, uxtw]; ldrsw x4, [x0, x1, lsl #2];
//               str w2, [x0, x1, lsl #2]; add x0, x3, x4; ret
//   fill:       mov w9, #7; str x9, [x8]; str x0, [x8, #8]; ret
//   make:       stp x29, x30, [sp, #-32]!; mov x29, sp; add x8, sp, #16;
//               bl fill; ldr x0, [sp, #16]; ldp x29, x30, [sp], #32; ret
//   guarded:    sub sp, sp, #32; stp x29, x30, [sp, #16]; add x29, sp, #16;
//               adrp x8, guard_slot; ldr x8, [x8, :lo12:guard_slot];
//               ldr x8, [x8]; str x8, [sp, #8]; cbnz w0, other;
//               mov w0, #7; b out
//               other: mov w0, #9
//               out: adrp x8, guard_slot; ldr x8, [x8, :lo12:guard_slot];
//                    ldr x8, [x8]; ldr x9, [sp, #8]; cmp x8, x9; b.ne fail;
//                    ldp x29, x30, [sp, #16]; add sp, sp, #32; ret
//               fail: bl fail_stub
//   half:       adrp x0, number; ldr d0, [x0, :lo12:number]; ret
//   classify:   cmp w0, #3; b.hi other; mov w8, w0; adrp x9, table;
//               add x9, x9, :lo12:table; adr x10, case0;
//               ldrb w11, [x9, x8]; add x10, x10, x11, lsl #2; br x10
//               four cases: mov w0, #10/#20/#30/#40; ret
//               other: mov w0, wzr; ret
//   pick:       cmp w0, #2; b.hi other; adrp x1, offsets;
//               add x1, x1, :lo12:offsets; ldrb w0, [x1, w0, uxtw];
//               adr x1, case1; add x0, x1, w0, sxtb #2; br x0
//               three cases: mov w0, #1/#2/#3; ret
//               other: mov w0, wzr; ret
//   fail_stub:  adrp x16, fail_slot; ldr x17, [x16, :lo12:fail_slot];
//               add x16, x16, :lo12:fail_slot; br x17
//   many:       fmov d0, x1; fmov d1, x1; and so on to fmov d31, x1; ret
//   after:      fmov d31, x1; fmov d30, x1; add w0, w0, #2; ret
//   format:     sub sp, sp, #0x100; stp x2, x3, [sp, #0xc0];
//               stp x4, x5, [sp, #0xd0]; stp x6, x7, [sp, #0xe0];
//               stp q0, q1, [sp]; stp q2, q3, [sp, #0x20];
//               stp q4, q5, [sp, #0x40]; stp q6, q7, [sp, #0x60];
//               add x8, sp, #0x100; str x8, [sp, #0x90];
//               add x8, sp, #0xf0; str x8, [sp, #0x98];
//               add x8, sp, #0x80; str x8, [sp, #0xa0];
//               mov w8, #-48; str w8, [sp, #0xa8];
//               mov w8, #-128; str w8, [sp, #0xac];
//               ldr x8, [sp, #0x90]; ldr x8, [x8]; add x0, x8, x1;
//               add sp, sp, #0x100; ret
//
// its read-only data, at 0x402000: the table of classify, four counts of
// instructions from its first case; the offsets of pick, three signed
// counts from its second case; and the number 0.5. At 0x403000 lie the
// slots the loader binds to the imports __stack_chk_guard and
// __stack_chk_fail.
constexpr uint8_t Code[] = {
    0x00, 0x04, 0x00, 0x11, 0xc0, 0x03, 0x5f, 0xd6, 0x1f, 0x20, 0x03, 0xd5,
    0x1f, 0x20, 0x03, 0xd5, 0x3f, 0x23, 0x03, 0xd5, 0xfd, 0x7b, 0xbe, 0xa9,
    0xfd, 0x03, 0x00, 0x91, 0xf3, 0x0b, 0x00, 0xf9, 0xf3, 0x03, 0x01, 0xaa,
    0xf7, 0xff, 0xff, 0x97, 0x00, 0x00, 0x13, 0x8b, 0xf3, 0x0b, 0x40, 0xf9,
    0xfd, 0x7b, 0xc2, 0xa8, 0xbf, 0x23, 0x03, 0xd5, 0xc0, 0x03, 0x5f, 0xd6,
    0x1f, 0x20, 0x03, 0xd5, 0x03, 0x48, 0x61, 0x38, 0x04, 0x78, 0xa1, 0xb8,
    0x02, 0x78, 0x21, 0xb8, 0x60, 0x00, 0x04, 0x8b, 0xc0, 0x03, 0x5f, 0xd6,
    0x1f, 0x20, 0x03, 0xd5, 0x1f, 0x20, 0x03, 0xd5, 0x1f, 0x20, 0x03, 0xd5,
    0xe9, 0x00, 0x80, 0x52, 0x09, 0x01, 0x00, 0xf9, 0x00, 0x05, 0x00, 0xf9,
    0xc0, 0x03, 0x5f, 0xd6, 0xfd, 0x7b, 0xbe, 0xa9, 0xfd, 0x03, 0x00, 0x91,
    0xe8, 0x43, 0x00, 0x91, 0xf9, 0xff, 0xff, 0x97, 0xe0, 0x0b, 0x40, 0xf9,
    0xfd, 0x7b, 0xc2, 0xa8, 0xc0, 0x03, 0x5f, 0xd6, 0x1f, 0x20, 0x03, 0xd5,
    0xff, 0x83, 0x00, 0xd1, 0xfd, 0x7b, 0x01, 0xa9, 0xfd, 0x43, 0x00, 0x91,
    0x08, 0x00, 0x00, 0xd0, 0x08, 0x01, 0x40, 0xf9, 0x08, 0x01, 0x40, 0xf9,
    0xe8, 0x07, 0x00, 0xf9, 0x60, 0x00, 0x00, 0x35, 0xe0, 0x00, 0x80, 0x52,
    0x02, 0x00, 0x00, 0x14, 0x20, 0x01, 0x80, 0x52, 0x08, 0x00, 0x00, 0xd0,
    0x08, 0x01, 0x40, 0xf9, 0x08, 0x01, 0x40, 0xf9, 0xe9, 0x07, 0x40, 0xf9,
    0x1f, 0x01, 0x09, 0xeb, 0x81, 0x00, 0x00, 0x54, 0xfd, 0x7b, 0x41, 0xa9,
    0xff, 0x83, 0x00, 0x91, 0xc0, 0x03, 0x5f, 0xd6, 0x2c, 0x00, 0x00, 0x94,
    0x1f, 0x20, 0x03, 0xd5, 0x1f, 0x20, 0x03, 0xd5, 0x1f, 0x20, 0x03, 0xd5,
    0x00, 0x00, 0x00, 0xb0, 0x00, 0x04, 0x40, 0xfd, 0xc0, 0x03, 0x5f, 0xd6,
    0x1f, 0x20, 0x03, 0xd5, 0x1f, 0x0c, 0x00, 0x71, 0x08, 0x02, 0x00, 0x54,
    0xe8, 0x03, 0x00, 0x2a, 0x1f, 0x20, 0x03, 0xd5, 0x89, 0x77, 0x00, 0x10,
    0x8a, 0x00, 0x00, 0x10, 0x2b, 0x69, 0x68, 0x38, 0x4a, 0x09, 0x0b, 0x8b,
    0x40, 0x01, 0x1f, 0xd6, 0x40, 0x01, 0x80, 0x52, 0xc0, 0x03, 0x5f, 0xd6,
    0x80, 0x02, 0x80, 0x52, 0xc0, 0x03, 0x5f, 0xd6, 0xc0, 0x03, 0x80, 0x52,
    0xc0, 0x03, 0x5f, 0xd6, 0x00, 0x05, 0x80, 0x52, 0xc0, 0x03, 0x5f, 0xd6,
    0xe0, 0x03, 0x1f, 0x2a, 0xc0, 0x03, 0x5f, 0xd6, 0x1f, 0x20, 0x03, 0xd5,
    0x1f, 0x08, 0x00, 0x71, 0xa8, 0x01, 0x00, 0x54, 0x01, 0x00, 0x00, 0xb0,
    0x21, 0x10, 0x00, 0x91, 0x20, 0x48, 0x60, 0x38, 0xa1, 0x00, 0x00, 0x10,
    0x20, 0x88, 0x20, 0x8b, 0x00, 0x00, 0x1f, 0xd6, 0x20, 0x00, 0x80, 0x52,
    0xc0, 0x03, 0x5f, 0xd6, 0x40, 0x00, 0x80, 0x52, 0xc0, 0x03, 0x5f, 0xd6,
    0x60, 0x00, 0x80, 0x52, 0xc0, 0x03, 0x5f, 0xd6, 0xe0, 0x03, 0x1f, 0x2a,
    0xc0, 0x03, 0x5f, 0xd6, 0x10, 0x00, 0x00, 0xd0, 0x11, 0x06, 0x40, 0xf9,
    0x10, 0x22, 0x00, 0x91, 0x20, 0x02, 0x1f, 0xd6, 0x20, 0x00, 0x67, 0x9e,
    0x21, 0x00, 0x67, 0x9e, 0x22, 0x00, 0x67, 0x9e, 0x23, 0x00, 0x67, 0x9e,
    0x24, 0x00, 0x67, 0x9e, 0x25, 0x00, 0x67, 0x9e, 0x26, 0x00, 0x67, 0x9e,
    0x27, 0x00, 0x67, 0x9e, 0x28, 0x00, 0x67, 0x9e, 0x29, 0x00, 0x67, 0x9e,
    0x2a, 0x00, 0x67, 0x9e, 0x2b, 0x00, 0x67, 0x9e, 0x2c, 0x00, 0x67, 0x9e,
    0x2d, 0x00, 0x67, 0x9e, 0x2e, 0x00, 0x67, 0x9e, 0x2f, 0x00, 0x67, 0x9e,
    0x30, 0x00, 0x67, 0x9e, 0x31, 0x00, 0x67, 0x9e, 0x32, 0x00, 0x67, 0x9e,
    0x33, 0x00, 0x67, 0x9e, 0x34, 0x00, 0x67, 0x9e, 0x35, 0x00, 0x67, 0x9e,
    0x36, 0x00, 0x67, 0x9e, 0x37, 0x00, 0x67, 0x9e, 0x38, 0x00, 0x67, 0x9e,
    0x39, 0x00, 0x67, 0x9e, 0x3a, 0x00, 0x67, 0x9e, 0x3b, 0x00, 0x67, 0x9e,
    0x3c, 0x00, 0x67, 0x9e, 0x3d, 0x00, 0x67, 0x9e, 0x3e, 0x00, 0x67, 0x9e,
    0x3f, 0x00, 0x67, 0x9e, 0xc0, 0x03, 0x5f, 0xd6, 0x1f, 0x20, 0x03, 0xd5,
    0x1f, 0x20, 0x03, 0xd5, 0x1f, 0x20, 0x03, 0xd5, 0x3f, 0x00, 0x67, 0x9e,
    0x3e, 0x00, 0x67, 0x9e, 0x00, 0x08, 0x00, 0x11, 0xc0, 0x03, 0x5f, 0xd6,
    0xff, 0x03, 0x04, 0xd1, 0xe2, 0x0f, 0x0c, 0xa9, 0xe4, 0x17, 0x0d, 0xa9,
    0xe6, 0x1f, 0x0e, 0xa9, 0xe0, 0x07, 0x00, 0xad, 0xe2, 0x0f, 0x01, 0xad,
    0xe4, 0x17, 0x02, 0xad, 0xe6, 0x1f, 0x03, 0xad, 0xe8, 0x03, 0x04, 0x91,
    0xe8, 0x4b, 0x00, 0xf9, 0xe8, 0xc3, 0x03, 0x91, 0xe8, 0x4f, 0x00, 0xf9,
    0xe8, 0x03, 0x02, 0x91, 0xe8, 0x53, 0x00, 0xf9, 0xe8, 0x05, 0x80, 0x12,
    0xe8, 0xab, 0x00, 0xb9, 0xe8, 0x0f, 0x80, 0x12, 0xe8, 0xaf, 0x00, 0xb9,
    0xe8, 0x4b, 0x40, 0xf9, 0x08, 0x01, 0x40, 0xf9, 0x00, 0x01, 0x01, 0x8b,
    0xff, 0x03, 0x04, 0x91, 0xc0, 0x03, 0x5f, 0xd6,
};
constexpr uint8_t ReadOnly[] = {
    0x00, 0x02, 0x04, 0x06, 0xfe, 0x00, 0x02, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xe0, 0x3f,
};

constexpr va_t AddOne = 0x401000, Keeps = 0x401010, Indexed = 0x401040,
               Fill = 0x401060, Make = 0x401070, Guarded = 0x401090,
               Half = 0x4010f0, Classify = 0x401100, Pick = 0x401150,
               FailStub = 0x401190, Many = 0x4011a0, After = 0x401230,
               Format = 0x401240;

/// The slots bound to __stack_chk_guard and __stack_chk_fail.
constexpr va_t GuardSlot = 0x403000, FailureSlot = 0x403008;

BinaryImage fixtureImage() {
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = AddOne;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  fasttest::mapBytes(Image, ".rodata", 0x402000, SegmentFlags::Readable,
                     std::begin(ReadOnly), std::end(ReadOnly));
  static constexpr uint8_t Slots[16] = {};
  fasttest::mapBytes(Image, ".got", GuardSlot,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Slots), std::end(Slots));
  fasttest::bindImport(Image, "__stack_chk_guard", GuardSlot);
  fasttest::bindImport(Image, "__stack_chk_fail", FailureSlot);
  return Image;
}

std::vector<std::pair<va_t, std::string>> fixtureFunctions() {
  return {{AddOne, "add_one"},     {Keeps, "keeps"},       {Indexed, "indexed"},
          {Fill, "fill"},          {Make, "make"},         {Guarded, "guarded"},
          {Half, "half"},          {Classify, "classify"}, {Pick, "pick"},
          {FailStub, "fail_stub"}, {Many, "many"},         {After, "after"},
          {Format, "format"}};
}

std::string decompile() {
  return fasttest::decompile(fixtureImage(), fixtureFunctions());
}

TEST(FastAArch64, OnlyAVerifiedKernelWarningResumesInsideItsFunction) {
  constexpr va_t Warn = 0x401000, Bug = Warn + 16, Last = Bug + 16;
  uint8_t Code[48]{};
  size_t Offset = 0;
  for (uint32_t Word :
       {// Three identical BRKs. Only the first has a warning record
        // and an instruction to resume at inside the function.
        0xd503245fu, kAArch64LinuxBugWord, 0xd2800560u, 0xd65f03c0u,
        0xd503245fu, kAArch64LinuxBugWord, 0xd2800520u, 0xd65f03c0u,
        0xd503245fu, kAArch64LinuxBugWord, 0xd28005a0u, 0xd65f03c0u}) {
    writeLE<uint32_t>(Code + Offset, Word);
    Offset += 4;
  }
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::Raw;
  Image.Entry = Warn;
  fasttest::mapBytes(Image, ".text", Warn,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  Kernel->WarningSites = {Warn + 4, Last + 4};
  Kernel->FatalBugSites = {Bug + 4};
  Kernel->BugTableStart = Warn + 0x1000;
  Kernel->BugTableSize = 24;
  Image.AArch64LinuxKernel = Kernel;
  const auto Decode = [&] {
    return fasttest::decompile(Image, {{Warn, "warn_site"},
                                       {Bug, "bug_site"},
                                       {Last, "last_site"},
                                       {Last + 8, "next"}});
  };
  const auto Text = Decode();
  const auto Live = fasttest::functionText(Text, "warn_site");
  EXPECT_NE(Live.find("brk #0x800"), std::string::npos) << Text;
  EXPECT_EQ(Live.find("execution stops here"), std::string::npos) << Text;
  EXPECT_TRUE(Live.find("return 43;") != std::string::npos ||
              Live.find("return 0x2b;") != std::string::npos)
      << Text;
  for (const auto Name : {"bug_site", "last_site"}) {
    const auto Dead = fasttest::functionText(Text, Name);
    EXPECT_NE(Dead.find("execution stops here"), std::string::npos) << Text;
    EXPECT_EQ(Dead.find("return "), std::string::npos) << Text;
  }
  for (va_t Edited : {Warn + 4, Kernel->BugTableStart}) {
    Image.BytePatchRanges.clear();
    Image.BytePatchRanges.emplace_back(Edited, 4);
    const auto Changed = fasttest::functionText(Decode(), "warn_site");
    EXPECT_NE(Changed.find("execution stops here"), std::string::npos)
        << Changed;
  }
}

TEST(FastAArch64, KernelSVEListingKeepsPhysicalStateAndLineAddresses) {
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::Raw;
  Image.Entry = 0x4000;
  Image.AArch64LinuxKernel = std::make_shared<AArch64LinuxKernelMetadata>();
  std::vector<uint8_t> Bytes;
  const auto Emit = [&](uint32_t Word) {
    for (unsigned I = 0; I != 4; ++I)
      Bytes.push_back(static_cast<uint8_t>(Word >> (I * 8)));
  };
  Emit(0xd503245f); // bti c
  for (unsigned Z = 0; Z != 32; ++Z)
    Emit(0x85804000 | ((Z & 7) << 10) | ((Z >> 3) << 16) | Z);
  Emit(0xb4000062); // cbz x2, .+12
  Emit(0x85800000); // ldr p0, [x0]
  Emit(0x25289000); // wrffr p0.b
  for (unsigned P = 0; P != 16; ++P)
    Emit(0x85be0000 | ((P & 7) << 10) | ((P >> 3) << 16) | P);
  Emit(0xd65f03c0);
  fasttest::mapBytes(Image, ".text", Image.Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Bytes.data(), Bytes.data() + Bytes.size());
  const std::vector<std::pair<va_t, std::string>> Listed{
      {Image.Entry, "reload_context"}};
  fast::FastDecompileOutput Whole;
  auto Error = fast::fastDecompileFunctions(Image, Listed, Whole);
  ASSERT_FALSE(static_cast<bool>(Error)) << llvm::toString(std::move(Error));
  ASSERT_EQ(Whole.Functions.size(), 1u);
  const auto &F = Whole.Functions.front();
  EXPECT_TRUE(F.LeftOut.empty()) << F.LeftOut;
  EXPECT_NE(F.Text.find("__attribute__((naked))"), std::string::npos);
  EXPECT_NE(F.Text.find("cbz x2, .+12"), std::string::npos);
  EXPECT_NE(F.Text.find("wrffr p0.b"), std::string::npos);
  EXPECT_NE(F.Text.find("ldr z31,"), std::string::npos);
  EXPECT_NE(F.Text.find("ldr p15,"), std::string::npos);
  EXPECT_EQ(F.Text.find("unknown_"), std::string::npos);
  ASSERT_EQ(F.Lines.size(), Bytes.size() / 4);
  ASSERT_EQ(F.Instructions.size(), F.Lines.size());
  const auto First = F.Text.find("bti c");
  ASSERT_NE(First, std::string::npos);
  const uint32_t Line =
      std::count(F.Text.begin(), F.Text.begin() + First, '\n');
  for (uint32_t I = 0; I != F.Lines.size(); ++I) {
    EXPECT_EQ(F.Lines[I], std::make_pair(Line + I, Image.Entry + 4 * I));
    EXPECT_EQ(F.Instructions[I], std::make_pair(Image.Entry + 4 * I, Line + I));
  }
  fast::FastViewReader Reader(Image, Listed);
  fast::FastDecompileOutput Page;
  auto LocalError = Reader.readLocal(Image.Entry, Page);
  ASSERT_FALSE(bool(LocalError)) << llvm::toString(std::move(LocalError));
  ASSERT_EQ(Page.Functions.size(), 1u);
  EXPECT_EQ(Page.Functions.front().Text, F.Text);
  EXPECT_EQ(Page.Functions.front().Lines, F.Lines);
  EXPECT_EQ(Page.Functions.front().Instructions, F.Instructions);
  Image.BytePatchRanges.emplace_back(Image.Entry + 4, 1);
  EXPECT_EQ(fasttest::decompile(Image, Listed).find("naked"),
            std::string::npos);
  Image.BytePatchRanges.clear();
  Image.AArch64LinuxKernel.reset();
  EXPECT_EQ(fasttest::decompile(Image, Listed).find("naked"),
            std::string::npos);
}

TEST(FastAArch64, KernelScalarLiftsMatchFreshWalksInEitherOrder) {
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::Raw;
  Image.Entry = 0x4000;
  Image.AArch64LinuxKernel = std::make_shared<AArch64LinuxKernelMetadata>();
  std::vector<va_t> Entries;
  std::vector<uint8_t> Bytes;
  for (unsigned I = 0; I < 8; ++I) {
    Entries.push_back(Image.Entry + Bytes.size());
    // The literal load and ADR use this occurrence's PC.
    // The ADD immediate and the false operand of CSEL vary at one
    // site. Destroy the publisher before looking up its operands.
    for (uint32_t Word :
         {0xa9bf7bfdu,                            // stp x29, x30, [sp, #-16]!
          0x910003fdu,                            // mov x29, sp
          0x91000400u + (I == 3 ? 0x400u : 0u),   // add x0, x0, #1 or #2
          0xf9400022u,                            // ldr x2, [x1]
          0x58000063u,                            // ldr x3, .+12
          0x10000084u,                            // adr x4, .+16
          0xd503201fu,                            // nop
          0xd503245fu,                            // bti c
          0xd503249fu,                            // bti j
          0xd50324dfu,                            // bti jc
          0x39c00881u,                            // ldrsb w1, [x4, #2]
          0x79800881u,                            // ldrsh x1, [x4, #4]
          0x385fc2c8u,                            // ldurb w8, [x22, #-4]
          0x780030a1u,                            // sturh w1, [x5, #3]
          0x9a820020u + (I == 3 ? 0x10000u : 0u), // csel x0, x1, x2 or x3, eq
          0x1a971584u,                            // csinc w4, w12, w23, ne
          0xda83b041u,                            // csinv x1, x2, x3, lt
          0x5a97058cu,                            // csneg w12, w12, w23, eq
          0xd503203fu,                            // yield
          0xa8c17bfdu,                            // ldp x29, x30, [sp], #16
          0xd65f03c0u})                           // ret
      for (unsigned B = 0; B != 4; ++B)
        Bytes.push_back(static_cast<uint8_t>(Word >> (8 * B)));
  }
  fasttest::mapBytes(Image, ".text", Image.Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Bytes.data(), Bytes.data() + Bytes.size());
  Image.UnappliedCodeRelocations[Entries.back() + 8] = 4;
  const ExecutableCodeOwnerIndex Owners(Image);
  const libc::NoReturnTargetIndex NoReturn(Image);
  for (bool Reverse : {false, true}) {
    SCOPED_TRACE(Reverse);
    fast::LiftTemplates::Table Table;
    const auto Registers = fast::registerModel(Image);
    fast::FunctionExplorer Plain(Image, Entries, Owners, NoReturn);
    Plain.setRegisters(Registers);
    size_t Budget = Bytes.size();
    Plain.setReadBudget(&Budget, nullptr);
    Plain.shareTemplates(Table);
    EXPECT_FALSE(Table);
    for (size_t N = 0; N < 7; ++N) {
      const size_t K = Reverse ? 6 - N : N;
      SCOPED_TRACE(K);
      fast::FunctionExplorer Shared(Image, Entries, Owners, NoReturn);
      Shared.setRegisters(Registers);
      Shared.shareTemplates(Table);
      ASSERT_TRUE(Table);
      fast::ExploredFunction A, B;
      Shared.explore(Entries[K], A);
      Plain.explore(Entries[K], B);
      ASSERT_TRUE(A.Refusal.empty()) << A.Refusal;
      ASSERT_TRUE(B.Refusal.empty()) << B.Refusal;
      ASSERT_EQ(A.Instructions.size(), 21u);
      ASSERT_EQ(A.Instructions.size(), B.Instructions.size());
      EXPECT_EQ(A.Writes, B.Writes);
      EXPECT_EQ(A.WritesVectors, B.WritesVectors);
      for (size_t I = 0; I < A.Instructions.size(); ++I) {
        SCOPED_TRACE(I);
        const auto &Insn = A.Instructions[I];
        if (I == 2 || I == 3 || (I >= 6 && I < 18)) {
          // The changed ADD can rebind its immediate. The CSEL
          // still requires an exact match for its third input.
          const bool Changed = K == 3 && I == 14;
          EXPECT_EQ(Insn.Template != 0, N >= 2 && !Changed);
        }
        if (I == 4 || I == 5 || I == 18)
          EXPECT_FALSE(Insn.Template);
        if (I == 20)
          EXPECT_EQ(Insn.Template != 0, N != 0);
        const auto Actual = A.Ops[Insn];
        const auto Expected = B.Ops[B.Instructions[I]];
        ASSERT_EQ(Actual.size(), Expected.size());
        for (size_t J = 0; J < Actual.size(); ++J) {
          const auto Op = A.Ops.expand(Insn, Actual[J]);
          EXPECT_EQ(Op.Addr, Entries[K] + 4 * I);
          EXPECT_EQ(Op, B.Ops.expand(B.Instructions[I], Expected[J]));
        }
      }
    }
    // A warm hit must still reject an unresolved relocation at this site.
    fast::FunctionExplorer Shared(Image, Entries, Owners, NoReturn);
    Shared.setRegisters(Registers);
    Shared.shareTemplates(Table);
    fast::ExploredFunction A, B;
    Shared.explore(Entries.back(), A);
    Plain.explore(Entries.back(), B);
    EXPECT_FALSE(B.Refusal.empty());
    EXPECT_EQ(A.Refusal, B.Refusal);
  }
}

TEST(FastAArch64, KernelScalarLiftsRebindOffsetsAndCounts) {
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::Raw;
  Image.Entry = 0x10000;
  Image.AArch64LinuxKernel = std::make_shared<AArch64LinuxKernelMetadata>();
  std::vector<va_t> Entries;
  std::vector<uint8_t> Bytes;
  // An SP base, a zero source, truncating stores and loads of all four
  // widths. Exercise ADD/SUB in both widths and shifts, and wide moves.
  // Vary only the immediate across functions, including zero aliases.
  constexpr uint32_t Forms[] = {0x39400020, 0x794003e3, 0xb94000a4, 0xf94000e6,
                                0x39000041, 0x79000083, 0xb90003ff, 0xf9000107,
                                0x11000083, 0x51000021, 0x910003e8, 0xd10003ff,
                                0x11400083, 0x51400021, 0x914003e8, 0xd14003ff};
  // Only unshifted MOVZ Wd can share a lift across different imm16
  // values. MOVZ Xd, the shifted W form, MOVN and MOVK stay distinct.
  constexpr uint32_t Moves[] = {0x52800004, 0xd2800004, 0x52a00004, 0x12800004,
                                0x72800004};
  constexpr uint32_t Offsets[] = {1, 7, 2, 0, 14, 128, 4095};
  constexpr uint32_t Immediate[] = {0, 1, 0x8000, 4095, 15, 0xffff, 0x7fff};
  static_assert(std::size(Immediate) == std::size(Offsets));
  auto Emit = [&](uint32_t Word) {
    for (unsigned B = 0; B != 4; ++B)
      Bytes.push_back(static_cast<uint8_t>(Word >> (8 * B)));
  };
  // Keep both relocation sites separate from the complete set of offsets.
  for (unsigned I = 0; I < std::size(Offsets) + 2; ++I) {
    Entries.push_back(Image.Entry + Bytes.size());
    const unsigned K = I % std::size(Offsets);
    for (uint32_t Form : Forms)
      Emit(Form | (Offsets[K] << 10));
    for (uint32_t Move : Moves)
      Emit(Move | (Immediate[K] << 5));
    Emit(0xd65f03c0); // ret
  }
  fasttest::mapBytes(Image, ".text", Image.Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Bytes.data(), Bytes.data() + Bytes.size());
  Image.UnappliedCodeRelocations[Entries.back()] = 4;
  const auto AtMove = Entries[Entries.size() - 2];
  Image.UnappliedCodeRelocations[AtMove + 4 * std::size(Forms)] = 4;
  const ExecutableCodeOwnerIndex Owners(Image);
  const libc::NoReturnTargetIndex NoReturn(Image);
  for (bool Fixed : {false, true}) {
    Image.LoadsAtLinkAddress = Fixed;
    SCOPED_TRACE(Fixed);
    fast::LiftTemplates::Table Table;
    const auto Registers = fast::registerModel(Image);
    fast::FunctionExplorer Plain(Image, Entries, Owners, NoReturn);
    Plain.setRegisters(Registers);
    size_t Budget = Bytes.size();
    Plain.setReadBudget(&Budget, nullptr);
    for (unsigned N = 0; N < std::size(Offsets); ++N) {
      const unsigned K = Fixed ? std::size(Offsets) - N - 1 : N;
      SCOPED_TRACE(K);
      fast::ExploredFunction A, B;
      {
        fast::FunctionExplorer Shared(Image, Entries, Owners, NoReturn);
        Shared.setRegisters(Registers);
        Shared.shareTemplates(Table);
        Shared.explore(Entries[K], A);
      }
      Plain.explore(Entries[K], B);
      ASSERT_TRUE(A.Refusal.empty()) << A.Refusal;
      ASSERT_TRUE(B.Refusal.empty()) << B.Refusal;
      constexpr size_t Count = std::size(Forms) + std::size(Moves);
      ASSERT_EQ(A.Instructions.size(), Count + 1);
      ASSERT_EQ(A.Instructions.size(), B.Instructions.size());
      EXPECT_EQ(A.Writes, B.Writes);
      EXPECT_EQ(A.WritesVectors, B.WritesVectors);
      for (size_t I = 0; I < Count; ++I) {
        SCOPED_TRACE(I);
        const auto &Insn = A.Instructions[I];
        const bool Move = I >= std::size(Forms);
        const bool Reused =
            N >= 2 && (Move ? I == std::size(Forms) : Offsets[K] != 0);
        EXPECT_EQ(Insn.Template != 0, Reused);
        if (Insn.Template) {
          const unsigned Shift = I < 8 ? Forms[I] >> 30 : (I < 12 ? 0 : 12);
          EXPECT_EQ(Insn.Displacement,
                    Move ? Immediate[K] : Offsets[K] << Shift);
        }
        const auto Actual = A.Ops[Insn];
        const auto Expected = B.Ops[B.Instructions[I]];
        ASSERT_EQ(Actual.size(), Expected.size());
        for (size_t J = 0; J < Actual.size(); ++J)
          EXPECT_EQ(A.Ops.expand(Insn, Actual[J]),
                    B.Ops.expand(B.Instructions[I], Expected[J]));
      }
    }
    fast::FunctionExplorer Shared(Image, Entries, Owners, NoReturn);
    Shared.setRegisters(Registers);
    Shared.shareTemplates(Table);
    fast::ExploredFunction A, B;
    for (va_t Entry : {Entries.back(), AtMove}) {
      Shared.explore(Entry, A);
      Plain.explore(Entry, B);
      ASSERT_FALSE(B.Refusal.empty());
      EXPECT_EQ(A.Refusal, B.Refusal);
    }
  }
}

TEST(FastAArch64, KernelAddressesRebindAtTheirOwnPCAndKeepProvenance) {
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::Raw;
  Image.Entry = 0xffff00011234ff00;
  Image.AArch64LinuxKernel = std::make_shared<AArch64LinuxKernelMetadata>();
  std::vector<va_t> Entries;
  std::vector<uint8_t> Bytes;
  std::vector<va_t> Targets;
  // Span a page boundary. The same destination can receive an ADR and
  // an ADRP, with different units and meanings for the same immediate.
  constexpr int Deltas[]{0xfffff, -0x100000, 1, -2, 0, 0x4000};
  for (int Delta : Deltas)
    for (unsigned Reg = 0; Reg < 31; ++Reg)
      for (bool Page : {false, true}) {
        const va_t PC = Image.Entry + Bytes.size();
        Entries.push_back(PC);
        Targets.push_back(Page ? (PC & ~va_t(4095)) + int64_t(Delta) * 4096
                               : PC + Delta);
        const uint32_t Bits = static_cast<uint32_t>(Delta) & 0x1fffff;
        const uint32_t Op = (Page ? 0x90000000u : 0x10000000u) |
                            ((Bits & 3) << 29) | ((Bits >> 2) << 5) | Reg;
        Bytes.resize(Bytes.size() + 8);
        writeLE<uint32_t>(Bytes.data() + Bytes.size() - 8, Op);
        writeLE<uint32_t>(Bytes.data() + Bytes.size() - 4, 0xd65f03c0);
      }
  Image.UnappliedCodeRelocations[Entries.back()] = 4;
  fasttest::mapBytes(Image, ".text", Image.Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Bytes.data(), Bytes.data() + Bytes.size());
  const ExecutableCodeOwnerIndex Owners(Image);
  const libc::NoReturnTargetIndex NoReturn(Image);
  for (bool Reverse : {false, true}) {
    fast::LiftTemplates::Table Table;
    fast::FunctionExplorer Shared(Image, Entries, Owners, NoReturn);
    Shared.shareTemplates(Table);
    fast::AArch64Templates Cache;
    Cache.enable(Image, nullptr, Table);
    EXPECT_FALSE(Cache.control(0x1000001f, Image.Entry).Slot);
    EXPECT_FALSE(Cache.control(0x9000001f, Image.Entry).Slot);
    for (size_t J = 0; J + 1 < Entries.size(); ++J) {
      const size_t I = Reverse ? Entries.size() - 2 - J : J;
      const auto Entry = Entries[I];
      SCOPED_TRACE(Entry);
      fast::ExploredFunction F;
      Shared.explore(Entry, F);
      ASSERT_TRUE(F.Refusal.empty()) << F.Refusal;
      ASSERT_EQ(F.Instructions.size(), 2u);
      const auto &Insn = F.Instructions.front();
      EXPECT_FALSE(Insn.Calls);
      EXPECT_EQ(Insn.Target, InvalidVA);
      ASSERT_EQ(F.Ops[Insn].size(), 1u);
      const auto Op = F.Ops.expand(Insn, F.Ops[Insn].front());
      EXPECT_EQ(Op.Addr, Entry);
      EXPECT_EQ(Op.Opcode, NdOp::COPY);
      EXPECT_EQ(Op.Output, NdVar::reg(a64reg::X0 + 8 * ((I / 2) % 31), 8));
      ASSERT_EQ(Op.NumInputs, 1u);
      EXPECT_EQ(Op.Inputs[0].Offset, Targets[I]);
      EXPECT_EQ(Op.Inputs[0].Size, 8u);
      EXPECT_EQ(Op.Inputs[0].Provenance,
                I % 2 ? ConstantAddressProvenance::AddressFragment
                      : ConstantAddressProvenance::Address);
      const auto Word = readLE<uint32_t>(Bytes.data() + 8 * I);
      EXPECT_TRUE(Cache.control(Word, Entry).ready());
    }
    fast::ExploredFunction F;
    Shared.explore(Entries.back(), F);
    EXPECT_FALSE(F.Refusal.empty());
  }
}

TEST(FastAArch64, KernelTransfersRebindBothTheTargetAndTheLink) {
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::Raw;
  Image.Entry = 0x100004000;
  Image.AArch64LinuxKernel = std::make_shared<AArch64LinuxKernelMetadata>();
  std::vector<va_t> Entries;
  std::vector<uint8_t> Bytes;
  const auto Word = [&](uint32_t Op) {
    for (unsigned B = 0; B != 4; ++B)
      Bytes.push_back(static_cast<uint8_t>(Op >> (8 * B)));
  };
  // The forward BL has identical target and link values, the backward
  // one has distinct values. Interleave the other operand variants.
  const auto Round = [&](bool Back) {
    const auto Add = [&](uint32_t W) {
      Entries.push_back(Image.Entry + Bytes.size());
      Word(W);
      Word(0xd65f03c0);
      // Land on a return in both directions. A jump to another function
      // is split into a guard and a separate exit after lifting.
      Word(0xd65f03c0);
    };
    const unsigned Delta = Back ? unsigned(-2) : 2;
    Add(Back ? 0x97fffffe : 0x94000001);
    Add(0x14000000 | (Delta & 0x3ffffff));
    for (unsigned Cond = 0; Cond < 14; ++Cond)
      Add(0x54000000 | ((Delta & 0x7ffff) << 5) | Cond);
    for (unsigned Rt : {0u, 1u, 16u, 30u})
      for (unsigned Invert : {0u, 1u}) {
        for (unsigned Wide : {0u, 1u})
          Add(0x34000000 | (Wide << 31) | (Invert << 24) |
              ((Delta & 0x7ffff) << 5) | Rt);
        for (unsigned Bit = 0; Bit < 64; ++Bit)
          Add(0x36000000 | ((Bit >> 5) << 31) | (Invert << 24) |
              ((Bit & 31) << 19) | ((Delta & 0x3fff) << 5) | Rt);
      }
  };
  Round(false);
  const size_t Half = Entries.size();
  Round(true);
  Entries.push_back(Image.Entry + Bytes.size());
  Word(0x97fffffe);
  Word(0xd65f03c0);
  Image.UnappliedCodeRelocations[Entries.back()] = 4;
  fasttest::mapBytes(Image, ".text", Image.Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Bytes.data(), Bytes.data() + Bytes.size());
  const ExecutableCodeOwnerIndex Owners(Image);
  const libc::NoReturnTargetIndex NoReturn(Image);
  for (bool Reverse : {false, true}) {
    fast::LiftTemplates::Table Table;
    const auto Registers = fast::registerModel(Image);
    fast::FunctionExplorer Plain(Image, Entries, Owners, NoReturn);
    Plain.setRegisters(Registers);
    size_t Budget = Bytes.size();
    Plain.setReadBudget(&Budget, nullptr);
    for (unsigned Pass = 0; Pass < 2; ++Pass) {
      fast::FunctionExplorer Shared(Image, Entries, Owners, NoReturn);
      Shared.setRegisters(Registers);
      Shared.shareTemplates(Table);
      ASSERT_TRUE(Table);
      for (size_t I = 0; I < Half; ++I) {
        const bool Back = Reverse != bool(Pass);
        const auto Entry = Entries[I + (Back ? Half : 0)];
        SCOPED_TRACE(Entry);
        fast::ExploredFunction A, B;
        Shared.explore(Entry, A);
        Plain.explore(Entry, B);
        ASSERT_TRUE(A.Refusal.empty()) << A.Refusal;
        ASSERT_TRUE(B.Refusal.empty()) << B.Refusal;
        ASSERT_FALSE(A.Instructions.empty());
        ASSERT_EQ(A.Instructions.size(), B.Instructions.size());
        EXPECT_EQ(A.Writes, B.Writes);
        EXPECT_EQ(A.WritesVectors, B.WritesVectors);
        // The explorer sorts by address. A backward jump can put the
        // target's RET before the transfer that owns the template.
        const auto Index = A.indexOf(Entry);
        ASSERT_LT(Index, A.Instructions.size());
        ASSERT_EQ(B.indexOf(Entry), Index);
        const auto &Transfer = A.Instructions[Index];
        ASSERT_EQ(Transfer.Address, Entry);
        const auto Forward = Entry + (I ? 8 : 4);
        EXPECT_EQ(Transfer.Target, Back ? Entry - 8 : Forward);
        EXPECT_EQ(Transfer.Template != 0, Pass != 0);
        for (size_t J = 0; J < A.Instructions.size(); ++J) {
          const auto &Actual = A.Instructions[J];
          const auto &Expected = B.Instructions[J];
          EXPECT_EQ(Actual.Address, Expected.Address);
          EXPECT_EQ(Actual.Leaves, Expected.Leaves);
          EXPECT_EQ(Actual.Target, Expected.Target);
          EXPECT_EQ(bool(Actual.Calls), bool(Expected.Calls));
          EXPECT_EQ(bool(Actual.LeavesFunction), bool(Expected.LeavesFunction));
          ASSERT_EQ(A.Ops[Actual].size(), B.Ops[Expected].size());
          for (size_t K = 0; K < A.Ops[Actual].size(); ++K)
            EXPECT_EQ(A.Ops.expand(Actual, A.Ops[Actual][K]),
                      B.Ops.expand(Expected, B.Ops[Expected][K]));
        }
      }
    }
    // The displacement is a placeholder even if a real call already
    // published a control lift with the same bytes.
    fast::FunctionExplorer Shared(Image, Entries, Owners, NoReturn);
    Shared.setRegisters(Registers);
    Shared.shareTemplates(Table);
    fast::ExploredFunction A, B;
    Shared.explore(Entries.back(), A);
    Plain.explore(Entries.back(), B);
    EXPECT_FALSE(B.Refusal.empty());
    EXPECT_EQ(A.Refusal, B.Refusal);
  }
}

TEST(FastAArch64, ExactViewFollowsCalleesAndPreservesInstructionMaps) {
  auto Image = fixtureImage();
  auto Listed = fixtureFunctions();
  for (BinaryFormat Format :
       {BinaryFormat::ELF, BinaryFormat::MachO, BinaryFormat::COFF}) {
    fasttest::setFormat(Image, Format);
    fast::FastDecompileOutput Whole;
    auto Error = fast::fastDecompileFunctions(Image, Listed, Whole);
    ASSERT_FALSE(static_cast<bool>(Error)) << llvm::toString(std::move(Error));
    fast::FastViewReader Reader(Image, Listed);
    for (const auto &Function : Whole.Functions) {
      auto Page = Reader.read(Function.Entry);
      ASSERT_TRUE(bool(Page)) << llvm::toString(Page.takeError());
      if (Function.Entry == Keeps || Function.Entry == Make ||
          Function.Entry == AddOne)
        ASSERT_TRUE(Page->has_value()) << Function.Text;
      if (*Page) {
        EXPECT_EQ((**Page).Text, Function.Text);
        EXPECT_EQ((**Page).Lines, Function.Lines);
        EXPECT_EQ((**Page).Instructions, Function.Instructions);
        EXPECT_EQ((**Page).LeftOut, Function.LeftOut);
      }
    }
    std::reverse(Listed.begin(), Listed.end());
  }
}

TEST(FastAArch64, ExactViewLeavesCallerInferredVoidToTheWholeImage) {
  auto Image = fixtureImage();
  auto Listed = fixtureFunctions();
  const va_t Callee = 0x405000;
  // Returns with x0 unchanged. A caller ignores it and returns its own value.
  const uint8_t Code[] = {0xc0, 0x03, 0x5f, 0xd6, 0xff, 0xff, 0xff, 0x97,
                          0xe0, 0x00, 0x80, 0x52, 0xc0, 0x03, 0x5f, 0xd6};
  fasttest::mapBytes(Image, ".more", Callee,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  Listed.emplace_back(Callee, "ignored");
  Listed.emplace_back(Callee + 4, "sets_result");
  auto Page = fast::fastDecompileViewFunction(Image, Listed, Callee);
  ASSERT_TRUE(bool(Page)) << llvm::toString(Page.takeError());
  EXPECT_FALSE(Page->has_value());
  // It returns nothing, so its text ends without a `return`.
  const std::string Ignored =
      functionText(fasttest::decompile(Image, Listed), "ignored");
  ASSERT_FALSE(Ignored.empty());
  EXPECT_EQ(Ignored.find("return"), std::string::npos) << Ignored;
}

TEST(FastAArch64, ExactViewUsesTheTransitiveCalleeArgumentShape) {
  auto Image = fixtureImage();
  auto Listed = fixtureFunctions();
  const va_t Top = 0x405000;
  // Set an unused third argument, then jump through a wrapper to a function
  // that reads two arguments. Only the callee establishes what the call takes.
  const uint8_t Code[] = {0x22, 0x01, 0x80, 0x52, 0x01, 0x00, 0x00,
                          0x14, 0x01, 0x00, 0x00, 0x14, 0x00, 0x00,
                          0x01, 0x0b, 0xc0, 0x03, 0x5f, 0xd6};
  fasttest::mapBytes(Image, ".wrapper", Top,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  Listed.emplace_back(Top, "top");
  Listed.emplace_back(Top + 8, "middle");
  Listed.emplace_back(Top + 12, "sum");
  Image.Entry = Top;
  auto Page = fast::fastDecompileViewFunction(Image, Listed, Top);
  ASSERT_TRUE(bool(Page)) << llvm::toString(Page.takeError());
  ASSERT_TRUE(Page->has_value());
  fast::FastDecompileOutput Local, Whole;
  auto Error = fast::fastDecompileFunction(Image, Listed, Top, Local);
  ASSERT_FALSE(static_cast<bool>(Error)) << llvm::toString(std::move(Error));
  Error = fast::fastDecompileFunctions(Image, Listed, Whole);
  ASSERT_FALSE(static_cast<bool>(Error)) << llvm::toString(std::move(Error));
  const auto &Reference = Whole.Functions[Whole.Functions.size() - 3];
  EXPECT_NE(Reference.Text.find("middle(x0, x1)"), std::string::npos)
      << Reference.Text;
  EXPECT_NE(Local.Functions.front().Text, Reference.Text);
  EXPECT_EQ((**Page).Text, Reference.Text);
  EXPECT_EQ((**Page).Instructions, Reference.Instructions);
}

TEST(FastAArch64, KeepsInputsUsedOnlyByTheObservedSecondResult) {
  // Complete .text from unittests/lift/x86_64/test_debug_records.c built
  // for AArch64 at -O1, with flags_walk as the link entry. flags_make sets
  // x0 to zero. Only the x1 field of its record needs both arguments.
  constexpr uint8_t Code[] = {
      0xe8, 0x03, 0x1f, 0x2a, // flags_sum: mov w8, wzr
      0x00, 0x01, 0x00, 0xb4, // cbz x0, 0x210144
      0x09, 0x08, 0x40, 0xb9, // ldr w9, [x0, #8]
      0x0a, 0x30, 0x40, 0x39, // ldrb w10, [x0, #12]
      0x00, 0x00, 0x40, 0xf9, // ldr x0, [x0]
      0x4a, 0x09, 0x00, 0x12, // and w10, w10, #0x7
      0x28, 0x01, 0x08, 0x0b, // add w8, w9, w8
      0x08, 0x01, 0x0a, 0x0b, // add w8, w8, w10
      0x40, 0xff, 0xff, 0xb5, // cbnz x0, 0x210128
      0xe0, 0x03, 0x08, 0x2a, // mov w0, w8
      0xc0, 0x03, 0x5f, 0xd6, // ret
      0x08, 0x01, 0x80, 0x52, // flags_make: mov w8, #8
      0xe9, 0x03, 0x00, 0x2a, // mov w9, w0
      0xe0, 0x03, 0x1f, 0xaa, // mov x0, xzr
      0x28, 0x08, 0x00, 0x33, // bfxil w8, w1, #0, #3
      0x21, 0x81, 0x08, 0xaa, // orr x1, x9, x8, lsl #32
      0xc0, 0x03, 0x5f, 0xd6, // ret
      0x28, 0x9c, 0x63, 0xd3, // flags_mode: ubfx x8, x1, #35, #5
      0x00, 0x01, 0x01, 0x0b, // add w0, w8, w1
      0xc0, 0x03, 0x5f, 0xd6, // ret
      0xff, 0xc3, 0x01, 0xd1, // flags_walk: sub sp, sp, #112
      0xfd, 0x7b, 0x03, 0xa9, // stp x29, x30, [sp, #48]
      0xf7, 0x23, 0x00, 0xf9, // str x23, [sp, #64]
      0xf6, 0x57, 0x05, 0xa9, // stp x22, x21, [sp, #80]
      0xf4, 0x4f, 0x06, 0xa9, // stp x20, x19, [sp, #96]
      0xfd, 0xc3, 0x00, 0x91, // add x29, sp, #48
      0xf3, 0x03, 0x00, 0x2a, // mov w19, w0
      0xf5, 0x03, 0x1f, 0xaa, // mov x21, xzr
      0xf4, 0x03, 0x1f, 0x2a, // mov w20, wzr
      0xf6, 0x03, 0x00, 0x91, // mov x22, sp
      0x60, 0x02, 0x14, 0x0b, // add w0, w19, w20
      0xe1, 0x03, 0x14, 0x2a, // mov w1, w20
      0xd7, 0x02, 0x15, 0x8b, // add x23, x22, x21
      0xea, 0xff, 0xff, 0x97, // bl flags_make
      0xe8, 0x42, 0x00, 0x91, // add x8, x23, #16
      0xbf, 0x82, 0x00, 0xf1, // cmp x21, #32
      0xb5, 0x42, 0x00, 0x91, // add x21, x21, #16
      0xe8, 0x03, 0x88, 0x9a, // csel x8, xzr, x8, eq
      0xbf, 0xc2, 0x00, 0xf1, // cmp x21, #48
      0x94, 0x06, 0x00, 0x11, // add w20, w20, #1
      0xe8, 0x06, 0x00, 0xa9, // stp x8, x1, [x23]
      0xa1, 0xfe, 0xff, 0x54, // b.ne 0x210198
      0xe0, 0x03, 0x00, 0x91, // mov x0, sp
      0xf4, 0x03, 0x00, 0x91, // mov x20, sp
      0xd4, 0xff, 0xff, 0x97, // bl flags_sum
      0xf3, 0x03, 0x00, 0x2a, // mov w19, w0
      0x80, 0x42, 0x00, 0x91, // add x0, x20, #16
      0xd1, 0xff, 0xff, 0x97, // bl flags_sum
      0xe8, 0x07, 0x42, 0xa9, // ldp x8, x1, [sp, #32]
      0x13, 0x00, 0x13, 0x0b, // add w19, w0, w19
      0xe0, 0x03, 0x08, 0xaa, // mov x0, x8
      0xde, 0xff, 0xff, 0x97, // bl flags_mode
      0x60, 0x02, 0x00, 0x0b, // add w0, w19, w0
      0xf4, 0x4f, 0x46, 0xa9, // ldp x20, x19, [sp, #96]
      0xf6, 0x57, 0x45, 0xa9, // ldp x22, x21, [sp, #80]
      0xf7, 0x23, 0x40, 0xf9, // ldr x23, [sp, #64]
      0xfd, 0x7b, 0x43, 0xa9, // ldp x29, x30, [sp, #48]
      0xff, 0xc3, 0x01, 0x91, // add sp, sp, #112
      0xc0, 0x03, 0x5f, 0xd6, // ret
  };
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x200000;
  Image.Entry = 0x210170;
  fasttest::mapBytes(Image, ".text", 0x210120,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  const std::vector<std::pair<va_t, std::string>> Listed = {
      {0x210120, "flags_sum"},
      {0x21014c, "flags_make"},
      {0x210164, "flags_mode"},
      {Image.Entry, "flags_walk"}};
  fast::FastDecompileOutput Whole;
  auto Error = fast::fastDecompileFunctions(Image, Listed, Whole);
  ASSERT_FALSE(static_cast<bool>(Error)) << llvm::toString(std::move(Error));
  ASSERT_EQ(Whole.Functions.size(), Listed.size());
  const std::string &Make = Whole.Functions[1].Text;
  const std::string &Caller = Whole.Functions.back().Text;
  EXPECT_NE(Make.find(" x0,"), std::string::npos) << Make;
  EXPECT_NE(Make.find(" x1)"), std::string::npos) << Make;
  EXPECT_NE(Caller.find(" x0)"), std::string::npos) << Caller;
  EXPECT_NE(Caller.find("flags_make("), std::string::npos) << Caller;
  EXPECT_EQ(Caller.find("flags_make()"), std::string::npos) << Caller;
  EXPECT_NE(Caller.find("__second_result()"), std::string::npos) << Caller;
  auto Page = fast::fastDecompileViewFunction(Image, Listed, Image.Entry);
  ASSERT_TRUE(bool(Page)) << llvm::toString(Page.takeError());
  ASSERT_TRUE(Page->has_value());
  EXPECT_EQ((**Page).Text, Caller);
  EXPECT_EQ((**Page).Lines, Whole.Functions.back().Lines);
  EXPECT_EQ((**Page).Instructions, Whole.Functions.back().Instructions);
}

TEST(FastAArch64, ExactViewRereadsACallerWhenItsCalleeCannotReturn) {
  auto Image = fixtureImage();
  auto Listed = fixtureFunctions();
  const va_t Entry = 0x405000, Wrapper = Entry + 24, Loop = Entry + 40;
  const uint8_t Code[] = {
      0x80, 0x00, 0x00, 0x34, // cbz w0, .+16
      0x05, 0x00, 0x00, 0x94, // bl wrapper
      0x40, 0x8c, 0x01, 0x11, // add w0, w2, #99
      0xc0, 0x03, 0x5f, 0xd6, // ret
      0xe0, 0x00, 0x80, 0x52, // mov w0, #7
      0xc0, 0x03, 0x5f, 0xd6, // ret
      0xfd, 0x7b, 0xbf, 0xa9, // wrapper: stp x29, x30, [sp, #-16]!
      0x03, 0x00, 0x00, 0x94, // bl loop
      0xfd, 0x7b, 0xc1, 0xa8, // ldp x29, x30, [sp], #16
      0xc0, 0x03, 0x5f, 0xd6, // ret
      0x00, 0x00, 0x00, 0x14, // loop: b .
  };
  fasttest::mapBytes(Image, ".caller", Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  Image.Entry = Entry;
  Listed.emplace_back(Entry, "caller");
  Listed.emplace_back(Wrapper, "wrapper");
  Listed.emplace_back(Loop, "loops");

  fast::FastDecompileOutput Whole;
  auto Error = fast::fastDecompileFunctions(Image, Listed, Whole);
  ASSERT_FALSE(static_cast<bool>(Error)) << llvm::toString(std::move(Error));
  auto Page = fast::fastDecompileViewFunction(Image, Listed, Entry);
  ASSERT_TRUE(bool(Page)) << llvm::toString(Page.takeError());
  ASSERT_TRUE(Page->has_value());
  const auto &Reference = Whole.Functions[Whole.Functions.size() - 3];
  EXPECT_NE(Reference.Text.find("return 7;"), std::string::npos)
      << Reference.Text;
  EXPECT_EQ(Reference.Text.find("99"), std::string::npos) << Reference.Text;
  EXPECT_EQ((**Page).Text, Reference.Text);
  EXPECT_EQ((**Page).Lines, Reference.Lines);
  EXPECT_EQ((**Page).Instructions, Reference.Instructions);
}

TEST(FastAArch64, TwoThunksThroughOneSlotDoNotDeclareImportArguments) {
  auto Image = fixtureImage();
  auto Listed = fixtureFunctions();
  // caller: stp x29, x30, [sp, #-16]!; mov w0, #7; mov w1, #9;
  // bl opaque_import; add w0, w0, #1; ldp x29, x30, [sp], #16; ret. The
  // other two: adrp x16, 0x403000; ldr x16, [x16, #16]; br x16. Two aliases
  // of an unknown import cannot supply an argument count for each other.
  const va_t Top = 0x405000, Slot = 0x403010;
  const uint8_t Code[] = {0xfd, 0x7b, 0xbf, 0xa9, 0xe0, 0x00, 0x80, 0x52, 0x21,
                          0x01, 0x80, 0x52, 0x04, 0x00, 0x00, 0x94, 0x00, 0x04,
                          0x00, 0x11, 0xfd, 0x7b, 0xc1, 0xa8, 0xc0, 0x03, 0x5f,
                          0xd6, 0xf0, 0xff, 0xff, 0xd0, 0x10, 0x0a, 0x40, 0xf9,
                          0x00, 0x02, 0x1f, 0xd6, 0xf0, 0xff, 0xff, 0xd0, 0x10,
                          0x0a, 0x40, 0xf9, 0x00, 0x02, 0x1f, 0xd6};
  fasttest::mapBytes(Image, ".stubs", Top,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  fasttest::bindImport(Image, "opaque_import", Slot);
  Image.Entry = Top;
  Listed.emplace_back(Top, "caller");
  Listed.emplace_back(Top + 28, "opaque_import");
  Listed.emplace_back(Top + 40, "alias");
  const std::string Whole = fasttest::decompile(Image, Listed);
  EXPECT_NE(functionText(Whole, "caller").find("opaque_import(7, 9)"),
            std::string::npos)
      << Whole;
  auto Page = fast::fastDecompileViewFunction(Image, Listed, Top);
  ASSERT_TRUE(bool(Page)) << llvm::toString(Page.takeError());
  ASSERT_TRUE(Page->has_value());
  EXPECT_NE(Whole.find((**Page).Text), std::string::npos);
}

TEST(FastAArch64, ExactCalleeViewPreservesTheBudgetBoundaryAcrossReads) {
  // The branch, add and return each count for discovery, the first
  // summary and the final read. All three must leave a positive balance.
  constexpr size_t Budget = fast::limits::kMaxViewInstructions;
  constexpr size_t Last = (Budget - 1) / 3;
  for (const size_t Total : {Last, Last + 1, Budget}) {
    SCOPED_TRACE(Total);
    auto Image = fixtureImage();
    auto Listed = fixtureFunctions();
    const va_t Top = 0x405000;
    std::vector<uint8_t> Code = {0x01, 0x00, 0x00, 0x14}; // b .+4
    Listed.emplace_back(Top, "enter_leaf");
    Listed.emplace_back(Top + Code.size(), "long_leaf");
    for (size_t I = 3; I < Total; ++I)
      Code.insert(Code.end(), {0x1f, 0x20, 0x03, 0xd5}); // nop
    Code.insert(Code.end(), {0x00, 0x04, 0x00, 0x11});   // add w0, w0, #1
    Code.insert(Code.end(), {0xc0, 0x03, 0x5f, 0xd6});   // ret
    fasttest::mapBytes(Image, ".long", Top,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       Code.data(), Code.data() + Code.size());
    Image.Entry = Top;
    const fast::FastViewReader Reader(Image, Listed);
    auto Before = Reader.read(AddOne);
    ASSERT_TRUE(bool(Before)) << llvm::toString(Before.takeError());
    ASSERT_TRUE(Before->has_value());
    auto Large = Reader.read(Top);
    ASSERT_TRUE(bool(Large)) << llvm::toString(Large.takeError());
    EXPECT_EQ(Large->has_value(), Total == Last);
    auto After = Reader.read(AddOne);
    ASSERT_TRUE(bool(After)) << llvm::toString(After.takeError());
    ASSERT_TRUE(After->has_value());
    EXPECT_EQ((**After).Text, (**Before).Text);
    EXPECT_EQ((**After).Lines, (**Before).Lines);
    EXPECT_EQ((**After).Instructions, (**Before).Instructions);
  }
}

TEST(FastAArch64, DeepTailChainYieldsToWholeProgramAnalysis) {
  auto Image = fixtureImage();
  auto Listed = fixtureFunctions();
  const va_t Top = 0x405000;
  std::vector<uint8_t> Chain;
  for (size_t I = 0; I < fast::limits::kMaxViewDependencies; ++I) {
    Listed.emplace_back(Top + Chain.size(), "tail_" + std::to_string(I));
    Chain.insert(Chain.end(), {0x01, 0x00, 0x00, 0x14}); // b .+4
  }
  Listed.emplace_back(Top + Chain.size(), "last");
  Chain.insert(Chain.end(), {0xc0, 0x03, 0x5f, 0xd6}); // ret
  fasttest::mapBytes(Image, ".chain", Top,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Chain.data(), Chain.data() + Chain.size());
  Image.Entry = Top;
  auto Page = fast::fastDecompileViewFunction(Image, Listed, Top);
  ASSERT_TRUE(bool(Page)) << llvm::toString(Page.takeError());
  EXPECT_FALSE(Page->has_value());
}

/// adds at \p Base reads the first word on the stack and its first two
/// registers; calls at \p Base + 0x10 stores 7 there and calls it.
std::vector<uint8_t> stackWordCode() {
  constexpr uint32_t Words[] = {
      0xb94003e0, // adds: ldr w0, [sp]
      0x0b010000, //   add w0, w0, w1
      0xd65f03c0, //   ret
      0xd503201f, //   nop
      0xa9bf7bfd, // calls: stp x29, x30, [sp, #-16]!
      0xd10043ff, //   sub sp, sp, #16
      0x528000e8, //   mov w8, #7
      0xb90003e8, //   str w8, [sp]
      0x52800020, //   mov w0, #1
      0x52800041, //   mov w1, #2
      0x97fffff6, //   bl adds
      0x910043ff, //   add sp, sp, #16
      0xa8c17bfd, //   ldp x29, x30, [sp], #16
      0xd65f03c0, //   ret
  };
  std::vector<uint8_t> Code;
  for (uint32_t Word : Words)
    for (unsigned K = 0; K < 4; ++K)
      Code.push_back(static_cast<uint8_t>(Word >> (8 * K)));
  return Code;
}

TEST(FastAArch64, SparseResultSwitchKeepsThePredecessorComparison) {
  // The first csel still sees the EQ bit from the block that tested LS.
  // W1=3,17,31 gives 2,1,3; every other value gives 9.
  auto Render = [](uint32_t LastCompare, bool Store, bool Inverse = false) {
    std::vector<uint32_t> Words = {
        0x7100443f, // cmp w1,#17
        0x540000e9, // b.ls left
        0x71007c3f, // cmp w1,#31
        0x54000060, // b.eq right
        0x52800120, // mov w0,#9
        0xd65f03c0, // ret
        0x52800060, // right: mov w0,#3
        0xd65f03c0, // ret
        0x52800028, // left: mov w8,#1
        0x52800129, // mov w9,#9
        0x1a890109, // csel w9,w8,w9,eq
        LastCompare,
        0x52800048, // mov w8,#2
        0x1a890100, // csel w0,w8,w9,eq
        0xd65f03c0, // ret
    };
    if (Inverse)
      Words[10] = 0x1a881129; // csel w9,w9,w8,ne
    if (Store)
      Words.insert(Words.begin(), 0xb9000001); // str w1,[x0]
    std::vector<uint8_t> Bytes;
    for (uint32_t W : Words)
      for (unsigned I = 0; I < 4; ++I)
        Bytes.push_back(static_cast<uint8_t>(W >> (8 * I)));
    BinaryImage Image;
    Image.Arch = Arch::AArch64;
    Image.Bits = Bitness::Bits64;
    Image.Format = BinaryFormat::ELF;
    Image.Entry = 0x401000;
    fasttest::mapBytes(Image, ".text", Image.Entry,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       Bytes.data(), Bytes.data() + Bytes.size());
    return fasttest::decompile(Image, {{Image.Entry, "test"}});
  };
  const auto Code = Render(0x71000c3f, false); // cmp w1,#3
  SCOPED_TRACE(Code);
  EXPECT_EQ(Render(0x71000c3f, false, true), Code);
  EXPECT_NE(Code.find("uint32_t test("), std::string::npos);
  EXPECT_NE(Code.find("switch ((uint32_t)x1)"), std::string::npos);
  EXPECT_EQ(llvm::StringRef(Code).count("case "), 3u);
  EXPECT_NE(Code.find("case 3: return 2;"), std::string::npos);
  EXPECT_NE(Code.find("case 0x11: return 1;"), std::string::npos);
  EXPECT_NE(Code.find("case 0x1f: return 3;"), std::string::npos);
  EXPECT_NE(Code.find("default: return 9;"), std::string::npos);
  for (const auto &Other : {Render(0x71000c1f, false), // cmp w0,#3
                            Render(0x71000c3f, true)}) {
    EXPECT_EQ(Other.find("switch ("), std::string::npos);
    EXPECT_NE(Other.find("if ("), std::string::npos);
  }
}

TEST(FastAArch64, SharedReturnProjectsOnlyUnchangedConstants) {
  // if (x0) x8 = 1; else if (x1) x8 = 0; else x8 = 1ULL << 32;
  // mov w0, w8; ret. A direct return of the last literal would be wrong.
  constexpr uint8_t Data[] = {
      0x60, 0x00, 0x00, 0xb4, 0x28, 0x00, 0x80, 0xd2, 0x05, 0x00, 0x00, 0x14,
      0x61, 0x00, 0x00, 0xb4, 0x08, 0x00, 0x80, 0xd2, 0x02, 0x00, 0x00, 0x14,
      0x28, 0x00, 0xc0, 0xd2, 0xe0, 0x03, 0x08, 0x2a, 0xc0, 0x03, 0x5f, 0xd6,
  };
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", Image.Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Data), std::end(Data));
  const auto Code = fasttest::decompile(Image, {{Image.Entry, "test"}});
  SCOPED_TRACE(Code);
  EXPECT_EQ(llvm::StringRef(Code).count("return 1;"), 1u);
  EXPECT_EQ(llvm::StringRef(Code).count("return 0;"), 1u);
  EXPECT_NE(Code.find("x8 = 0x100000000;"), std::string::npos);
  EXPECT_NE(Code.find("return (uint32_t)x8;"), std::string::npos);
}

TEST(FastAArch64, CrossedDecisionsKeepTheRegisterAndTheBranchLines) {
  // cbz x0, left; mov w0, #7; cbz x1, plus; b minus
  // left: mov w0, #9; cbnz x2, plus; b minus
  // plus: add x0, x0, #1; b done
  // minus: sub x0, x0, #1
  // done: add x0, x0, #3; ret
  constexpr uint8_t Cross[] = {
      0x80, 0x00, 0x00, 0xb4, 0xe0, 0x00, 0x80, 0x52, 0xa1, 0x00, 0x00, 0xb4,
      0x06, 0x00, 0x00, 0x14, 0x20, 0x01, 0x80, 0x52, 0x42, 0x00, 0x00, 0xb5,
      0x03, 0x00, 0x00, 0x14, 0x00, 0x04, 0x00, 0x91, 0x02, 0x00, 0x00, 0x14,
      0x00, 0x04, 0x00, 0xd1, 0x00, 0x0c, 0x00, 0x91, 0xc0, 0x03, 0x5f, 0xd6,
  };
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", Image.Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Cross), std::end(Cross));
  fast::FastDecompileOutput Out;
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Image.Entry, "cross"}};
  auto Error = fast::fastDecompileFunctions(Image, Entries, Out);
  ASSERT_FALSE(bool(Error)) << llvm::toString(std::move(Error));
  ASSERT_EQ(Out.Functions.size(), 1u);
  const auto &F = Out.Functions.front();
  SCOPED_TRACE(F.Text);
  ASSERT_TRUE(F.LeftOut.empty());
  EXPECT_EQ(F.Text.find("goto "), std::string::npos);
  EXPECT_EQ(F.Text.find("L_"), std::string::npos);
  for (const char *S :
       {"x0 = 7;", "x0 = 9;", "x0 = x0 + 1;", "x0 = x0 - 1;", "return x0 + 3;"})
    EXPECT_EQ(llvm::StringRef(F.Text).count(S), 1u) << S;
  EXPECT_EQ(F.Instructions.size(), sizeof(Cross) / 4);
  for (va_t Address : {0x401000u, 0x401008u, 0x401014u})
    EXPECT_EQ(
        std::count_if(F.Lines.begin(), F.Lines.end(),
                      [&](const auto &Pair) { return Pair.second == Address; }),
        1)
        << Address;
  auto Page = fast::fastDecompileViewFunction(Image, Entries, Image.Entry);
  ASSERT_TRUE(bool(Page)) << llvm::toString(Page.takeError());
  ASSERT_TRUE(*Page);
  EXPECT_EQ((**Page).Text, F.Text);
  EXPECT_EQ((**Page).Lines, F.Lines);
}

// AAPCS64, and Windows on AArch64, pass the arguments past the registers
// in words from where the call leaves the stack pointer: a function of the
// image names those it reads, each as wide as it reads it, and a call that
// stores one passes it.
TEST(FastAArch64, AFunctionNamesTheStackWordsItReads) {
  for (BinaryFormat Format : {BinaryFormat::ELF, BinaryFormat::COFF}) {
    SCOPED_TRACE(Format == BinaryFormat::ELF ? "ELF" : "COFF");
    const std::vector<uint8_t> Code = stackWordCode();
    BinaryImage Image;
    Image.Arch = Arch::AArch64;
    Image.Bits = Bitness::Bits64;
    Image.Format = Format;
    Image.Base = 0x400000;
    Image.Entry = 0x401000;
    fasttest::mapBytes(Image, ".text", 0x401000,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       Code.data(), Code.data() + Code.size());
    const std::string Out =
        fasttest::decompile(Image, {{0x401000, "adds"}, {0x401010, "calls"}});
    EXPECT_NE(Out.find("adds(uint64_t x0, uint32_t x1, uint32_t stack_0)"),
              std::string::npos)
        << Out;
    const std::string Calls = functionText(Out, "calls");
    EXPECT_NE(Calls.find("adds(1, 2, 7)"), std::string::npos) << Out;
    EXPECT_FALSE(fasttest::namesFrameSlot(Calls)) << Out;
  }
}

// Apple's convention packs the arguments past the registers at their own
// sizes, which words do not describe: a Mach-O image lists none.
TEST(FastAArch64, AMachOImageListsNoStackWords) {
  const std::vector<uint8_t> Code = stackWordCode();
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Code.data(), Code.data() + Code.size());
  fasttest::setFormat(Image, BinaryFormat::MachO);
  const std::string Out =
      fasttest::decompile(Image, {{0x401000, "adds"}, {0x401010, "calls"}});
  EXPECT_NE(Out.find("adds(uint64_t x0, uint32_t x1)\n"), std::string::npos)
      << Out;
  EXPECT_NE(functionText(Out, "calls").find("adds(1, 2)"), std::string::npos)
      << Out;
}

// Go's convention passes words above the one a caller saved its link
// register in, which words from the stack pointer do not describe: an image
// whose Go module the loader read lists none.
TEST(FastAArch64, AGoImageListsNoStackWords) {
  using namespace go_eh_test;
  GoTestImage T(Arch::AArch64);
  T.writeText(kTextVA, stackWordCode());
  GoFuncSpec Adds;
  Adds.Name = "main.adds";
  Adds.EntryVA = kTextVA;
  Adds.PcSP.Steps = {{0, 0x10}};
  GoFuncSpec Calls;
  Calls.Name = "main.calls";
  Calls.EntryVA = kTextVA + 0x10;
  Calls.PcSP.Steps = {{0, 0x28}};
  T.installPclnTab(
      buildPclnTab(kGo116Magic, {Adds, Calls}, kTextVA + 0x38, /*MinLC=*/4)
          .Bytes);
  // A restricted read leaves the module out, and the table is asked.
  BinaryImage Restricted = T.Img;
  Restricted.Format = BinaryFormat::COFF;
  Restricted.LoadOnlyFunctionEntries = {kTextVA, kTextVA + 0x10};
  go_loader::parseGoExceptions(T.Img);
  ASSERT_TRUE(T.Img.ExceptionMetadata.GoModule.has_value());
  ASSERT_FALSE(Restricted.ExceptionMetadata.GoModule.has_value());
  for (const BinaryImage *Image : {&T.Img, &Restricted}) {
    const std::string Out = fasttest::decompile(
        *Image, {{kTextVA, "adds"}, {kTextVA + 0x10, "calls"}});
    EXPECT_NE(Out.find("adds(uint64_t x0, uint32_t x1)\n"), std::string::npos)
        << Out;
    EXPECT_NE(functionText(Out, "calls").find("adds(1, 2)"), std::string::npos)
        << Out;
  }
}

// Code compiled without optimization keeps a parameter in a slot of the
// frame: the slot is the parameter, and names it.
//
//   sub sp, sp, #16; str w0, [sp, #12]; ldr w0, [sp, #12]; add w0, w0, #1;
//   add sp, sp, #16; ret
TEST(FastAArch64, AParameterKeptInAFrameSlotIsThatSlot) {
  static constexpr uint8_t Code[] = {
      0xff, 0x43, 0x00, 0xd1, 0xe0, 0x0f, 0x00, 0xb9, 0xe0, 0x0f, 0x40, 0xb9,
      0x00, 0x04, 0x00, 0x11, 0xff, 0x43, 0x00, 0x91, 0xc0, 0x03, 0x5f, 0xd6,
  };
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  const std::string Text = fasttest::decompile(Image, {{0x401000, "bump"}});
  EXPECT_NE(Text.find("bump(uint32_t local_4 /* x0 */)\n{\n"
                      "    return local_4 + 1;\n}"),
            std::string::npos)
      << Text;
}

// count: mov w8, #0; mov w0, #0; 1: add w0, w0, w8; add w8, w8, #1;
//        cmp w8, #10; b.ne 1b; ret
// upto:  cbz w0, 2f; mov w8, #0; mov w9, #0; 1: add w9, w9, w8;
//        add w8, w8, #1; cmp w8, w0; b.ne 1b; mov w0, w9; ret;
//        2: mov w0, #0; ret
TEST(FastAArch64, ALoopWhoseLastTestHoldsWhereItIsEnteredOpensWithIt) {
  static constexpr uint8_t Code[] = {
      0x08, 0x00, 0x80, 0x52, 0x00, 0x00, 0x80, 0x52, 0x00, 0x00, 0x08,
      0x0b, 0x08, 0x05, 0x00, 0x11, 0x1f, 0x29, 0x00, 0x71, 0xa1, 0xff,
      0xff, 0x54, 0xc0, 0x03, 0x5f, 0xd6, 0x1f, 0x20, 0x03, 0xd5, 0x20,
      0x01, 0x00, 0x34, 0x08, 0x00, 0x80, 0x52, 0x09, 0x00, 0x80, 0x52,
      0x29, 0x01, 0x08, 0x0b, 0x08, 0x05, 0x00, 0x11, 0x1f, 0x01, 0x00,
      0x6b, 0xa1, 0xff, 0xff, 0x54, 0xe0, 0x03, 0x09, 0x2a, 0xc0, 0x03,
      0x5f, 0xd6, 0x00, 0x00, 0x80, 0x52, 0xc0, 0x03, 0x5f, 0xd6};
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  const std::string Text =
      fasttest::decompile(Image, {{0x401000, "count"}, {0x401020, "upto"}});
  // A count between two numbers opens with the test its last block ends
  // with.
  const std::string Count = functionText(Text, "count");
  EXPECT_NE(Count.find("while ((uint32_t)x8 != 0xa) {"), std::string::npos)
      << Text;
  EXPECT_EQ(Count.find("break"), std::string::npos) << Text;
  // The test before the loop is the loop's own, and the way past the loop
  // returns what the loop's result starts as.
  const std::string Upto = functionText(Text, "upto");
  EXPECT_NE(Upto.find("{\n    uint64_t x8, x9;\n"
                      "    x8 = 0;\n"
                      "    x9 = 0;\n"
                      "    while ((uint32_t)x8 != x0) {"),
            std::string::npos)
      << Text;
  EXPECT_EQ(Upto.find("if ("), std::string::npos) << Text;
  EXPECT_NE(Upto.find("    return (uint32_t)x9;\n"), std::string::npos) << Text;
}

// is_ten:  fmov d1, #10.0; fcmp d1, d0; cset w0, eq; ret
// is_wide: mov x8, #0x7ffffff; cmp w8, w0; cset w0, lt; ret
TEST(FastAArch64, ANumberCopiedToAWiderRegisterIsThatNumber) {
  static constexpr uint32_t Code[] = {0x1e649001, 0x1e602020, 0x1a9f17e0,
                                      0xd65f03c0, 0xb2406be8, 0x6b00011f,
                                      0x1a9fa7e0, 0xd65f03c0};
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  const auto *Bytes = reinterpret_cast<const uint8_t *>(Code);
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable, Bytes,
                     Bytes + sizeof(Code));
  const std::string Text =
      fasttest::decompile(Image, {{0x401000, "is_ten"}, {0x401010, "is_wide"}});
  // A comparison has its number on the right, whichever register held it.
  const std::string Ten = functionText(Text, "is_ten");
  EXPECT_NE(Ten.find("    return q0_0 == 1e+01;\n"), std::string::npos) << Text;
  const std::string Wide = functionText(Text, "is_wide");
  EXPECT_NE(Wide.find("    return (int32_t)x0 > 0x7ffffff;\n"),
            std::string::npos)
      << Text;
}

TEST(FastAArch64, ReturnsThroughTheLinkRegister) {
  const std::string Function = functionText(decompile(), "add_one");
  EXPECT_NE(Function.find("add_one(uint32_t x0)"), std::string::npos)
      << Function;
  EXPECT_NE(Function.find("return x0 + 1;"), std::string::npos) << Function;
}

TEST(FastAArch64, LeavesTheSignedAndSavedLinkRegisterOut) {
  const std::string Text = decompile();
  // The text says once that it writes a signed pointer as the pointer.
  EXPECT_NE(Text.find("// Pointer signing is left out"), std::string::npos)
      << Text;
  const std::string Function = functionText(Text, "keeps");
  EXPECT_NE(Function.find("keeps(uint32_t x0, uint64_t x1)"), std::string::npos)
      << Function;
  EXPECT_NE(Function.find("add_one(x0)"), std::string::npos) << Function;
  EXPECT_NE(Function.find("+ x1;"), std::string::npos) << Function;
  for (const char *Absent : {"pacia", "autia", "lr", "x30", "local_", "var_"})
    EXPECT_EQ(Function.find(Absent), std::string::npos) << Function;
}

TEST(FastAArch64, ReadsAnAddressOfTwoRegistersAsMemory) {
  const std::string Function = functionText(decompile(), "indexed");
  // A byte at x0 + w1; a word at x0 + x1 * 4, read with its sign and then
  // stored to.
  EXPECT_NE(Function.find("*(uint8_t *)(x0 + (uint32_t)x1)"), std::string::npos)
      << Function;
  EXPECT_NE(Function.find("uint64_t v1 = (uint64_t)x0 + (x1 << 2);"),
            std::string::npos)
      << Function;
  EXPECT_NE(Function.find("*(uint32_t *)v1 = x2;"), std::string::npos)
      << Function;
  EXPECT_NE(Function.find("(int32_t)v3"), std::string::npos) << Function;
  EXPECT_EQ(Function.find("__"), std::string::npos) << Function;
}

TEST(FastAArch64, PassesTheAddressOfAResultInItsRegister) {
  const std::string Text = decompile();
  // fill reads x8 as it was passed; make sets it to a slot of its frame.
  const std::string Callee = functionText(Text, "fill");
  EXPECT_NE(Callee.find("fill(uint64_t x8, uint64_t x0)"), std::string::npos)
      << Callee;
  EXPECT_NE(Callee.find("*(uint64_t *)x8 = 7;"), std::string::npos) << Callee;
  const std::string Caller = functionText(Text, "make");
  EXPECT_NE(Caller.find("make(uint64_t x0)"), std::string::npos) << Caller;
  EXPECT_NE(Caller.find("fill(&local_10, x0);"), std::string::npos) << Caller;
  EXPECT_NE(Caller.find("return local_10;"), std::string::npos) << Caller;
}

TEST(FastAArch64, LeavesOutAStackProtectorKeptInAVariable) {
  const std::string Function = functionText(decompile(), "guarded");
  EXPECT_NE(Function.find("// Its stack protector is left out"),
            std::string::npos)
      << Function;
  EXPECT_NE(Function.find("return 9;"), std::string::npos) << Function;
  EXPECT_NE(Function.find("return 7;"), std::string::npos) << Function;
  for (const char *Absent : {"__stack_chk_guard", "__stack_chk_fail"})
    EXPECT_EQ(Function.find(Absent), std::string::npos) << Function;
}

// AAPCS64 passes a printf-family routine the arguments its constant format
// names as named ones: a register set on the way to another is none, and
// a double comes in the format's order.
//   temp:  stp x29, x30, [sp, #-32]!; mov x29, sp; str x19, [sp, #16];
//          mov x19, x0; bl get; mov w2, w0; adr x3, fmt_u; mov x1, x3;
//          mov x0, x19; adrp x16, slot; ldr x16, [x16]; blr x16 (fprintf);
//          ldr x19, [sp, #16]; ldp x29, x30, [sp], #32; ret
//   mixed: stp x29, x30, [sp, #-16]!; mov x29, sp; mov w2, w1; mov x1, x0;
//          adr x0, fmt_sf; adrp x16, slot; ldr x16, [x16, #8];
//          blr x16 (printf); ldp x29, x30, [sp], #16; ret
//   get:   mov w0, #0; ret
TEST(FastAArch64, AFormatNamesWhatACallOfThePrintfFamilyPasses) {
  static constexpr uint8_t Code[] = {
      0xfd, 0x7b, 0xbe, 0xa9, 0xfd, 0x03, 0x00, 0x91, 0xf3, 0x0b, 0x00, 0xf9,
      0xf3, 0x03, 0x00, 0xaa, 0x18, 0x00, 0x00, 0x94, 0xe2, 0x03, 0x00, 0x2a,
      0x1f, 0x20, 0x03, 0xd5, 0x23, 0x7f, 0x00, 0x10, 0xe1, 0x03, 0x03, 0xaa,
      0xe0, 0x03, 0x13, 0xaa, 0x10, 0x00, 0x00, 0xd0, 0x10, 0x02, 0x40, 0xf9,
      0x00, 0x02, 0x3f, 0xd6, 0xf3, 0x0b, 0x40, 0xf9, 0xfd, 0x7b, 0xc2, 0xa8,
      0xc0, 0x03, 0x5f, 0xd6, 0xfd, 0x7b, 0xbf, 0xa9, 0xfd, 0x03, 0x00, 0x91,
      0xe2, 0x03, 0x01, 0x2a, 0xe1, 0x03, 0x00, 0xaa, 0x1f, 0x20, 0x03, 0xd5,
      0xe0, 0x7d, 0x00, 0x10, 0x10, 0x00, 0x00, 0xd0, 0x10, 0x06, 0x40, 0xf9,
      0x00, 0x02, 0x3f, 0xd6, 0xfd, 0x7b, 0xc1, 0xa8, 0xc0, 0x03, 0x5f, 0xd6,
      0x1f, 0x20, 0x03, 0xd5, 0x00, 0x00, 0x80, 0x52, 0xc0, 0x03, 0x5f, 0xd6};
  BinaryImage Image;
  Image.Format = BinaryFormat::ELF;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  std::vector<uint8_t> Formats(0x20, 0);
  const auto Put = [&](size_t At, const char *Text) {
    for (size_t I = 0; Text[I]; ++I)
      Formats[At + I] = static_cast<uint8_t>(Text[I]);
  };
  Put(0x00, "No user %lu\n");
  Put(0x10, "%s %f %d\n");
  fasttest::mapBytes(Image, ".rodata", 0x402000, SegmentFlags::Readable,
                     Formats.data(), Formats.data() + Formats.size());
  const uint8_t Slots[16] = {};
  fasttest::mapBytes(Image, ".got", 0x403000,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Slots), std::end(Slots));
  fasttest::bindImport(Image, "fprintf", 0x403000);
  fasttest::bindImport(Image, "printf", 0x403008);
  const std::string Text = fasttest::decompile(
      Image, {{0x401000, "temp"}, {0x401040, "mixed"}, {0x401070, "get"}});
  EXPECT_NE(
      functionText(Text, "temp")
          .find(
              "    return fprintf(x0, \"No user %lu\\n\", (uint32_t)get());\n"),
      std::string::npos)
      << Text;
  EXPECT_NE(
      functionText(Text, "mixed")
          .find("uint64_t mixed(uint8_t *x0, uint32_t x1, double q0_0)\n{\n"
                "    return printf(\"%s %f %d\\n\", x0, q0_0, x1);\n"),
      std::string::npos)
      << Text;
}

TEST(FastAArch64, WritesAStubAsTheImportItJumpsTo) {
  const std::string Function = functionText(decompile(), "fail_stub");
  // Every caller of the stub is known and none reads what it leaves, so
  // it hands nothing back from where it jumps.
  EXPECT_NE(Function.find("    __stack_chk_fail(); // jumps there\n}"),
            std::string::npos)
      << Function;
}

TEST(FastAArch64, SignedLimitRequiresTheWholeReturnExpression) {
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::Raw;
  Image.Entry = 0x4000;
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  Image.AArch64LinuxKernel = Kernel;
  std::vector<std::pair<va_t, std::string>> Functions;
  std::vector<uint8_t> Bytes;
  auto Add = [&](const char *Name, uint32_t Sum, uint32_t Test, uint32_t Limit,
                 uint32_t Select) {
    Functions.emplace_back(Image.Entry + Bytes.size(), Name);
    for (uint32_t Word : {Sum,          // add x8, x1, x0 or x0, x1
                          0xeb00011fu,  // cmp x8, x0
                          0xfa40a908u,  // ccmp x8, #0, #8, ge
                          Test,         // ccmp x8, x1, #8, ge
                          Limit,        // mov x9, #0x7fffffffffffffff
                          Select,       // csel x0, x9, x8, lt
                          0xd65f03c0u}) // ret
      for (unsigned I = 0; I != 4; ++I)
        Bytes.push_back(static_cast<uint8_t>(Word >> (8 * I)));
  };
  const auto Checked = [&](const char *Name, bool Exchange = false) {
    Add(Name, Exchange ? 0x8b010008u : 0x8b000028u, 0xfa41a108u, 0x92f00009u,
        0x9a88b120u);
  };
  Checked("bounded");
  Checked("reversed", true);
  Add("other_bound", 0x8b000028u, 0xfa41a108u, 0x92800009u, 0x9a88b120u);
  Add("other_test", 0x8b000028u, 0xfa40a108u, 0x92f00009u, 0x9a88b120u);
  Add("unsigned_test", 0x8b000028u, 0xfa41a108u, 0x92f00009u, 0x9a883120u);
  Checked("declared");
  types::BTFScalarDefinition D;
  D.Result = {8, false, false};
  D.Parameters = {{{8, false, false}, "a"}, {{8, false, false}, "b"}};
  Kernel->ScalarDefinitions.emplace_back(Functions.back().first, D);
  Checked("signed_inputs");
  D.Result.Signed = true;
  D.Parameters[0].Type.Signed = D.Parameters[1].Type.Signed = true;
  Kernel->ScalarDefinitions.emplace_back(Functions.back().first, D);
  fasttest::mapBytes(Image, ".text", Image.Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Bytes.data(), Bytes.data() + Bytes.size());
  const auto Text = fasttest::decompile(Image, Functions);
  const auto Signed = functionText(Text, "signed_inputs");
  EXPECT_NE(Signed.find("int64_t signed_inputs(int64_t x0 /* a */"),
            std::string::npos)
      << Text;
  EXPECT_NE(Signed.find(" = (uint64_t)x"), std::string::npos) << Text;
  for (std::string Name : {"bounded", "reversed"}) {
    const auto Body = functionText(Text, Name);
    EXPECT_NE(Body.find("int64_t " + Name + "(int64_t x0, int64_t x1)"),
              std::string::npos)
        << Text;
    EXPECT_NE(Body.find(" = (uint64_t)x"), std::string::npos) << Text;
  }
  for (std::string Name :
       {"other_bound", "other_test", "unsigned_test", "declared"})
    EXPECT_NE(Text.find("uint64_t " + Name + "(uint64_t x0"), std::string::npos)
        << Text;

  // Stale kernel declarations and inferred source types cannot survive
  // a byte patch. Keep the register types even if the sum still matches.
  Image.BytePatchRanges.emplace_back(Image.Entry, 4);
  const auto Patched = fasttest::decompile(Image, Functions);
  EXPECT_NE(Patched.find("uint64_t bounded(uint64_t x0, uint64_t x1)"),
            std::string::npos)
      << Patched;
}

TEST(FastAArch64, KeepsTheMostNegativeDividendSigned) {
  // The portable overflow test compares against INT64_MIN / x. C first
  // types the magnitude of a literal and only then applies unary minus.
  constexpr uint8_t Bytes[] = {
      0x08, 0x00, 0xf0, 0xd2, // mov x8, #0x8000000000000000
      0x00, 0x0d, 0xc0, 0x9a, // sdiv x0, x8, x0
      0xc0, 0x03, 0x5f, 0xd6, // ret
      0x48, 0x0c, 0x80, 0x92, // mov x8, #-99
      0x00, 0x0d, 0xc0, 0x9a, // sdiv x0, x8, x0
      0xc0, 0x03, 0x5f, 0xd6, // ret
  };
  auto Image = fixtureImage();
  Image.Entry = 0x405000;
  fasttest::mapBytes(Image, ".bounds", Image.Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Bytes), std::end(Bytes));
  const auto Text = fasttest::decompile(
      Image, {{Image.Entry, "limit"}, {Image.Entry + 12, "neighbor"}});
  const auto Limit = functionText(Text, "limit");
  EXPECT_NE(Limit.find("(-9223372036854775807LL - 1LL) / (int64_t)"),
            std::string::npos)
      << Text;
  EXPECT_EQ(Limit.find("-9223372036854775808"), std::string::npos) << Text;
  EXPECT_NE(functionText(Text, "neighbor").find("-99 / (int64_t)x0"),
            std::string::npos)
      << Text;
}

TEST(FastAArch64, RetainsAnArgumentOnASeparateUnwrittenExit) {
  // One exit computes a result; another already has the answer in the
  // first argument. A store with no result on any path stays void.
  constexpr uint8_t Bytes[] = {
      0x1f, 0x08, 0x00, 0x71, // cmp w0, #2
      0x63, 0x00, 0x00, 0x54, // b.lo keep_integer
      0x80, 0x00, 0x80, 0x52, // mov w0, #4
      0xc0, 0x03, 0x5f, 0xd6, // ret
      0xc0, 0x03, 0x5f, 0xd6, // keep_integer: ret
      0x08, 0x20, 0x60, 0x1e, // fcmp d0, #0.0
      0x60, 0x00, 0x00, 0x54, // b.eq keep_float
      0x00, 0x28, 0x60, 0x1e, // fadd d0, d0, d0
      0xc0, 0x03, 0x5f, 0xd6, // ret
      0xc0, 0x03, 0x5f, 0xd6, // keep_float: ret
      0x01, 0x00, 0x00, 0xb9, // str w1, [x0]
      0xc0, 0x03, 0x5f, 0xd6, // ret
  };
  auto Image = fixtureImage();
  Image.Entry = 0x405000;
  fasttest::mapBytes(Image, ".paths", Image.Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Bytes), std::end(Bytes));
  const auto Text = fasttest::decompile(Image, {{Image.Entry, "dispatch"},
                                                {Image.Entry + 20, "twice"},
                                                {Image.Entry + 40, "store"}});
  for (const auto *Name : {"dispatch", "twice"}) {
    const auto Function = functionText(Text, Name);
    EXPECT_FALSE(Function.empty()) << Text;
    EXPECT_EQ(Function.find("return;"), std::string::npos) << Text;
  }
  EXPECT_NE(functionText(Text, "dispatch").find("return x0;"),
            std::string::npos)
      << Text;
  EXPECT_NE(functionText(Text, "dispatch").find("return 4;"), std::string::npos)
      << Text;
  EXPECT_NE(functionText(Text, "twice").find("return q0_0;"), std::string::npos)
      << Text;
  EXPECT_NE(functionText(Text, "twice").find("q0_0 + q0_0"), std::string::npos)
      << Text;
  EXPECT_NE(functionText(Text, "store").find("void store("), std::string::npos)
      << Text;
}

TEST(FastAArch64, WhatABlockNamesWhereItEndsHasThatNameNoFurther) {
  // The halves of 32 vector registers are more than the reads of are told
  // apart: the block that fills them names every value it leaves, with them
  // the address of the frame one register is given. Past the block, whose
  // braces end the name, the address is written as what it is.
  std::vector<uint8_t> Code;
  const auto Put = [&](uint32_t Word) {
    for (unsigned Byte = 0; Byte != 4; ++Byte)
      Code.push_back(static_cast<uint8_t>(Word >> (Byte * 8)));
  };
  // ldp or stp of the pair's two registers, 32 bytes on for each pair.
  const auto Pairs = [&](uint32_t Of, uint32_t Base) {
    for (uint32_t Pair = 0; Pair != 16; ++Pair)
      Put(Of | (Pair * 2) << 15 | (Pair * 2 + 1) << 10 | Base << 5 | Pair * 2);
  };
  Put(0xd10083ff);      // sub sp, sp, #0x20
  Put(0xb40004c1);      // cbz x1, done
  Pairs(0xad400000, 0); // ldp q0, q1, [x0] to q30, q31
  Put(0x910023e2);      // add x2, sp, #8
  Pairs(0xad000000, 3); // loop: stp q0, q1, [x3] to q30, q31
  Put(0xf8008c62);      // str x2, [x3, #8]!
  Put(0xaa0303e2);      // mov x2, x3
  Put(0xf1000421);      // subs x1, x1, #1
  Put(0x54fffda1);      // b.ne loop
  Put(0x910023e0);      // done: add x0, sp, #8
  Put(0x910083ff);      // add sp, sp, #0x20
  Put(0xd65f03c0);      // ret
  auto Image = fixtureImage();
  Image.Entry = 0x405000;
  fasttest::mapBytes(Image, ".fill", Image.Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Code.data(), Code.data() + Code.size());
  const auto Fill =
      functionText(fasttest::decompile(Image, {{Image.Entry, "fill"}}), "fill");
  EXPECT_NE(Fill.find("= local_18;\n"), std::string::npos) << Fill;
  EXPECT_NE(Fill.find("    return (uint64_t)local_18;\n}"), std::string::npos)
      << Fill;
}

TEST(FastAArch64, ReturnsAFloatingResultReadThroughAWorkRegister) {
  // x0 only holds the address the number is read at: the number, which
  // nothing reads after it is loaded, is what the function returns: a
  // double, read whole into the floating result register from memory the
  // image never changes, so the number itself.
  const std::string Function = functionText(decompile(), "half");
  EXPECT_NE(Function.find("half()"), std::string::npos) << Function;
  EXPECT_NE(Function.find("return 0.5;"), std::string::npos) << Function;
}

TEST(FastAArch64, KernelWritableTableKeepsOnlyTheRuntimeExpression) {
  const auto Fixture = [] {
    auto Image = fixtureImage();
    Image.Format = BinaryFormat::COFF;
    Image.AArch64LinuxKernel = std::make_shared<AArch64LinuxKernelMetadata>();
    Image.Sections[1].Flags = Image.Segments[1].Flags =
        SegmentFlags::Readable | SegmentFlags::Writable;
    return Image;
  };
  const auto Read = [](const BinaryImage &Image) {
    return fasttest::decompile(Image, {{Classify, "classify"}});
  };
  const auto Image = Fixture();
  const auto Text = Read(Image);
  EXPECT_NE(Text.find("Partial listing."), std::string::npos) << Text;
  EXPECT_NE(Text.find("runtime target, not followed"), std::string::npos)
      << Text;
  EXPECT_NE(Text.find("unverified jump table entry at 0x402000"),
            std::string::npos)
      << Text;
  EXPECT_EQ(Text.find("switch ("), std::string::npos) << Text;
  EXPECT_EQ(Text.find("case 0:"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("return 0xa;"), std::string::npos) << Text;
  // No part of the dispatch depends on the contents seen at load time.
  auto Changed = Fixture();
  Changed.Segments[1].Data[2] = 0xff;
  EXPECT_EQ(Text, Read(Changed));
  const auto Reject = [&](auto Change) {
    auto Other = Fixture();
    Change(Other);
    const auto Refused = Read(Other);
    EXPECT_NE(Refused.find("1 left out"), std::string::npos) << Refused;
    EXPECT_EQ(Refused.find("runtime target"), std::string::npos) << Refused;
  };
  Reject([](BinaryImage &I) { I.AArch64LinuxKernel.reset(); });
  Reject([](BinaryImage &I) { I.Segments[1].FileSz = 3; });
  Reject([](BinaryImage &I) { I.Sections[1].Size = 3; });
  Reject([](BinaryImage &I) { I.BytePatchRanges.emplace_back(0x402002, 1); });
  Reject([](BinaryImage &I) { I.Segments[1].Data.resize(3); });
  Reject([](BinaryImage &I) { I.IsRelocatable = true; });
  Reject([](BinaryImage &I) { I.Sections.push_back(I.Sections[1]); });
}

TEST(FastAArch64, KernelWritableTableInHypervisorTextNeedsBothBounds) {
  const auto Fixture = [](va_t End) {
    auto Image = fixtureImage();
    Image.Format = BinaryFormat::COFF;
    auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
    Kernel->UnnamedHypROData = {0x402000, End};
    Image.AArch64LinuxKernel = std::move(Kernel);
    Image.Sections[1].Flags = Image.Segments[1].Flags =
        SegmentFlags::Readable | SegmentFlags::Executable;
    // ldrsw x11, [x9, x8, lsl #2]; add x10, x10, x11
    auto *Start = Image.Segments[0].Data.data() + (Classify - AddOne);
    writeLE<uint32_t>(Start + 24, 0xb8a8792b);
    writeLE<uint32_t>(Start + 28, 0x8b0b014a);
    for (unsigned I = 0; I != 4; ++I)
      writeLE<uint32_t>(Image.Segments[1].Data.data() + 4 * I, 8 * I);
    return Image;
  };
  const auto Read = [](const BinaryImage &Image) {
    return fasttest::decompile(Image, {{Classify, "classify"}});
  };
  auto Image = Fixture(0x402010);
  const auto Text = Read(Image);
  EXPECT_NE(Text.find("Partial listing."), std::string::npos) << Text;
  EXPECT_NE(Text.find("runtime target, not followed"), std::string::npos)
      << Text;
  EXPECT_NE(Text.find("unverified jump table entry at 0x402000"),
            std::string::npos)
      << Text;
  EXPECT_EQ(Text.find("switch ("), std::string::npos) << Text;
  EXPECT_EQ(Text.find("case 0:"), std::string::npos) << Text;
  Image.AArch64LinuxKernel.reset();
  const auto Immutable = Read(Image);
  EXPECT_NE(Immutable.find("switch ("), std::string::npos) << Immutable;
  EXPECT_EQ(Immutable.find("runtime target"), std::string::npos) << Immutable;
  const auto Reject = [&](const BinaryImage &I) {
    const auto Refused = Read(I);
    EXPECT_NE(Refused.find("1 left out"), std::string::npos) << Refused;
    EXPECT_EQ(Refused.find("runtime target"), std::string::npos) << Refused;
  };
  Reject(Fixture(0x40200f));
  auto Short = Fixture(0x402010);
  Short.Segments[1].FileSz = 15;
  Reject(Short);
  auto Ambiguous = Fixture(0x402010);
  Ambiguous.Sections.push_back(Ambiguous.Sections[1]);
  Reject(Ambiguous);
}

TEST(FastAArch64, ReadsJumpTablesThatCountInstructions) {
  const std::string Text = decompile();
  // Unsigned counts from the first case.
  const std::string Unsigned = functionText(Text, "classify");
  EXPECT_NE(Unsigned.find("switch ("), std::string::npos) << Unsigned;
  for (const char *Line : {"case 0:", "case 3:", "return 0xa;", "return 0x14;",
                           "return 0x1e;", "return 0x28;", "return 0;"})
    EXPECT_NE(Unsigned.find(Line), std::string::npos) << Unsigned;
  EXPECT_EQ(Unsigned.find("case 4:"), std::string::npos) << Unsigned;
  // Signed counts from the second case.
  const std::string Signed = functionText(Text, "pick");
  EXPECT_NE(Signed.find("switch ("), std::string::npos) << Signed;
  for (const char *Line : {"case 0:", "case 2:", "return 1;", "return 2;",
                           "return 3;", "return 0;"})
    EXPECT_NE(Signed.find(Line), std::string::npos) << Signed;
  EXPECT_EQ(Signed.find("case 3:"), std::string::npos) << Signed;
}

// Both guard fixtures feed twelve words into the same dispatch sequence.
std::string renderBoundedSwitch(std::vector<uint32_t> Code,
                                bool Kernel = false) {
  EXPECT_EQ(Code.size(), 12u);
  const uint32_t Dispatch[] = {
      0x10000689, 0x1000002a, // adr x9, table; adr x10, base
      0xb8a8792b,             // base: ldrsw x11, [x9, x8, lsl #2]
      0x8b0b014a, 0xd61f0140, // add x10, x10, x11; br x10
      0x52800ca0, 0xd65f03c0, // mov w0, #101; ret
      0x52800cc0, 0xd65f03c0, // mov w0, #102; ret
      0x52800ce0, 0xd65f03c0, // outside: mov w0, #103; ret
  };
  Code.insert(Code.end(), std::begin(Dispatch), std::end(Dispatch));
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = Image.Entry = 0x10000;
  const auto Map = [&](const char *Name, va_t Address, SegmentFlags Flags,
                       const std::vector<uint32_t> &Data) {
    std::vector<uint8_t> Bytes;
    for (uint32_t Word : Data)
      for (unsigned K = 0; K != 4; ++K)
        Bytes.push_back(static_cast<uint8_t>(Word >> (8 * K)));
    fasttest::mapBytes(Image, Name, Address, Flags, Bytes.data(),
                       Bytes.data() + Bytes.size());
  };
  Map(".text", Image.Entry, SegmentFlags::Readable | SegmentFlags::Executable,
      Code);
  if (Kernel)
    Image.AArch64LinuxKernel = std::make_shared<AArch64LinuxKernelMetadata>();
  // The word just beyond the table also encodes a valid destination.
  Map(".rodata", Image.Entry + 0x100, SegmentFlags::Readable,
      {12, 20, 12, 12, 12, 20, 12, 12, 12, 20, 12, 12, 12, 20, 12, 20, 28});
  return fasttest::decompile(Image, {{Image.Entry, "flags"}});
}

TEST(FastAArch64, KernelSwitchRequiresOneSavedSelectorOnAllPaths) {
  // Branches controlled by unrelated arguments pass the same selector
  // through several joins, beyond the nearest comparison search.
  std::vector<uint32_t> Code(12, 0xd503201fu);
  Code[0] = 0x92400417; // and x23, x0, #3
  for (unsigned I = 1; I < 10; ++I)
    Code[I] = 0x34000040 + I; // cbz wi, .+8
  Code[11] = 0x2a1703e8;      // mov w8, w23
  const auto Text = renderBoundedSwitch(Code, true);
  EXPECT_NE(Text.find("case 3:"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("case 4:"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("runtime target"), std::string::npos) << Text;
  for (unsigned Change : {0u, 1u, 2u}) {
    auto Other = Code;
    if (Change == 0)
      std::swap(Other[0], Other[1]); // bypass the mask
    if (Change == 1)
      Other[6] = 0xaa0103f7; // mov x23, x1 on only some paths
    if (Change == 2)
      Other[0] = 0xaa0003f7; // mov x23, x0 with unbounded low word
    const auto Open = renderBoundedSwitch(Other, true);
    EXPECT_NE(Open.find("runtime target"), std::string::npos) << Open;
    EXPECT_EQ(Open.find("case 0:"), std::string::npos) << Open;
  }
}

TEST(FastAArch64, BoundsRecomputedFieldsOnlyOnMatchingPaths) {
  // The test uses W, then the load address uses the same field of X.
  // The adjacent words also happen to name valid case destinations.
  std::vector<uint32_t> Field(12, 0xd503201fu);
  Field[8] = 0x53104c09;  // ubfx w9, w0, #16, #4
  Field[9] = 0x7100193f;  // cmp w9, #6
  Field[10] = 0x54000168; // b.hi outside
  Field[11] = 0xd3504c08; // ubfx x8, x0, #16, #4
  const auto Checked = renderBoundedSwitch(Field);
  EXPECT_NE(Checked.find("case 6:"), std::string::npos) << Checked;
  EXPECT_EQ(Checked.find("case 7:"), std::string::npos) << Checked;
  EXPECT_EQ(Checked.find("runtime target"), std::string::npos) << Checked;
  for (const auto &[At, Word] :
       {std::pair{0u, 0x34000165u},     // cbz w5, bypass the check
        std::pair{8u, 0x53104809u},     // check only three bits
        std::pair{10u, 0x54000169u},    // b.ls outside reverses the guard
        std::pair{11u, 0xd3504c28u},    // select bits from x1
        std::pair{11u, 0xd34f4808u}}) { // select bits 15..18
    auto Other = Field;
    Other[At] = Word;
    const auto Text = renderBoundedSwitch(Other);
    EXPECT_NE(Text.find("case 15:"), std::string::npos) << Text;
    EXPECT_EQ(Text.find("case 16:"), std::string::npos) << Text;
  }

  // The high bit of this X field is outside the compared W register.
  auto CrossesWord = Field;
  CrossesWord[8] = 0x531d7c09;  // lsr w9, w0, #29
  CrossesWord[11] = 0xd35d8008; // ubfx x8, x0, #29, #4
  const auto Wide = renderBoundedSwitch(CrossesWord);
  EXPECT_NE(Wide.find("case 15:"), std::string::npos) << Wide;

  // The two cells reach the comparison through a join.
  auto Saved = Field;
  Saved[5] = Saved[8];
  Saved[6] = 0x34000061; // cbz w1, compare
  Saved[8] = 0xd503201f; // nop
  const auto Both = renderBoundedSwitch(Saved);
  EXPECT_NE(Both.find("case 6:"), std::string::npos) << Both;
  EXPECT_EQ(Both.find("case 7:"), std::string::npos) << Both;
  for (uint32_t Clobber : {0x2a0303e0u,    // mov w0, w3
                           0x2a0303e9u}) { // mov w9, w3
    Saved[7] = Clobber;
    const auto Text = renderBoundedSwitch(Saved);
    EXPECT_NE(Text.find("case 15:"), std::string::npos) << Text;
  }

  // A new load can return a different word even from the same address.
  auto Reread = Field;
  Reread[5] = 0xb9400020; // ldr w0, [x1]
  Reread[6] = Reread[8];
  Reread[7] = 0xb9000022; // str w2, [x1]
  Reread[8] = Reread[5];
  const auto Changed = renderBoundedSwitch(Reread);
  EXPECT_NE(Changed.find("case 15:"), std::string::npos) << Changed;
}

TEST(FastAArch64, BoundsAJumpTableIndexedByPackedComparisons) {
  const std::vector<uint32_t> Words = {
      0x7100001f, 0x1a9f07e8, // cmp w0, #0; cset w8, ne
      0x531d7108,             // lsl w8, w8, #3
      0x7100003f, 0x1a9f07e9, // cmp w1, #0; cset w9, ne
      0x2a090908,             // orr w8, w8, w9, lsl #2
      0x7100005f, 0x1a9f07e9, // cmp w2, #0; cset w9, ne
      0x2a090508,             // orr w8, w8, w9, lsl #1
      0x7100007f, 0x1a880508, // cmp w3, #0; cinc w8, w8, ne
      0x34000144,             // cbz w4, outside
  };
  auto Inserts = Words;
  Inserts[5] = 0x331e0128; // bfi w8, w9, #2, #1
  Inserts[8] = 0x331f0128; // bfi w8, w9, #1, #1
  for (const auto &Text :
       {renderBoundedSwitch(Words), renderBoundedSwitch(Inserts)}) {
    for (unsigned I = 0; I < 16; ++I)
      EXPECT_NE(Text.find("case " + std::to_string(I) + ":"), std::string::npos)
          << Text;
    EXPECT_EQ(Text.find("case 16:"), std::string::npos) << Text;
    EXPECT_EQ(Text.find("runtime target"), std::string::npos) << Text;
  }
  // A logical shift may select two high bits with no preceding test.
  // The table also has valid targets beyond those four possible entries.
  auto Shifted = Words;
  std::fill_n(Shifted.begin(), 11, 0xd503201fu);
  for (uint32_t Word : {0x531e7c08u,    // lsr w8, w0, #30
                        0xd37efc08u}) { // lsr x8, x0, #62
    Shifted[11] = Word;
    const auto Text = renderBoundedSwitch(Shifted);
    EXPECT_NE(Text.find("case 3:"), std::string::npos) << Text;
    EXPECT_EQ(Text.find("case 4:"), std::string::npos) << Text;
    EXPECT_EQ(Text.find("runtime target"), std::string::npos) << Text;
  }
  for (uint32_t Word : {0x131e7c08u,    // asr w8, w0, #30
                        0x1ac22408u,    // lsr w8, w0, w2
                        0xd35efc08u}) { // lsr x8, x0, #30
    Shifted[11] = Word;
    const auto Text = renderBoundedSwitch(Shifted);
    EXPECT_NE(Text.find("runtime target"), std::string::npos) << Text;
    EXPECT_EQ(Text.find("case 0:"), std::string::npos) << Text;
  }
  // An explicit range check may rule out some of the packed values.
  for (uint32_t Compare : {0x71001d1fu, 0xf1001d1fu}) {
    auto Tight = Words;
    Tight[9] = 0x1a880508;  // cinc w8, w8, ne
    Tight[10] = Compare;    // cmp w8/x8, #7
    Tight[11] = 0x54000148; // b.hi outside
    const auto Text = renderBoundedSwitch(Tight);
    EXPECT_NE(Text.find("case 7:"), std::string::npos) << Text;
    EXPECT_EQ(Text.find("case 8:"), std::string::npos) << Text;
    EXPECT_EQ(Text.find("runtime target"), std::string::npos) << Text;
  }
  // The same addressing mode uses all of x8 after two different loads
  // and a test of w8. Only the loads establish the untested high word.
  auto Joined = Words;
  std::fill_n(Joined.begin(), 10, 0xd503201fu); // nop
  Joined[0] = 0x34000083;                       // cbz w3, second
  Joined[1] = 0xb9400008;                       // ldr w8, [x0]
  Joined[2] = 0x14000008;                       // b test
  Joined[4] = 0xb9400028;                       // second: ldr w8, [x1]
  Joined[10] = 0x71001d1f;                      // test: cmp w8, #7
  Joined[11] = 0x54000148;                      // b.hi outside
  const auto Guarded = renderBoundedSwitch(Joined);
  EXPECT_NE(Guarded.find("case 7:"), std::string::npos) << Guarded;
  EXPECT_EQ(Guarded.find("case 8:"), std::string::npos) << Guarded;
  EXPECT_EQ(Guarded.find("runtime target"), std::string::npos) << Guarded;
  Joined[4] = 0xf9400028; // ldr x8, [x1] can carry arbitrary high bits
  const auto Wide = renderBoundedSwitch(Joined);
  EXPECT_NE(Wide.find("runtime target"), std::string::npos) << Wide;
  EXPECT_EQ(Wide.find("case 0:"), std::string::npos) << Wide;
  for (const auto &[At, Word] :
       {std::pair{0u, 0x34000185u}, // cbz w5, table load setup, bypassing w8
        std::pair{1u, 0x2a0503e8u}, // mov w8, w5, an arbitrary input
        std::pair{8u, 0x2a090108u}, // orr w8, w8, w9, CINC can carry
        std::pair{10u, 0x2a050108u}}) { // orr w8, w8, w5
    auto Open = Words;
    Open[At] = Word;
    const auto Text = renderBoundedSwitch(Open);
    EXPECT_NE(Text.find("runtime target, not followed"), std::string::npos)
        << Text;
    EXPECT_EQ(Text.find("case 15:"), std::string::npos) << Text;
  }
}

TEST(FastAArch64, NamesTheParametersOfAVariadicFunction) {
  // format saves x2 to x7 and the eight vector registers, and keeps the
  // address of the stack arguments, which on this machine lie where its
  // stack pointer starts: x0 and x1 are the parameters it names.
  const std::string Function = functionText(decompile(), "format");
  EXPECT_NE(Function.find("format(uint64_t x0, uint64_t x1, ...)"),
            std::string::npos)
      << Function;
  EXPECT_NE(Function.find("&stack_0"), std::string::npos) << Function;
}

TEST(FastAArch64, WritesAFunctionTheSameWhateverWasReadBeforeIt) {
  // many writes more register cells than the liveness masks have bits
  // for. One worker reads it and then after, which must not come out
  // keeping the registers it writes and nothing reads because the function
  // before it had no place for them.
  setWorkerThreadCount(1);
  const std::string Together = functionText(decompile(), "after");
  const std::string Alone = functionText(
      fasttest::decompile(fixtureImage(), {{After, "after"}}), "after");
  setWorkerThreadCount(0);
  EXPECT_EQ(Together, Alone);
  EXPECT_NE(Alone.find("return x0 + 2;"), std::string::npos) << Alone;
  EXPECT_EQ(Together.find("q3"), std::string::npos) << Together;
  // many itself ends where it returns: no register is kept after that.
  const std::string Many = functionText(decompile(), "many");
  EXPECT_NE(Many.find("return x1;\n}"), std::string::npos) << Many;
}

// A result left in its register across a branch, for a call that takes it
// there, at 0x401000:
//
//   main:    stp x29, x30, [sp, #-32]!; mov x29, sp; str x19, [sp, #16];
//            mov w19, w1; mov w0, #1; bl produce; cbz w19, 1f;
//            add w19, w19, #3; 1: bl consume; mov w0, w19;
//            ldr x19, [sp, #16]; ldp x29, x30, [sp], #32; ret
//   produce: cbz w0, 1f; mov w0, #5; 1: ret
//   consume: add w0, w0, #1; ret
constexpr uint8_t PassedOnCode[] = {
    0xfd, 0x7b, 0xbe, 0xa9, 0xfd, 0x03, 0x00, 0x91, 0xf3, 0x0b, 0x00,
    0xf9, 0xf3, 0x03, 0x01, 0x2a, 0x20, 0x00, 0x80, 0x52, 0x0b, 0x00,
    0x00, 0x94, 0x53, 0x00, 0x00, 0x34, 0x73, 0x0e, 0x00, 0x11, 0x0c,
    0x00, 0x00, 0x94, 0xe0, 0x03, 0x13, 0x2a, 0xf3, 0x0b, 0x40, 0xf9,
    0xfd, 0x7b, 0xc2, 0xa8, 0xc0, 0x03, 0x5f, 0xd6, 0x1f, 0x20, 0x03,
    0xd5, 0x1f, 0x20, 0x03, 0xd5, 0x1f, 0x20, 0x03, 0xd5, 0x40, 0x00,
    0x00, 0x34, 0xa0, 0x00, 0x80, 0x52, 0xc0, 0x03, 0x5f, 0xd6, 0x1f,
    0x20, 0x03, 0xd5, 0x00, 0x04, 0x00, 0x11, 0xc0, 0x03, 0x5f, 0xd6,
};

// A call that takes the register a result is left in reads that result,
// where a block begins between them as much as in one block: produce
// returns what it leaves there, though a path leaves the register alone.
TEST(FastAArch64, ReturnsAResultACallTakesWhereItWasLeft) {
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(PassedOnCode), std::end(PassedOnCode));
  const std::string Text = fasttest::decompile(
      Image,
      {{0x401000, "main"}, {0x401040, "produce"}, {0x401050, "consume"}});
  const std::string Produce = functionText(Text, "produce");
  EXPECT_NE(Produce.find("return 5;"), std::string::npos) << Produce;
  EXPECT_NE(Produce.find("return x0;"), std::string::npos) << Produce;
  const std::string Main = functionText(Text, "main");
  EXPECT_NE(Main.find("consume("), std::string::npos) << Main;
}

// Go's compiler calls a routine that saves every argument register, for what
// it is called by may hold a value in any. What some other call left in them
// by chance is no argument of a function between the two: nor does clears
// return what it leaves in the first.
TEST(FastAArch64, WhatACallLeavesAloneByChanceIsNoArgument) {
  constexpr uint32_t Words[] = {
      0xd28000a0,
      0xd65f03c0, // five: mov x0, #5; ret
      0xd10143ff,
      0xa90007e0, // saves: sub sp, sp, #0x50
      0xa9010fe2,
      0xa90217e4,
      0xa9031fe6, //   stp x0, x1, [sp]; and so on
      0xf90023fe,
      0x97fffff8, //   str x30, [sp, #0x40]; bl five
      0xf94023fe,
      0xa94007e0, //   ldr x30, [sp, #0x40]
      0xa9410fe2,
      0xa94217e4,
      0xa9431fe6, //   ldp x0, x1, [sp]; and so on
      0x910143ff,
      0xd65f03c0, //   add sp, sp, #0x50; ret
      0xa9bf7bfd,
      0x97ffffef,
      0x97fffff0, // middle: bl five; bl saves
      0xa8c17bfd,
      0xd65f03c0, //   ret
      0xf9400000,
      0xf900001f,
      0xd65f03c0, // clears: ldr x0, [x0];
                  //   str xzr, [x0]; ret
      0xa9bf7bfd,
      0x97fffffc,
      0x97fffff6, // work: bl clears; bl middle
      0xa8c17bfd,
      0xd65f03c0, //   ret
  };
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401060;
  const auto *Code = reinterpret_cast<const uint8_t *>(Words);
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable, Code,
                     Code + sizeof(Words));
  const std::string Text = fasttest::decompile(Image, {{0x401000, "five"},
                                                       {0x401008, "saves"},
                                                       {0x401040, "middle"},
                                                       {0x401054, "clears"},
                                                       {0x401060, "work"}});
  EXPECT_NE(Text.find("void clears("), std::string::npos) << Text;
}

TEST(FastAArch64, ReadsTheSameEntryInLinkedImagesAndMappedCode) {
  for (BinaryFormat Platform :
       {BinaryFormat::ELF, BinaryFormat::MachO, BinaryFormat::COFF}) {
    for (BinaryFormat Format : {Platform, BinaryFormat::Raw}) {
      BinaryImage Image = fixtureImage();
      fasttest::setFormat(Image, Format);
      Image.ConventionFormat = Platform;
      SCOPED_TRACE(Image.getFormatName());
      fast::FastDecompileOutput Out;
      auto Error =
          fast::fastDecompileFunction(Image, fixtureFunctions(), AddOne, Out);
      ASSERT_FALSE(static_cast<bool>(Error))
          << llvm::toString(std::move(Error));
      ASSERT_EQ(Out.Functions.size(), 1u);
      const auto &Fn = Out.Functions.front();
      EXPECT_TRUE(Fn.LeftOut.empty()) << Fn.LeftOut;
      EXPECT_NE(Fn.Text.find("return x0 + 1;"), std::string::npos) << Fn.Text;
      ASSERT_FALSE(Fn.Instructions.empty());
      EXPECT_EQ(Fn.Instructions.front().first, AddOne);
    }
  }
}

TEST(FastAArch64, MachOFoldsOnlyLiteralsClearOfDyldFixups) {
  BinaryImage Image = fixtureImage();
  fasttest::setFormat(Image, BinaryFormat::MachO);
  const auto ReadHalf = [&] {
    return fasttest::decompile(Image, {{Half, "half"}});
  };
  EXPECT_NE(ReadHalf().find("return 0.5;"), std::string::npos);
  // The double at 0x402008 partly overlaps a pointer slot.
  Image.ImportPtrSlots.emplace(0x402004, "_external");
  EXPECT_EQ(ReadHalf().find("return 0.5;"), std::string::npos);
}

} // namespace

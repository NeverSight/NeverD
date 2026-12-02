//===- FastFloatTests.cpp - Fast decompile route on floating code ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The fast decompile route on small hand-assembled images of floating
/// code: a register that holds floating values is a variable of their type;
/// a choice between two values is floating where most of what it is made
/// of is; a register of eight bytes a 32-bit function saves is left out as
/// any saved register is; RISC-V's floating instructions are C's operations
/// where they mean the same and intrinsics where they do not; and the sign
/// bit of a floating value, as integer operations change it, is C's
/// function of it.
///
//===----------------------------------------------------------------------===//

#include "FastTestImage.h"

#include <cstdint>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;
using fasttest::functionText;

namespace {

// The RISC-V image's code, at 0x401000, of 64-bit registers with both
// floating extensions:
//
//   f_add:    fadd.d fa0, fa0, fa1; ret
//   f_less:   flt.d a0, fa0, fa1; ret
//   f_fused:  fnmsub.d fa0, fa0, fa1, fa2; ret
//   f_trunc:  fcvt.w.d a0, fa0, rtz; ret
//   f_floor:  lla a5, two52; fld fa5, 0(a5); fabs.d fa4, fa0;
//             flt.d a5, fa4, fa5; beqz a5, out; fcvt.l.d a5, fa0, rdn;
//             fcvt.d.l fa5, a5, rdn; fsgnj.d fa0, fa5, fa0; out: ret
//   f_static: fadd.d fa0, fa0, fa1, rtz; ret
//   f_env:    fadd.d fa0, fa0, fa1; frflags a0; ret
//   f_range:  lla a5, low; fld fa5, 0(a5); fle.d a4, fa5, fa0;
//             lla a5, high; fld fa5, 0(a5); flt.d a5, fa0, fa5;
//             and a0, a4, a5; seqz a0, a0; ret
//
// and after it the doubles two52, 2^52; low, -2^63; and high, 2^63; then
//
//   f_zero:    seqz a0, a0; ret
//   f_nonzero: snez a0, a0; ret
constexpr uint8_t RISCVCode[] = {
    0x53, 0x75, 0xb5, 0x02, 0x67, 0x80, 0x00, 0x00, 0x53, 0x15, 0xb5, 0xa2,
    0x67, 0x80, 0x00, 0x00, 0x4b, 0x75, 0xb5, 0x62, 0x67, 0x80, 0x00, 0x00,
    0x53, 0x15, 0x05, 0xc2, 0x67, 0x80, 0x00, 0x00, 0x97, 0x07, 0x00, 0x00,
    0x93, 0x87, 0x87, 0x06, 0x87, 0xb7, 0x07, 0x00, 0x53, 0x27, 0xa5, 0x22,
    0xd3, 0x17, 0xf7, 0xa2, 0x63, 0x88, 0x07, 0x00, 0xd3, 0x27, 0x25, 0xc2,
    0xd3, 0xa7, 0x27, 0xd2, 0x53, 0x85, 0xa7, 0x22, 0x67, 0x80, 0x00, 0x00,
    0x53, 0x15, 0xb5, 0x02, 0x67, 0x80, 0x00, 0x00, 0x53, 0x75, 0xb5, 0x02,
    0x73, 0x25, 0x10, 0x00, 0x67, 0x80, 0x00, 0x00, 0x97, 0x07, 0x00, 0x00,
    0x93, 0x87, 0x47, 0x03, 0x87, 0xb7, 0x07, 0x00, 0x53, 0x87, 0xa7, 0xa2,
    0x97, 0x07, 0x00, 0x00, 0x93, 0x87, 0xc7, 0x02, 0x87, 0xb7, 0x07, 0x00,
    0xd3, 0x17, 0xf5, 0xa2, 0x33, 0x75, 0xf7, 0x00, 0x13, 0x35, 0x15, 0x00,
    0x67, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x30, 0x43,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xe0, 0xc3, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0xe0, 0x43, 0x13, 0x35, 0x15, 0x00, 0x67, 0x80, 0x00, 0x00,
    0x33, 0x35, 0xa0, 0x00, 0x67, 0x80, 0x00, 0x00,
};

constexpr va_t RISCVAdd = 0x401000, RISCVLess = 0x401008, RISCVFused = 0x401010,
               RISCVTrunc = 0x401018, RISCVFloor = 0x401020,
               RISCVStatic = 0x401048, RISCVEnvironment = 0x401050,
               RISCVRange = 0x40105c, RISCVZero = 0x4010a0,
               RISCVNonZero = 0x4010a8;

std::string riscvText() {
  BinaryImage Image;
  Image.Arch = Arch::RISCV64D;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = RISCVAdd;
  Image.RISCV.Multiply = Image.RISCV.Atomic = true;
  Image.RISCV.SingleFloat = Image.RISCV.DoubleFloat = true;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(RISCVCode), std::end(RISCVCode));
  return fasttest::decompile(Image, {{RISCVAdd, "f_add"},
                                     {RISCVLess, "f_less"},
                                     {RISCVFused, "f_fused"},
                                     {RISCVTrunc, "f_trunc"},
                                     {RISCVFloor, "f_floor"},
                                     {RISCVStatic, "f_static"},
                                     {RISCVEnvironment, "f_env"},
                                     {RISCVRange, "f_range"},
                                     {RISCVZero, "f_zero"},
                                     {RISCVNonZero, "f_nonzero"}});
}

// The AArch64 image's code, at 0x401000:
//
//   checkver: stp x29, x30, [sp, #-32]!; mov x29, sp; str d8, [sp, #16];
//             fmov d8, d0; bl one; fcmp d0, d8; cset w0, eq;
//             ldr d8, [sp, #16]; ldp x29, x30, [sp], #32; ret
//   one:      fmov d0, #1.0; ret
//   pick:     cmp w0, #0; scvtf d1, w1; fmov d2, x2; fcsel d0, d1, d2, eq;
//             fadd d0, d0, d0; ret
//   mixed:    stp x29, x30, [sp, #-32]!; mov x29, sp; str d8, [sp, #16];
//             fmov d8, d0; bl one; fcmp d0, d8; b.eq sum; fmov x0, d8;
//             add x0, x0, #1; b out; sum: fadd d1, d8, d8; fmov x0, d1;
//             out: ldr d8, [sp, #16]; ldp x29, x30, [sp], #32; ret
//   f_ne:     fcmp d0, d1; cset w0, ne; ret
//   f_ge:     fcmp d0, d1; cset w0, ge; ret
constexpr uint8_t AArch64Code[] = {
    0xfd, 0x7b, 0xbe, 0xa9, 0xfd, 0x03, 0x00, 0x91, 0xe8, 0x0b, 0x00, 0xfd,
    0x08, 0x40, 0x60, 0x1e, 0x06, 0x00, 0x00, 0x94, 0x00, 0x20, 0x68, 0x1e,
    0xe0, 0x17, 0x9f, 0x1a, 0xe8, 0x0b, 0x40, 0xfd, 0xfd, 0x7b, 0xc2, 0xa8,
    0xc0, 0x03, 0x5f, 0xd6, 0x00, 0x10, 0x6e, 0x1e, 0xc0, 0x03, 0x5f, 0xd6,
    0x1f, 0x00, 0x00, 0x71, 0x21, 0x00, 0x62, 0x1e, 0x42, 0x00, 0x67, 0x9e,
    0x20, 0x0c, 0x62, 0x1e, 0x00, 0x28, 0x60, 0x1e, 0xc0, 0x03, 0x5f, 0xd6,
    0xfd, 0x7b, 0xbe, 0xa9, 0xfd, 0x03, 0x00, 0x91, 0xe8, 0x0b, 0x00, 0xfd,
    0x08, 0x40, 0x60, 0x1e, 0xf4, 0xff, 0xff, 0x97, 0x00, 0x20, 0x68, 0x1e,
    0x80, 0x00, 0x00, 0x54, 0x00, 0x01, 0x66, 0x9e, 0x00, 0x04, 0x00, 0x91,
    0x03, 0x00, 0x00, 0x14, 0x01, 0x29, 0x68, 0x1e, 0x20, 0x00, 0x66, 0x9e,
    0xe8, 0x0b, 0x40, 0xfd, 0xfd, 0x7b, 0xc2, 0xa8, 0xc0, 0x03, 0x5f, 0xd6,
    0x00, 0x20, 0x61, 0x1e, 0xe0, 0x07, 0x9f, 0x1a, 0xc0, 0x03, 0x5f, 0xd6,
    0x00, 0x20, 0x61, 0x1e, 0xe0, 0xb7, 0x9f, 0x1a, 0xc0, 0x03, 0x5f, 0xd6,
};

constexpr va_t AArch64CheckVersion = 0x401000, AArch64One = 0x401028,
               AArch64Pick = 0x401030, AArch64Mixed = 0x401048,
               AArch64NotEqual = 0x401084, AArch64GreaterOrEqual = 0x401090;

std::string aarch64Text() {
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = AArch64CheckVersion;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(AArch64Code), std::end(AArch64Code));
  return fasttest::decompile(Image, {{AArch64CheckVersion, "checkver"},
                                     {AArch64One, "one"},
                                     {AArch64Pick, "pick"},
                                     {AArch64Mixed, "mixed"},
                                     {AArch64NotEqual, "f_ne"},
                                     {AArch64GreaterOrEqual, "f_ge"}});
}

// The ARM image's code, at 0x401000, of the convention that passes floating
// values in floating registers:
//
//   wide:  push {r4, lr}; vpush {d8}; vmov.f64 d8, d0; bl other;
//          vcmp.f64 d0, d8; vmrs APSR_nzcv, fpscr; moveq r0, #1;
//          movne r0, #0; vpop {d8}; pop {r4, pc}
//   other: vmov.f64 d0, #1.0; bx lr
constexpr uint8_t ARMCode[] = {
    0x10, 0x40, 0x2d, 0xe9, 0x02, 0x8b, 0x2d, 0xed, 0x40, 0x8b, 0xb0, 0xee,
    0x05, 0x00, 0x00, 0xeb, 0x48, 0x0b, 0xb4, 0xee, 0x10, 0xfa, 0xf1, 0xee,
    0x01, 0x00, 0xa0, 0x03, 0x00, 0x00, 0xa0, 0x13, 0x02, 0x8b, 0xbd, 0xec,
    0x10, 0x80, 0xbd, 0xe8, 0x00, 0x0b, 0xb7, 0xee, 0x1e, 0xff, 0x2f, 0xe1,
};

constexpr va_t ARMWide = 0x401000, ARMOther = 0x401028;

std::string armText() {
  BinaryImage Image;
  Image.Arch = Arch::ARM;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Mode = InstructionMode::MixedARMThumb;
  Image.Base = 0x400000;
  Image.Entry = ARMWide;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(ARMCode), std::end(ARMCode));
  Image.ARMCodeRegions = {
      {0x401000, 0x401000 + sizeof(ARMCode), ARMCodeRegionKind::ARM}};
  return fasttest::decompile(Image, {{ARMWide, "wide"}, {ARMOther, "other"}});
}

void expectHas(const std::string &Function,
               std::initializer_list<const char *> Parts) {
  for (const char *Part : Parts)
    EXPECT_NE(Function.find(Part), std::string::npos) << Part << "\n"
                                                      << Function;
}

// The x86-64 image's code, at 0x401000:
//
//   f_add:    addsd xmm0, xmm1; ret
//   f_less:   xor eax, eax; ucomisd xmm1, xmm0; seta al; ret
//   f_max:    maxsd xmm0, xmm1; ret
//   f_conv:   cvtsi2sd xmm0, edi; ret
//   f_trunc:  cvttsd2si rax, xmm0; ret
//   f_memory: addsd xmm0, qword ptr [rip + half]; ret
//   f_env:    stmxcsr dword ptr [rsp - 4]; addsd xmm0, xmm1;
//             mov eax, dword ptr [rsp - 4]; ret
//   f_branch: ucomisd xmm0, xmm1; ja greater; mov eax, esi; ret;
//             greater: mov eax, edi; ret
//   f_equal:  xor eax, eax; ucomisd xmm0, xmm1; setnp al; mov ecx, 0;
//             cmovne eax, ecx; ret
//   f_neg:    xorpd xmm0, xmmword ptr [rip + sign]; ret
//   f_inf:    movsd xmm0, qword ptr [rip + infinity]; ret
//
// and after it, at 0x401070, sign, the sign bits of two doubles; half,
// 0.5; and infinity.
constexpr uint8_t X86Code[] = {
    0xf2, 0x0f, 0x58, 0xc1, 0xc3, 0x31, 0xc0, 0x66, 0x0f, 0x2e, 0xc8, 0x0f,
    0x97, 0xc0, 0xc3, 0xf2, 0x0f, 0x5f, 0xc1, 0xc3, 0xf2, 0x0f, 0x2a, 0xc7,
    0xc3, 0xf2, 0x48, 0x0f, 0x2c, 0xc0, 0xc3, 0xf2, 0x0f, 0x58, 0x05, 0x59,
    0x00, 0x00, 0x00, 0xc3, 0x0f, 0xae, 0x5c, 0x24, 0xfc, 0xf2, 0x0f, 0x58,
    0xc1, 0x8b, 0x44, 0x24, 0xfc, 0xc3, 0x66, 0x0f, 0x2e, 0xc1, 0x77, 0x03,
    0x89, 0xf0, 0xc3, 0x89, 0xf8, 0xc3, 0x31, 0xc0, 0x66, 0x0f, 0x2e, 0xc1,
    0x0f, 0x9b, 0xc0, 0xb9, 0x00, 0x00, 0x00, 0x00, 0x0f, 0x45, 0xc1, 0xc3,
    0x66, 0x0f, 0x57, 0x05, 0x14, 0x00, 0x00, 0x00, 0xc3, 0xf2, 0x0f, 0x10,
    0x05, 0x23, 0x00, 0x00, 0x00, 0xc3, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0xe0, 0x3f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xf0, 0x7f,
};

constexpr va_t X86Add = 0x401000, X86Less = 0x401005, X86Max = 0x40100f,
               X86Conv = 0x401014, X86Trunc = 0x401019, X86Memory = 0x40101f,
               X86Environment = 0x401028, X86Branch = 0x401036,
               X86Equal = 0x401042, X86Negate = 0x401054,
               X86Infinity = 0x40105d;

std::string x86Text() {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = X86Add;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(X86Code), std::end(X86Code));
  return fasttest::decompile(Image, {{X86Add, "f_add"},
                                     {X86Less, "f_less"},
                                     {X86Max, "f_max"},
                                     {X86Conv, "f_conv"},
                                     {X86Trunc, "f_trunc"},
                                     {X86Memory, "f_memory"},
                                     {X86Environment, "f_env"},
                                     {X86Branch, "f_branch"},
                                     {X86Equal, "f_equal"},
                                     {X86Negate, "f_neg"},
                                     {X86Infinity, "f_inf"}});
}

// An SSE instruction that leaves MXCSR alone is C's operation: the minimum
// and maximum are the choice x86 makes, the second operand where the first
// is no smaller (larger) or either is a NaN.
TEST(FastFloat, ReadsX86FloatingInstructionsAsCOperations) {
  const std::string Text = x86Text();
  expectHas(functionText(Text, "f_add"),
            {"f_add(double xmm0_0, double xmm1_0)", "return xmm0_0 + xmm1_0;"});
  expectHas(functionText(Text, "f_max"),
            {"return xmm1_0 < xmm0_0 ? xmm0_0 : xmm1_0;"});
  expectHas(functionText(Text, "f_conv"), {"return (double)(int32_t)rdi;"});
  expectHas(functionText(Text, "f_trunc"), {"return (int64_t)xmm0_0;"});
  // A number read from memory the image never changes is that number.
  expectHas(functionText(Text, "f_memory"), {"return xmm0_0 + 0.5;"});
  expectHas(functionText(Text, "f_inf"), {"return __builtin_inf();"});
  // The sign bit flipped by a mask the image keeps is a negation.
  expectHas(functionText(Text, "f_neg"), {"return -xmm0_0;"});
  for (const char *Name :
       {"f_add", "f_max", "f_conv", "f_trunc", "f_memory", "f_inf", "f_neg"}) {
    const std::string Function = functionText(Text, Name);
    EXPECT_EQ(Function.find("__neverd_x86"), std::string::npos) << Function;
  }
}

// The flags of a comparison are the outcomes it holds for; the conditions
// that read them are the one comparison they amount to.
TEST(FastFloat, ReadsX86ComparisonFlagsAsComparisons) {
  const std::string Text = x86Text();
  expectHas(functionText(Text, "f_less"), {"return xmm0_0 < xmm1_0;"});
  expectHas(functionText(Text, "f_branch"), {"if (xmm1_0 < xmm0_0) {"});
  expectHas(functionText(Text, "f_equal"), {"return xmm0_0 == xmm1_0;"});
}

// A function that stores MXCSR sees the flags its floating instructions
// raise, in their order: they stay intrinsics.
TEST(FastFloat, KeepsX86FloatingInstructionsOfAFunctionThatReadsMXCSR) {
  expectHas(functionText(x86Text(), "f_env"),
            {"___mm_getcsr(&local_4);",
             "__neverd_x86_fp_add_state(xmm0_0, xmm1_0, v1)"});
}

TEST(FastFloat, ReadsRISCVFloatingInstructionsAsCOperations) {
  const std::string Text = riscvText();
  expectHas(functionText(Text, "f_add"),
            {"f_add(double fa0_0, double fa1_0)", "return fa0_0 + fa1_0;"});
  expectHas(functionText(Text, "f_less"), {"return fa0_0 < fa1_0;"});
  // fnmsub is -(a*b)+c, rounded once.
  expectHas(functionText(Text, "f_fused"),
            {"return __builtin_fma(-fa0_0, fa1_0, fa2_0);"});
  // A conversion that rounds toward zero is C's.
  expectHas(functionText(Text, "f_trunc"), {"return (int32_t)fa0_0;"});
  for (const char *Name : {"f_add", "f_less", "f_fused", "f_trunc"}) {
    const std::string Function = functionText(Text, Name);
    EXPECT_EQ(Function.find("__neverd_riscv_floating"), std::string::npos)
        << Function;
  }
}

// GCC's floor of a double: rounded down to an integer and back where it
// may have a fraction, the sign kept for a negative number made zero. The
// integer is one a double converted to, which converts back exactly
// whatever the rounding field says.
TEST(FastFloat, ReadsRISCVFloorAsTheFunctionsItIsMadeOf) {
  const std::string Function = functionText(riscvText(), "f_floor");
  expectHas(Function,
            {"if (__builtin_fabs(fa0_0) < ",
             "fa0_0 = __builtin_copysign((double)(int64_t)__builtin_floor("
             "fa0_0), fa0_0);"});
  EXPECT_EQ(Function.find("__neverd_riscv_floating"), std::string::npos)
      << Function;
}

// An addition that rounds toward zero is no C operation; nor is one of a
// function that reads the flags floating operations raise, in their order.
TEST(FastFloat, KeepsRISCVFloatingInstructionsCDoesNotHave) {
  const std::string Text = riscvText();
  const std::string Static = functionText(Text, "f_static");
  expectHas(Static, {"__neverd_riscv_floating(9, fa0_0, fa1_0)"});
  EXPECT_EQ(Static.find(" + "), std::string::npos) << Static;
  const std::string Environment = functionText(Text, "f_env");
  expectHas(Environment, {"__neverd_riscv_floating(0xf, fa0_0, fa1_0)",
                          "__neverd_riscv_fp_control(4)"});
  EXPECT_EQ(Environment.find(" + "), std::string::npos) << Environment;
}

// Floating comparisons are truth values: two of them combined by integer
// operations, and the result tested against zero, are C's && and !.
TEST(FastFloat, CombinesFloatingComparisonsAsTruthValues) {
  expectHas(functionText(riscvText(), "f_range"),
            {"return !(v1 <= fa0_0 && fa0_0 < v2);"});
}

// Without a sign, a value below one is zero and one above zero is not.
TEST(FastFloat, WritesAnUnsignedComparisonWithOneOrZeroAsATestOfZero) {
  const std::string Text = riscvText();
  expectHas(functionText(Text, "f_zero"), {"return a0 == 0;"});
  expectHas(functionText(Text, "f_nonzero"), {"return a0 != 0;"});
}

TEST(FastFloat, WritesFloatingRegistersAsFloatingVariables) {
  const std::string Text = aarch64Text();
  // d8 keeps d0 across the call: no bits are reinterpreted anywhere.
  const std::string CheckVersion = functionText(Text, "checkver");
  expectHas(CheckVersion,
            {"checkver(double q0_0)", "double v1 = __float_result();",
             "return q0_0 == v1;"});
  EXPECT_EQ(CheckVersion.find("__builtin_bit_cast"), std::string::npos)
      << CheckVersion;
  // A constant in the floating result register is a floating number.
  expectHas(functionText(Text, "one"), {"return 1.0;"});
}

// A condition that reads the flags of a floating comparison is the
// comparison it amounts to: "not equal" holds where the two are unordered,
// as C's != does, and "greater or equal", N == V, where neither is a NaN.
TEST(FastFloat, ReadsAArch64ConditionsOfAComparisonAsComparisons) {
  const std::string Text = aarch64Text();
  expectHas(functionText(Text, "f_ne"), {"return q0_0 != q1_0;"});
  expectHas(functionText(Text, "f_ge"), {"return q1_0 <= q0_0;"});
}

// A choice whose values are floating, read by a floating addition, is
// floating: so is an integer register it chooses that nothing else reads.
TEST(FastFloat, WritesAChoiceOfFloatingValuesAsFloating) {
  expectHas(functionText(aarch64Text(), "pick"),
            {"pick(uint64_t x0, uint64_t x1, double x2)",
             "double v1 = (uint32_t)x0 == 0 ? (double)(int32_t)x1 : x2;",
             "return v1 + v1;"});
}

// d8 holds a double where it takes d0's and where it is added, and an
// integer where one is added to it: it is a double, and its bits are
// reinterpreted where the integer is read.
TEST(FastFloat, TypesARegisterAsMostOfWhatItHoldsIs) {
  expectHas(functionText(aarch64Text(), "mixed"),
            {"double q8_0;", "q8_0 = q0_0;",
             "return __builtin_bit_cast(uint64_t, q8_0 + q8_0);",
             "return __builtin_bit_cast(uint64_t, q8_0) + 1;"});
}

// A 32-bit function saves a floating register of eight bytes as it saves
// one of four: the save is left out of the text.
TEST(FastFloat, LeavesOutTheSaveOfAFloatingRegisterWiderThanAnAddress) {
  const std::string Text = armText();
  const std::string Wide = functionText(Text, "wide");
  expectHas(Wide, {"wide(double s0_0)", "double v1 = __float_result();",
                   "return s0_0 == v1;"});
  EXPECT_EQ(Wide.find("local_"), std::string::npos) << Wide;
  expectHas(functionText(Text, "other"), {"return 1.0;"});
}

} // namespace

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
/// where they mean the same and intrinsics where they do not; the sign bit
/// of a floating value, as integer operations change it, is C's function of
/// it; and x87's register stack is read in the order control reaches its
/// instructions, its values long doubles.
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

// A RISC-V image of the same machine, at 0x401000, of conversions to an
// integer and back that a test may bound, after K, the double 2^52, unless
// named otherwise:
//
//   f_unguarded: fcvt.l.d a5, fa0, rdn; fcvt.d.l fa0, a5, rdn; ret
//   f_outside:   lla a5, K; fld fa5, 0(a5); fabs.d fa4, fa0;
//                flt.d a5, fa4, fa5; bnez a5, out; fcvt.l.d a5, fa0, rdn;
//                fcvt.d.l fa0, a5, rdn; out: ret
//   f_other:     as f_floor, but fabs.d fa4, fa1
//   f_moved:     as f_floor, but fmv.d fa0, fa1 before the branch
//   f_joined:    as f_outside, but beqz a0, out after the branch
//   f_called:    addi sp, sp, -16; sd ra, 8(sp); lla a5, K;
//                fld fa5, 0(a5); fabs.d fa4, fa0; flt.d s1, fa4, fa5;
//                jal g_set; beqz s1, out; fcvt.l.d a5, fa0, rdn;
//                fcvt.d.l fa0, a5, rdn; out: ld ra, 8(sp); addi sp, sp, 16;
//                ret
//   g_set:       fmv.d fa0, fa1; ret
//   f_narrow:    as f_floor, but fcvt.s.l fa0, a5, rdn back
//   f_halved:    as f_narrow, with K the double 2^23
//   f_wide:      as f_floor, with K the double 2^62
//   f_huge:      as f_floor, with K the double 2^64
//   f_single:    as f_floor of a float, with K the float 2^23: flw, fabs.s,
//                flt.s, fcvt.w.s, fcvt.s.w fa5, fsgnj.s
//   f_hoisted:   as f_floor, but fcvt.l.d a5, fa0, rdn before the test
//   f_range:     lla a5, MIN; fld fa5, 0(a5); fle.d a4, fa5, fa0;
//                lla a5, MAX; fld fa5, 0(a5); flt.d a5, fa0, fa5;
//                and a4, a4, a5; li a0, 0; beqz a4, out;
//                fcvt.l.d a0, fa0, rtz; out: ret
//   f_either:    as f_range, but flt.d a4, fa0, fa5 against MIN,
//                fle.d a5, fa5, fa0 against MAX, or, and bnez
//   f_result:    as f_called, but jal g_set before the test
//   f_atmost:    lla a5, MAX; fld fa5, 0(a5); fle.d a4, fa0, fa5; li a0, 0;
//                beqz a4, out; fcvt.l.d a0, fa0, rtz; out: ret
//   f_equal:     as f_atmost, but feq.d a4, fa0, fa1 alone
//   f_notboth:   as f_range, but bnez
//   f_nanor:     feq.d a4, fa0, fa0; seqz a4, a4; or a4, a4, a0; li a0, 0;
//                beqz a4, out; fcvt.l.d a0, fa0, rtz; out: ret
//   f_upto:      as f_floor, but flt.d a4, fa0, fa5 with K the double 2^64
//   f_same:      feq.d a4, fa0, fa1; li a0, 0; bnez a4, convert; ret;
//                convert: fcvt.l.d a0, fa0, rtz; ret
//   f_rejoined:  as f_floor, but beqz a5, other; convert: fcvt.l.d a5, fa0,
//                rdn; fcvt.d.l fa0, a5, rdn; ret; other: bnez a0, convert;
//                ret
//
// with MIN the double -2^63 and MAX the double 2^63;
//
// f_floor being lla a5, K; fld fa5, 0(a5); fabs.d fa4, fa0;
// flt.d a5, fa4, fa5; beqz a5, out; fcvt.l.d a5, fa0, rdn;
// fcvt.d.l fa0, a5, rdn; out: ret. The constants follow the code.
constexpr uint8_t RISCVBoundCode[] = {
    0xd3, 0x27, 0x25, 0xc2, 0x53, 0xa5, 0x27, 0xd2, 0x67, 0x80, 0x00, 0x00,
    0x97, 0x07, 0x00, 0x00, 0x93, 0x87, 0xc7, 0x33, 0x87, 0xb7, 0x07, 0x00,
    0x53, 0x27, 0xa5, 0x22, 0xd3, 0x17, 0xf7, 0xa2, 0x63, 0x96, 0x07, 0x00,
    0xd3, 0x27, 0x25, 0xc2, 0x53, 0xa5, 0x27, 0xd2, 0x67, 0x80, 0x00, 0x00,
    0x97, 0x07, 0x00, 0x00, 0x93, 0x87, 0x87, 0x31, 0x87, 0xb7, 0x07, 0x00,
    0x53, 0xa7, 0xb5, 0x22, 0xd3, 0x17, 0xf7, 0xa2, 0x63, 0x86, 0x07, 0x00,
    0xd3, 0x27, 0x25, 0xc2, 0x53, 0xa5, 0x27, 0xd2, 0x67, 0x80, 0x00, 0x00,
    0x97, 0x07, 0x00, 0x00, 0x93, 0x87, 0x47, 0x2f, 0x87, 0xb7, 0x07, 0x00,
    0x53, 0x27, 0xa5, 0x22, 0xd3, 0x17, 0xf7, 0xa2, 0x53, 0x85, 0xb5, 0x22,
    0x63, 0x86, 0x07, 0x00, 0xd3, 0x27, 0x25, 0xc2, 0x53, 0xa5, 0x27, 0xd2,
    0x67, 0x80, 0x00, 0x00, 0x97, 0x07, 0x00, 0x00, 0x93, 0x87, 0xc7, 0x2c,
    0x87, 0xb7, 0x07, 0x00, 0x53, 0x27, 0xa5, 0x22, 0xd3, 0x17, 0xf7, 0xa2,
    0x63, 0x94, 0x07, 0x00, 0x63, 0x06, 0x05, 0x00, 0xd3, 0x27, 0x25, 0xc2,
    0x53, 0xa5, 0x27, 0xd2, 0x67, 0x80, 0x00, 0x00, 0x13, 0x01, 0x01, 0xff,
    0x23, 0x34, 0x11, 0x00, 0x97, 0x07, 0x00, 0x00, 0x93, 0x87, 0xc7, 0x29,
    0x87, 0xb7, 0x07, 0x00, 0x53, 0x27, 0xa5, 0x22, 0xd3, 0x14, 0xf7, 0xa2,
    0xef, 0x00, 0xc0, 0x01, 0x63, 0x86, 0x04, 0x00, 0xd3, 0x27, 0x25, 0xc2,
    0x53, 0xa5, 0x27, 0xd2, 0x83, 0x30, 0x81, 0x00, 0x13, 0x01, 0x01, 0x01,
    0x67, 0x80, 0x00, 0x00, 0x53, 0x85, 0xb5, 0x22, 0x67, 0x80, 0x00, 0x00,
    0x97, 0x07, 0x00, 0x00, 0x93, 0x87, 0x47, 0x26, 0x87, 0xb7, 0x07, 0x00,
    0x53, 0x27, 0xa5, 0x22, 0xd3, 0x17, 0xf7, 0xa2, 0x63, 0x86, 0x07, 0x00,
    0xd3, 0x27, 0x25, 0xc2, 0x53, 0xa5, 0x27, 0xd0, 0x67, 0x80, 0x00, 0x00,
    0x97, 0x07, 0x00, 0x00, 0x93, 0x87, 0x87, 0x25, 0x87, 0xb7, 0x07, 0x00,
    0x53, 0x27, 0xa5, 0x22, 0xd3, 0x17, 0xf7, 0xa2, 0x63, 0x86, 0x07, 0x00,
    0xd3, 0x27, 0x25, 0xc2, 0x53, 0xa5, 0x27, 0xd0, 0x67, 0x80, 0x00, 0x00,
    0x97, 0x07, 0x00, 0x00, 0x93, 0x87, 0x47, 0x22, 0x87, 0xb7, 0x07, 0x00,
    0x53, 0x27, 0xa5, 0x22, 0xd3, 0x17, 0xf7, 0xa2, 0x63, 0x86, 0x07, 0x00,
    0xd3, 0x27, 0x25, 0xc2, 0x53, 0xa5, 0x27, 0xd2, 0x67, 0x80, 0x00, 0x00,
    0x97, 0x07, 0x00, 0x00, 0x93, 0x87, 0x87, 0x20, 0x87, 0xb7, 0x07, 0x00,
    0x53, 0x27, 0xa5, 0x22, 0xd3, 0x17, 0xf7, 0xa2, 0x63, 0x86, 0x07, 0x00,
    0xd3, 0x27, 0x25, 0xc2, 0x53, 0xa5, 0x27, 0xd2, 0x67, 0x80, 0x00, 0x00,
    0x97, 0x07, 0x00, 0x00, 0x93, 0x87, 0x47, 0x20, 0x87, 0xa7, 0x07, 0x00,
    0x53, 0x27, 0xa5, 0x20, 0xd3, 0x17, 0xf7, 0xa0, 0x63, 0x88, 0x07, 0x00,
    0xd3, 0x27, 0x05, 0xc0, 0xd3, 0xa7, 0x07, 0xd0, 0x53, 0x85, 0xa7, 0x20,
    0x67, 0x80, 0x00, 0x00, 0x17, 0x07, 0x00, 0x00, 0x13, 0x07, 0xc7, 0x1a,
    0x87, 0x37, 0x07, 0x00, 0xd3, 0x27, 0x25, 0xc2, 0x53, 0x27, 0xa5, 0x22,
    0x53, 0x17, 0xf7, 0xa2, 0x63, 0x04, 0x07, 0x00, 0x53, 0xa5, 0x27, 0xd2,
    0x67, 0x80, 0x00, 0x00, 0x97, 0x07, 0x00, 0x00, 0x93, 0x87, 0x87, 0x1a,
    0x87, 0xb7, 0x07, 0x00, 0x53, 0x87, 0xa7, 0xa2, 0x97, 0x07, 0x00, 0x00,
    0x93, 0x87, 0x07, 0x1a, 0x87, 0xb7, 0x07, 0x00, 0xd3, 0x17, 0xf5, 0xa2,
    0x33, 0x77, 0xf7, 0x00, 0x13, 0x05, 0x00, 0x00, 0x63, 0x04, 0x07, 0x00,
    0x53, 0x15, 0x25, 0xc2, 0x67, 0x80, 0x00, 0x00, 0x97, 0x07, 0x00, 0x00,
    0x93, 0x87, 0x47, 0x17, 0x87, 0xb7, 0x07, 0x00, 0x53, 0x17, 0xf5, 0xa2,
    0x97, 0x07, 0x00, 0x00, 0x93, 0x87, 0xc7, 0x16, 0x87, 0xb7, 0x07, 0x00,
    0xd3, 0x87, 0xa7, 0xa2, 0x33, 0x67, 0xf7, 0x00, 0x13, 0x05, 0x00, 0x00,
    0x63, 0x14, 0x07, 0x00, 0x53, 0x15, 0x25, 0xc2, 0x67, 0x80, 0x00, 0x00,
    0x13, 0x01, 0x01, 0xff, 0x23, 0x34, 0x11, 0x00, 0xef, 0xf0, 0xdf, 0xea,
    0x97, 0x07, 0x00, 0x00, 0x93, 0x87, 0x47, 0x11, 0x87, 0xb7, 0x07, 0x00,
    0x53, 0x27, 0xa5, 0x22, 0xd3, 0x17, 0xf7, 0xa2, 0x63, 0x86, 0x07, 0x00,
    0xd3, 0x27, 0x25, 0xc2, 0x53, 0xa5, 0x27, 0xd2, 0x83, 0x30, 0x81, 0x00,
    0x13, 0x01, 0x01, 0x01, 0x67, 0x80, 0x00, 0x00, 0x97, 0x07, 0x00, 0x00,
    0x93, 0x87, 0x07, 0x11, 0x87, 0xb7, 0x07, 0x00, 0x53, 0x07, 0xf5, 0xa2,
    0x13, 0x05, 0x00, 0x00, 0x63, 0x04, 0x07, 0x00, 0x53, 0x15, 0x25, 0xc2,
    0x67, 0x80, 0x00, 0x00, 0x53, 0x27, 0xb5, 0xa2, 0x13, 0x05, 0x00, 0x00,
    0x63, 0x04, 0x07, 0x00, 0x53, 0x15, 0x25, 0xc2, 0x67, 0x80, 0x00, 0x00,
    0x97, 0x07, 0x00, 0x00, 0x93, 0x87, 0x47, 0x0d, 0x87, 0xb7, 0x07, 0x00,
    0x53, 0x87, 0xa7, 0xa2, 0x97, 0x07, 0x00, 0x00, 0x93, 0x87, 0xc7, 0x0c,
    0x87, 0xb7, 0x07, 0x00, 0xd3, 0x17, 0xf5, 0xa2, 0x33, 0x77, 0xf7, 0x00,
    0x13, 0x05, 0x00, 0x00, 0x63, 0x14, 0x07, 0x00, 0x53, 0x15, 0x25, 0xc2,
    0x67, 0x80, 0x00, 0x00, 0x53, 0x27, 0xa5, 0xa2, 0x13, 0x37, 0x17, 0x00,
    0x33, 0x67, 0xa7, 0x00, 0x13, 0x05, 0x00, 0x00, 0x63, 0x04, 0x07, 0x00,
    0x53, 0x15, 0x25, 0xc2, 0x67, 0x80, 0x00, 0x00, 0x97, 0x07, 0x00, 0x00,
    0x93, 0x87, 0x47, 0x07, 0x87, 0xb7, 0x07, 0x00, 0x53, 0x17, 0xf5, 0xa2,
    0x63, 0x06, 0x07, 0x00, 0xd3, 0x27, 0x25, 0xc2, 0x53, 0xa5, 0x27, 0xd2,
    0x67, 0x80, 0x00, 0x00, 0x53, 0x27, 0xb5, 0xa2, 0x13, 0x05, 0x00, 0x00,
    0x63, 0x14, 0x07, 0x00, 0x67, 0x80, 0x00, 0x00, 0x53, 0x15, 0x25, 0xc2,
    0x67, 0x80, 0x00, 0x00, 0x97, 0x07, 0x00, 0x00, 0x93, 0x87, 0xc7, 0x02,
    0x87, 0xb7, 0x07, 0x00, 0x53, 0x27, 0xa5, 0x22, 0xd3, 0x17, 0xf7, 0xa2,
    0x63, 0x88, 0x07, 0x00, 0xd3, 0x27, 0x25, 0xc2, 0x53, 0xa5, 0x27, 0xd2,
    0x67, 0x80, 0x00, 0x00, 0xe3, 0x1a, 0x05, 0xfe, 0x67, 0x80, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x30, 0x43, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0xd0, 0x43, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xf0, 0x43,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x60, 0x41, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0xe0, 0xc3, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xe0, 0x43,
    0x00, 0x00, 0x00, 0x4b, 0x00, 0x00, 0x00, 0x00,
};

std::string riscvBoundText() {
  BinaryImage Image;
  Image.Arch = Arch::RISCV64D;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  Image.RISCV.Multiply = Image.RISCV.Atomic = true;
  Image.RISCV.SingleFloat = Image.RISCV.DoubleFloat = true;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(RISCVBoundCode), std::end(RISCVBoundCode));
  return fasttest::decompile(
      Image, {{0x401000, "f_unguarded"}, {0x40100c, "f_outside"},
              {0x401030, "f_other"},     {0x401054, "f_moved"},
              {0x40107c, "f_joined"},    {0x4010a4, "f_called"},
              {0x4010dc, "g_set"},       {0x4010e4, "f_narrow"},
              {0x401108, "f_halved"},    {0x40112c, "f_wide"},
              {0x401150, "f_huge"},      {0x401174, "f_single"},
              {0x40119c, "f_hoisted"},   {0x4011c0, "f_range"},
              {0x4011f4, "f_either"},    {0x401228, "f_result"},
              {0x401260, "f_atmost"},    {0x401280, "f_equal"},
              {0x401294, "f_notboth"},   {0x4012c8, "f_nanor"},
              {0x4012e4, "f_upto"},      {0x401304, "f_same"},
              {0x40131c, "f_rejoined"}});
}

// A 32-bit RISC-V image with both floating extensions, at 0x401000:
//
//   f_less:   flt.d a0, fa0, fa1; ret
//   f_equal:  feq.d a0, fa0, fa1; ret
//   f_atmost: fle.d a0, fa0, fa1; ret
//   f_class:  fclass.d a0, fa0; ret
//   f_single: flt.s a0, fa0, fa1; ret
constexpr uint8_t RISCV32Code[] = {
    0x53, 0x15, 0xb5, 0xa2, 0x67, 0x80, 0x00, 0x00, 0x53, 0x25,
    0xb5, 0xa2, 0x67, 0x80, 0x00, 0x00, 0x53, 0x05, 0xb5, 0xa2,
    0x67, 0x80, 0x00, 0x00, 0x53, 0x15, 0x05, 0xe2, 0x67, 0x80,
    0x00, 0x00, 0x53, 0x15, 0xb5, 0xa0, 0x67, 0x80, 0x00, 0x00,
};

std::string riscv32Text() {
  BinaryImage Image;
  Image.Arch = Arch::RISCV32D;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  Image.RISCV.Multiply = Image.RISCV.Atomic = true;
  Image.RISCV.SingleFloat = Image.RISCV.DoubleFloat = true;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(RISCV32Code), std::end(RISCV32Code));
  return fasttest::decompile(Image, {{0x401000, "f_less"},
                                     {0x401008, "f_equal"},
                                     {0x401010, "f_atmost"},
                                     {0x401018, "f_class"},
                                     {0x401020, "f_single"}});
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
// 0.5; and infinity; then
//
//   f_long:   fld tbyte ptr [rdi]; ret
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
    0xdb, 0x2f, 0xc3,
};

constexpr va_t X86Add = 0x401000, X86Less = 0x401005, X86Max = 0x40100f,
               X86Conv = 0x401014, X86Trunc = 0x401019, X86Memory = 0x40101f,
               X86Environment = 0x401028, X86Branch = 0x401036,
               X86Equal = 0x401042, X86Negate = 0x401054,
               X86Infinity = 0x40105d, X86LongDouble = 0x401090;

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
                                     {X86Infinity, "f_inf"},
                                     {X86LongDouble, "f_long"}});
}

// The 32-bit x86 image's code, at 0x401000, of x87 instructions; the
// slots of the imports sin, which the catalog says returns a floating
// value, and mystery, of which nothing is known, are at 0x403000:
//
//   x_add:      fld qword ptr [esp+4]; fadd qword ptr [esp+12]; ret
//   x_trap:     fld qword ptr [esp+4]; cmp dword ptr [esp+12], 0; je 1f;
//               fld1; ud2; 1: ret
//   x_sin:      sub esp, 12; fld qword ptr [esp+16]; fstp qword ptr [esp];
//               call dword ptr [sin]; add esp, 12; ret
//   x_one:      fld1; ret
//   x_call_one: call x_one; ret
//   x_inferred: call dword ptr [mystery]; fadd st(0), st(0); ret
//   x_across:   call dword ptr [mystery]; cmp dword ptr [esp+4], 0; je 1f;
//               fchs; 1: ret
//   x_less:     fld qword ptr [esp+4]; fld qword ptr [esp+12]; fucompp;
//               fnstsw ax; test ah, 0x45; sete al; movzx eax, al; ret
//   x_ge:       fld qword ptr [esp+12]; fld qword ptr [esp+4]; fucompp;
//               fnstsw ax; sahf; setae al; movzx eax, al; ret
//   x_greater:  fld qword ptr [esp+12]; fld qword ptr [esp+4];
//               fucomip st, st(1); fstp st(0); seta al; movzx eax, al; ret
//   x_toint:    sub esp, 8; fld qword ptr [esp+12]; fnstcw word ptr [esp+6];
//               movzx eax, word ptr [esp+6]; or ah, 0x0c;
//               mov word ptr [esp+4], ax; fldcw word ptr [esp+4];
//               fistp dword ptr [esp]; fldcw word ptr [esp+6];
//               mov eax, dword ptr [esp]; add esp, 8; ret
//   x_round:    sub esp, 4; fld qword ptr [esp+8]; fistp dword ptr [esp];
//               mov eax, dword ptr [esp]; add esp, 4; ret
//   x_bad:      fld1; fadd st(0), st(1); ret
//   x_unequal:  cmp dword ptr [esp+4], 0; je 1f; fld1; 1: ret
//   x_two:      fld1; fldz; ret
//   x_callfull: fld1; call x_one; faddp st(1), st; ret
//   x_mmx:      movd mm0, dword ptr [esp+4]; movd eax, mm0; ret
//   x_later:    call dword ptr [mystery]; cmp dword ptr [esp+4], 0; je 2f;
//               call x_one; cmp dword ptr [esp+8], 0; jne 1f; fchs;
//               1: fstp st(0); 2: xor eax, eax; ret
//   x_leaves:   cmp dword ptr [esp+4], 0; je 1f; fld1; ret; 1: ret
//   x_getcw:    sub esp, 4; fnstcw word ptr [esp]; movzx eax, word ptr [esp];
//               add esp, 4; ret
//   x_setcw:    fld qword ptr [esp+4]; fldcw word ptr [esp+12]; fchs; ret
//   x_round2:   cmp dword ptr [esp+12], 0; je 1f; fld qword ptr [esp+4];
//               sub esp, 4; fistp dword ptr [esp]; pop eax; ret;
//               1: xor eax, eax; ret
constexpr uint8_t X87Code[] = {
    0xdd, 0x44, 0x24, 0x04, 0xdc, 0x44, 0x24, 0x0c, 0xc3, 0xdd, 0x44, 0x24,
    0x04, 0x83, 0x7c, 0x24, 0x0c, 0x00, 0x74, 0x04, 0xd9, 0xe8, 0x0f, 0x0b,
    0xc3, 0x83, 0xec, 0x0c, 0xdd, 0x44, 0x24, 0x10, 0xdd, 0x1c, 0x24, 0xff,
    0x15, 0x00, 0x30, 0x40, 0x00, 0x83, 0xc4, 0x0c, 0xc3, 0xd9, 0xe8, 0xc3,
    0xe8, 0xf8, 0xff, 0xff, 0xff, 0xc3, 0xff, 0x15, 0x04, 0x30, 0x40, 0x00,
    0xd8, 0xc0, 0xc3, 0xff, 0x15, 0x04, 0x30, 0x40, 0x00, 0x83, 0x7c, 0x24,
    0x04, 0x00, 0x74, 0x02, 0xd9, 0xe0, 0xc3, 0xdd, 0x44, 0x24, 0x04, 0xdd,
    0x44, 0x24, 0x0c, 0xda, 0xe9, 0xdf, 0xe0, 0xf6, 0xc4, 0x45, 0x0f, 0x94,
    0xc0, 0x0f, 0xb6, 0xc0, 0xc3, 0xdd, 0x44, 0x24, 0x0c, 0xdd, 0x44, 0x24,
    0x04, 0xda, 0xe9, 0xdf, 0xe0, 0x9e, 0x0f, 0x93, 0xc0, 0x0f, 0xb6, 0xc0,
    0xc3, 0xdd, 0x44, 0x24, 0x0c, 0xdd, 0x44, 0x24, 0x04, 0xdf, 0xe9, 0xdd,
    0xd8, 0x0f, 0x97, 0xc0, 0x0f, 0xb6, 0xc0, 0xc3, 0x83, 0xec, 0x08, 0xdd,
    0x44, 0x24, 0x0c, 0xd9, 0x7c, 0x24, 0x06, 0x0f, 0xb7, 0x44, 0x24, 0x06,
    0x80, 0xcc, 0x0c, 0x66, 0x89, 0x44, 0x24, 0x04, 0xd9, 0x6c, 0x24, 0x04,
    0xdb, 0x1c, 0x24, 0xd9, 0x6c, 0x24, 0x06, 0x8b, 0x04, 0x24, 0x83, 0xc4,
    0x08, 0xc3, 0x83, 0xec, 0x04, 0xdd, 0x44, 0x24, 0x08, 0xdb, 0x1c, 0x24,
    0x8b, 0x04, 0x24, 0x83, 0xc4, 0x04, 0xc3, 0xd9, 0xe8, 0xd8, 0xc1, 0xc3,
    0x83, 0x7c, 0x24, 0x04, 0x00, 0x74, 0x02, 0xd9, 0xe8, 0xc3, 0xd9, 0xe8,
    0xd9, 0xee, 0xc3, 0xd9, 0xe8, 0xe8, 0x4b, 0xff, 0xff, 0xff, 0xde, 0xc1,
    0xc3, 0x0f, 0x6e, 0x44, 0x24, 0x04, 0x0f, 0x7e, 0xc0, 0xc3, 0xff, 0x15,
    0x04, 0x30, 0x40, 0x00, 0x83, 0x7c, 0x24, 0x04, 0x00, 0x74, 0x10, 0xe8,
    0x2d, 0xff, 0xff, 0xff, 0x83, 0x7c, 0x24, 0x08, 0x00, 0x75, 0x02, 0xd9,
    0xe0, 0xdd, 0xd8, 0x31, 0xc0, 0xc3, 0x83, 0x7c, 0x24, 0x04, 0x00, 0x74,
    0x03, 0xd9, 0xe8, 0xc3, 0xc3, 0x83, 0xec, 0x04, 0xd9, 0x3c, 0x24, 0x0f,
    0xb7, 0x04, 0x24, 0x83, 0xc4, 0x04, 0xc3, 0xdd, 0x44, 0x24, 0x04, 0xd9,
    0x6c, 0x24, 0x0c, 0xd9, 0xe0, 0xc3, 0x83, 0x7c, 0x24, 0x0c, 0x00, 0x74,
    0x0c, 0xdd, 0x44, 0x24, 0x04, 0x83, 0xec, 0x04, 0xdb, 0x1c, 0x24, 0x58,
    0xc3, 0x31, 0xc0, 0xc3,
};

constexpr va_t X87Add = 0x401000, X87Trap = 0x401009, X87Sin = 0x401019,
               X87One = 0x40102d, X87CallOne = 0x401030, X87Inferred = 0x401036,
               X87Across = 0x40103f, X87Less = 0x40104f,
               X87GreaterOrEqual = 0x401065, X87Greater = 0x401079,
               X87ToInt = 0x40108c, X87Round = 0x4010b6, X87Bad = 0x4010c7,
               X87Unequal = 0x4010cc, X87Two = 0x4010d6, X87CallFull = 0x4010db,
               X87MMX = 0x4010e5, X87Later = 0x4010ee, X87Leaves = 0x40110e,
               X87GetControl = 0x401119, X87SetControl = 0x401127,
               X87RoundLater = 0x401132;

std::string x87Text() {
  BinaryImage Image;
  Image.Arch = Arch::X86;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = X87Add;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(X87Code), std::end(X87Code));
  constexpr uint8_t Slots[8] = {};
  fasttest::mapBytes(Image, ".got", 0x403000,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Slots), std::end(Slots));
  fasttest::bindImport(Image, "sin", 0x403000);
  fasttest::bindImport(Image, "mystery", 0x403004);
  return fasttest::decompile(
      Image, {{X87Add, "x_add"},           {X87Trap, "x_trap"},
              {X87Sin, "x_sin"},           {X87One, "x_one"},
              {X87CallOne, "x_call_one"},  {X87Inferred, "x_inferred"},
              {X87Across, "x_across"},     {X87Less, "x_less"},
              {X87GreaterOrEqual, "x_ge"}, {X87Greater, "x_greater"},
              {X87ToInt, "x_toint"},       {X87Round, "x_round"},
              {X87Bad, "x_bad"},           {X87Unequal, "x_unequal"},
              {X87Two, "x_two"},           {X87CallFull, "x_callfull"},
              {X87MMX, "x_mmx"},           {X87Later, "x_later"},
              {X87Leaves, "x_leaves"},     {X87GetControl, "x_getcw"},
              {X87SetControl, "x_setcw"},  {X87RoundLater, "x_round2"}});
}

// x87's instructions are C's operations on long double, the format of its
// registers: a double loaded is widened to it, and a whole number loaded
// is its literal.
TEST(FastFloat, ReadsX87InstructionsAsCOperations) {
  const std::string Text = x87Text();
  expectHas(functionText(Text, "x_add"),
            {"return (long double)*(double *)&stack_4 + (long double)*(double "
             "*)&stack_c;"});
  expectHas(functionText(Text, "x_one"), {"return 1.0L;"});
}

// The lifter names x87's registers by where the top lies in the order it
// lifts the instructions; the text names them in the order control reaches
// them. The path that pushes 1.0 and traps is lifted first, and leaves the
// top one lower than where the other path starts.
TEST(FastFloat, NamesX87RegistersInTheOrderControlReachesThem) {
  expectHas(
      functionText(x87Text(), "x_trap"),
      {"st0 = (long double)*(double *)&stack_4;", "return st0;", "__ud2();"});
}

// A function returns the floating value the x87 stack holds where it
// leaves, which a call of one the catalog or its own reading says returns
// one there leaves on it, where nothing else of the function uses the
// stack.
TEST(FastFloat, ReturnsWhatACallLeavesOnTheX87Stack) {
  const std::string Text = x87Text();
  for (const char *Name : {"x_sin", "x_call_one"})
    expectHas(functionText(Text, Name),
              {"long double v1 = __float_result();", "return v1;"});
}

// Of a call nothing is known of, what follows on any path says whether it
// left a floating value on the x87 stack: an instruction there reads or
// pops more than the stack held where the call was made.
TEST(FastFloat, ReadsAResultACallLeavesOnTheX87StackFromWhatFollows) {
  const std::string Text = x87Text();
  expectHas(functionText(Text, "x_inferred"),
            {"long double v1 = __float_result();", "return v1 + v1;"});
  const std::string Across = functionText(Text, "x_across");
  expectHas(Across, {"return -st0;", "return st0;"});
  EXPECT_EQ(Across.find("__fwait"), std::string::npos) << Across;
  // A path that reaches another call ends there: what follows that call
  // reads the value it leaves, not one the first left.
  expectHas(functionText(Text, "x_later"), {"mystery();", "x_one();"});
}

// x87's comparisons, read through its status word as the flags SAHF makes
// of it or tested in it as a mask, or through FUCOMIP's flags, are C's
// comparisons of the doubles widened, which widening keeps.
TEST(FastFloat, ReadsX87ComparisonsAsComparisons) {
  const std::string Text = x87Text();
  expectHas(functionText(Text, "x_less"),
            {"return *(double *)&stack_4 < *(double *)&stack_c;"});
  expectHas(functionText(Text, "x_ge"),
            {"return *(double *)&stack_c <= *(double *)&stack_4;"});
  expectHas(functionText(Text, "x_greater"),
            {"return *(double *)&stack_c < *(double *)&stack_4;"});
}

// FISTP rounds as the control word says: to the nearest even integer as
// C's environment has it, toward zero where the function sets the rounding
// field's bits first, as GCC's OR of the control word's high byte does.
TEST(FastFloat, ReadsX87ConversionsByTheRoundingTheyUse) {
  const std::string Text = x87Text();
  const std::string ToInt = functionText(Text, "x_toint");
  expectHas(ToInt, {"local_8 = __indefinite_int32((long double)v1);",
                    "__neverd_x87_write_control(local_2);"});
  EXPECT_EQ(ToInt.find("roundeven"), std::string::npos) << ToInt;
  // C's control word holds where the function starts and until it writes
  // the control word: past a branch too.
  for (const char *Name : {"x_round", "x_round2"})
    expectHas(functionText(Text, Name),
              {"local_4 = __indefinite_int32(__builtin_roundevenl("
               "(long double)*(double *)&stack_4));",
               "return local_4;"});
  // A control word the function reads for itself is the one it runs with,
  // which nothing says is C's.
  expectHas(functionText(Text, "x_getcw"),
            {"uint16_t v1 = __neverd_x87_read_control();", "return v1;"});
  // One that sets the control word may unmask an exception, which a wait
  // then raises: the wait stays.
  expectHas(functionText(Text, "x_setcw"),
            {"__neverd_x87_write_control(stack_c);", "__fwait();"});
}

// Where the x87 stack holds no value a register is read for, holds values
// a call is made with, more than one value or different counts where the
// function leaves, or different counts where paths meet, the function is
// left out for it; so is one that
// uses the MMX registers, which name x87's registers by themselves. A
// 64-bit function that returns a long double, on that stack, is left out
// too: its text returns what the convention returns a double in.
TEST(FastFloat, LeavesOutX87CodeTheStackDoesNotAgreeWith) {
  const std::string Text = x87Text();
  for (const char *Reason :
       {"// x_bad at 0x4010C7 is left out: it reads the x87 register stack "
        "where it holds only 1 value, at 0x4010C9",
        "// x_unequal at 0x4010CC is left out: the x87 stack holds 0 and 1 "
        "values where paths meet at 0x4010D5",
        "// x_two at 0x4010D6 is left out: it leaves with the x87 stack "
        "holding 2 values",
        "// x_callfull at 0x4010DB is left out: the x87 stack holds 1 value "
        "at the call at 0x4010DD",
        "// x_mmx at 0x4010E5 is left out: it uses the MMX registers, which "
        "are x87's, at 0x4010E5",
        "// x_leaves at 0x40110E is left out: it leaves with the x87 stack "
        "holding 0 values at 0x401118 and 1 elsewhere"})
    EXPECT_NE(Text.find(Reason), std::string::npos) << Reason << "\n" << Text;
  const std::string Wide = x86Text();
  EXPECT_NE(Wide.find("// f_long at 0x401090 is left out: it returns a value "
                      "on the x87 register stack, which the text does not "
                      "write"),
            std::string::npos)
      << Wide;
}

TEST(FastFloat, AnInputBitsTestDoesNotReturnTheOldIntegerCopy) {
  // adjust reads the sign from the original bits, then returns either the
  // incoming double or twice it. Only the latter changes a result register.
  // as_bits returns just the bits. integer updates that copy on one path.
  // consume computes a double for a store, not as a returned value.
  constexpr uint8_t Bytes[] = {
      0x66, 0x48, 0x0f, 0x7e, 0xc0, // movq %xmm0, %rax
      0x48, 0x85, 0xc0,             // testq %rax, %rax
      0x78, 0x04,                   // js done
      0xf2, 0x0f, 0x58, 0xc0,       // addsd %xmm0, %xmm0
      0xc3,                         // done: ret
      0x66, 0x48, 0x0f, 0x7e, 0xc0, // as_bits: movq %xmm0, %rax
      0xc3,                         // ret
      0x66, 0x48, 0x0f, 0x7e, 0xc0, // integer: movq %xmm0, %rax
      0x48, 0x85, 0xc0,             // testq %rax, %rax
      0x78, 0x09,                   // js keep
      0xf2, 0x0f, 0x58, 0xc0,       // addsd %xmm0, %xmm0
      0x66, 0x48, 0x0f, 0x7e, 0xc0, // movq %xmm0, %rax
      0xc3,                         // keep: ret
      0x66, 0x48, 0x0f, 0x7e, 0xc0, // consume: movq %xmm0, %rax
      0xf2, 0x0f, 0x58, 0xc0,       // addsd %xmm0, %xmm0
      0xf2, 0x0f, 0x11, 0x07,       // movsd %xmm0, (%rdi)
      0xc3,                         // ret
  };
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", Image.Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Bytes), std::end(Bytes));
  const auto Text = fasttest::decompile(Image, {{Image.Entry, "adjust"},
                                                {Image.Entry + 15, "as_bits"},
                                                {Image.Entry + 21, "integer"},
                                                {Image.Entry + 41, "consume"}});
  const auto Adjust = functionText(Text, "adjust");
  EXPECT_NE(Adjust.find("xmm0_0"), std::string::npos) << Text;
  EXPECT_NE(Adjust.find(" + "), std::string::npos) << Text;
  EXPECT_EQ(Adjust.find("return rax;"), std::string::npos) << Text;
  for (const auto *Name : {"as_bits", "integer", "consume"})
    EXPECT_TRUE(functionText(Text, Name).starts_with("uint64_t ")) << Text;
}

TEST(FastFloat, AComparisonLimitIsNotTheFloatingResult) {
  // A leaf compares a floating input's bits to a bound held in the
  // integer result register. It may leave the argument in place. A test
  // of an integer argument, or another integer result, is not this case.
  constexpr uint8_t Bytes[] = {
      0x66, 0x48, 0x0f, 0x7e, 0xc1, // movq %xmm0, %rcx
      0xb8, 0x25, 0x00, 0x00, 0x00, // movl $37, %eax
      0x48, 0x39, 0xc1,             // cmpq %rax, %rcx
      0x77, 0x04,                   // ja done
      0xf2, 0x0f, 0x58, 0xc0,       // addsd %xmm0, %xmm0
      0xc3,                         // done: ret
      0xb8, 0x25, 0x00, 0x00, 0x00, // movl $37, %eax
      0x48, 0x39, 0xc7,             // cmpq %rax, %rdi
      0x77, 0x04,                   // ja done
      0xf2, 0x0f, 0x58, 0xc0,       // addsd %xmm0, %xmm0
      0xc3,                         // done: ret
      0x66, 0x48, 0x0f, 0x7e, 0xc1, // movq %xmm0, %rcx
      0xb8, 0x25, 0x00, 0x00, 0x00, // movl $37, %eax
      0x48, 0x39, 0xc1,             // cmpq %rax, %rcx
      0x77, 0x09,                   // ja done
      0xf2, 0x0f, 0x58, 0xc0,       // addsd %xmm0, %xmm0
      0xb8, 0x02, 0x00, 0x00, 0x00, // movl $2, %eax
      0xc3,                         // done: ret
  };
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", Image.Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Bytes), std::end(Bytes));
  const auto Text =
      fasttest::decompile(Image, {{Image.Entry, "limit"},
                                  {Image.Entry + 20, "integer_test"},
                                  {Image.Entry + 35, "integer_result"}});
  const auto Limit = functionText(Text, "limit");
  EXPECT_NE(Limit.find("xmm0_0"), std::string::npos) << Text;
  EXPECT_NE(Limit.find(" + "), std::string::npos) << Text;
  EXPECT_NE(Limit.find("return "), std::string::npos) << Text;
  EXPECT_EQ(Limit.find("return 0x25;"), std::string::npos) << Text;
  EXPECT_TRUE(functionText(Text, "integer_test").starts_with("void ")) << Text;
  const auto Integer = functionText(Text, "integer_result");
  EXPECT_TRUE(Integer.starts_with("uint32_t ")) << Text;
  EXPECT_NE(Integer.find("return 2;"), std::string::npos) << Text;
}

std::string x64ResultText(const auto &Bytes) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", Image.Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Bytes), std::end(Bytes));
  return functionText(fasttest::decompile(Image, {{Image.Entry, "value"}}),
                      "value");
}

TEST(FastFloat, AConvertedTemporaryIsNotTheResultAtASharedExit) {
  // The small-input path leaves the argument in place. The other arm
  // adds a converted integer to it. A read of EAX alone does not prove
  // it was the input of the conversion: both versions also copy it to ECX.
  auto Text = [](uint8_t Source) {
    const uint8_t Bytes[] = {
        0x66, 0x48, 0x0f, 0x7e,   0xc0, // movq %xmm0, %rax
        0x48, 0x85, 0xc0,               // testq %rax, %rax
        0x78, 0x16,                     // js negative
        0x48, 0x83, 0xf8, 0x07,         // cmpq $7, %rax
        0x72, 0x0f,                     // jb done
        0x89, 0xf8,                     // movl %edi, %eax
        0xc1, 0xe8, 0x03,               // shrl $3, %eax
        0x89, 0xc1,                     // movl %eax, %ecx
        0xf2, 0x0f, 0x2a, Source,       // cvtsi2sd %eax or %edi, %xmm1
        0xf2, 0x0f, 0x58, 0xc1,         // addsd %xmm1, %xmm0
        0xc3,                           // done: ret
        0xf2, 0x0f, 0x58, 0xc0,         // negative: addsd %xmm0, %xmm0
        0xc3,                           // ret
    };
    return x64ResultText(Bytes);
  };
  const auto Scale = Text(0xc8);
  EXPECT_TRUE(Scale.starts_with("double ")) << Scale;
  expectHas(Scale,
            {"return xmm0_0;", "return xmm0_0 + (double)(int32_t)(rdi >> 3);"});
  const auto Quotient = Text(0xcf);
  EXPECT_TRUE(Quotient.starts_with("uint64_t ")) << Quotient;
  expectHas(Quotient, {"return rdi >> 3;"});
}

TEST(FastFloat, FollowsTheComparedExponentAndThePackedOperand) {
  // All three versions copy both shifts of RAX to another register.
  // Only the actual comparison and the value merged into the addend
  // distinguish the floating return from an integer result.
  auto Text = [](uint8_t Compare, uint8_t Merge) {
    const uint8_t Bytes[] = {
        0x66, 0x48,    0x0f,  0x7e, 0xc0,       // movq %xmm0, %rax
        0x48, 0x85,    0xc0,                    // testq %rax, %rax
        0x78, 0x2b,                             // js negative
        0x48, 0x83,    0xf8,  0x07,             // cmpq $7, %rax
        0x72, 0x24,                             // jb pass
        0x48, 0xc1,    0xe8,  0x34,             // shrq $52, %rax
        0x89, 0xc2,                             // movl %eax, %edx
        0x81, Compare, 0xfe,  0x07, 0x00, 0x00, // cmpl $2046, %eax or %edi
        0x77, 0x16,                             // ja pass
        0x89, 0xc1,                             // movl %eax, %ecx
        0x48, 0xc1,    0xe0,  0x20,             // shlq $32, %rax
        0x48, 0x89,    0xc2,                    // movq %rax, %rdx
        0x48, 0x09,    Merge,                   // orq %rax or %rdi, %rcx
        0x66, 0x48,    0x0f,  0x6e, 0xc9,       // movq %rcx, %xmm1
        0xf2, 0x0f,    0x58,  0xc1,             // addsd %xmm1, %xmm0
        0xc3,                                   // ret
        0xc3,                                   // pass: ret
        0xf2, 0x0f,    0x58,  0xc0,             // negative: addsd %xmm0, %xmm0
        0xc3,                                   // ret
    };
    return x64ResultText(Bytes);
  };
  const auto Forward = Text(0xf8, 0xc1);
  EXPECT_TRUE(Forward.starts_with("double ")) << Forward;
  expectHas(Forward, {"return xmm0_0;", "return xmm0_0 + "});
  for (const auto &Integer : {Text(0xff, 0xc1), Text(0xf8, 0xf9)}) {
    EXPECT_TRUE(Integer.starts_with("uint64_t ")) << Integer;
    expectHas(Integer, {"return rax;"});
  }
}

TEST(FastFloat, ABranchByteAndARoundingMaskCanShareTheIntegerCell) {
  // One path saves the condition in AL and a later branch tests it.
  // Another rounds a floating operand by clearing its low byte via RAX.
  // Saving a different flag in AL is not evidence of that same condition.
  auto Text = [](uint8_t Set) {
    const uint8_t Bytes[] = {
        0x66, 0x48, 0x0f, 0x7e, 0xc0,       // movq %xmm0, %rax
        0x48, 0x83, 0xf8, 0x07,             // cmpq $7, %rax
        0x72, 0x0c,                         // jb select
        0x48, 0x85, 0xc0,                   // testq %rax, %rax
        0x0f, Set,  0xc0,                   // setns or sete %al
        0x79, 0x04,                         // jns select
        0xf2, 0x0f, 0x58, 0xc9,             // addsd %xmm1, %xmm1
        0x85, 0xff,                         // select: testl %edi, %edi
        0x74, 0x19,                         // je finish
        0xa8, 0x01,                         // testb $1, %al
        0x75, 0x15,                         // jne finish
        0x66, 0x48, 0x0f, 0x7e, 0xc0,       // movq %xmm0, %rax
        0x48, 0x25, 0x00, 0xff, 0xff, 0xff, // andq $-256, %rax
        0x66, 0x48, 0x0f, 0x6e, 0xd0,       // movq %rax, %xmm2
        0xf2, 0x0f, 0x58, 0xc2,             // addsd %xmm2, %xmm0
        0xc3,                               // ret
        0x66, 0x0f, 0x28, 0xc1,             // finish: movapd %xmm1, %xmm0
        0xc3,                               // ret
    };
    return x64ResultText(Bytes);
  };
  const auto Adjust = Text(0x99);
  EXPECT_TRUE(Adjust.starts_with("double ")) << Adjust;
  expectHas(Adjust, {"return xmm1_0;", "xmm0_0 & 0xffffffffffffff00"});
  // The byte on one path and a number's eight on the other: as bits, both.
  const auto Tag = Text(0x94);
  EXPECT_TRUE(Tag.starts_with("uint64_t ")) << Tag;
  expectHas(Tag, {"return rax;", "return __builtin_bit_cast(uint64_t, "});
}

TEST(FastFloat, FollowsTheScalarAcrossRangeAndSignTests) {
  // EAX holds the magnitude, then either the biased range or the
  // original bits for a sign test. The bare return joins an unchanged
  // input with its square. Both arms also copy EAX to ESI, so a read
  // since the last write alone cannot justify ignoring that write: only
  // a comparison of what it wrote can, whatever the mask.
  auto Text = [](uint8_t Range, uint8_t Sign, uint8_t Mask,
                 SegmentFlags Flags) {
    const uint8_t Bytes[] = {
        0x66, 0x0f,  0x6f, 0x0d, 0xf8, 0x0f, 0, 0, // movdqa mask(%rip), %xmm1
        0x66, 0x0f,  0xdb, 0xc8,                   // pand %xmm0, %xmm1
        0x66, 0x0f,  0x7e, 0xc8,                   // movd %xmm1, %eax
        0x3d, 0,     0,    0x80, 0x3f,             // cmpl $0x3f800000, %eax
        0x72, 0x05,                                // jb inner
        0xf3, 0x0f,  0x58, 0xc0,                   // addss %xmm0, %xmm0
        0xc3,                                      // ret
        0x3d, 0xff,  0xff, 0xff, 0x3e,       // inner: cmpl $0x3effffff, %eax
        0x77, 0x14,                          // ja large
        0x05, 0,     0,    0x80, 0xff,       // addl $-0x800000, %eax
        0x89, 0xc6,                          // movl %eax, %esi
        0x81, Range, 0,    0,    0,    0x39, // cmpl $0x39000000, %eax or %edi
        0x72, 0x13,                          // jb done
        0xf3, 0x0f,  0x59, 0xc0,             // mulss %xmm0, %xmm0
        0xc3,                                // ret
        0x66, 0x0f,  0x7e, 0xc0,             // large: movd %xmm0, %eax
        0x89, 0xc6,                          // movl %eax, %esi
        0xf3, 0x0f,  0x59, 0xc0,             // mulss %xmm0, %xmm0
        0x85, Sign,                          // testl %eax,%eax or %edi,%edi
        0x78, 0x01,                          // js negative
        0xc3,                                // done: ret
        0xf3, 0x0f,  0x58, 0xc0,             // negative: addss %xmm0, %xmm0
        0xc3,                                // ret
    };
    const uint8_t Data[16] = {0xff, 0xff, 0xff, Mask};
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Bits = Bitness::Bits64;
    Image.Format = BinaryFormat::ELF;
    Image.Base = 0x400000;
    Image.Entry = 0x401000;
    fasttest::mapBytes(Image, ".text", Image.Entry,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       std::begin(Bytes), std::end(Bytes));
    fasttest::mapBytes(Image, ".rodata", 0x402000, Flags, std::begin(Data),
                       std::end(Data));
    return functionText(fasttest::decompile(Image, {{Image.Entry, "value"}}),
                        "value");
  };
  const auto Read = SegmentFlags::Readable;
  const auto Scalar = Text(0xf8, 0xc0, 0x7f, Read);
  expectHas(Scalar, {"return xmm0_0;"});
  EXPECT_EQ(Scalar.find("return rax;"), std::string::npos) << Scalar;
  expectHas(Text(0xff, 0xc0, 0x7f, Read), {"return rax;"});
  expectHas(Text(0xf8, 0xff, 0x7f, Read), {"return rax;"});
  expectHas(Text(0xf8, 0xc0, 0x3f, Read), {"return xmm0_0;"});
  expectHas(Text(0xf8, 0xc0, 0x7f, Read | SegmentFlags::Writable),
            {"return xmm0_0;"});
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
  // x86 gives the least integer for a value out of range or a NaN.
  expectHas(functionText(Text, "f_trunc"),
            {"return __indefinite_int64(xmm0_0);"});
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
            {"_mm_getcsr(&local_4);",
             "__neverd_x86_fp_add_state(xmm0_0, xmm1_0, v1)"});
}

TEST(FastFloat, SingleBodyUsesFloatingEnvironmentCallsOutsideTheSelection) {
  // push rax; addsd xmm0, xmm1; movsd [rsp], xmm0; call observe;
  // movsd xmm0, [rsp]; pop rax; ret; observe: ret
  constexpr uint8_t Code[] = {0x50, 0xF2, 0x0F, 0x58, 0xC1, 0xF2, 0x0F, 0x11,
                              0x04, 0x24, 0xE8, 7,    0,    0,    0,    0xF2,
                              0x0F, 0x10, 0x04, 0x24, 0x58, 0xC3, 0xC3};
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = X86Add;
  fasttest::mapBytes(Image, ".text", X86Add,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  for (const auto &[Name, Observes] :
       {std::pair{"fegetround@@GLIBC_2.2.5", true},
        {"fpgetround", true},
        {"_statusfp", true},
        {"fegetround_extra", false},
        {"other", false}}) {
    const fast::FastViewReader Reader(Image,
                                      {{X86Add, "sum"}, {X86Add + 22, Name}});
    for (unsigned I = 0; I != 2; ++I) {
      fast::FastDecompileOutput Local;
      auto LocalError = Reader.readLocal(X86Add, Local);
      ASSERT_FALSE(bool(LocalError)) << llvm::toString(std::move(LocalError));
      ASSERT_EQ(Local.Functions.size(), 1u);
      const auto &Text = Local.Functions.front().Text;
      EXPECT_EQ(Text.find("__neverd_x86_fp_add_state") != std::string::npos,
                Observes)
          << Name << "\n"
          << Text;
      EXPECT_EQ(Text.find("xmm0_0 + xmm1_0") != std::string::npos, !Observes)
          << Name << "\n"
          << Text;
    }
  }
}

TEST(FastFloat, ReadsRISCVFloatingInstructionsAsCOperations) {
  const std::string Text = riscvText();
  expectHas(functionText(Text, "f_add"),
            {"f_add(double fa0_0, double fa1_0)", "return fa0_0 + fa1_0;"});
  expectHas(functionText(Text, "f_less"), {"return fa0_0 < fa1_0;"});
  // fnmsub is -(a*b)+c, rounded once.
  expectHas(functionText(Text, "f_fused"),
            {"return __builtin_fma(-fa0_0, fa1_0, fa2_0);"});
  // A conversion that rounds toward zero, which saturates and gives the
  // greatest integer for a NaN.
  expectHas(functionText(Text, "f_trunc"),
            {"return __builtin_isnan(fa0_0) ? 0x7fffffff : "
             "__saturate_int32(fa0_0);"});
  for (const char *Name : {"f_add", "f_less", "f_fused", "f_trunc"}) {
    const std::string Function = functionText(Text, Name);
    EXPECT_EQ(Function.find("__neverd_riscv_floating"), std::string::npos)
        << Function;
  }
}

// GCC's floor of a double: rounded down to an integer and back where it
// may have a fraction, the sign kept for a negative number made zero. The
// test before it says the double is a number below 2^52, whose integer a
// double holds: both conversions are C's. Without the test the integer is
// the greatest one for a NaN or a value beyond its range, which a double
// does not hold and which rounding down converts to another number than C's
// conversion does: the conversion back then stays as the lifter wrote it.
TEST(FastFloat, ReadsRISCVFloorAsTheFunctionsItIsMadeOf) {
  const std::string Text = riscvText();
  const std::string Function = functionText(Text, "f_floor");
  expectHas(Function, {"if (__builtin_fabs(fa0_0) < ",
                       "fa0_0 = __builtin_copysign((double)__saturate_int64("
                       "__builtin_floor(fa0_0)), fa0_0);"});
  EXPECT_EQ(Function.find("__neverd_riscv_floating"), std::string::npos)
      << Function;
  EXPECT_EQ(Function.find("isnan"), std::string::npos) << Function;
}

// Where nothing bounds the double, or what bounds it may not hold on every
// way to the conversion, the integer is the greatest one for a NaN; and a
// format holds the integer only where its precision, or the double's
// format and the integer's range together, say it does. Rounding down
// otherwise converts some integers to another number than C does.
// With registers of four bytes a comparison of doubles gives an integer of
// four bytes, read as C's comparison as one of floats is. The
// classification has no C operation and stays as the lifter wrote it.
TEST(FastFloat, ReadsRISCVComparisonsOfDoublesWithRegistersOfFourBytes) {
  const std::string Text = riscv32Text();
  expectHas(functionText(Text, "f_less"), {"return fa0_0 < fa1_0;"});
  expectHas(functionText(Text, "f_equal"), {"return fa0_0 == fa1_0;"});
  expectHas(functionText(Text, "f_atmost"), {"return fa0_0 <= fa1_0;"});
  expectHas(functionText(Text, "f_class"), {"__neverd_riscv_floating(0xe8, "});
  expectHas(functionText(Text, "f_single"), {" : 0x7fc00000) < "});
}

TEST(FastFloat, ReadsARISCVConversionAsCOnlyWhereATestBoundsIt) {
  const std::string Text = riscvBoundText();
  const char *const Unbounded[] = {"f_unguarded", "f_outside", "f_other",
                                   "f_moved",     "f_joined",  "f_rejoined",
                                   "f_called"};
  for (const char *Name : Unbounded) {
    const std::string Function = functionText(Text, Name);
    expectHas(Function, {"__builtin_isnan(", " ? 0x7fffffffffffffff : ",
                         "__neverd_riscv_floating(0x15a, "});
  }
  // Bounded, but no float holds every integer below 2^52; nor every one of
  // eight bytes, which a double holds where the bound passes 2^63.
  for (const char *Name : {"f_narrow", "f_huge"}) {
    const std::string Function = functionText(Text, Name);
    EXPECT_EQ(Function.find("isnan"), std::string::npos) << Function;
    expectHas(Function, {"__saturate_int64(__builtin_floor(fa0_0))",
                         "__neverd_riscv_floating("});
  }
  expectHas(functionText(Text, "f_halved"),
            {"(float)__saturate_int64(__builtin_floor(fa0_0))"});
  expectHas(functionText(Text, "f_wide"),
            {"fa0_0 = (double)__saturate_int64(__builtin_floor(fa0_0));"});
  const std::string Single = functionText(Text, "f_single");
  expectHas(Single, {"(float)__saturate_int32(__builtin_floorf("
                     "__builtin_bit_cast(float, v1)))"});
  // A comparison that holds says the double is a number, and so does a
  // conjunction of them; a comparison that fails does not, for every
  // comparison with a NaN fails, nor a conjunction that fails or a
  // disjunction that holds.
  for (const char *Name : {"f_range", "f_atmost", "f_equal", "f_same"}) {
    const std::string Function = functionText(Text, Name);
    expectHas(Function, {"__saturate_int64(fa0_0)"});
    EXPECT_EQ(Function.find("isnan"), std::string::npos) << Function;
  }
  for (const char *Name : {"f_either", "f_notboth", "f_nanor"})
    expectHas(functionText(Text, Name),
              {"? 0x7fffffffffffffff : __saturate_int64(fa0_0)"});
  // A number below a bound only on one side may convert to the greatest
  // integer, which a double does not hold.
  const std::string Upto = functionText(Text, "f_upto");
  expectHas(Upto, {"__saturate_int64(__builtin_floor(fa0_0))",
                   "__neverd_riscv_floating(0x15a, "});
  EXPECT_EQ(Upto.find("isnan"), std::string::npos) << Upto;
  // Converted before the test, the integer may be the greatest one; the
  // test then says it is not, where it is converted back.
  const std::string Hoisted = functionText(Text, "f_hoisted");
  expectHas(Hoisted, {"__builtin_isnan(fa0_0) ? 0x7fffffffffffffff : "
                      "__saturate_int64(__builtin_floor(fa0_0))",
                      "(double)(int64_t)"});
  EXPECT_EQ(Hoisted.find("__neverd_riscv_floating"), std::string::npos)
      << Hoisted;
  for (const char *Name :
       {"f_halved", "f_wide", "f_single", "f_range", "f_result"}) {
    const std::string Function = functionText(Text, Name);
    EXPECT_EQ(Function.find("__neverd_riscv_floating"), std::string::npos)
        << Function;
    EXPECT_EQ(Function.find("isnan"), std::string::npos) << Function;
  }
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
            {"return !(-9.223372036854776e+18 <= fa0_0 && "
             "fa0_0 < 9.223372036854776e+18);"});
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
            {"pick(uint32_t x0, uint32_t x1, double x2)",
             "double v1 = x0 == 0 ? (double)(int32_t)x1 : x2;",
             "return v1 + v1;"});
}

// A choice of floating values stays one expression, also where the one its
// condition leaves is a number: the two statements an integer choice of a
// default is written as would declare it an integer.
//
//   zero_or: cmp w0, #0; fmov d1, xzr; fcsel d0, d0, d1, ne;
//            fadd d0, d0, d0; ret
TEST(FastFloat, AFloatingChoiceOfADefaultStaysOneExpression) {
  static constexpr uint8_t Code[] = {
      0x1f, 0x00, 0x00, 0x71, 0xe1, 0x03, 0x67, 0x9e, 0x00, 0x1c,
      0x61, 0x1e, 0x00, 0x28, 0x60, 0x1e, 0xc0, 0x03, 0x5f, 0xd6,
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
  const std::string Text = fasttest::decompile(Image, {{0x401000, "zero_or"}});
  expectHas(functionText(Text, "zero_or"),
            {"double v1 = x0 != 0 ? q0_0 : 0.0;", "return v1 + v1;"});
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
  EXPECT_FALSE(fasttest::namesFrameSlot(Wide)) << Wide;
  expectHas(functionText(Text, "other"), {"return 1.0;"});
}

// A function with a variable argument list keeps every floating argument
// register in its frame for `va_arg`, also where it takes only numbers from
// the list and so keeps no integer one. One that takes eight numbers by name
// uses them:
//
//   eight: addsd %xmm1, %xmm0; ... addsd %xmm7, %xmm0; ret
//   homes: movsd %xmm0, -0x8(%rsp); ... movsd %xmm7, -0x40(%rsp);
//          movsd -0x8(%rsp), %xmm0; addsd -0x38(%rsp), %xmm0; ret
//   sums:  sub $0xd8, %rsp; test %al, %al; je 1f;
//          movaps %xmm0, 0x50(%rsp); ... movaps %xmm7, 0xc0(%rsp);
//          1: lea 0xe0(%rsp), %rax; mov %rax, 0x10(%rsp);
//          lea 0x20(%rsp), %rax; mov %rax, 0x18(%rsp);
//          movl $0x30, 0xc(%rsp); lea 0x8(%rsp), %rsi; add $1, %edi;
//          call sink; add $0xd8, %rsp; ret
//   sink:  mov 0x8(%rsi), %rax; add %edi, %eax; ret
TEST(FastFloat, EightNumbersAreNoVariableArgumentList) {
  constexpr uint8_t Bytes[] = {
      0xf2, 0x0f, 0x58, 0xc1, 0xf2, 0x0f, 0x58, 0xc2, 0xf2, 0x0f, 0x58, 0xc3,
      0xf2, 0x0f, 0x58, 0xc4, 0xf2, 0x0f, 0x58, 0xc5, 0xf2, 0x0f, 0x58, 0xc6,
      0xf2, 0x0f, 0x58, 0xc7, 0xc3, 0xf2, 0x0f, 0x11, 0x44, 0x24, 0xf8, 0xf2,
      0x0f, 0x11, 0x4c, 0x24, 0xf0, 0xf2, 0x0f, 0x11, 0x54, 0x24, 0xe8, 0xf2,
      0x0f, 0x11, 0x5c, 0x24, 0xe0, 0xf2, 0x0f, 0x11, 0x64, 0x24, 0xd8, 0xf2,
      0x0f, 0x11, 0x6c, 0x24, 0xd0, 0xf2, 0x0f, 0x11, 0x74, 0x24, 0xc8, 0xf2,
      0x0f, 0x11, 0x7c, 0x24, 0xc0, 0xf2, 0x0f, 0x10, 0x44, 0x24, 0xf8, 0xf2,
      0x0f, 0x58, 0x44, 0x24, 0xc8, 0xc3, 0x48, 0x81, 0xec, 0xd8, 0x00, 0x00,
      0x00, 0x84, 0xc0, 0x74, 0x37, 0x0f, 0x29, 0x44, 0x24, 0x50, 0x0f, 0x29,
      0x4c, 0x24, 0x60, 0x0f, 0x29, 0x54, 0x24, 0x70, 0x0f, 0x29, 0x9c, 0x24,
      0x80, 0x00, 0x00, 0x00, 0x0f, 0x29, 0xa4, 0x24, 0x90, 0x00, 0x00, 0x00,
      0x0f, 0x29, 0xac, 0x24, 0xa0, 0x00, 0x00, 0x00, 0x0f, 0x29, 0xb4, 0x24,
      0xb0, 0x00, 0x00, 0x00, 0x0f, 0x29, 0xbc, 0x24, 0xc0, 0x00, 0x00, 0x00,
      0x48, 0x8d, 0x84, 0x24, 0xe0, 0x00, 0x00, 0x00, 0x48, 0x89, 0x44, 0x24,
      0x10, 0x48, 0x8d, 0x44, 0x24, 0x20, 0x48, 0x89, 0x44, 0x24, 0x18, 0xc7,
      0x44, 0x24, 0x0c, 0x30, 0x00, 0x00, 0x00, 0x48, 0x8d, 0x74, 0x24, 0x08,
      0x83, 0xc7, 0x01, 0xe8, 0x08, 0x00, 0x00, 0x00, 0x48, 0x81, 0xc4, 0xd8,
      0x00, 0x00, 0x00, 0xc3, 0x48, 0x8b, 0x46, 0x08, 0x01, 0xf8, 0xc3,
  };
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", Image.Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Bytes), std::end(Bytes));
  const std::string Text =
      fasttest::decompile(Image, {{Image.Entry, "eight"},
                                  {Image.Entry + 0x1d, "homes"},
                                  {Image.Entry + 0x5a, "sums"},
                                  {Image.Entry + 0xd0, "sink"}});
  const std::string Eight = functionText(Text, "eight");
  EXPECT_NE(Eight.find("double eight(double xmm0_0, "), std::string::npos)
      << Text;
  EXPECT_NE(Eight.find(", double xmm7_0)"), std::string::npos) << Text;
  const std::string Homes = functionText(Text, "homes");
  EXPECT_NE(Homes.find("double homes(double"), std::string::npos) << Text;
  EXPECT_EQ(Homes.find("..."), std::string::npos) << Text;
  EXPECT_NE(functionText(Text, "sums").find("sums(uint32_t rdi, ...)"),
            std::string::npos)
      << Text;
}

} // namespace

// LLVM intrinsic name → standard C name mapping.
// Included by intrinsics.cpp.
// The names are aligned in a column, which clang-format would undo.
// clang-format off

// The thread pointer (ARM's __aeabi_read_tp).
{"llvm.thread.pointer.p0",         "__builtin_thread_pointer"},

#include "X86/intrinsics_x86_llvm_cnames.inc"

// Generic LLVM intrinsics
{"llvm.ctpop.i8",                  "__builtin_popcount"},
{"llvm.ctpop.i16",                 "__builtin_popcount"},
{"llvm.ctpop.i32",                 "__builtin_popcount"},
{"llvm.ctpop.i64",                 "__builtin_popcountll"},
{"llvm.ctlz.i32",                  "__builtin_clz"},
{"llvm.ctlz.i64",                  "__builtin_clzll"},
{"llvm.cttz.i32",                  "__builtin_ctz"},
{"llvm.cttz.i64",                  "__builtin_ctzll"},
{"llvm.bswap.i16",                 "__builtin_bswap16"},
{"llvm.bswap.i32",                 "__builtin_bswap32"},
{"llvm.bswap.i64",                 "__builtin_bswap64"},
// Elementwise builtins preserve the operand width, need no C library header
// and keep square root independent of errno and multiply-add singly rounded.
{"llvm.fabs.f16",                  "__builtin_elementwise_abs"},
{"llvm.fabs.f32",                  "__builtin_elementwise_abs"},
{"llvm.fabs.f64",                  "__builtin_elementwise_abs"},
// x87 values reach C as long double; this clears only the sign bit, as FABS
// does.
{"llvm.fabs.f80",                  "__builtin_elementwise_abs"},
// The builtin takes the intrinsic's mask of classes: a test of a float's bits
// against zero becomes one.
{"llvm.is.fpclass.f16",            "__builtin_isfpclass"},
{"llvm.is.fpclass.f32",            "__builtin_isfpclass"},
{"llvm.is.fpclass.f64",            "__builtin_isfpclass"},
{"llvm.is.fpclass.f80",            "__builtin_isfpclass"},
{"llvm.sqrt.f16",                  "__builtin_elementwise_sqrt"},
{"llvm.sqrt.f32",                  "__builtin_elementwise_sqrt"},
{"llvm.sqrt.f64",                  "__builtin_elementwise_sqrt"},
{"llvm.ceil.f16",                  "__builtin_elementwise_ceil"},
{"llvm.ceil.f32",                  "__builtin_elementwise_ceil"},
{"llvm.ceil.f64",                  "__builtin_elementwise_ceil"},
{"llvm.floor.f16",                 "__builtin_elementwise_floor"},
{"llvm.floor.f32",                 "__builtin_elementwise_floor"},
{"llvm.floor.f64",                 "__builtin_elementwise_floor"},
{"llvm.round.f16",                 "__builtin_elementwise_round"},
{"llvm.round.f32",                 "__builtin_elementwise_round"},
{"llvm.round.f64",                 "__builtin_elementwise_round"},
{"llvm.trunc.f16",                 "__builtin_elementwise_trunc"},
{"llvm.trunc.f32",                 "__builtin_elementwise_trunc"},
{"llvm.trunc.f64",                 "__builtin_elementwise_trunc"},
{"llvm.rint.f16",                  "__builtin_elementwise_rint"},
{"llvm.rint.f32",                  "__builtin_elementwise_rint"},
{"llvm.rint.f64",                  "__builtin_elementwise_rint"},
{"llvm.nearbyint.f16",             "__builtin_elementwise_nearbyint"},
{"llvm.nearbyint.f32",             "__builtin_elementwise_nearbyint"},
{"llvm.nearbyint.f64",             "__builtin_elementwise_nearbyint"},
{"llvm.copysign.f16",              "__builtin_elementwise_copysign"},
{"llvm.copysign.f32",              "__builtin_elementwise_copysign"},
{"llvm.copysign.f64",              "__builtin_elementwise_copysign"},
{"llvm.fma.f16",                   "__builtin_elementwise_fma"},
{"llvm.fma.f32",                   "__builtin_elementwise_fma"},
{"llvm.fma.f64",                   "__builtin_elementwise_fma"},
// LLVM permits minnum/maxnum to refine to minimumnum/maximumnum. These
// number operations select the numeric operand for a single NaN and order
// -0 below +0 even on targets whose legacy minnum/maxnum ignore zero signs.
{"llvm.minnum.f16",                "__builtin_elementwise_minimumnum"},
{"llvm.minnum.f32",                "__builtin_elementwise_minimumnum"},
{"llvm.minnum.f64",                "__builtin_elementwise_minimumnum"},
{"llvm.maxnum.f16",                "__builtin_elementwise_maximumnum"},
{"llvm.maxnum.f32",                "__builtin_elementwise_maximumnum"},
{"llvm.maxnum.f64",                "__builtin_elementwise_maximumnum"},
{"llvm.minimum.f16",               "__builtin_elementwise_minimum"},
{"llvm.minimum.f32",               "__builtin_elementwise_minimum"},
{"llvm.minimum.f64",               "__builtin_elementwise_minimum"},
{"llvm.maximum.f16",               "__builtin_elementwise_maximum"},
{"llvm.maximum.f32",               "__builtin_elementwise_maximum"},
{"llvm.maximum.f64",               "__builtin_elementwise_maximum"},
// ACLE count intrinsics take the architectural pattern as their immediate.
{"llvm.aarch64.sve.cntb",           "svcntb_pat"},
{"llvm.aarch64.sve.cnth",           "svcnth_pat"},
{"llvm.aarch64.sve.cntw",           "svcntw_pat"},
{"llvm.aarch64.sve.cntd",           "svcntd_pat"},
{"llvm.aarch64.sme.cntsd",          "svcntsd"},

// FJCVTZS, the JavaScript conversion of a double to a 32-bit integer.
{"llvm.aarch64.fjcvtzs",           "__builtin_arm_jcvt"},
// A CRC step is the compiler's builtin on either ARM, which takes the data
// as the instruction does and needs the target feature alone, no header.
{"llvm.arm.crc32b",                "__builtin_arm_crc32b"},
{"llvm.arm.crc32h",                "__builtin_arm_crc32h"},
{"llvm.arm.crc32w",                "__builtin_arm_crc32w"},
{"llvm.arm.crc32cb",               "__builtin_arm_crc32cb"},
{"llvm.arm.crc32ch",               "__builtin_arm_crc32ch"},
{"llvm.arm.crc32cw",               "__builtin_arm_crc32cw"},
{"llvm.aarch64.crc32b",            "__builtin_arm_crc32b"},
{"llvm.aarch64.crc32h",            "__builtin_arm_crc32h"},
{"llvm.aarch64.crc32w",            "__builtin_arm_crc32w"},
{"llvm.aarch64.crc32x",            "__builtin_arm_crc32d"},
{"llvm.aarch64.crc32cb",           "__builtin_arm_crc32cb"},
{"llvm.aarch64.crc32ch",           "__builtin_arm_crc32ch"},
{"llvm.aarch64.crc32cw",           "__builtin_arm_crc32cw"},
{"llvm.aarch64.crc32cx",           "__builtin_arm_crc32cd"},
// SHA-1's fixed rotation of one word, as arm_neon.h names it.
{"llvm.arm.neon.sha1h",            "vsha1h_u32"},
{"llvm.aarch64.crypto.sha1h",      "vsha1h_u32"},
// Scalar forms of AArch64's extended multiply, reciprocal exponent and
// round-to-odd narrowing, as arm_neon.h and arm_fp16.h name them.
{"llvm.aarch64.neon.fmulx.f16",    "vmulxh_f16"},
{"llvm.aarch64.neon.fmulx.f32",    "vmulxs_f32"},
{"llvm.aarch64.neon.fmulx.f64",    "vmulxd_f64"},
{"llvm.aarch64.neon.frecpx.f16",   "vrecpxh_f16"},
{"llvm.aarch64.neon.frecpx.f32",   "vrecpxs_f32"},
{"llvm.aarch64.neon.frecpx.f64",   "vrecpxd_f64"},
{"llvm.aarch64.sisd.fcvtxn",       "vcvtxd_f32_f64"},
{"llvm.bitreverse.i8",             "__rbit"},
{"llvm.bitreverse.i16",            "__rbit"},
{"llvm.bitreverse.i32",            "__rbit"},
{"llvm.bitreverse.i64",            "__rbitll"},
{"llvm.readcyclecounter",          "__rdtsc"},
{"llvm.debugtrap",                 "__debugbreak"},
{"llvm.trap",                      "__builtin_trap"},

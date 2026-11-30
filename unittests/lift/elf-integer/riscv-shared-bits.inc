//===- riscv-shared-bits.inc - Zbb and Zbkb ELF fixture -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The same encodings are legal with either Zbb or Zbkb.
//===----------------------------------------------------------------------===//

// clang-format off
 save andn,a1,a2
 save orn,a1,a2
 save xnor,a1,a2
 save rol,a1,a2
 save ror,a1,a2
 save rori,a1,__riscv_xlen-1
 save rev8,a1
#if __riscv_xlen == 64
 save rolw,a1,a2
 save rorw,a1,a2
 save roriw,a1,31
#endif
    // clang-format on

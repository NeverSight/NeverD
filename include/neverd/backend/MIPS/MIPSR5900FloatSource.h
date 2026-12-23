//===- MIPSR5900FloatSource.h - Native R5900 floating point -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Runs one of the R5900's floating-point instructions on the processor's
/// own unit, for C and LLVM output, as the instruction itself rather than an
/// IEEE 754 operation it does not perform. Each input goes from memory into
/// $f2, $f4 or $f6, in the order the form reads fs, ft and the accumulator;
/// an accumulator it reads is put in place with SUBA.S of that value and
/// zero, which is exact; the instruction runs with fd $f0, fs $f2 and ft $f4;
/// an accumulator it writes is read back into $f0 with MSUB.S of zeros,
/// exact too; and $f0 goes to memory, or for a comparison FCSR to the
/// result, whose bit 23 is its condition. The words are written out, so no
/// assembler needs to know the instructions.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_MIPS_MIPSR5900FLOATSOURCE_H
#define NEVERD_BACKEND_MIPS_MIPSR5900FLOATSOURCE_H

#include "neverd/backend/MIPS/MIPSFPAssembly.h"
#include "neverd/ir/intrinsics/MIPS/MIPSR5900.h"

#include <string>

namespace neverd::mips {

inline FPNativeAssembly r5900FloatAssembly(const R5900FloatForm &F) {
  // SUBA.S $f6, $f8 and MSUB.S $f0, $f8, $f8.
  constexpr uint32_t LoadAccumulator = 0x46083019, ReadAccumulator = 0x4608401d;
  FPNativeAssembly A;
  A.Read = F.WritesCondition;
  const unsigned Output = A.Read ? 0 : 1;
  A.Pointers = Output + F.arity();
  // $f0, $f2, $f4, $f6 and $f8.
  A.FPRegisters = 5;
  A.Text = ".set push\n.set hardfloat\n";
  unsigned Operand = 1;
  const auto Load = [&](unsigned Register) {
    A.Text += "lwc1 $f" + std::to_string(Register) + ",0(%" +
              std::to_string(Operand++) + ")\n";
  };
  if (F.ReadsFS)
    Load(2);
  if (F.ReadsFT)
    Load(4);
  if (F.ReadsAccumulator)
    Load(6);
  if (F.ReadsAccumulator || F.WritesAccumulator)
    A.Text += "mtc1 $0,$f8\n";
  if (F.ReadsAccumulator)
    A.Text += ".word " + std::to_string(LoadAccumulator) + "\n";
  A.Text += ".word " + std::to_string(F.word(0, 2, 4));
  if (F.WritesAccumulator)
    A.Text += "\n.word " + std::to_string(ReadAccumulator);
  A.Text += A.Read ? "\ncfc1 %0,$31" : "\nswc1 $f0,0(%0)";
  A.Text += "\n.set pop";
  A.Constraints = A.Read ? "=r" : "r";
  for (unsigned I = 0; I < F.arity(); ++I)
    A.Constraints += ",r";
  A.Constraints += ",~{memory}";
  for (unsigned I = 0; I < A.FPRegisters; ++I)
    A.Constraints += ",~{$f" + std::to_string(2 * I) + "}";
  return A;
}

} // namespace neverd::mips

#endif // NEVERD_BACKEND_MIPS_MIPSR5900FLOATSOURCE_H

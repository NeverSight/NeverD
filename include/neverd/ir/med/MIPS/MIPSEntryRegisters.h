//===- MIPSEntryRegisters.h - Native MIPS argument reads -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Register inputs of MIPS callees without a complete source signature.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_MIPS_MIPSENTRYREGISTERS_H
#define NEVERD_IR_MED_MIPS_MIPSENTRYREGISTERS_H

namespace neverd {

struct BinaryImage;
struct CalleeEntryRegisters;
struct LowFunc;

/// Follow the original n32 or n64 argument registers until a full write,
/// preserving the distinction between an unobserved and an unknown input.
CalleeEntryRegisters mipsCalleeEntryRegisters(const BinaryImage &Image,
                                              const LowFunc &Low);

} // namespace neverd

#endif // NEVERD_IR_MED_MIPS_MIPSENTRYREGISTERS_H

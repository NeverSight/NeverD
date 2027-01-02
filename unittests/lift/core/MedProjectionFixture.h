//===- MedProjectionFixture.h - Scalar byte projections -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file A copy of a concatenation must retain its original halves even
/// when the same temporary is subsequently written with the halves reversed.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_UNITTESTS_LIFT_CORE_MEDPROJECTIONFIXTURE_H
#define NEVERD_UNITTESTS_LIFT_CORE_MEDPROJECTIONFIXTURE_H

#include "neverd/Common.h"
#include "neverd/ir/NdOps.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/LowIR.h"

#include <cstdint>
#include <initializer_list>

namespace neverd::projection_test {

struct Slice {
  Arch Architecture;
  uint16_t HighBytes;
  uint16_t LowBytes;
  uint16_t Offset;
  uint16_t Width;
  bool Redefine;

  LowFunc low() const {
    const auto &TRI = getTargetRegInfo(Architecture);
    const auto Args = TRI.integerArgumentLayout(BinaryFormat::ELF).Registers;
    LowFunc Low;
    Low.Entry = 0x1000;
    Low.Name = "project_concat";
    auto &Block = Low.Blocks.emplace_back();
    Block.Id = 0;
    Block.StartAddr = Low.Entry;
    Block.EndAddr = Low.Entry + 4;
    auto Add = [&](NdOp Code, NdVar Output,
                   std::initializer_list<NdVar> Inputs) {
      auto &Op = Block.Ops.emplace_back();
      Op.Addr = Low.Entry;
      Op.Opcode = Code;
      Op.Output = Output;
      for (const auto &Input : Inputs)
        Op.addInput(Input);
    };
    const auto High = NdVar::tmp(0, HighBytes);
    const auto LowPart = NdVar::tmp(1, LowBytes);
    const auto Joined = NdVar::tmp(2, HighBytes + LowBytes);
    const auto Copied = NdVar::tmp(3, Joined.Size);
    Add(NdOp::SUBBYTES, High, {NdVar::reg(Args[0], 8), NdVar::cst(0, 4)});
    Add(NdOp::SUBBYTES, LowPart, {NdVar::reg(Args[1], 8), NdVar::cst(0, 4)});
    Add(NdOp::CONCAT, Joined, {High, LowPart});
    Add(NdOp::COPY, Copied, {Joined});
    if (Redefine)
      Add(NdOp::CONCAT, Joined, {LowPart, High});
    const auto Projected = NdVar::tmp(4, Width);
    Add(NdOp::SUBBYTES, Projected, {Copied, NdVar::cst(Offset, 4)});
    Add(NdOp::INT_ZEXT, NdVar::reg(TRI.IntReturnReg, 8), {Projected});
    Add(NdOp::RETURN, {}, {NdVar::reg(TRI.IntReturnReg, 8)});
    return Low;
  }
};

inline void forEachWordSlice(auto Check) {
  for (auto A : {Arch::X64, Arch::AArch64, Arch::MIPS64})
    for (uint16_t Offset : {0, 2, 4, 6})
      for (uint16_t Width : {2, 4})
        if (Offset + Width <= 8)
          for (bool Redefine : {false, true})
            Check(Slice{A, 4, 4, Offset, Width, Redefine});
}

} // namespace neverd::projection_test

#endif // NEVERD_UNITTESTS_LIFT_CORE_MEDPROJECTIONFIXTURE_H

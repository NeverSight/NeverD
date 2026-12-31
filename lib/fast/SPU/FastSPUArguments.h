//===- FastSPUArguments.h - Cell SPU entry arguments ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Distinguish register saves from the parameters of an SPU leaf.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_SPU_FASTSPUARGUMENTS_H
#define NEVERD_LIB_FAST_SPU_FASTSPUARGUMENTS_H

#include "neverd/lift/SPU/SPURegisters.h"

#include <bitset>
#include <cstdint>

namespace neverd {
struct BinaryImage;
}

namespace neverd::fast {

class FunctionFlow;
struct ExploredFunction;
struct FunctionGraph;
struct RegisterModel;

/// Position counts registers, even when several words of one are live.
/// Packed records those passed as one unsigned quadword.
struct SPUArguments {
  unsigned Count = 0;
  std::bitset<spu::kArgumentCount> Packed;

  bool needsWiderSignature(const RegisterModel &Registers) const;

  static constexpr uint32_t firstWord(unsigned Position) {
    return (spu::kFirstArgument + Position) * spu::kWordsPerRegister;
  }

  bool packedWord(unsigned Cell) const {
    const unsigned Position =
        Cell / spu::kWordsPerRegister - spu::kFirstArgument;
    return Position < Count && Packed.test(Position);
  }
};

SPUArguments spuArguments(const FunctionFlow &Flow, uint32_t Entry);

enum class SPUEntryView { Unavailable, Parameters, Registers };

SPUEntryView spuLeafEntryView(const ExploredFunction &Function,
                              const FunctionGraph &Graph,
                              const BinaryImage &Image);

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_SPU_FASTSPUARGUMENTS_H

//===- FastSPURegisters.cpp - Cell SPU register cells -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Keep all four words of each tracked register. Only the preferred word
/// can carry a scalar integer argument.
///
//===----------------------------------------------------------------------===//

#include "../FastFlow.h"
#include "../FastRegisters.h"
#include "../FastSummary.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/lift/SPU/SPURegisters.h"
#include "neverd/loader/BinaryImage.h"

#include <cstdint>

using namespace neverd;
using namespace neverd::fast;

RegisterModel neverd::fast::spuRegisterModel(const BinaryImage &Image) {
  RegisterModel Model;
  Model.Target = &getTargetRegInfo(Image.Arch);
  Model.Convention = Image.abiFormat();
  Model.Ranges.push_back(
      {spu::word(0), spu::kPC + spu::kWordBytes, 0, spu::kWordBytes});
  // A conditional indirect transfer jumps over its own return or branch
  // when the test fails.
  Model.GuardsInstructions = true;
  Model.bindConvention();
  // A signature can name fewer arguments than the SPU can pass. Keep the
  // other cells for local computations. Check their live inputs separately.
  constexpr unsigned Named = ArgumentShape{}.RegisterBytes.size();
  static_assert(Named <= spu::kArgumentCount);
  Model.IntegerArguments.resize(Named);
  return Model;
}

bool neverd::fast::readsUnlistedSPUArgument(const RegisterModel &Model,
                                            const FunctionFlow &Flow,
                                            uint32_t Entry) {
  // The lifter computes every word of a vector instruction even for scalar
  // arithmetic. Only words demanded on entry need a parameter.
  for (unsigned I = 0; I < spu::kArgumentCount; ++I) {
    const unsigned First = (spu::kFirstArgument + I) * spu::kWordsPerRegister;
    for (unsigned L = I < Model.IntegerArguments.size() ? 1 : 0;
         L < spu::kWordsPerRegister; ++L)
      if (Flow.liveIn(Entry, First + L))
        return true;
  }
  return false;
}

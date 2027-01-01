//===- Insertions.h - Cell SPU source insertions ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Simplify insertion shuffles for source argument and value recovery.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_MED_LOWER_SPU_INSERTIONS_H
#define NEVERD_LIB_IR_MED_LOWER_SPU_INSERTIONS_H

#include "neverd/ir/low/LowIR.h"

#include <optional>

namespace neverd {
struct BinaryImage;

namespace spu {
std::optional<LowFunc> projectInsertions(const BinaryImage &Image,
                                         const LowFunc &Source);
} // namespace spu
} // namespace neverd

#endif // NEVERD_LIB_IR_MED_LOWER_SPU_INSERTIONS_H

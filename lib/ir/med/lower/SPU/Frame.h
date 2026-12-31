//===- Frame.h - Cell SPU source frames -----------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Separate proven frame storage from device local-store accesses.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_MED_LOWER_SPU_FRAME_H
#define NEVERD_LIB_IR_MED_LOWER_SPU_FRAME_H

#include "neverd/Common.h"

#include <map>

namespace neverd {
struct MedFunc;
struct LowFunc;

namespace spu {
bool projectMemory(MedFunc &Func,
                   const std::map<va_t, const LowFunc *> *Callees);
}
} // namespace neverd

#endif // NEVERD_LIB_IR_MED_LOWER_SPU_FRAME_H

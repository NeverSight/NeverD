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
#include "neverd/lift/SPU/SPURegisters.h"

#include "llvm/ADT/STLFunctionalExtras.h"

#include <bitset>
#include <cstdint>
#include <map>

namespace neverd {
struct MedFunc;
struct MedVar;
struct NdVar;
struct LowFunc;

namespace spu {
struct CallbackInputs {
  std::bitset<kArgumentWords> Written;
  bool FromEntry = true;
};
using CallbackEntries = std::map<uint32_t, CallbackInputs>;
void prepareFrameCalls(MedFunc &Func,
                       const std::map<va_t, const LowFunc *> *Callees,
                       int &Next, CallbackEntries &Callbacks,
                       llvm::function_ref<MedVar(const NdVar &)> Bind);
bool dispatchCallbacks(MedFunc &Func, const CallbackEntries &Callbacks);
bool projectMemory(MedFunc &Func,
                   const std::map<va_t, const LowFunc *> *Callees);
}
} // namespace neverd

#endif // NEVERD_LIB_IR_MED_LOWER_SPU_FRAME_H

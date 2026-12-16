//===- WindowsStartup.h - Windows CRT startup inputs --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Identify live-in SSA values read by a Windows CRT startup error edge.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_X86_WINDOWSSTARTUP_H
#define NEVERD_IR_MED_X86_WINDOWSSTARTUP_H

#include "neverd/ir/med/MedIR.h"

#include "llvm/ADT/SmallVector.h"

#include <set>

namespace neverd {
struct BinaryImage;

/// The public entry has no parameters. Its source body reads the ingress
/// register, including both EBX and RBX views of a single Win64 input.
struct WindowsStartup {
  llvm::SmallVector<MedVar, 4> Inputs;
  va_t Lock = 0;
  va_t Report = 0;
  va_t Exit = 0;
  bool readsCallee(const BinaryImage &Image, va_t Call, va_t Target) const;
};

WindowsStartup windowsStartup(const BinaryImage &Image, const MedFunc &Func);
void settleWindowsStartupCalls(const BinaryImage &Image, MedFunc &F,
                               const std::set<va_t> &InUnit);
} // namespace neverd

#endif // NEVERD_IR_MED_X86_WINDOWSSTARTUP_H

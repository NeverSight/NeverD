//===- LinuxGKI.h - Released Android kernel profiles ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_EMULATION_LINUXGKI_H
#define NEVERD_EMULATION_LINUXGKI_H

#include "neverd/emulation/LinuxKernelOptions.h"

#include "llvm/ADT/StringRef.h"

namespace neverd::emulation::linux_model {
enum class BoolPrefixes { YesNo, TrueFalse, EnableDisable };
struct WaitQueueABI {
  unsigned PriorityFlag;
  bool WakeReturnsCount;
  bool SeparateExclusive;
};
struct BitmapABI {
  unsigned NextBitArgs = 0;
  std::optional<bool> ClampNth;
};
struct GKIContract {
  AndroidGKIKernel Kernel;
  llvm::StringRef Label;
  BoolPrefixes Kstrtobool;
  bool ExtraSleepTick;
  bool EmptyOFStringIsMalformed;
  bool MemscanByte;
  WaitQueueABI WaitQueue;
  bool WaitForCompletionState;
  BitmapABI Bitmap;
  bool StackMatchNumber;
  bool KVMallocRequiresGFPKernel;
  bool DebugFSBoolULongDentry;
};

inline const GKIContract *gkiContract(llvm::StringRef Name) {
  static constexpr GKIContract Kernels[] = {
#define NEVERD_LINUX_GKI_KERNEL(ID, Label, Bool, ExtraTick, EmptyOF, ScanByte, \
                                WaitPriority, WakeCount, SeparateExclusive,    \
                                WaitState, NextArgs, ClampNth, StackNumber,    \
                                KVKernel, DebugFSDentry, ...)                  \
  {AndroidGKIKernel::ID,                                                       \
   Label,                                                                      \
   BoolPrefixes::Bool,                                                         \
   ExtraTick,                                                                  \
   EmptyOF,                                                                    \
   ScanByte,                                                                   \
   {WaitPriority, WakeCount, SeparateExclusive},                               \
   WaitState,                                                                  \
   {NextArgs, ClampNth},                                                       \
   StackNumber,                                                                \
   KVKernel,                                                                   \
   DebugFSDentry},
#include "neverd/emulation/LinuxGKIKernels.def"
#undef NEVERD_LINUX_GKI_KERNEL
  };
  for (const auto &K : Kernels)
    if (Name == K.Label)
      return &K;
  return nullptr;
}
} // namespace neverd::emulation::linux_model
#endif

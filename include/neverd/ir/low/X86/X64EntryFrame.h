//===- X64EntryFrame.h - Frames x64 code is entered below -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// What lies above the stack pointer an x64 function is entered with where no
/// call pushed a return address: the frame of a processor exception.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_X86_X64ENTRYFRAME_H
#define NEVERD_IR_LOW_X86_X64ENTRYFRAME_H

#include "neverd/ir/low/LowIR.h"

#include "llvm/ADT/ArrayRef.h"

#include <cstdint>

namespace neverd {

/// The bytes at and above the stack pointer that hold a machine frame
/// (x64EntryMachineFrame) where the function of \p Blocks is entered at
/// \p Entry, or zero where \p Record shows none there: a call entered it.
/// A record that declares the frame after some of the function's instructions
/// proves it was there only where none of them writes the stack pointer: a
/// system service stub pushes such a frame itself.
uint32_t x64EntryMachineFrameBytes(const ExceptionFunction &Record, va_t Entry,
                                   llvm::ArrayRef<LowBlock> Blocks);

/// The same of \p Low by its own record.
uint32_t x64EntryMachineFrameBytes(const LowFunc &Low, Arch TargetArch);

} // namespace neverd

#endif // NEVERD_IR_LOW_X86_X64ENTRYFRAME_H

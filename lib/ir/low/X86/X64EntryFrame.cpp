//===- X64EntryFrame.cpp - Frames x64 code is entered below ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/low/X86/X64EntryFrame.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/loader/COFF/X64UnwindFrame.h"

namespace neverd {

uint32_t x64EntryMachineFrameBytes(const ExceptionFunction &Record, va_t Entry,
                                   llvm::ArrayRef<LowBlock> Blocks) {
  const auto Frame = x64EntryMachineFrame(Record);
  if (!Frame || Record.CodeRange.Begin != Entry)
    return 0;
  const TargetRegInfo &TRI = getTargetRegInfo(Arch::X64);
  const va_t Declared = Entry + Frame->DeclaredAt;
  bool Reached = !Frame->DeclaredAt;
  for (const LowBlock &Block : Blocks)
    for (const LowOp &Op : Block.Ops) {
      Reached |= Op.Addr >= Declared;
      if (Op.Addr >= Entry && Op.Addr < Declared && Op.Output.isReg() &&
          Op.Output.Offset < TRI.StackPointer + TRI.PointerSize &&
          TRI.StackPointer < Op.Output.Offset + Op.Output.Size)
        return 0;
    }
  return Reached ? Frame->Bytes : 0;
}

uint32_t x64EntryMachineFrameBytes(const LowFunc &Low, Arch TargetArch) {
  return TargetArch == Arch::X64 && Low.ExceptionMetadata
             ? x64EntryMachineFrameBytes(*Low.ExceptionMetadata, Low.Entry,
                                         Low.Blocks)
             : 0;
}

} // namespace neverd

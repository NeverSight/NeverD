//===- X64GuestEntry.h - Native guest entry inputs -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_X86_X64GUESTENTRY_H
#define NEVERD_IR_MED_X86_X64GUESTENTRY_H

#include "neverd/ir/med/MedIR.h"
#include "neverd/lift/X86/X86Regs.h"

#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <optional>
#include <vector>

namespace neverd {

struct BinaryImage;

/// Capture a low byte or word through its 32-bit carrier. Keep the
/// original view's width and SSA identity on the recovered value.
inline constexpr uint16_t x86LinuxEntryCaptureBytes(uint16_t Bytes) {
  return Bytes == 1 || Bytes == 2 ? 4 : Bytes;
}

/// SP is owned by the stack model. The 32-bit view also occurs in code32
/// entry stubs inside x86-64 kernels.
inline constexpr bool isX86EntryGPR(Arch A, uint64_t Reg, unsigned Size) {
  return x86reg::isGeneralRegOffset(Reg) && Reg != x86reg::RSP &&
         ((A == Arch::X86 && Size == 4 && Reg <= x86reg::RDI) ||
          (A == Arch::X64 && (Size == 4 || Size == 8) && Reg <= x86reg::R15));
}

/// Define high-byte live-ins from one physical input before SSA renaming.
void bindX86EntryHighBytes(std::vector<MedOp> &Seeds,
                           llvm::function_ref<MedVar(uint64_t)> Word);

/// For a bound check on an incoming ABI parameter, return the operand
/// that is the exact call-entry SP, not a later adjustment.
std::optional<unsigned> x86LinuxEntryStackBound(const BinaryImage &Image,
                                                const MedFunc &Func,
                                                const MedOp &Op);

/// A Linux hardware entry can read its stack-switch pointer from above
/// the incoming SP. This is not a local in the reconstructed frame.
bool isI386LinuxSysenter(const BinaryImage &Image, va_t Entry);
std::optional<uint32_t> i386LinuxEntryStackRead(const BinaryImage &Image,
                                                const MedFunc &Func,
                                                const MedOp &Load);

/// Physically observed Linux register inputs without a C parameter.
llvm::SmallVector<MedVar, 4> x86LinuxEntryRegisters(const BinaryImage &Image,
                                                    const MedFunc &Func);

} // namespace neverd

#endif

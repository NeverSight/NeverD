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

/// A whole SSE register, of the sixteen every x86-64 processor has.
inline constexpr unsigned X64EntryVectors = 16;
inline constexpr bool isX64EntryVector(Arch A, uint64_t Reg, unsigned Size) {
  return A == Arch::X64 && Size == 16 && Reg >= x86reg::VectorBase &&
         Reg < x86reg::vectorReg(X64EntryVectors) &&
         (Reg - x86reg::VectorBase) % x86reg::VectorRegStride == 0;
}

/// Define high-byte live-ins from one physical input before SSA renaming.
void bindX86EntryHighBytes(std::vector<MedOp> &Seeds,
                           llvm::function_ref<MedVar(uint64_t)> Word);

/// After copy propagation, e.g. following a POP, numeric SP can be a
/// temporary. The caller must still prove its exact entry-SP offset.
inline bool x86StackFlagCandidate(const MedOp &Op, const MedVar &V) {
  if (V.Kind == MedVar::Reg)
    return V.RegOff == x86reg::RSP;
  return V.Kind == MedVar::Temp &&
         (Op.Output.Kind == MedVar::Flag || Op.Opcode == NdOp::SUBBYTES ||
          Op.Opcode == NdOp::INT_XOR);
}

/// Does this use calculate flags for an immediate, full-width stack
/// adjustment? Only a proven incoming-SP coordinate can supply its bits.
bool x86LinuxStackAdjustmentFlags(const BinaryImage &Image, const MedFunc &Func,
                                  const MedOp &Op, unsigned Bytes);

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

/// Whether a function that stores the registers \p StoresIncoming names as it
/// was entered with them keeps the registers of the code it interrupted: the
/// entry of an interrupt or exception does, and a runtime's own such entries
/// (Go's asyncPreempt, and its write barrier, which compiled code enters with
/// live values in every register).  Where a function is called the platform's
/// way, R10 and R11 hold nothing in x86-64, and no compiler spills them there,
/// as it does push RAX to make room.  Every scratch register then holds a
/// value.
inline bool
keepsInterruptedRegisters(Arch TheArch,
                          llvm::function_ref<bool(uint64_t)> StoresIncoming) {
  return TheArch == Arch::X64 && StoresIncoming(x86reg::R10) &&
         StoresIncoming(x86reg::R11);
}

/// The same of \p Func, whose stores say so.
bool keepsInterruptedRegisters(const MedFunc &Func, Arch TheArch,
                               BinaryFormat Format);

/// The registers of the interrupted code that a function which keeps them
/// (keepsInterruptedRegisters) stores and no parameter names: whole general
/// registers and whole SSE registers, each as it was entered with it.  The
/// frame pointer, which any function can read back, is not among them.  Empty
/// for any other function.
llvm::SmallVector<MedVar, 8>
interruptedRegisters(const MedFunc &Func, Arch TheArch, BinaryFormat Format);

} // namespace neverd

#endif

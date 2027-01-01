//===- IntrinsicTermination.h - Shared architectural termination -*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_INTRINSICS_INTRINSICTERMINATION_H
#define NEVERD_IR_INTRINSICS_INTRINSICTERMINATION_H

#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/intrinsics/M68K/IntegerTrap.h"
#include "neverd/ir/intrinsics/SPU/Effects.h"
#include "neverd/ir/intrinsics/X86/X86Interrupts.h"

#include <optional>

namespace neverd {

/// LLVM's AArch64 debugtrap / __debugbreak encoding.
inline bool isAArch64DebugBreakCode(std::optional<uint64_t> Code) {
  return Code && *Code == 0xF000;
}

/// Linux shares #0x800 between BUG and WARN. The WARN handler can resume
/// at the next instruction. The immediate alone does not prove a fatal trap.
inline bool isAArch64ResumableBreakCode(std::optional<uint64_t> Code) {
  return Code == 0x800 || isAArch64DebugBreakCode(Code);
}

/// Windows ARM uses the narrow Thumb UDF encoding 0xDEFB for __fastfail.
/// The ABI and instruction width must be checked before marking the
/// boundary. An unmarked UDF with this immediate can still resume.
inline constexpr uint16_t kWindowsARMFastFailCode = 0xFB;

/// Whether __builtin_trap is a UDF of this code outside Windows: 0xDEFF from
/// GCC and 0xDEFE from LLVM in Thumb state, 0xE7F000F0 and 0xE7FFDEFE in ARM
/// state. The compiler puts nothing behind one that control could reach.
/// Windows spells __debugbreak 0xDEFE, which resumes.
inline bool isARMBuiltinTrapCode(uint64_t Code, bool Thumb) {
  return Thumb ? Code == 0xFF || Code == 0xFE : Code == 0 || Code == 0xFDEE;
}

inline bool canMarkTerminalTrap(Intrinsic Id, uint64_t Code) {
  return (Id == Intrinsic::Brk && Code <= UINT16_MAX) ||
         (Id == Intrinsic::ArmUdf && (Code == kWindowsARMFastFailCode ||
                                      isARMBuiltinTrapCode(Code, true) ||
                                      isARMBuiltinTrapCode(Code, false)));
}

/// Architectural termination, shared by LowIR and MedIR. This grants no
/// source ABI or memory contract to an intrinsic.
inline bool intrinsicNeverReturns(Intrinsic Id,
                                  std::optional<uint64_t> Operand) {
  switch (Id) {
  case Intrinsic::ArmGBASoftReset:
  case Intrinsic::ArmGBAHardReset:
    return !Operand;
  case Intrinsic::MIPSTrapIf:
    return Operand == 1;
  case Intrinsic::Brk:
    return !isAArch64ResumableBreakCode(Operand);
  case Intrinsic::Hlt_A64:
  case Intrinsic::Udf_A64:
  case Intrinsic::PPCTrap:
  case Intrinsic::Ud0:
  case Intrinsic::X86Skinit:
  case Intrinsic::X86Sysenter:
  case Intrinsic::X86SmmReturnContext:
  case Intrinsic::X86SgxTransferAtContext:
    return true;
  case Intrinsic::SPUInterruptReturn:
  case Intrinsic::SPUStop:
    return Operand && spu::effect(Id)->acceptsSelector(*Operand);
  case Intrinsic::SPUStopD:
    return !Operand;
  case Intrinsic::M68KInstructionException:
    return m68k::exceptionVector(Id, Operand).has_value();
#define NEVERD_M68K_INTEGER_TRAP(Name, ...) case Intrinsic::Name:
#include "neverd/ir/intrinsics/M68K/IntegerTrap.def"
    return Operand == 1;
  case Intrinsic::IntN:
    return Operand && isX86NoReturnInterrupt(*Operand);
  // x86 architectural returns (far, interrupt and syscall returns) and the
  // AArch64 exception return transfer control to a named frame or register
  // and never resume in the lifted function.  This grants no source ABI or
  // memory contract; it only records that control leaves here.
  case Intrinsic::X86FarJump32:
  case Intrinsic::X86ReturnTransfer:
  case Intrinsic::Retf:
  case Intrinsic::Iret:
  case Intrinsic::Sysretq:
  case Intrinsic::Sysexitq:
  case Intrinsic::Eret:
    return true;
  default:
    return false;
  }
}

} // namespace neverd

#endif

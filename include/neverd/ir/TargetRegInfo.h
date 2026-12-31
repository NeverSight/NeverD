//===- TargetRegInfo.h - Architecture register information -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Table-driven architecture register information for IR passes.
/// Centralizes all per-architecture register queries (frame registers,
/// parameter registers, callee-save registers, flag offsets, etc.)
/// to eliminate scattered if-else chains.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_TARGETREGINFO_H
#define NEVERD_IR_TARGETREGINFO_H

#include "neverd/Common.h"
#include "neverd/ir/NdOps.h"
#include "neverd/lift/PowerPC/PowerPCFloatingRegisters.h"

#include "llvm/ADT/ArrayRef.h"

#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace neverd {

/// A SUBBYTES view of the low bytes of its own register is a projection,
/// rather than an architectural write that implicitly clears upper bytes.
/// Callers establish the opcode, register operands, and slice-offset shape.
bool isSameRegisterLowSlice(uint64_t OutputOffset, uint16_t OutputSize,
                            uint64_t InputOffset, uint16_t InputSize,
                            uint64_t SliceOffset);

/// Architecture-independent condition codes for flag elimination.
/// Mirrors LLVM's ISD::CondCode but simplified for decompiler use.
enum class CondCode : uint8_t {
  EQ,  ///< Equal (ZF=1)
  NE,  ///< Not equal (ZF=0)
  SLT, ///< Signed less than
  SLE, ///< Signed less or equal
  SGT, ///< Signed greater than
  SGE, ///< Signed greater or equal
  ULT, ///< Unsigned less than
  ULE, ///< Unsigned less or equal
  UGT, ///< Unsigned greater than
  UGE, ///< Unsigned greater or equal
  VS,  ///< Signed overflow (V=1)
  Invalid
};

/// Return the inverse condition (e.g., EQ -> NE, SLT -> SGE).
CondCode invertCond(CondCode CC);

/// Return the NdOp comparison opcode for a given CondCode.
NdOp condToOpcode(CondCode CC);

/// Whether the condition requires swapped operands (b op a instead of a op b).
bool condSwapsOperands(CondCode CC);

/// SubRegs indexed by narrow view (TargetRegInfo.cpp).
struct SubRegIndex;

/// Describes one sub-register relationship (e.g. RAX→AL, X0→W0).
struct SubRegEntry {
  uint64_t WideRegOff;
  uint16_t WideSize;
  uint64_t NarrowRegOff;
  uint16_t NarrowSize;
  uint16_t ByteOffset; ///< Byte offset of narrow within wide (0 for low, 1 for
                       ///< AH, etc.)
  bool WriteZeroExtends; ///< Writing narrow zero-extends to wide (true for
                         ///< EAX→RAX, W→X)
};

/// Function pointer type for architecture-specific register name lookup.
using RegNameFn = const char *(*)(uint64_t RegOff, uint16_t Size);

struct TargetRegisterRange {
  uint64_t Offset = 0;
  uint16_t Bytes = 0;
};

/// Integer carriers only; FP, aggregate and variadic classification remains
/// with the calling-convention recovery. Stack bases are physical offsets,
/// respectively before CALL and at the callee entry (including its return PC).
struct IntegerArgumentLayout {
  llvm::ArrayRef<uint64_t> Registers;
  /// Distance between consecutive integer arguments on the stack. For a
  /// value in a register use TargetRegInfo::integerRegisterWordBytes().
  uint16_t SlotBytes = 0;
  int64_t CallStackBase = 0;
  int64_t EntryStackBase = 0;

  int registerIndex(uint64_t RegOff) const;
};

struct TargetRegInfo {
  Arch TheArch = Arch::Unknown;

  uint64_t StackPointer = 0;
  uint64_t FramePointer = 0;
  uint64_t LinkRegister = 0;

  uint16_t PointerSize = 8;
  uint16_t FullRegWidth = 8;

  /// Machine width of SP and indirect control transfers. Both n32 and MIPS III
  /// o32 carry a four-byte C pointer in an eight-byte MIPS address register.
  uint16_t addressRegisterBytes() const {
    return isMIPS64(TheArch) ? FullRegWidth : PointerSize;
  }

  llvm::ArrayRef<uint64_t> IntParamRegs;
  llvm::ArrayRef<uint64_t> Win64ParamRegs;
  llvm::ArrayRef<uint64_t> FPParamRegs;
  /// A distinct vector argument bank, as on classic PowerPC.
  llvm::ArrayRef<uint64_t> VectorParamRegs;

  uint64_t IntReturnReg = 0;
  uint64_t IntReturnReg2 = 0;
  uint64_t FPReturnReg = 0;

  llvm::ArrayRef<uint64_t> CalleeSaveRegs;

  uint64_t FlagCF = 0;
  uint64_t FlagZF = 0;
  uint64_t FlagNF = 0;
  uint64_t FlagVF = 0;
  uint64_t FlagPF = 0;
  uint64_t FlagDF = 0;
  uint64_t FlagRangeStart = 0;
  uint64_t FlagRangeEnd = 0;

  uint64_t VecRegBase = 0;
  uint64_t VecRegStride = 0;
  unsigned VecRegCount = 0;

  /// What CF=1 means after CMP: ULT on x86 (borrow), UGE on ARM (carry).
  CondCode CfCondCode = CondCode::ULT;

  /// Architecture-specific register name function.
  RegNameFn GetRegName = nullptr;

  /// Sub-register relationship table.
  llvm::ArrayRef<SubRegEntry> SubRegs = {};

  /// SubRegs by narrow view, which the sub-register queries search instead
  /// of scanning the table; they scan a table it was not built for.  Set by
  /// getTargetRegInfo() with SubRegs.
  const SubRegIndex *SubRegLookup = nullptr;

  /// Architectural control-flow register when a RETURN carries its target as
  /// an explicit LowIR operand (ARM POP PC, for example). It is not a source
  /// return-value carrier.
  uint64_t ProgramCounter = 0;

  /// Minimum instruction alignment in bytes (1 on x86, 2 on ARM/Thumb,
  /// 4 on AArch64).  Used to validate indirect-branch / jump-table targets.
  /// Set by getTargetRegInfo() alongside SubRegs (not in the const table).
  uint16_t MinInsnAlign = 1;

  /// Whether writing a byte or half of a register keeps the rest of it, as
  /// x86's AL, AH and AX and the AVR's registers of a pair do: a later read
  /// of the whole register sees the bytes merged.
  bool NarrowWritesKeepWideBytes = false;

  /// AArch64's potential platform register x18, zero elsewhere. Whether the
  /// ABI reserves it is decided by isPlatformRegister(), not the ISA alone.
  uint64_t PlatformRegister = 0;

  /// The lifter models a floating-point return value in the integer return
  /// register (ARM/AArch64: V0/D0 are not the tracked variable), rather than
  /// in FPReturnReg (x86 returns FP in XMM0).  Set by getTargetRegInfo().
  bool ModelsFPReturnInIntReg = false;

  /// The ABI returns a scalar floating-point value in logical x87 st0 (i386),
  /// so the carrying physical slot depends on TOP at the return.  Set by
  /// getTargetRegInfo().
  bool ReturnsFPInX87 = false;

  /// A scalar floating-point return wider than eight bytes (long double)
  /// leaves in x87 st0, even where narrower ones use the vector return
  /// register (x86-64).  Set by getTargetRegInfo().
  bool WideFloatsReturnInX87 = false;

  /// A RETURN operation's operand is the integer return register's value
  /// (x86 `ret` leaves the result in EAX/RAX), so whatever SSA left there is
  /// the value returned.  Elsewhere the operand can be the return address.
  /// Set by getTargetRegInfo().
  bool ReturnOperandIsValue = false;

  /// A call pushes its return address on the stack (x86), so a call made only
  /// for that address is a push and a jump.  Elsewhere a call writes the
  /// link register.  Set by getTargetRegInfo().
  bool CallPushesReturnAddress = false;

  /// Stack argument base at the call site for this target's default ABI.
  /// o32 reserves four argument words even when arguments fit in registers.
  int64_t CallStackArgumentBase = 0;

  /// A small aggregate is returned entirely in integer registers or entirely
  /// in vector registers (an AArch64 HFA), never in a mix of both.  Set by
  /// getTargetRegInfo().
  bool ReturnAggregatesSingleClass = false;

  /// Each vector-register field of a returned aggregate is a whole eightbyte
  /// (an x86-64 SSE class, which may pack two floats), not the field's own
  /// width.  Set by getTargetRegInfo().
  bool VectorReturnFieldsAreEightbytes = false;

  /// A memory operand can name an FS or GS segment address space (x86).  Set
  /// by getTargetRegInfo().
  bool HasSegmentAddressSpaces = false;

  /// Ordinary arithmetic writes the condition flags (x86, Thumb), rather than
  /// only the flag-setting forms of each instruction, so flag lowering leaves
  /// many flag writes nothing reads.  Set by getTargetRegInfo().
  bool ArithmeticWritesFlags = false;

  /// An auto-declared unknown external callee must use a variadic prototype so
  /// the backend never mislays arguments (true on ARM/AArch64 where variadic
  /// and non-variadic calling conventions differ).  Set by getTargetRegInfo().
  bool UnknownExternIsVarArg = false;

  /// Integer return registers in ABI order (x86-64 RAX,RDX; AArch64 X0,X1;
  /// i386 EAX,EDX; ARM R0,R1) and the floating-point/vector return registers in
  /// ABI order (x86-64 XMM0,XMM1; AArch64 V0..V3; none on i386/ARM32, which
  /// return FP through the x87 stack / soft-float pair).  Used by the multi-
  /// register struct-by-value return modeling.  Set by getTargetRegInfo().
  llvm::ArrayRef<uint64_t> IntReturnRegs = {};
  llvm::ArrayRef<uint64_t> FPReturnRegs = {};

  /// Where the unwinder enters an Itanium landing pad with the exception
  /// object and its selector (__builtin_eh_return_data_regno(0) and (1)),
  /// when that is not the first two integer result registers: MIPS enters
  /// one with them in A0 and A1. Zero otherwise; landingPadRegisters() gives
  /// the pair either way. Set by getTargetRegInfo().
  uint64_t LandingPadExceptionReg = 0;
  uint64_t LandingPadSelectorReg = 0;

  /// Maximum byte width of one architectural vector container.  This is
  /// deliberately separate from FPABIRegWidth: x86 ZMM state is 64 bytes,
  /// while ordinary ABI floating-point values still travel in low XMM views.
  uint16_t VecRegWidth = 0;
  uint16_t FPABIRegWidth = 0;

  /// Exact scalar-register bank.  Register offsets are not assumed to remain
  /// contiguous because APX adds a separately allocated R16-R31 bank.
  llvm::ArrayRef<uint64_t> GeneralRegs = {};

  /// AVX-512 predicate-register bank.  A K register is a 64-bit container;
  /// byte/word/dword instruction forms are zero-extending sub-register writes.
  uint64_t OpmaskRegBase = 0;
  uint64_t OpmaskRegStride = 0;
  unsigned OpmaskRegCount = 0;
  uint16_t OpmaskRegWidth = 0;

  /// Check if (NarrowOff, NarrowSz) is a sub-register of (WideOff, WideSz).
  bool isSubRegOf(uint64_t NarrowOff, uint16_t NarrowSz, uint64_t WideOff,
                  uint16_t WideSz) const;

  /// Whether writing a register at (RegOff, Size) implicitly zero-extends
  /// to the full-width register (e.g. writing EAX zero-extends to RAX).
  bool writeZeroExtends(uint64_t RegOff, uint16_t Size) const;

  /// Return the byte offset of a narrow register within its containing wide
  /// register, or -1 if not a sub-register.
  int subRegByteOffset(uint64_t NarrowOff, uint16_t NarrowSz, uint64_t WideOff,
                       uint16_t WideSz) const;

  /// Find the containing full-width register for a given register.
  /// Returns (WideOff, WideSize) or (RegOff, Size) if no wider container.
  std::pair<uint64_t, uint16_t> findWideReg(uint64_t RegOff,
                                            uint16_t Size) const;

  bool isFrameReg(uint64_t RegOff) const {
    return RegOff == StackPointer || RegOff == FramePointer;
  }

  bool isFrameOrLinkReg(uint64_t RegOff) const {
    return isFrameReg(RegOff) || (LinkRegister != 0 && RegOff == LinkRegister);
  }

  bool isReturnControlReg(uint64_t RegOff) const {
    return isFrameOrLinkReg(RegOff) ||
           (ProgramCounter != 0 && RegOff == ProgramCounter);
  }

  bool isStackPointer(uint64_t RegOff) const { return RegOff == StackPointer; }
  bool isFramePointer(uint64_t RegOff) const { return RegOff == FramePointer; }
  bool isLinkRegister(uint64_t RegOff) const {
    return LinkRegister != 0 && RegOff == LinkRegister;
  }
  // 融合：两个重载并存。1 参版供 fork 演进出的调用点使用（不区分
  // 文件格式）；2 参版是上游的 ABI 语义（仅 MachO/COFF 保留 x18）。
  bool isPlatformRegister(uint64_t RegOff) const {
    return PlatformRegister != 0 && RegOff == PlatformRegister;
  }
  bool isPlatformRegister(uint64_t RegOff, BinaryFormat Format) const {
    return PlatformRegister != 0 && RegOff == PlatformRegister &&
           (Format == BinaryFormat::MachO || Format == BinaryFormat::COFF);
  }

  bool isFlag(uint64_t RegOff, uint16_t Size) const {
    return Size == 1 && RegOff >= FlagRangeStart && RegOff <= FlagRangeEnd;
  }

  bool isReturnReg(uint64_t RegOff) const {
    if (RegOff == IntReturnReg)
      return true;
    if (IntReturnReg2 != 0 && RegOff == IntReturnReg2)
      return true;
    if (FPReturnReg != 0 && RegOff == FPReturnReg)
      return true;
    return false;
  }

  bool isCalleeSaveReg(uint64_t RegOff) const {
    for (uint64_t R : CalleeSaveRegs)
      if (R == RegOff)
        return true;
    return false;
  }

  /// Whether a call preserves this exact register view.  This is usually an
  /// offset-only callee-save query, except for ABIs with partially preserved
  /// FP/vector register banks (AAPCS/AAPCS64 and MIPS hard float).
  bool isCallPreserved(uint64_t RegOff, uint16_t Size) const;
  /// Whether the platform's C calling convention leaves the integer register
  /// at \p RegOff unspecified at a function's entry: no argument, static
  /// chain or platform state travels in it, so a function that follows the
  /// convention with a fixed list of parameters reads nothing its caller
  /// chose there: x86-64's RAX (with AH) and R11, and R10 on Windows, where no
  /// GCC nested function takes its static chain in it; AArch64's X9-X17. A
  /// variadic System V function reads AL's count of vector registers, which
  /// its callers must check first.
  bool isUnspecifiedAtEntry(uint64_t RegOff, BinaryFormat Format) const;

  /// Number of low-order bytes preserved across a call for this register
  /// view.  Equal to Size for a fully callee-saved view and zero for a fully
  /// caller-saved view. AAPCS64 v8-v15 and MIPS saved FPRs preserve their
  /// low 8 bytes even when a wider vector view is used.
  uint16_t callPreservedPrefixSize(uint64_t RegOff, uint16_t Size) const;

  /// The same queries under the calling convention \p Format selects.
  /// Win64 (x86-64 COFF) also preserves RSI, RDI, APX R30/R31 and the low
  /// 16 bytes of XMM6-XMM15; callPreservedRanges(Format) reports the same set.
  bool isCallPreserved(uint64_t RegOff, uint16_t Size,
                       BinaryFormat Format) const {
    return callPreservedPrefixSize(RegOff, Size, Format) == Size;
  }
  uint16_t callPreservedPrefixSize(uint64_t RegOff, uint16_t Size,
                                   BinaryFormat Format) const;

  /// Every register byte range preserved by the platform calling convention.
  /// Includes the frame pointer, partially preserved vector banks, and
  /// Win64's additional nonvolatile GPR/SIMD registers. The stack pointer is
  /// excluded on i386, where a callee may pop incoming arguments.
  std::vector<TargetRegisterRange>
  callPreservedRanges(BinaryFormat Format) const;

  bool isVectorReg(uint64_t RegOff) const {
    if (VecRegCount == 0)
      return false;
    return RegOff >= VecRegBase &&
           RegOff < VecRegBase + VecRegStride * VecRegCount &&
           (RegOff - VecRegBase) % VecRegStride == 0;
  }

  bool isGeneralReg(uint64_t RegOff) const {
    for (uint64_t Reg : GeneralRegs)
      if (Reg == RegOff)
        return true;
    return false;
  }

  bool isOpmaskReg(uint64_t RegOff) const {
    if (OpmaskRegCount == 0 || OpmaskRegStride == 0)
      return false;
    return RegOff >= OpmaskRegBase &&
           RegOff < OpmaskRegBase + OpmaskRegStride * OpmaskRegCount &&
           (RegOff - OpmaskRegBase) % OpmaskRegStride == 0;
  }

  uint16_t maxRegisterWidth(uint64_t RegOff) const {
    if (isVectorReg(RegOff))
      return VecRegWidth != 0 ? VecRegWidth
                              : static_cast<uint16_t>(VecRegStride);
    if (isOpmaskReg(RegOff))
      return OpmaskRegWidth;
    if ((TheArch == Arch::PPC32 || TheArch == Arch::PPC32LE) &&
        ppc::isFPR(RegOff))
      return 8;
    return FullRegWidth;
  }

  /// Whether \p RegOff names a register that can carry a floating-point
  /// argument.  Identical to isVectorReg on most targets, but ARM AAPCS-VFP
  /// also passes `float` arguments in the single-width S registers (s0,s1,...),
  /// where each odd S register is the high half of a D register: the D-register
  /// stride is 8 yet each S lane is 4 bytes, so those high-half lanes are not
  /// isVectorReg even though they are valid FP-argument registers.
  bool isFPArgReg(uint64_t RegOff) const {
    return isFPArgReg(RegOff, BinaryFormat::Unknown);
  }

  /// Floating argument bank of the selected ABI: the first
  /// FloatingParamRegCount(Format) of FPParamRegs.
  llvm::ArrayRef<uint64_t> floatingParamRegs(BinaryFormat Format) const;

  /// Format-aware membership, including ARM's high-half single registers.
  bool isFPArgReg(uint64_t RegOff, BinaryFormat Format) const {
    const auto Registers = floatingParamRegs(Format);
    for (uint64_t Reg : Registers)
      if (Reg == RegOff)
        return true;
    for (uint64_t Reg : VectorParamRegs)
      if (Reg == RegOff)
        return true;
    if (TheArch == Arch::ARM && VecRegStride == 8 && !Registers.empty())
      return RegOff >= VecRegBase &&
             RegOff < VecRegBase + 4 * (2 * Registers.size()) &&
             ((RegOff - VecRegBase) % 4 == 0);
    return false;
  }

  /// Whether \p RegOff names an x87 floating-point stack register (st0..st7).
  /// x86/x86-64 only; always false on ARM/AArch64.  Used to recognize the i386
  /// cdecl convention that returns floating point through st0.
  bool isX87StackReg(uint64_t RegOff) const;

  /// Whether \p RegOff is an x87 stack slot that can carry the ABI
  /// floating-point return value (logical st0 at the return site).
  bool isX87ReturnReg(uint64_t RegOff) const {
    return ReturnsFPInX87 && isX87StackReg(RegOff);
  }

  /// Whether the architecture has a floating-point return register.
  bool hasFPReturnReg() const { return FPReturnReg != 0; }

  /// Register offset the LLVM emitter treats as carrying a floating-point
  /// return value: FPReturnReg on x86 (XMM0), but the integer return register
  /// on ARM/AArch64 where the lifter models the FP return there.
  uint64_t fpReturnModelReg(bool Vector = false) const {
    if (Vector && !VectorParamRegs.empty())
      return VectorParamRegs.front();
    return ModelsFPReturnInIntReg ? IntReturnReg : FPReturnReg;
  }

  /// Map a single flag register to a CondCode.
  /// \p Inverted is true when the flag is wrapped in BOOL_NOT.
  CondCode singleFlagCond(uint64_t FlagOff, bool Inverted) const;

  /// Integer argument-register order for an image format. x86-64 COFF follows
  /// Win64 (RCX, RDX, R8, R9); other formats and architectures use the
  /// architecture's ordinary integer parameter order.
  llvm::ArrayRef<uint64_t> integerParamRegs(BinaryFormat Format) const;

  /// Physical integer argument layout for the function's calling convention.
  /// IsWin64 is meaningful only on x86-64; do not select it by argument count.
  IntegerArgumentLayout integerArgumentLayout(bool IsWin64) const;

  /// Physical integer argument layout of code in a \p Format image, in the
  /// register order integerParamRegs() gives for that format.
  IntegerArgumentLayout integerArgumentLayout(BinaryFormat Format) const {
    return integerArgumentLayout(Format == BinaryFormat::COFF);
  }

  /// Integer carriers of a platform C declaration. On i386 cdecl and stdcall
  /// put all parameters on the stack. Internal regparm and explicit register
  /// conventions use their own bindings.
  IntegerArgumentLayout sourceIntegerArgumentLayout(BinaryFormat Format) const {
    auto Layout = integerArgumentLayout(Format);
    if (TheArch == Arch::X86)
      Layout.Registers = {};
    return Layout;
  }

  /// Map a register offset to a parameter index, or -1 if not a param reg.
  int regToArgIdx(uint64_t RegOff) const;

  /// Map a register offset to a parameter index for a specific calling
  /// convention. \p IsWin64 selects the Win64 register order on x86-64.
  int regToArgIdx(uint64_t RegOff, bool IsWin64) const;

  /// Map a register offset to a parameter index of code in a \p Format
  /// image, as integerParamRegs() orders that format's registers.
  int regToArgIdx(uint64_t RegOff, BinaryFormat Format) const {
    return regToArgIdx(RegOff, Format == BinaryFormat::COFF);
  }

  /// Check whether \p RegOff is a parameter register in any convention.
  bool isParamReg(uint64_t RegOff) const { return regToArgIdx(RegOff) >= 0; }

  /// Register offset that carries the hidden indirect-result (sret) pointer
  /// when a function returns a by-value aggregate too large for the return
  /// registers: AArch64 x8; 0 (none) on targets that return such aggregates
  /// through an ordinary argument register (x86-64 RDI, ARM r0).
  uint64_t indirectResultReg() const;

  /// How many of FPParamRegs carry floating arguments under the ABI of a
  /// binary format, or null where every one does (floatingParamRegs).  Set
  /// by getTargetRegInfo().
  size_t (*FloatingParamRegCount)(BinaryFormat Format) = nullptr;

  /// The register that reads as zero wherever an instruction names it
  /// (AArch64 XZR, kept as a register in a table index's address); none on
  /// targets without one.  Set by getTargetRegInfo().
  std::optional<uint64_t> ZeroRegister;

  /// In a two-register integer result, the first carrier holds the high
  /// word (MIPS big endian). Scalar results still use IntReturnReg.
  bool IntegerReturnPairHighFirst = false;
  /// How wide C's int is, which an integer argument narrower than it is
  /// promoted to: 2 on the AVR.
  uint16_t CIntBytes = 4;

  /// n32 and EABI pass and return words as wide as their registers, wider
  /// than their addresses; the AVR, as wide as its register pairs, narrower.
  /// SPU uses a single preferred word within a quadword parameter slot.
  unsigned integerRegisterWordBytes() const {
    return isMIPSN32(TheArch) || isMIPSEABI(TheArch) || isAVR(TheArch)
               ? FullRegWidth
               : PointerSize;
  }
  unsigned integerReturnWordBytes() const { return integerRegisterWordBytes(); }
  unsigned integerReturnWordOffset(unsigned Lane) const {
    return (IntegerReturnPairHighFirst ? 1 - Lane : Lane) *
           integerReturnWordBytes();
  }
};

/// Return the register info table for the given architecture.
const TargetRegInfo &getTargetRegInfo(Arch TheArch);

/// The second carrier of a proven integer pair. AAPCS64 lists X1 in its
/// result bank without treating every scalar return as a read of X1.
inline uint64_t secondIntegerResultRegister(const TargetRegInfo &TRI) {
  return TRI.IntReturnRegs.size() > 1 ? TRI.IntReturnRegs[1]
                                      : TRI.IntReturnReg2;
}

/// The registers the unwinder enters an Itanium landing pad with the
/// exception object and its selector in; the selector's is zero where the
/// target has none.
inline std::pair<uint64_t, uint64_t>
landingPadRegisters(const TargetRegInfo &TRI) {
  if (TRI.LandingPadExceptionReg != 0)
    return {TRI.LandingPadExceptionReg, TRI.LandingPadSelectorReg};
  return {TRI.IntReturnReg, secondIntegerResultRegister(TRI)};
}

} // namespace neverd

#endif // NEVERD_IR_TARGETREGINFO_H

//===- X86LiftExt.cpp - x86/x64 extension instruction lifter ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Dispatches the x86/x64 extension instructions.  The BMI1/BMI2/ADX
/// bit-manipulation handlers are in X86LiftExtBMI.cpp; the privileged,
/// segment/descriptor, port-I/O and virtualization instructions stay here
/// because RSM reads the lifter's private target architecture.
///
//===----------------------------------------------------------------------===//

#include "X86CompatibilityReturnUndefined.h"
#include "X86LiftDetail.h"

#include "neverd/ir/X86/X86UndefinedOpcodeRules.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/lift/X86/X86Lifter.h"

#include "llvm/Support/Debug.h"

#include <algorithm>
#include <array>
#include <optional>

#define DEBUG_TYPE "neverd-lift-x86"

namespace neverd {

namespace {

uint64_t gpr64Offset(unsigned Number) {
  if (Number < 16)
    return static_cast<uint64_t>(Number) * 8;
  return x86reg::extendedGeneralReg(Number - 16);
}

bool isExactGpr64Operand(const cs_x86_op &Operand, unsigned Number,
                         uint8_t Access) {
  if (Number >= 32 || Operand.type != X86_OP_REG || Operand.size != 8 ||
      Operand.access != Access)
    return false;
  const RegInfo Info = mapCapstoneReg(static_cast<x86_reg>(Operand.reg));
  return Info.Size == 8 && Info.Offset == gpr64Offset(Number);
}

uint32_t readImmediate32(const uint8_t *Bytes) {
  return static_cast<uint32_t>(Bytes[0]) |
         (static_cast<uint32_t>(Bytes[1]) << 8) |
         (static_cast<uint32_t>(Bytes[2]) << 16) |
         (static_cast<uint32_t>(Bytes[3]) << 24);
}

bool hasCanonicalRegisterOnlyDetail(const cs_x86 &X86) {
  return X86.encoding.disp_offset == 0 && X86.encoding.disp_size == 0 &&
         X86.disp == 0 && X86.sib == 0 && X86.sib_base == X86_REG_INVALID &&
         X86.sib_index == X86_REG_INVALID && X86.sib_scale == 0;
}

/// Classify explicit-operand MSR encodings without weakening their execution
/// contract. Raw bytes and Capstone detail must agree exactly; the resulting
/// intrinsic is still opaque because only an authenticated architectural
/// environment can own feature, XCR0, CPL, bitmap, interception, validation,
/// and exception-order semantics.
std::optional<X86MsrAccessKind>
classifyExplicitMsr(const cs_insn *Insn, const cs_x86 &X86, Arch TargetArch) {
  if (!Insn || !Insn->detail || TargetArch != Arch::X64 || Insn->size == 0 ||
      Insn->size > 15 || X86.op_count != 2 ||
      !hasCanonicalRegisterOnlyDetail(X86))
    return std::nullopt;

  std::optional<X86MsrAccessKind> Kind;
  unsigned BNumber = 0;
  unsigned RNumber = 0;
  uint32_t Immediate = 0;

  if (Insn->bytes[0] == 0x62 || X86.opcode[0] == 0x62) {
    CanonicalEvexEncodingInfo Encoding;
    if (!parseCanonicalEvexEncodingInfo(Insn, X86, TargetArch, Encoding))
      return std::nullopt;

    const uint8_t Map = Encoding.P0 & 7;
    const uint8_t Pp = Encoding.P1 & 3;
    const bool ImmediateForm = Map == 7;
    const bool Write = Pp == 2;
    if ((Map != 4 && Map != 7) || (Pp != 2 && Pp != 3) ||
        (Encoding.P1 & 0x7c) != 0x7c || Encoding.P2 != 0x08 ||
        (Encoding.ModRM & 0xc0) != 0xc0 ||
        (ImmediateForm && (Encoding.ModRM & 0x38) != 0))
      return std::nullopt;

    BNumber = ((~Encoding.P0 & 0x20) >> 2) | ((Encoding.P0 & 0x08) << 1) |
              (Encoding.ModRM & 7);
    if (ImmediateForm) {
      if (!validateCanonicalEvexRegisterTail(Insn, X86, Encoding, 4) ||
          X86.encoding.imm_offset != Encoding.Offset + 6 ||
          X86.encoding.imm_size != 4)
        return std::nullopt;
      Immediate = readImmediate32(&Insn->bytes[Encoding.Offset + 6]);

      if (Encoding.Opcode == 0xf6) {
        Kind = Write ? X86MsrAccessKind::WrmsrnsImmediate
                     : X86MsrAccessKind::RdmsrImmediate;
      } else if (Encoding.Opcode == 0xf8 && (Encoding.P1 & 0x80) == 0) {
        Kind = Write ? X86MsrAccessKind::UwrmsrEvexImmediate
                     : X86MsrAccessKind::UrdmsrEvexImmediate;
      } else {
        return std::nullopt;
      }
    } else {
      if (Encoding.Opcode != 0xf8 || (Encoding.P1 & 0x80) != 0 ||
          !validateCanonicalEvexRegisterTail(Insn, X86, Encoding) ||
          X86.encoding.imm_offset != 0 || X86.encoding.imm_size != 0)
        return std::nullopt;
      RNumber = ((~Encoding.P0 & 0x80) >> 4) | (~Encoding.P0 & 0x10) |
                ((Encoding.ModRM >> 3) & 7);
      Kind = Write ? X86MsrAccessKind::UwrmsrEvexRegister
                   : X86MsrAccessKind::UrdmsrEvexRegister;
    }
  } else if (Insn->bytes[0] == 0xc4 || X86.opcode[0] == 0xc4) {
    CanonicalVex3EncodingInfo Encoding;
    if (!parseCanonicalVex3EncodingInfo(Insn, X86, TargetArch, Encoding) ||
        (Encoding.P0 & 0x1f) != 7 ||
        (Encoding.Opcode != 0xf8 && Encoding.Opcode != 0xf6) ||
        (Encoding.P1 & 0xfc) != 0x78 || (Encoding.ModRM & 0xf8) != 0xc0 ||
        !validateCanonicalVex3RegisterTail(Insn, X86, Encoding, 4) ||
        X86.encoding.imm_offset != Encoding.Offset + 5 ||
        X86.encoding.imm_size != 4)
      return std::nullopt;

    const bool Write = (Encoding.P1 & 3) == 2;
    if (!Write && (Encoding.P1 & 3) != 3)
      return std::nullopt;
    BNumber = Encoding.rmIndex();
    Immediate = readImmediate32(&Insn->bytes[Encoding.Offset + 5]);
    if (Encoding.Opcode == 0xf6)
      Kind = Write ? X86MsrAccessKind::WrmsrnsVexImmediate
                   : X86MsrAccessKind::RdmsrVexImmediate;
    else
      Kind = Write ? X86MsrAccessKind::UwrmsrVexImmediate
                   : X86MsrAccessKind::UrdmsrVexImmediate;
  } else {
    size_t OpcodeOffset = 0;
    uint8_t SegmentPrefix = 0;
    uint8_t MandatoryPrefix = 0;
    uint8_t Rex = 0;
    bool OperandSize = false;
    bool AddressSize = false;
    while (OpcodeOffset < Insn->size && Insn->bytes[OpcodeOffset] != 0x0f) {
      const uint8_t Prefix = Insn->bytes[OpcodeOffset];
      switch (Prefix) {
      case 0x26:
      case 0x2e:
      case 0x36:
      case 0x3e:
      case 0x64:
      case 0x65:
        if (SegmentPrefix != 0 || Rex != 0)
          return std::nullopt;
        SegmentPrefix = Prefix;
        break;
      case 0x66:
        if (OperandSize || Rex != 0)
          return std::nullopt;
        OperandSize = true;
        break;
      case 0x67:
        if (AddressSize || Rex != 0)
          return std::nullopt;
        AddressSize = true;
        break;
      case 0xf2:
      case 0xf3:
        if (MandatoryPrefix != 0 || Rex != 0)
          return std::nullopt;
        MandatoryPrefix = Prefix;
        break;
      default:
        if (Prefix < 0x40 || Prefix > 0x4f || Rex != 0)
          return std::nullopt;
        Rex = Prefix;
        break;
      }
      ++OpcodeOffset;
    }

    if (MandatoryPrefix != 0xf2 && MandatoryPrefix != 0xf3)
      return std::nullopt;
    if (Rex != 0 && (OpcodeOffset == 0 || Insn->bytes[OpcodeOffset - 1] != Rex))
      return std::nullopt;
    if (OpcodeOffset + 4 != Insn->size || Insn->bytes[OpcodeOffset] != 0x0f ||
        Insn->bytes[OpcodeOffset + 1] != 0x38 ||
        Insn->bytes[OpcodeOffset + 2] != 0xf8 ||
        (Insn->bytes[OpcodeOffset + 3] & 0xc0) != 0xc0)
      return std::nullopt;

    const uint8_t ModRM = Insn->bytes[OpcodeOffset + 3];
    if (X86.prefix[0] != MandatoryPrefix || X86.prefix[1] != SegmentPrefix ||
        X86.prefix[2] != (OperandSize ? 0x66 : 0) ||
        X86.prefix[3] != (AddressSize ? 0x67 : 0) || X86.rex != Rex ||
        X86.opcode[0] != 0x0f || X86.opcode[1] != 0x38 ||
        X86.opcode[2] != 0xf8 || X86.opcode[3] != 0 ||
        X86.addr_size != (AddressSize ? 4 : 8) || X86.modrm != ModRM ||
        X86.encoding.modrm_offset != OpcodeOffset + 3 ||
        X86.encoding.imm_offset != 0 || X86.encoding.imm_size != 0)
      return std::nullopt;

    BNumber = (ModRM & 7) | ((Rex & 1) ? 8 : 0);
    RNumber = ((ModRM >> 3) & 7) | ((Rex & 4) ? 8 : 0);
    Kind = MandatoryPrefix == 0xf3 ? X86MsrAccessKind::UwrmsrLegacyRegister
                                   : X86MsrAccessKind::UrdmsrLegacyRegister;
  }

  if (!Kind)
    return std::nullopt;
  const bool Write = x86MsrAccessIsWrite(*Kind);
  const bool ImmediateForm = x86MsrAccessHasImmediateSelector(*Kind);
  const cs_x86_op &BOperand = X86.operands[Write ? 1 : 0];
  const cs_x86_op &Selector = X86.operands[Write ? 0 : 1];
  if (!isExactGpr64Operand(BOperand, BNumber, Write ? CS_AC_READ : CS_AC_WRITE))
    return std::nullopt;
  if (ImmediateForm) {
    if (Selector.type != X86_OP_IMM || Selector.size != 4 ||
        Selector.access != CS_AC_READ ||
        static_cast<uint32_t>(Selector.imm) != Immediate)
      return std::nullopt;
  } else if (!isExactGpr64Operand(Selector, RNumber, CS_AC_READ)) {
    return std::nullopt;
  }

  const bool Privileged = *Kind == X86MsrAccessKind::RdmsrImmediate ||
                          *Kind == X86MsrAccessKind::WrmsrnsImmediate ||
                          *Kind == X86MsrAccessKind::RdmsrVexImmediate ||
                          *Kind == X86MsrAccessKind::WrmsrnsVexImmediate;
  if (Privileged) {
    if (Insn->detail->groups_count != 1 ||
        Insn->detail->groups[0] != X86_GRP_PRIVILEGE)
      return std::nullopt;
  } else if (Insn->detail->groups_count != 0) {
    return std::nullopt;
  }

  switch (*Kind) {
  case X86MsrAccessKind::RdmsrImmediate:
  case X86MsrAccessKind::RdmsrVexImmediate:
    return Insn->id == X86_INS_RDMSR ? Kind : std::nullopt;
  case X86MsrAccessKind::WrmsrnsImmediate:
  case X86MsrAccessKind::WrmsrnsVexImmediate:
    return Insn->id == X86_INS_WRMSRNS ? Kind : std::nullopt;
  case X86MsrAccessKind::UrdmsrLegacyRegister:
  case X86MsrAccessKind::UrdmsrVexImmediate:
  case X86MsrAccessKind::UrdmsrEvexRegister:
  case X86MsrAccessKind::UrdmsrEvexImmediate:
    return Insn->id == X86_INS_URDMSR ? Kind : std::nullopt;
  case X86MsrAccessKind::UwrmsrLegacyRegister:
  case X86MsrAccessKind::UwrmsrVexImmediate:
  case X86MsrAccessKind::UwrmsrEvexRegister:
  case X86MsrAccessKind::UwrmsrEvexImmediate:
    return Insn->id == X86_INS_UWRMSR ? Kind : std::nullopt;
  case X86MsrAccessKind::Count:
    return std::nullopt;
  }
  return std::nullopt;
}

/// Write a 64-bit RDMSR/RDPMC result to EDX:EAX; in 64-bit mode the 32-bit
/// writes zero-extend into RAX and RDX.
void writeEdxEax(X86Lifter::LiftState &S, Arch TargetArch, NdVar Value) {
  const NdVar Lo = S.makeTemp(4);
  S.emit(NdOp::SUBBYTES, Lo, {Value, NdVar::cst(0, 4)});
  const NdVar Shifted = S.makeTemp(8);
  S.emit(NdOp::INT_RIGHT, Shifted, {Value, NdVar::cst(32, 8)});
  const NdVar Hi = S.makeTemp(4);
  S.emit(NdOp::SUBBYTES, Hi, {Shifted, NdVar::cst(0, 4)});
  if (TargetArch == Arch::X64) {
    S.emit(NdOp::INT_ZEXT, NdVar::reg(x86reg::RAX, 8), {Lo});
    S.emit(NdOp::INT_ZEXT, NdVar::reg(x86reg::RDX, 8), {Hi});
  } else {
    S.emit(NdOp::COPY, NdVar::reg(x86reg::RAX, 4), {Lo});
    S.emit(NdOp::COPY, NdVar::reg(x86reg::RDX, 4), {Hi});
  }
}

} // namespace

bool X86Lifter::liftExt(LiftState &S, const cs_insn *Insn, const cs_x86 &X86) {
  if (liftVirtualization(*this, S, Insn, X86))
    return true;
  unsigned InsnId = Insn->id;
  auto LiftOuts = [&](Intrinsic Id, unsigned ElemSz) {
    const uint16_t AddrSz = S.AddressSize;
    bool Repeat = false;
    for (uint8_t Prefix : X86.prefix)
      Repeat |= Prefix == X86_PREFIX_REP || Prefix == X86_PREFIX_REPNE;
    if (Repeat) {
      liftRepState(*this, S, X86, Intrinsic::X86RepOutsState, ElemSz);
      return;
    }
    NdVar Count = NdVar::scalar(1, AddrSz);
    NdVar Df = NdVar::reg(x86reg::DF, 1);
    S.emitIntrinsic(Id, NdVar(),
                    {NdVar::reg(x86reg::RSI, AddrSz), Count,
                     NdVar::reg(x86reg::RDX, 2), Df},
                    NdMemoryOrdering::None, stringSourceAddressSpace(X86));

    NdVar Bytes = S.makeTemp(AddrSz);
    S.emit(NdOp::INT_MULT, Bytes, {Count, NdVar::scalar(ElemSz, AddrSz)});
    NdVar NegBytes = S.makeTemp(AddrSz);
    S.emit(NdOp::INT_SUB, NegBytes, {NdVar::scalar(0, AddrSz), Bytes});
    NdVar Delta = S.makeTemp(AddrSz);
    S.emit(NdOp::SELECT, Delta, {Df, NegBytes, Bytes});
    NdVar NewSi = S.makeTemp(AddrSz);
    S.emit(NdOp::INT_ADD, NewSi, {NdVar::reg(x86reg::RSI, AddrSz), Delta});
    S.emit(NdOp::COPY, NdVar::reg(x86reg::RSI, AddrSz), {NewSi});
  };
  auto LiftIns = [&](Intrinsic Id, unsigned ElemSz) {
    const uint16_t AddrSz = S.AddressSize;
    bool Repeat = false;
    for (uint8_t Prefix : X86.prefix)
      Repeat |= Prefix == X86_PREFIX_REP || Prefix == X86_PREFIX_REPNE;
    if (Repeat) {
      liftRepState(*this, S, X86, Intrinsic::X86RepInsState, ElemSz);
      return;
    }
    NdVar Count = NdVar::scalar(1, AddrSz);
    NdVar Df = NdVar::reg(x86reg::DF, 1);
    S.emitIntrinsic(Id, NdVar(),
                    {NdVar::reg(x86reg::RDI, AddrSz), Count,
                     NdVar::reg(x86reg::RDX, 2), Df});

    NdVar Bytes = S.makeTemp(AddrSz);
    S.emit(NdOp::INT_MULT, Bytes, {Count, NdVar::scalar(ElemSz, AddrSz)});
    NdVar NegBytes = S.makeTemp(AddrSz);
    S.emit(NdOp::INT_SUB, NegBytes, {NdVar::scalar(0, AddrSz), Bytes});
    NdVar Delta = S.makeTemp(AddrSz);
    S.emit(NdOp::SELECT, Delta, {Df, NegBytes, Bytes});
    NdVar NewDi = S.makeTemp(AddrSz);
    S.emit(NdOp::INT_ADD, NewDi, {NdVar::reg(x86reg::RDI, AddrSz), Delta});
    S.emit(NdOp::COPY, NdVar::reg(x86reg::RDI, AddrSz), {NewDi});
  };
  switch (InsnId) {

  // SYSENTER's target, stack and selectors belong to the explicit environment.
  // The terminal intrinsic is opaque until that owner supplies the live MSRs.
  case X86_INS_SYSENTER:
    S.emitVoidIntrinsic(Intrinsic::X86Sysenter, {});
    break;
  case X86_INS_RSM:
    // RSM still requires the complete SMM save-state environment.
    return false;

  // --- SYSEXIT / SYSRET (compat-mode syscall returns) ---
  case X86_INS_SYSEXIT:
    // SYSEXIT transfers to EDX with stack ECX; terminal, never resumes here.
    S.emitVoidIntrinsic(Intrinsic::Sysexitq, {NdVar::reg(x86reg::RDX, 4),
                                              NdVar::reg(x86reg::RCX, 4)});
    if (TargetArch == Arch::X64)
      compatibilityreturn::record(S);
    break;
  case X86_INS_SYSRET:
    // SYSRET transfers to ECX with EFLAGS from R11D; terminal.
    S.emitVoidIntrinsic(Intrinsic::Sysretq, {NdVar::reg(x86reg::RCX, 4),
                                             NdVar::reg(x86reg::R11, 4)});
    if (TargetArch == Arch::X64)
      compatibilityreturn::record(S);
    break;

  // --- INT1 (ICEBP) ---
  case X86_INS_INT1:
    S.emitIntrinsic(Intrinsic::Int1, NdVar());
    break;

  // --- CLI / STI ---
  case X86_INS_CLI:
  case X86_INS_STI:
    // CLI/STI only change IF; the default intrinsic output would clobber RAX.
    S.emitIntrinsic(InsnId == X86_INS_CLI ? Intrinsic::Cli : Intrinsic::Sti,
                    NdVar());
    break;

  // --- UD0 / UD1 ---
  // clang's trapping sanitizers raise #UD with `ud1 eax, [eax + kind]`
  // (llvm.ubsantrap), whose displacement names the check that failed: keep
  // it as the code the C writers print, as a breakpoint's.
  case X86_INS_UD0:
  case X86_INS_UD1: {
    const Intrinsic Id =
        InsnId == X86_INS_UD0 ? Intrinsic::Ud0 : Intrinsic::Ud1;
    if (Id == Intrinsic::Ud0 && TargetArch == Arch::X64) {
      std::array<uint8_t, x86::kMaxInstructionLen> Bytes{};
      if (S.UD0Tail.Size > S.UD0Tail.Bytes.size() ||
          Insn->size + S.UD0Tail.Size > Bytes.size())
        return false;
      std::copy_n(Insn->bytes, Insn->size, Bytes.begin());
      std::copy_n(S.UD0Tail.Bytes.begin(), S.UD0Tail.Size,
                  Bytes.begin() + Insn->size);
      const auto Encoding =
          X86UD0Encoding::fromBytes(Bytes.data(), Insn->size + S.UD0Tail.Size);
      if (!Encoding)
        return false;
      if (Encoding->Size == X86PagedCode64UD0OpcodeBytes)
        S.emitVoidIntrinsic(Id, {});
      else
        S.emitVoidIntrinsic(Id, {NdVar::scalar(Encoding->Size, 4),
                                 NdVar::scalar(Encoding->Low, 8),
                                 NdVar::scalar(Encoding->High, 8)});
      break;
    }
    const bool SanitizerForm =
        X86.op_count == 2 && X86.operands[0].type == X86_OP_REG &&
        X86.operands[0].reg == X86_REG_EAX &&
        X86.operands[1].type == X86_OP_MEM &&
        X86.operands[1].mem.base == X86_REG_EAX &&
        X86.operands[1].mem.index == X86_REG_INVALID &&
        X86.operands[1].mem.segment == X86_REG_INVALID &&
        X86.operands[1].mem.disp >= 0 && X86.operands[1].mem.disp <= 0xFF;
    if (SanitizerForm)
      S.emitIntrinsic(
          Id, NdVar(),
          {NdVar::cst(static_cast<uint64_t>(X86.operands[1].mem.disp), 1)});
    else
      S.emitIntrinsic(Id, NdVar());
    break;
  }

  // --- INSD / OUTSD ---
  case X86_INS_INSD:
    LiftIns(Intrinsic::Insd, 4);
    break;
  case X86_INS_OUTSD:
    LiftOuts(Intrinsic::Outsd, 4);
    break;

  // ========================================================================
  // Port I/O — IN/OUT.  Capture the port (imm8 const, or DX register) and the
  // accumulator (AL/AX/EAX, size from the operand) so codegen can re-emit a
  // valid `in`/`out`.  A bare `in`/`out` is rejected (too few operands).
  // ========================================================================
  case X86_INS_IN: {
    // in acc, port   — read I/O port into the accumulator (value-producing).
    uint16_t Sz = (X86.op_count >= 1 && X86.operands[0].type == X86_OP_REG)
                      ? static_cast<uint16_t>(X86.operands[0].size)
                      : 4;
    if (Sz != 1 && Sz != 2 && Sz != 4)
      Sz = 4;
    NdVar Port =
        (X86.op_count >= 2 && X86.operands[1].type == X86_OP_IMM)
            ? NdVar::cst(static_cast<uint64_t>(X86.operands[1].imm) & 0xFF, 1)
            : NdVar::reg(x86reg::RDX, 2);
    S.emitIntrinsic(Intrinsic::In, NdVar::reg(x86reg::RAX, Sz), {Port});
    break;
  }
  case X86_INS_OUT: {
    // out port, acc  — write the accumulator to an I/O port (side-effect).
    uint16_t Sz = (X86.op_count >= 2 && X86.operands[1].type == X86_OP_REG)
                      ? static_cast<uint16_t>(X86.operands[1].size)
                      : 4;
    if (Sz != 1 && Sz != 2 && Sz != 4)
      Sz = 4;
    NdVar Port =
        (X86.op_count >= 1 && X86.operands[0].type == X86_OP_IMM)
            ? NdVar::cst(static_cast<uint64_t>(X86.operands[0].imm) & 0xFF, 1)
            : NdVar::reg(x86reg::RDX, 2);
    S.emitIntrinsic(Intrinsic::Out, NdVar(),
                    {Port, NdVar::reg(x86reg::RAX, Sz)});
    break;
  }

  // ========================================================================
  // Descriptor-table loads/stores + INVLPG — capture the memory-address
  // operand as an instruction-owned access. Retain the legacy 16-bit
  // descriptor-table operand size independently of effective-address size.
  // ========================================================================
  case X86_INS_LGDT:
  case X86_INS_LIDT:
  case X86_INS_SGDT:
  case X86_INS_SIDT:
  case X86_INS_INVLPG: {
    Intrinsic Id;
    switch (InsnId) {
    case X86_INS_LGDT:
      Id = Intrinsic::Lgdt;
      break;
    case X86_INS_LIDT:
      Id = Intrinsic::Lidt;
      break;
    case X86_INS_SGDT:
      Id = Intrinsic::Sgdt;
      break;
    case X86_INS_SIDT:
      Id = Intrinsic::Sidt;
      break;
    default:
      Id = Intrinsic::Invlpg;
      break;
    }
    if (TargetArch == Arch::X86 && X86.prefix[2] == 0x66) {
      switch (Id) {
      case Intrinsic::Lgdt:
        Id = Intrinsic::X86Lgdt16;
        break;
      case Intrinsic::Lidt:
        Id = Intrinsic::X86Lidt16;
        break;
      case Intrinsic::Sgdt:
        Id = Intrinsic::X86Sgdt16;
        break;
      case Intrinsic::Sidt:
        Id = Intrinsic::X86Sidt16;
        break;
      default:
        break;
      }
    }
    if (X86.op_count < 1 || !S.emitMemoryIntrinsic(Id, X86.operands[0]))
      return false;
    break;
  }

  // ========================================================================
  // r/m16 system-register loads/stores: LLDT/LTR/LMSW read r/m16, while the
  // memory forms of SLDT/STR/SMSW write 16 bits.  Their register-destination
  // forms retain the decoded width, including native undefined upper SMSW
  // result bits; a narrow read followed by zero extension is not equivalent.  A
  // memory base is captured as an 8-byte pointer input; a register destination
  // becomes the INTRINSIC output.
  // ========================================================================
  case X86_INS_LLDT:
  case X86_INS_LTR:
  case X86_INS_LMSW:
  case X86_INS_SLDT:
  case X86_INS_STR:
  case X86_INS_SMSW: {
    Intrinsic Id;
    switch (InsnId) {
    case X86_INS_LLDT:
      Id = Intrinsic::Lldt;
      break;
    case X86_INS_LTR:
      Id = Intrinsic::Ltr;
      break;
    case X86_INS_LMSW:
      Id = Intrinsic::Lmsw;
      break;
    case X86_INS_SLDT:
      Id = Intrinsic::Sldt;
      break;
    case X86_INS_STR:
      Id = Intrinsic::Str;
      break;
    default:
      Id = Intrinsic::Smsw;
      break;
    }
    bool IsStore = (InsnId == X86_INS_SLDT || InsnId == X86_INS_STR ||
                    InsnId == X86_INS_SMSW);
    if (X86.op_count >= 1 && X86.operands[0].type == X86_OP_MEM) {
      if (!S.emitMemoryIntrinsic(Id, X86.operands[0]))
        return false;
    } else if (X86.op_count >= 1 && X86.operands[0].type == X86_OP_REG) {
      auto RI = mapCapstoneReg(static_cast<x86_reg>(X86.operands[0].reg));
      if (IsStore)
        S.emitIntrinsic(Id, NdVar::reg(RI.Offset, RI.Size), {});
      else
        S.emitIntrinsic(Id, NdVar(), {NdVar::reg(RI.Offset, 2)});
    } else {
      return false;
    }
    break;
  }

  // ========================================================================
  // Privileged / system instructions — I/O, MSRs, virtualization, etc.
  // ========================================================================
  case X86_INS_OUTSB:
    LiftOuts(Intrinsic::Outsb, 1);
    break;
  case X86_INS_OUTSW:
    LiftOuts(Intrinsic::Outsw, 2);
    break;
  case X86_INS_INSB:
    LiftIns(Intrinsic::Insb, 1);
    break;
  case X86_INS_INSW:
    LiftIns(Intrinsic::Insw, 2);
    break;
  // INVPCID retains its complete architectural inputs in one opaque effect.
  // In particular, do not emit an ordinary LOAD for the m128 descriptor: its
  // page fault follows feature, privilege, type and descriptor checks owned by
  // an authenticated architectural execution environment.
  case X86_INS_INVPCID: {
    // In 64-bit mode the type operand is always read as a 64-bit register;
    // a disassembler may still print its 32-bit name.
    const uint16_t TypeSize = TargetArch == Arch::X64   ? uint16_t{8}
                              : TargetArch == Arch::X86 ? uint16_t{4}
                                                        : uint16_t{0};
    if (TypeSize == 0 || X86.op_count != 2 ||
        X86.operands[0].type != X86_OP_REG ||
        (X86.operands[0].size != TypeSize &&
         !(TargetArch == Arch::X64 && X86.operands[0].size == 4)) ||
        X86.operands[1].type != X86_OP_MEM || X86.operands[1].size != 16)
      return false;
    const cs_x86_op &Descriptor = X86.operands[1];

    // The invalidation environment, rather than ordinary LowIR, owns every
    // check and fault associated with the m128 descriptor, so the descriptor
    // stays an address input and is never loaded.  A native-width base-only
    // address is used directly; a displaced or indexed one is computed first
    // with pure address arithmetic, which cannot fault or be observed.
    // Relocated, ambiguous-GOT and address-size-overridden forms still fail
    // closed.
    if (S.AddressSize != TypeSize ||
        (TargetArch == Arch::X86 &&
         Descriptor.mem.segment != X86_REG_INVALID) ||
        S.RelocatedDisplacement || S.HasAmbiguousI386GOTOFFDisplacement ||
        Descriptor.mem.base == X86_REG_INVALID ||
        Descriptor.mem.base == X86_REG_RIP ||
        Descriptor.mem.base == X86_REG_EIP)
      return false;
    const bool BaseOnly = X86.encoding.disp_offset == 0 &&
                          X86.encoding.disp_size == 0 && X86.disp == 0 &&
                          Descriptor.mem.index == X86_REG_INVALID &&
                          Descriptor.mem.disp == 0;
    NdVar Address;
    if (BaseOnly && TypeSize == 8) {
      const RegInfo DescriptorBase =
          mapCapstoneReg(static_cast<x86_reg>(Descriptor.mem.base));
      if (DescriptorBase.Size != 8)
        return false;
      Address = NdVar::reg(DescriptorBase.Offset, DescriptorBase.Size);
    } else {
      Address = S.computeEA(Descriptor, /*ForMemoryAccess=*/false);
      if (!(Address.isReg() || Address.isTemp()) || Address.Size != 8)
        return false;
    }

    RegInfo TypeReg = mapCapstoneReg(static_cast<x86_reg>(X86.operands[0].reg));
    if (TypeReg.Size == 4 && TargetArch == Arch::X64)
      TypeReg.Size = 8;
    const NdVar Type = NdVar::reg(TypeReg.Offset, TypeReg.Size);
    if (TypeReg.Offset == 0xFFFF || Type.Size != TypeSize)
      return false;
    S.emitIntrinsic(
        Intrinsic::X86Invalidate, NdVar(),
        {Address,
         NdVar::scalar(static_cast<uint64_t>(X86InvalidateKind::Invpcid), 1),
         Type},
        NdMemoryOrdering::None, LiftState::memoryAddressSpace(Descriptor));
    break;
  }
  // Explicit-operand MSR forms retain their exact encoding family so an
  // authenticated executor can apply the correct feature, privilege, bitmap,
  // interception, and exception-order rules. The legacy operand-free RDMSR
  // remains on its original intrinsic.
  case X86_INS_RDMSR:
    if (X86.op_count == 0) {
      // ECX selects the MSR; its 64-bit value lands in EDX:EAX. In 64-bit
      // mode the 32-bit writes zero-extend into RAX/RDX.
      const NdVar Value = S.makeTemp(8);
      S.emitIntrinsic(Intrinsic::Rdmsr, Value, {NdVar::reg(x86reg::RCX, 4)});
      writeEdxEax(S, TargetArch, Value);
      break;
    }
    [[fallthrough]];
  case X86_INS_WRMSRNS:
    if (InsnId == X86_INS_WRMSRNS && X86.op_count == 0)
      return liftSystemState(*this, S, Insn, X86);
    [[fallthrough]];
  case X86_INS_URDMSR:
  case X86_INS_UWRMSR: {
    const std::optional<X86MsrAccessKind> Kind =
        classifyExplicitMsr(Insn, X86, TargetArch);
    if (!Kind)
      return false;

    const bool Write = x86MsrAccessIsWrite(*Kind);
    const bool ImmediateForm = x86MsrAccessHasImmediateSelector(*Kind);
    const cs_x86_op &SelectorOperand = X86.operands[Write ? 0 : 1];
    const NdVar Selector =
        ImmediateForm
            ? NdVar::scalar(static_cast<uint32_t>(SelectorOperand.imm), 4)
            : operandRead(S, SelectorOperand);
    const NdVar KindValue = NdVar::scalar(static_cast<uint64_t>(*Kind), 1);
    if (Write) {
      const NdVar Value = operandRead(S, X86.operands[1]);
      S.emitIntrinsic(Intrinsic::X86MsrAccess, NdVar(),
                      {KindValue, Selector, Value});
    } else {
      const RegInfo Destination =
          mapCapstoneReg(static_cast<x86_reg>(X86.operands[0].reg));
      S.emitIntrinsic(Intrinsic::X86MsrAccess,
                      NdVar::reg(Destination.Offset, Destination.Size),
                      {KindValue, Selector});
    }
    break;
  }
  case X86_INS_WRMSR: {
    // ECX selects the MSR; EDX:EAX is the value written.
    const NdVar Value = S.makeTemp(8);
    S.emit(NdOp::CONCAT, Value,
           {NdVar::reg(x86reg::RDX, 4), NdVar::reg(x86reg::RAX, 4)});
    S.emitIntrinsic(Intrinsic::Wrmsr, NdVar(),
                    {NdVar::reg(x86reg::RCX, 4), Value});
    break;
  }
  // RDPMC reads the performance counter ECX selects into EDX:EAX.
  case X86_INS_RDPMC: {
    const NdVar Value = S.makeTemp(8);
    S.emitIntrinsic(Intrinsic::Rdpmc, Value, {NdVar::reg(x86reg::RCX, 4)});
    writeEdxEax(S, TargetArch, Value);
    break;
  }

  case SerializeId:
    if (Insn->size != 3 || Insn->bytes[0] != 0x0f || Insn->bytes[1] != 0x01 ||
        Insn->bytes[2] != 0xe8 || X86.op_count)
      return false;
    S.emitVoidIntrinsic(Intrinsic::X86Serialize);
    break;

  // The opcode does not identify a hypervisor ABI. Even Hyper-V rep/fast
  // calls can update registers beyond RAX. Explicit continuations must bind
  // the actual environment before projecting inputs, outputs or preservation.
  case X86_INS_VMCALL:
  case X86_INS_VMMCALL:
    return false;

  // VERR/VERW set ZF when the selector names a segment readable or writable
  // at the current privilege; nothing else changes.  VERW also flushes the
  // buffers the MDS mitigations rely on, so it stays even when ZF is dead.
  case X86_INS_VERR:
  case X86_INS_VERW: {
    const Intrinsic Id =
        InsnId == X86_INS_VERR ? Intrinsic::Verr : Intrinsic::Verw;
    const NdVar Zf = NdVar::reg(x86reg::ZF, 1);
    if (X86.op_count < 1)
      return false;
    if (X86.operands[0].type == X86_OP_MEM) {
      if (!S.emitMemoryIntrinsic(Id, X86.operands[0], {}, Zf))
        return false;
    } else if (X86.operands[0].type == X86_OP_REG) {
      const RegInfo Selector =
          mapCapstoneReg(static_cast<x86_reg>(X86.operands[0].reg));
      S.emitIntrinsic(Id, Zf, {NdVar::reg(Selector.Offset, 2)});
    } else {
      return false;
    }
    break;
  }

  // MONITOR arms address monitoring at RAX with the extensions in ECX and
  // the hints in EDX; MWAIT waits with the hints in EAX and the extensions
  // in ECX.  The AMD X forms add an EBX timer to MWAITX.
  case X86_INS_MONITOR:
  case X86_INS_MONITORX: {
    const uint16_t AddressSize = TargetArch == Arch::X64 ? 8 : 4;
    S.emitIntrinsic(InsnId == X86_INS_MONITOR ? Intrinsic::Monitor
                                              : Intrinsic::Monitorx,
                    NdVar(),
                    {NdVar::reg(x86reg::RAX, AddressSize),
                     NdVar::reg(x86reg::RCX, 4), NdVar::reg(x86reg::RDX, 4)});
    break;
  }
  case X86_INS_MWAIT:
    S.emitIntrinsic(Intrinsic::Mwait, NdVar(),
                    {NdVar::reg(x86reg::RAX, 4), NdVar::reg(x86reg::RCX, 4)});
    break;
  case X86_INS_MWAITX:
    S.emitIntrinsic(Intrinsic::Mwaitx, NdVar(),
                    {NdVar::reg(x86reg::RAX, 4), NdVar::reg(x86reg::RCX, 4),
                     NdVar::reg(x86reg::RBX, 4)});
    break;

  // XSETBV writes EDX:EAX to the extended control register ECX selects.
  case X86_INS_XSETBV: {
    const NdVar Value = S.makeTemp(8);
    S.emit(NdOp::CONCAT, Value,
           {NdVar::reg(x86reg::RDX, 4), NdVar::reg(x86reg::RAX, 4)});
    S.emitIntrinsic(Intrinsic::Xsetbv, NdVar(),
                    {NdVar::reg(x86reg::RCX, 4), Value});
    break;
  }

  // RDRAND/RDSEED load a random value and set CF when one was available,
  // clearing OF, SF, ZF, AF and PF.  The intrinsic returns the value with
  // the success byte above it.
  case X86_INS_RDRAND:
  case X86_INS_RDSEED: {
    if (X86.op_count < 1 || X86.operands[0].type != X86_OP_REG)
      return false;
    const NdVar Dst = operandWrite(X86.operands[0]);
    if (Dst.Size != 2 && Dst.Size != 4 && Dst.Size != 8)
      return false;
    const NdVar Pair = S.makeTemp(2 * Dst.Size);
    S.emitIntrinsic(InsnId == X86_INS_RDRAND ? Intrinsic::Rdrand
                                             : Intrinsic::Rdseed,
                    Pair, {NdVar::scalar(Dst.Size, 1)});
    S.emit(NdOp::SUBBYTES, Dst, {Pair, NdVar::cst(0, 4)});
    const NdVar Success = S.makeTemp(1);
    S.emit(NdOp::SUBBYTES, Success, {Pair, NdVar::cst(Dst.Size, 4)});
    S.emit(NdOp::INT_NOTEQUAL, NdVar::reg(x86reg::CF, 1),
           {Success, NdVar::scalar(0, 1)});
    for (uint64_t Flag :
         {x86reg::OF, x86reg::SF, x86reg::ZF, x86reg::AF, x86reg::PF})
      S.emit(NdOp::COPY, NdVar::reg(Flag, 1), {NdVar::scalar(0, 1)});
    break;
  }

  case X86_INS_XBEGIN:
  case X86_INS_XABORT:
  case X86_INS_XEND:
  case X86_INS_XTEST:
    return liftTransactions(*this, S, Insn, X86);

  case X86_INS_RDPID:
  case X86_INS_CLUI:
  case X86_INS_STUI:
  case X86_INS_TESTUI:
  case X86_INS_SENDUIPI:
  case X86_INS_LKGS:
  case X86_INS_HRESET:
  case X86_INS_INVLPGB:
  case X86_INS_TLBSYNC:
  case X86_INS_RDMSRLIST:
  case X86_INS_WRMSRLIST:
  case X86_INS_RDFSBASE:
  case X86_INS_RDGSBASE:
  case X86_INS_WRFSBASE:
  case X86_INS_WRGSBASE:
  case X86_INS_LAR:
  case X86_INS_LSL:
  case X86_INS_ARPL:
  case X86_INS_CLTS:
  case X86_INS_TPAUSE:
  case X86_INS_UMONITOR:
  case X86_INS_UMWAIT:
  case X86_INS_SKINIT:
    return liftSystemState(*this, S, Insn, X86);

  case X86_INS_ENCLS:
  case X86_INS_ENCLV:
    return liftSgx(*this, S, Insn, X86);

  case X86_INS_GETSEC:
  case X86_INS_ENCLU:
    return liftBoundedLeaf(*this, S, Insn, X86);

  // Machine transitions need a complete-state continuation contract.
  case X86_INS_VMRUN:
    return false;

  // These change processor state only; none of them produces a value, so
  // RAX keeps what it held.
  case X86_INS_HLT:
  case X86_INS_INVD:
  case X86_INS_WBINVD:
  case X86_INS_SWAPGS: {
    const Intrinsic Id = InsnId == X86_INS_HLT      ? Intrinsic::Hlt
                         : InsnId == X86_INS_INVD   ? Intrinsic::Invd
                         : InsnId == X86_INS_WBINVD ? Intrinsic::Wbinvd
                                                    : Intrinsic::Swapgs;
    S.emitIntrinsic(Id, NdVar());
    break;
  }

  case X86_INS_XSAVE:
  case X86_INS_XSAVEC:
  case X86_INS_XSAVES:
  case X86_INS_XSAVEOPT:
  case X86_INS_XRSTOR:
  case X86_INS_XRSTORS: {
    Intrinsic Id = Intrinsic::Xsave;
    switch (InsnId) {
    case X86_INS_XSAVEC:
      Id = Intrinsic::Xsavec;
      break;
    case X86_INS_XSAVES:
      Id = Intrinsic::Xsaves;
      break;
    case X86_INS_XSAVEOPT:
      Id = Intrinsic::Xsaveopt;
      break;
    case X86_INS_XRSTOR:
      Id = Intrinsic::Xrstor;
      break;
    case X86_INS_XRSTORS:
      Id = Intrinsic::Xrstors;
      break;
    default:
      break;
    }
    if (X86.op_count < 1 ||
        !S.emitMemoryIntrinsic(
            Id, X86.operands[0],
            {NdVar::reg(x86reg::RAX, 4), NdVar::reg(x86reg::RDX, 4)}))
      return false;
    break;
  }

  default:
    return liftExtBMI(*this, S, Insn);
  }
  return true;
}

} // namespace neverd

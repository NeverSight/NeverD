//===- X86LiftSystem.cpp - x86/x64 trap, serializing and system-call lifter
//-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Instructions that are not string operations but share the
/// string dispatcher: the INT3/UD2 traps, CPUID/XGETBV and the
/// timestamp counters, PAUSE, the LFENCE/SFENCE/MFENCE barriers,
/// the CLFLUSH/PREFETCH cache hints, and the SYSCALL/INT system
/// call entries.
///
//===----------------------------------------------------------------------===//

#include "X86LiftDetail.h"

#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/lift/X86/X86Lifter.h"

#include <iterator>

#define DEBUG_TYPE "neverd-lift-x86"

namespace neverd {

bool liftSystem(X86Lifter &L, X86Lifter::LiftState &S, const cs_insn *Insn,
                const cs_x86 &X86) {
  unsigned InsnId = Insn->id;
  switch (InsnId) {

  // --- Privileged / synchronization / debugger-trap instructions ---
  case X86_INS_INT3:
  case X86_INS_UD2:
  case X86_INS_CPUID:
  case X86_INS_XGETBV:
  case X86_INS_RDTSC:
  case X86_INS_RDTSCP:
  case X86_INS_PAUSE:
  case X86_INS_MFENCE:
  case X86_INS_LFENCE:
  case X86_INS_SFENCE:
  case X86_INS_CLFLUSH:
  case X86_INS_PREFETCH:
  case X86_INS_PREFETCHT0:
  case X86_INS_PREFETCHT1:
  case X86_INS_PREFETCHT2:
  case X86_INS_PREFETCHNTA: {
    Intrinsic Id = Intrinsic::None;
    std::vector<std::pair<uint64_t, uint16_t>> Writes;
    std::vector<NdVar> ExtraInputs;
    NdMemoryAddressSpace MemoryAddressSpace = NdMemoryAddressSpace::Default;
    switch (InsnId) {
    case X86_INS_INT3:
      Id = Intrinsic::Int3;
      break;
    case X86_INS_UD2:
      Id = Intrinsic::Ud2;
      break;
    case X86_INS_CPUID:
      Id = Intrinsic::Cpuid;
      Writes = {{x86reg::RAX, 4},
                {x86reg::RBX, 4},
                {x86reg::RCX, 4},
                {x86reg::RDX, 4}};
      ExtraInputs = {NdVar::reg(x86reg::RAX, 4), NdVar::reg(x86reg::RCX, 4)};
      break;
    case X86_INS_RDTSC:
      Id = Intrinsic::Rdtsc;
      Writes = {{x86reg::RAX, 4}, {x86reg::RDX, 4}};
      break;
    case X86_INS_XGETBV:
      Id = Intrinsic::Xgetbv;
      Writes = {{x86reg::RAX, 4}, {x86reg::RDX, 4}};
      ExtraInputs = {NdVar::reg(x86reg::RCX, 4)};
      break;
    case X86_INS_PAUSE:
      Id = Intrinsic::Pause;
      break;
    case X86_INS_MFENCE:
      Id = Intrinsic::Mfence;
      break;
    case X86_INS_LFENCE:
      Id = Intrinsic::Lfence;
      break;
    case X86_INS_SFENCE:
      Id = Intrinsic::Sfence;
      break;
    case X86_INS_RDTSCP:
      Id = Intrinsic::Rdtscp;
      Writes = {{x86reg::RAX, 4}, {x86reg::RDX, 4}, {x86reg::RCX, 4}};
      break;
    case X86_INS_CLFLUSH:
      Id = Intrinsic::Clflush;
      if (X86.op_count >= 1 && X86.operands[0].type == X86_OP_MEM) {
        MemoryAddressSpace = S.memoryAddressSpace(X86.operands[0]);
        ExtraInputs = {S.computeEA(X86.operands[0])};
      } else
        return false;
      break;
    default:
      switch (InsnId) {
      case X86_INS_PREFETCHT0:
        Id = Intrinsic::PrefetchT0;
        break;
      case X86_INS_PREFETCHT1:
        Id = Intrinsic::PrefetchT1;
        break;
      case X86_INS_PREFETCHT2:
        Id = Intrinsic::PrefetchT2;
        break;
      case X86_INS_PREFETCHNTA:
        Id = Intrinsic::PrefetchNta;
        break;
      default:
        Id = Intrinsic::Prefetch;
        break;
      }
      if (X86.op_count >= 1 && X86.operands[0].type == X86_OP_MEM) {
        MemoryAddressSpace = S.memoryAddressSpace(X86.operands[0]);
        ExtraInputs = {S.computeEA(X86.operands[0])};
      } else
        return false;
      break;
    }
    {
      LowOp LOp;
      LOp.Opcode = NdOp::INTRINSIC;
      LOp.MemoryAddressSpace = MemoryAddressSpace;
      LOp.Addr = S.Addr;
      LOp.Seq = S.Seq++;
      // A value-producing intrinsic (CPUID/RDTSC/XGETBV) carries its primary
      // result in RAX; a side-effect-only one (a fence / prefetch / trap, with
      // no Writes) carries NO output, so SSA never bumps RAX for it.  A bare
      // RAX destination on a void fence would shadow a live RAX (mirrors the
      // ARM `dmb` self-loop bug) with the op's never-assigned, zero-defaulted
      // output.
      // The carrier is a register, not the combined width of the
      // results below. On i386 an eight-byte EAX would be evidence for
      // an unrelated EDX:EAX integer return, even on scalar exits.
      LOp.Output =
          Writes.empty()
              ? NdVar()
              : NdVar::reg(x86reg::RAX, L.targetArch() == Arch::X64 ? 8 : 4);
      LOp.addInput(NdVar::cst(static_cast<uint64_t>(Id), 2));
      for (auto &V : ExtraInputs)
        LOp.addInput(V);
      S.Ops.push_back(LOp);
    }
    for (auto &[RegOff, Sz] : Writes) {
      NdVar Tmp = S.makeTemp(Sz);
      S.emit(NdOp::COPY, NdVar::reg(RegOff, Sz), {Tmp});
    }
    break;
  }

  // --- SYSCALL / INT ---
  case X86_INS_SYSCALL: {
    if (L.targetArch() != Arch::X64)
      return false;
    if (L.syscallConvention() == X86Lifter::SyscallConvention::WindowsNT) {
      // The NT system service convention: EAX holds the service number and
      // R10, RDX, R8, R9 the first four arguments (R10, since SYSCALL itself
      // overwrites RCX); later arguments are on the stack.  The handler
      // returns the status in RAX and may change every volatile register.
      NdVar Result = S.makeTemp(48);
      S.emitIntrinsic(Intrinsic::X64WindowsSyscall, Result,
                      {NdVar::reg(x86reg::RAX, 8), NdVar::reg(x86reg::R10, 8),
                       NdVar::reg(x86reg::RDX, 8), NdVar::reg(x86reg::R8, 8),
                       NdVar::reg(x86reg::R9, 8)});
      const uint64_t Returned[] = {x86reg::RAX, x86reg::R11, x86reg::RDX,
                                   x86reg::R8,  x86reg::R9,  x86reg::R10};
      for (unsigned Index = 0; Index < std::size(Returned); ++Index)
        S.emit(NdOp::SUBBYTES, NdVar::reg(Returned[Index], 8),
               {Result, NdVar::scalar(8 * Index, 8)});
      // SYSRET resumes at RCX, the instruction after SYSCALL.
      S.emit(NdOp::COPY, NdVar::reg(x86reg::RCX, 8),
             {NdVar::codeAddress(Insn->address + Insn->size, 8)});
      break;
    }
    // Keep all six syscall argument registers live through SSA. Pack pairs
    // to fit the LowIR intrinsic operand limit without implicit register reads.
    NdVar DxSi = S.makeTemp(16);
    S.emit(NdOp::CONCAT, DxSi,
           {NdVar::reg(x86reg::RDX, 8), NdVar::reg(x86reg::RSI, 8)});
    NdVar R8R10 = S.makeTemp(16);
    S.emit(NdOp::CONCAT, R8R10,
           {NdVar::reg(x86reg::R8, 8), NdVar::reg(x86reg::R10, 8)});
    NdVar Result = S.makeTemp(16);
    S.emitIntrinsic(Intrinsic::X64Syscall, Result,
                    {NdVar::reg(x86reg::RAX, 8), NdVar::reg(x86reg::RDI, 8),
                     DxSi, R8R10, NdVar::reg(x86reg::R9, 8)});
    S.emit(NdOp::SUBBYTES, NdVar::reg(x86reg::RAX, 8),
           {Result, NdVar::scalar(0, 8)});
    S.emit(NdOp::SUBBYTES, NdVar::reg(x86reg::R11, 8),
           {Result, NdVar::scalar(8, 8)});
    // Linux's normal user return resumes at the instruction after SYSCALL.
    // Preserve the source code address, as for other lifted PC materialization.
    S.emit(NdOp::COPY, NdVar::reg(x86reg::RCX, 8),
           {NdVar::codeAddress(Insn->address + Insn->size, 8)});
    break;
  }
  case X86_INS_INT: {
    if (InsnId == X86_INS_INT && X86.op_count >= 1 &&
        X86.operands[0].type == X86_OP_IMM && X86.operands[0].imm == 3) {
      // The long encoding has the same void, zero-argument contract as CC.
      S.emitVoidIntrinsic(Intrinsic::Int3);
      break;
    }
    if (InsnId == X86_INS_INT && X86.op_count >= 1 &&
        X86.operands[0].type == X86_OP_IMM) {
      const uint64_t Vector = static_cast<uint64_t>(X86.operands[0].imm) & 0xFF;
      if (Vector == 0x2D && L.targetArch() == Arch::X64) {
        // x64 Windows debug service (DebugPrint, DebugPrompt, ...): EAX holds
        // the service code, RCX/RDX/R8/R9 its arguments; the status comes
        // back in RAX.  The input order is x86DebugServiceRegisters().
        S.emitIntrinsic(Intrinsic::DebugService, NdVar::reg(x86reg::RAX, 8),
                        {NdVar::reg(x86reg::RAX, 8), NdVar::reg(x86reg::RCX, 8),
                         NdVar::reg(x86reg::RDX, 8), NdVar::reg(x86reg::R8, 8),
                         NdVar::reg(x86reg::R9, 8)});
      } else if (Vector == 0x2C) {
        // `int 0x2c` is MSVC's `__int2c()` (assertion failure); it returns
        // no value in RAX.
        S.emitVoidIntrinsic(Intrinsic::IntN, {NdVar::cst(Vector, 1)});
      } else if (Vector == 0x29) {
        // Windows `int 0x29` is `__fastfail(ecx)`; it does not return a value
        // in RAX.
        S.emitVoidIntrinsic(Intrinsic::IntN, {NdVar::cst(Vector, 1),
                                              NdVar::reg(x86reg::RCX, 4)});
      } else {
        S.emitIntrinsic(
            Intrinsic::IntN,
            NdVar::reg(x86reg::RAX, L.targetArch() == Arch::X64 ? 8 : 4),
            {NdVar::cst(Vector, 1)});
      }
    } else {
      S.emitIntrinsic(Intrinsic::IntN);
    }
    break;
  }

  default:
    return false;
  }
  return true;
}

} // namespace neverd

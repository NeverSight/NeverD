//===- X86Decoder.cpp - x86 decoder support ------------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// x86 handle reuse, decode normalization and lifter state adapters.
///
//===----------------------------------------------------------------------===//

#include "../DecoderDetail.h"
#include "X86ScanAdapter.h"

#include "neverd/decode/Decoder.h"
#include "neverd/decode/Limits.h"
#include "neverd/ir/X86/X86UndefinedOpcodeRules.h"
#include "neverd/ir/X86/X87Context.h"
#include "neverd/lift/X86/X86Lifter.h"
#include "neverd/loader/LinuxKernelTypes.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/ISAEncoding.h"

#include "capstone/capstone.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace neverd {
namespace decoder_detail {
namespace {
/// The x86 capstone handles decoders have closed, by mode.  Opening one
/// builds capstone's instruction tables for that handle anew, which a
/// decompile did for every decoder it opened: its run's, and each callee
/// graph's.  Beyond the tables, which depend on the mode alone, a handle
/// keeps nothing from one instruction to the next but the options a decoder
/// sets (detail and text), which take() returns to a new handle's.
class SpareX86Handles {
public:
  /// A closed handle of \p Mode as cs_open() with detail on leaves one, or
  /// 0 when none is spare.
  csh take(cs_mode Mode) {
    csh Handle = 0;
    {
      std::lock_guard<std::mutex> Lock(Mutex);
      for (size_t I = Handles.size(); I-- > 0;)
        if (Handles[I].first == Mode) {
          Handle = Handles[I].second;
          Handles.erase(Handles.begin() + static_cast<std::ptrdiff_t>(I));
          break;
        }
    }
    if (Handle) {
      cs_option(Handle, CS_OPT_DETAIL, CS_OPT_OFF);
      cs_option(Handle, CS_OPT_DETAIL, CS_OPT_ON);
      cs_option(Handle, CS_OPT_TEXT, CS_OPT_ON);
    }
    return Handle;
  }
  /// Keep \p Handle, of \p Mode, for a later decoder; close it when enough
  /// are spare.
  void give(cs_mode Mode, csh Handle) {
    {
      std::lock_guard<std::mutex> Lock(Mutex);
      if (Handles.size() < MaxSpare) {
        Handles.emplace_back(Mode, Handle);
        return;
      }
    }
    cs_close(&Handle);
  }

private:
  /// More than the decoders a decompile has open at once.
  static constexpr size_t MaxSpare = limits::decode::kDecoderMaxSpare;
  std::mutex Mutex;
  std::vector<std::pair<cs_mode, csh>> Handles;
};

/// Never destroyed: a decoder may close its handle after static destructors
/// have run.
SpareX86Handles &spareX86Handles() {
  static SpareX86Handles *Spare = new SpareX86Handles;
  return *Spare;
}

} // namespace

cs_mode x86HandleMode(Arch A) {
  return A == Arch::X64 ? CS_MODE_64 : CS_MODE_32;
}

csh takeX86Handle(cs_mode Mode) { return spareX86Handles().take(Mode); }

void releaseX86Handle(csh Handle, Arch A) {
  spareX86Handles().give(x86HandleMode(A), Handle);
}

bool isX86AlignmentNop(const DecodedInsn &Insn) {
  return Insn.Id == X86_INS_NOP;
}

} // namespace decoder_detail

size_t
Decoder::classifyX86Prefix(llvm::ArrayRef<uint8_t> Bytes, va_t Addr,
                           llvm::MutableArrayRef<uint32_t> Output) const {
  // One batch has one physical mode. End it at the next mode boundary,
  // even when the first instruction precedes the code32 entry.
  csh Scan = Handle;
  if (X86Code32 && Addr < X86Code64Start) {
    const bool Compat = inX86Code32(Addr);
    if (Compat)
      Scan = X86Code32->Handle;
    const va_t End = Compat ? X86Code64Start : X86Code32Start;
    if (End - Addr < Bytes.size())
      Bytes = Bytes.take_front(End - Addr);
  }
  return X86_scanNativeBatch(Scan, Bytes.data(), Bytes.size(), Addr,
                             Output.data(), Output.size())
      .count;
}

va_t Decoder::directX86CallTarget(llvm::ArrayRef<uint8_t> Bytes,
                                  va_t Addr) const {
  csh Scan = Handle;
  if (inX86Code32(Addr)) {
    if (Bytes.size() > X86Code64Start - Addr)
      return InvalidVA;
    Scan = X86Code32->Handle;
  }
  va_t Target;
  const uint16_t Length =
      X86_scanCallTarget(Scan, Bytes.data(), Bytes.size(), Addr, &Target);
  return Length && Length == Bytes.size() ? Target : InvalidVA;
}

void Decoder::configureX86For(const BinaryImage &Img) {
  if (!X86)
    return;
  X86Code32.reset();
  X86Code32Start = X86Code64Start = InvalidVA;
  X86->setLinuxKernel(Img.isELF() && isLinuxKernelTypeImage(Img));
  // A PE image runs on Windows, whose system service convention an x64
  // SYSCALL follows.
  X86->setSyscallConvention(Img.abiFormat() == BinaryFormat::COFF
                                ? X86Lifter::SyscallConvention::WindowsNT
                                : X86Lifter::SyscallConvention::Linux);
  // The calling convention also decides whether long double values cross
  // calls, and so who owns the x87 register stack.
  X86->setX87ContextOwnership(
      x87ContextOwnsStack(Img.Arch, Img.abiFormat(), Img.X87ContextOverride));

  if (!X86->isLinuxKernel() || !Img.ELFMetadata->XenPhysical32Entry)
    return;
  const auto Entry = *Img.ELFMetadata->XenPhysical32Entry;
  const auto *Sec = Img.getSectionFor(Entry.VirtualAddress);
  if (!Sec || !Sec->isExecutable() || Sec->Size != Sec->FileSz ||
      Sec->Size > InvalidVA - Sec->VA)
    return;
  const Segment *Load = Img.getSegmentFor(Entry.VirtualAddress);
  const uint64_t Prefix = Entry.VirtualAddress - Sec->VA;
  if (!Load || Sec->VA < Load->VA || Sec->FileOff < Load->FileOff ||
      Sec->VA - Load->VA != Sec->FileOff - Load->FileOff ||
      Sec->Size > Load->FileSz ||
      Sec->VA - Load->VA > Load->FileSz - Sec->Size ||
      Prefix > Entry.PhysicalAddress)
    return;
  const uint32_t TextPA = Entry.PhysicalAddress - Prefix;
  if (TargetArch == Arch::X86) {
    // Paging transitions can address the same linked text by PA or VA.
    X86->setKernelText(Sec->VA, TextPA, Sec->Size, Img.Arch);
    return;
  }
  // Prove the mode boundary by decoding a straight-line code32 prefix.
  // Its first control transfer must reload CS at the physical next PC.
  // Never search arbitrary long-mode bytes for an EA opcode.
  auto Compat = std::make_unique<Decoder>();
  if (!Compat->init(Arch::X86))
    return;
  const va_t End = Sec->VA + Sec->Size;
  for (va_t PC = Entry.VirtualAddress; PC < End;) {
    const size_t N = std::min<uint64_t>(x86::kMaxInstructionLen, End - PC);
    const auto *Bytes = Img.readVA(PC, N);
    DecodedInsn I;
    if (!Bytes || Compat->decodeOne(Bytes, N, PC, I) <= 0)
      return;
    PC += I.Size;
    if (I.Id == X86_INS_LJMP) {
      const auto Offset = PC - Entry.VirtualAddress;
      if (I.Size != 7 || Bytes[0] != 0xea || PC >= End ||
          Offset > UINT32_MAX - Entry.PhysicalAddress ||
          readLE<uint32_t>(Bytes + 1) != Entry.PhysicalAddress + Offset ||
          !(readLE<uint16_t>(Bytes + 5) & ~7u))
        return;
      Compat->setStrict(Strict);
      Compat->setDetail(Detail);
      Compat->setText(Text);
      Compat->X86->setLinuxKernel(true);
      Compat->X86->setKernelText(Sec->VA, TextPA, Sec->Size, Img.Arch);
      X86Code32Start = Entry.VirtualAddress;
      X86Code64Start = PC;
      X86Code32 = std::move(Compat);
      return;
    }
    const auto &Detail = *I.Raw->detail;
    for (unsigned J = 0; J < Detail.groups_count; ++J)
      if (Detail.groups[J] >= CS_GRP_JUMP && Detail.groups[J] <= CS_GRP_IRET)
        return;
    if (X86Lifter::isFunctionTerminator(I.Raw))
      return;
  }
}

void Decoder::setX87ContextOwnership(bool Owned) {
  if (X86)
    X86->setX87ContextOwnership(Owned);
}

void Decoder::recordX64UD0Tail(const uint8_t *Bytes, size_t Len,
                               DecodedInsn &Out) {
  const unsigned Extent = x86NativeUD0Size(Bytes, Len);
  if (Extent <= Out.Size || Extent - Out.Size > Out.UD0Tail.Bytes.size())
    return;
  Out.UD0Tail.Size = Extent - Out.Size;
  std::copy_n(Bytes + Out.Size, Out.UD0Tail.Size, Out.UD0Tail.Bytes.begin());
}

int Decoder::decodeX64LockedUD0ForLift(const uint8_t *Bytes, size_t Len,
                                       va_t Addr, DecodedInsn &Out) {
  // LOCK is illegal on UD0. Strict disassembly rejects it, but its fault is
  // still an executable instruction boundary. Authenticate the entire head
  // before using the operand-free UD0 detail for the lift.
  const auto Offset = x86PagedCode64UD0OpcodeOffset(Bytes, Len);
  if (!Offset || std::find(Bytes, Bytes + *Offset, 0xf0) == Bytes + *Offset ||
      decodeOne(Bytes + *Offset, X86PagedCode64UD0OpcodeBytes, Addr, Out) !=
          X86PagedCode64UD0OpcodeBytes ||
      Out.Id != X86_INS_UD0)
    return 0;
  Out.Size = *Offset + X86PagedCode64UD0OpcodeBytes;
  InsnBuf->size = Out.Size;
  std::copy_n(Bytes, Out.Size, InsnBuf->bytes);
  if (Detail && InsnBuf->detail) {
    auto &X = InsnBuf->detail->x86;
    for (unsigned I = 0; I < *Offset; ++I) {
      const uint8_t B = Bytes[I];
      if (B >= 0x40 && B <= 0x4f) {
        X.rex = B;
        continue;
      }
      X.rex = 0; // A later legacy prefix supersedes REX.
      switch (B) {
      case 0xf0:
      case 0xf2:
      case 0xf3:
        X.prefix[0] = B;
        break;
      case 0x66:
        X.prefix[2] = B;
        break;
      case 0x67:
        X.prefix[3] = B;
        X.addr_size = 4;
        break;
      default:
        X.prefix[1] = B; // Authenticated segment override.
      }
    }
  }
  recordX64UD0Tail(Bytes, Len, Out);
  return Out.Size;
}

bool Decoder::decodePrefixedX86Fence(const uint8_t *Bytes, size_t Len,
                                     va_t Addr) {
  if (!X86 || !Bytes || !InsnBuf)
    return false;

  const size_t PrefixLimit = std::min(Len, x86::kMaxInstructionLen);
  size_t PrefixCount = 0;
  while (PrefixCount < PrefixLimit && Bytes[PrefixCount] == 0x66)
    ++PrefixCount;
  if (PrefixCount == 0 || PrefixCount == PrefixLimit)
    return false;

  const uint8_t *Code = Bytes + PrefixCount;
  size_t Remaining = Len - PrefixCount;
  uint64_t InnerAddr = Addr + PrefixCount;
  if (!cs_disasm_iter(Handle, &Code, &Remaining, &InnerAddr, InsnBuf))
    return false;
  if (InsnBuf->id != X86_INS_LFENCE && InsnBuf->id != X86_INS_MFENCE &&
      InsnBuf->id != X86_INS_SFENCE)
    return false;

  const size_t InnerSize = InsnBuf->size;
  const size_t TotalSize = PrefixCount + InnerSize;
  if (TotalSize > x86::kMaxInstructionLen)
    return false;

  std::memmove(InsnBuf->bytes + PrefixCount, InsnBuf->bytes, InnerSize);
  std::memset(InsnBuf->bytes, 0x66, PrefixCount);
  InsnBuf->address = Addr;
  InsnBuf->size = static_cast<uint16_t>(TotalSize);
  return true;
}

bool Decoder::liftX64MemoryCallToLow(
    const DecodedInsn &Insn, std::vector<LowOp> &Ops,
    LowInstructionUndefinedEffects *UndefinedEffects,
    LowInstructionPreservedState *PreservedState) {
  if (PreservedState)
    *PreservedState = {};
  if (UndefinedEffects) {
    *UndefinedEffects = {};
    UndefinedEffects->Diagnostic =
        "instruction has no audited x64 memory-call projection";
  }
  return X86 && X86->liftX64MemoryCall(Insn.Raw, Ops, UndefinedEffects,
                                       PreservedState);
}

bool Decoder::liftX64MemoryJumpToLow(
    const DecodedInsn &Insn, std::vector<LowOp> &Ops,
    LowInstructionUndefinedEffects *UndefinedEffects,
    LowInstructionPreservedState *PreservedState) {
  if (PreservedState)
    *PreservedState = {};
  if (UndefinedEffects) {
    *UndefinedEffects = {};
    UndefinedEffects->Diagnostic =
        "instruction has no audited x64 memory-jump projection";
  }
  return X86 && X86->liftX64MemoryJump(Insn.Raw, Ops, UndefinedEffects,
                                       PreservedState);
}

int Decoder::getX86FpuTop() const { return X86 ? X86->getFpuTop() : 0; }

void Decoder::resetX86FpuState() {
  if (X86)
    X86->resetFpuState();
}

bool Decoder::x86FpuDidReset() const { return X86 && X86->fpuDidReset(); }

int Decoder::getX86RetPopBytes() const {
  return X86 ? X86->getRetPopBytes() : 0;
}

std::optional<I386GetPcOccurrence> Decoder::getX86GetPcOccurrence() const {
  return X86 ? X86->getLastGetPcOccurrence() : std::nullopt;
}

std::optional<RelocatedInstructionScalarOperandOccurrence>
Decoder::getX86ScalarOperandOccurrence() const {
  return X86 ? X86->getLastScalarOperandOccurrence() : std::nullopt;
}

std::optional<uint64_t>
Decoder::returnImmediate(const DecodedInsn &Insn) const {
  if (!Insn.Raw || !X86)
    return std::nullopt;
  return X86Lifter::returnImmediate(Insn.Raw);
}

va_t Decoder::pcRelCodeRefTarget(const DecodedInsn &Insn) const {
  if (!Insn.Raw)
    return InvalidVA;
  // Only x86/x64 has the relocation-free same-section `lea rip` address-of
  // form; AArch64/ARM materialize code addresses through relocations the loader
  // already records (adrp+add, GOTOFF, literal pool).
  if (X86)
    return X86Lifter::pcRelCodeRefTarget(Insn.Raw);
  return InvalidVA;
}

} // namespace neverd

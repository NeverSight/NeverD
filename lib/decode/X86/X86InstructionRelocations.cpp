//===- X86InstructionRelocations.cpp - x86 relocation fields -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Instruction relocation fields for X86.
///
//===----------------------------------------------------------------------===//

#include "../InstructionRelocationsDetail.h"

#include "neverd/Limits.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/DirectBranch.h"
#include "neverd/loader/ELF/PerCpuTemplate.h"
#include "neverd/loader/X86LinuxPatchSites.h"

#include <cstring>

namespace neverd {
namespace instruction_relocations_detail {
namespace {

/// In an image that runs at its link address, the displacement of a memory
/// operand that lands in a mapped segment, or in the image's own headers, is
/// that address, as a relocation would have said: `jmp *table(,%rdi,8)` and
/// `movzbl array(%rcx), %eax` index an object of the image.  A field offset
/// added to a pointer (`mov 8(,%rcx,8), %rax` on a packed pointer) lands in
/// no segment, the image being mapped above it, and stays a number.
/// RIP-relative operands and a plain `[disp]` are addresses for the lifter
/// already.
void addFixedImageDisplacement(const BinaryImage &Img, const DecodedInsn &DI,
                               InstructionRelocations &Result) {
  if (!Img.LoadsAtLinkAddress || !DI.Raw || !DI.Raw->detail)
    return;
  const cs_x86 &X86 = DI.Raw->detail->x86;
  const uint8_t Width = X86.encoding.disp_size;
  const uint8_t Offset = X86.encoding.disp_offset;
  if (Width == 0 || Offset == 0 || Offset + Width > DI.Size)
    return;
  const cs_x86_op *Memory = nullptr;
  for (uint8_t I = 0; I < X86.op_count; ++I)
    if (X86.operands[I].type == X86_OP_MEM) {
      Memory = &X86.operands[I];
      break;
    }
  if (!Memory || Memory->mem.base == X86_REG_RIP ||
      Memory->mem.base == X86_REG_EIP ||
      (Memory->mem.base == X86_REG_INVALID &&
       Memory->mem.index == X86_REG_INVALID) ||
      Memory->mem.segment == X86_REG_FS || Memory->mem.segment == X86_REG_GS)
    return;
  const unsigned AddressBytes =
      X86.addr_size ? X86.addr_size : Img.getPointerSize();
  uint64_t Target = static_cast<uint64_t>(Memory->mem.disp);
  if (AddressBytes < 8)
    Target &= (uint64_t(1) << (AddressBytes * 8)) - 1;
  // The image's own headers are its data whether or not they are mapped.
  // A segment nothing may access, as Mach-O's __PAGEZERO below the image,
  // holds no object: a displacement there is a number, as the offset of a
  // field in the structure a register points to.
  const Segment *Seg = Img.getSegmentFor(Target);
  if ((!Seg && !Img.imageBaseOffset(Target)) ||
      Target < limits::kMinGlobalDataAddr ||
      (Seg && Seg->Flags == SegmentFlags::None))
    return;
  if (Seg && !Seg->VA && isLinkedPerCpuOffset(Img, Target))
    return;
  // A relocation the loader recorded for the field already owns it.
  const va_t FieldVA = DI.Addr + Offset;
  for (const RelocatedAddressOperand &Existing : Result.Addresses)
    if (Existing.FieldVA == FieldVA)
      return;
  // Unlike a memory access, LEA can sum two integers and a constant
  // without touching the image. A retained i386 relocation table can
  // distinguish the literal from a real absolute array displacement.
  if (DI.Id == X86_INS_LEA && Img.Arch == Arch::X86 && Img.X86LinuxSites &&
      Memory->mem.base != X86_REG_INVALID &&
      Memory->mem.index != X86_REG_INVALID && Memory->mem.scale == 1 &&
      Img.X86LinuxSites->hasUnrelocatedLea(Img, DI.Addr, DI.Size))
    return;
  uint64_t Encoded = 0;
  std::memcpy(&Encoded, DI.Raw->bytes + Offset, Width);
  // A memory operand narrower than a pointer cannot read a code pointer, so
  // its base in an executable segment is data among the code (a two-level
  // switch's byte index table), not a code address.
  const bool NarrowerThanPointer =
      Memory->size != 0 && Memory->size < Img.getPointerSize();
  Result.Addresses.push_back(RelocatedAddressOperand{
      FieldVA, Encoded, Target, Width,
      !NarrowerThanPointer && Img.isCodeAddress(Target)
          ? ConstantAddressProvenance::CodeAddress
          : ConstantAddressProvenance::DataAddress,
      InvalidVA, /*PCRelativeFromInstructionEnd=*/false});
}

// A runtime method need not have a static initializer. On the equality
// edge of CMP reg, method; JNE next, require an immediate direct transfer
// to that same method. The CMP still needs its own named ELF relocation.
bool directDispatchArm(const BinaryImage &Img, const DecodedInsn &DI,
                       va_t Target) {
  const auto *Text = Img.getSectionFor(DI.Addr);
  const auto Next = DI.Addr + DI.Size;
  const auto Span = 2 + getDirectBranchLength(Img.Arch);
  if (!Text || DI.Size + Span > Text->Size - (DI.Addr - Text->VA) ||
      !Img.isCodeRange(Next, Span) || Img.hasBytePatchIn(Next, Span))
    return false;
  const auto *P = Img.readVA(Next, Span);
  if (!P || P[0] != 0x75 || P[1] < Span - 2 || P[1] >= 0x80 ||
      !Img.isCodeAddress(Next + 2 + P[1]))
    return false;
  const auto Arm = decodeDirectBranch(Img.Arch, Img.Mode, P + 2, Span - 2,
                                      Next + 2, {.Jumps = true, .Calls = true});
  return Arm && Arm->target() == Target;
}

void addLinkedImmediate(const BinaryImage &Img, const DecodedInsn &DI,
                        InstructionRelocations &Result) {
  // A register seed can participate in address subtraction to form a
  // segment offset. Unlike direct stores and in-place comparisons, it
  // needs an independent object identity, not just a section addend.
  const bool Push = DI.Id == X86_INS_PUSH;
  const bool Add = DI.Id == X86_INS_ADD && Img.Arch == Arch::X64;
  const bool Subtract = DI.Id == X86_INS_SUB;
  if ((!Push && !Add && !Subtract && DI.Id != X86_INS_MOV &&
       DI.Id != X86_INS_CMP) ||
      !DI.Raw || !DI.Raw->detail)
    return;
  const auto &X86 = DI.Raw->detail->x86;
  const unsigned Operand = Push ? 0 : 1;
  const bool Register = X86.op_count == 2 && X86.operands[0].type == X86_OP_REG;
  const auto &Encoding = X86.encoding;
  if (X86.op_count != Operand + 1 || X86.operands[Operand].type != X86_OP_IMM ||
      X86.operands[0].size != Img.getPointerSize() ||
      (!Push && !Register && X86.operands[0].type != X86_OP_MEM) ||
      Encoding.imm_offset + Encoding.imm_size != DI.Size)
    return;
  const auto Field = DI.Addr + Encoding.imm_offset;
  for (const auto &Existing : Result.Addresses)
    if (Existing.FieldVA == Field)
      return;
  const auto Bits = static_cast<uint64_t>(X86.operands[Operand].imm);
  const va_t Target = Img.Arch == Arch::X86 ? uint32_t(Bits) : Bits;
  if (Add) {
    // A symbol in arithmetic need not be an address. The direct copy
    // must consume this exact full-width result, without another write.
    if (Register && X86.operands[0].reg == X86_REG_RSI &&
        Encoding.imm_size == 4)
      if (auto Owner =
              Img.X86LinuxSites->copySourceOwner(Img, DI.Addr, DI.Size, Target))
        Result.Addresses.push_back(
            {Field, uint32_t(Bits), Target, Encoding.imm_size,
             ConstantAddressProvenance::DataAddress, *Owner,
             /*PCRelativeFromInstructionEnd=*/false});
    return;
  }
  const bool Callback = Img.X86LinuxSites->CallbackEntries.contains(Target);
  // Only a named function relocation can make the subtrahend
  // symbolic. The resulting difference is not itself an address.
  if (Subtract && (!Register || !Callback))
    return;
  const bool Member = Callback && DI.Id == X86_INS_CMP && !Register;
  if (Callback) {
    if (Member) {
      // A callback inside a runtime object has no static initializer.
      // Require the comparison's own named function relocation. Absolute
      // and IP-relative slots still need the initializer proof.
      const auto &Mem = X86.operands[0].mem;
      if (X86.addr_size != Img.getPointerSize() ||
          Mem.segment != X86_REG_INVALID || Mem.base == X86_REG_INVALID ||
          Mem.base == X86_REG_EIP || Mem.base == X86_REG_RIP ||
          Mem.base == X86_REG_ESP || Mem.base == X86_REG_RSP ||
          Mem.base == X86_REG_EBP || Mem.base == X86_REG_RBP || Mem.disp < 0)
        return;
      // For a runtime callback array, the index selects one whole
      // pointer. Do not generalize to an arbitrary scaled address.
      if (Mem.index != X86_REG_INVALID &&
          (Mem.index == Mem.base || Mem.index == X86_REG_EBP ||
           Mem.index == X86_REG_RBP || Mem.scale != Img.getPointerSize() ||
           Mem.disp))
        return;
    } else if (DI.Id == X86_INS_CMP) {
      if (!directDispatchArm(Img, DI, Target))
        return;
    } else if (DI.Id != X86_INS_MOV && !Subtract &&
               !(Push && Img.Arch == Arch::X86)) {
      // A cdecl caller can push the callback directly.
      return;
    }
    if (Img.functionHasBytePatch(Target))
      return;
  }
  // A label in assembly text need not be an ELF function. A direct
  // store also needs independent evidence for the pointer destination.
  const bool Label = !Callback && Img.isCodeAddress(Target);
  if (Label) {
    if (DI.Id != X86_INS_MOV)
      return;
    if (!Register) {
      const auto &Mem = X86.operands[0].mem;
      if (Img.Arch != Arch::X86 || X86.addr_size != 4 ||
          Mem.segment != X86_REG_INVALID || Mem.base != X86_REG_INVALID ||
          Mem.index != X86_REG_INVALID || Encoding.disp_size != 4 ||
          Encoding.disp_offset + 4 != Encoding.imm_offset ||
          !Img.X86LinuxSites->assemblyStoreDestination(
              Img, DI.Addr, DI.Size, uint32_t(Mem.disp), Target))
        return;
    }
  }
  const auto KeepLiteral = [&] {
    if (Encoding.imm_size == 4 &&
        Img.X86LinuxSites->hasUnrelocatedInstruction(Img, DI.Addr, DI.Size))
      Result.Scalars.push_back(
          {Field, uint32_t(Bits), Encoding.imm_size,
           RelocatedScalarOperand::Kind::X86ELFUnrelocatedImmediate});
  };
  if (Register && !Label && !Callback) {
    // A comparison with a loaded cursor still needs its matching
    // initializer. Only a separately proved callback record supplies
    // object identity for a register comparison here.
    auto Size = Img.X86LinuxSites->CallbackRecords.lookup(Target);
    if (!Size && DI.Id == X86_INS_MOV)
      Size = Img.X86LinuxSites->PointerArrays.lookup(Target);
    if (!Size) {
      // A logging call may select between two numbers that also spell
      // addresses of strings. A retained text table can disprove that
      // reading of this particular MOV, not all uses of the same bits.
      if (DI.Id == X86_INS_MOV && Target && Encoding.imm_size == 4 &&
          isX86LinuxLogData(Img, Target, 1))
        KeepLiteral();
      return;
    }
    if (Img.hasBytePatchIn(Target, Size))
      return;
  }
  if (const auto Owner = Img.X86LinuxSites->immediateOwner(
          Img, DI.Addr, DI.Size, Encoding.imm_size, Target, InvalidVA,
          Member || (Register && (Callback || DI.Id == X86_INS_MOV))))
    Result.Addresses.push_back(
        {Field, uint32_t(Bits), Target, Encoding.imm_size,
         Callback || Label ? ConstantAddressProvenance::CodeAddress
                           : ConstantAddressProvenance::DataAddress,
         *Owner,
         /*PCRelativeFromInstructionEnd=*/false});
  else if (Label || Member || (Callback && (Register || Push)))
    // Another operand with the same bits but no relocation must stay a
    // literal, even when this output includes the target's definition.
    KeepLiteral();
}

/// An unlinked ELF object's immediate field no relocation writes: every
/// address of the object's own sections in an instruction needs one, so the
/// field is a number.
void addUnrelocatedImmediate(const BinaryImage &Img, const DecodedInsn &DI,
                             InstructionRelocations &Result) {
  if (!DI.Raw || !DI.Raw->detail)
    return;
  const auto &Encoding = DI.Raw->detail->x86.encoding;
  const uint8_t Width = Encoding.imm_size;
  if (Width == 0 || Width > 8 || Encoding.imm_offset == 0 ||
      Encoding.imm_offset + Width > DI.Size)
    return;
  const va_t FieldVA = DI.Addr + Encoding.imm_offset;
  if (!Img.isUnrelocatedObjectField(FieldVA, Width))
    return;
  uint64_t Encoded = 0;
  for (uint8_t Byte = 0; Byte < Width; ++Byte)
    Encoded |= uint64_t(DI.Raw->bytes[Encoding.imm_offset + Byte])
               << (Byte * 8);
  Result.Scalars.push_back(
      {FieldVA, Encoded, Width,
       RelocatedScalarOperand::Kind::X86ELFUnrelocatedImmediate});
}

/// i386 ELF fields the loader recorded: the GOT-pointer fields of
/// position-independent code.
void addI386ELFFields(const BinaryImage &Img, const DecodedInsn &DI,
                      InstructionRelocations &Result) {
  const va_t Cur = DI.Addr;
  const int Sz = DI.Size;
  const va_t Next = Cur + static_cast<va_t>(Sz);
  std::vector<RelocatedScalarOperand> &RelocatedScalarOperands = Result.Scalars;
  if (Img.getPointerSize() != 4)
    return;
  auto Field = Img.I386GOTPCFields.lower_bound(Cur);
  for (; Field != Img.I386GOTPCFields.end() && Field->first < Next; ++Field)
    RelocatedScalarOperands.push_back(
        {Field->first, Field->second.EncodedValue, 4,
         RelocatedScalarOperand::Kind::I386ELFGOTPC});
  auto Ambiguous = Img.AmbiguousI386GOTPCFields.lower_bound(Cur);
  for (; Ambiguous != Img.AmbiguousI386GOTPCFields.end() && *Ambiguous < Next;
       ++Ambiguous) {
    const uint8_t *EncodedBytes = Img.readVA(*Ambiguous, 4);
    if (!EncodedBytes)
      continue;
    uint32_t Encoded = 0;
    std::memcpy(&Encoded, EncodedBytes, sizeof(Encoded));
    RelocatedScalarOperands.push_back(
        {*Ambiguous, Encoded, 4, RelocatedScalarOperand::Kind::I386ELFGOTPC});
  }
  auto AmbiguousGOTOFF = Img.AmbiguousI386GOTOFFFields.lower_bound(Cur);
  for (; AmbiguousGOTOFF != Img.AmbiguousI386GOTOFFFields.end() &&
         *AmbiguousGOTOFF < Next;
       ++AmbiguousGOTOFF) {
    const uint8_t *EncodedBytes = Img.readVA(*AmbiguousGOTOFF, 4);
    if (!EncodedBytes)
      continue;
    uint32_t Encoded = 0;
    std::memcpy(&Encoded, EncodedBytes, sizeof(Encoded));
    RelocatedScalarOperands.push_back(
        {*AmbiguousGOTOFF, Encoded, 4,
         RelocatedScalarOperand::Kind::I386ELFAmbiguousGOTOFF});
  }
}

} // namespace

bool isX86NarrowMemoryDisplacement(const BinaryImage &Img,
                                   const DecodedInsn &DI, va_t FieldVA) {
  // A sub-pointer memory operand cannot read a code pointer. Its relocated
  // displacement names data even when it points into an executable segment.
  if (!DI.Raw || !DI.Raw->detail)
    return false;
  const cs_x86 &X86 = DI.Raw->detail->x86;
  if (X86.encoding.disp_size == 0 ||
      DI.Addr + X86.encoding.disp_offset != FieldVA)
    return false;
  const unsigned PtrSize = Img.getPointerSize();
  for (uint8_t I = 0; I < X86.op_count; ++I)
    if (X86.operands[I].type == X86_OP_MEM)
      return X86.operands[I].size != 0 && X86.operands[I].size < PtrSize;
  return false;
}

std::optional<unsigned> maxAdjacentX86RelocatedFields(Arch A, unsigned Width) {
  // A four-byte displacement and immediate sit back to back in
  // `mov dword ptr [disp32], imm32`, and no instruction holds a third.  Only
  // x86-64's `mov r64, imm64` and its moffs64 forms hold an eight-byte field,
  // one each.  The next instruction starts with an opcode byte, so none of its
  // fields continues the run.
  if (Width == 4)
    return 2;
  if (Width == 8 && A == Arch::X64)
    return 1;
  return std::nullopt;
}

void addX86Fields(const BinaryImage &Img, const DecodedInsn &DI,
                  InstructionRelocations &Result) {
  if (Img.X86LinuxSites && !Img.X86LinuxSites->CodeRelocations.empty())
    addLinkedImmediate(Img, DI, Result);
  if (Img.isELF())
    addUnrelocatedImmediate(Img, DI, Result);
  if (Img.Arch == Arch::X86 && Img.isELF())
    addI386ELFFields(Img, DI, Result);
  addFixedImageDisplacement(Img, DI, Result);
}

} // namespace instruction_relocations_detail
} // namespace neverd

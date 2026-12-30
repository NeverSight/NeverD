//===- LinuxModuleRelocations.cpp - Checked ELF module fixups   ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The linker applies explicit addends to the guest layout. Analysis addresses
/// and synthetic import slots from the static loader never enter these fields.

#include "LinuxKernelImage.h"

#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"

namespace neverd::emulation::linux_supervisor {
using namespace llvm::ELF;
using namespace llvm::support::endian;

llvm::Expected<unsigned> relocationWidth(Arch ISA, uint32_t Type) {
  if (ISA == Arch::X86) {
    switch (Type) {
    case R_386_NONE:
      return 0;
    case R_386_32:
    case R_386_PC32:
    case R_386_PLT32:
      return 4;
    }
  } else if (ISA == Arch::X64) {
    switch (Type) {
    case R_X86_64_NONE:
      return 0;
    case R_X86_64_64:
    case R_X86_64_PC64:
      return 8;
    case R_X86_64_32:
    case R_X86_64_32S:
    case R_X86_64_PC32:
    case R_X86_64_PLT32:
      return 4;
    }
  } else if (ISA == Arch::AArch64) {
    switch (Type) {
    case R_AARCH64_NONE:
    case 0x100: // ELF64 also reserves 256 as the null relocation.
      return 0;
    case R_AARCH64_ABS64:
    case R_AARCH64_PREL64:
      return 8;
    case R_AARCH64_ABS16:
    case R_AARCH64_PREL16:
      return 2;
    case R_AARCH64_ABS32:
    case R_AARCH64_PREL32:
    case R_AARCH64_CALL26:
    case R_AARCH64_JUMP26:
    case R_AARCH64_ADR_PREL_LO21:
    case R_AARCH64_ADR_PREL_PG_HI21:
    case R_AARCH64_ADR_PREL_PG_HI21_NC:
    case R_AARCH64_ADD_ABS_LO12_NC:
    case R_AARCH64_LDST8_ABS_LO12_NC:
    case R_AARCH64_LDST16_ABS_LO12_NC:
    case R_AARCH64_LDST32_ABS_LO12_NC:
    case R_AARCH64_LDST64_ABS_LO12_NC:
    case R_AARCH64_LDST128_ABS_LO12_NC:
      return 4;
    }
  }
  return failure("unsupported allocated module relocation " +
                 llvm::Twine(Type));
}

namespace {
llvm::Error overflow() { return failure("module relocation out of range"); }
llvm::Error badEncoding() {
  return failure("arm64 module relocation does not match its instruction");
}

llvm::Error patchArm64(uint32_t Type, uint8_t *Field, uint64_t P, uint64_t V) {
  if (P & 3)
    return badEncoding();
  uint32_t Word = read32le(Field);
  switch (Type) {
  case R_AARCH64_CALL26:
  case R_AARCH64_JUMP26: {
    const auto Opcode = Type == R_AARCH64_CALL26 ? 0x94000000u : 0x14000000u;
    if ((Word & 0xfc000000u) != Opcode)
      return badEncoding();
    const int64_t Delta = int64_t(V - P);
    if ((Delta & 3) || !llvm::isInt<28>(Delta))
      return overflow();
    Word = Opcode | (uint32_t(Delta >> 2) & 0x03ffffffu);
    break;
  }
  case R_AARCH64_ADR_PREL_LO21:
  case R_AARCH64_ADR_PREL_PG_HI21:
  case R_AARCH64_ADR_PREL_PG_HI21_NC: {
    const bool Page = Type != R_AARCH64_ADR_PREL_LO21;
    if ((Word & 0x9f000000u) != (Page ? 0x90000000u : 0x10000000u))
      return badEncoding();
    const int64_t Delta = Page ? int64_t(llvm::alignDown(V, PageSize) -
                                         llvm::alignDown(P, PageSize)) >>
                                     12
                               : int64_t(V - P);
    if (Type != R_AARCH64_ADR_PREL_PG_HI21_NC && !llvm::isInt<21>(Delta))
      return overflow();
    const uint32_t Bits = uint32_t(Delta) & 0x1fffff;
    Word = (Word & 0x9f00001fu) | ((Bits & 3) << 29) | ((Bits >> 2) << 5);
    break;
  }
  default: {
    unsigned Scale = 0;
    if (Type == R_AARCH64_ADD_ABS_LO12_NC) {
      if ((Word & 0x7fc00000u) != 0x11000000u)
        return badEncoding();
    } else {
      switch (Type) {
      case R_AARCH64_LDST8_ABS_LO12_NC:
        Scale = 0;
        break;
      case R_AARCH64_LDST16_ABS_LO12_NC:
        Scale = 1;
        break;
      case R_AARCH64_LDST32_ABS_LO12_NC:
        Scale = 2;
        break;
      case R_AARCH64_LDST64_ABS_LO12_NC:
        Scale = 3;
        break;
      case R_AARCH64_LDST128_ABS_LO12_NC:
        Scale = 4;
        break;
      default:
        return badEncoding();
      }
      // Unsigned scaled immediate. SIMD Q encodes its width outside size.
      const bool Quad = (Word & 0x04800000u) == 0x04800000u;
      if ((Word & 0x3b000000u) != 0x39000000u || (Quad && (Word >> 30)) ||
          (Quad ? 4u : Word >> 30) != Scale)
        return badEncoding();
      if (V & ((1u << Scale) - 1))
        return overflow();
    }
    Word = (Word & ~(0xfffu << 10)) | (((V & 0xfffu) >> Scale) << 10);
    break;
  }
  }
  write32le(Field, Word);
  return llvm::Error::success();
}
} // namespace

llvm::Error relocate(Arch ISA, uint32_t Type,
                     llvm::MutableArrayRef<uint8_t> Field, uint64_t Place,
                     uint64_t Symbol, int64_t Addend) {
  uint64_t Value = Symbol + uint64_t(Addend);
  if (ISA == Arch::X86) {
    // Linux apply_relocate performs unsigned machine-word arithmetic,
    // including a PC-relative displacement that wraps through address zero.
    if (Field.size() != 4 || Place > UINT32_MAX - 3 || Symbol > UINT32_MAX ||
        !llvm::isInt<32>(Addend))
      return overflow();
    if (Type == R_386_PC32 || Type == R_386_PLT32)
      Value -= Place;
    else if (Type != R_386_32)
      return failure("unsupported i386 module relocation");
  } else if (ISA == Arch::X64) {
    if (llvm::any_of(Field, [](uint8_t Byte) { return Byte != 0; }))
      return failure("nonzero x86-64 module RELA field");
    if (Type == R_X86_64_PC32 || Type == R_X86_64_PLT32 ||
        Type == R_X86_64_PC64)
      Value -= Place;
    if (Field.size() == 4 &&
        (Type == R_X86_64_32 ? !llvm::isUInt<32>(Value)
                             : !llvm::isInt<32>(int64_t(Value))))
      return overflow();
  } else {
    switch (Type) {
    case R_AARCH64_PREL16:
    case R_AARCH64_PREL32:
    case R_AARCH64_PREL64:
      Value -= Place;
      if ((Field.size() == 2 && !llvm::isInt<16>(int64_t(Value))) ||
          (Field.size() == 4 && !llvm::isInt<32>(int64_t(Value))))
        return overflow();
      break;
    case R_AARCH64_ABS16:
    case R_AARCH64_ABS32:
    case R_AARCH64_ABS64:
      if ((Field.size() == 2 && !llvm::isUInt<16>(Value)) ||
          (Field.size() == 4 && !llvm::isUInt<32>(Value)))
        return overflow();
      break;
    default:
      return patchArm64(Type, Field.data(), Place, Value);
    }
  }
  if (Field.size() == 8)
    write64le(Field.data(), Value);
  else if (Field.size() == 4)
    write32le(Field.data(), Value);
  else
    write16le(Field.data(), Value);
  return llvm::Error::success();
}
} // namespace neverd::emulation::linux_supervisor

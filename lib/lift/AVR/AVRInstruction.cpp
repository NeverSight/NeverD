//===- AVRInstruction.cpp - AVR cores and instruction words ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Decode an AVR instruction word by the table of AVRInstructions.def and
/// write it as LLVM's disassembler does.
///
//===----------------------------------------------------------------------===//

#include "neverd/lift/AVR/AVRInstruction.h"

#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Support/Endian.h"

#include <cinttypes>
#include <cstdio>

namespace neverd::avr {
namespace {

struct Row {
  Id Op;
  const char *Name;
  uint16_t Mask, Match;
  uint8_t Words;
  Form Layout;
  Feature Needs;
};

constexpr Row kRows[] = {
#define NEVERD_AVR_INSN(Id_, Mnemonic, Mask, Match, Words, Form_, Feature_)    \
  {Id::Id_, Mnemonic, Mask, Match, Words, Form::Form_, Feature_},
#include "neverd/lift/AVR/AVRInstructions.def"
};

static_assert(sizeof(kRows) / sizeof(kRows[0]) ==
              static_cast<size_t>(Id::Count));

constexpr uint16_t ClassicFeatures = Base;
constexpr uint16_t EnhancedFeatures = Movw | Lpmx | Spm | Break;

const Row &row(Id Op) { return kRows[static_cast<size_t>(Op)]; }

/// Rd of the 5-bit field at bits 8-4.
uint8_t reg5(uint16_t W) { return (W >> 4) & 31; }
/// Rr of the 5-bit field at bit 9 and bits 3-0.
uint8_t regR5(uint16_t W) { return ((W >> 5) & 16) | (W & 15); }

} // namespace

std::optional<Profile> profileOf(uint8_t Core) {
  using namespace llvm::ELF;
  Profile P;
  P.Core = Core;
  switch (Core) {
  case EF_AVR_ARCH_AVR2:
    P.Features = ClassicFeatures;
    return P;
  case EF_AVR_ARCH_AVR25:
    P.Features = ClassicFeatures | EnhancedFeatures;
    return P;
  case EF_AVR_ARCH_AVR3:
    P.Features = ClassicFeatures | JmpCall;
    return P;
  case EF_AVR_ARCH_AVR31:
    P.Features = ClassicFeatures | JmpCall | Elpm;
    return P;
  case EF_AVR_ARCH_AVR35:
    P.Features = ClassicFeatures | JmpCall | EnhancedFeatures;
    return P;
  case EF_AVR_ARCH_AVR4:
    P.Features = ClassicFeatures | EnhancedFeatures | Mul;
    return P;
  case EF_AVR_ARCH_AVR5:
    P.Features = ClassicFeatures | JmpCall | EnhancedFeatures | Mul;
    return P;
  case EF_AVR_ARCH_AVR51:
    P.Features =
        ClassicFeatures | JmpCall | EnhancedFeatures | Mul | Elpm | Elpmx;
    return P;
  case EF_AVR_ARCH_AVR6:
    P.Features = ClassicFeatures | JmpCall | EnhancedFeatures | Mul | Elpm |
                 Elpmx | EijmpCall;
    return P;
  default:
    return std::nullopt;
  }
}

const char *coreName(uint8_t Core) {
  using namespace llvm::ELF;
  switch (Core) {
  case EF_AVR_ARCH_AVR1:
    return "avr1";
  case EF_AVR_ARCH_AVR2:
    return "avr2";
  case EF_AVR_ARCH_AVR25:
    return "avr25";
  case EF_AVR_ARCH_AVR3:
    return "avr3";
  case EF_AVR_ARCH_AVR31:
    return "avr31";
  case EF_AVR_ARCH_AVR35:
    return "avr35";
  case EF_AVR_ARCH_AVR4:
    return "avr4";
  case EF_AVR_ARCH_AVR5:
    return "avr5";
  case EF_AVR_ARCH_AVR51:
    return "avr51";
  case EF_AVR_ARCH_AVR6:
    return "avr6";
  case EF_AVR_ARCH_AVRTINY:
    return "avrtiny";
  case EF_AVR_ARCH_XMEGA1:
    return "xmega1";
  case EF_AVR_ARCH_XMEGA2:
    return "xmega2";
  case EF_AVR_ARCH_XMEGA3:
    return "xmega3";
  case EF_AVR_ARCH_XMEGA4:
    return "xmega4";
  case EF_AVR_ARCH_XMEGA5:
    return "xmega5";
  case EF_AVR_ARCH_XMEGA6:
    return "xmega6";
  case EF_AVR_ARCH_XMEGA7:
    return "xmega7";
  default:
    return "an unknown AVR core";
  }
}

std::optional<Instruction> decode(llvm::ArrayRef<uint8_t> Bytes,
                                  const Profile &Core) {
  if (Bytes.size() < 2)
    return std::nullopt;
  const uint16_t W = llvm::support::endian::read16le(Bytes.data());
  for (const Row &R : kRows) {
    if ((W & R.Mask) != R.Match)
      continue;
    if (!Core.has(R.Needs) || Bytes.size() < 2u * R.Words)
      return std::nullopt;
    Instruction I;
    I.Op = R.Op;
    I.Layout = R.Layout;
    I.Bytes = 2 * R.Words;
    const uint16_t Second =
        R.Words == 2 ? llvm::support::endian::read16le(Bytes.data() + 2) : 0;
    switch (R.Layout) {
    case Form::None:
      break;
    case Form::RegReg:
      I.D = reg5(W);
      I.R = regR5(W);
      break;
    case Form::HighImm:
      I.D = 16 + ((W >> 4) & 15);
      I.K = ((W >> 4) & 0xF0) | (W & 15);
      break;
    case Form::Reg:
      I.D = I.R = reg5(W);
      break;
    case Form::PairPair:
      I.D = 2 * ((W >> 4) & 15);
      I.R = 2 * (W & 15);
      break;
    case Form::High4High4:
      I.D = 16 + ((W >> 4) & 15);
      I.R = 16 + (W & 15);
      break;
    case Form::High3High3:
      I.D = 16 + ((W >> 4) & 7);
      I.R = 16 + (W & 7);
      break;
    case Form::PairImm:
      I.D = 24 + 2 * ((W >> 4) & 3);
      I.K = ((W >> 2) & 0x30) | (W & 15);
      break;
    case Form::IoBit:
      I.K = (W >> 3) & 31;
      I.R = W & 7;
      break;
    case Form::RegIo:
      I.D = reg5(W);
      I.K = ((W >> 5) & 0x30) | (W & 15);
      break;
    case Form::IoReg:
      I.R = reg5(W);
      I.K = ((W >> 5) & 0x30) | (W & 15);
      break;
    case Form::RegBit:
      I.D = I.R = reg5(W);
      I.K = W & 7;
      break;
    case Form::Flag:
      I.K = (W >> 4) & 7;
      break;
    case Form::Branch:
      I.K = W & 7;
      // A 7-bit word displacement, sign-extended.
      I.Offset = 2 * (static_cast<int32_t>(((W >> 3) & 0x7F) ^ 0x40) - 0x40);
      break;
    case Form::Rel12:
      I.Offset = 2 * (static_cast<int32_t>((W & 0xFFF) ^ 0x800) - 0x800);
      break;
    case Form::Abs22:
      I.K = (static_cast<uint32_t>((W >> 3) & 0x3E) | (W & 1)) << 16 | Second;
      break;
    case Form::RegAbs16:
      I.D = reg5(W);
      I.K = Second;
      break;
    case Form::Abs16Reg:
      I.R = reg5(W);
      I.K = Second;
      break;
    case Form::LoadPtr:
      I.D = reg5(W);
      break;
    case Form::StorePtr:
      I.R = reg5(W);
      break;
    case Form::LoadDisp:
      I.D = reg5(W);
      I.K = ((W >> 8) & 0x20) | ((W >> 7) & 0x18) | (W & 7);
      break;
    case Form::StoreDisp:
      I.R = reg5(W);
      I.K = ((W >> 8) & 0x20) | ((W >> 7) & 0x18) | (W & 7);
      break;
    case Form::ZReg:
      I.D = I.R = reg5(W);
      break;
    case Form::Round:
      I.K = (W >> 4) & 15;
      break;
    }
    return I;
  }
  return std::nullopt;
}

const char *mnemonic(const Instruction &I) {
  // The same words as another instruction's, which LLVM names.
  switch (I.Op) {
  case Id::Add:
    if (I.D == I.R)
      return "lsl";
    break;
  case Id::Adc:
    if (I.D == I.R)
      return "rol";
    break;
  case Id::And:
    if (I.D == I.R)
      return "tst";
    break;
  case Id::Eor:
    if (I.D == I.R)
      return "clr";
    break;
  case Id::Bset: {
    static const char *const Names[] = {"sec", "sez", "sen", "sev",
                                        "ses", "seh", "set", "sei"};
    return Names[I.K & 7];
  }
  case Id::Bclr: {
    static const char *const Names[] = {"clc", "clz", "cln", "clv",
                                        "cls", "clh", "clt", "cli"};
    return Names[I.K & 7];
  }
  case Id::Brbs: {
    static const char *const Names[] = {"brlo", "breq", "brmi", "brvs",
                                        "brlt", "brhs", "brts", "brie"};
    return Names[I.K & 7];
  }
  case Id::Brbc: {
    static const char *const Names[] = {"brsh", "brne", "brpl", "brvc",
                                        "brge", "brhc", "brtc", "brid"};
    return Names[I.K & 7];
  }
  default:
    break;
  }
  return row(I.Op).Name;
}

void operands(const Instruction &I, char *Out, size_t Size) {
  const auto Relative = [&](int32_t Bytes) {
    std::snprintf(Out, Size, ".%c%d", Bytes < 0 ? '-' : '+',
                  Bytes < 0 ? -Bytes : Bytes);
  };
  switch (I.Op) {
  case Id::LdZInc:
    std::snprintf(Out, Size, "r%u, Z+", I.D);
    return;
  case Id::LdZDec:
    std::snprintf(Out, Size, "r%u, -Z", I.D);
    return;
  case Id::LpmZ:
  case Id::ElpmZ:
    std::snprintf(Out, Size, "r%u, Z", I.D);
    return;
  case Id::LpmZInc:
  case Id::ElpmZInc:
    std::snprintf(Out, Size, "r%u, Z+", I.D);
    return;
  case Id::LdYInc:
    std::snprintf(Out, Size, "r%u, Y+", I.D);
    return;
  case Id::LdYDec:
    std::snprintf(Out, Size, "r%u, -Y", I.D);
    return;
  case Id::LdX:
    std::snprintf(Out, Size, "r%u, X", I.D);
    return;
  case Id::LdXInc:
    std::snprintf(Out, Size, "r%u, X+", I.D);
    return;
  case Id::LdXDec:
    std::snprintf(Out, Size, "r%u, -X", I.D);
    return;
  case Id::StZInc:
    std::snprintf(Out, Size, "Z+, r%u", I.R);
    return;
  case Id::StZDec:
    std::snprintf(Out, Size, "-Z, r%u", I.R);
    return;
  case Id::StYInc:
    std::snprintf(Out, Size, "Y+, r%u", I.R);
    return;
  case Id::StYDec:
    std::snprintf(Out, Size, "-Y, r%u", I.R);
    return;
  case Id::StX:
    std::snprintf(Out, Size, "X, r%u", I.R);
    return;
  case Id::StXInc:
    std::snprintf(Out, Size, "X+, r%u", I.R);
    return;
  case Id::StXDec:
    std::snprintf(Out, Size, "-X, r%u", I.R);
    return;
  case Id::LddZ:
    std::snprintf(Out, Size, "r%u, Z+%u", I.D, I.K);
    return;
  case Id::LddY:
    std::snprintf(Out, Size, "r%u, Y+%u", I.D, I.K);
    return;
  case Id::StdZ:
    std::snprintf(Out, Size, "Z+%u, r%u", I.K, I.R);
    return;
  case Id::StdY:
    std::snprintf(Out, Size, "Y+%u, r%u", I.K, I.R);
    return;
  case Id::Xch:
  case Id::Las:
  case Id::Lac:
  case Id::Lat:
    std::snprintf(Out, Size, "Z, r%u", I.D);
    return;
  case Id::Bset:
  case Id::Bclr:
    Out[0] = 0;
    return;
  default:
    break;
  }
  switch (I.Layout) {
  case Form::None:
  case Form::Flag:
    Out[0] = 0;
    return;
  case Form::RegReg:
    // The aliases of the same words name one register.
    if (I.D == I.R && (I.Op == Id::Add || I.Op == Id::Adc || I.Op == Id::And ||
                       I.Op == Id::Eor)) {
      std::snprintf(Out, Size, "r%u", I.D);
      return;
    }
    [[fallthrough]];
  case Form::PairPair:
  case Form::High4High4:
  case Form::High3High3:
    std::snprintf(Out, Size, "r%u, r%u", I.D, I.R);
    return;
  case Form::HighImm:
  case Form::PairImm:
  case Form::RegIo:
  case Form::RegAbs16:
    std::snprintf(Out, Size, "r%u, 0x%" PRIx32, I.D, I.K);
    return;
  case Form::Reg:
    std::snprintf(Out, Size, "r%u", I.D);
    return;
  case Form::IoBit:
    std::snprintf(Out, Size, "0x%" PRIx32 ", 0x%x", I.K, I.R);
    return;
  case Form::IoReg:
  case Form::Abs16Reg:
    std::snprintf(Out, Size, "0x%" PRIx32 ", r%u", I.K, I.R);
    return;
  case Form::RegBit:
    std::snprintf(Out, Size, "r%u, 0x%" PRIx32, I.D, I.K);
    return;
  case Form::Branch:
  case Form::Rel12:
    Relative(I.Offset);
    return;
  case Form::Abs22:
    std::snprintf(Out, Size, "0x%" PRIx64, uint64_t(I.K) * 2);
    return;
  case Form::Round:
    std::snprintf(Out, Size, "0x%" PRIx32, I.K);
    return;
  case Form::LoadPtr:
  case Form::StorePtr:
  case Form::LoadDisp:
  case Form::StoreDisp:
  case Form::ZReg:
    Out[0] = 0;
    return;
  }
  Out[0] = 0;
}

std::optional<uint64_t> target(const Instruction &I, uint64_t Address) {
  switch (I.Layout) {
  case Form::Branch:
  case Form::Rel12:
    return Address + I.Bytes + static_cast<int64_t>(I.Offset);
  case Form::Abs22:
    return uint64_t(I.K) * 2;
  default:
    return std::nullopt;
  }
}

} // namespace neverd::avr

//===- AArch64LinuxFault.h - Kernel faulting accesses ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_INTRINSICS_AARCH64_AARCH64LINUXFAULT_H
#define NEVERD_IR_INTRINSICS_AARCH64_AARCH64LINUXFAULT_H

#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/Twine.h"

#include <cstdint>
#include <optional>
#include <string>

namespace neverd::aarch64_linux {

// SYS op0:op1:CRn:CRm:op2, as preserved by the AArch64 lifter. Keep the
// baseline AT spelling; use its SYS encoding for extension-only aliases so
// the source does not depend on the assembler enabling PAN or POE.
struct Translation {
  uint16_t Field;
  llvm::StringLiteral Operation;

  std::string assembly(llvm::StringRef Fault, llvm::StringRef Address) const {
    return (llvm::Twine("661: ") + Operation + ", " + Address + "\nmov " +
            Fault + ", #0\nb 663f\n662: mov " + Fault +
            ", #1\n663:\n.pushsection __kvm_ex_table,\"a\"\n.balign 8\n"
            ".long 661b - .\n.long 662b - .\n.popsection")
        .str();
  }
};

inline constexpr Translation Translations[] = {
    {0x43c0, "at s1e1r"},           {0x43c1, "at s1e1w"},
    {0x43c2, "at s1e0r"},           {0x43c3, "at s1e0w"},
    {0x43c8, "sys #0, c7, c9, #0"}, {0x43c9, "sys #0, c7, c9, #1"},
    {0x43ca, "sys #0, c7, c9, #2"}};

inline constexpr const Translation *translation(uint64_t Field) {
  for (const auto &Op : Translations)
    if (Op.Field == Field)
      return &Op;
  return nullptr;
}

inline constexpr llvm::StringLiteral TranslationConstraints = "=r,r,~{memory}";
inline constexpr const char BadTranslation[] =
    "arm64 KVM faulting translation requires an AT field and a 64-bit address";

// An access with a destination returns (value, fault), never a second
// access to decide whether the first succeeded. The encoding carried by
// the intrinsic omits all register fields; the operands carry their values.
enum class Effect { Load, Store, LoadExclusive, StoreExclusive, Cache, GCS };

struct Instruction {
  uint32_t Code;
  llvm::StringLiteral Mnemonic;
  Effect Action;
  bool Wide = false;

  bool writesRegister() const {
    return Action == Effect::Load || Action == Effect::LoadExclusive ||
           Action == Effect::StoreExclusive;
  }
  bool takesValue() const {
    return Action == Effect::Store || Action == Effect::StoreExclusive ||
           Action == Effect::GCS;
  }
};

inline constexpr Instruction Instructions[] = {
    {0x38400800, "ldtrb", Effect::Load},
    {0x78400800, "ldtrh", Effect::Load},
    {0xb8400800, "ldtr", Effect::Load},
    {0xf8400800, "ldtr", Effect::Load, true},
    {0x38000800, "sttrb", Effect::Store},
    {0x78000800, "sttrh", Effect::Store},
    {0xb8000800, "sttr", Effect::Store},
    {0xf8000800, "sttr", Effect::Store, true},
    {0x39400000, "ldrb", Effect::Load},
    {0x79400000, "ldrh", Effect::Load},
    {0xb9400000, "ldr", Effect::Load},
    {0xf9400000, "ldr", Effect::Load, true},
    {0x39000000, "strb", Effect::Store},
    {0x79000000, "strh", Effect::Store},
    {0xb9000000, "str", Effect::Store},
    {0xf9000000, "str", Effect::Store, true},
    {0x085f7c00, "ldxrb", Effect::LoadExclusive},
    {0x885f7c00, "ldxr", Effect::LoadExclusive},
    {0x08007c00, "stxrb", Effect::StoreExclusive},
    {0x88007c00, "stxr", Effect::StoreExclusive},
    {0x8800fc00, "stlxr", Effect::StoreExclusive},
    {0xd50b7520, "ic ivau,", Effect::Cache},
    {0xd50b7e20, "dc civac,", Effect::Cache},
    {0xd50b7c20, "sys #3, c7, c12, #1,", Effect::Cache},
    {0xd50b7d20, "sys #3, c7, c13, #1,", Effect::Cache},
    {0xd91f1c00, ".inst 0xd91f1c01", Effect::GCS, true},
};

inline const Instruction *faultInstruction(uint32_t Word) {
  for (const auto &Op : Instructions) {
    const unsigned Registers = Op.Action == Effect::Cache            ? 31
                               : Op.Action == Effect::StoreExclusive ? 0x1f03ff
                                                                     : 0x3ff;
    if ((Word & ~Registers) == Op.Code)
      return &Op;
  }
  return nullptr;
}

// Distinguish the legacy word-at-a-time .fixup from a MOV -EFAULT
// handler. This internal tag is never emitted as a table type.
inline constexpr unsigned LegacyZeroPad = 0x100;

struct Access {
  const Instruction &Op;
  unsigned Type;

  bool zeroPad() const {
    return Type == 4 || Type == 5 || Type == LegacyZeroPad;
  }
  bool typed() const { return Type != 0 && Type != LegacyZeroPad; }

  static std::optional<Access> get(uint64_t Code, uint64_t Type) {
    const auto *Op = faultInstruction(Code);
    if (!Op || Code != Op->Code)
      return std::nullopt;
    const bool Kernel = (Op->Code & 0x3fbffc00) == 0x39000000;
    if (Type != 0 && Type != (Kernel ? 3u : 2u) &&
        !(Code == 0xf9400000 &&
          (Type == 4 || Type == 5 || Type == LegacyZeroPad)))
      return std::nullopt;
    return Access{*Op, static_cast<unsigned>(Type)};
  }

  std::string assembly(bool LLVM) const {
    const char *C64[] = {"%x0", "%x1", "%x2", "%x3"};
    const char *C32[] = {"%w0", "%w1", "%w2", "%w3"};
    const char *IR64[] = {"$0", "$1", "$2", "$3"};
    const char *IR32[] = {"${0:w}", "${1:w}", "${2:w}", "${3:w}"};
    const auto X = LLVM ? IR64 : C64;
    const auto W = LLVM ? IR32 : C32;
    const bool Result = Op.writesRegister();
    const unsigned Addr = Result ? 2 : 1;
    const char *Fault = W[Result ? 1 : 0];
    std::string Text = "661: ";
    Text += Op.Mnemonic;
    if (Op.Action == Effect::Cache) {
      Text += " ";
      Text += X[Addr];
    } else if (Op.Action == Effect::GCS) {
      // Fixed x0/x1 operands let a baseline assembler encode GCSSTTR.
      Text += " /* gcssttr x1, [x0] */";
    } else {
      Text += " ";
      if (Op.Action == Effect::StoreExclusive) {
        Text += W[0];
        Text += ", ";
      }
      Text += (Op.Wide ? X : W)[Op.takesValue() ? Addr + 1 : 0];
      Text += ", [";
      Text += X[Addr];
      Text += "]";
    }
    if (zeroPad() && typed()) {
      // Unlike ERR_ZERO, this handler reads a register. Constrain address
      // to x0 and result to x1, and encode those exact fields.
      Text += "\n662: mov ";
      Text += Fault;
      Text += ", #0\n";
    } else {
      Text += "\nmov ";
      Text += Fault;
      Text += typed() ? ", #0\nb 663f\n"
                      : ", #0\n663:\n.pushsection .fixup,\"ax\"\n.balign 4\n";
      Text += "662: ";
      if (Type == LegacyZeroPad) {
        Text += (llvm::Twine("and ") + X[1] + ", " + X[2] + ", #-8\nldr " +
                 X[0] + ", [" + X[1] + "]\nand " + X[1] + ", " + X[2] +
                 ", #7\nlsl " + X[1] + ", " + X[1] + ", #3\nlsr " + X[0] +
                 ", " + X[0] + ", " + X[1] + "\n")
                    .str();
      } else if (Result)
        Text += LLVM ? "mov $0, #0\n" : "mov %x0, #0\n";
      Text += "mov ";
      Text += Fault;
      Text += ", #1\n";
      Text += typed() ? "663:\n" : "b 663b\n.popsection\n";
    }
    Text += ".pushsection __ex_table,\"a\"\n.balign 4\n.long 661b - .\n.long "
            "662b - .\n";
    // ERR_ZERO must not write the original register numbers after register
    // allocation. Use two XZR fields, then apply the updates in the lift.
    if (typed())
      Text +=
          ".hword " + std::to_string(Type) + (zeroPad() ? ", 1\n" : ", 1023\n");
    Text += ".popsection";
    return Text;
  }

  llvm::StringRef constraints() const {
    if (Op.Action == Effect::GCS)
      return "=r,{x0},{x1},~{memory}";
    if (Op.Action == Effect::Cache)
      return "=r,r,~{memory}";
    if (Op.Action == Effect::StoreExclusive)
      return "=&r,=r,r,r,~{memory}";
    if (zeroPad())
      return typed() ? "={x1},=r,{x0},~{memory}" : "=&r,=&r,r,~{memory}";
    return Op.writesRegister() ? "=&r,=r,r,~{memory}" : "=r,r,r,~{memory}";
  }
};

inline std::optional<Access> memoryAssembly(llvm::StringRef Text,
                                            llvm::StringRef Constraints) {
  if (!Text.starts_with("661: "))
    return std::nullopt;
  unsigned Type = 0;
  if (auto I = Text.find(".hword "); I != llvm::StringRef::npos) {
    auto Number = Text.drop_front(I + 7);
    if (Number.consumeInteger(10, Type))
      return std::nullopt;
  } else if (Text.contains("662: and "))
    Type = LegacyZeroPad;
  for (const auto &Op : Instructions) {
    if (!Text.drop_front(5).starts_with(Op.Mnemonic))
      continue;
    const auto A = Access::get(Op.Code, Type);
    if (A && Constraints == A->constraints() && Text == A->assembly(true))
      return A;
  }
  return std::nullopt;
}

inline constexpr const char BadAccess[] =
    "arm64 Linux faulting access requires a known handler and a register-width "
    "address";

} // namespace neverd::aarch64_linux

#endif // NEVERD_IR_INTRINSICS_AARCH64_AARCH64LINUXFAULT_H

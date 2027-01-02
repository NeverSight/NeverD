//===- Intrinsics.cpp - Intrinsic function definitions -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Intrinsic operation metadata and classification.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/intrinsics/Intrinsics.h"

#include "neverd/ir/intrinsics/ARM/GameBoyAdvanceBIOS.h"
#include "neverd/ir/intrinsics/IntrinsicTermination.h"
#include "neverd/support/ConstantNames.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <string_view>

namespace neverd {

namespace {

constexpr size_t kCount = static_cast<size_t>(Intrinsic::_Count);

/// A name for each intrinsic, null where it has none, for the compiler alone:
/// a program finds them as text (ConstantTexts).
using NameRows = std::array<const char *, kCount>;

constexpr std::string_view textOfRow(const char *Name) {
  return Name ? std::string_view(Name) : std::string_view();
}

/// The name \p Texts has for \p Id, or null.
template <typename Texts> const char *nameIn(const Texts &, Intrinsic Id) {
  const auto Row = static_cast<size_t>(Id);
  return Row >= kCount || Texts::at(Row).empty() ? nullptr
                                                 : Texts::cString(Row);
}

} // anonymous namespace

const char *intrinsicName(Intrinsic Id) {
  if (Id == Intrinsic::None)
    return "none";
  if (Id == Intrinsic::Syscall)
    return "syscall";
  if (Id == Intrinsic::RawEnvironmentRequirementV1)
    return "raw_environment_requirement_v1";
  if (Id == Intrinsic::ArchitecturalValueV1)
    return "architectural_value_v1";
  if (Id == Intrinsic::RawReturningCallV1)
    return "raw_returning_call_v1";
  if (const auto *Service = gba::externalService(Id))
    return Service->Name;
  if (const char *Reset = gba::resetName(Id))
    return Reset;
  if (Id == Intrinsic::ArmGBASqrt)
    return "gba_swi_sqrt";
  if (Id == Intrinsic::ArmGBAUnspecified)
    return "gba_swi_unspecified";
  if (Id == Intrinsic::ArmGBADiv)
    return "gba_swi_div";
  if (Id == Intrinsic::ArmGBADivArm)
    return "gba_swi_divarm";
  if (Id == Intrinsic::X86ReturnTransfer)
    return "x86_return_transfer";
  if (auto *CName = intrinsicCName(Id))
    return CName;
  if (auto *Asm = intrinsicAsmMnemonic(Id))
    return Asm;
  static thread_local char Buf[32];
  std::snprintf(Buf, sizeof(Buf), "<unknown_%u>", static_cast<unsigned>(Id));
  return Buf;
}

namespace {

struct CNameTable {
  NameRows names = {};
  size_t Duplicate = kCount;

  constexpr CNameTable() {
    auto C = [this](Intrinsic Id, const char *N) {
      const auto Index = static_cast<size_t>(Id);
      if (names[Index])
        Duplicate = Index;
      names[Index] = N;
    };
#define NEVERD_X87_PORTABLE_HELPER(Role, Name, ...)                            \
  C(Intrinsic::PortableX87##Role, #Name);
#include "neverd/ir/X86/X87PortableABI.def"
#undef NEVERD_X87_PORTABLE_HELPER
    C(Intrinsic::X86SEHRegisterRead, "__neverd_seh_register_read");
    C(Intrinsic::X86SEHRegisterWrite, "__neverd_seh_register_write");
    C(Intrinsic::GoCurrentGoroutine, "__neverd_go_getg");
    C(Intrinsic::DarwinThreadLocalAddress, "neverd_tlv_address");
#define NEVERD_INTEGER_MEMORY_INTRINSIC(Id, Value, Name) C(Intrinsic::Id, Name);
#include "neverd/ir/intrinsics/IntegerMemory.def"
#define NEVERD_PPC_FIXED_POINT(Kind, Id, Value, RecordId, RecordValue, Bytes,  \
                               Signed, Mnemonic)                               \
  C(Intrinsic::Id, "neverd_ppc_" Mnemonic);                                    \
  C(Intrinsic::RecordId, "neverd_ppc_" Mnemonic "_record");
#include "neverd/ir/intrinsics/PowerPC/PowerPCFixedPoint.def"
#define NEVERD_RISCV_MISA_UPDATE(Id, Value, Name, ...)                         \
  C(Intrinsic::Id, "neverd_riscv_misa_" #Name);
#define NEVERD_RISCV_COUNTER_UPDATE(Id, Value, Name, ...)                      \
  C(Intrinsic::Id, "neverd_riscv_machine_counter_" #Name);
#define NEVERD_RISCV_MACHINE_READ(Id, Value, Name) C(Intrinsic::Id, Name);
#include "neverd/ir/intrinsics/RISCV/RISCVCSR.def"
#define NEVERD_RISCV_HPM(Id, Value, Name) C(Intrinsic::Id, Name);
#define NEVERD_RISCV_COUNTER(Id, Value, Word, Kind, High, Name)                \
  C(Intrinsic::Id, "neverd_riscv_" Name);
#include "neverd/ir/intrinsics/RISCV/RISCVCounter.def"
#define NEVERD_PPC_VMX(Id, Value, Word, Name, ...)                             \
  C(Intrinsic::Id, "neverd_ppc_" Name);
#include "neverd/ir/intrinsics/PowerPC/PowerPCVMX.def"
    C(Intrinsic::RISCVFloating, "neverd_riscv_floating");
    C(Intrinsic::RISCVFPControl, "neverd_riscv_fp_control");
    C(Intrinsic::PPCFAdd, "neverd_ppc_fadd");
    C(Intrinsic::PPCFMul, "neverd_ppc_fmul");
    C(Intrinsic::PPCTrap, "__builtin_trap");
    C(Intrinsic::M68KInstructionException, "neverd_m68k_instruction_exception");
    C(Intrinsic::M68KTestAndSet, "neverd_m68k_test_and_set");
    C(Intrinsic::M68KLoadFieldByte, "neverd_m68k_load_field_byte");
    C(Intrinsic::M68KStoreFieldByte, "neverd_m68k_store_field_byte");
#define NEVERD_SPU_EFFECT(Id, Value, Name, ...) C(Intrinsic::Id, Name);
#include "neverd/ir/intrinsics/SPU/Effects.def"
#define NEVERD_M68K_INTEGER_TRAP(Name, Value, Vector, Spelling)                \
  C(Intrinsic::Name, Spelling);
#include "neverd/ir/intrinsics/M68K/IntegerTrap.def"
    C(Intrinsic::X86LinuxGetUser64, "neverd_x86_linux_get_user64");
    C(Intrinsic::X86LinuxStackPointer, "neverd_x86_linux_stack_pointer");
    C(Intrinsic::X86LinuxStackCall, "neverd_x86_linux_stack_call");
    C(Intrinsic::X86LinuxVaStart, "neverd_x86_linux_va_start");
    C(Intrinsic::X86LinuxEncls, "neverd_x86_linux_encls");
    C(Intrinsic::X86LinuxVaEnd, "neverd_x86_linux_va_end");
    C(Intrinsic::X86LinuxWarnCompare, "neverd_x86_linux_warn_compare");
    C(Intrinsic::X86LinuxWarn, "neverd_x86_linux_warn");
    C(Intrinsic::X86LinuxJumpLabel, "neverd_x86_linux_jump_label");
#define NEVERD_LINUX_XSTATE(Id, IA32, AMD64, Mnemonic, Mask, Trap, Replaces)   \
  C(Intrinsic::Id, (Trap ? "neverd_x86_linux_" Mnemonic "_fault"               \
                         : "neverd_x86_linux_" Mnemonic "_status"));
#include "neverd/ir/X86/LinuxXstate.def"
    C(Intrinsic::GoClosureContext, "neverd_go_get_context");
    C(Intrinsic::GoSetClosureContext, "neverd_go_set_context");

#include "neverd/ir/intrinsics/AArch64/intrinsics_aarch64_cnames.inc"
#include "neverd/ir/intrinsics/ARM/intrinsics_arm_cnames.inc"
#include "neverd/ir/intrinsics/X86/intrinsics_x86_cnames.inc"
#include "neverd/ir/intrinsics/X86/intrinsics_x86_fp_state_cnames.inc"
#define NEVERD_MIPS_MERGE_LOAD(Id, Value, Opcode, Bytes, Left, CName)          \
  C(Intrinsic::Id, CName);
#define NEVERD_MIPS_SCALAR_INTRINSIC(Id, Value, CName) C(Intrinsic::Id, CName);
#include "neverd/ir/intrinsics/MIPS/MIPSScalar.def"
  }
};

constexpr NameRows kCNameRows = CNameTable().names;
static_assert(CNameTable().Duplicate == kCount,
              "duplicate intrinsic ID in C names");
constexpr auto kCNames =
    constantTexts<kCNameRows>([](const char *Name) { return textOfRow(Name); });

} // anonymous namespace

namespace {

struct AsmTable {
  NameRows names = {};

  constexpr AsmTable() {
    auto A = [this](Intrinsic Id, const char *N) {
      names[static_cast<size_t>(Id)] = N;
    };

#include "neverd/ir/intrinsics/AArch64/intrinsics_aarch64_asm.inc"
#include "neverd/ir/intrinsics/ARM/intrinsics_arm_asm.inc"
#include "neverd/ir/intrinsics/X86/intrinsics_x86_asm.inc"
  }
};

constexpr NameRows kAsmRows = AsmTable().names;
constexpr auto kAsm =
    constantTexts<kAsmRows>([](const char *Name) { return textOfRow(Name); });

} // anonymous namespace

const char *intrinsicAsmMnemonic(Intrinsic Id) { return nameIn(kAsm, Id); }

const char *intrinsicCName(Intrinsic Id, std::optional<uint64_t> Operand) {
  if (Id == Intrinsic::Brk && isAArch64ResumableBreakCode(Operand))
    return isAArch64DebugBreakCode(Operand) ? "__builtin_debugtrap" : nullptr;
  return nameIn(kCNames, Id);
}

bool isUnconditionalTrapIntrinsic(Intrinsic Id,
                                  std::optional<uint64_t> Operand) {
  if (Id == Intrinsic::Brk || Id == Intrinsic::MIPSTrapIf)
    return intrinsicNeverReturns(Id, Operand);
  if (m68k::isIntegerTrap(Id))
    return intrinsicNeverReturns(Id, Operand);
  const auto *Name = intrinsicCName(Id, Operand);
  return Name &&
         (!std::strcmp(Name, "__builtin_trap") || !std::strcmp(Name, "__ud2"));
}

namespace {

struct LlvmCNameEntry {
  const char *LlvmName;
  const char *CName;
};
constexpr LlvmCNameEntry kLlvmCNames[] = {
#include "neverd/ir/intrinsics/intrinsics_llvm_cnames.inc"

};

// Call display asks about ordinary imports too. Reject them before
// walking the exact spellings, and keep the shortcut tied to the table.
constexpr std::string_view LlvmPrefix = "llvm.";
static_assert([] {
  for (const auto &Entry : kLlvmCNames)
    if (!std::string_view(Entry.LlvmName).starts_with(LlvmPrefix))
      return false;
  return true;
}());

constexpr auto kLlvmNames =
    constantNames<kLlvmCNames>([](const LlvmCNameEntry &Entry) {
      return std::string_view(Entry.LlvmName);
    });
constexpr auto kCNamesOfLlvm = constantTexts<kLlvmCNames>(
    [](const LlvmCNameEntry &Entry) { return std::string_view(Entry.CName); });

} // anonymous namespace

const char *llvmIntrinsicToCName(const char *LLVMName) {
  if (!LLVMName ||
      std::strncmp(LLVMName, LlvmPrefix.data(), LlvmPrefix.size()) != 0)
    return nullptr;
  const size_t Row = kLlvmNames.find(LLVMName);
  return Row == kLlvmNames.size() ? nullptr : kCNamesOfLlvm.cString(Row);
}

namespace {

// Table-driven side-effect classification.  The per-architecture entries live
// in intrinsics_{x86,aarch64,arm}_sideeffect.inc; Syscall is architecture-
// generic.  Mirrors the CNameTable / AsmTable / MultiOutTable pattern above.
struct SideEffectTable {
  bool Flags[kCount] = {};

  constexpr SideEffectTable() {
    auto SIDEEFFECT = [this](Intrinsic Id) {
      Flags[static_cast<size_t>(Id)] = true;
    };

#define NEVERD_X87_PORTABLE_HELPER(Role, ...)                                  \
  SIDEEFFECT(Intrinsic::PortableX87##Role);
#include "neverd/ir/X86/X87PortableABI.def"
#undef NEVERD_X87_PORTABLE_HELPER
#define NEVERD_INTEGER_MEMORY_INTRINSIC(Id, Value, Name)                       \
  SIDEEFFECT(Intrinsic::Id);
#include "neverd/ir/intrinsics/IntegerMemory.def"
#define NEVERD_RISCV_COUNTER_UPDATE(Id, ...) SIDEEFFECT(Intrinsic::Id);
#define NEVERD_RISCV_MISA_UPDATE(Id, ...) SIDEEFFECT(Intrinsic::Id);
#define NEVERD_RISCV_MACHINE_READ(Id, ...) SIDEEFFECT(Intrinsic::Id);
#include "neverd/ir/intrinsics/RISCV/RISCVCSR.def"
#define NEVERD_RISCV_HPM(Id, ...) SIDEEFFECT(Intrinsic::Id);
#define NEVERD_RISCV_COUNTER(Id, ...) SIDEEFFECT(Intrinsic::Id);
#include "neverd/ir/intrinsics/RISCV/RISCVCounter.def"
    SIDEEFFECT(Intrinsic::Syscall);
    SIDEEFFECT(Intrinsic::RISCVFloating);
#define NEVERD_PPC_VMX(...)
#define NEVERD_PPC_VMX_SAT(Id, ...) SIDEEFFECT(Intrinsic::Id);
#include "neverd/ir/intrinsics/PowerPC/PowerPCVMX.def"
    SIDEEFFECT(Intrinsic::PPCFAdd);
    SIDEEFFECT(Intrinsic::PPCFMul);
    SIDEEFFECT(Intrinsic::PPCTrap);
    SIDEEFFECT(Intrinsic::M68KInstructionException);
    SIDEEFFECT(Intrinsic::M68KTestAndSet);
    SIDEEFFECT(Intrinsic::M68KLoadFieldByte);
    SIDEEFFECT(Intrinsic::M68KStoreFieldByte);
#define NEVERD_SPU_EFFECT(Id, ...) SIDEEFFECT(Intrinsic::Id);
#include "neverd/ir/intrinsics/SPU/Effects.def"
#define NEVERD_M68K_INTEGER_TRAP(Name, ...) SIDEEFFECT(Intrinsic::Name);
#include "neverd/ir/intrinsics/M68K/IntegerTrap.def"
    SIDEEFFECT(Intrinsic::X86LinuxStackPointer);
    SIDEEFFECT(Intrinsic::X86LinuxStackCall);
    SIDEEFFECT(Intrinsic::X86LinuxGetUser64);
    SIDEEFFECT(Intrinsic::X86LinuxVaStart);
    SIDEEFFECT(Intrinsic::X86LinuxEncls);
    SIDEEFFECT(Intrinsic::X86LinuxVaEnd);
    SIDEEFFECT(Intrinsic::X86LinuxWarn);
    SIDEEFFECT(Intrinsic::X86LinuxJumpLabel);
#define NEVERD_LINUX_XSTATE(Id, ...) SIDEEFFECT(Intrinsic::Id);
#include "neverd/ir/X86/LinuxXstate.def"
    SIDEEFFECT(Intrinsic::RISCVFPControl);
    SIDEEFFECT(Intrinsic::RawEnvironmentRequirementV1);
    SIDEEFFECT(Intrinsic::ArchitecturalValueV1);
    SIDEEFFECT(Intrinsic::RawReturningCallV1);
#include "neverd/ir/intrinsics/AArch64/intrinsics_aarch64_sideeffect.inc"
#include "neverd/ir/intrinsics/ARM/intrinsics_arm_sideeffect.inc"
#include "neverd/ir/intrinsics/X86/intrinsics_x86_sideeffect.inc"
// Each native arithmetic instruction supplies its own architecturally
// unspecified result bits.
#define NEVERD_PPC_FIXED_POINT(Kind, Id, Value, RecordId, ...)                 \
  SIDEEFFECT(Intrinsic::Id);                                                   \
  SIDEEFFECT(Intrinsic::RecordId);
#include "neverd/ir/intrinsics/PowerPC/PowerPCFixedPoint.def"
// Fresh unpredictable definitions must not be merged with one another.
// Their dead outputs are removed by the validated MedIR DCE rule.
#define NEVERD_MIPS_MERGE_LOAD(Id, ...) SIDEEFFECT(Intrinsic::Id);
#define NEVERD_MIPS_SCALAR_INTRINSIC(Id, ...) SIDEEFFECT(Intrinsic::Id);
#include "neverd/ir/intrinsics/MIPS/MIPSScalar.def"
  }
};

constexpr SideEffectTable kSideEffect;

} // anonymous namespace

bool isSideeffectIntrinsic(Intrinsic Id) {
  auto Idx = static_cast<size_t>(Id);
  return Idx < kCount && kSideEffect.Flags[Idx];
}

uint8_t intrinsicOutputCount(Intrinsic Id) {
  struct MultiOutTable {
    uint8_t Counts[kCount] = {};
    constexpr MultiOutTable() {
      auto MULTI_OUT = [this](Intrinsic IId, uint8_t C) {
        Counts[static_cast<size_t>(IId)] = C;
      };
#include "neverd/ir/intrinsics/intrinsics_multi_output.inc"
    }
  };
  static constexpr MultiOutTable Table;
  auto Idx = static_cast<size_t>(Id);
  return Idx < kCount ? Table.Counts[Idx] : 0;
}

std::optional<std::string> x86SystemRegisterName(Intrinsic Id,
                                                 uint64_t DebugIndex) {
  switch (Id) {
  case Intrinsic::ReadCr0:
  case Intrinsic::WriteCr0:
    return "%cr0";
  case Intrinsic::ReadCr2:
  case Intrinsic::WriteCr2:
    return "%cr2";
  case Intrinsic::ReadCr3:
  case Intrinsic::WriteCr3:
    return "%cr3";
  case Intrinsic::ReadCr4:
  case Intrinsic::WriteCr4:
    return "%cr4";
  case Intrinsic::ReadCr8:
  case Intrinsic::WriteCr8:
    return "%cr8";
  case Intrinsic::ReadDr:
  case Intrinsic::WriteDr:
    // REX.R does not extend the debug register bank: DR8..15 encode #UD.
    if (DebugIndex > 7)
      return std::nullopt;
    return "%dr" + std::to_string(DebugIndex);
  default:
    return std::nullopt;
  }
}

Intrinsic intrinsicFromName(const char *Name) {
  if (!Name)
    return Intrinsic::None;
  if (std::strcmp(Name, "none") == 0)
    return Intrinsic::None;
  if (std::strcmp(Name, "syscall") == 0)
    return Intrinsic::Syscall;
  if (std::strcmp(Name, "raw_environment_requirement_v1") == 0)
    return Intrinsic::RawEnvironmentRequirementV1;
  if (std::strcmp(Name, "architectural_value_v1") == 0)
    return Intrinsic::ArchitecturalValueV1;
  if (std::strcmp(Name, "raw_returning_call_v1") == 0)
    return Intrinsic::RawReturningCallV1;
  for (size_t I = 0; I < kCount; ++I) {
    auto IId = static_cast<Intrinsic>(I);
    if (auto *C = intrinsicCName(IId))
      if (std::strcmp(C, Name) == 0)
        return IId;
    if (auto *A = intrinsicAsmMnemonic(IId))
      if (std::strcmp(A, Name) == 0)
        return IId;
  }
  return Intrinsic::None;
}

} // namespace neverd

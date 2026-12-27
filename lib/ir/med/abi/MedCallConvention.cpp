//===- MedCallConvention.cpp - Calling-convention registry ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/MedCallConvention.h"

namespace neverd {

extern const CallArgumentConvention Win64CallArguments;
extern const CallArgumentConvention SysVX64CallArguments;
extern const CallArgumentConvention I386CallArguments;
extern const CallArgumentConvention DarwinAArch64CallArguments;
extern const CallArgumentConvention WindowsAArch64CallArguments;
extern const CallArgumentConvention AAPCS32CallArguments;
extern const CallArgumentConvention AAPCS64CallArguments;
#define NEVERD_MIPS_TARGET(Name, Spelling, Triple)                             \
  extern const CallArgumentConvention Name##CallArguments;
#include "neverd/MIPSTargets.def"

#define NEVERD_ELF_INTEGER_TARGET(Name, LLVMArch, Spelling)                    \
  static const CallArgumentConvention Name##Arguments = {                      \
      .TheArch = Arch::Name,                                                   \
      .Format = BinaryFormat::ELF,                                             \
      .ImportArgumentsFromPrototype = true,                                    \
      .PairAlignedWideArguments = isXtensa(Arch::Name),                        \
      .IntegerParametersUseFullRegisters = true,                               \
      .ArgumentsFromCallSetup = true,                                          \
  };
#include "neverd/ELFIntegerTargets.def"

bool summaryListsNoParameters(const CallArgumentConvention &Convention,
                              const GPRReadWidths &Reads,
                              bool GoRegisterArguments) {
  return !GoRegisterArguments && Convention.SummaryListsNoParameters &&
         Convention.SummaryListsNoParameters(Reads);
}

const CallArgumentConvention *callArgumentConvention(Arch A, BinaryFormat F) {
  static constexpr const CallArgumentConvention *Conventions[] = {
      &Win64CallArguments,          &SysVX64CallArguments,
      &I386CallArguments,           &DarwinAArch64CallArguments,
      &WindowsAArch64CallArguments, &AAPCS32CallArguments,
      &AAPCS64CallArguments,
#define NEVERD_MIPS_TARGET(Name, Spelling, Triple) &Name##CallArguments,
#include "neverd/MIPSTargets.def"
#define NEVERD_ELF_INTEGER_TARGET(Name, LLVMArch, Spelling) &Name##Arguments,
#include "neverd/ELFIntegerTargets.def"
  };
  for (BinaryFormat Wanted : {F, BinaryFormat::Unknown})
    for (const CallArgumentConvention *C : Conventions)
      if (C->TheArch == A && C->Format == Wanted)
        return C;
  return nullptr;
}

/// Whether an operation, a join or a call of \p Func defines \p V.
static bool isDefinedIn(const MedFunc &Func, const MedVar &V) {
  const auto Defines = [&](const MedVar &Value) {
    return Value.Kind == V.Kind && Value.Id == V.Id && Value.SSAVer == V.SSAVer;
  };
  if (llvm::any_of(Func.CallClobbers, [&](const MedCallClobber &Clobber) {
        return Defines(Clobber.Value);
      }))
    return true;
  for (const MedBlock &Block : Func.Blocks) {
    if (llvm::any_of(Block.Phis,
                     [&](const PhiNode &Phi) { return Defines(Phi.Output); }))
      return true;
    for (const MedOp &Op : Block.Ops) {
      // An entry self-copy names the incoming value; it defines none.
      if ((Defines(Op.Output) &&
           !(Op.Opcode == NdOp::COPY && Op.NumInputs >= 1 &&
             Op.Inputs[0] == Op.Output)) ||
          llvm::any_of(Op.IntrinsicOutputs, Defines))
        return true;
    }
  }
  return false;
}

bool holdsUndefinedIncomingScratch(const MedFunc &Func, Arch TheArch,
                                   BinaryFormat Format, const MedVar &V) {
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  if (!isUndefinedIncomingScratch(
          TRI, TheArch, callArgumentConvention(TheArch, Format),
          TRI.integerArgumentLayout(Format).Registers, V))
    return false;
  const std::optional<unsigned> Family = gprFamilyOf(TheArch, V.RegOff);
  if (llvm::any_of(Func.Params, [&](const MedVar &Param) {
        return Param.RegOff != kNoParamReg &&
               gprFamilyOf(TheArch, Param.RegOff) == Family;
      }))
    return false;
  return !isDefinedIn(Func, V);
}

bool isIncomingRegisterSave(const TargetRegInfo &TRI, BinaryFormat Format,
                            const MedVar &V, const MedFunc *Func) {
  return V.Kind == MedVar::Reg && V.SSAVer == 0 &&
         (TRI.isCalleeSaveReg(V.RegOff) || TRI.isLinkRegister(V.RegOff) ||
          TRI.callPreservedPrefixSize(V.RegOff, V.Size, Format) != 0) &&
         !isIncomingRegisterParameter(Func, V) &&
         !(Func && isDefinedIn(*Func, V));
}

std::optional<CallingConv> callingConventionOf(Arch A, BinaryFormat F) {
  switch (A) {
  case Arch::X64:
    return F == BinaryFormat::COFF ? CallingConv::Win64
                                   : CallingConv::SysV_AMD64;
  case Arch::AArch64:
  case Arch::ARM:
    return CallingConv::ARM_AAPCS;
  case Arch::MIPS32:
  case Arch::MIPS32EL:
  case Arch::MIPS64O32:
  case Arch::MIPS64O32EL:
    return CallingConv::MIPS_O32;
  case Arch::MIPS64N32:
  case Arch::MIPS64N32EL:
    return CallingConv::MIPS_N32;
  case Arch::MIPS64:
  case Arch::MIPS64EL:
    return CallingConv::MIPS_N64;
  case Arch::MIPS64EABIEL:
    return CallingConv::MIPS_EABI64;
  default:
    return std::nullopt;
  }
}

} // namespace neverd

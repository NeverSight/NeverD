//===- RISCVCounterSource.h - Native counter reads --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_RISCV_RISCVCOUNTERSOURCE_H
#define NEVERD_BACKEND_RISCV_RISCVCOUNTERSOURCE_H

#include "neverd/ir/intrinsics/RISCV/RISCVCSR.h"
#include "neverd/ir/intrinsics/RISCV/RISCVCounter.h"

#include "llvm/ADT/Twine.h"

#include <string>

namespace neverd::riscv {
#define NEVERD_RISCV_CSR_ASM(Text, Constraints, Read, Discard)                 \
  inline constexpr char CSRReadAsm[] = Text;                                   \
  inline constexpr char CSRReadConstraints[] = Constraints;                    \
  inline constexpr char CSRReadSource[] = Read;                                \
  inline constexpr char CSRDiscardSource[] = Discard;
#include "neverd/ir/intrinsics/RISCV/RISCVCSR.def"
#define NEVERD_RISCV_HPM_NAME(Prefix, HighSuffix)                              \
  inline constexpr char HPMName[] = Prefix;                                    \
  inline constexpr char HPMHighSuffix[] = HighSuffix;
#include "neverd/ir/intrinsics/RISCV/RISCVCounter.def"

#define NEVERD_RISCV_MISA_ASM(Align, Half, Zero, Tied, Input)                  \
  inline constexpr char MISAAlign[] = Align, MISAHalfword[] = Half,            \
                        MISAZero[] = Zero, MISATied[] = Tied,                  \
                        MISAInput[] = Input;
#include "neverd/backend/RISCV/RISCVMISACodeGen.inc"
#include "neverd/ir/intrinsics/RISCV/RISCVCSR.def"

inline std::string csrUpdateSource(const std::string &Text,
                                   const std::string &Operand, bool ReadsOld,
                                   bool Used, const std::string &Local) {
  const std::string Input = "(__UINTPTR_TYPE__)(" + Operand + ")";
  const std::string Asm = "__asm__ volatile (\"" + Text + "\"";
  if (!ReadsOld)
    return Asm + " :: \"r\"(" + Input + ") : \"memory\")";
  // A writable tied register cannot become x0, even for a known zero mask.
  return "(__extension__ ({ __UINTPTR_TYPE__ " + Local + " = " + Input + "; " +
         Asm + " : \"+r\"(" + Local + ") :: \"memory\"); " +
         (Used ? Local + "; " : "") + "}))";
}

struct MachineCounterAssembly {
  Intrinsic Id;
  const char *Mnemonic;
  const char *Text;
  const char *Constraints;

  bool readsOld() const { return Id != Intrinsic::RISCVWriteMachineCounter; }

  std::string source(const MachineCounter &Counter, const std::string &Operand,
                     bool Used) const {
    std::string Instruction = std::string(Mnemonic) + " " +
                              (readsOld() ? "%0" : MISAZero) + ", " +
                              Counter.Name + ", %0";
    return csrUpdateSource(Instruction, Operand, readsOld(), Used,
                           "__nd_counter");
  }
};

inline constexpr MachineCounterAssembly MachineCounterForms[] = {
#define NEVERD_RISCV_COUNTER_UPDATE(Id, Value, Name, Mnemonic, Text,           \
                                    Constraints)                               \
  {Intrinsic::Id, #Mnemonic, Text, Constraints},
#include "neverd/ir/intrinsics/RISCV/RISCVCSR.def"
};

inline const MachineCounterAssembly *machineCounterAssembly(Intrinsic Id) {
  for (const auto &Form : MachineCounterForms)
    if (Form.Id == Id)
      return &Form;
  return nullptr;
}

struct MISAAssembly {
  Intrinsic Id;
  const char *Mnemonic;

  bool readsOld() const { return Id != Intrinsic::RISCVWriteMISA; }
  const char *constraints() const { return readsOld() ? MISATied : MISAInput; }

  std::string text(bool Halfword, bool LLVM) const {
    const char *Sep = LLVM ? "\n\t" : "\\n\\t";
    const char *Reg = LLVM ? "$0" : "%0";
    std::string Text = MISAAlign;
    if (Halfword)
      Text += std::string(Sep) + MISAHalfword;
    Text += std::string(Sep) + Mnemonic + " " + (readsOld() ? Reg : MISAZero) +
            ", " + MISAName + ", " + Reg;
    // A halfword-site write cannot raise IALIGN. Restore the word boundary
    // for the compiler's next instruction, label or function.
    if (Halfword)
      Text += std::string(Sep) + MISAHalfword;
    return Text;
  }

  std::string source(bool Halfword, const std::string &Operand,
                     bool Used) const {
    return csrUpdateSource(text(Halfword, false), Operand, readsOld(), Used,
                           "__nd_misa");
  }
};

inline constexpr MISAAssembly MISAForms[] = {
#define NEVERD_RISCV_MISA_UPDATE(Id, Value, Name, Mnemonic)                    \
  {Intrinsic::Id, #Mnemonic},
#include "neverd/ir/intrinsics/RISCV/RISCVCSR.def"
};

inline const MISAAssembly *misaAssembly(Intrinsic Id) {
  for (const auto &Form : MISAForms)
    if (Form.Id == Id)
      return &Form;
  return nullptr;
}

inline std::string counterSource(const llvm::Twine &Instruction,
                                 const char *Local) {
  return (llvm::Twine("(__extension__ ({ __UINTPTR_TYPE__ ") + Local +
          "; __asm__ volatile (\"" + Instruction + "\" : \"=r\" (" + Local +
          ")); " + Local + "; }))")
      .str();
}

inline std::string counterSource(const CounterRead &Read) {
  return counterSource(llvm::Twine(Read.Mnemonic) + " %0",
                       Read.Kind == Counter::Cycle ? "__nd_cycle"
                                                   : "__nd_counter");
}

inline std::string csrSource(const llvm::Twine &Name, bool ResultUsed,
                             const char *Local) {
  if (!ResultUsed)
    return (llvm::Twine("__asm__ volatile (\"") + CSRDiscardSource + Name +
            "\" : :)")
        .str();
  return counterSource(llvm::Twine(CSRReadSource) + Name, Local);
}

inline std::string hpmSource(CounterSample Read, bool ResultUsed) {
  return csrSource(llvm::Twine(HPMName) + llvm::Twine(Read.Index) +
                       (Read.HighHalf ? HPMHighSuffix : ""),
                   ResultUsed, "__nd_counter");
}
} // namespace neverd::riscv

#endif // NEVERD_BACKEND_RISCV_RISCVCOUNTERSOURCE_H

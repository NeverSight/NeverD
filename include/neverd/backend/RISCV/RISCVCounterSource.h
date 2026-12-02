//===- RISCVCounterSource.h - Native counter reads --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_RISCV_RISCVCOUNTERSOURCE_H
#define NEVERD_BACKEND_RISCV_RISCVCOUNTERSOURCE_H

#include "neverd/ir/intrinsics/RISCV/RISCVCounter.h"

#include "llvm/ADT/Twine.h"

#include <string>

namespace neverd::riscv {
#define NEVERD_RISCV_HPM_ASM(Text, Constraints, Source, Discard, HighSuffix)   \
  inline constexpr char HPMReadAsm[] = Text;                                   \
  inline constexpr char HPMReadConstraints[] = Constraints;                    \
  inline constexpr char HPMReadSource[] = Source;                              \
  inline constexpr char HPMDiscardSource[] = Discard;                          \
  inline constexpr char HPMHighSuffix[] = HighSuffix;
#include "neverd/ir/intrinsics/RISCV/RISCVCounter.def"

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

inline std::string hpmSource(CounterSample Read, bool ResultUsed) {
  const char *Suffix = Read.HighHalf ? HPMHighSuffix : "";
  if (!ResultUsed)
    return (llvm::Twine("__asm__ volatile (\"") + HPMDiscardSource +
            llvm::Twine(Read.Index) + Suffix + "\" : :)")
        .str();
  return counterSource(llvm::Twine(HPMReadSource) + llvm::Twine(Read.Index) +
                           Suffix,
                       "__nd_counter");
}
} // namespace neverd::riscv

#endif // NEVERD_BACKEND_RISCV_RISCVCOUNTERSOURCE_H

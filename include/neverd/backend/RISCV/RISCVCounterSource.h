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

//===- AArch64CounterOrdering.h - Dependent reads at SP ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_INTRINSICS_AARCH64_AARCH64COUNTERORDERING_H
#define NEVERD_IR_INTRINSICS_AARCH64_AARCH64COUNTERORDERING_H

#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/Twine.h"

#include <string>

namespace neverd {

// The scratch register may alias the input: both reads precede its write.
// Keep the sequence indivisible so neither C nor LLVM can fold the EOR.
inline std::string aarch64CounterOrderingAssembly(llvm::StringRef Scratch,
                                                  llvm::StringRef Value) {
  return (llvm::Twine("eor ") + Scratch + ", " + Value + ", " + Value +
          "; add " + Scratch + ", sp, " + Scratch + "; ldr xzr, [" + Scratch +
          "]")
      .str();
}

} // namespace neverd

#endif // NEVERD_IR_INTRINSICS_AARCH64_AARCH64COUNTERORDERING_H

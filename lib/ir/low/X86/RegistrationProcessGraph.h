//===- RegistrationProcessGraph.h - PE32 callback control flow -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Inventory the physical instructions reached from application entries,
/// including the independent entries named by the installed exception tables.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_X86_REGISTRATIONPROCESSGRAPH_H
#define NEVERD_IR_LOW_X86_REGISTRATIONPROCESSGRAPH_H

#include "neverd/Common.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"

#include <capstone/x86.h>
#include <map>
#include <optional>
#include <set>

namespace neverd {
struct BinaryImage;
namespace registration_state {
struct PE32ProcessInstruction {
  uint32_t Id = 0;
  uint16_t Size = 0;
  va_t Owner = InvalidVA;
  va_t Callee = InvalidVA;
  va_t ImportSlot = InvalidVA;
  llvm::SmallVector<va_t, 2> Successors;
  llvm::SmallVector<va_t, 2> Predecessors;
  llvm::SmallVector<cs_x86_op, 2> Operands;
  llvm::SmallVector<uint16_t, 3> WrittenRegisters;
  bool RelocatedImmediate = false;
  bool RelocatedMemory = false;
};

/// Ordinary control flow and callback entries in one unchanged source image.
/// A physical call edge or imported slot supplies no memory-effect contract.
struct PE32ProcessGraph {
  std::set<va_t> ExternalEntries;
  std::map<va_t, PE32ProcessInstruction> Code;
  std::map<va_t, std::set<va_t>> Callers;
  std::map<va_t, std::set<va_t>> Callbacks;
};

std::optional<PE32ProcessGraph>
buildPE32ProcessGraph(const BinaryImage &Image, llvm::ArrayRef<va_t> Roots,
                      size_t &Work);
} // namespace registration_state
} // namespace neverd
#endif

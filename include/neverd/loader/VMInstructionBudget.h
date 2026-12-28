//===- VMInstructionBudget.h - Shared bytecode listing budget ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// An optional whole-document bound on the instructions the code readers
/// retain. A failed body contributes no rows. Exhaustion is distinct from
/// a malformed body: a document must not publish just the bodies that fit.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_VMINSTRUCTIONBUDGET_H
#define NEVERD_LOADER_VMINSTRUCTIONBUDGET_H

#include <cstddef>

namespace neverd {
struct VMInstructionBudget {
  size_t Remaining;
  bool Exceeded = false;
};
} // namespace neverd

#endif // NEVERD_LOADER_VMINSTRUCTIONBUDGET_H

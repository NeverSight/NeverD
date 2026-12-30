//===- CLogicalCondition.h - Group composed C conditions --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Join printed branch conditions after forwarding or inversion.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_C_CLOGICALCONDITION_H
#define NEVERD_BACKEND_C_CLOGICALCONDITION_H

#include "CSourceRecorder.h"

#include "neverd/backend/Limits.h"

#include "llvm/ADT/StringRef.h"

#include <string>
#include <utility>

namespace neverd {

inline std::string logicalConditionOperand(std::string Text, bool IsAnd) {
  const char *Nested = IsAnd ? "||" : "&&";
  if (Text.find(Nested) != std::string::npos)
    return "(" + std::move(Text) + ")";
  return Text;
}

inline std::string joinLogicalConditions(std::string Left, std::string Right,
                                         bool IsAnd) {
  return logicalConditionOperand(std::move(Left), IsAnd) +
         (IsAnd ? " && " : " || ") +
         logicalConditionOperand(std::move(Right), IsAnd);
}

/// Through an integer view even a simple name can expand to a long
/// expression. Measure only visible text and allow for the longer transfer.
inline bool fitsLoopGuard(llvm::StringRef Condition, int Level, bool Chained,
                          const CSourceRecorder *Recorder) {
  std::string Storage;
  if (Recorder)
    Condition = Recorder->plain(Condition, Storage);
  constexpr llvm::StringLiteral Indent = "    ";
  constexpr llvm::StringLiteral Guard = "if () continue;";
  constexpr llvm::StringLiteral Chain = "} else ";
  const size_t Prefix = Level * Indent.size() + (Chained ? Chain.size() : 0);
  return !Condition.contains('\n') &&
         Prefix + Condition.size() + Guard.size() <=
             limits::backend::kCCompactLoopGuardColumns;
}

} // namespace neverd

#endif // NEVERD_BACKEND_C_CLOGICALCONDITION_H

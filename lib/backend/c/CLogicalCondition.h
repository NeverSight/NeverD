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

} // namespace neverd

#endif // NEVERD_BACKEND_C_CLOGICALCONDITION_H

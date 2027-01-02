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
#include "neverd/backend/c/render/CTypeFormat.h"

#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/raw_ostream.h"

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
inline bool fitsShortGuard(llvm::StringRef Condition, int Level, bool Chained,
                           const CSourceRecorder *Recorder,
                           llvm::StringRef Transfer = "continue;") {
  std::string Storage;
  if (Recorder)
    Condition = Recorder->plain(Condition, Storage);
  constexpr llvm::StringLiteral Indent = "    ";
  constexpr llvm::StringLiteral Guard = "if () ";
  constexpr llvm::StringLiteral Chain = "} else ";
  const size_t Prefix = Level * Indent.size() + (Chained ? Chain.size() : 0);
  return !Condition.contains('\n') &&
         Prefix + Condition.size() + Guard.size() + Transfer.size() <=
             limits::backend::kCCompactGuardColumns;
}

/// A single leaf return may need a cast, a long printed parameter
/// or a diagnostic. Measure its visible line, keeping the original
/// statement bytes and source positions in either layout.
inline void
writeGuardedReturn(llvm::raw_ostream &Out, llvm::StringRef Condition, int Level,
                   bool Chained, CSourceRecorder *Recorder,
                   llvm::function_ref<void(llvm::raw_ostream &)> Write) {
  llvm::SmallString<limits::backend::kCCompactGuardColumns> Body;
  llvm::raw_svector_ostream Buffer(Body);
  const auto First = Recorder ? Recorder->positionBuffer() : 0;
  Write(Buffer);
  std::string Storage;
  llvm::StringRef Line =
      Recorder ? Recorder->plain(Body.str(), Storage) : Body.str();
  const bool Compact =
      Line.consume_back("\n") && !Line.contains('\n') &&
      (Line.starts_with("return ") || Line == "return;") &&
      fitsShortGuard(Condition, Level, Chained, Recorder, Line);
  Out << "if (" << Condition << ") ";
  if (!Compact) {
    Out << "{\n";
    emitCIndent(Out, Level + 1);
  }
  if (Recorder && Recorder->recordsPositions())
    Recorder->appendPositionBuffer(First, Body.size(), Out.tell());
  Out << Body;
  if (!Compact) {
    emitCIndent(Out, Level);
    Out << "}\n";
  }
}

} // namespace neverd

#endif // NEVERD_BACKEND_C_CLOGICALCONDITION_H

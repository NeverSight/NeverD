//===- CSwitchLabels.h - Place aliases of one C switch arm ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Keep short numeric labels that enter the same arm on one line.
/// The writer still owns the arm, its labels, and their source locations.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_C_CSWITCHLABELS_H
#define NEVERD_BACKEND_C_CSWITCHLABELS_H

#include "CSourceRecorder.h"

#include "neverd/backend/Limits.h"
#include "neverd/backend/c/render/CTypeFormat.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/raw_ostream.h"

#include <cstddef>
#include <string>

namespace neverd {

/// Start a fresh row for each arm. Symbolic names, default, and values
/// carrying comments keep their own lines.
class CaseLabelRow {
  size_t Column = 0;

public:
  void start(llvm::raw_ostream &Out, int Level, llvm::StringRef Value,
             const CSourceRecorder *Recorder) {
    std::string Storage;
    if (Recorder)
      Value = Recorder->plain(Value, Storage);
    constexpr size_t Limit = limits::backend::kCCompactGuardColumns;
    constexpr llvm::StringLiteral Indent = "    ",
                                  Label = "case :", Open = " {";
    const size_t Width = Value.size() + Label.size();
    Value.consume_front("-");
    const bool Number =
        !Value.empty() && llvm::isDigit(Value.front()) &&
        Value.find_first_not_of("0123456789abcdefABCDEFxXuUlL") ==
            llvm::StringRef::npos;
    const bool Join =
        Number && Column && Column + 1 + Width + Open.size() <= Limit;
    if (Column)
      Out << (Join ? ' ' : '\n');
    if (Join) {
      ++Column;
    } else {
      emitCIndent(Out, Level);
      Column = Indent.size() * Level;
    }
    Column = Number ? Column + Width : Limit;
  }
};

} // namespace neverd

#endif // NEVERD_BACKEND_C_CSWITCHLABELS_H

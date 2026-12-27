//===- HighCValueNames.h - The names HighC makes up ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Keeps the names HighC makes up for a function's values clear of the names
/// the program gives its own variables, functions and objects.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_HIGHC_HIGHCVALUENAMES_H
#define NEVERD_LIB_BACKEND_C_HIGHC_HIGHCVALUENAMES_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"

namespace neverd {

/// The numbers that names of the program hold in the forms HighC gives its
/// own: `v3` for a variable and `t5` or `t5_1` for a temporary. HighC's
/// numbers pass over them, so that a name in a function is one value.
class HeldValueNumbers {
public:
  /// Holds the number of \p Name, where the name has one of those forms.
  void hold(llvm::StringRef Name);

  /// The numbers HighC's variable and temporary \p Number take.
  int variable(int Number) const { return passOver(Variables, Number); }
  int temporary(int Number) const { return passOver(Temporaries, Number); }

private:
  using Numbers = llvm::SmallVector<int, 0>;
  static int passOver(const Numbers &Held, int Number);

  /// In ascending order.
  Numbers Variables, Temporaries;
};

/// The names a definition gives storage and values of its own.
llvm::ArrayRef<llvm::StringLiteral> writerVariableNames();

/// Whether HighC gives \p Name, or a name of its form, to a variable that is
/// none of the program's: one of writerVariableNames(), or an unnamed stack
/// slot's (`var_m48`).
bool isWriterVariableName(llvm::StringRef Name);

} // namespace neverd

#endif // NEVERD_LIB_BACKEND_C_HIGHC_HIGHCVALUENAMES_H

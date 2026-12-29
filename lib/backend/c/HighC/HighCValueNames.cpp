//===- HighCValueNames.cpp - The names HighC makes up --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Recognizes, among the program's names, those of the forms HighC gives the
/// values and the storage it names itself.
//===----------------------------------------------------------------------===//

#include "HighCValueNames.h"

#include "HighCWriter.h"

#include "neverd/support/HighCValueNumber.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"

namespace neverd {
namespace {

constexpr llvm::StringLiteral SEHExceptionCode = "seh_exception_code";
constexpr llvm::StringLiteral WriterNames[] = {kFrameStorageName, "frame_base",
                                               "eh_exception", "eh_selector",
                                               SEHExceptionCode};

} // namespace

void HeldValueNumbers::hold(llvm::StringRef Name) {
  const auto Number = highCValueNumber(Name);
  if (!Number)
    return;
  auto &Held = Name.front() == 'v' ? Variables : Temporaries;
  const auto At = llvm::lower_bound(Held, *Number);
  if (At == Held.end() || *At != *Number)
    Held.insert(At, *Number);
}

int HeldValueNumbers::passOver(const Numbers &Held, int Number) {
  for (const int Taken : Held) {
    if (Taken > Number)
      break;
    ++Number;
  }
  return Number;
}

llvm::ArrayRef<llvm::StringLiteral> writerVariableNames() {
  return WriterNames;
}

bool isWriterVariableName(llvm::StringRef Name) {
  if (llvm::is_contained(WriterNames, Name))
    return true;
  if (Name.consume_front(SEHExceptionCode))
    return Name.consume_front("_") && isHighCNumber(Name);
  if (!Name.consume_front("var_"))
    return false;
  Name.consume_front("m");
  return !Name.empty() && llvm::all_of(Name, [](char C) {
    return llvm::isDigit(C) || (C >= 'A' && C <= 'F');
  });
}

} // namespace neverd

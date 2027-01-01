//===- NeverDObjectOutput.h - Object table output -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_NEVERDOBJECTOUTPUT_H
#define NEVERD_TOOLS_NEVERDOBJECTOUTPUT_H

#include "llvm/Support/Error.h"
#include "llvm/Support/JSON.h"

#include <string>
#include <vector>

namespace neverd::cli {

struct ObjectTableSelection {
#define NEVERD_OBJECT_TABLE(Option, ID, Help) bool Option = false;
#include "NeverDObjectTables.def"
  std::vector<std::string> Named;

  void apply(llvm::json::Object &Request) const;
};

void interruptObjectInspection(int);
bool objectInspectionInterrupted();

int emitObjectReport(llvm::Expected<llvm::json::Object> Result, bool AsJSON,
                     bool Multiple = false);

} // namespace neverd::cli

#endif // NEVERD_TOOLS_NEVERDOBJECTOUTPUT_H

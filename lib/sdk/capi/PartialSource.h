//===- PartialSource.h - Instruction-local pseudocode ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_SDK_CAPI_PARTIALSOURCE_H
#define NEVERD_LIB_SDK_CAPI_PARTIALSOURCE_H

#include "neverd/Common.h"

#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/StringRef.h"

#include <map>
#include <string>
#include <utility>
#include <vector>

namespace neverd {
class Decoder;
struct DecodedInsn;
struct PipelineFunctionAudit;

namespace sdk {
struct Session;

/// A reading aid, not a C definition. A row's byte offset and original
/// address allow navigation without inventing an IR operation or sequence.
struct PartialSource {
  std::string Text;
  std::vector<std::pair<size_t, va_t>> Rows;
};

/// The same proven starts and warnings serve both partial pseudocode and
/// assembly-only inspection. A byte directive has no decoded instruction.
/// A reader is available only during a successfully lifted visit. BranchTarget
/// names an encoded direct branch, never an instruction-local predicate.
struct PartialInstruction {
  const DecodedInsn *Decoded;
  llvm::StringRef Text;
  llvm::StringRef Diagnostic;
  const Decoder *Reader = nullptr;
  va_t BranchTarget = InvalidVA;
};
using PartialInstructionPrinter =
    llvm::function_ref<std::string(const PartialInstruction &)>;
std::map<va_t, std::string>
partialInstructionLines(Session &S, const PipelineFunctionAudit &Audit,
                        PartialInstructionPrinter Print, std::string &Name);

PartialSource renderPartialSource(Session &S,
                                  const PipelineFunctionAudit &Audit);

} // namespace sdk
} // namespace neverd

#endif // NEVERD_LIB_SDK_CAPI_PARTIALSOURCE_H

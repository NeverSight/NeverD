//===- IRHelp.h - Built-in LowIR and MedIR operation reference -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What each LowIR and MedIR operation does, how an operand reads, and
/// worked examples, in the workbench's interface languages. The reference is
/// data embedded from resources/ir, so a lookup reads no file and calls no
/// model, and it needs no loaded binary or architecture: the operations are
/// the same for every instruction set. Every frontend reads the same reply:
/// the C API's JSON for the CLI and integrators, the worker's `ir_help`
/// operation for the workbench.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SDK_CAPI_IRHELP_H
#define NEVERD_SDK_CAPI_IRHELP_H

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/JSON.h"

namespace neverd::sdk::ir_help {

/// What \p Name means, in \p Language. \p Name is an operation as a table or a
/// dump spells it (`INT_ADD`, `int_add`; anything after the first word, such as
/// the memory ordering a row shows beside its opcode, is ignored) or the key of
/// a topic that explains the notation (`lowir`, `medir`, `operands`,
/// `ordering`). \p Language is read as instruction_help::canonicalLanguage()
/// reads it. The reply says `found` or not; when it is not, `reason` names why
/// (`no_entry` or `data_error`) and `message` says it in the language.
llvm::json::Object lookup(llvm::StringRef Name, llvm::StringRef Language);

/// Every operation the reference documents, in the order it teaches them
/// (grouped by kind), then the topics.
llvm::json::Object list(llvm::StringRef Language);

} // namespace neverd::sdk::ir_help

#endif // NEVERD_SDK_CAPI_IRHELP_H

//===- Operands.h - What CPython instruction operands stand for -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The code-object entry an instruction operand designates, as a report shows
/// it beside the operand: a constant in Python spelling, a name, a local, a
/// cell or free variable, or a comparison. A reader of a disassembly needs
/// them to know what `LOAD_CONST 6` loads. The decoders call these after they
/// checked the operand against its table.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_ANALYSIS_BYTECODE_PYTHON_OPERANDS_H
#define NEVERD_ANALYSIS_BYTECODE_PYTHON_OPERANDS_H

#include "Artifacts.h"

#include "llvm/Support/JSON.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace neverd::python {
namespace limits {
/// An operand's text is shown beside it up to this many bytes; a longer
/// entry is named by its place in the function's table ("constants[6]").
inline constexpr size_t kOperandTextBytes = 48;
/// One entry of a function's constant table is shown up to this many bytes,
/// marked where it is cut.
inline constexpr size_t kConstantTextBytes = 1024;
/// All constant tables of a job are shown up to this many bytes; an entry
/// past them is null and its function says its table is incomplete.
inline constexpr size_t kConstantTableBytes = 256 << 10;
} // namespace limits

/// \p O in Python spelling. Past \p Cap bytes the text is cut and ends in
/// " ... (cut)".
std::string constantText(const Object &O, size_t Cap);
/// The text of constant operand \p Index of \p C, or "constants[Index]" for
/// a long one.
std::string constantOperand(const Code &C, uint32_t Index);
/// The text of entry \p Index of name table \p Table, which a report calls
/// \p TableName, or "TableName[Index]" for a long one.
std::string nameOperand(const Object &Table, llvm::StringRef TableName,
                        uint32_t Index);
/// The cell or free variable closure operand \p Index of \p C designates: an
/// entry of the one local table from 3.11, of the cells and then the free
/// variables before.
std::string closureOperand(const Code &C, uint32_t Index);
/// The comparison a COMPARE_OP operand selects in \p C's version.
std::string comparisonOperand(const Code &C, uint32_t Operand);
/// The operator an immediate operand of \p Mnemonic selects: BINARY_OP's
/// arithmetic, IS_OP's and CONTAINS_OP's negation. Empty for other opcodes.
std::string operatorOperand(llvm::StringRef Mnemonic, uint32_t Operand);
/// The tables operands index, as a function row shows them: "constants",
/// "names" and "locals" (with "cells" and "free" before 3.11), and
/// "constants_complete": false when the job's constant text ran out.
void attachOperandTables(Job &J, const Code &C, llvm::json::Object &Row);
} // namespace neverd::python

#endif // NEVERD_ANALYSIS_BYTECODE_PYTHON_OPERANDS_H

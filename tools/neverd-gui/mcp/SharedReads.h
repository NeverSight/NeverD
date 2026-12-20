//===- SharedReads.h - Reads a shared session answers -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The worker reads a shared workbench session answers for an attached
/// client: the operations of the binary query tools, and the reads that
/// the tools compose.
///
/// The broker forwards a read through the workbench's query service, which
/// admits reads by its own list. A read named here and missing there is
/// offered to the client as a tool and refused when called, so the query
/// service's tests check both admission and coverage of the raw reads
/// used by attached clients. File-only tools, local mode assumptions and
/// the client-composed overview are not broker operations.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_NEVERD_GUI_MCP_SHAREDREADS_H
#define NEVERD_TOOLS_NEVERD_GUI_MCP_SHAREDREADS_H

#include <QSet>
#include <QString>

namespace neverd::gui {

inline const QSet<QString> &sharedSessionReads() {
  static const QSet<QString> Reads{"metadata",
                                   "functions",
                                   "disasm",
                                   "bytes",
                                   "decompile",
                                   "cfg",
                                   "xrefs",
                                   "strings",
                                   "imports",
                                   "string_references",
                                   "call_paths",
                                   "call_tree",
                                   "search",
                                   "resolve",
                                   "file_bytes",
                                   "binary_layout",
                                   "cfg_summary",
                                   "function_type",
                                   "stack_frame",
                                   "source_variables",
                                   "local_types",
                                   "local_type",
                                   "unwind_frame",
                                   "register_flow",
                                   "classes",
                                   "call_arguments",
                                   "symbolic_explore",
                                   "concolic_execute",
                                   "emulate_process",
                                   "emulate_driver_init",
                                   "simplify_expression",
                                   "solve_constraints",
                                   "optimize_llvm_ir"};
  return Reads;
}

} // namespace neverd::gui

#endif // NEVERD_TOOLS_NEVERD_GUI_MCP_SHAREDREADS_H

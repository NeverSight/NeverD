//===- X64LoadReturn.h - Win64 field load results --------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Recover a source declaration for a directly called, omitted Win64 leaf.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_PIPELINE_X86_X64LOADRETURN_H
#define NEVERD_LIB_PIPELINE_X86_X64LOADRETURN_H

namespace neverd {
struct BinaryImage;
class DebugContext;
struct PipelineResult;

void bindWin64LoadResult(const BinaryImage &Image, PipelineResult &Result,
                         const DebugContext *Debug);
} // namespace neverd

#endif // NEVERD_LIB_PIPELINE_X86_X64LOADRETURN_H

//===- ThumbByteArguments.h - Narrow Thumb source inputs -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Source-only narrowing for AAPCS32 parameters with agreeing definition
/// and caller evidence. Does not change the word that the ABI transports.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_PIPELINE_ARM_THUMBBYTEARGUMENTS_H
#define NEVERD_LIB_PIPELINE_ARM_THUMBBYTEARGUMENTS_H

namespace neverd {
struct BinaryImage;
class DebugContext;
struct PipelineResult;
namespace pipeline_detail {
void refineThumbByteInputs(const BinaryImage &Image, PipelineResult &Result,
                           const DebugContext *Debug);
} // namespace pipeline_detail
} // namespace neverd

#endif // NEVERD_LIB_PIPELINE_ARM_THUMBBYTEARGUMENTS_H

//===- PipelineAnalysis.h - Display-only recovery policy -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Private admission of decoded analysis bodies without native ABI claims.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_PIPELINE_PIPELINEANALYSIS_H
#define NEVERD_LIB_PIPELINE_PIPELINEANALYSIS_H

#include "neverd/Common.h"

#include <set>

namespace neverd {
struct BinaryImage;
struct LowFunc;
struct PipelineOptions;
} // namespace neverd

namespace neverd::pipeline_detail {

/// Checked PE32 registration entries in this source request. Callback code
/// is also visible in whole-image runs. A frame proof is requested only for
/// an explicitly selected function whose original C++ try table checks out,
/// or, in a machine-faithful lift, whose SEH scope table checks out.
struct AnalysisRegistrationSelection {
  std::set<va_t> Callbacks;
  std::set<va_t> SelectedCxxTries;
  std::set<va_t> SelectedSEHScopes;
};
AnalysisRegistrationSelection
analysisRegistrationSelection(const BinaryImage &Image,
                              const PipelineOptions &Options);

/// Where the normal path of an x86 `__finally` calls in past the registers its
/// handler reloads: code of the function that holds the body, not functions.
std::set<va_t> analysisFinallyInteriors(const BinaryImage &Image,
                                        const PipelineOptions &Options);

/// Every instruction has operations, but native state proof may be incomplete.
/// Decode/lift failures and ambiguous local returns still disqualify the body.
bool hasAnalysisInstructionBody(const LowFunc &Function);

/// Mark tentative bodies before any module evidence can be published.
void prepareAnalysisBody(const BinaryImage &Image,
                         const PipelineOptions &Options,
                         const std::set<va_t> &Callbacks, LowFunc &Function);

} // namespace neverd::pipeline_detail

#endif // NEVERD_LIB_PIPELINE_PIPELINEANALYSIS_H

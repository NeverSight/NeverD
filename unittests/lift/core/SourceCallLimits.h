//===- SourceCallLimits.h - Source call test deadlines ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Per-process deadlines for compiling and executing generated C fixtures.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TEST_SOURCECALLLIMITS_H
#define NEVERD_TEST_SOURCECALLLIMITS_H

namespace source_call_execution_test {

// A Windows compiler and linker can exceed 30 seconds while the other host
// fixtures start. Allow the same minute as the host compiler probes, without
// extending the generated program's deadline or the enclosing CTest budget.
#ifdef _WIN32
inline constexpr unsigned kCompileTimeoutSeconds = 60;
#else
inline constexpr unsigned kCompileTimeoutSeconds = 30;
#endif
inline constexpr unsigned kRunTimeoutSeconds = 30;

} // namespace source_call_execution_test

#endif // NEVERD_TEST_SOURCECALLLIMITS_H

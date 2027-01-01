//===- ResourceLimits.h - Resource limits and defaults -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Resource ceilings, work budgets and defaults owned by this component.
/// Binary layouts and instruction/ABI constants remain with their models.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_COMMON_BINARY_RESOURCELIMITS_H
#define NEVERD_TOOLS_COMMON_BINARY_RESOURCELIMITS_H

#include "neverd/sdk/Limits.h"

#include <cstddef>
#include <cstdint>

namespace neverd::limits::binary_tools {
/// Keep the queried functions hot, not a workbench replica's image-wide
/// read-ahead budget in every file engine.
inline constexpr std::size_t kFileAnalysisCacheBytes = 64u << 20;
/// Parsed views include the source prelude and navigation metadata. A
/// smaller window can evict an entire batch before its second pass.
inline constexpr std::size_t kFileNamedViewBytes = 128u << 20;
/// Leave room for the loaded image and live work. Divide one eighth of
/// visible cgroup headroom across three analysis caches and the view cache.
inline constexpr std::size_t kFileCacheMemoryShare = 8;
inline constexpr std::size_t kFileAnalysisCacheCount = 3;

// Interactive analysis shares a serial worker with navigation. Restrict the
// SDK's work budgets here; callers can lower them, never request exhaustive
// searches. Text limits count Unicode code points, not encoded JSON bytes.
inline constexpr unsigned kQueryMaxSteps = 16384;
inline constexpr unsigned kQueryMaxPaths = 32;
inline constexpr unsigned kQueryMaxVisits = 8;
inline constexpr unsigned kQueryMaxFlipAttempts = 16;
inline constexpr unsigned kQueryMaxRegisterSeeds = 64;
inline constexpr unsigned kQueryMaxExpression = 4096;
// solve_constraints: n linear equations over n byte unknowns, written as
// terms like zext(x0#8, 32) * 0x1f2e, take about 27 * n * n characters, so
// this admits such systems of up to about 48 equations.
inline constexpr unsigned kQueryMaxConstraint = 65536;
inline constexpr unsigned kQueryMaxModels = 16;
// The search budgets of one solve_constraints request, every listed model
// together. The worker may also serve a workbench's navigation, so like
// emulate_process's default timeout they end a search in seconds: a 20 x 20
// byte system decides within them in about 2 seconds, and factoring a 64-bit
// semiprime exhausts them in about 5. A worker cancel stops a search sooner.
inline constexpr std::uint64_t kQuerySolverMaxConflicts = 100'000'000;
inline constexpr std::uint64_t kQuerySolverMaxPropagations = 10'000'000'000;
inline constexpr std::uint64_t kQuerySolverMaxWatchVisits = 300'000'000;
inline constexpr std::uint64_t kQuerySolverMaxGates = std::uint64_t(1) << 22;
inline constexpr unsigned kQueryMaxWidth = 1024;
inline constexpr unsigned kQueryMaxModule = 65536;
inline constexpr unsigned kQueryMaxArguments = 32;
inline constexpr unsigned kQueryMaxArgumentLength = 256;
inline constexpr std::size_t kQueryDefaultStringLength = 4096;
// emulate_process budgets an agent may request, and those it gets when it
// names none, for every profile. A C library's startup alone retires about
// 200000 instructions, and the checked user contract retires roughly 85000 a
// second. No cancel probe reaches a running guest, so a request holds the
// worker until its own deadline.
inline constexpr std::uint64_t kQueryEmulateMaxInstructions = 50'000'000;
inline constexpr std::uint64_t kQueryEmulateDefaultInstructions = 2'000'000;
inline constexpr std::uint64_t kQueryEmulateMaxEvents = 1'000'000;
inline constexpr std::uint64_t kQueryEmulateDefaultEvents = 100'000;
inline constexpr std::uint64_t kQueryEmulateMaxMicroseconds = 300'000'000;
inline constexpr std::uint64_t kQueryEmulateDefaultMicroseconds = 60'000'000;
// The standard input one request supplies, as text or as hexadecimal bytes.
inline constexpr unsigned kQueryEmulateMaxInput = 65536;
// The latest Unix time a request may start a Linux guest's clock at: the
// largest integer a JSON number carries exactly, as the engine accepts it.
inline constexpr std::int64_t kQueryEmulateMaxUnixTime = 9'007'199'254'740'991;
// The last system calls a guest report shows an agent.
inline constexpr std::size_t kQueryEmulateServiceRecords = 8;

inline constexpr unsigned kMaxDecompilationLines =
    static_cast<unsigned>(::neverd::sdk::kMaxCodeViewPageLines);
inline constexpr unsigned kMaxDecompilationPages = 512;

// tools/common/binary/Backend.cpp
/// Messages the workbench may have sent ahead of the one awaited.
inline constexpr std::size_t kBackendMaxQueued = 32;

// tools/common/binary/Queries.h
/// The largest text a tool returns inline.
inline constexpr std::size_t kServerMaxResult = 512 * 1024;
/// The snapshot text kept at once, and the largest result.
inline constexpr std::size_t kServerMaxCachedResults = 8 * 1024 * 1024;
inline constexpr std::size_t kServerMaxSnapshots = 4;

// tools/common/binary/Tools.h
/// Strings a listing shows before it cuts them, unless the caller asks
/// otherwise.
inline constexpr unsigned kToolsDefaultStringTextLimit = 200;
/// Matches a search returns unless the caller asks otherwise.
inline constexpr unsigned kToolsDefaultSearchLimit = 64;

// tools/common/binary/Backend.h
inline constexpr int kBackendAttachBackendSeconds = 120;

// tools/common/binary/Queries.cpp
inline constexpr int kServerReadSnapshotCountLimit = 65536;

// tools/common/binary/Tools.cpp
inline constexpr int kToolsAddressMaxLength = 512;
inline constexpr int kToolsPagePageLimitIntegerMaximum = 512;
inline constexpr int kToolsFilterMaxLength = 256;
inline constexpr int kToolsNodeMaxLength = 512;
/// A register name trace_register takes, as the worker's register_flow
/// accepts it.
inline constexpr int kToolsRegisterMaxLength = 32;
inline constexpr int kToolsNodesMaxItems = 32;
inline constexpr int kToolsCatalogDepthIntegerMaximum = 64;
inline constexpr int kToolsCatalogReadDisassemblyLimitIntegerMaximum = 512;
inline constexpr int kToolsCatalogReadDecompilationLimitIntegerMaximum =
    ::neverd::sdk::kMaxCodeViewPageLines;
inline constexpr int kToolsCatalogReadBytesSizeIntegerMaximum = 4096;
inline constexpr int kToolsCatalogListStringsTextLimitIntegerMaximum = 1024;
inline constexpr int kToolsCatalogFindCallPathsMaxPathsIntegerMaximum = 200;
inline constexpr int kToolsCatalogSearchLimitIntegerMaximum = 512;
/// Function entries one assume_arm_modes call names.
inline constexpr int kToolsCatalogAssumeArmModesMaxItems = 256;
/// Lines of a WebAssembly module's C one read_wasm_source page shows.
inline constexpr int kToolsCatalogReadWasmSourceLimitDefault = 400;
inline constexpr int kToolsCatalogReadWasmSourceLimitIntegerMaximum = 2048;
/// The most functions a module's C is read for at once; a larger module is
/// read a function at a time. Recovering 600 generated functions took 0.9 s
/// and 140 MB, 6,000 took 9 s and 820 MB.
inline constexpr std::size_t kToolsWasmWholeSourceMaxFunctions = 1000;
/// Single functions' C kept for paging, besides the whole module's.
inline constexpr std::size_t kToolsWasmCachedFunctionSources = 16;
/// Functions a read names as left out of its C, on its first page.
inline constexpr std::size_t kToolsWasmLeftOutMaxItems = 32;
/// Rows of one list_wasm_module page, and the data segment size whose bytes
/// a row shows itself.
inline constexpr int kToolsCatalogListWasmModuleLimitDefault = 100;
inline constexpr std::size_t kToolsWasmInlineDataBytes = 64;
/// A short document index or a screenful of source. As for the other
/// listing tools the caller may request up to the shared page limit.
inline constexpr int kDocumentRows = 100;
inline constexpr int kDocumentLines = 200;
/// Aim to keep a complete JSON table in one desktop text preview.
inline constexpr std::size_t kDocumentTableBytes = 256 * 1024;
/// Keep the full literal plus this many Unicode characters on either side.
/// A single minified line must not fill a results page.
inline constexpr std::size_t kDocumentMatchContext = 48;
/// Lines of a Python input's code one read_python_code page shows, and rows
/// of one list_python_code page.
inline constexpr int kToolsCatalogReadPythonCodeLimitDefault = 400;
inline constexpr int kToolsCatalogReadPythonCodeLimitIntegerMaximum = 2048;
inline constexpr int kToolsCatalogListPythonCodeLimitDefault = 100;
/// Diagnostics the first page of a Python input's code shows.
inline constexpr std::size_t kToolsPythonDiagnosticsMaxItems = 16;
inline constexpr int DefaultOverviewRows = 12;
inline constexpr std::int64_t MaxFunctionSize = 0x7fff'ffff'ffff'ffff;

// tools/common/binary/Backend.cpp
inline constexpr int kDefaultAttachTimeoutSeconds = 120;

// tools/common/binary/Queries.cpp
inline constexpr int kServerPageStepLimit = 64;
inline constexpr int kServerServerSearchStepLimit = 256;

} // namespace neverd::limits::binary_tools

#endif // NEVERD_TOOLS_COMMON_BINARY_RESOURCELIMITS_H

//===- ResourceLimits.h - Benchmark defaults -------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Defaults for repeatable component measurements.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_NEVERD_BENCH_RESOURCELIMITS_H
#define NEVERD_TOOLS_NEVERD_BENCH_RESOURCELIMITS_H

#include <cstdint>

namespace neverd::bench {

// neverd-fast-check. The two sparse x64 ranges hold wide and truncated
// pointers. The first 64 KiB remains unmapped. Leave room in each range for
// scaled indices, a stack and distinct thread-local bases.
inline constexpr unsigned kCheckTrials = 2;
inline constexpr unsigned kCheckMaxReports = 20;
inline constexpr uint64_t kCheckMinWritableSpan = 0x400;
inline constexpr uint8_t kCheckLinearAddressBits = 48;
inline constexpr uint64_t kCheckArenaBase = uint64_t{1} << 36;
inline constexpr uint64_t kCheckArenaSize = uint64_t{1} << 42;
inline constexpr uint64_t kCheckPointerSpan = kCheckArenaSize / 32;
inline constexpr uint64_t kCheckCompactBase = uint64_t{1} << 16;
inline constexpr uint64_t kCheckCompactEnd = uint64_t{1} << 32;
inline constexpr uint64_t kCheckCompactSpan = uint64_t{1} << 22;

/// Extra index and pointer assignments only for unresolved memory trials.
inline constexpr unsigned kCheckStackResidues = 2;
inline constexpr unsigned kCheckIndexTrials = 4 * kCheckStackResidues;
/// Less frequent index assignments need more trials per stack residue.
inline constexpr unsigned kCheckSparseTrials = 2 * kCheckIndexTrials;
inline constexpr uint64_t kCheckSparseMask = 7;
inline constexpr uint64_t kCheckByteIndexMask = 127;
inline constexpr uint64_t kCheckPointerAlignment = 64;
/// Repeated nonzero bytes keep a 32-bit pointer below the first GiB.
inline constexpr uint64_t kCheckFillMax = 63;
/// Supplemental states initialize memory with stores before long blocks.
inline constexpr uint16_t kCheckStoreEntries = 1024;
/// Bound scalar expansion of one repeated transfer, including completion.
inline constexpr unsigned kCheckTransferOperations = 4 * kCheckStoreEntries;
inline constexpr uint64_t kCheckIndexMask = 15;
inline constexpr uint64_t kCheckNearbySpan = uint64_t{1} << 13;

inline constexpr unsigned kSignatureRepetitions = 7;
inline constexpr unsigned kSignatureIndexRepetitions = 1;
inline constexpr unsigned kSignatureThreads = 1;
inline constexpr char kSignatureRoot[] = "signatures";
inline constexpr unsigned kMedRepetitions = 7;
inline constexpr unsigned kMedThreads = 1;
inline constexpr unsigned kMedMaxFunctions = 0;

// sigprof/sigprof.cpp
/// Samples per CPU-second when NEVERD_SIGPROF_HZ is unset. Prime, so the
/// timer does not beat against periodic work.
inline constexpr unsigned kSigprofDefaultHz = 997;
/// Frames kept per sample, including the interrupted instruction.
inline constexpr unsigned kSigprofMaxFrames = 80;
/// Frames the handler may add above the interrupted one.
inline constexpr unsigned kSigprofHandlerFrames = 8;
/// Sample buffer in 64-bit words. It is reserved, not committed, at load.
inline constexpr unsigned long long kSigprofBufferWords = 1ull << 27;

} // namespace neverd::bench

#endif // NEVERD_TOOLS_NEVERD_BENCH_RESOURCELIMITS_H

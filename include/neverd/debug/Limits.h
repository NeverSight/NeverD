//===- Limits.h - Component limits and defaults -----------*- C++ -*-===//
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

#ifndef NEVERD_DEBUG_LIMITS_H
#define NEVERD_DEBUG_LIMITS_H

#include <cstddef>
#include <cstdint>

namespace neverd::limits::debug {

// lib/debug/DWARFLoader.cpp
/// Records and arrays nested deeper than this are not laid out.
inline constexpr int kDWARFLoaderMaxLayoutDepth = 16;
/// More scalars than a layout lists: no convention passes a value with more
/// in registers, nor reads its scalars to place it.
inline constexpr size_t kDWARFLoaderMaxLayoutLeaves = 64;
/// More elements than an array's layout is computed for.
inline constexpr uint64_t kDWARFLoaderMaxLayoutElements = uint64_t(1) << 32;
/// Functions, per worker, whose locals stay read: the one a worker writes and
/// one it looks at meanwhile.
inline constexpr unsigned kDWARFRecentLocalsPerWorker = 2;
/// Bytes of .debug_info in the units that are read through one LLVM reader
/// while a file is loaded, where none names an entry of another unit: what the
/// reader makes of them stays within a processor's own cache.
inline constexpr uint64_t kDWARFLoadWindowBytes = 64 * 1024;
/// Bytes of .debug_info a worker reads through one LLVM reader where units
/// name entries of others, and the most readers it gets for all of them.
inline constexpr uint64_t kDWARFLoadBatchBytes = 512 * 1024;
inline constexpr unsigned kDWARFLoadBatches = 16;

// lib/debug/CompressedSections.cpp
/// Compressed bytes in all of a file's sections from which on several threads
/// expand them: less is done before a second thread is at work.
inline constexpr uint64_t kParallelExpansionBytes = 256 * 1024;

// lib/debug/DWARFReaderPool.cpp
/// Bytes of .debug_info in the units one reader keeps parsed, whose DIEs take
/// two to three times as many: it starts over with the unit that exceeds them.
inline constexpr uint64_t kDWARFReaderUnitBytes = 512 * 1024;
/// Bytes of .debug_info all the readers may keep parsed at once, were each to
/// hold the longest unit.
inline constexpr uint64_t kDWARFReadersUnitBytes = 64 * 1024 * 1024;

// lib/debug/PDBLoader.cpp
/// Progress/checkpoint granularity, never a limit on accepted debug records.
inline constexpr uint32_t kPDBLoadPublicProgressRecords = 4096;
inline constexpr uint32_t kPDBLoadModuleProgressRecords = 16;
inline constexpr size_t kPDBLoaderPDBDebugContextImplLoadRecordParametersWork =
    200000;

// lib/debug/DWARFLoader.cpp
inline constexpr int
    kDWARFLoaderDWARFDebugContextImplRecordParameterDepthLimit = 32;
inline constexpr int
    kDWARFLoaderDWARFDebugContextImplRecordParameterQualifiedSizeLimit = 4096;
inline constexpr int
    kDWARFLoaderDWARFDebugContextImplConvertDwarfTypeDepthLimit = 16;
inline constexpr int
    kDWARFLoaderDWARFDebugContextImplResolveDeclaredTypeResolveDepthLimit = 32;
inline constexpr int
    kDWARFLoaderDWARFDebugContextImplClassifyReturnValueDepthLimit = 16;
inline constexpr int
    kDWARFLoaderDWARFDebugContextImplParseCompileUnitsWorkersObjectDataGetBufferSizeLimit =
        256 * 1024;

// lib/debug/PDB20Loader.cpp
inline constexpr int kPDB20LoaderResolveDepthLimit = 32;

// lib/debug/PDBLoader.cpp
inline constexpr int kPDBLoaderPDBDebugContextImplResolveIndexDepthLimit = 32;
inline constexpr int
    kPDBLoaderPDBDebugContextImplAttachDisplayFieldsDepthLimit = 32;
/// How many records, each a member or a base of the one before, are read from
/// a program database at one time.  No compiler nests them this deep.
inline constexpr unsigned kPDBNestedRecordLimit = 256;
inline constexpr int kPDBLoaderPDBDebugContextImplVisitProcedureTypeDepthLimit =
    8;
inline constexpr int
    kPDBLoaderPDBDebugContextImplRecordParameterCGetNameSizeLimit = 8192;
inline constexpr int
    kPDBLoaderPDBDebugContextImplLoadRecordParametersAtSizeLimit = 64;

// lib/debug/PDBProcedureSignatures.cpp
/// Records one worker reads at a time, neighbours in their stream.
inline constexpr size_t kPDBSignatureRunRecords = 256;
/// How far apart the places are that a search of the type records starts
/// from, where the file does not list its own.
inline constexpr uint32_t kPDBTypeRunBytes = 8192;

// lib/debug/PDBTypeStream.cpp
/// Furthest prefetch from a type prefix, within the same file block.
inline constexpr size_t kPDBTypeReadAheadBytes = 768;

// lib/debug/SymbolStore.cpp
inline constexpr int kSymbolStorePdbSymbolRequestNameSizeLimit = 240;

// lib/debug/DWARFLoader.cpp
inline constexpr int kMaxDWARFUnwrapDepth = 32;

// lib/debug/PDBLoader.cpp
inline constexpr int kMaxPDBUnwrapDepth = 32;

// lib/debug/map/MapDebugContextBase.cpp
inline constexpr int kMaxMapFunctionGapBytes = 16 * 1024 * 1024;

// lib/debug/map/MapDebugContextBase.cpp
inline constexpr int kMaxNearestMapSymbolDistance = 256;

} // namespace neverd::limits::debug

#endif // NEVERD_DEBUG_LIMITS_H

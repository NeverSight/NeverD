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

#ifndef NEVERD_TYPES_LIMITS_H
#define NEVERD_TYPES_LIMITS_H

#include <cstddef>
#include <cstdint>

namespace neverd::limits::types {

// include/neverd/types/TypeFit.h
inline constexpr size_t kTypeFitLimit = 50;

// lib/types/BTFTypeImport.cpp
/// Keep the ID index, decoded members, and expanded names bounded even
/// when a small string table is referenced by every field.
inline constexpr size_t kBTFMaxTypes = 1u << 20;
inline constexpr size_t kBTFMaxFields = 1u << 20;
inline constexpr size_t kBTFMaxNameBytes = 64u << 20;
/// A shared prototype can be referenced once per text symbol.
inline constexpr size_t kBTFMaxParameterNameBytes = 128;
inline constexpr unsigned kBTFMaxDepth = 64;

// lib/types/DWARFTypeImport.cpp
/// How deep a type expression nests: pointers, arrays, qualifiers and the
/// anonymous records defined in place.
inline constexpr unsigned kDWARFTypeImportMaxDepth = 64;

// lib/types/TypeFit.cpp
/// How deep a walk follows records held in records and typedefs of
/// typedefs before it stops, as one that holds itself would never end.
inline constexpr unsigned kTypeFitMaxDepth = 64;
/// How many places in a record a pointer to one of its members is tried at.
inline constexpr size_t kTypeFitMaxShifts = 4096;

// lib/types/CTypeParser.cpp
inline constexpr int kCTypeParserExpandDepthLimit = 16;
inline constexpr int kCTypeParserPassingDepthLimit = 16;
/// Source bytes per token the lexer reserves for before reading. The built-in
/// system headers average about eight; reserving a little more keeps their
/// token stream from being copied as it grows. Only a capacity hint.
inline constexpr size_t kCTypeParserSourceBytesPerToken = 6;
/// Reuse storage at the next declaration boundary of a bundled header.
/// A longer declaration grows the buffer without limiting the input.
inline constexpr size_t kFreshHeaderBatchTokens = 8192;

// lib/types/TypeImport.cpp
/// Nesting of inline type expressions. Named recursion uses a worklist.
inline constexpr unsigned kPrototypeTypeImportMaxDepth = 64;

// lib/types/CTypeRender.cpp
inline constexpr int kCTypeRenderTypedefRecordDepthLimit = 16;

// lib/types/CTypeRender.cpp
inline constexpr int kMaxCTypeDefinitionHops = 64;

// lib/types/DWARFTypeImport.cpp
inline constexpr int kMaxInferredRecordAlignment = 4096;

// lib/types/PDBTypeImport.cpp
inline constexpr int kPDBTypeImportImporterFieldsListsLimit = 4096;
/// How deep types nest in one another: classes by value, as the recursive
/// bases of a tuple do, pointers, arrays, qualifiers and functions.
inline constexpr unsigned kPDBTypeImportMaxDepth = 256;

// lib/types/PythonTypeRender.cpp
inline constexpr int kPythonTypeRenderPythonWriterTypedefinitionHopLimit = 64;

// lib/types/TypeFit.cpp
inline constexpr int kMaxFuzzyPatternBytes = 64;

// lib/types/TypeFit.cpp
inline constexpr int kMaxFuzzyCandidateBytes = 1024;

// lib/types/MicrosoftDecoration.cpp
/// Types nested in one another that a decorated name's function type is read
/// through: pointers to pointers, and function pointers' parameters.
inline constexpr unsigned kMicrosoftDecorationMaxDepth = 16;

} // namespace neverd::limits::types

#endif // NEVERD_TYPES_LIMITS_H

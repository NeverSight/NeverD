//===- WasmModule.h - The sections of a WebAssembly module ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read a WebAssembly binary module (version 1): its function types,
/// imports, functions and their code, tables, memories, globals, exports,
/// start function, element and data segments, custom sections and the names
/// its name section gives. The reader checks that the module is well formed
/// (section order and sizes, LEB128 encodings, counts and indices) and fails
/// clearly where it is not, or where it uses a proposal it does not read.
/// Instructions are read apart from it.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_WASM_WASMMODULE_H
#define NEVERD_LOADER_WASM_WASMMODULE_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace neverd::wasm {

/// A value type, by its encoding.
enum class ValueType : uint8_t {
  I32 = 0x7F,
  I64 = 0x7E,
  F32 = 0x7D,
  F64 = 0x7C,
  V128 = 0x7B,
  FuncRef = 0x70,
  ExternRef = 0x6F,
};

/// The text format's name of \p Type (`i32`, `funcref`).
llvm::StringRef valueTypeName(ValueType Type);

/// That name with its indefinite article, as a message reads it (`an i32`,
/// `a funcref`).
std::string valueTypeWithArticle(ValueType Type);

/// Whether \p Type is a number type: i32, i64, f32 or f64.
bool isNumberType(ValueType Type);

/// The bytes a value of number type \p Type takes: 4 or 8.
unsigned numberTypeBytes(ValueType Type);

struct FunctionType {
  std::vector<ValueType> Params;
  std::vector<ValueType> Results;
};

/// The size of a table or memory: its minimum and any maximum, in elements
/// or 64 KiB pages.
struct Limits {
  uint64_t Min = 0;
  std::optional<uint64_t> Max;
  /// A memory threads share.
  bool Shared = false;
  /// Addressed with 64-bit indices (memory64).
  bool Is64 = false;
};

struct TableType {
  ValueType Element = ValueType::FuncRef;
  Limits Size;
};

struct GlobalType {
  ValueType Type = ValueType::I32;
  bool Mutable = false;
};

/// What a constant expression holds: a number of its type (an integer's
/// bits, or a float's), another global's value plus an addend, a function's
/// reference or a null reference.
struct ConstantExpr {
  enum class Kind : uint8_t { Number, Global, FunctionRef, Null };
  Kind What = Kind::Number;
  ValueType Type = ValueType::I32;
  /// The number's bits, the global's index or the function's index.
  uint64_t Value = 0;
  /// What an extended constant expression adds to the global's value.
  uint64_t Addend = 0;
};

enum class ExternalKind : uint8_t {
  Function = 0,
  Table = 1,
  Memory = 2,
  Global = 3,
  Tag = 4,
};

/// The text format's name of \p Kind (`func`, `memory`).
llvm::StringRef externalKindName(ExternalKind Kind);

struct Import {
  std::string Module;
  std::string Name;
  ExternalKind Kind = ExternalKind::Function;
  /// A function's or exception tag's type.
  uint32_t TypeIndex = 0;
  TableType Table;
  Limits Memory;
  GlobalType Global;
};

struct Export {
  std::string Name;
  ExternalKind Kind = ExternalKind::Function;
  uint32_t Index = 0;
};

struct Global {
  GlobalType Type;
  ConstantExpr Init;
};

/// A run of locals a function declares, all of one type.
struct LocalRun {
  uint32_t Count = 0;
  ValueType Type = ValueType::I32;
};

/// A function the module defines.
struct Function {
  uint32_t TypeIndex = 0;
  /// Where its body (local declarations, then code) lies in the file.
  uint64_t BodyOffset = 0;
  uint64_t BodySize = 0;
  /// Where its first instruction lies in the file; its code runs to the
  /// body's end, the last byte being the function's `end`.
  uint64_t CodeOffset = 0;
  std::vector<LocalRun> Locals;
  /// The locals it declares beyond its parameters.
  uint64_t declaredLocals() const;
};

struct ElementSegment {
  enum class Mode : uint8_t { Active, Passive, Declarative };
  Mode Placement = Mode::Active;
  uint32_t Table = 0;
  ConstantExpr Offset;
  ValueType Type = ValueType::FuncRef;
  /// Each element's function, or none for a null reference.
  std::vector<std::optional<uint32_t>> Functions;
};

struct DataSegment {
  bool Active = true;
  uint32_t Memory = 0;
  ConstantExpr Offset;
  /// Where its bytes lie in the file.
  uint64_t FileOffset = 0;
  uint64_t Size = 0;
};

struct CustomSection {
  std::string Name;
  /// Where its contents, after the name, lie in the file.
  uint64_t Offset = 0;
  uint64_t Size = 0;
};

struct Module {
  std::vector<FunctionType> Types;
  /// Each type's identity: the index of the first type equal to it. An
  /// indirect call checks the callee's identity against its type's.
  std::vector<uint32_t> TypeIdentities;
  std::vector<Import> Imports;
  std::vector<Function> Functions;
  std::vector<TableType> Tables;
  std::vector<Limits> Memories;
  /// Signature indices in tag index order, including imports first.
  std::vector<uint32_t> TagTypes;
  std::vector<Global> Globals;
  std::vector<Export> Exports;
  std::optional<uint32_t> Start;
  std::vector<ElementSegment> Elements;
  std::vector<DataSegment> Data;
  std::vector<CustomSection> Customs;
  /// The name section's module name and function names, by function index.
  std::string Name;
  std::map<uint32_t, std::string> FunctionNames;
  /// Problems of the name section, which names nothing more past them.
  std::vector<std::string> NameProblems;

  /// The imports of each kind, which come first in that kind's index space.
  uint32_t ImportedFunctions = 0;
  uint32_t ImportedTables = 0;
  uint32_t ImportedMemories = 0;
  uint32_t ImportedGlobals = 0;
  uint32_t ImportedTags = 0;

  uint32_t functionCount() const {
    return ImportedFunctions + uint32_t(Functions.size());
  }
  uint32_t globalCount() const {
    return ImportedGlobals + uint32_t(Globals.size());
  }
  /// The type of function \p Index in the function index space, or null.
  const FunctionType *functionType(uint32_t Index) const;
  /// The index of that type, or none.
  std::optional<uint32_t> functionTypeIndex(uint32_t Index) const;
  /// The import of function \p Index, or null for a defined function.
  const Import *importedFunction(uint32_t Index) const;
  /// The limits of memory \p Index in the memory index space, imported or
  /// defined, or null.
  const Limits *memory(uint32_t Index) const;
  /// The type of table \p Index in the table index space, imported or
  /// defined, or null.
  const TableType *table(uint32_t Index) const;
};

/// One imported i32 global whose value is known to the caller.
struct GlobalBinding {
  uint32_t Index;
  uint32_t Value;
};

/// The initial position of an active segment, if statically known.
std::optional<uint32_t> elementBase(const ConstantExpr &Offset,
                                    std::optional<GlobalBinding> Binding);

/// Resolve an initial table slot. A later segment takes precedence; a dynamic
/// write that may cover the slot makes it unknown, never a nearby function.
llvm::Expected<uint32_t>
initialTableFunction(const Module &M, uint32_t Table, uint32_t Slot,
                     std::optional<GlobalBinding> Binding = std::nullopt);

/// The module \p Bytes hold. Fails clearly for any other file, another
/// version, a malformed section or a proposal the reader does not read
/// (garbage-collected and exception types, tables with an initializer).
llvm::Expected<Module> parseModule(llvm::ArrayRef<uint8_t> Bytes);

/// Whether \p Bytes start as a WebAssembly binary module does.
bool isWasmModule(llvm::ArrayRef<uint8_t> Bytes);

} // namespace neverd::wasm

#endif // NEVERD_LOADER_WASM_WASMMODULE_H

//===- WasmCode.h - A WebAssembly function's instructions -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read and validate the code of one function a WebAssembly module defines:
/// each instruction with its immediates, the height of the operand stack
/// before it, and for each block, loop and if the instructions that end it.
/// Validation follows the specification's algorithm, so the types of every
/// operand are known. An instruction of a proposal this reader does not read
/// fails explicitly. The supported instruction set is in WasmOpcodes.def.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_WASM_WASMCODE_H
#define NEVERD_LOADER_WASM_WASMCODE_H

#include "neverd/loader/VMInstructionBudget.h"
#include "neverd/loader/Wasm/WasmModule.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <vector>

namespace neverd::wasm {

/// An opcode: one byte, or a prefix byte shifted up by eight over its
/// sub-opcode (0xFC00 | 7 is i64.trunc_sat_f64_u).
using Opcode = uint32_t;

/// The text format's name of \p Code (`i32.add`), or empty for one this
/// reader does not know.
llvm::StringRef opcodeName(Opcode Code);

/// The types a block, loop or if takes from the stack and leaves on it.
struct BlockType {
  std::vector<ValueType> Params;
  std::vector<ValueType> Results;
};

/// Integer accesses with sequentially consistent ordering. The validated
/// alignment gives the exact access width, including sub-word operations.
enum class AtomicOp : uint8_t {
  None,
  Load,
  Store,
  Add,
  Sub,
  And,
  Or,
  Xor,
  Exchange,
  CompareExchange
};

struct Instruction {
  /// Where it lies in the file, and its size in bytes.
  uint64_t Offset = 0;
  uint32_t Size = 0;
  Opcode Code = 0;
  /// The operand stack height (in values) before it runs.
  uint32_t Height = 0;
  /// No path reaches it: it follows a branch, return or unreachable in its
  /// block.
  bool Dead = false;
  /// Whether validation pushed any value. For a single-result instruction
  /// this identifies the preserved stack prefix even for SIMD and atomics.
  bool PushesValue = false;
  /// A local, global, function, type, data segment or memory index, or a
  /// branch's label depth.
  uint32_t Index = 0;
  /// call_indirect's table.
  uint32_t Table = 0;
  /// The SIMD element being loaded, stored or extracted.
  uint8_t Lane = 0;
  /// Memory operation width independent of the alignment hint.
  uint8_t AccessBytes = 0;
  /// A constant's bits (floats' as stored), or a memory access's offset.
  uint64_t Constant = 0;
  /// Bits 64 through 127 of v128.const or i8x16.shuffle, little-endian.
  uint64_t ConstantHigh = 0;
  uint32_t vectorWord(unsigned N) const {
    return uint32_t((N < 2 ? Constant : ConstantHigh) >> (32 * (N % 2)));
  }
  /// A memory access's alignment, as a power of two.
  uint32_t Align = 0;
  AtomicOp Atomic = AtomicOp::None;
  bool isAtomicRMW() const {
    return Atomic != AtomicOp::None && Atomic != AtomicOp::Load &&
           Atomic != AtomicOp::Store;
  }
  /// For block, loop and if: their types, and the instruction indices of
  /// their else (if one) and end. For else and end: the index of the block,
  /// loop or if they close. For br and br_if: the index of the block, loop
  /// or if whose label it takes; for br_table, its targets (Targets).
  uint32_t Block = 0;
  uint32_t Else = 0;
  uint32_t End = 0;
  BlockType Type;
  /// br_table's targets, each the index of a block, loop or if, its default
  /// last. A legacy try lists its catch markers here in matching order.
  /// A delegate closes Block and targets one outer label. A rethrow
  /// identifies its active catch marker here and its owning try in Block.
  std::vector<uint32_t> Targets;
  /// select's operand type, and the type a numeric, memory or constant
  /// instruction leaves (or a store takes).
  ValueType Operand = ValueType::I32;
};

/// The code of one function: its locals (parameters first) and instructions;
/// instruction 0 is the function's own block, which its final end closes.
struct FunctionCode {
  uint32_t Function = 0;
  std::vector<ValueType> Locals;
  std::vector<Instruction> Instructions;
  uint32_t MaxHeight = 0;
};

/// The code of the function \p Function (in the module's function index
/// space, defined there) whose module \p M read from \p File.
llvm::Expected<FunctionCode>
readFunctionCode(const Module &M, llvm::ArrayRef<uint8_t> File,
                 uint32_t Function, VMInstructionBudget *Budget = nullptr);

} // namespace neverd::wasm

#endif // NEVERD_LOADER_WASM_WASMCODE_H

//===- WasmLowering.h - WebAssembly functions as LowIR ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Lower a WebAssembly function to LowIR the shared MedIR, HighIR and C
/// backends read, on AArch64 as the carrier machine, as external bytecode is
/// lowered (BytecodeRecovery). The function's signature is an explicit source
/// ABI of AAPCS64: integers in x0-x7 and floats in v0-v7 in order, the rest
/// on the stack, a scalar result in x0 or v0, or a v128 result in x0:x1
/// as one unsigned 128-bit integer, x0 low. Each v128 parameter uses four
/// i32 words in little-endian order in this internal ABI. Locals and operand
/// stack values live in frame slots below the entry stack pointer, a slot
/// for each local and for each stack height and type, so MedIR makes them
/// variables. Linear memory is memory 0 at address 0: a WebAssembly address
/// is the pointer the source wrote, and the image maps the data segments
/// there. Functions, imports and globals lie above the 32-bit range
/// (WasmLayout).
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIFT_WASM_WASMLOWERING_H
#define NEVERD_LIFT_WASM_WASMLOWERING_H

#include "neverd/Common.h"
#include "neverd/ir/SourceTypeHint.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/loader/Wasm/WasmCode.h"
#include "neverd/loader/Wasm/WasmModule.h"

#include "llvm/Support/Error.h"

#include <cstdint>
#include <set>

namespace neverd::wasm {

/// Where the carrier places what a module holds besides its linear memory.
struct WasmLayout {
  /// An instruction at this base plus its file offset shifted up by
  /// CodeShift, so that the blocks the lowering makes at an instruction take
  /// the addresses after it, in the code's order. A function's address is
  /// its first instruction's.
  static constexpr va_t CodeBase = va_t(1) << 32;
  static constexpr unsigned CodeShift = 16;
  static va_t codeAddress(uint64_t Offset) {
    return CodeBase + (va_t(Offset) << CodeShift);
  }
  /// The file offset of the instruction whose lowering holds \p Address.
  static uint64_t codeOffset(va_t Address) {
    return (Address - CodeBase) >> CodeShift;
  }
  /// An imported function at this base plus 16 times its function index,
  /// and a global's eight bytes at the next base plus eight times its index,
  /// both above every code address.
  static constexpr va_t ImportBase = va_t(1) << 47;
  static constexpr va_t GlobalBase = (va_t(1) << 47) + (va_t(1) << 40);

  static va_t functionAddress(const Module &M, uint32_t Function);
  static va_t globalAddress(uint32_t Global) {
    return GlobalBase + 8 * va_t(Global);
  }

  /// Each table at TableBase plus TableStride times its index: the function
  /// each slot holds (eight bytes each), then at TableTypes past it each
  /// slot's type identity (four bytes each, NullType for a null slot), and
  /// at TableSize past it the table's size (four bytes). An indirect call
  /// reads all three, so a host that changes the table changes what it calls.
  static constexpr va_t TableBase = (va_t(1) << 47) + (va_t(1) << 41);
  static constexpr va_t TableStride = va_t(1) << 34;
  static constexpr va_t TableTypes = va_t(1) << 33;
  static constexpr va_t TableSize = (va_t(1) << 33) + (va_t(1) << 32);
  static constexpr uint32_t NullType = UINT32_MAX;
  /// Each memory's size in pages (four bytes) at MemoryPagesBase plus eight
  /// times its index, which memory.size reads and memory.grow changes.
  static constexpr va_t MemoryPagesBase = (va_t(1) << 47) + (va_t(1) << 42);
  static va_t memoryPagesAddress(uint32_t Memory) {
    return MemoryPagesBase + 8 * va_t(Memory);
  }

  /// The C library routines the lowering calls for the instructions that are
  /// theirs, at HelperBase plus 16 times their order here: memory.copy is
  /// memmove, overlapping regions included, and memory.fill memset.
  /// Exception helpers describe the two exits of a protected call on the
  /// analysis carrier. They are not functions or imports in the module.
  enum class Helper : uint8_t {
    MemoryCopy,
    MemoryFill,
    TakeException,
    Matches,
    PayloadI32,
    PayloadI64,
    PayloadF32,
    PayloadF64,
    Resume,
    NewException,
    SetPayloadBits,
    Publish
  };
  static constexpr Helper ExceptionHelpers[] = {
      Helper::TakeException, Helper::Matches,      Helper::PayloadI32,
      Helper::PayloadI64,    Helper::PayloadF32,   Helper::PayloadF64,
      Helper::Resume,        Helper::NewException, Helper::SetPayloadBits,
      Helper::Publish};
  static constexpr va_t HelperBase = (va_t(1) << 47) + (va_t(1) << 43);
  static va_t helperAddress(Helper H) {
    return HelperBase + 16 * va_t(static_cast<uint8_t>(H));
  }
  static const char *helperName(Helper H) {
    switch (H) {
    case Helper::MemoryCopy:
      return "memmove";
    case Helper::MemoryFill:
      return "memset";
    case Helper::TakeException:
      return "__nd_wasm_take_exception";
    case Helper::Matches:
      return "__nd_wasm_matches";
    case Helper::PayloadI32:
      return "__nd_wasm_payload_i32";
    case Helper::PayloadI64:
      return "__nd_wasm_payload_i64";
    case Helper::PayloadF32:
      return "__nd_wasm_payload_f32";
    case Helper::PayloadF64:
      return "__nd_wasm_payload_f64";
    case Helper::Resume:
      return "__nd_wasm_resume";
    case Helper::NewException:
      return "__nd_wasm_new_exception";
    case Helper::SetPayloadBits:
      return "__nd_wasm_set_payload_bits";
    case Helper::Publish:
      return "__nd_wasm_publish";
    }
    llvm_unreachable("unknown WASM helper");
  }
  static va_t tableAddress(uint32_t Table) {
    return TableBase + TableStride * va_t(Table);
  }
  static va_t tableTypesAddress(uint32_t Table) {
    return tableAddress(Table) + TableTypes;
  }
  static va_t tableSizeAddress(uint32_t Table) {
    return tableAddress(Table) + TableSize;
  }
};

/// The source ABI of a function of type \p Type on the carrier, or an error
/// for a type it cannot carry (several results, a SIMD result or a reference).
llvm::Expected<SourceFunctionTypeHint>
carrierSignature(const FunctionType &Type);

/// Selected functions reached from a protected call return an exceptional
/// token to their caller. Indirect calls use the original type identities.
struct ExceptionFlow {
  std::set<uint32_t> Relays;
  std::set<uint32_t> RelayTypes;
};

/// The LowIR of the function \p Code holds. Fails clearly for an instruction
/// the lowering does not read yet (memory.grow). Each call_indirect is an
/// INDIR_CALL at its instruction's address, whose source signature is its
/// type's carrierSignature.
llvm::Expected<LowFunc> lowerFunction(const Module &M, const FunctionCode &Code,
                                      const ExceptionFlow &Flow = {});

} // namespace neverd::wasm

#endif // NEVERD_LIFT_WASM_WASMLOWERING_H

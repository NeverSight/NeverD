//===- InstructionHelp.h - Built-in instruction reference ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What an instruction does, its forms, flags and worked examples, in the
/// workbench's interface languages. The reference is data embedded from
/// resources/isa, so a lookup reads no file and calls no model: it answers
/// from an architecture and a mnemonic alone, and needs no loaded binary.
/// Every frontend reads the same reply: the C API's JSON for the CLI and
/// integrators, the worker's `instruction_help` operation for the workbench.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SDK_CAPI_INSTRUCTIONHELP_H
#define NEVERD_SDK_CAPI_INSTRUCTIONHELP_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/JSON.h"

#include <optional>
#include <string>

namespace neverd::sdk::instruction_help {

/// The instruction sets the reference describes. Architectures that share an
/// instruction set share a family: x86 and x86_64, every MIPS and PowerPC
/// variant, RISC-V of either width.
enum class Family {
  X86,
  ARM64,
  ARM,
  MIPS,
  RISCV,
  PPC,
  EVM,
  SBF,
  JVM,
  DEX,
  Python,
  Lua,
  LuaJIT,
  Luau,
  LuaStack,
  Wasm,
  CIL,
  AVR,
  M68K,
  SPARC,
  Xtensa,
  SPU
};

/// The family of an architecture, spelled as NeverD names it
/// (`neverd_session_architecture`: `x86_64`, `aarch64`, `mips64el`,
/// `riscv64-lp64d`, `powerpc64le`, `evm`, `sbf`, ...) or as it is commonly
/// written (`amd64`, `arm64`, `ppc64`, `java`, `dalvik`, `cpython`,
/// `webassembly`, `msil`, `avr`, `m68k`, `sparc`, `sparcv9`, `xtensa`,
/// `xtensa-call0`, `spu`). Empty for an architecture the reference does not
/// cover.
std::optional<Family> familyOf(llvm::StringRef Architecture);

/// The languages the reference is written in, by the workbench's codes.
llvm::ArrayRef<llvm::StringLiteral> languages();

/// A language as the reference spells it, from how a user or a locale writes
/// it (`zh_CN`, `zh-cn`, `ja_JP.UTF-8`, `EN`). A language the reference lacks
/// is English; Chinese without a region is Simplified.
std::string canonicalLanguage(llvm::StringRef Language);

/// What \p Mnemonic means on \p Architecture, in \p Language. \p Mnemonic is
/// the text of a listing's mnemonic, so it may carry prefixes (`rep movsb`) and
/// the listing's spellings (`jz`, `retn`, `addseq`, `vpaddd`). The reply says
/// `found` or not; when it is not, `reason` names why and `message` says it in
/// the language.
llvm::json::Object lookup(llvm::StringRef Architecture,
                          llvm::StringRef Mnemonic, llvm::StringRef Language);

/// Every entry the architecture's family documents, by mnemonic, with its
/// category and summary.
llvm::json::Object list(llvm::StringRef Architecture, llvm::StringRef Language);

} // namespace neverd::sdk::instruction_help

#endif // NEVERD_SDK_CAPI_INSTRUCTIONHELP_H

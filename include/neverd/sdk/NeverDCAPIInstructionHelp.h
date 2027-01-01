//===- NeverDCAPIInstructionHelp.h - Instruction reference --------*- C -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The built-in instruction reference: what an instruction does, its forms,
/// flags and worked examples, in the workbench's interface languages. It is a
/// local database embedded in libneverd; a query reads no file, calls no model
/// and needs no loaded binary.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SDK_CAPI_INSTRUCTION_HELP_H
#define NEVERD_SDK_CAPI_INSTRUCTION_HELP_H

#include "neverd/sdk/NeverDCAPISession.h"

#ifdef __cplusplus
extern "C" {
#endif

/// Look up what one instruction means.
///
/// \p Architecture names the instruction set as neverd_session_architecture()
/// does (`x86_64`, `aarch64`, `arm`, `mips64el`, `riscv64`, `powerpc64le`,
/// `evm`, `sbf`, `jvm`, `dex`, `python`, `lua`, `luajit`, `luau`,
/// `luastack`, `wasm`, `cil`, `avr`, `m68k`, `sparc`, `sparcv9`, `xtensa`,
/// `xtensa-call0`, `spu`, ...); NULL or empty means the loaded binary's,
/// which needs a loaded session. \p Mnemonic is the mnemonic as a listing
/// writes it, with
/// any prefixes (`rep movsb`, `jz`, `addseq`, `vpaddd`); it must not be empty.
/// \p Language is a code of the workbench's interface languages (`en`,
/// `zh-CN`, `zh-TW`, `ja`, `ko`, `fr`, `de`, `es`, `it`, `ru`, `ar`; a locale
/// spelling such as `zh_CN` or `ja_JP.UTF-8` is read as its language); NULL,
/// empty or a language the reference lacks means English. A text that has no
/// translation yet is returned in English and the reply says so.
///
/// The reply is a JSON object, `schema_version` 1. `found` says whether the
/// mnemonic has an entry; when it does not, `reason` is `no_entry`,
/// `unsupported_architecture` or `data_error` and `message` says it in the
/// language. A found reply carries `labels` (the headings, in the language),
/// `family`, `family_name`, `prefixes` and `entry`: `mnemonic`, `alias_of`,
/// `group_name`, `summary`, `operation`, `forms`, `flags`, `tips`, `examples`
/// (each with `asm`, the machine state `before` and `after` it, and a `note`),
/// `see`, `notes` on the spelling and `fallback`.
///
/// Release the owned UTF-8 JSON with neverd_free_string(). NULL indicates an
/// invalid session, a missing mnemonic or architecture, or failure; inspect
/// neverd_last_error().
NEVERD_API const char *neverd_instruction_help_json(neverd_session_t Sess,
                                                    const char *Architecture,
                                                    const char *Mnemonic,
                                                    const char *Language);

/// List every instruction the reference documents for \p Architecture, by
/// mnemonic, with its category and summary in \p Language. Arguments,
/// ownership and failure are those of neverd_instruction_help_json().
NEVERD_API const char *neverd_instruction_help_list_json(
    neverd_session_t Sess, const char *Architecture, const char *Language);

#ifdef __cplusplus
}
#endif

#endif // NEVERD_SDK_CAPI_INSTRUCTION_HELP_H

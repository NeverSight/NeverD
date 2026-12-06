//===- NeverDCAPIIRHelp.h - LowIR and MedIR reference -------------*- C -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The built-in reference of the intermediate representation: what each LowIR
/// and MedIR operation does, how an operand is read, and worked examples, in
/// the workbench's interface languages. It is a local database embedded in
/// libneverd; a query reads no file, calls no model and needs neither a loaded
/// binary nor an architecture, because the operations are the same for every
/// instruction set.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SDK_CAPI_IR_HELP_H
#define NEVERD_SDK_CAPI_IR_HELP_H

#include "neverd/sdk/NeverDCAPISession.h"

#ifdef __cplusplus
extern "C" {
#endif

/// Look up what one operation, or one topic of the notation, means.
///
/// \p Name is an operation as a LowIR or MedIR table spells it (`INT_ADD`,
/// `int_add`, `PHI`; text after the first word, such as the memory ordering a
/// row shows beside its opcode, is ignored) or a topic: `lowir`, `medir`,
/// `operands` or `ordering`. It must not be empty. \p Language is a code of
/// the workbench's interface languages (`en`, `zh-CN`, `zh-TW`, `ja`, `ko`,
/// `fr`, `de`, `es`, `it`, `ru`, `ar`; a locale spelling such as `zh_CN` or
/// `ja_JP.UTF-8` is read as its language); NULL, empty or a language the
/// reference lacks means English. A text that has no translation yet is
/// returned in English and the reply says so.
///
/// The reply is a JSON object, `schema_version` 1. `found` says whether the
/// name has an entry; when it does not, `reason` is `no_entry` or `data_error`
/// and `message` says it in the language. A found reply carries `labels` (the
/// headings, in the language), `kind` (`operation` or `topic`) and `entry`.
/// An operation's entry has `opcode`, `group`, `group_name`, `levels` (`low`,
/// `med`), `summary`, `operation` (the formula, with `{out}` and one
/// `{name}` for each input), `inputs` (each `name`, `text` and, for the last
/// of a variable list, `variadic`), `output` (`text`; absent when the
/// operation has none), `notes`, `examples` (each with `op`, the values
/// `before` and `after` it, and a `note`), `see` and `fallback`. A topic's
/// entry has `topic`, `title`, `paragraphs`, `items` (each `term` and `text`),
/// `see` and `fallback`.
///
/// Release the owned UTF-8 JSON with neverd_free_string(). NULL indicates an
/// invalid session, a missing name, or failure; inspect neverd_last_error().
NEVERD_API const char *neverd_ir_help_json(neverd_session_t Sess,
                                           const char *Name,
                                           const char *Language);

/// List every operation the reference documents, in the order it teaches them
/// (grouped by kind), with its group, levels and summary in \p Language, then
/// the topics. Arguments, ownership and failure are those of
/// neverd_ir_help_json(), without a name.
NEVERD_API const char *neverd_ir_help_list_json(neverd_session_t Sess,
                                                const char *Language);

#ifdef __cplusplus
}
#endif

#endif // NEVERD_SDK_CAPI_IR_HELP_H

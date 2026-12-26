//===- NeverDCAPIProcess.h - Explicit guest process execution ----*- C -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_SDK_CAPI_PROCESS_H
#define NEVERD_SDK_CAPI_PROCESS_H
#include "neverd/sdk/NeverDCAPISession.h"

#ifdef __cplusplus
extern "C" {
#endif
enum {
#define NEVERD_PROCESS_REPORT_LIMIT(Name, CName, Value) CName = Value,
#include "neverd/emulation/ProcessReport.def"
#undef NEVERD_PROCESS_REPORT_LIMIT
};

/// Execute Path under an explicit Linux, Android, Windows, macOS, iOS device
/// or iOS simulator process profile. See docs/process-emulation.md.
/// Both strings are required and nonempty. The session's loaded analysis image
/// is neither required nor changed. Requires CPU or driver emulation enabled.
/// OptionsJSON is NULL for defaults, or a NUL-terminated UTF-8 JSON object of
/// at most NEVERD_PROCESS_OPTIONS_JSON_LIMIT bytes. Excluding two hex
/// characters per validated payload byte (Android DEX images and log writes,
/// Linux regular files, standard input and offline TCP/UDP data), text
/// including peer addresses and JSON escape overhead is also bounded by
/// NEVERD_PROCESS_OPTIONS_JSON_METADATA_LIMIT. Optional keys: backend,
/// instruction_limit, event_limit, timeout_microseconds, memory_limit,
/// stack_size, output_limit, instruction_quantum, arguments and environment.
/// Limits must be positive integers; arguments/environment are string arrays.
/// Android uses an "android" object instead: entry_symbol or entry_address,
/// scalar arguments, load_bias, properties, memory, read_memory, initialize,
/// trace_limit, and an explicit libraries/symbols catalogue.
/// See docs/android-native-emulation.md for the wire format.
/// Unknown fields, invalid values, an unavailable backend named explicitly and
/// unsupported image layouts fail before entry; "auto" (the default) prefers
/// the host's hypervisor and runs on Unicorn where the host cannot provide it,
/// as backend_selection_reason says. The host environment is never inherited.
///
/// The owned JSON report distinguishes guest exit_status from incomplete
/// execution; Android native returns use stop_reason=returned and return_value.
/// stdout_hex/stderr_hex preserve arbitrary bytes; addresses,
/// service numbers and raw register/result bits are hexadecimal strings.
/// Darwin returning services also expose a Boolean error field for BSD carry.
/// Release with neverd_free_string(). NULL means setup/API failure; inspect
/// neverd_last_error(Sess). Guest faults and limits return a report, not NULL.
NEVERD_API const char *neverd_emulate_process_json(neverd_session_t Sess,
                                                   const char *Path,
                                                   const char *Profile,
                                                   const char *OptionsJSON);

/// Report what Linux dynamic linking of the ELF file at Path asks for,
/// without loading it into the session or running it, so a caller can supply
/// those files through linux_files: the owned JSON object
/// {"architecture": name, "interpreter": PT_INTERP path or null,
/// "needed": [DT_NEEDED names in file order]}. The engine reads no other
/// file. Names that are not valid UTF-8 fail. Release with
/// neverd_free_string(); NULL means failure, with neverd_last_error(Sess).
NEVERD_API const char *neverd_elf_dependencies_json(neverd_session_t Sess,
                                                    const char *Path);
#ifdef __cplusplus
}
#endif
#endif

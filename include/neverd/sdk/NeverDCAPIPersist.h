//===- NeverDCAPIPersist.h - C API persisted user edits -----------*- C -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Per-address annotations and function renames, each persisted to a JSON
/// file in the analyzed binary's project folder, `<input>.neverd/`.
///
/// All returned strings are heap-allocated via strdup(); callers must
/// free them with neverd_free_string().
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SDK_CAPI_PERSIST_H
#define NEVERD_SDK_CAPI_PERSIST_H

#include "neverd/sdk/NeverDCAPITypes.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifdef _WIN32
#ifdef NEVERD_EXPORTS
#define NEVERD_API __declspec(dllexport)
#else
#define NEVERD_API __declspec(dllimport)
#endif
#else
#define NEVERD_API __attribute__((visibility("default")))
#endif

// ===--------------------------------------------------------------------===//
// Annotations (per-address user comments, persisted to JSON sidecar file)
// ===--------------------------------------------------------------------===//

NEVERD_API void neverd_annotation_set(neverd_session_t Sess, neverd_va_t Addr,
                                      const char *Text);
NEVERD_API void neverd_annotation_remove(neverd_session_t Sess,
                                         neverd_va_t Addr);
NEVERD_API const char *neverd_annotation_get(neverd_session_t Sess,
                                             neverd_va_t Addr);
NEVERD_API const char *neverd_annotations_json(neverd_session_t Sess);
NEVERD_API int neverd_annotations_save(neverd_session_t Sess);

// ===--------------------------------------------------------------------===//
// The project folder: `<input>.neverd/` beside the input
// ===--------------------------------------------------------------------===//

/// The loaded input's project folder and which build of the input its files
/// describe: {"folder","input":{"name","size","sha256"},"recorded":{"name",
/// "size","sha256"} or null,"matches"}.  "recorded" is the project.json the
/// folder keeps, null before the project has one; "matches" is false when it
/// names another build, whose addresses may not be this one's.  NULL with
/// neverd_last_error() when no file is loaded.
NEVERD_API const char *neverd_project_json(neverd_session_t Sess);
/// Records in the project folder's project.json that its files describe the
/// loaded build of the input.  Each project file the C API writes records it;
/// a writer of its own calls this after it writes.  0 on success, -1 with
/// neverd_last_error().
NEVERD_API int neverd_project_record(neverd_session_t Sess);
NEVERD_API int neverd_annotations_load(neverd_session_t Sess);

// ===--------------------------------------------------------------------===//
// IDA databases
// ===--------------------------------------------------------------------===//

/// What the IDA 9 database (.i64) at \p Path states, read without IDA, a
/// kind at a time; its functions are their main ranges, not tail chunks.
/// Options: {"kind": "summary" (default), "names", "comments", "functions",
/// "segments" or "records"; "offset"; "limit" (1-4096, 256 unless given);
/// "prefix" (records whose key starts with it, as text with \xNN escapes)}.  A
/// summary is {"version","records",
/// "input_md5","input_sha256","names","comments","functions","segments"},
/// each list {"count","partial"}; a page is {"kind","items","total",
/// "offset","next_offset","partial","unread"}, rows {"address","name"},
/// {"address","repeatable","text"}, {"start","end"} or {"key","value_bytes",
/// "value"} with keys and values as escaped text.  A list is partial where
/// records of its kind did not unpack; "unread" says which.  {"error"} for
/// a file that is no IDA 9 database, a packed one or a malformed tree.
/// Free with neverd_free_string.
NEVERD_API const char *neverd_ida_database_json(const char *Path,
                                                const char *OptionsJSON);
/// Gives the loaded image the names and comments the IDA 9 database at
/// \p Path states, once its SHA-256 of its input is the loaded file's.
/// Options: {"names": "functions" (default; the names of the functions it
/// states), "all" or "none"; "comments": "functions" (default; those in the
/// code of its functions, tail chunks included, since IDA keeps the comments
/// its loaders write as it keeps a user's), "all" or "none" (true and false
/// read as "all" and "none"); "dry_run": false; "persist": true (default;
/// saved with the image's names and annotations, as neverd_rename_addr and
/// neverd_annotations_save save them) or false (this session only)}.  A name
/// neverd_name_check refuses, one where the image maps nothing, or one made
/// up from its address (`sub_1000` at 0x1000) is listed with why, not
/// applied; regular and repeatable comments become the address's annotation.
/// Fails when most of
/// the database's functions lie where the image maps nothing, as for a
/// rebased database.  Returns {"database":{"version","input_sha256"},
/// "names":{"applied","unchanged","refused":[{"address","name","reason"}]},
/// "comments":{"applied"},"dry_run","persist"}, or NULL with
/// neverd_last_error.
/// Free with neverd_free_string.
NEVERD_API const char *neverd_ida_import_json(neverd_session_t Sess,
                                              const char *Path,
                                              const char *OptionsJSON);

// ===--------------------------------------------------------------------===//
// Names other tools write as text
// ===--------------------------------------------------------------------===//

/// Gives the loaded image the names, comments and functions the text file
/// at \p Path states about it: an IDC script as IDA dumps a database
/// (set_name, set_cmt, add_func, set_func_flags' FUNC_NORET, apply_type and
/// their older names), a symbol list as nm writes it (its code symbols also
/// function starts), a CSV table of addresses and names (by its header's
/// address, name and comment columns, else in that order; addresses in
/// hexadecimal) or Ghidra's XML export of a program (its symbols but those
/// Ghidra made up, its functions with their ranges and signatures, and its
/// comments).  Options: {"format": "auto" (default; by the contents, then
/// the extension), "idc", "nm", "csv" or "ghidra-xml"; "names", "comments",
/// "functions": true (default) or false; "dry_run": false; "persist": true
/// (default; saved as neverd_rename_addr, neverd_annotations_save and
/// neverd_functions_save save them) or false}.  Names and comments are given
/// as neverd_ida_import_json gives them, refused names listed with why; a
/// function start where the image maps code becomes a function
/// (neverd_func_create), and its declaration or noreturn is stated
/// (neverd_func_edit), refused with why where it does not read.  No such
/// file names the build it describes: it fails where most of its addresses
/// lie where the image maps nothing.  Returns {"format","names":{"applied",
/// "unchanged","refused":[{"address","name","reason"}]},"comments":
/// {"applied"},"functions":{"created","stated","refused":[{"address",
/// "reason"}]},"dry_run","persist"}, or NULL with neverd_last_error.  Free
/// with neverd_free_string.
NEVERD_API const char *neverd_interop_import_json(neverd_session_t Sess,
                                                  const char *Path,
                                                  const char *OptionsJSON);

/// The functions, names and comments NeverD has for the loaded image, in a
/// format another tool reads, as \p OptionsJSON (may be null) asks:
/// {"format": "idc" (an IDC script), "idapython" (a script for IDA 7.4 and
/// later), "ghidra-xml" (Ghidra's XML program format, which its XML importer
/// and neverd_interop_import_json read), "ghidra-java" (a GhidraScript,
/// class NeverDNames), "map" (a map of segment:offset publics, as IDA and
/// link.exe write it and NeverD's MAP reader reads), "nm" or "csv";
/// "functions", "names", "comments": true (default) or false;
/// "discovered": true (default; the functions discovery finds and their
/// names, but those made up from an address) or false (the user's alone)}.
/// The user's function edits (neverd_func_create, neverd_func_edit: its
/// declaration and noreturn), names (neverd_rename_addr) and annotations
/// are written over what discovery finds. Returns {"format","text",
/// "functions","names","comments","dropped"}, "dropped" counting what the
/// format has no place for (a comment in nm or a map, a name a map places in
/// no section), or NULL with neverd_last_error.  Free with
/// neverd_free_string.
NEVERD_API const char *neverd_interop_export_json(neverd_session_t Sess,
                                                  const char *OptionsJSON);

// ===--------------------------------------------------------------------===//
// Symbol renaming (persisted to JSON sidecar file)
// ===--------------------------------------------------------------------===//

NEVERD_API int neverd_rename_func(neverd_session_t Sess, const char *OldName,
                                  const char *NewName);
/// 0 when \p Name may name \p Addr, else -1 with neverd_last_error saying why.
/// A name has at most 4096 bytes and no spaces or control characters, is no
/// automatic name such as `sub_1234` or `qword_3FB8`, and leads to one
/// address: another address's function, user name or symbol (one the user
/// has not renamed) may not have it.  An import's name may name a local copy,
/// as a PDB or a map file names one.  An empty name, which takes the user's
/// name away, passes.  neverd_rename_addr and neverd_rename_func refuse what
/// this refuses; a front end asks it before it names an address itself.
NEVERD_API int neverd_name_check(neverd_session_t Sess, neverd_va_t Addr,
                                 const char *Name);
/// Reads, while nothing waits, what neverd_name_check reads of the image's
/// symbols for any name: their names, and the C names its functions link by.
/// A check reads them itself where they do not hold for the image's symbols,
/// so no answer changes.  Returns 1 once they hold, 0 when no binary is
/// loaded.  Leaves neverd_last_error() as it was.
NEVERD_API int neverd_names_prepare(neverd_session_t Sess);
/// Give \p Addr the user's name \p Name, or take the user's name away when
/// \p Name is NULL or empty.  The name replaces a function's, a symbol's or
/// an automatic name wherever the session names the address: the function
/// list, neverd_symbols_json() and neverd_data_symbols_json() (a row of its
/// own where no symbol names the address) and decompiled C, where it names
/// image data.  A name neverd_name_check refuses is refused.  Saved at once
/// to the renames sidecar; returns 0, or -1 with neverd_last_error.
NEVERD_API int neverd_rename_addr(neverd_session_t Sess, neverd_va_t Addr,
                                  const char *Name);
NEVERD_API const char *neverd_renames_json(neverd_session_t Sess);
NEVERD_API int neverd_renames_save(neverd_session_t Sess);
NEVERD_API int neverd_renames_load(neverd_session_t Sess);
/// Takes \p Name for what the user calls \p Addr, or no name for NULL, as
/// neverd_renames_load takes a table that differs in that row alone.  The
/// caller keeps the table: nothing is written.
/// The name the engine has for \p Addr apart from the user's, as
/// neverd_renames_json states it in its row: empty where it has none.
NEVERD_API const char *neverd_rename_original(neverd_session_t Sess,
                                              neverd_va_t Addr);

NEVERD_API int neverd_rename_take(neverd_session_t Sess, neverd_va_t Addr,
                                  const char *Name);

/// Make \p Entry, an address in executable code where no function starts or
/// one neverd_func_delete removed, the entry of a function.  The user's last
/// edit at an address decides over the image, the detector and analysis.
/// Returns 0, or -1 with neverd_last_error.  Analysis restarts with the new
/// function list; neverd_functions_save keeps the edit.
NEVERD_API int neverd_func_create(neverd_session_t Sess, neverd_va_t Entry);
/// Stop treating the function entry \p Entry as one, whether the image,
/// analysis or neverd_func_create made it; no source makes it one again.
/// Returns 0, or -1 with neverd_last_error.
NEVERD_API int neverd_func_delete(neverd_session_t Sess, neverd_va_t Entry);
/// State what the function at \p Entry is, as IDA's Edit function does, by
/// the JSON object \p Row: "noreturn" (it never returns, so every call to it
/// ends its block), "library" and "static" (notes analysis does not read),
/// each true or false, "color" ("#RRGGBB", the color it shows in), and
/// "type", its C declaration as IDA's Y sets it, such as
/// "int f(struct _DEVICE *Device, int Count)".  A declaration must read
/// against the local types, declare one function that is not variadic, and
/// use a calling convention NeverD places the image's parameters by; the
/// decompiler then prints its parameters and return, binding each parameter
/// to the register or stack slot the convention passes it in, ahead of the
/// debug information, and the function's callers see it.  A key with null
/// hands the attribute back to analysis; absent keys keep theirs.  A change
/// of "noreturn" restarts analysis and finds the functions again; one of
/// "type" drops decompiled results and the image's call summaries, since
/// callers can read different arguments. The statements go when the
/// function is deleted.  Returns 0, or -1 with neverd_last_error;
/// neverd_functions_save keeps the edit.
NEVERD_API int neverd_func_edit(neverd_session_t Sess, neverd_va_t Entry,
                                const char *Row);
/// What the Edit function dialog shows of the function at \p Entry, without
/// analyzing the whole program: {"addr","name","start","end","noreturn",
/// "library","static","color","purged_bytes","type","stated"}.  "end" is
/// past its last byte; each attribute is the user's statement, else
/// analysis' answer, else null when analysis has none; "purged_bytes" is the
/// arguments x86's `ret imm` pops (null elsewhere); "type" is the user's
/// declaration or null; "stated" holds the user's statements.
/// Null with neverd_last_error when no function starts there.  Free with
/// neverd_free_string.
NEVERD_API const char *neverd_func_attributes_json(neverd_session_t Sess,
                                                   neverd_va_t Entry);

/// The C declaration of the function at \p Entry as IDA's Y edits it: the
/// user's ("type", neverd_func_edit), else the signature the decompiler
/// prints for it. If the body is unavailable, use a recorded prototype for
/// this exact entry that reads against the local types.
/// {"entry","stated","declaration","name","return","variadic",
///  "parameters":[{"name","type","location"}],"problems","hides_prototype"}.
/// "hides_prototype" says whether a declaration stated for it hides the
/// prototype its name binds, which analysis reads
/// (neverd_user_facts_analysis_reads_json).  "declaration"
/// is the text as it reads; each parameter's "location" is the register
/// ("rcx") or entry stack slot ("stack+0x28") its calling convention passes
/// it in, absent where NeverD has no rules; "problems" ([{"line","column",
/// "message"}]) say why a declaration does not read, as the user's may no
/// longer after a local type it names goes, and are absent otherwise.
/// \p OptionsJson (may be null) asks instead for
/// - {"declaration":"..."}: that declaration read the same way, a check
///   before it is stated that changes nothing;
/// - {"parameter":N,"type":"T"}: the function's declaration with its Nth
///   parameter (from 0, as printed) of type T, as Convert to struct * makes
///   it; T may name the parameter too ("struct _KAPC *Apc").  This one is
///   an error, not "problems", when the function's declaration or T does
///   not read, and on i386 when the function takes parameters in registers,
///   which NeverD's declarations do not place.
/// Null with neverd_last_error when no function starts at \p Entry or the
/// request is malformed.  Free with neverd_free_string.
NEVERD_API const char *neverd_func_type_json(neverd_session_t Sess,
                                             neverd_va_t Entry,
                                             const char *OptionsJson);
/// Read a proposed declaration synchronously on this session. The reader
/// may prepare and page the function's source and collect its user reads.
/// It must not edit or reload the session, nest previews, or throw.
typedef void (*neverd_func_preview_fn)(void *Context);
/// Run \p Read once with \p Declaration in place of the declaration at
/// \p Entry for source analysis only. No edit is published. The preview
/// uses its own unsolved analysis cache; the session keeps its call
/// summaries. As with a new function selection, prepared results expire.
/// Returns 0 after the reader runs, or -1 with neverd_last_error for an
/// unchanged declaration (after trimming) or another error.
NEVERD_API int neverd_func_preview(neverd_session_t Sess, neverd_va_t Entry,
                                   const char *Declaration,
                                   neverd_func_preview_fn Read, void *Context);
/// Format exact enum/flag bits using the current local type library.
/// Value is an unsigned decimal string, or hexadecimal with a 0x/0X prefix.
/// Leading zeros remain decimal. Bits is the logical operand width.
/// Null with neverd_last_error on refusal; free with neverd_free_string.
NEVERD_API const char *neverd_enum_value_json(neverd_session_t Sess,
                                              const char *Type,
                                              const char *Value, unsigned Bits,
                                              int Flags);
/// Inspect/validate a bounded analyst stack frame; returned JSON is owned by
/// the caller. Options: {snapshot, points:[{address,after}],
/// variables:[{offset,bytes,name,type}]}. Null with neverd_last_error on
/// refusal; free with neverd_free_string.
/// An optional input_sha256 binds a policy to its input image. The response
/// includes a reusable policy object with the current snapshot and digest.
NEVERD_API const char *neverd_stack_frame_json(neverd_session_t Sess,
                                               neverd_va_t Entry,
                                               const char *OptionsJSON);
/// Check a source-only scalar/pointer type against the local library and
/// exact machine width. Request: {"type":string,"bytes":1..16,"floating":bool}.
/// Alternatively, {"object_address":"0x..."} inspects the original type,
/// name and width of a global object without decompiling a function. Debug
/// declarations, exact data symbols or explicitly sized data items own the
/// extent; an interior address or unsized label is refused.
/// Does not change the image, machine IR, ABI or rewriting authority.
/// Null with neverd_last_error on refusal; free with neverd_free_string.
NEVERD_API const char *neverd_source_type_json(neverd_session_t Sess,
                                               const char *RequestJson);
/// The user's function edits, [{"addr","state"?,attributes...}] in address
/// order, where "state" is "created" or "deleted" and the attributes are
/// neverd_func_edit's.  Free with neverd_free_string.
NEVERD_API const char *neverd_functions_json(neverd_session_t Sess);
/// The user's function edits at entries in [\p Begin, \p End), as
/// neverd_functions_json lists them: neverd_func_create, neverd_func_delete
/// and neverd_func_edit change the row at their entry alone, read without
/// listing every edit.  Empty where \p End is not above \p Begin.  Free
/// with neverd_free_string.
NEVERD_API const char *neverd_functions_range_json(neverd_session_t Sess,
                                                   neverd_va_t Begin,
                                                   neverd_va_t End);
/// Write or read the edits as `<input>.neverd/functions.json`, which
/// neverd_session_load reads too.  Return 0, or -1 with neverd_last_error.
NEVERD_API int neverd_functions_save(neverd_session_t Sess);
NEVERD_API int neverd_functions_load(neverd_session_t Sess);

/// Make the bytes from \p Addr the user's data item, given by the JSON object
/// \p Row: {"kind":"byte"|"word"|"dword"|"qword"} for a value of that size,
/// {"kind":"string","encoding":E,"size":N} for a string of N bytes in
/// encoding E (a name of neverd_string_encodings_json()), its zero terminator
/// included, or {"kind":"undefined","size":N} for N bytes shown as bytes,
/// whatever analysis reads there. {"kind":"code","size"?:N} defines one
/// native instruction in file-backed executable bytes, without creating a
/// function. The SDK decodes its size; a supplied N must match it exactly.
/// A supplied size must be an integer for every item kind.
/// Invalid bytes or an unknown instruction mode fail. An item replaces the one
/// at its address; undefined bytes it covers give way to it and stay undefined
/// around it, and it may share no byte with another item.  Returns 0, or -1
/// with neverd_last_error.  neverd_items_save keeps the items.
NEVERD_API int neverd_item_set(neverd_session_t Sess, neverd_va_t Addr,
                               const char *Row);
/// Forget the user's item at \p Addr.  Returns 0, or -1 when none starts
/// there.
NEVERD_API int neverd_item_clear(neverd_session_t Sess, neverd_va_t Addr);
/// The user's data items, [{"addr","kind","size","encoding"?}] in address
/// order.  Free with neverd_free_string.
NEVERD_API const char *neverd_items_json(neverd_session_t Sess);
/// The user's data items that share a byte with [\p Begin, \p End), as
/// neverd_items_json lists them: what an item set over that span can change,
/// read without listing every item.  Empty where \p End is not above
/// \p Begin.  Free with neverd_free_string.
NEVERD_API const char *neverd_items_range_json(neverd_session_t Sess,
                                               neverd_va_t Begin,
                                               neverd_va_t End);
/// Write or read the items as `<input>.neverd/items.json`, which
/// neverd_session_load reads too.  Return 0, or -1 with neverd_last_error.
NEVERD_API int neverd_items_save(neverd_session_t Sess);
NEVERD_API int neverd_items_load(neverd_session_t Sess);

/// Show operand \p Operand (0 to 7) of the instruction at \p Addr as the JSON
/// object \p FormatJson says: {"base": a base of OperandFormats.def ("number"
/// is the listing's own choice, "hex", "decimal", "binary", "char", "offset",
/// "struct", "enum"), "negate"?: true to change the sign, "invert"?: true to
/// invert the bits}.  A structure offset ("struct", IDA's T) adds "type", a
/// structure or union of the program's local types, and "delta"?, how many
/// bytes into the type the register points: the number lands delta bytes
/// further in (neverd_local_type_member_json), and 0 with delta 2 shows as
/// `[rcx+(_KAPC.Size-2)]`.  A structure offset neither negates nor
/// inverts. An enum adds its local "type" and optional boolean "flags";
/// it accepts neither negate/invert nor delta. Only enums accept flags.
/// NULL, or the "number" base unchanged, forgets the
/// operand's format.  \p Addr lies in executable code.  Returns 0, or -1
/// with neverd_last_error.  neverd_operand_formats_save keeps the formats.
NEVERD_API int neverd_operand_format_set(neverd_session_t Sess,
                                         neverd_va_t Addr, int Operand,
                                         const char *FormatJson);
/// The user's operand formats, [{"addr","operands":[{"operand","base",
/// "negate","invert","type"?,"delta"?,"flags"?},...]},...] in address order.
/// Structure offsets keep type/delta, enums keep type/flags.
/// Free with neverd_free_string.
NEVERD_API const char *neverd_operand_formats_json(neverd_session_t Sess);
/// Write or read the formats as `<input>.neverd/operands.json`, which
/// neverd_session_load reads too.  Return 0, or -1 with neverd_last_error.
NEVERD_API int neverd_operand_formats_save(neverd_session_t Sess);
NEVERD_API int neverd_operand_formats_load(neverd_session_t Sess);

#ifdef __cplusplus
}
#endif

#endif // NEVERD_SDK_CAPI_PERSIST_H

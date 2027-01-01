//===- NeverDCAPIQuery.h - C API image queries and graphs ---------*- C -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Read-only interrogation of a loaded image: the info-panel and header
/// tables, control-flow and call graphs, address resolution, byte/string
/// search, and function-level diffing between two sessions.
///
/// All returned strings are heap-allocated via strdup(); callers must
/// free them with neverd_free_string().
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SDK_CAPI_QUERY_H
#define NEVERD_SDK_CAPI_QUERY_H

#include "neverd/sdk/NeverDCAPITypes.h"

// fork 新增的分页查询 API 使用 uint64_t 游标；C 头必须自行引入 stdint，
// 不能假设翻译单元中已存在该定义。
#include <stdint.h>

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
// Info panels (return JSON)
// ===--------------------------------------------------------------------===//

/// Imports as [{"module","name","ordinal","iat_addr","stubs"}].  "iat_addr"
/// is the format-native data slot; "stubs" lists the executable veneers (ELF
/// PLT entries, Mach-O stubs, import thunks) known to forward to the import,
/// in ascending address order.  "c_name", present when it differs from
/// "name", is what C code calls the import: the symbol without the underscore
/// its format adds (Mach-O, i386 COFF).
NEVERD_API const char *neverd_imports_json(neverd_session_t Sess);
NEVERD_API const char *neverd_exports_json(neverd_session_t Sess);
/// Exact pointer slots that hold an imported symbol's address, from every
/// format's binding metadata (ELF GLOB_DAT and JUMP_SLOT GOT entries, PE IAT
/// entries, Mach-O bindings): [{"addr","name","addend"}] in address order,
/// with "c_name" as for neverd_imports_json.  Slots whose metadata names
/// conflicting symbols are omitted.
NEVERD_API const char *neverd_import_slots_json(neverd_session_t Sess);
/// The unwind record whose code range contains \p Address, as
/// {"begin","end","encoding","personality"?,"language_data"}, or null.
/// "begin" and "end" bound the code the record describes, "encoding" names
/// its format ("dwarf-fde", "x64-unwind-v1", ...), "personality" is the
/// resolved personality routine when one is known, and "language_data" is
/// true when the record carries decoded language-specific data.
/// AArch64 additionally returns "return_address" with the exact "query_pc"
/// (no return-PC subtraction), "dwarf_state_at_pc" and "compact_recipe".
/// An implicit Darwin FDE or supported compact-only frame also has
/// "instruction_state_at_pc", derived from bounded instruction and frame
/// analysis independently of the DWARF result. Either metadata source is null
/// when absent. Present results have "status": known, unknown, unsupported,
/// malformed, out_of_range or resource_limit; an optional "diagnostic" explains
/// unavailable results. Known results have "kind": unsigned, sp or sp_and_pc.
/// Signed kinds also have "key": a or b; sp_and_pc adds "recipe": hint_pacm or
/// non_hint_pauth_lr, and "signing_pc". Addresses use the same
/// hexadecimal-string convention as begin/end. A compact recipe describes the
/// completed prologue, not whether the return address is already signed at
/// query_pc. It never replaces a failed DWARF state query. These static results
/// do not authenticate or unwind a pointer.
NEVERD_API const char *neverd_unwind_frame_json(neverd_session_t Sess,
                                                neverd_va_t Address);
/// The parts of functions that lie apart from their bodies, as
/// [{"begin","end","function"}] in address order: code that unwind records
/// chained to a function's own cover past a gap in its body, where compilers
/// move cold paths out of line.  "function" is the entry of the function
/// each part belongs to.
NEVERD_API const char *neverd_function_chunks_json(neverd_session_t Sess);
NEVERD_API const char *neverd_segments_json(neverd_session_t Sess);
/// Text strings in the image's initialized data that is not code: C strings
/// in ASCII or UTF-8, UTF-16 or UTF-32 strings in either byte order, and C
/// strings in legacy code pages, each ending in a zero code unit.  Also the
/// literals symbols spell (neverd_symbols_json's "literal") where the image
/// holds the bytes the name spells: wherever they lie -- a kernel keeps them
/// among its code -- however short they are, whatever characters they hold
/// and whichever encodings are searched, since the symbol says they are text.
/// \p OptionsJson is NULL for the defaults or an object with optional
/// "encodings" (names from neverd_string_encodings_json(); default those it
/// marks "default"), "preferred" (a legacy code page that reads a C string
/// first and so wins where other code pages read it as text too; searched
/// whether or not "encodings" names it; without it the code pages read in
/// the order neverd_string_encodings_json() lists them) and "min_length"
/// (display columns, a wide East Asian character counting two, 1 to 1024,
/// default 4).  Returns
/// [{"addr","length","chars","encoding","literal"?,"value"},...] in address
/// order, where "length" counts bytes without the terminator, "literal" is
/// true for a literal a symbol spells, which wins over text a scan reads in
/// its bytes, and "value" is UTF-8; or NULL with neverd_last_error() for
/// malformed options.
NEVERD_API const char *neverd_strings_ex_json(neverd_session_t Sess,
                                              const char *OptionsJson);
/// One page of neverd_strings_ex_json(): the strings that start at or after
/// \p FirstAddr, at most \p MaxRows of them (clamped to 1..65536, but never
/// splitting the strings that start at one address), as {"strings":[rows as
/// that function lists them],"next_addr":"0x..."|null}.  The image is scanned
/// once per options, so reading every page costs about one call of that
/// function and no result grows with the image.  NULL with
/// neverd_last_error() for malformed options.
NEVERD_API const char *neverd_strings_page_json(neverd_session_t Sess,
                                                const char *OptionsJson,
                                                neverd_va_t FirstAddr,
                                                int MaxRows);

/// The string that starts at \p Addr, as neverd_strings_ex_json() reads one
/// with \p OptionsJson (NULL for the default encodings), except that a single
/// character is enough when the options name no "min_length".  Returns
/// {"addr","length","chars","encoding","value"} as that function's rows, and
/// "unit", the bytes of the encoding's code unit (and so of the terminator),
/// or NULL with neverd_last_error() when no string starts there.
NEVERD_API const char *neverd_string_at(neverd_session_t Sess, neverd_va_t Addr,
                                        const char *OptionsJson);
/// The encodings neverd_strings_ex_json() can search:
/// [{"name","spelling","unit","default","legacy"},...], where "spelling" is
/// how a listing names the encoding (empty for plain ASCII), "unit" the bytes
/// of one code unit, "default" whether a search without options uses it and
/// "legacy" whether it is an 8-bit code page.
NEVERD_API const char *neverd_string_encodings_json(void);
/// The instructions of up to \p MaxFunctions native functions, from
/// \p FirstEntry in entry order, that refer to the text of a string the
/// options (as neverd_strings_ex_json() takes them) find.  A reference into
/// a string reads its text from the first character that starts at or after
/// that byte, and counts only while at least the minimum length of characters
/// remains there.  An instruction that reads or writes a slot the loader
/// relocated, whose pointer reaches such text, refers to it through the slot.
/// Returns {"refs":[["from","to","string",text_offset,"kind",
/// "via"|null,"instruction"],...],"next_entry":"0x..."|null,
/// "function_count":int}: "to" is the referenced byte, "string" the start of
/// the string holding it, text_offset where its text begins in that string's
/// UTF-8 "value", "kind" read, write or offset, "via" the slot, and
/// "instruction" the referring instruction as neverd_disasm_json() spells
/// it.  Functions decode as for
/// neverd_code_refs_json(), and MaxFunctions is clamped to 1..4096.  NULL
/// with neverd_last_error() for malformed options or an EVM or SBF image.
/// Computed references use the same settled register constants and independent
/// entries as neverd_code_refs_json(). This query never starts decompilation.
/// The first page also includes data slots referring to a string. Relocated
/// pointers have kind "offset" and inferred pointers have kind
/// "candidate_offset". Data slots have an empty instruction field. The first
/// page (FirstEntry == 0) also contains mapped, validated embedded ELF
/// relocation references, kind "embedded_offset". Their instruction field
/// describes the object/section/relocation instead of outer machine code.
/// Control-prefixed text keeps the original target in "to" and the printable
/// text start in "string"; no instruction or address is rewritten.
NEVERD_API const char *neverd_string_refs_json(neverd_session_t Sess,
                                               const char *OptionsJson,
                                               neverd_va_t FirstEntry,
                                               int MaxFunctions);
/// Plaintext ELF objects contained in the loaded file: an array of records
/// with file_offset, size, bits, big_endian, machine, elf_type, diagnostic,
/// relocation counts and refs. File offsets and optional mapped from/to
/// addresses are hexadecimal strings. References retain section coordinates,
/// original relocation record, symbol and addend; string_address may follow a
/// non-NUL control prefix while to remains the real target. Unmapped offsets
/// have null addresses. Malformed candidates have no refs. Unsupported forms
/// are counted, never guessed. No nested code is admitted to the outer image's
/// function list, and this query neither decrypts nor executes payloads.
NEVERD_API const char *neverd_embedded_objects_json(neverd_session_t Sess);
/// Conditional strings computed by one x64 or AArch64 function. Prepares its
/// source analysis, without emitting C, HighIR or a native LLVM module. Returns
/// {"function","complete","strings":[{"block","instruction","address",
/// "encoding","text","bytes","inputs":[{"address","initializer","value"}],
/// "entry_registers":[{"offset","bytes","value"}]}]}.
/// Addresses and register values are hexadecimal strings; "bytes" is the full
/// observed byte sequence in hexadecimal, including its terminator. Input-byte
/// values and register widths are integers. Each text is conditional on all
/// listed memory/register inputs at its block entry and successful execution
/// through the observation instruction (which can follow the last store).
/// Initializers propose values, without
/// proving that an entry path executes them. "complete" describes completion
/// within the supported observation domain, not recovery of every string or
/// whole-function equivalence. The query never changes the image's bytes or
/// literal-string catalogue. NULL with neverd_last_error() on failure.
NEVERD_API const char *neverd_computed_strings_json(neverd_session_t Sess,
                                                    neverd_va_t FuncEntry);
/// \p Text (UTF-8) with every character case-folded by Unicode simple case
/// folding, so that a filter matches text regardless of case in any script.
/// Bytes that are not UTF-8 stay as they are.  NULL for NULL.
NEVERD_API const char *neverd_fold_case(const char *Text);
/// \p Name as a listing reads it: an Itanium or Microsoft C++, Rust, Swift or
/// D mangled name as its language spells it, the way function identities'
/// "display_name" is (C++ template arguments equal to their defaults dropped,
/// a legacy Rust hash dropped), also with one leading underscore more (a
/// Mach-O symbol or an ELF PLT entry's name), and any other name as it is.
/// NULL for NULL.
NEVERD_API const char *neverd_demangle(const char *Name);
/// \p Size bytes decoded in \p Encoding (a name or alias of
/// neverd_string_encodings_json()) for display, one cell per byte:
/// {"cells":[...]}, where a character's first byte holds its text (UTF-8), a
/// later byte of it "", and a byte that decodes to nothing shown (a control,
/// an unmapped byte) null.  Wide encodings decode whole units from the first
/// byte.  Returns NULL for an unknown encoding or a size outside 0-65536.
NEVERD_API const char *neverd_decode_text_json(const unsigned char *Bytes,
                                               int Size, const char *Encoding);
NEVERD_API const char *neverd_strings_json(neverd_session_t Sess,
                                           int MinLength);
NEVERD_API const char *neverd_xrefs_to_json(neverd_session_t Sess,
                                            neverd_va_t Addr);
NEVERD_API const char *neverd_xrefs_from_json(neverd_session_t Sess,
                                              neverd_va_t Addr);
/// What the code that refers to \p Callee passes it, as the decompiled C of
/// each function holding a reference shows it: {"callee","callee_identity",
/// "callers","complete","calls":[{"caller","caller_name","site","line"?,
/// "call"?,"arguments"?,"mapping_status"?,"error"?}]}.  "line" is the C line
/// the reference's instruction maps to, "call" the call of \p Callee on it
/// and "arguments" its arguments, as the C spells them; a reference that is
/// no direct call has no "call", and one no line keeps has
/// "mapping_status":"unmapped".  At most \p MaxCallers (1-64) callers are
/// decompiled, in address order; "complete" says whether that was all of
/// them.  Returns NULL with a session error for no image or a count out of
/// range.  Free with neverd_free_string.
/// The classes the image's C++ run-time type information describes, read
/// from the loaded image, so a stripped image keeps them: {"classes":
/// [{"name","mangled_name","abi","typeinfo","bases":[{"name","typeinfo"?,
/// "offset","virtual","public"}],"vtables":[{"address","offset","slots":
/// [{"function"?,"name"?,"symbol"?}]}]}]}, by typeinfo address. "abi" is
/// "itanium" or "microsoft" (Windows images). A vtable's "address" is what
/// a virtual table pointer holds, its first slot, and its "offset" where
/// the subobject that points to it lies in the complete object; a slot names
/// its function, and the symbol a relocation binds it to where one does, as
/// a pure virtual function's. Itanium lists a class's direct bases, and
/// also classes without virtual functions whose typeinfo the image holds;
/// Microsoft lists every base, and only classes with virtual functions. A
/// table's slots end at the first word that is no function or where another
/// object starts, as a data symbol or, once analysis has run, the code's
/// references show. Returns NULL with a session error when no image is
/// loaded. Free with neverd_free_string.
NEVERD_API const char *neverd_cxx_classes_json(neverd_session_t Sess);
NEVERD_API const char *neverd_call_arguments_json(neverd_session_t Sess,
                                                  neverd_va_t Callee,
                                                  int MaxCallers);

// ===--------------------------------------------------------------------===//
// Sections / Symbols / Relocations / Headers / Entry points / Dashboard
// ===--------------------------------------------------------------------===//

NEVERD_API const char *neverd_sections_json(neverd_session_t Sess);
/// The image's symbols with the user's names applied, as
/// [{"addr","literal"?,"name","size"}].  "literal" is true where the name
/// spells a string literal rather than naming an object, as MSVC names the
/// literals it pools (`??_C@_15OHIPBLFN@?$AAS?$AAA@` is L"SA"); a listing
/// names the string by its text instead.  A name the user gives is never one.
NEVERD_API const char *neverd_symbols_json(neverd_session_t Sess);
/// The symbols of neverd_symbols_json that are not functions.
NEVERD_API const char *neverd_data_symbols_json(neverd_session_t Sess);
/// One page of neverd_data_symbols_json(). \p First is the cursor the
/// previous page returned in "next", or 0 to start. \p MaxRows is clamped
/// to 1..kMaxDataSymbolRowsPerPage. Returns
/// {"next":N|null,"symbols":[rows as neverd_data_symbols_json lists them]}.
/// "next" is the cursor of the following page, or null when the list is
/// exhausted. A page stays within kMaxDataSymbolPageBytes; a single symbol
/// that cannot is an error (NULL and neverd_last_error()) rather than a
/// truncated name. Reading every page yields the same rows, in the same
/// order, as neverd_data_symbols_json().
NEVERD_API const char *neverd_data_symbols_page_json(neverd_session_t Sess,
                                                     uint64_t First,
                                                     int MaxRows);
/// Linux ET_REL modules can also report "target_section" from sh_info.
/// For these records "addr" is an offset within the target section.
/// "symbol_type" is ELF STT_*. For a symbol defined in an ordinary section,
/// "symbol_section" and "symbol_value" give that section and raw st_value.
/// The addend is separate, including for unnamed STT_SECTION symbols.
NEVERD_API const char *neverd_relocs_json(neverd_session_t Sess);
/// The image's headers.  "language" is the runtime that built the image as
/// {"runtime","version"?,"secondary":[],"evidence":[],"pseudocode":[]}: "c",
/// "c++-itanium", "c++-msvc", "rust", "go", "objective-c", "swift", "delphi",
/// "ada", "d" or "unknown", with the Go release when the image names one;
/// "pseudocode" lists "c", plus "cpp", "rust" or "go" for an image with
/// that language's code. For PE images with a known subsystem, "pe" gives
/// "subsystem", "subsystem_source" and an optional "subsystem_name". When
/// present, "tls_callback_table" describes the original image's table address
/// and the accepted callback slot and entry pairs. "complete" requires a
/// terminating zero and a valid entry in every preceding slot.
/// Linux containers and modules can supply "linux_boot" and "linux_module".
/// "linux_config" summarizes an embedded IKCONFIG, or reports a query error
/// when the record is malformed. Absent configuration evidence omits the key.
NEVERD_API const char *neverd_headers_json(neverd_session_t Sess);
/// Return an owned JSON object with the verified Linux .config "text",
/// SHA-256, gzip extent in the decoded image, the original "gzip_hex" bytes,
/// "gzip_sha256" and an "options" object of CONFIG_ names to raw string values.
/// Explicitly disabled entries map to "n".
/// Missing or invalid evidence returns NULL and sets neverd_last_error().
NEVERD_API const char *neverd_linux_config_json(neverd_session_t Sess);
/// Return ordered Linux .modinfo records with uncompressed ELF file offsets.
/// Each record has "key" and "value", or "raw_hex" for a non-UTF-8 or
/// unstructured record. Failure returns NULL and sets neverd_last_error().
NEVERD_API const char *neverd_linux_modinfo_json(neverd_session_t Sess);
/// Return an owned JSON object with the architecture and undefined symbols
/// referenced from allocated Linux module sections. Each row retains its ELF
/// binding and type plus branch, exact-address and other relocation counts.
/// The separate versions array pairs each declared name with its 32-bit CRC,
/// including version checks without an allocated relocation. A consistent
/// module export table adds "exports" with "name", analysis-time "addr"
/// (which can be zero), and "crc" when available. Nonempty export namespaces
/// use "namespace" for UTF-8 or "namespace_hex" for other bytes.
/// Failure returns NULL and sets neverd_last_error().
NEVERD_API const char *neverd_linux_module_imports_json(neverd_session_t Sess);
/// Return owned JSON with "arch" and "exports" from a linked Linux kernel.
/// Each export includes "name", hexadecimal "addr" and, when available,
/// an unsigned 32-bit "crc". These are link-time identities, including data
/// and per-CPU offsets. They do not establish function entry points.
/// A nonempty export namespace adds "namespace" for UTF-8 or "namespace_hex"
/// for other bytes. The field reports the export, not a module permission.
/// Optional "per_cpu" gives the template "addr", byte "size" and exported
/// "variables" with BTF byte offsets and sizes. "per_cpu_error" describes
/// template errors separately so the ordinary export list remains usable.
/// Optional "bitmap_abi.next_bit_args" is 3 or 6 for a unique exported
/// _find_next_bit with a matching BTF definition and parameter types.
/// A missing or inconsistent kernel export table returns NULL and sets
/// neverd_last_error(). This query does not alter neverd_exports_json().
NEVERD_API const char *neverd_linux_kernel_exports_json(neverd_session_t Sess);
NEVERD_API const char *neverd_entrypoints_json(neverd_session_t Sess);
/// An overview of the loaded image: "file" (path, name, format, arch, bits,
/// entry, base, size), "hashes" of the input file ("md5", "sha256" and
/// "crc32" in lowercase hex) and "counts".
NEVERD_API const char *neverd_dashboard_json(neverd_session_t Sess);

// ===--------------------------------------------------------------------===//
// CFG graph (returns JSON: nodes + edges)
// ===--------------------------------------------------------------------===//

/// Native edge types are "unconditional", "true", "false" and "exception".
/// An exception edge identifies a fixup, not a normal branch successor.
NEVERD_API const char *neverd_cfg_json(neverd_session_t Sess,
                                       neverd_va_t FuncEntry);

// ===--------------------------------------------------------------------===//
// Call graph (function-level call relationships)
// ===--------------------------------------------------------------------===//

/// Return an owned JSON object with complete function nodes and call edges.
/// SBF recovery is exact-or-empty under typed host resource budgets: when a
/// budget is exhausted this returns {"nodes":[],"edges":[]} and records the
/// diagnostic for neverd_last_error(). A partial edge relation is never
/// published.
NEVERD_API const char *neverd_callgraph_json(neverd_session_t Sess);

/// Call paths between functions, read from each function's direct
/// references (neverd_code_refs_json) without starting analysis.  Nodes are
/// functions and imports; an import's veneer (a PLT entry, an import thunk)
/// is the import.  A node calls, jumps to the entry of, or transfers through
/// a slot holding another; with "data_refs" it also takes, reads or writes
/// its address.  \p OptionsJson is an object: "waypoints" (2 to 64, each a
/// "0x..." address of a function entry, an import's slot or veneer, or a
/// function's or import's name), visited in order, one segment between each
/// two; "exclude" (nodes no path passes, unless they are waypoints);
/// "max_depth" (edges per segment, 1-64, default 16); "shortest_only"
/// (bool); "data_refs" (bool); "max_paths" (0-1000, default 32) and
/// "max_listed" (1-100000 nodes and edges per segment, default 4096).
/// Returns {"segments":[{"from","to","shortest","node_count","edge_count",
/// "nodes":["0x..."],"edges":[["from","to","kind","site"]],"paths":
/// [["0x...",...]],"complete","reversed"?}],"unconnected":int,"nodes":
/// [{"address","name","kind":"function"|"import","module"?,"library"?}],
/// "max_depth","data_refs"}.  A segment's nodes are those on a path of at
/// most "max_depth" edges (with "shortest_only", of "shortest" edges), in
/// order of distance from "from"; "kind" is "call", "jump", "indirect" or
/// "data"; "site" is the first instruction making the reference.  Paths are
/// simple, shortest first.  Waypoints that connect only the other way round
/// give that segment with "reversed":true; neither way, "shortest" is null
/// and the segment counts in "unconnected".  "complete" is false when
/// "max_listed" or "max_paths" cut a list, or path enumeration exceeded its
/// step budget.  NULL with neverd_last_error() for malformed options, an
/// unknown waypoint, or an EVM or SBF image.
NEVERD_API const char *neverd_call_paths_json(neverd_session_t Sess,
                                              const char *OptionsJson);

/// The functions and imports one function reaches through the same graph
/// as neverd_call_paths_json(), or the functions that reach it.
/// \p OptionsJson is an object: "root" (required, as a waypoint is named);
/// "direction" ("callees", the default, or "callers"); "max_depth" (1-64,
/// default 1); "max_listed" (1-100000, default 4096); "data_refs"; "exclude";
/// and "expand_library" (bool): imports, and unless it is true functions
/// byte signatures name as library code, are listed but not expanded.
/// Returns {"root","direction","max_depth","nodes":[{...,"depth"}],
/// "edges":[["caller","callee","kind","site"]],"depth_limited","complete",
/// "bottom_up"?}: nodes in breadth-first order, "depth_limited" when a node
/// at "max_depth" has more, "complete" false when "max_listed" cut the
/// list.  For callees, "bottom_up" lists the reached functions that expand
/// with each one's callees before it and the root last: the order to
/// decompile them in.  NULL with neverd_last_error() as for
/// neverd_call_paths_json().
NEVERD_API const char *neverd_call_tree_json(neverd_session_t Sess,
                                             const char *OptionsJson);

// ===--------------------------------------------------------------------===//
// Address resolution
// ===--------------------------------------------------------------------===//

/// Exact functions include optional display_name/linkage_name, name/display
/// origins, recognition_state and library_annotations. User/stated names keep
/// precedence. This query does not force native analysis; evidence may be
/// pending.
NEVERD_API const char *neverd_resolve_addr(neverd_session_t Sess,
                                           neverd_va_t Addr);

// ===--------------------------------------------------------------------===//
// Byte pattern / string search across all segments
// ===--------------------------------------------------------------------===//

NEVERD_API const char *neverd_search_bytes(neverd_session_t Sess,
                                           const unsigned char *Pattern,
                                           int PatternLen, int MaxResults);
NEVERD_API const char *neverd_search_string(neverd_session_t Sess,
                                            const char *Pattern,
                                            int CaseSensitive, int MaxResults);
/// Bounded search in address order. Options: kind
/// (bytes/text/immediate/instructions),
/// pattern, limit (1..4096), optional exclusive from address, backward and
/// case_sensitive booleans. A bytes pattern is hexadecimal pairs, where `?`
/// stands for a digit of any value: `48 8B ?? 24` and `4?` match any byte
/// there and any byte 0x40-0x4F. Returns owned JSON
/// {items,complete,next_address}; a non-null next_address resumes after the
/// last item in the same direction. Immediate pages decode native executable
/// ranges in bounded chunks. Repeat the same request while building is true.
/// coverage and undecoded_ranges report skipped ranges; matches do not assert
/// reachability or include memory displacements. Numeric values use the logical
/// operand width. Matches stay within one segment's initialized bytes. Invalid
/// options fail with null and a session error. Legacy search uses the same
/// matcher.
/// An instructions pattern is a sequence of instructions as
/// neverd/decode/InstructionPattern.h reads one: steps parted by `;`, each a
/// mnemonic with operand classes (reg, reg64, imm, mem), immediate values,
/// operand text or `->NAME` for the function or import a transfer or a slot
/// names, and `...N` for up to N instructions between, as
/// `mov reg64, imm; ...4; call ->malloc`. Its pages decode like immediate
/// pages and report building, coverage and undecoded_ranges alike; a
/// sequence lies within one function, in address order. An item gives the
/// first instruction's addr, the end after the last, the instructions the
/// steps took as [{addr,text}] and their texts joined as context. Classes,
/// values and names need an x86 or ARM image; mnemonics and text match on
/// every architecture the decoder reads.
NEVERD_API const char *neverd_search_page(neverd_session_t Sess,
                                          const char *OptionsJSON);

/// Physical register inventory, reaching definitions, uses or static value
/// before PC in Entry's original LowIR. Options: kind and register. Calls,
/// undefined effects and unknown paths remain explicit boundaries. Owned JSON.
NEVERD_API const char *neverd_register_flow_json(neverd_session_t Sess,
                                                 neverd_va_t Entry,
                                                 neverd_va_t PC,
                                                 const char *OptionsJSON);

// ===--------------------------------------------------------------------===//
// Binary diff (function-level comparison between two sessions)
// ===--------------------------------------------------------------------===//

NEVERD_API const char *neverd_diff_functions(neverd_session_t SessA,
                                             neverd_session_t SessB);
NEVERD_API const char *neverd_diff_decompile(neverd_session_t SessA,
                                             neverd_va_t EntryA,
                                             neverd_session_t SessB,
                                             neverd_va_t EntryB);

#ifdef __cplusplus
}
#endif

#endif // NEVERD_SDK_CAPI_QUERY_H

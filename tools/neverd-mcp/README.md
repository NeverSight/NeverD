# NeverD MCP

For the offline JavaScript/web analysis surface implemented entirely in C++,
use the separate [neverd-web-mcp](../neverd-web-mcp/README.md) executable.

`neverd-mcp` is one native executable, built with the worker and installed
beside it (`NeverD.app/Contents/MacOS/neverd-mcp` on macOS). It uses the same C ABI library as the worker. File sessions can share
one local analysis process. There is no interpreter, TCP listener, Qt, model
provider, or agent loop. It implements MCP
**2025-11-25** JSON-RPC over newline-delimited stdio, and answers a client that
asks for 2025-06-18 in kind. As with the tools-only Harness gateway, send
`initialize` as a request with an ID. After its reply, send
`notifications/initialized` **without** an ID. Reversing those message
roles does not put either server into the ready state. Only
[negotiation rules](../common/transport/McpProtocol.h) are shared here,
not a session, tool permissions or investigation data.

Build it with `cmake --build build --target
neverd-mcp`.

## Headless use

Configure your MCP host with an explicit executable and arguments, for example:

```json
{
  "mcpServers": {
    "neverd": {
      "command": "/absolute/path/to/neverd-mcp",
      "args": ["--file", "/absolute/path/to/your-binary"]
    }
  }
}
```

To add that entry to a client's own configuration instead of editing it by
hand, run `neverd-mcp --setup CLIENT --file /absolute/path/to/your-binary`
(or `--attach CREDENTIAL_FILE`), where CLIENT is `claude-desktop`,
`claude-code` (the project's `.mcp.json` in the current folder), `cursor`,
`windsurf`, `vscode` or `codex`. It adds or replaces the one entry that starts
this executable as given, under `--name` (`neverd` unless asked otherwise),
and keeps every other server and setting in their order. The file it replaces
is kept beside it as `*.neverd-backup`, and the entry approves no tool in
advance. A file that does not parse, holds comments a rewrite would drop, or
defines the server in another form is left as it is, and the command prints
the entry to add by hand. `--config PATH` writes another file, and `--dry-run`
prints the result instead of writing it. Restart the client to load the server.

The server opens only that input, read-only, as the workbench opens a file.
MCP callers cannot select other files, load plugins, edit annotations, run
targets on the host or launch commands. Two explicit guest tools can emulate
the opened file. Decompilation and some queries may trigger the existing
full-image analysis; read-only means no persistent project edits rather than
no internal analysis work. File mode discovers functions and prepares code
and incoming references on demand, not by warming every function in the
background. Deploy the matching SDK with the executable. `--worker`, which
named the worker an earlier Python adapter started, is refused.

### Shared file engines

Separate clients can launch the ordinary `neverd-mcp --file INPUT` command.
Each keeps its own stdio process, initialization, IDs, cancellations and
snapshot links. Compatible processes start **one** additional invocation of
the same executable to own the image, analysis and caches. For example, 22
clients still have 22 pipes and 22 small frontends, not 22 copies of the
engine. Different queries still execute serially, so an unrelated slow query
on the same image can delay other callers. Use `--no-share` for the prior
private in-process behavior when isolation or parallel execution matters more.

When clients request the same decompilation page concurrently, the engine can run
the read once and send each client the same successful result. For
`list_xrefs` with a label and `source="index"`, the host resolves the exact
address and reads the index in one round trip. Consecutive identical requests
in the same batch can share that successful page. A different read ends
this reuse: rendering another function can add virtual references without
changing the project revision. Neither labels nor pages are cached between
batches by the transport.

For both kinds of reads the host matches
the backend operation, payload, response shape and expected revision.
The frontend applies presentation options such as `exact` to its own result.
For example, different directions, offsets, labels, source options, representations
or expected revisions never merge. There is no batching delay or persistent
reply cache: only requests admitted before the first reply can reuse it.
Each frontend still handles its own cancellation and assigns its own
snapshot links. Metadata, explicit analysis tools and errors
are not coalesced.

On a cached file decompilation, the tool reads the page text and header
without rebuilding the worker's row, reference and name tables. Reading
the corresponding `neverd://project/decompile` resource still returns the
full page. This does not change the selected representation or introduce
another cache.

Sharing is local to the user and runtime directory. The canonical input
path, file identity and version (size and timestamps), executable generation
and idle setting must agree. A copy at another path has its own engine.
The socket is local (AF_UNIX, including on modern Windows), not a network
endpoint. Its protocol only accepts read-only MCP file queries; a client
cannot request an arbitrary worker operation or choose another file.
If local sockets are unavailable, use `--no-share`. Workbench attachments
never participate. Assuming new ARM/Thumb modes moves just that client to a
private engine; other clients keep their own decoding choices.

After a quiet second the engine host and stdio process each ask their own
allocator to return unused pages once. The loaded image and live caches remain
available. The shared engine exits when its last frontend disconnects or after **five minutes**
without file queries. It never applies this idle limit to running analysis.
Override the interval with `--engine-idle-seconds N` (1–86400). A connected
frontend still answers pings, lists tools and serves cached snapshots.
The next file query starts or joins an engine, checking that the original
input generation is still available. Reopen the session if the file changed.
Frontends encode requests before reserving a slot. While the previous call
guarantees that the host has not yet idled out, only the reply wakes the
frontend; there is no separate slot acknowledgement. A new or possibly idle
connection waits for confirmation before submitting work. On POSIX the sender
writes the frame length and body together when possible. A submitted query
is never automatically replayed, even if the reply is lost.
A cache hit still requires scheduling both processes,
so there is no fixed latency bound under CPU contention. To diagnose sharing,
add `--trace-engine`: each successful connection reports the engine PID on
stderr, never on the protocol stream.

`read_file_bytes` reads a window of the original input using a 0x-prefixed
`file_offset` and a `size` of up to 4096 bytes. Use `next_file_offset` to
continue until `eof`. `read_bytes` takes a mapped virtual address.
`inspect_binary` exposes the loader's structured `headers` and paged `sections`,
`segments`, `exports` and `relocations` views. The `file_off` and `file_sz`
fields in section records describe the on-disk range.

`inspect_binary_overview` combines image metadata, section samples, the
currently known function count and a sample of functions and imports.
In a native file session the overview samples the current inventory, even
when a peer requests discovery. Its count and rows come from the same read.
The overview metadata and `project_metadata` include `function_inventory`.
`initial` means the loader inventory, `discovered` means discovery succeeded
and `failed` records a discovery error. Use `list_functions` to run discovery
before filtering or sorting by address, name, size or category.

`list_xrefs` defaults to `source="direct"` and can prepare the owner's CFG.
For outgoing references at an exact native function entry, a complete
fall-through instruction with no references can be answered without that
preparation when the SDK's function reference scan agrees. Read-only file
engines remember only that negative instruction evidence for the entry in
the current inventory. Each request still reads embedded data and current
virtual references and applies its own pagination. An undecoded instruction,
an interior address or positive instruction evidence follows the usual path.
For an exact instruction or data address, `source="index"` reads the current
reference index in either direction without preparing a new CFG. A label
resolves to the exact address without first recovering its owner. The first
read may build the index for the image. A string's printable start can find
an incoming embedded relocation but does not add a second outgoing edge.
Results include references already recovered by earlier views. An empty
indexed page does not rule out computed targets or references that require
further analysis. Indexed replies identify their source and the scope of
virtual references.

`read_disassembly` can filter its instruction window by mnemonic and operand
text, keeping the window's continuation address.

`read_cfg_summary` returns counts without the full graph. Use
`read_function_type` for the signature and ABI parameter locations,
`read_stack_frame` for available stack slots, `read_source_variables` for
source variable associations and `read_unwind_frame` for unwind metadata.
`list_local_types` searches type names. `read_local_type` returns a type's
layout and, with an address, the mapped bytes of each available record member.
Bit fields include their backing bytes and bit geometry.

Other tools: `project_metadata`, `list_functions`, `read_disassembly`,
`read_decompilation`, `read_bytes`, `list_xrefs`, `list_strings`, `read_cfg`,
`list_imports`, `find_string_references` (instructions and data slots referring
to matching strings), `find_call_paths` (call
paths between functions or imports through waypoints, shortest first, as a
path finder shows them), `list_call_tree` (what a function calls, or what
calls it, to a depth), `list_call_arguments` (each reference to a function,
with the C line it maps to in the decompiled caller and, for a call, its
arguments as that C spells them; `max_callers` callers, 8 unless asked
otherwise, are decompiled), `trace_register` (at one instruction of a
function, where the value a register reads comes from, what reads the value it
leaves, its one static value, or the registers the instruction reads and
writes), `list_classes` (the C++ classes the binary's
run-time type information describes, Itanium or Microsoft, found without
symbols: each class's bases and virtual tables, every slot by its function's
name, address, or the symbol bound to it; `filter` matches the class name)
and `search` (hexadecimal bytes, where `?` stands for
any digit, so `48 8B ?? 24` and `4?` match any byte there; text; or an
instruction's immediate value, in address order: 64 matches unless `limit`
says otherwise, continued from `next_address`; a match in code names its
function, and an immediate its instruction). `list_strings` and `list_imports` take a `filter`;
`list_strings` cuts texts to `text_limit` bytes, 200 unless asked otherwise,
with an ellipsis. In reference results, `candidate_offset` identifies an aligned
field in a run of pointers to known strings or function entries. Loader-backed
pointers retain kind `offset`. These candidates are used for navigation.
String-reference rows report the use site in `address` and retain the owning\n`function_address` when available. Wherever a tool takes an `address`, a name the workbench
shows, an import's name or a label also works; it is resolved first.
`list_call_tree` takes its root in either `address` or `function`.
When available, `control_flow` in native `read_cfg`, `read_cfg_summary`
and `read_decompilation` describes LowIR graph coverage independently of
the page cursor. A partial graph can have zero dangling edges. Inspect
`first_unresolved_terminator.address` in that object for the first indirect
branch without proved targets. An absent field means coverage is unknown.

`project_metadata` and the `headers` view of `inspect_binary` say where the
host keeps the input and the debug files read with it. A client whose model is
not given the host's file system declares the experimental client capability
`{"neverd": {"nameFiles": true}}` in `initialize`. Those answers then carry
file names only, and the server says so with the same capability in its
`initialize` result. What the image itself records, such as the PDB path in
its debug directory, is unchanged.

A 32-bit ARM image may not record whether a function is ARM or Thumb code.
Reads there fail with `instruction_mode_unknown`, and the message says who can
supply the mode: the person who loaded the image, under ARM/Thumb function
modes. `project_metadata` lists the modes asserted that way as
`arm_function_modes`, since they are that person's word and not the image's.
A session of its own on such an image, not a workbench's, also offers
`assume_arm_modes`, `{"modes":[{"address":"0x1874","mode":"arm"}]}`: the
engine loads the file again, read-only, with the person's modes and the
assumed ones, and saves nothing. Each call adds to or changes the earlier
assumptions, an empty list drops them, and one that contradicts an asserted
mode is refused. The answer lists `assumed` apart from `asserted`, since the
assumptions are the agent's reading and its answer should name them.

An input the engine cannot load still starts a session: `project_metadata`
gives its name, size, SHA-256 and the engine's reason as `load_error`,
`read_file_bytes` reads it, and `inspect_binary_overview` returns just its
metadata. The catalog also lists the available tools that take their entire
input in the request (`solve_constraints`, `simplify_expression` and
`optimize_llvm_ir`). Image tools and the functions resource are omitted;
direct image queries still answer `not_loaded` with that reason. A
WebAssembly module, whose metadata says `format: WebAssembly`, also lists
`list_wasm_module` (inventory, initial slots, signatures, instructions,
calls, exceptions, direct callers and paths, argument and return flow,
and fixed-width memory accesses) and `read_wasm_source`, the C NeverD
recovers from the whole module or from one function by name or module index.
Set `infer_fields` for optional offset-based record views
([WebAssembly decompilation](../../docs/wasm.md)). Python bytecode, which the
object inspector names `python`, lists `list_python_code` (its code objects by
name and id, with how far NeverD reads each) and `read_python_code`, each code
object's reconstructed source or its instructions with what every operand
stands for and its constants ([Python recovery](../../docs/python-recovery.md)).

`read_decompilation` starts at the function's definition and reports how many
`prelude_lines` (includes, types and declarations that make the file compile)
it left out; `prelude: true` returns them too. C and LLVM-C read in a lossless
shorter spelling (`Reading.cpp`): fixed-width types as `i64`/`u32`/`uptr`, the
stack frame on one line with its members named without `stack_storage.` and each
slot `var_mN` as `sN`, one
declaration per type run, temporaries `tB_I` numbered `tN` in the order the
whole function first names them, so every page of it reads them alike, and
typed accesses into byte-array globals named by image address (`g_8A180`), each
listed with its type in the header's `legend`. The view uses the declaration
from the full source to exclude leading alignment padding on every page.
When the declaration is unavailable or the index falls outside the mapped
bytes, the view keeps the indexed expression. Use `exact: true` for the
engine's spelling. A matching x87 export, call and refresh read as one line
marked with the synchronized handle. Use `exact: true` for the original calls.

For fast pseudocode of one function, pass `"representation":"fast"`. Its
analysis uses the image's known entry boundaries and names and reads the
selected body. The same view is available from `neverd fast-decompile --func`
with a name or address. Whole-image fast decompilation can infer additional
facts from other functions.

For original instructions in a function wrapper, call `read_decompilation`
with `{"address":"0x11e90","representation":"asm"}`. The engine chooses a
naked C/C++ wrapper, Rust `naked_asm!` or a Go comment block. `asm-c` forces C.
The naked marker describes the listing, not the original ABI. Resolved names
appear in comments. The Go block uses Go syntax throughout or falls back to
native throughout. On x86, `asm-att` and `asm-c-att` request AT&T for native
instructions. These pages preserve the engine's spelling and return the requested
`representation` separately from the wrapper's `dialect`. A `partial: true`
listing does not establish full coverage even on the last page. Both fast and
assembly are read-only views; omit `source_options`. To continue, send the
same representation with `offset` set to `next_offset` and `expected_revision`
set to the first page's `revision`.

Assembly text includes a local label before each verified in-function
direct branch target. A reference and its definition can span pages. Rust
uses directional numbers with the address name in a comment. Do not infer
a local jump from an immediate, a call or an indirect operand.

The CLI equivalent of `asm` on x86 is
`neverd decompile binary --func=0x11e90 --inline-asm --asm-syntax=intel`.
Omit the syntax option for the CLI's format default, or pass
`--asm-syntax=att` for `asm-att`. Add `--language=c` for the C wrapper.

`read_disassembly` and `read_decompilation` accept `"format":"json"` for
programmatic readers. The returned text parses as one JSON object containing
the page metadata and a `text` string, including its original line breaks.
The default format keeps the JSON header and code on separate lines.

The compact C view reuses one function's temporary numbering across pages.
The project, revision, function, representation and source options must match.
Changing the page offset or limit preserves the numbering. A session without
a stable project and revision recomputes the mapping. Exact output bypasses it.

A compact C page may include `body_offset` when the generated stack frame
and uninitialized declarations extend into later pages. Pass it as `offset`
with the returned revision to view the body. It is an optional original
line coordinate. Initializers stay visible, and `next_offset` still visits
every original page.

Tool results are shaped for a model's context. They omit the worker's transport
envelope and the presentation data the workbench maps code with (line anchors,
variable and call-site tables, name spans): a page of pseudocode is about a
twentieth of the worker's response. Tables are `columns` plus `rows`; disassembly
and pseudocode are text under a one-line JSON header that carries the revision
and page continuation. All addresses are exact hexadecimal strings. Results keep
the worker's `revision`, status, page continuation and original addresses, and
no `structuredContent` copy of the text. Use `expected_revision` when continuing
a page; an analysis-triggering query can publish a newer revision.

Immediate search examines instruction operands. While `building` is true,
repeat the query, using `next_address` as `from` when present. `decoded_bytes`
and `progress_address` report indexing progress. `undecoded_ranges` identifies
coverage gaps even on the last page. Use a byte search for encoded values in data.

`resources/list` provides metadata and the first function page.
`resources/templates/list` describes parametrized function, disassembly, C/IR
and xref resources; resources return the worker's complete JSON, project ID
included.

Results larger than 512 KiB return a `resource_link` and `resource_uri` pointing
to a session-local immutable snapshot, such as `neverd://result/1`. Read it with
`resources/read` and `?offset=0&limit=32768`; the response contains text
chunks, character offsets, `next_offset`, `complete`, project ID and revision.
Concatenate those chunks to recover the tool's text, or the resource's JSON. Continuations read the
cached revision without querying the engine again. At most four snapshots and
8 MiB of encoded snapshot data are retained; eviction is explicit when read,
and callers can repeat the original query to create a new snapshot.

## Bounded analysis tools

These are explicit `tools/call` operations in both file and attached sessions.
Opening a resource does not start them. They use the worker's matching C ABI,
not a shell, a second analysis project or a model-specific adapter. The
examples below are `name` and `arguments` for a call, not a batch.

Check `tools/list` for the tools available in the serving engine. The
[SDK feature mask](../../include/neverd/sdk/NeverDCAPIEmulation.h)
(`neverd_emulation_features_v1`) distinguishes compiled guest support from
disabled stubs without running a guest. It does not guarantee a compatible
input or host backend. Older SDKs without the mask retain symbol-based
discovery. Attached clients use the workbench's advertised capabilities.

| Name | Example arguments | Reading the result |
| --- | --- | --- |
| `symbolic_explore` | `{"address":"main","max_paths":8,"include_expressions":true}` | Native LowIR paths and predicates. Check `complete`, `liftComplete`, `exact` and `unmodelledOps`. |
| `concolic_execute` | `{"address":"main","register_seeds":[{"offset":56,"bytes":4,"value":"0x7"}]}` | Offsets are bytes in the target's register file (here x64 EDI), not register ordinals. Values are hex strings. Check trace and replay status; results are never exhaustive. |
| `emulate_process` | `{"profile":"linux-elf64-v1","backend":"unicorn","instruction_limit":1000}` | [Guest process](../../docs/process-emulation.md) stop, output and nullable exit status. Optional guest `arguments` includes argv[0]. Android takes `android.entry_symbol` and optional hex `android.arguments` instead. |
| `emulate_driver_init` | `{"instruction_limit":1000}` | [x64 WDM initialization](../../docs/driver-emulation.md) only. A returned stop need not mean successful initialization. No scenario, unload or host driver loading. |
| `simplify_expression` | `{"expression":"(x ^ y) + 2*(x & y)","width":32,"deep":true}` | Rewrite outcome, expression, costs and evidence. |
| `solve_constraints` | `{"expression":"x * 3 == 7","width":8,"models":2}` | Independent fixed-width predicates. Only `sat` returns a model. `models` lists up to 16 distinct ones, and `exhausted: true` proves there are no others (here the one model x = 0xad is unique). `unknown` carries a `reason` and means undecided, not `unsat`. |
| `optimize_llvm_ir` | `{"ir":"define i32 @id(i32 %x) { %v = add i32 %x, 0\nret i32 %v }"}` | Optimize a supplied or edited textual LLVM module transactionally. Read `stop`, `changed` and `outputIR`; nothing is executed or installed into the project. |

The expression tools use [NeverD infix syntax](../../include/neverd/symbolic/SymParse.h)
with a 32-bit default leaf width, unsigned comparisons and explicit widths
such as `x#8`. For constraints, combine predicates with `&&`; a nonzero word
is true. An assignment identifies a variable by name **and width**. The
[solver API](../../include/neverd/sdk/NeverDCAPISymbolic.h) is
`neverd_solve_constraints_json_v2(expression, width, options)`. One request's
budgets cover all its models and end a search within seconds: a 20-equation
byte system decides within them, and a search that exhausts them answers
`unknown`.

To edit a native function on a copy, first call `read_decompilation` with
`{"address":"main","representation":"llvm","prelude":true,"exact":true,"format":"json"}`.
Join the pages' `text` fields at one revision, including the declarations
and metadata. Send the edited module as `ir` to `optimize_llvm_ir` and
use `expected_revision` to reject a stale source revision. The
optimizer verifies the module and NeverD contracts; a partial view is not
a complete module. Rereading the function still shows the original.

To change a source view, pass `source_options` to `read_decompilation`:

```json
{"address":"main","representation":"llvmc","source_options":{"symbolic":true,"llvm_optimization":"custom","llvm_passes":["instcombine","dce"]}}
```

`symbolic` is a per-request source option. Only LLVM-C accepts
`llvm_control_flow` and `llvm_optimization` (`basic`, `O0`–`O3` or `custom`).
Custom selects a subset of the built-in passes in engine order: `instcombine`,
`early-cse`, `simplifycfg`, `dce`. Repeat options on subsequent pages.
No arbitrary pass code, persistent LowIR/MedIR edits or binary rewriting is
exposed.

The two emulators reopen the original file, **not** in-memory edits. Keep
it unchanged while open. They accept no path, host environment, file mapping
or plugin. A `linux-elf64-v1` guest takes optional `stdin` text or
`stdin_hex` bytes, starts in `/` with a fixed `uname` identity, and opens no
host file except, for a dynamically linked program, its interpreter and the
libraries it needs. Its realtime clock reads 2026-01-01 00:00:00 UTC, or the
optional `unix_time` seconds, beside fixed monotonic, boot and CPU times; they
stand still while it computes, and its sleeps advance them without waiting. The worker reads those under the Linux library root:
`NEVERD_LINUX_LIBRARY_ROOT` when it is set in the worker's environment,
otherwise `/` on a Linux host of the program's architecture. It supplies an
x86-64 or AArch64 file only when it is an ELF file of the program's
architecture directly inside one of the
[library directories](../neverd-worker/LinuxLibraryDirectories.def), so an
interpreter or library path elsewhere is refused unread. The interpreter, the
libraries and standard input share the engine's 16 MiB Linux file budget,
which is checked before a file is read. Build with
`NEVERD_ENABLE_CPU_EMULATION=ON` for guest processes;
`NEVERD_ENABLE_DRIVER_EMULATION=ON` includes both. A disabled engine reports
an explicit error. An instruction limit, guest fault, or incomplete analysis
is a report, not evidence of success. See `tools/list` for the bounded
parameters; no tool offers an exhaustive mode.

## Attach to the GUI

Explicitly enable **Share current session** in the GUI, then use the displayed
private credential file:

```sh
/absolute/path/to/neverd-mcp --attach /private/session/credentials.json
```

The broker is enabled only by the user. It uses an OS-user-scoped local socket
or Windows named pipe plus a random session token, routes queries to the GUI's
existing worker, and closes connections when sharing is disabled or the GUI
exits. It does not reopen the project or fall back to a new worker. Credentials
are temporary, owner-only files and are removed when sharing ends. Keep that
file private. Opening another project or replacing the worker session revokes
sharing; enable it again explicitly for the new session. Every project tool
answers through the workbench's worker as through a server's own: the broker
passes the reads those tools make and refuses anything else, edits included.
GUI attachment additionally exposes `current_selection`,
`navigate_gui`, `highlight_gui` and `neverd://gui/selection`. Navigation is an
explicit tool call; resources never change selection. Highlighting selects the
address in the current workbench, while navigation also updates function views.

## GUI MCP client

The GUI's MCP panel accepts a manually chosen local stdio executable and argument
array, or a Streamable HTTP URL. Connections initialize only when requested;
tool calls require explicit user action and their results are displayed as data.
The history keeps at most 50 calls, preserving active calls for cancellation.
Arguments and result previews are limited to 4096 characters each and indicate
truncation. Inspecting history displays the saved record without repeating the
call. Cancelling sends a protocol notification, closes an HTTP response stream
if present, and ignores late responses; remote synchronous work may continue.
There are no sampling, model, shell, browser, or autonomous workflow capabilities.

HTTP accepts HTTPS with normal certificate verification; HTTP is allowed only
on loopback. A manually provisioned bearer token and an optional additional CA
certificate file are supported. The token is held in memory and is not saved.
Automatic OAuth discovery/registration/login is not implemented; configure a
server accepting your pre-provisioned token. Credentials are never forwarded
through redirects. Responses may be JSON or SSE. Session IDs and negotiated
protocol headers are sent on subsequent requests, expired sessions initialize
again, and resumable SSE responses retry at most three times. The client never
automatically repeats a tool call after session expiry. Unsolicited resource
subscriptions and legacy HTTP+SSE transports are not implemented.

## Budgets and cancellation

File engines ask the SDK to retain at most 64 MiB per analysis cache
(callee bodies, machine bodies and call graph). Rendered documents and
encoded pages share 128 MiB without an edit archive for evicted views.
At file open, Linux cgroup v2 can reduce those ceilings. The tightest visible
remaining allowance under `memory.max` or `memory.high` across the group
and its parents is shared with other processes. One eighth of that allowance
is divided into five parts, one for each analysis cache and two for views.
The minimum per part is the SDK minimum of 1 MiB. Missing or unlimited
counters leave the ordinary ceilings in place. These retention budgets do
not cap live analysis allocations, total RSS or workbench attachments.
The engine library must provide `neverd_session_set_analysis_cache_limit`.

Analysis workers can retain their own allocator pages. To reduce the working
set on a many-core machine, set `NEVERD_THREADS` before starting a file host.
The first client starts the shared host. Use `--no-share` for a private host
with an independent choice. MCP inherits the SDK's default parallelism.

- MCP input: 1 MiB per newline-delimited message; workbench frames: 8 MiB.
- Server queue: 16 messages, answered in order by one executor; GUI client: 32
  requests.
- Inline tool/resource output: 512 KiB. Larger results become bounded cached
  resources; over 8 MiB returns an explicit budget error. Pages are at most 512 entries,
  bytes at most 4096, and CFG size remains bounded by the worker.
- Attached request timeout: 120 seconds. GUI broker: at most four authenticated
  clients, 16 pending requests per client and 32 total.
- Cancellation suppresses queued/cancelled MCP results. An already running
  synchronous analysis can continue until completion; the server does not claim
  to stop engine computation. A timed-out workbench request ends the
  attachment.

These are transport/result budgets, not guarantees about LLVM analysis memory.
The GUI client's server capabilities list currently shows its first page and
marks a further server cursor as partial. Tool results are never interpreted as
instructions or automatically fed to a model.

## Verification

For standalone builds, set `NEVERD_ENGINE_LIBRARY` to the matching shared SDK
and keep `NEVERD_WORKER_REAL_ENGINE_TESTS=ON`. If `solve_constraints` is
missing, check the library the process actually loads, not just the headers.
The v1 export alone cannot serve the v2 model and budget options. Reconfigure
the build with the correct library and relink the MCP and worker targets.

```sh
python3 scripts/build.py build --target neverd-mcp-tests neverd-mcp-process-tests neverd-worker
ctest --test-dir build -L '^mcp$' --output-on-failure
cmake -S tools/neverd-gui/mcp/tests -B build-mcp-tests -DCMAKE_PREFIX_PATH=/path/to/Qt
cmake --build build-mcp-tests
ctest --test-dir build-mcp-tests --output-on-failure
```

`NeverDMCP` checks the protocol, tools and result shapes against a recording
backend, the reading view, and attachment to a stand-in workbench (credential
privacy, handshake, idle events, load progress, fatal messages and timeouts).
With a real engine it also checks on-demand discovery against the symbolic
ELF entry fixture. CMake passes the absolute fixture path to the test target,
so it works outside the checkout even when the compiler shortens `__FILE__`.
`NeverDMCPProcess` (POSIX) launches the executable on the test's own binary with the
real engine and reads it as a client does. `NeverDMCPSharedFile` checks
22 independent streams, identical concurrent reads, file replacement,
idle retirement and reconnection. With Python and a real engine,
`NeverDMCPAnalysisQueries` runs the same queries through MCP and the Harness
worker, including a v2 solver request without a loadable image and the
edited LLVM round trip. Only in-tree builds infer guest support from CMake.
With driver emulation, Unicorn
and the fixture toolchain, `NeverDMCPDriverInit` also checks the WDM guest
on both providers. The Qt tests exercise version
negotiation, initialization ordering, exact addresses,
scope and argument validation, resource paging, result errors/budgets,
fragmented worker frames, GUI credentials and same-session routing, subprocess
stdio, request cancellation/history limits, malformed or oversized servers,
cached snapshot paging/eviction, and HTTP session/auth headers with fragmented
and resumed SSE. Build the Qt tests
inside the checkout on macOS; Qt's generated relative MOC includes can be wrong
when the build directory goes through the `/tmp` symlink.

Protocol references: [MCP transports](https://modelcontextprotocol.io/specification/2025-11-25/basic/transports),
[MCP lifecycle](https://modelcontextprotocol.io/specification/2025-11-25/basic/lifecycle).

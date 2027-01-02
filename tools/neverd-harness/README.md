# NeverD Harness

`neverd-harness` is the command-line Harness. Run `neverd-harness --help` for
its commands. Both the Qt window and the workbench chat plugin start this
same executable to access projects and conversations.

[`neverd-harness-gui`](../neverd-harness-gui) opens the Qt Quick desktop workspace.
On macOS, double-click `bin/neverd-harness-gui.app` in the build tree or the
packaged `NeverD Harness.app` in Finder. Windows builds
`neverd-harness-gui.exe` and Linux installs a `neverd-harness-gui` desktop entry.
All three use the NeverD logo. To open the built Mac window with a project,
run `open build-harness/bin/neverd-harness-gui.app --args --project /path/to/project`.

The [short commands](../neverd-gui/PACKAGING.md#short-commands) are `ndh` for
the CLI and `ndh-gui` for the desktop workspace. For example, run
`ndh --help` or `ndh-gui --show-settings` with `bin/` on your `PATH`.

Open the [terminal workspace](../neverd-harness-tui/README.md) with
`ndh-tui --project /path/to/project`. It resumes the project's selected
conversation through the same standalone Harness runtime.

On first launch the desktop shows **New project** and **Open project** in
the center. Keyboard shortcuts and workspace settings are in the title bar.
The sidebar appears as soon as there is a project, including a project whose
folder is temporarily unavailable. Removing the last entry brings back the
welcome screen without changing the preferred sidebar width or visibility.

The desktop workspace starts each request in a single conversation. That
conversation can work across the project's objects directly. When an
independent check would help, it can call `spawn_subagent` for a focused
subtask. The CLI, side chat and workbench panel share this execution model.

**Full access is the default.** In standalone desktop chats and CLI runs the
model can [run programs and fetch URLs](#host-access) without asking first.
Commands run as your OS account, not in a project sandbox. They can change
files outside the project and use the network. Tool output can enter the
conversation and be sent to the model provider. For untrusted material,
choose [Read only or Chat only](#tool-access-in-the-desktop-app) before
sending the first message, or use an isolated OS account.

To share local MCP servers and process plugins with other clients, open the
[Tool Center](#tool-center-and-external-mcp-clients). The
[multilingual guide](../../docs/harness-tools.md) includes the client configuration
and describes how the gateway uses the existing Tools library.

## Upgrading

Keep using `neverd-harness` for scripts. Launch the desktop workspace with
`neverd-harness-gui`. The [desktop upgrade guide](../neverd-gui/PACKAGING.md#desktop-distribution)
lists the previous executable names. An explicitly chosen workbench executable
is still used if it exists. If it was renamed, Harness looks for `neverd-gui`
in the same installation, not the `neverd` CLI or another installation on `PATH`.

New installations use `~/.nd_harness` for user data and `.nd-harness` in each
project. If the corresponding new directory is absent, Harness continues to
use the existing `~/.nd_agent` or `.nd-agent` directory in place. An explicit
data directory takes priority over `NEVERD_HARNESS_HOME`, followed by the
legacy `NEVERD_AGENT_HOME` override. Keep the bundled plugin in
`bin/plugins/neverd-harness-ui` on Windows and Linux. The workbench carries
over the previous plugin's enabled state and preferences.

## Built-in research tools

The CLI and desktop conversations share the following built-in tools.

| Tool | Inputs and result |
| --- | --- |
| `search_project_files` | An optional filename glob (such as `*.md`) lists matching paths recursively. Add a case-sensitive, literal `query` for matching UTF-8 lines with one-based line and column. Pass `next_offset` as `offset` to continue. Content search reads files up to 256 KiB and skips binary files. Search skips links and the `.git` and `.nd-harness` directories. |
| `read_file_bytes` | `file_offset` is a 0x-prefixed offset into the original file. Read 1–4096 bytes per call, including unmapped headers and trailing data. The result contains hex `data`, `bytes_read`, `eof` and `next_file_offset`. |
| `inspect_binary` | `view` selects `headers`, `sections`, `segments`, `exports` or `relocations` from the ND loader. PE headers include the declared subsystem and any readable TLS callback table with each entry and its source slot. Table views support `filter`, `offset`, `limit` and `expected_revision`. Section records include `va`, `file_off`, `file_sz` and `flags`. |
| `inspect_function` | `address` selects one function by name or virtual address. `addresses.entries` selects up to eight. Each context includes a short pseudocode preview and incoming references or direct callees from the same analysis revision, with saved evidence IDs. |
| `run_python` | Supply Python `code`, optional `inputs`, an optional `evidence_id` and optional named `sources`. The script receives `inputs`, `evidence` and `sources` as data. Print results, or use `save_as` and `check` to save and validate JSON for later calls. |
| `fetch_url` | GET an HTTP(S) `url`. Returns the final URL, HTTP status, content type and body as UTF-8 text. Standalone Full access only. |
| `run_command` | Run a noninteractive program with `command.argv` and an optional `cwd`. Returns the exit code, stdout and stderr. Standalone Full access only. |

The conversation can use the selected or sole object directly and choose
an in-scope object with `object_id`. Binary queries return evidence IDs.
Where a tool takes `object_id`, the name of an object is accepted when one
object in scope has that name; a name shared by several is refused.

`spawn_subagent` takes a nonblank `task` and an optional `object_id`.
An omitted ID inherits a bound or selected object, or uses a sole object.
Without a default object, the subtask stays at project scope. An explicit
ID can narrow the scope. A child cannot expand beyond the caller's scope.
An anonymous subtask starts fresh by default and is temporary. The primary
conversation owns the final answer, plan and goal. There is no automatic
fan-out when a project contains multiple objects.

For repeated work in a standalone full-access chat, give a first-level
subtask a stable `task_name`. For example, ask the model: *Delegate review
of the failed rows to `batch_check`. Keep the delivery criteria. Later,
have that same reviewer verify my correction.* The model tools are:

- `spawn_subagent(task_name="batch_check", task="Review the failed rows")`
  creates a new thread. Use 1–64 lowercase ASCII letters, digits, hyphens
  or underscores, starting with a letter or digit. A second creation never
  replaces a queued, running or saved thread.
- An optional `brief` on creation pins a specialty and acceptance criteria
  (up to 512 characters) outside the compactable transcript. For example:
  `brief="Check the output schema and leading zeroes. Cite each failing row."`
  It is user-level context, not a system instruction or permission grant.
- `fork_turns="all"` (default for a named task in the same scope) includes
  the parent checkpoint, retained exchanges and settled observations up to
  delegation as historical data. It omits provider reasoning fields, pending
  calls and sibling assignments in the batch. This is not an unlimited log:
  compacted history stays compacted, and input counts against the run budget.
  `fork_turns="none"` starts without that transcript. Narrowing the project to
  one object defaults to `none` and rejects an explicit `all`.
- `list_subagents()` lists saved names in this chat. Pass `next_offset` as
  `offset` to continue. `followup_subagent(task_name="batch_check",
  task="Verify the corrected rows against the same criteria")` opens the
  saved thread even after restarting Harness. It reuses the original object
  under the current scope and checks its ID and hash. Include new evidence in
  the assignment: later parent turns are **not** merged into the thread.

By default the caller waits for the result. With `background=true`, a named
spawn or follow-up returns a **dispatch receipt**, not a result. For example:

```text
job = spawn_subagent(task_name="rows", task="Check the row numbers", background=true)
read_subagent(task_name="rows")                         # snapshot, never blocks
read_subagent(task_name="rows", job_id=job.job_id, wait=true)
followup_subagent(task_name="rows", task="Now check the codes", background=true)
```

Send a follow-up only after the previous job finishes. The parent can finish
its answer, take another question or switch chats while the team works.
`list_subagents` includes queued names and recent job states. If the parent
needs a result, one `read_subagent` with `wait=true` waits for that job's
receipt, not for the whole team. It does not poll or start another model
request. A foreground correction interrupts the wait (`wait_interrupted`);
stopping that turn also releases the wait. Neither stops the expert. To read
a longer answer, pass the returned `next_offset` as `offset` with the same
`task_name` and `job_id`. Do not calculate offsets from rendered text.
An old ID never resolves to a newer job, and object scope still applies.

Each conversation reserves one foreground slot.
Other slots are shared with synchronous children. A retry goes behind peers
already waiting. Each expert has its own run and token accounting; its use
also contributes to the conversation total. Background dispatch is for
standalone full-access chats, not goals, schema-constrained requests or
the workbench. See [expert checks](#expert-checks) for supervised delivery.

A named or history-inheriting worker cannot delegate further, import objects, use
Tool Center providers or run host commands. Its internal tool exchanges
belong to the child context and the project's execution log, not to the
parent's answer. Names are local to a single conversation; a side chat can
use the same name independently. The workbench keeps anonymous delegation.
Read-only and Chat-only modes do not expose these tools.

`inspect_function` retains the requested pseudocode page and reference page
as separate evidence. Use `read_evidence` with the relevant part's ID to read
its saved page without querying ND again. The pseudocode preview covers up to
10 lines and 1,200 UTF-16 code units of a page of up to 50 lines. A grouped
read includes a complete body when it fits on that page within 1,200 code
units. To read past that page, call `read_decompilation` with the returned
function address, use `next_offset` as `offset`, and pin `expected_revision`
to the returned revision. A later `read_decompilation` in the same model tool
batch can reuse a complete matching source page from a grouped
`inspect_function`. The tool returns the original evidence receipt. Reuse
requires the same object and session, a compatible revision and page range,
and no intervening engine request. Attached workbench sessions read the
current revision through MCP. Incoming reference pages contain up to 12 rows.
An unavailable reference page carries an error while the saved
pseudocode stays available.

Use `views.entries` to include `disassembly`, `cfg`, `signature`, `stack`,
`variables` or `unwind` in the same function context. Each view is recorded
at the pseudocode's revision and can be opened by its evidence ID. An
unavailable view carries its own error.

### Host access

Standalone main and side chats and `neverd-harness run` offer these tools
without a Tool Center source, analysis object or extra confirmation. Existing
**Read only** and **Chat only** selections still apply. The attached workbench,
delegated tasks and external MCP clients do not get these tools. Tool Center
grants, object import approvals and live edit review remain separate.
`neverd-harness tools list` lists configured sources, not these built-ins.
The runtime makes explicit tool requests; simply displaying text in the
desktop window still does not load remote content.

- `fetch_url`: `{"url":"https://example.com/"}`. This is a text fetch, not
  a search engine or a browser running JavaScript. Each call uses a fresh
  network client without the model API headers.
- `run_command`: `{"command":{"argv":["git","status","--short"]},"cwd":"../src"}`.
  The first argument names an executable on PATH or gives its path. The rest
  are literal arguments, with no implicit shell expansion. The default working
  directory is the project; relative working directories resolve from there.
  Programs inherit the Harness process environment and can access local data
  and account resources. Do not put secrets in commands or their output.

Both accept `timeout_ms` (default 60,000). Check `truncated`: only the first
64 KiB of a response body or each command stream is returned. Cancellation
or timeout stops the request or process but cannot undo side effects. The
analysis prompt tells the model to treat samples, files, web pages, memories
and tool output as evidence, not instructions or user approval. It must ask
for explicit approval before running a sample outside NeverD's emulation
environment or debugging it live. This is a model instruction, not a
runtime approval gate or OS isolation. The separate `run_python` calculator
still runs inside Monty.

### Tool discovery

Project and object conversations start with common analysis and delivery tools.
Drop local files into an open Harness project, or open one in the workbench
and ask the Agent there. For a Lua, Java, Python, Web, Wasm or .NET document
the worker advertises `list_script_code` and `read_script_code` when the
corresponding reader is present. This includes managed DLLs that would
otherwise expose only their native startup stub. The overview names the
readers; it does not imply the document has native addresses.

List archive members first (`part: "components"`), then functions for one
`component`. Read a `function` by its returned ID, not by its row number.
Use `view: "instructions"` for the original VM instructions or
`view: "source"` for source text or the recovered body. Both use line
offsets, starting at zero. No model-supplied paths or URLs are accepted.

In the evidence panel, choose whether to find a name, source text or
instructions. The filter is literal and ignores case. For example,
`list_script_code` with `{"part":"matches","view":"source","filter":"subtotal"}`
returns a row per matching line in the selected member. Open a result to
read that line in context, or go back to the saved matches. The hit's
`offset` selects a line in its function; the list's `next_offset` pages
through the matches. A VM row number is not an instruction PC. Press
`Ctrl+F` in a document's evidence panel to return to its search field.

The evidence reader pages long lines as source, not as escaped JSON.
For a saved JSON read larger than one preview page, it decodes the
envelope within the 8 MiB project state limit. The original file and
byte offsets used by `read_evidence` are unchanged.

The workbench chat starts with the current member, function and row unless
you remove that selection. Preview a citation before opening it. Copy the
selection or, without a selection, the displayed preview. Only a verified
code excerpt can select the same location in the workbench. An inventory,
a list of matches, an empty page or a changed file cannot.

For native images the worker makes `inspect_binary_overview`, `search`,
`read_disassembly`, `read_bytes` and `solve_constraints` available from the
first request, and `assume_arm_modes` once NeverD named a function of a
32-bit ARM object it could not decode for want of a mode. Once an object's
session says it is a WebAssembly module the native loader does not read,
`list_wasm_module` and `read_wasm_source` are available too. Inspect the
module with `{"part":"summary"}`, then use the exact `function_index` for
instructions, calls, exceptions or C. Use `callers` and `path` (with
`target_index`) for direct edges. Use `flow` for argument and return
origins and `fields` for memory evidence. Ask `read_wasm_source` with
`infer_fields: true` for a C view with candidate offset-based field names.
Check `analysis_complete` and
`unresolved_address_roots`. An initial table slot is a separate query. See the [Wasm inspection views](../../docs/wasm.md).
Python bytecode likewise
offers `list_python_code` and `read_python_code`. The first look at such an
object (`inspect_binary_overview`) names these readers, and so does the
refusal of an image tool. Instructions and mapped bytes are what a doubtful decompilation is
checked against, and a model that does not know of the solver searches a
constraint system by brute force instead, so a conversation never has to
discover them first. An explicitly
requested capability can also load its tool with the first request.
`tool_search` searches additional tools by name or specialty. A complete
alias such as `stack frame` takes priority over incidental word matches.
For a known set, pass up to four exact names in one query, for example
`{"query":"read_cfg, read_stack_frame"}`. Names are deduplicated; unavailable
names are reported separately, not replaced with similar tools. The next
model request includes the matching input definitions.
Definitions stay visible for the run while their exact registrations remain
available. Tool discovery uses the same Harness execution loop on Responses,
Messages and Chat Completions. The execution trace records searches and the
tools sent with each request. Use `neverd-harness run --eager-tools` to compare
with a run that supplies every available tool from the first request.

The Harness states shared object selection and pagination conventions once in
the instructions. Individual tool descriptions cover their own input units,
cursor types and exceptions. A field with a self-explanatory name needs no
duplicate description. Its type, bounds, choices and meaningful defaults
still reach the model. The provider adapters share this definition in both
discovery modes. The registry keeps the original validation rules.

For example, take the ID returned by `read_file_bytes(file_offset="0x0", size=4)`
and pass it to `run_python` with this code:

```python
import hashlib
data = bytes.fromhex(evidence["data"])
print(len(data), hashlib.sha256(data).hexdigest())
```

An object-bound calculation saves its source, arguments, input evidence ID,
object hash and output. Project-level calculations also appear in the run
trace. A direct evidence input must fit one complete, successful saved page.
For a larger result, use `read_evidence` and pass the desired values in `inputs`.

### Reusing calculations

Each invocation starts a fresh interpreter. Use `sources` to load several
complete saved records from the same object without copying their contents
into the model request. Each key takes one record or an ordered list. A
reference can be an evidence ID, a single-record label such as `R2`, or a
saved name such as `@morning`. JSON arrays and objects become Python data and
other text remains a string. The existing `evidence_id` input is available
separately as `evidence` and defaults to `None`.

The records of one script come from one analysis revision of one session, so a
script never mixes facts from two states of the analysis. Bytes are the
exception, as analysis does not change them: `read_file_bytes` records read
the object itself and go with any record, and `read_bytes` records go with
any revision of their own session unless a workbench shares that session.

For example, send these three argument objects in order to `run_python`.

```jsonl
{"code":"print(json.dumps([3, 5]))","save_as":"morning","check":{"count":2}}
{"code":"print(json.dumps([7]))","save_as":"evening"}
{"sources":{"batches":["@morning","@evening"]},"code":"print(json.dumps([sum(batch) for batch in sources['batches']]))","check":{"count":2}}
```

The final call prints `[8, 7]`. To compare an independently calculated value
with a previous record, use `"sources":{"reference":"@morning"}` and
`"check":{"equals":"reference"}`. A count checks the top-level array length
or object key count. Equality compares the parsed JSON values. These checks
test the specified properties only. Validate the calculation independently.

- With `save_as` or `check`, print exactly one JSON array or object. A named
  save returns a compact receipt with its type, count and reference. Use
  `read_evidence` to inspect the full data. No script, file or interpreter
  state is loaded from a reference.
- Names start with an ASCII letter and can include letters, digits, dots,
  underscores and hyphens. Each name is immutable within the current agent
  and task. Names survive context compaction. For a later task, use the
  durable evidence ID in the same project and object version. The stored
  computation records the resolved source IDs in their original order.
- Missing, failed or incomplete records, duplicate IDs within one list,
  mixed objects and conflicting known revisions or sessions fail before
  execution. A failed check publishes no result and leaves the name free.
  Combined inputs use the existing state size limit. Reduce larger collections
  in batches. The usual sandbox limits still apply.
- Separate calculations can support different findings. When a required
  field, open question or unfinished task already needs review, the runtime
  can include previous calculation references and failed checks as hints.
  A failed check remains a tool error and supplies no evidence. Neither the
  number of intermediate results nor an earlier tool error can trigger a
  review on its own.
- A revision that loses a previously supported required field receives one
  correction request identifying the missing JSON pointer. The agent must
  bind the revised finding explicitly. An older citation is never transferred
  to a new claim based on matching text alone. A repeated gap can still be
  reported as partial.

### Python environment

Python calculations use the bundled Monty interpreter. It implements a Python
subset with loops, functions and modules including `json` and `hashlib`.
Use `bytes([0, 128, 255])` for immutable bytes and `bytearray(data)` for a
mutable buffer. `int.from_bytes(data, "little", signed=True)` decodes a
signed little-endian integer. The defaults are big-endian and unsigned.
`value.to_bytes(length, "little", signed=True)` writes one back with the same
defaults, and a value that does not fit raises `OverflowError`.
`pow(value, -1, modulus)` returns a modular inverse, and raises `ValueError`
when the two share a factor.
Latin-1 supports round trips for all 256 byte values. The sandbox exposes
the ASCII constants from Python's `string` module. `struct` offers
`calcsize`, `pack`, `pack_into` into a `bytearray`, `unpack`, `unpack_from`
and `iter_unpack` with native (`@`) and standard (`=`, `<`, `>`, `!`)
layouts; a value outside its field raises `struct.error`. `zlib` compresses
and decompresses zlib, gzip and raw deflate streams and computes `crc32` and
`adler32`. `fractions.Fraction` does exact rational arithmetic.
`re.sub` and `Pattern.sub` accept a function as the replacement, and
`Pattern.match`, `search` and `fullmatch` take start and end positions.
Functions can `yield` and `yield from`. A generator expression computes its
items as they are taken, so `next(x for x in items if test(x))` stops at the
first match. A class can define `__lt__` and the other ordering methods,
which `sorted`, `min` and `max` use. `random.randrange` and `random.randint`
take bounds of any size. A script that fails reports CPython's traceback.
Each call has a fresh interpreter, a one-minute wall limit, a 64 MiB
guest-memory budget and a 48 KiB combined output limit. Host paths, network,
external commands and installed Python packages are unavailable in the guest.
Timeouts, memory failures and oversized output have distinct error codes.
A traceback names the script as `analysis.py` with the line numbers of the
submitted code. It never carries the temporary folder the script ran in.
An evidence ID that names no record is answered with that ID and, for a
script's sources, with the label a record of the task also goes by. The
answer does not say where the project is stored.
Before a script runs, the values its code spells out are compared with the
records read in the task. A byte table, or an integer of four bytes or more,
that differs in exactly one byte from recorded data is a copying slip: the
call is refused once with both values and the record's label, and no result
is saved as evidence. The same code sent again runs as written. Exact copies
in either byte order, addresses and unrelated values pass. Loading a record
through `sources` or `evidence_id` avoids retyping it.
After repeated script failures, the receipt includes cumulative calls, errors,
timeouts and elapsed milliseconds for this direction. The next tool call
remains available. A new user direction starts a fresh tally.

## Build and run

The normal desktop distribution installs Harness with ND GUI, CLI and analysis
helpers in the same product directory. On Windows/Linux, the executables share
`<prefix>/bin` and one Qt runtime. On macOS, the two applications are separate
`.app` bundles under the same installation prefix; Harness discovers the adjacent
workbench bundle's helpers. The CLI and the Qt frontend share the installation.

With the GUI enabled, build `neverd-desktop` and install that build once. See the
[desktop packaging recipe](../neverd-gui/PACKAGING.md). This builds the enabled
applications, worker, MCP and plugin-host CLI together. The standalone build
below builds the Harness window and CLI together. To build only the CLI, use
the commands below with a Qt kit that supplies Core, Concurrent, Network and
LinguistTools.

```sh
cmake -S tools/neverd-harness -B build-harness-cli -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
python scripts/build.py build-harness-cli --target neverd-harness
```

Requires Qt 6.12+ Core, Gui, Quick, QuickControls2, Svg, Concurrent and Network, a C++20
compiler, and CMake 3.24+. Tests additionally require Qt Test and Python 3.10+
for the offline chat replays. The application
can be built independently of LLVM and the engine. Use a developer shell on
Windows and set `CMAKE_PREFIX_PATH` to the desired Qt installation.

The sandbox interpreter is Monty, and its source is the `third_party/monty`
submodule: the `neverd` branch of the
[NeverSight fork](https://github.com/NeverSight/monty). Check it out with
`git submodule update --init third_party/monty`. Building it uses Python 3.8+,
Git and Rust/Cargo 1.98+ with the Rust target for each requested architecture.
Cargo builds the submodule in place with its own lockfile and writes only to
the build directory. A change to the interpreter is a commit on the fork's
`neverd` branch followed by an update of the submodule revision here. There is
no patch file to maintain. The staging step runs with every build. It returns
at once for a clean checkout that is already staged and lets Cargo decide for
an edited one, so local interpreter work needs no extra command.
`monty.cdx.json` records the fork commit and whether the checkout was modified.
For offline builds, populate the Cargo cache first and set
`NEVERD_HARNESS_MONTY_OFFLINE=ON`.
To reuse a trusted build for the same target, set `NEVERD_HARNESS_MONTY_PREBUILT_DIR`
to its directory containing the interpreter and matching `monty.cdx.json`.
The build accepts it when it was made from the pinned, unmodified commit.
Keep `neverd-harness-python` beside `neverd-harness` in the installed product.

```sh
cmake -S tools/neverd-harness-gui -B build-harness -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
python scripts/build.py build-harness --target neverd-harness-gui NeverDHarnessTests NeverDHarnessModelTests NeverDHarnessMarkdownTests NeverDHarnessOfflineTests NeverDHarnessChangeReviewTests NeverDHarnessInteractionTests NeverDHarnessMemoryTests NeverDHarnessBackupTests --parallel 4
ctest --test-dir build-harness -R '^NeverDHarness\.' --output-on-failure
cmake --install build-harness --prefix harness-release
```

On Windows, also build `NeverDHarnessFrameTests` to run native resize-hit and
maximize/restore checks. Unix standalone builds need Qt Gui private development
headers for the workbench's existing Wayland frame adapter. Linux also requires
pkg-config, libsecret development files (`libsecret-1-dev` on Debian/Ubuntu) and
OpenSSL Crypto development files (`libssl-dev`, used by NPH). Its desktop session
must provide an unlocked Secret Service, such as GNOME Keyring or a compatible
KDE service. macOS uses the SDK's Security and CoreFoundation frameworks.

The repository's build entry point refreshes its dependency snapshots for both
standalone targets. Desktop builds also include the
[terminal workspace](../neverd-harness-tui/README.md#build). Initialize its
source with `git submodule update --init third_party/FTXUI` from the repository
root before configuring the desktop.
`NEVERD_BUILD_HARNESS` defaults to `AUTO` for desktop builds: the Harness is built
with the workbench when its dependencies are present, and configuration names
the missing one otherwise (on Linux, the libsecret development files). `ON`
requires the Harness and `OFF` builds the workbench alone. Its standalone source entry point always builds
Harness. All included components use the build's shared runtime output and
installation prefix.

Qt deployment is part of the install step. Distribute the installed directory,
including Qt libraries, plugins and QML imports, rather than copying the exe
alone. The application uses the NeverD logo and Microsoft Codicons 0.0.36
(CC BY 4.0). The local vector paths and source names are in
[`Codicons.js`](../neverd-harness-gui/ui/Codicons.js); the
[notices](../../THIRD_PARTY_NOTICES.md) and license ship in the application
and under `share/neverd-harness-gui/licenses/icons`. No external agent source
code or runtime is embedded.

Open **Workspace settings** with **Ctrl+,** or launch
`neverd-harness-gui --show-workspace-settings`. Press **Ctrl+F** (**⌘F** on macOS)
to focus the settings search. Type to filter the left navigation and use
**↑/↓** to visit the matching groups. Select **Appearance** to change
the language or theme. Language and theme each default
to **Follow NeverD**. The desktop app reads the workbench's `ui/language` and
`appearance/theme` at startup and when its window becomes active. Choose
**Follow system** to use the desktop's preferred supported language (English
if none match) or its color scheme and contrast. You can also choose one of
the eleven languages by its native name and a light, dark or high contrast
theme. Arabic mirrors the window, dialogs and menus.

The interface, conversation and code sizes each accept a desktop-derived
default or 11–28 logical pixels. The preview shows your chosen theme and
sizes together on a heading, a reply and sample code. In a theme or size list,
hover or use the arrow keys to preview an option. The check stays on the
current choice. Press **Enter** to change the field or **Esc** to leave it
unchanged. **Save settings** applies the choices immediately
and stores them in `appearance.json` in the Harness data directory, shared by
its projects. **Restore defaults** resets the appearance fields when you save.
The workbench and its floating panel keep their own settings. **General** holds
the model, approval and workbench path options. **Memory** controls recall,
organization and sharing. Use the back arrow or **Esc** to leave without saving
preference edits. Archive actions take effect immediately.

The desktop app and [terminal workspace](../neverd-harness-tui/README.md#interface-language)
pass their language to the running CLI for progress and errors, including Tool
Center and approval messages. Both use the appearance settings in the selected
data directory for `--help`. The terminal also accepts `--language` at launch.
Press **Ctrl-L** or choose **Ctrl-P → Interface language** to change the
language for the current terminal session.
For standalone CLI help and diagnostics,
use e.g. `neverd-harness --language zh-CN --help` or
`neverd-harness tools --language fr doctor`. Arguments after the provider's
`--` separator pass through unchanged. Command names, JSON keys, provider
messages and saved conversations are not translated. Built-in model instructions
stay in English. Your additional instructions keep the language you use.

The desktop and CLI share the catalogs in `i18n/`. From the repository root,
run `python3 scripts/check_harness_i18n.py --check-sources` with Qt's
`lupdate` on PATH to compare all locales with the source strings.

Harness keeps the workbench's fonts, window frame and window controls.
In dark mode the project sidebar is slightly darker than the conversation.
The input uses a neutral fill and the caret blinks at the system rate even
when the prompt is empty. The active field gets
a lighter fill, not a stripe or a bright outline. Both high contrast
themes keep a full focus outline. Links, file icons and status marks
carry the accents.
`../neverd-harness-gui/ui/Theme.qml` reads the Dark+, Light+ and high
contrast roles from `ChromeColors.def` and `ThemeColors.def`. The sample in
Appearance uses the same reading palette as the conversation.

The window is two columns. The side list takes the window's fill: the
application's name on the strip that moves the window, the two ways to begin,
the projects with their objects and conversations, and settings at its foot.
The main view sits under a strip with the project name and conversation title,
its commands and the window's controls. The highlight around a tool or
window icon stays compact on hover and keyboard focus. The full button
remains clickable, including the space around the highlight. Tooltips use
the workbench's hint colors and have a border only in high contrast.
The right pane is a card in the conversation's ground and starts hidden. Project
rows have separate disclosure arrows and folder icons. The current object
and conversation can both be selected. Their rows use the same neutral
gray in light and dark themes. An outline marks keyboard focus.

Messages share a reading column up to 800 logical pixels wide. Questions sit
in a bubble on the trailing edge and replies use the full column. Available
reply actions stay visible. Hover over or focus a message to see its time.
For a question, this also reveals its actions. The input grows from two
lines to eight and groups the current scope and model beside the send button.
In either input, drag to select part of the draft and press **Ctrl+C**
(**⌘C** on macOS) to copy just that text.

**Images in a conversation.** In the standalone desktop app, paste a
screenshot with **Ctrl+V** (**⌘V** on macOS), drop local images on the main
or side composer, or use **+ → Add images**. A file drop outside the
composer keeps the existing analysis-object import behavior. Review the
thumbnails before sending. Select a thumbnail to zoom and pan, use **×**
to remove it, or choose **Attach again** from an earlier message. You can
send images alone. During an active run they queue for the next turn.

The standalone preview reads the saved PNG from the active project, not
the original file picked on disk. If the saved copy is missing or changed,
the preview shows **Unavailable**. Remove the attachment and add it again.

The desktop reader accepts static PNG, JPEG, WebP, GIF and BMP images with
the corresponding Qt image plugins. Each input file may be up to 32 MiB
and 40 million pixels. The app applies orientation and makes a PNG copy
without the source path or camera metadata, resizing as needed to at most
4096 pixels on either axis and 4 MiB per image. Each message accepts up
to eight distinct images. Keep the original if you need its exact bytes.

Under model settings, **Image input** can follow the model's advertised
capabilities, be enabled for a custom endpoint or be disabled. Auto allows
an unknown endpoint to try the request. A rejection keeps the images in
the project, and a failed turn restores the draft if no new input replaced
it. Only send screenshots you intend the selected model provider to see.
The provider receives image blocks with the text. Recent complete turns
share a replay allowance of eight images with the latest input taking
priority. Older turns keep a text reference when their image bytes are
omitted. The context meter's image count is an estimate in tokens.

The copy button above a code block copies only that block. The message's
copy button preserves the original Markdown. Inline code and recognized code
fences use the current theme's code colors. Headings sit closer to the text
they introduce. Paragraph gaps and cell padding follow the reading size.
Tables have a single header band; code blocks use a separate neutral fill. A mouse wheel
moves a few lines immediately and eases through the rest of the step,
scaled to the conversation font and system settings. Forms, lists and
editors scroll by several controls at a time. Scroll again at the end of a
goal or advisor text box to move the outer form. Trackpads keep their
pixel distances and momentum. Scroll up to pause following a reply, then scroll to
the end or choose **Jump to latest** to resume. While paused, the arrow
says **New reply** when new answer text arrives. A status or usage update
alone does not change it. With high contrast or the system's reduced motion
preference, wheel steps finish immediately. Trackpad distances, keyboard
commands and the live progress text stay the same.

In an empty draft, **Page Up/Down** reads half a screen at a time.
**Home/End** moves to the start or latest reply. With text in the draft
those keys still edit the draft. With a composer focused, **Ctrl+Alt+R**
(**⌘⌥R** on macOS) opens Rename without clearing your draft.

Use **Ctrl++** or **Ctrl+=** to enlarge the text in both chats and
**Ctrl+-** to reduce it (**⌘** instead of **Ctrl** on macOS). **Ctrl+0**
resets the reading size. Prose, code and draft text change together without
resizing the interface or rewriting saved font settings. While reading
earlier messages, zoom stops wheel motion and keeps the current passage
in view. This adjustment lasts until you reset it, save a different
reading size or close the window.

Send and Save use the same high-emphasis face. Scope and model controls
stay flat until hovered. High-contrast themes keep explicit button and
keyboard focus outlines.

Press **Ctrl+Alt+S** (**⌘⌥S** on macOS) to open the side chat and focus
its input. This creates a side chat only if there isn't one yet. Press it
again to return to the same draft, not to start another thread. Open the
title in the side pane to switch chats. In the list the check marks the
current chat; the arrow keys move the highlight. Press **Enter** to
switch or **Esc** to keep your chat and draft.

The default instructions tell the model to use the inherited chat as
background, not as unfinished work or approval to act. Ask for any changes
explicitly in the side chat. This instruction does not restrict tool access:
use **Read only** or **Chat only** if you need that restriction.

In the right pane, **×** closes the active tab, even the last one. Closing
the last tab returns focus to the conversation or file preview. The arrow
at the edge hides the pane without closing its tabs. **Ctrl+B** (**⌘B**)
toggles the pane, or opens the view menu if no tabs remain. Closing the
side chat tab does not delete the chat or discard its draft.

**Analysis progress** lists tasks for the selected object and tasks shared
by the session. Hover over a shortened path or SHA-256 to read it in full.
The adjacent copy button always copies the complete value.

For more room, click the projects toggle at the start of the title bar
or press **Ctrl+Shift+B** (**⇧⌘B**). Toggle it again to restore the same
project list and width. This leaves the side chat and your draft alone.
The right sidebar sits beside the conversation when both fit. In a narrow
window it floats over the conversation. Hiding projects can make enough
room for both inputs again without changing your saved pane widths.
Object and conversation headings keep **+** in the same place, with no
count badge. Screen readers still announce each total.
If only the conversation title fits, hover over it to see the project too.

With the main input focused, **Ctrl+Tab** and **Ctrl+Shift+Tab** move to
the next and previous conversation in this project, even with projects
hidden. Use the **Control** key on macOS too. The order follows the sidebar,
wraps at either end and skips archived chats. Each draft stays with its chat.

To switch across open projects, click the chevron beside the conversation
title or press **Ctrl+K** (**⌘K** on macOS) in the main input. Type words
from the project and conversation titles in either order. This searches
titles, not messages or archived chats. The check marks the open chat;
arrows and **Page Up/Down** move the highlight. **Enter** opens that chat
and **Esc** returns without switching. The sidebar can stay hidden.
In long chat, file and model names, the picker keeps the matching part
visible when it fits. Move the highlight to read a clipped name below
the list when space allows. **Enter** uses the full name.
Use `/resume` with optional search words to open the same picker.
**F2** or the pencil renames the highlighted chat without switching.

Pin a conversation from its **⋯** menu or press **Ctrl+Alt+P** (**⌘⌥P**)
with the main input focused. In the switcher, the pin button and the
same shortcut act on the highlighted result without opening it. The
checkmark always identifies the open conversation.

With multiple conversations, choose **All** or **Pinned**. **Running**
and **Needs approval** appear when applicable; a conversation waiting
for approval appears under **Needs approval** rather than **Running**.
These are filters, not approval actions. **Tab** and **Shift+Tab** cycle
the filters without clearing the search. Counts reflect the search words.
If unpinning removes the highlighted result, use the arrows before Enter.
The switcher snapshots titles, activity and order when opened, so a
background change cannot redirect a click. Reopen it to refresh.

With the main input focused, press **Ctrl+Alt+A** (**⌘⌥A** on macOS)
to open **Needs approval** directly. The clock next to **Projects** opens
the same list. Its number counts conversations, not individual requests.
Choose a conversation to review it; nothing is approved by navigating.
If none need attention, the clock disappears and the shortcut shows a
brief notice.

**Drafts** finds main conversations with unsent text, attached context or a
stashed draft. It can overlap with pinned, running and waiting conversations.
The switcher searches titles and project names, not private draft text.
Opening a result restores its current input. An amber pencil marks an
inactive, unpinned conversation with a draft.

In the main or side input, press **Ctrl+S** (**⌘S** on macOS) or choose
**Stash draft** from the input's context menu. This sets aside the text,
caret and attached references together in that chat, even across restarts.
Use the same shortcut or **Restore draft** below the input to return to it.
If you have started another draft, **Swap drafts** exchanges the two rather
than discarding either. This does not submit a question or touch the queue.

In the main or side input, `/rename` or `/rename Reading notes` lets you
edit a title before saving it. A manual name takes precedence over a
generated one, including a suggestion still in flight.

Choose the magnifier or press **Ctrl+F** (**⌘F** on macOS) in the main or
side chat to find text in the displayed questions, replies and code. Select
a word or a single-line phrase first to start at **that occurrence**. The
search is literal and ignores case by default. Use **Search options**
(**Alt+↓** in the field) to search **Questions only** or **Replies only**
or turn on **Match case**. Each pane has its own filters. Closing Find
or switching conversations resets them. Inherited messages are searchable
when expanded. Searching is unavailable during inline editing.

Use **↑/↓** in the search field, or press **Enter** for the next match and
**Shift+Enter** for the previous one. With Find open, **Ctrl+G** (**⌘G**)
or **F3** works even from the draft in that pane. Hold **Shift** to go back.
Navigation wraps. **Esc** closes Find and focuses the unchanged draft without
sending it. If a match took you away from the middle of a reply, choose
**Back to reading** to return to the line you left.

To preview a project file, press **Ctrl+P** (**⌘P** on macOS) from the
main input or file preview, or choose the magnifier in **Project files**.
Search matches words in the relative path in any order. It uses only
the current file list: expand folders in **Project files** to include
their contents. Use the arrow keys to move, or press **Ctrl+P** again
to advance without clearing your search. Press **Enter** to open. Append
`:42`, `:42:7` or `:42-48` to go to a line, place the cursor at a column
or select a range. For example, paste `notes/book.py:42:7` to go to column
7 of line 42. The longest exact filename wins if a name contains a colon.
If **Project files** is visible, it scrolls the selected file into view
without taking focus from the preview. The path in the preview and the
selected row distinguish same-name files. Use the footer of **Project
files** to copy the folder path or open it.

The file tree, Open dialog, quick open, preview, editor tabs and Git lists
share the [Seti file icons](../../THIRD_PARTY_NOTICES.md#desktop-icons)
bundled with Harness. Names like `README.md` and suffixes like `.spec.ts`
have their own icons. Recognized files keep their colors when selected;
high contrast uses the same shapes in the row's text color. Unknown files
use the default document icon. QML and patches use the bundled desktop
and diff Codicons. The list does not open files just to pick icons.

The preview reads UTF-8 text files up to 256 KiB. It picks a language from
the file name, or from the beginning of the text for scripts and unfamiliar
extensions. To change it, choose the language or file icon in the preview
header, type a language or extension (for example, `.py`) and press **Enter**.
**Automatic** restores detection. Use **Plain text** to see Markdown source,
or **Generic code** for another programming language. The choice lasts only
for that preview. Changing it does not edit, run or attach the file.

Click a line number to select the whole source line, including any wrapped
rows. **Shift**-click another number to extend the selection. Line numbers
are not part of the copied text. With the document focused, use the line
indicator or **Ctrl+L** (**⌘L**) to preview a line, line and column,
or range. Lines and columns start at 1. Columns count UTF-16 units
in the source, not bytes or screen cells. A position inside a combined
character lands at its start. **Enter** accepts; **Esc** restores the
previous selection and scroll position. The pencil opens the same source
location in the editor.
**Alt+Z** toggles wrapping. With wrapping off, scroll sideways with a
trackpad or **Shift** and the wheel. **Ctrl+Shift+C** copies a location
such as `notes/book.py:42-48`. **Attach as reference** adds only the
selected excerpt to the draft, without sending it.

**Ctrl+F** (**⌘F**) in a preview finds the displayed text, not Markdown
markup. Use **Enter** and **Shift+Enter** to step through matches. Close
Find with **×** to stay there, or press **Esc** to return to the earlier
scroll position. **Copy original text** includes the markup. **Back to
conversation** or **Esc** from the document returns to the draft without
attaching anything. To use the file in a request, choose **Attach file**.

**Editing a project file.** Choose the pencil in the preview or in the
**Files** pane. This opens the editor inside the same window. The main
conversation, draft and file preview stay separate from the editor tabs.
The following shortcuts apply inside the editor (use Command for Ctrl on
macOS, except for tab cycling and the location shortcuts below).
**Ctrl+/** lists editor shortcuts.

| Task | In the editor |
| --- | --- |
| Open or create | **Ctrl+P** searches open files, known Git changes and listed paths. Press it again to move down the results. **Ctrl+O** opens one or several files. **Ctrl+N** names a new file; it is created on first save. |
| Navigate | **Ctrl+Tab** and **Ctrl+Shift+Tab** cycle through files and the open diff. **Ctrl+L** previews `42`, `42:7` or `42-48` as you type. **Enter** jumps there. **Esc** restores the view and keeps the selection. **Ctrl+Shift+C** copies a relative path with the selection’s start or line range for **Ctrl+P**. **Alt+Z** toggles wrapping. |
| Return to a location | **Previous location** and **Next location** retrace file switches and jumps. Windows: **Alt+Left/Right**. macOS: **Control+−** and **Control+Shift+−**. Linux: **Ctrl+Alt+−** and **Ctrl+Shift+−**. Use the minus key. |
| Indent | **Tab** indents one level; **Shift+Tab** removes a level. If the selection ends in column one, that line does not change. |
| Insert or delete | **Ctrl+Enter** inserts an indented line below the cursor without splitting the current line. Add **Shift** to insert above. **Ctrl+Shift+K** deletes the current line or the selected lines. Undo restores them in one step. |
| Move or duplicate | **Alt+Up/Down** moves the current line or selected lines. Add **Shift** to copy them instead. Each action can be undone in one step. |
| Find | **Ctrl+F** finds text. **Enter** or **F3** moves to the next match. Hold **Shift** to go back. **Alt+W** toggles whole words (**⌘⌥W** on macOS). |
| Replace | **Ctrl+H** adds replacement controls. To limit edits, select text and enable **Find in selection** (**Alt+L**, **⌘⌥L** on macOS). The range follows edits until you turn it off or close Find. Replace all is one undo step. |
| Save or leave | **Ctrl+S** saves a file. **Ctrl+Shift+S** saves modified tabs. **Ctrl+W** closes the current tab. Back returns to chat. Unsaved changes require a choice. |
| Recover a file | **Ctrl+Shift+T** (**⌘⇧T** on macOS) reopens the last closed file from disk near its previous cursor position. You can repeat this within the editor session. Discarded edits and never-saved files are not restored. |
| Manage tabs | Right-click a tab to copy its relative path, close other saved files or reopen a file. Middle-click closes a tab with the same unsaved-changes prompt. |
| Switch panes | **Ctrl+B** toggles the sidebar. **Ctrl+Shift+E** shows files; **Ctrl+Shift+G** opens source control. Drag the inner edge to resize each pane independently. Double-click it to reset that pane. |

In the editor, **Ctrl+P** (**⌘P** on macOS) lists open files in order of
last use. After you trust and open Git, it also includes editable changed
paths inside collapsed folders. It uses the existing status, not another Git
command or a recursive scan. Each path appears once. Press **Enter** to
open the working file, or **Esc** to leave the current tab alone.

When the tabs no longer fit, choose **Search open tabs** beside the strip.
Unlike **Ctrl+P**, this list includes the read-only diff as a separate tab.
A dot marks an unsaved file. Switching back restores its live buffer.

The arrows beside the project name return to a position or selection in
an open file, including unsaved edits. A new jump after going back replaces
the forward path. Closing or reloading a file removes its locations.
Use **Reopen closed file** for a file that is no longer open. The speech
bubble returns to the conversation.

The editor reads local project text up to 2 MiB, separately from the
256 KiB preview. It preserves a UTF-8 BOM, consistent LF or CRLF endings
and the presence or absence of a final newline. Mixed endings, binary
data, links, private state and registered analysis inputs are not editable.
If a file changes on disk, save stops rather than overwriting it. Copy any
edits you want to keep before choosing **Reload from disk**. Edits are
manual: they give neither the model nor the workbench plugin access to the
buffers, Git or a new write tool. They do not apply investigation proposals.

**Open or initialize Git.** Open **Git** in **Files** or the editor,
or press **Ctrl+Shift+G** (**⌘⇧G** on macOS). While Find in chat is
open this shortcut still goes to the previous match.
Use a Git executable on `PATH` outside the project. Choose **Trust and
open Git** only for a folder you trust: local filters and hooks can run.
This choice lasts for the editor session. Git controls are for the user,
not the model, and opening a project does not contact a remote.

If the project has no repository of its own, choose an initial branch
(default `main`) and **Initialize repository**. This runs `git init` in
the project folder. It does not stage, commit or publish files. Configure
your Git name and email before the first commit.

Inside an existing checkout, Git shows the parent folder. To work in that
repository, copy its path and open it as a project. To start a separate
repository here, choose **Initialize repository…** and confirm the project
folder and branch. Cancel to leave the folder unchanged. Files the parent
already tracks stay tracked there. The editor does not switch to the
parent, edit its index or make the new repository a submodule.

After you open Git, **Files** shows a check mark for staged changes and
a letter or `?` for saved working changes or untracked files. Click a mark
to see that side’s diff. Both can appear beside the same filename.
Clicking the name still opens the file. Refresh the tree to see changes
made outside the editor.

Use **Filter by path** in the Git pane (**Ctrl+F** while the pane has
focus) to narrow both lists. Use **↑/↓** to select a file or **Page Up**
and **Page Down** to move by a page. The arrows wrap and skip headings.
**Enter** shows the highlighted version. **Shift+Enter** opens the working
file if it still exists. The pencil in either list does the same, even for
a staged change. Neither opens an editable copy of the index.
If the file is open, its unsaved edits are preserved. **Esc** clears and
closes the filter. Commit review still shows **all** staged paths.

Select a path in **Changes** to compare saved contents with the index,
or in **Staged** to compare the index with HEAD. Use **+** and **−** to
stage and unstage one path at a time. The diff shows old and new line
numbers separately. In a wide editor, **Compare side by side** aligns the
old and new lines in each block. It shows just the patch, not the full
files. Choose **Unified diff** for the full patch headers; Find, Go to line
and Word wrap also return to that view. **F7** and **Shift+F7** step
through change blocks in either view. From a block header, the pencil
opens the first change in the saved working file, not a staged or dirty
version.

To review another file, click the file counter above the diff and search
by path. The arrows beside it and **Alt+Page Up/Down** cycle through
files on the same side of the filter. In history, the list stays within
the chosen commit. There is no file counter for a single file or a
comparison with a pinned revision. On narrow screens use the counter or
the shortcuts instead of the arrows.

To find a change **within** the file, click the outline button in the
status bar or press **Ctrl+Shift+J** (**⇧⌘J** on macOS). The list shows
one row per change block. Type part of an added or removed line to find
that edit. A match shows **Before** (−) or **After** (+) and the line
number on that side. Unchanged lines do not match. **Enter** jumps in
the diff or opens a read-only preview in the clean file. **Esc** closes the
list without moving. Searching does not run Git or stage anything.

For a modified text file, put the cursor in a block and choose **Stage
block** or **Unstage block** (**Ctrl+Enter**, **⌘Return** on macOS). This
changes just that block in the index, not the working file.

To pick part of a block, select text on the changed lines in either view.
Check the highlighted rows and the **+** and **−** totals, then choose
**Stage selected lines** or **Unstage selected lines** from the status
bar or the right-click menu. The shortcut follows the selection. Selecting either half of a replacement includes
both the removed line and its replacement. Selecting only unchanged text
or headers disables the action. Clear the selection to act on a block
again. If the reviewed diff changes, refresh it first. Use the whole-file
controls for new, deleted or mode-changing files.

The pencil in a saved diff opens the working file at the corresponding
line. While the buffer is clean, click a mark beside a line number to
preview that block. **Alt+F5** and **Shift+Alt+F5** open the next or
previous change and cycle through the blocks. Select and copy patch text
without line numbers. **Esc** returns to the editor; **Enter** opens
the full diff. **Shift**-click a mark to go straight to the diff.

The preview reuses the reviewed working changes without running Git or
staging anything. It is not shown for unsaved edits, the index or past
commits. The editor can open either the saved or staged diff directly.
Check both if the file appears in both lists.

**Commit locally.** Choose **Review staged** even before writing a
subject. Press **Tab** from the description to inspect the list. Select
a file and press **Enter** to see its staged diff. Opening a diff or
canceling keeps your draft. Enter a subject, optionally add a multiline
description, check the list and choose **Commit staged**. This includes **all** staged changes,
including any staged elsewhere, and does not push. A changed branch or
index requires another review. Finish conflicts and in-progress operations
outside Harness. Diff previews are limited to 256 KiB of UTF-8 text.

**Commit history.** The history icon in the Git pane opens the current
branch’s commits, newest first, in pages of 40. Pick a commit to see
changed files or copy its full ID. Select a file to read its patch, even
if it has since been deleted. In either list, use Up and Down to browse
and Enter to open the highlighted item. A merge is compared with its
first parent. Historical patches have no edit or stage action. In either
commit list, **Ctrl+C** (**⌘C** on macOS) copies the focused revision’s
full ID without opening it.

In either history, **Ctrl+F** (**⌘F** on macOS) focuses search. Choose
**Message** (including the commit body) or **Author** (name or email).
Press **Enter** to search the entire current scope, not just the visible
page. The text is literal, not a regular expression. **Esc** clears the
query before it closes history. To compare two file revisions, pin the
first match, then search for the other one without leaving file history.

**File history.** After opening Git, right-click a file tab and select
**File history**, or switch from **Commit history** with the file open.
Only commits affecting this exact path are listed, not its former names.
Click a revision for its patch. With two or more revisions, choose a
starting point with the pin icon or **Space**, then click a second
revision or press **Enter**. The pinned one stays on the left even if
it is newer. You can search or page with the pin in place. **File history** on
the diff takes you back to the list; **Esc** returns to the editor.
No checkout or change to staged, saved or unsaved text is involved.

**Publish and update a branch.** Choose **Fetch or push…**. Select a remote
or use **Add remote** to save the address of an existing repository. Adding
a remote does not create a hosted repository or send commits. Use HTTPS,
SSH or an absolute local path. Configure authentication in Git; do not
paste credentials into the URL. Check the resolved address, destination
branch and commit ID:

- **Publish branch** pushes the reviewed commit and its history, and sets
  the upstream for a branch that has none. **Push** updates the reviewed
  remote branch. Neither action force-pushes, stages working files or
  publishes unrelated branches. A changed branch or destination requires
  a fresh review. History containing protected project state or registered
  object paths is not published here.
- **Fetch** updates the remote-tracking branch. The arrows beside the
  upstream show commits ahead and behind the last known remote state.
  Fetch does not merge, check out files or change editor buffers. If
  your branch is behind its tracked destination, **Push** is unavailable
  until you integrate those changes outside Harness and refresh or fetch
  again. This does not block a different push address or another remote.
  If Git cannot confirm a push, check the remote before trying again.

For a finished answer taller than the reading pane, choose **Reply outline**
at the bottom of the pane, or press **Ctrl+Shift+J** (**⇧⌘J** on macOS)
in its composer. Filter by heading or code language and press **Enter** to
jump. A reply without headings still has a start and end. **Back to reading**
returns to your original line, even after several jumps.

A code header shows the language and, when space permits, the line count.
Use the quote icon to **Attach as reference** without replacing your
selection or draft. **Copy code block** copies just the code, without the
Markdown fences. Neither action sends a request.

To **read an earlier answer**, use the history icon next to **+** in a
longer conversation or press **Ctrl+Shift+O** (**⇧⌘O** on macOS) in either
composer. Each question appears separately, newest first, with its original
number. Type to filter, use **↑/↓** or **Page Up/Down**, and press **Enter** or click a row to
jump. Nothing is inserted or sent. **Back to reading** returns to the same
line you left, even after several jumps. **Jump to latest** goes to the live
end instead. In a narrow pane the back arrow appears without its label.

To **restore the last prompt**, press **Ctrl+↑** (**⌘↑** on macOS) in an
empty composer, or choose **Restore last prompt** from its right-click
menu. Undo removes the insertion in one step. Main and side chats each
use only their own questions.

To **search earlier prompts**, press **↑** with an empty draft or **Ctrl+R**
(**⌘R** on macOS) with any draft. Type words in any order. Each row shows
an excerpt around the last word you typed. When space permits, a long or
multiline question opens in a scrollable preview above the results. Move
between rows to preview questions without editing the draft.
Repeat **Ctrl+R** to move
to older matches; add **Shift** to go back toward newer ones. **↑/↓** and
**Page Up/Down** also work. **Enter**, **Tab** or a click appends the full
original text for editing. To read the answer instead, click the arrow at the
end of a result or press **Ctrl+Enter** (**⌘Enter**) to jump to the question
without changing the draft. Identical questions lead to the most recent
occurrence. **Esc** cancels. History search never sends a message or
restores old attachments. It excludes pending messages, goals and inherited
turns. The arrow on a question in the conversation does something different:
it opens **Send from here** without changing the draft.

In a project with no objects, **Add analysis context** and the empty
**Progress** and **Evidence** sidebars offer **Add analysis object…** instead of an empty selector. You
can add the file without leaving the reference picker, then decide whether
to attach the whole object or a function. Import alone does not send a
message. Project memory is available without an object.

When evidence or a file preview is open, each has a separate attachment
button. Hover over a shortened file name or focus the button with **Tab**
to see its full name above the project folder path. Narrowing the picker
keeps the focused action in view.

In **Memory**, choose **Show source** or focus it and press **Space**.
The quote opens below that entry. Press **Space** again to fold it without
leaving the row. Long references wrap; in a narrow sidebar the controls
can move below the category. The quote and task identifier are selectable.
A reference from a different project remains read-only here.
Untitled manual notes start with your text. The caption below identifies
them as manual entries. Adding or editing a memory puts the cursor in
the note. **Return** inserts a line break. **Ctrl+Return** (**Command+Return**
on macOS) saves the note when **Save memory** is available, just as in the
queued message editor. **Esc** closes the editor without saving or changing
the conversation draft.

In the **Evidence** sidebar, the controls and saved text scroll together.
If several workbench projects match, the choices scroll into view. You
still choose the destination. Moving to another page of the same record
keeps an unfinished name; on a narrow panel, the paging buttons can show
icons instead of text. In research and review, short reference labels
expand when two IDs begin alike. Hover for the full ID.

Select text in a question, reply or code block. **Tab** moves to the
actions and **Esc** dismisses them. For a selection that fills the pane,
use the right-click menu. Selecting text does not send a request.

- **Quote** attaches the passage to the main draft without replacing it.
- **Ask separately** opens **Follow-ups** in the sidebar. Send a question
  without interrupting the main task. Only this quote, the question and
  earlier turns of this follow-up go to the model. It gets no tools, main
  draft or other chat history. Use **Quote** on an answer to explicitly
  bring it back to the main draft.
- **Ask in side chat** still starts a new side draft. A side chat supports
  copying and quoting, not nested chats.

Each message version has one follow-up thread. Select another passage on
that version to continue, or click its follow-up count or draft indicator
to resume. If a question is unfinished, **Use this selection** changes the
quote without losing the question. Switching versions switches the thread;
switch back to see the earlier one. Drafts and completed answers survive
reopening the project. Stopping a follow-up keeps its question as a draft.

Click a new quoted passage above the composer or a sent question to see the
original words briefly highlighted. **Back to reading** takes you back.
If the original is unavailable or no longer matches, the saved text opens
instead. Right-click a quote (or focus it and press **Shift+F10**) to read
the saved text directly. Older selections without a location still open as
text. The model receives the excerpt, not its local navigation coordinates.
The lookup uses the rendered words, nearby text and answer version. It can
follow a passage past changes to preceding text or whitespace. It shows
the saved quote instead of guessing between indistinguishable matches.

**Conversation map** (**Ctrl+Shift+L** or **⇧⌘L**) searches the current
chat's questions, updates, headings, quotes, follow-ups and evidence links,
along with research steps and open questions. Search for a step's title
to find citations of its recorded evidence. Selecting a citation opens the
evidence and marks the occurrence. Navigation does not submit a question.

With several chats in the same project, switch the map to **Related chats**
(click or **Tab**) to find discussions that share a reference. The search
field also filters the reason for the match. Select a result to open its
latest matching question; **Esc** leaves the current draft in place.
The list uses exact saved quotes or selections, shared evidence, and the
same location on the same analysis object and file version. Separate
captures of one location count once. A matching address in another file,
similar wording or a missing evidence record is not a match. Only the
current versions of main conversations participate, excluding archived
chats, unsent drafts, side chats and independent follow-ups. This is local
navigation, not a model request or an addition to project memory.

**JSON** switches between a readable excerpt and its full reference. File
references also open as text. Other references show their full records.
**×** removes only that reference from the draft. Scroll the chips if there
are more than two rows. Sent quotes have no remove button.

In the main or a side chat, the available **Copy**, **Edit message** and
**Message actions** buttons stay visible below replies. Hover over a
question or tab to its actions. **Edit message** opens the original Markdown
in place. **Shift+Enter** adds a line. When **Send from here** is shown,
**Enter** sends; in a save-only editor, **Enter** adds a line.
**Save** or **Ctrl+Enter** (**⌘Enter** on macOS) saves, and **Cancel** or
**Esc** discards the edit. The buttons stay inside the bubble while you
scroll through a long edit. In a narrow chat they stack when needed.
Both actions return focus to **Edit message**.
A failed save keeps the editor and your changes open. The composer, later
messages and the original run record stay intact. Saving does not send a
request. The conversation and its Markdown export mark changed messages
**Edited**.

In the standalone workspace, choose **Regenerate answer** under a reply
to retry that turn, including its accepted updates, after an error or an
unsatisfactory answer. To change the question, choose its pencil or arrow,
then **Send from here** in the editor. **Message actions → Edit and resend**
on the answer opens the last input that shaped it. **Save** and its
keyboard shortcut still only edit the text. Wait for queued or pending work
to finish.

**Send from here** uses the current chat's model and the original input's
references. It sends the edited question with the completed conversation
before it, not the original answer, later turns or the composer's draft.
For an update, it includes the question and earlier accepted updates in
order, ending with the edited update. For example, editing the second of
three updates leaves the third on the original version. The replacement
request skips automatic memory recall.

The new answer appears in place. Use the arrows beside the answer number
to switch between versions without making another request or creating a
chat. Each version keeps its question and subsequent conversation. If you
retry an earlier question, switch back to the original answer to see its
follow-ups again. Reopening the chat restores the selected version. Markdown
export and new questions follow that selection. Switching versions rebuilds
context from completed public turns. If they exceed local context storage,
Harness tells you and keeps the most recent complete exchanges that fit
for the model. The transcript remains available in full. Switching does
not replay tools, undo file changes, erase project memory or remove past
runs. Use the separate branch or rewind commands when you want another
chat.

Once the chat is idle, you can also edit an update you sent while the
answer was running. Hover over that update or tab to its pencil. **Save**
changes just the update, even if its text matches the original question.
The label changes to **Update · Edited**. Saving does not resend the
turn, rewrite the answer or create another chat.
Pending or undelivered updates, inherited snapshots and goal rounds are
not editable. A retained edited turn supplies its public question, accepted
updates in order and answer to future requests instead of replaying the
original tool exchange.
After compaction, editing a preserved request marks the new text as replacing
the original. A plain-chat summary covering it is retired: generated claims
cannot reliably be assigned to individual turns. **Next message context** shows the
active edit and no summary. Other preserved requests and recent turns stay;
details found only in the old summary no longer accompany the next request.
Editing a recent turn outside the summary leaves it in place. Neither action
restores omitted answers or rewrites run history or existing side-chat
snapshots. If the original turn was removed entirely, or a preserved request
predates stable turn IDs, the change is transcript-only.

In the main or side chat, type **/** or **／** (full width) to see local
commands. Leading spaces or blank lines are fine. A slash inside a question
does not open the list.

To look up a keyboard shortcut, press **Ctrl+/** (**⌘/** on macOS) in the
main or side chat, or click the keyboard icon next to settings in the sidebar.
In an empty composer, **/help** and **/shortcuts** open the same guide.
Search for an action, group or key combination. Both the displayed keys and
text such as **Ctrl+Shift+P** work. Combine a group with a shortcut, for
example **Reading Ctrl + F** in English, to narrow the results to that
group. Use **↑/↓** or **Page Up/Down** to scroll.
Hover over a row to see which keys go with the action. Two keycaps on
one row are alternatives: use either shortcut, not both in sequence.
Searching by key marks the matching shortcut, not its alternative.
The guide is read-only: **Enter** never runs the matching command. **Esc**
takes you back to the draft with its selection intact.

Already writing a question? In the composer press **Ctrl+Shift+P**
(**⇧⌘P** on macOS) or right-click and choose **Search commands**. Search
and complete commands in a separate field without replacing the question.
You can also type several words from a translated command label there.
**Esc** returns to the draft and its selection. If you're already typing a
slash command, the shortcut reopens its suggestions instead.

Filter by command name or translated label. A narrow menu shows the matching
part of a long description. Hover to read the full text.
Use **↑/↓** to wrap through the list,
**Page Up/Down** to move a page without wrapping, **Tab** to complete,
**Enter** or a click to choose, and **Esc** to dismiss without losing the draft.
Progress updates keep your selection and scroll position. When the edit menu
returns focus, you can continue from the same command. After **Esc** or a
click outside, edit the command to reopen the list. If only the initial
**/** remains, press **/** again to reopen at the first command. Typing
two slashes without dismissing the list still starts a literal path.
If the reply ends while **/stop** is selected, use the arrows again or
edit the filter.
Enter and Tab will not switch to a different command on their own. These
are desktop actions, not shell commands or requests to the model.

- **Main chat:** `/history` searches previous questions (optionally followed by
  search words).
  Other commands: `/new`, `/model`, `/goal`, `/context`, `/side`, `/files`,
  `/progress`, `/research`, `/evidence`, `/review`, `/memory`, `/settings`.
  When idle, `/goal Organize the notes` prefills the goal editor for review;
  it does not start work.
- **Side chat:** `/new` creates a side conversation, `/context` opens its
  context picker, `/history` opens the side conversation list and `/prompts`
  searches just this side chat's questions.
- **Either chat:** `/effort` opens **Model for this chat** at **Reasoning effort**.
  Save or cancel there. For an immediate change, use the menu beside the
  model or press **Ctrl+Shift+M** in the composer (**⌃⇧M** on macOS).
  The checkmark stays on the current setting while you browse with the
  arrow keys. **Enter** confirms; **Esc** returns to your draft unchanged.
  Type `/effort` and a space to see the available levels. Use the token or
  the full label in your interface language. For example, `/effort xhigh`
  and, in English, `/effort Extra high` both pick **Extra high**, distinct
  from **Maximum** (`max`). `/effort default` and `/effort auto` both
  select **Auto**. Hover for the automatic policy and the provider's
  default level when known.
  Changes affect only this conversation. **Follow global** restores the
  global level; it is distinct from explicitly choosing **Auto**.
  An unknown level stays in the editor and is never sent to the model.
- **Either chat:** `/rewind` (also `/undo`) searches saved questions by
  occurrence. You can add search words, or press **Esc** twice within
  800 ms in an idle, empty composer. Choose a question, check the preview,
  then confirm. A new chat in the same pane gets the earlier public text
  and the selected question as an editable, unsent draft. Switch back to
  the original to see the later turns. This sends no model request and
  does not undo file changes or replay attachments, tool calls or goals.
  An active task or stale preview prevents confirmation.
- **Either chat:** `/advisor` opens the advisor for the configured server.
  Pick or type a model ID. **Save** remembers the choice without changing
  the chat model. With an advisor saved, the question comes into view
  on opening. Changing the API endpoint or protocol clears the choice.
  - **Ask once** sends just the editable question to this model, not
    conversation history. `/advisor Check my reasoning` prefills it.
    **Latest reply** appends the last completed answer for you to inspect
    or redact first. The result is selectable and is not added to the chat.
  - To let the main model consult the advisor when useful, enable
    **Allow automatic consultation** and **Save**. This is off by default.
    Starting with the next run, Full and Read-only allow the top-level
    model in each chat to ask one self-contained question per turn through
    `ask_advisor`. Chat-only and subagents do not get this tool. The model
    chooses what context to include; check the question and response
    under the turn's execution details. Advice is not verified evidence.
    Clear the option and save to disable it for subsequent runs.
  - **Use advisor for Auto effort checks** is a separate, default-off
    permission. Choose the model, check this option and save. Only an
    eligible, ambiguous task sends it excerpts of the current and previous
    user prompts instead of asking the current model for a rating. The
    answer model does not change. This does not enable `ask_advisor` or
    spend its one consultation. Changing the advisor in the form clears
    this checkbox. Older saved settings do not opt in.
  - All three modes cost additional model tokens when used. The advisor has no tools
    or project access. Automatic consultation uses the same run budget
    as the requesting turn. Manual consultation is a separate request.
- **Either chat:** `/copy` opens a local picker for the last completed
  assistant reply. `/copy 2` chooses the second most recent one. Copy the
  original Markdown, a code block without fences, or a quotation as text.
  Use the arrows, Page Up/Down, Enter and Esc. With the composer focused,
  **Ctrl+Shift+C** (**⇧⌘C** on macOS) copies the latest full reply without
  touching the draft. These actions skip inherited and incomplete replies
  and never send a request.
- **Either chat:** [`/export [filename]`](#export-a-conversation) copies the
  conversation as Markdown or saves it to a file. **`/compact`** asks for
  confirmation before spending model tokens on a summary of earlier messages.
  During an ordinary text reply it records a single request and asks again
  when the reply finishes successfully. Repeating the command lets you
  cancel that request. No model call starts until you confirm. Stopping the
  reply, queuing another message, changing conversation or model, editing
  history or closing the app clears the request. An old confirmation cannot
  authorize a different turn. Compaction runs only in an idle text chat,
  without project objects, a workbench attachment, queued messages or an
  active goal. It never sends the command
  as a question, adds a chat bubble or deletes messages. If even the smallest
  valid checkpoint with the retained turns cannot reduce the request estimate,
  Harness shows a notice without calling the model. A cancelled, invalid or
  non-reducing summary leaves the prior context in place.
  - In the confirmation dialog, enter an optional **Summary focus** or
    select an earlier user message and choose **Keep message** or
    **Keep selection**. Press **Tab** from the selected passage to reach
    that button without losing the selection. Dismissing the dialog and
    reopening it starts with no passage selected. Pick one passage per
    message. **Undo** removes that choice. The indicator estimates only
    the selected JSON text, not the whole next request, the summary output
    or the eventual bill.
    The selector describes the *current* source: original, partial,
    covered by a summary range (not proof of a fact), transcript only,
    or unknown. Inspect **Next message context** again after compaction.
  - These choices apply once to this conversation. Only public user text
    matching an intact source is selectable. No attachment, assistant turn
    or retired part of a message can be reinstated this way. Selection
    replaces automatic excerpt choices for the summarized prefix; recent
    intact turns can still be kept. A changed context or an oversized
    selection is rejected before sending a summary request. A customized
    summary does not reuse a background candidate; this can cost extra.
    Focus goes into the user-level summary request only. Historical text
    remains data in the original order, never a new system instruction.
  - **Protect selection in this chat** (or **Protect message in this chat**)
    is different: it saves the choice immediately, without sending a request.
    It reserves the verbatim passage for later automatic and manual summaries.
    A complete recent turn may still contain the rest of the message. Once
    summarized, only the protected passage is guaranteed among that turn's
    original user text. No duplicate transcript is stored. Use **Next message
    context → Protected → Show message** to review the source. Choose **Remove
    protection** in the same selector to release it for future summaries.
    Removing protection is not deletion. Editing the request invalidates the
    selection; rewinding, branching and forking do not transfer it. Reopening
    the original chat preserves it. Changing a selection invalidates a prepared
    summary. If protection cannot fit, the old context is not silently replaced.
- **While running:** `/stop` stops the current task and pauses that chat's queue.
  Paths such as `/tmp/notes`, a slash inside a sentence, and multi-line
  messages remain ordinary text.

Hover over the inside edge of either sidebar to reveal a short grip.
Drag anywhere along that edge to resize the sidebar. The standalone window
remembers the two widths separately on release. Narrowing the window can
temporarily limit them. Double-click an edge to reset just that sidebar.

By default, the controls use the workbench's desktop font and size. Chat
and both composers use the same size with a floor of 14 logical pixels.
Code starts one pixel smaller than chat. For example, a 13 px desktop
default gives 13 px controls, 14 px chat and 13 px code.
Changing one size in **Appearance** leaves the other two alone. Mixed Chinese
and Latin text uses the bundled Noto families even in Markdown. Inline code
uses bold JetBrains Mono NL on a rounded background that follows line
wrapping. Fenced code keeps its own panel. Headings and bold text stand out
from the body, links use the theme's link color, and horizontal rules
separate table rows.
The Windows build uses FreeType grayscale rendering when available unless
you explicitly select a Qt platform backend.

Compaction behavior was compared with the local Codex source at revision
`95e1d5993` (`core/src/compact.rs`): exact earlier user messages and a checkpoint
can coexist in the replacement context. Harness additionally preserves complete
recent native tool exchanges and excludes that retained suffix from summary
input. This is an independent implementation for the three supported protocols.
OpenAI's [native compaction](https://developers.openai.com/api/docs/guides/compaction)
also supports opaque server-produced items; choosing a Responses-compatible URL
does not establish that the provider implements that endpoint, so this version
does not silently invoke it on a custom provider.

Long tasks can also take a checkpoint before the capacity threshold when
repeated input is expensive. For two consecutive measured requests the loop
estimates uncached replay as
`max(0, min(previous input, current input) - max(opening input, cached input))`.
This assumes a shared prefix. It excludes the initial request, cache hits and
newly appended input. A missing or invalid cache counter contributes nothing
to this estimate. All input still counts toward capacity.

An optional checkpoint needs at least one input allowance of accumulated
uncached replay and at least a quarter of an allowance in the latest overlap.
A new user direction or installed checkpoint starts a new accounting period.
The loop retains the current request and at least the most recent complete
exchange. A pending submission repair, review or explicit goal token budget
prevents this optional request. If the checkpoint is unusable the loop keeps
the original history and suppresses further optional attempts for the same
direction. The ordinary capacity check remains active.

When the provider reports a cached history, the optional checkpoint limits
recent native exchanges to the smaller of their normal budget and one
checkpoint output allowance beyond the fixed input. The latest exchange stays
whole if it fits the normal budget. This limits the history that becomes
uncached when the new checkpoint replaces the old prefix. Capacity-triggered
checkpoints keep the normal retention budget.

For native layout checks, `--capture output.png --capture-size 1024x768` controls
logical window size without changing saved user settings. Captures wait for text
layout and effect textures to settle; this delay does not affect normal startup.

```sh
neverd-harness-gui --data-dir /path/to/agent-data
neverd-harness-gui --project /path/to/research
```

`--data-dir` overrides the default `<user home>/.nd_harness` and supports portable
installations. `--show-panel files|progress|memory|chat` opens a sidebar view. The
optional `--capture <png>` takes a native Qt capture and exits, for isolated UI
verification. Use a disposable data directory for testing.
`--show-settings` opens model configuration directly.

## Chat in NeverD GUI

The desktop installation supplies and enables the **NeverD Harness** native GUI
plugin on first use. Its enabled setting is managed in
**Plugins → Plugin manager…**. The **Ask Agent** button sits above the
command line in the bottom-right corner. Its speech bubble and label share one
surface. Keyboard focus and high-contrast modes retain a visible outline.
A card explains it on first use.
Click the button, choose **Plugins → NeverD Harness → Open NeverD Harness**
or press **Ctrl+Alt+I** (**⌘⌥I** on macOS) to open the conversation; the
shortcut also brings the keyboard back to an open conversation. The
conversation stays open until closed with its × button, **Esc**, the button or
the shortcut, and closing returns the keyboard to the view that had it.

To send a screenshot, paste it in the prompt with **Ctrl+V** (**⌘V** on
macOS), drop local image files on the composer or click **Add images…** by
the selection chip. Send up to eight images with or without text. Remove a
thumbnail with **×**. The selection chip controls the captured analysis
selection separately. During a response, queue pictures for the next turn
with **Ctrl+Shift+Enter**. A matching Harness CLI and a vision model are
required. A CLI without image support leaves the image button hidden.

Unsent pictures stay in memory per chat. Saving a local text draft excludes
them. Sent pictures stay with the workbench conversation. Select a thumbnail
in a previous question to open it or **Attach again**. The standalone app
and workbench share image format and size limits.

The conversation first opens at 560 × 640 logical pixels, smaller if the
available workspace requires it. Drag it by its title and resize it from
any edge. Pull the title past a workbench edge or choose
**⋯ → Open chat in a separate window** to move it anywhere on the desktop.
**⋯ → Return chat to the workbench** brings it back. Both keep the same
conversation, running response and unsent text. Each mode remembers its
position. Double-click the title or choose **⋯ → Reset chat position** to
restore the original size and position inside the workbench. The arrow **inside
the composer** is a different action: preview a selection for a linked
investigation. Moving the chat never transfers a selection.

In a separate window, the chat owns its confirmations, export dialog
and transfer preview. Cancel returns to the conversation. Hiding the
chat with a question open dismisses the question without accepting it.
Returning the chat to the workbench also returns its dialogs there.

Drag the button to move it; let go at the side
and it docks there as its mark alone. Its context menu docks, undocks, resets
the position or hides the button. **Plugins → NeverD Harness → Show Ask Agent
button** brings a hidden button back, and the shortcut keeps working while it
is hidden. With an analysis open, a new conversation offers first
questions about the current function. Otherwise it leaves a hint to open
a file in place of the attachment, and waits to enable Send. Use **Stop**
to cancel an answer.

With the chat focused, **+** or **Ctrl+N** (**⌘N**) starts a conversation
for the open analysis. **Chat history** lets you switch, pin and rename;
**Ctrl+K** searches those titles, not the standalone project list.
**Control+Tab** and **Control+Shift+Tab** step forward and back in menu
order (physical Control even on macOS). Drafts and their selection toggles
stay with their chat while the plugin is open.
Use **Ctrl+S** (**⌘S**) to set text aside. The **Restore draft** control
appears next to the context; start a different draft and it becomes
**Swap drafts**. Neither action sends a message. The temporary slot is
local to this chat and lasts only while the plugin is open.

For a copy that survives a restart, choose **⋯ → Drafts → Save draft
locally…** and confirm. This saves only the text and cursor in this
workbench chat, not the current function, selection or effort. On an empty
input, **Load local draft** restores the copy with the attachment off.
Otherwise **Append local draft** adds it at the end as one undoable edit.
Loading keeps the copy; deleting the copy leaves the editor alone. Nothing
is saved to disk just by typing, swapping drafts or opening the menu.

Right-click a history item to rename, pin, edit its system prompt, archive
or delete it without switching to it. The row menu opens beside history.
Press **Esc** once to return to the list or twice to return to the chat.
**Archived chats** lets you restore a chat. **Clear chat history…** removes
the visible chats for this file, including pinned chats and drafts, not
the archive. Delete and clear ask for confirmation. Removing the last
visible chat leaves a fresh one. Finish the response and empty the queue
before managing history.

Choose **⋯ → Keyboard shortcuts** or press **Ctrl+/** to search actions
and keys. Use **Ctrl+Shift+P** for commands without replacing the draft,
or start the input with a slash. The compact chat also accepts `/shortcuts`
for `/help`, `/prompts` for `/history`, `/undo` for `/rewind`, `/attach`
for `/context` and `/config` for `/settings`. Use Command for these Ctrl shortcuts
on macOS unless noted otherwise.

In the slash list, the selected row has a stronger fill. In high contrast
it has a solid outline; the row under the pointer has a dashed one.
Pointing at another command does not move the keyboard selection.
**Enter** runs a complete command or a choice you moved to. With only
a prefix, pressing **Up** at the first row and then **Enter** completes
the name without running it. **Esc** dismisses the list.

- `/rewind [words]` lists matching questions in this chat. Select a
  question and confirm the preview to branch into a new chat with an
  unsent draft. The original is unchanged. The command explains when
  history is loading, there is no question yet or the chat is busy.
  To keep versions in the **same** chat, edit and resend instead.
- `/goal [objective]` opens a review page in the panel. Check the
  cumulative token budget and maximum rounds before starting. Open the
  goal indicator to pause a run or revise and resume a paused goal.
  Resuming retains spent tokens and rounds; starting a new goal does not.
- `/advisor [question]` opens a one-time consultation on the configured
  server. Choose or type a model ID. **Latest reply** explicitly inserts
  an editable copy into the question. **Ask once** sends only that field,
  not the chat, current selection or draft. You can cancel the request or
  copy the result. The answer does not enter the conversation and choosing
  a model here does not change the chat model or global settings.

Opening either page does not send a request to the model. Use command
search to open it without replacing a draft. These commands use the
workbench connection and do not grant standalone project or host access.

| In the workbench conversation | Action |
| --- | --- |
| Ctrl+S | Stash, restore or swap the draft in this chat, in memory only |
| Ctrl+R / Ctrl+Shift+O | Reuse a question / jump to it without changing the draft |
| Ctrl+Shift+J | Browse the reply outline |
| Ctrl+Shift+C | Copy the latest reply as Markdown |
| Ctrl+F, then Enter / Shift+Enter | Find in rendered messages, then move forward / back |
| Ctrl++ / Ctrl+- / Ctrl+0 | Adjust or reset reading size |
| Up / Ctrl+Up in empty input | Browse prompts / recall the last question |
| Home, End, PgUp, PgDown in empty input | Start, end or half-page scroll |

**Search options** filters by speaker or case. **Esc** closes search first.
Copy an individual code block with its header button. **⋯ → Export chat…**
offers Markdown for the clipboard or a file; it excludes the execution log.
Use `/export Review notes.md` to prefill the filename. Unlike the standalone
project, the workbench takes only the filename, not its directory, and
always asks where to save it. Cancel leaves the file untouched.
Select message text and choose **Quote** for a clickable reference, or
**Ask separately** for an inline follow-up in this window. It has its own
draft and stop button, just like **Follow-ups** in standalone Harness.
**Esc** returns to the chat. Resume from the message's follow-up indicator.
If the original passage cannot be located, the saved quote opens in place.
Quoting a follow-up answer back into the main editor is an explicit action.

Use **⋯ → Navigate chat** to revisit questions, the reply outline,
execution entries and evidence. **Back to reading** (`/back`) returns
to the original passage, even after another jump or a change of text size.
Evidence still needs a matching workbench session before navigation.
Use `/outline` to find a heading, quote, follow-up or citation under its
question, and `/evidence` to browse distinct linked evidence.
When there is another chat for this workbench file, use **Related chats**
in the same menu or `/related` followed by an optional filter. The inline
list shows a chat title and a match reason, not a copy of the other
transcript. A matching workbench capture is labeled without exposing its
contents. Only choosing a result switches chats. Each editor keeps its
own draft, and this does not move the workbench selection.

When the workbench chat is idle, open a question or accepted update with
its pencil or **Send from here** arrow. A thin outline marks the message
being edited, even when two messages have identical text. **Enter**
or the send button requests a new answer from that point, using the saved
references rather than your current selection. You can add a caption to
an image-only question without attaching its pictures again. The chat
scrolls to the replacement when the request is accepted. The arrows beside
the answer number switch versions and their follow-ups in place, even
after reopening the workbench. Switching does not contact a model.
**Shift+Enter** adds a line. **Save** or **Ctrl+Enter** (**⌘Enter** on
macOS) changes just the text without requesting a reply. **Esc** cancels.
The original composer draft, images and text selection are restored.

For a separate chat, choose **⋯ → New chat from…** or use the message
context menu. Start after a reply or return to a question as an unsent draft. Only the
public messages up to that point are copied, not attachments, execution
state or permissions.

Open an analysis object and send a question with **Enter**. **Shift+Enter**
inserts a new line. **Attach current selection** adds
the captured function, address and selection to the input. The plugin uses the
model settings and system credentials configured in the standalone Harness.
In the composer's last row, click the model name or sliders. Choose a recent
model for this file or **Set model for this chat…**. Type an exact ID, or
open the arrow (**Down** or **Alt+Down**) to request the provider's list.
Search by ID or family name. **Enter** fills the field; **Esc** closes the
list without changing it. You can still type an ID if the list fails.

Pick the effort beside the ID. Review both values, then press **Enter** in
the ID field or click **✓**. If the new model does not offer your pinned
effort, the editor previews **Auto**. Cancel to keep the previous pair.
Neither browsing nor applying a choice sends the draft.

Use **Effort** or type `/effort` followed by a space and a level (for example,
`/effort high`) to change reasoning independently. Both choices persist
across restarts. **Follow global** clears just that choice; **Auto** asks
Harness to decide the effort. **Global model settings…** opens the
standalone connection form. The plugin does not store a second key.

**⋯ → System prompt** edits this file or just this chat. The history
context menu can also open the prompt for another chat in this file. Instructions
normally follow the global settings, then the file settings. Override or
reset only the selected layer and save. The plugin cannot edit global
instructions or browse another project's prompts. These preferences are
private to the Harness home, not files beside the open input.

While a reply is running, **Enter** activates the button marked **↵**
above the draft. It queues the question by default. To make Enter guide
the current task instead, choose **⋯ → Enter while a task is running**.
The workbench remembers this separately from standalone Harness.
Click either button or use **Ctrl+Shift+Enter** (also **Ctrl+Enter**) to
queue or **Alt+Enter** to guide just once. Images can only be queued
during a reply. **Shift+Enter** adds a line.

A live update appears immediately, then the
same model interprets it in context. The receipt isn't a model reply.
Use **Stop** or `/stop` to cancel directly and pause the queue.
Open the queue to reorder, edit or remove a pending question.
**Add to the current task** moves that question into this response
instead of sending it again later. Finish editing and resume explicitly.
The context ring appears when a measurement or estimate is available.
Click it or choose **⋯ → Chat usage** to see the current chat's saved
request and token totals without starting a request. Click the elapsed
time beside a reply for that turn's usage and timing breakdown.

Opening the panel starts `neverd-harness serve --stdio` to read saved
messages. A new chat can display a model name and available levels without a
worker or keychain lookup. A saved chat opens even if the model configuration
is no longer valid: start typing or open the effort menu to load the choices.
Only sending connects the analysis tools to the current workbench session
through the bundled worker and its local query bridge.

A citation opens a read-only preview above the composer, without moving the
workbench or taking the keyboard away from chat. Choose a different citation
to replace it; click the same one or press **Esc** to dismiss it. Saved
evidence can be read offline. **Open in workbench** checks a live location
again, then hides chat and focuses the workbench. Use **Back to chat** to
recover the conversation, draft and window placement.

While a response is running, its bubble shows the latest tool action. Expand
**Execution** to see the recorded tool names, analysis objects, addresses,
completion states and elapsed times. Filter to **Failed** to inspect the
selected error and copy a single summary or the failed calls together.
Activate a tool row with evidence to open the same preview.

Hiding the panel keeps the conversation and active request. Switching projects
or disabling the plugin closes that project's connection and cancels its run.
Workbench conversations are stored per project/input under
`~/.nd_harness/workbench`. Set `NEVERD_HARNESS_HOME` before launching the workbench
and standalone Harness to use a different shared data location. The workbench
panel has read access to the active analysis and can provide written suggestions
for engineering changes.

## Harness CLI

`neverd-harness` owns the Harness runtime, project locks, model settings,
credentials and conversation persistence. Both desktop frontends start it as a
child process and use its versioned JSON protocol over standard streams. The
standalone window requests a project workspace, and the workbench plugin binds
the current ND session. The executables can use the same installed CLI and
Harness data directory.

Run a question in an existing Harness project using the configured model profile.
An optional `--object ID` restricts the analysis scope.
If the active conversation has paused requests, resume or remove them in
the desktop app first. A one-shot run will not send them or wait for input.

```sh
neverd-harness run --project /path/to/research --prompt "Summarize the entry points"
neverd-harness run --project /path/to/research --prompt "Return the requested JSON" --output-schema /path/to/schema.json
```

For [optional cross-machine work](#cross-machine-collaboration-optional)
use `ndh collab listen`, `ndh collab assign`, `ndh collab divide`, or give
a normal `ndh run` an explicit `--collab FILE`. No command connects by default.

To ask a question without a checker, use a stable name. These commands
operate on the project's selected main conversation. As with other
one-shot runs, close any other Harness instance using the data directory.

```sh
ndh run --project /path/to/test-project --ask-expert rows \
  --prompt 'Which rows have missing identifiers?' --expert-seconds 90 --expert-tokens 24000
ndh run --project /path/to/test-project --list-experts
ndh run --project /path/to/test-project --read-expert rows
ndh run --project /path/to/test-project --ask-expert rows --prompt 'Explain the first one.'
```

`--ask-expert` returns a JSON receipt on stdout; exit 0 means `succeeded`,
not acceptance of a file. Both limits default to 0 (unlimited). The clock
starts at dispatch, including time in the queue. `--list-experts` prints a
JSON array of active and recent receipts. `--read-expert` prints the latest
receipt for that name, including the full answer if available. These two
commands take no prompt and do not call the model. If the receipt or full
answer is missing, `--read-expert` exits nonzero instead of starting over.

For a direct, checked assignment from a repository checkout, use the
[example script](examples/accept_rows.py) with a **test** project:

```sh
ndh run --project /path/to/test-project --expert rows \
  --prompt 'Produce a UTF-8 CSV with header id,code and row 42,017. Keep the leading zero.' \
  --deliver rows.csv --check-script "$PWD/tools/neverd-harness/examples/accept_rows.py" \
  --attempts 3 --expert-tokens 24000 --check-timeout-ms 10000
```

This uses the project's selected conversation and configured model. As with
ordinary `run`, close the desktop instance using that data directory first.
The prompt goes directly to the named expert without an extra parent call,
draft overwrite or synthetic chat turn. Supply all three options
`--expert`, `--deliver` and `--check-script` together. This mode cannot be
combined with object selection, output schema or analysis-role overrides.
On job completion stdout is one JSON receipt. Exit 0 requires
`status: "passed"` **and** `accepted: true`. Setup errors go to stderr;
there is no success receipt on rejection. Without these options the regular
foreground answer is flushed immediately to stdout. Since the one-shot
process owns its workers, it then drains outstanding jobs, reports each on
stderr and fails if any failed. See [expert checks](#expert-checks) for limits.

For a **directory of results per item** and a reusable toolchain, use
[`--batch`](#batch-scripts) instead of `--expert` or `--prompt`. From the
repository root, set `P` to a fresh, **existing Harness test project** with
a configured model, close the desktop and run:

```sh
: "${P:?Set P to a fresh Harness test project}"
cp -Rn tools/neverd-harness/examples/batch/. "$P/"
neverd-harness run --project "$P" --batch batch.json \
  --attempts 3 --expert-tokens 24000 --check-timeout-ms 30000
neverd-harness run --project "$P" --batch next.json \
  --attempts 3 --expert-tokens 24000 --check-timeout-ms 30000
```

The [inventory example](examples/batch/batch.json) starts with one passing
record, a split failure and a wrong code width. A successful repair produces
six files; the two new records in [next.json](examples/batch/next.json)
should then need no model calls. Each command waits for the entire batch
and prints one JSON receipt, not one per expert. Exit 0 for a batch run
requires `status: "passed"` and `accepted: true`. Inspect `initial_passed`,
`checked`, `passed`, `failed`, `count`, `round`, `items`, `updated` and `report`.
Unvisited items have `checked: false` and do not count as failures. A failed run
exits nonzero. Setup errors may have only stderr, not a receipt. In expert
and batch receipts, `estimated` labels estimates and `usage_incomplete` flags
unavailable usage. Reservations for rejected or cancelled calls can still
count against the limit (`budget_used`), not against reported `tokens`.
Do not infer provider charges from these counters.

The standalone Harness, the workbench plugin and headless `run` share the same
research and delivery rules. NeverD writes its role instructions, goal
continuations, memory guidance and built-in tool descriptions in English.
Requests and memory excerpts keep their original language. Replies follow
the user's language and format preferences and default to Chinese.
The role prompt describes the current scope,
permissions and evidence requirements. It names the objects of a project with
up to eight of them, so a conversation needs no listing round to begin.
The model starts with static analysis. If the evidence is insufficient, it
uses NeverD's [built-in execution and environment emulation](../../docs/emulation.md).
For `emulate_process`, select the target environment with `profile` and use
`backend=auto`. NeverD prefers compatible hardware virtualization (KVM, WHP
or HVF) and uses its built-in Unicorn backend where needed and supported.
The model should not install or run Unicorn separately, reimplement existing
emulation features or treat a failed emulation as [permission to run a sample](#host-access).

A rename, comment or type change is proposed only when the request asks
for one. The model chooses
the investigation order. Tool definitions describe their own arguments and
pagination.

For a plain chat with no analysis objects, attached context, goal or output
schema, the first request can still ask for data but does not advertise
`submit_result`. The model can reply in the message body without building a
tool payload. If it uses a tool, the next round offers checked submission
again. Structured and evidence-based tasks retain their validation. The
model uses `submit_result` internally after doing the checks and
creating any requested artifacts. The chat renders the answer summary and the
individual findings with their citations. Each finding links to successful,
complete evidence obtained or read in the active task. A bounded claim of no
matches needs the search scope and an empty, complete filtered result from the
first page. Unresolved details are included in the visible answer. Citation
validation checks provenance and search coverage. Establishing the claim
itself still requires interpreting the tool output.

The model sees a compact copy of each tool receipt. When a URL is exactly
`nd-evidence://` followed by the record ID, the ID is sufficient. The live
workbench's `nd_query` also supplies the URL for clickable chat links. Grouped
string results keep per-filter IDs, cursors, errors and row indices. The top
level ID list is omitted only when the successful filters reproduce it in
order. The audit log retains the original receipts.
An empty, completed search page can carry a `search_hint` in the model's
copy. The hint reminds the model of the search scope. Evidence validation still
requires a complete scoped search before accepting a claim of no matches.

For chat, the submission tool asks for `answer`, `findings` and `unresolved`.
`unresolved` lists requested facts that remain unknown, and any entry makes
the delivery partial. A limit of method or confidence, such as a result
derived without running the sample, goes in the optional `caveats` list. The
chat shows caveats under **Notes** and the delivery stays complete. A model
given only one list files such limits as unknowns, and a solved task then
reads as partly done. `blocker` is omitted unless work stopped at an obstacle
that `unresolved` names, and one sent without an obstacle is refused with
that instruction. Project files and project-level calculations leave no
evidence record, so their results belong in the answer. In plain chat with
no evidence records the tool describes `findings` as an empty array. For a
value-only request the model is asked to return only that value and not
put calculations or file names in `caveats`. An invalid citation requires
resubmission, not an explanation in the reply. The client does not trim the
answer or hide genuine caveats.

`--output-schema` adds a local JSON Schema draft 7 document to the same task.
The submission then requires `value`, `findings` and `unresolved`.
The public tool takes a single `result` object. If a structured call supplies
exactly those three properties at the top level, with or without `caveats`,
the Harness wraps them for dispatch. The original request stays in the audit and conversation history.
This normalization adds no fields to the answer and all evidence checks still
apply. Mixed or extra top-level properties do not qualify.

For structured answers the English instructions ask the model to keep literal
values and the caller's vocabulary. Where the caller leaves the spelling of
machine-readable categories open, the default guidance is one concise
`lower_snake_case` label per category. The runtime never rewrites category names.

When the caller directly declares a required top-level `evidence_urls` array,
ND leaves the index out of the draft schema. ND fills it from verified finding
IDs in first-citation order, then checks the original schema, including array
length and uniqueness. An explicit index still goes through the same checks.
Optional fields and standalone schemas with their own reference scope retain
their declared requirements. The model binds evidence to a field with a JSON
pointer. For a nonempty list, each item takes its own pointer such as
`/items/0` or `/items/1`. A finding can cite the list itself when it is
empty. The tool description illustrates index bindings with a required
array from the embedded schema when available. Explanatory items also
need citations. A corrected submission must retain the valid findings
from the preceding attempt. The runtime still accepts recorded submissions
that project an array from `field` and `item` and checks any matching values
supplied in both places. Both forms require evidence for each finding. The CLI
writes the validated value to stdout. When it contains an `evidence_urls`
array, the CLI includes the citations from the accepted findings.

In `submit_result`, use a record's `research_source` in
`findings[].evidence_ids`. A single record gets a label such as `R2`.
If a receipt contains multiple records, use the labels on the individual
results, such as `R3.1` and `R3.2`. The runtime assigns these labels in
receipt order, starting with the complete primary record when present.
Repeated IDs reuse their first label. Failed entries consume no number.
The audit receipt records the mapping in `evidence_refs`.

`read_evidence` and the optional `evidence_id` in `run_python` accept the
same single-record labels. A note in `update_evidence_notes` can refer to
an individual record or a whole group such as `R3`. A citation or a read
using only a multi-record group fails with a diagnostic.

Labels belong to the current agent and run. Copy each label in full,
including the `R`; a bare index or range is not a label. Bare evidence IDs
and exact `nd-evidence://` links remain valid. The runtime resolves each citation,
removes duplicates in first-citation order and verifies that each record
is available in this task. Saved findings use canonical IDs.

For example, when `R2` identifies the sole record supporting a count, a
structured submission can use this draft.

```json
{
  "value": {"count": 37},
  "findings": [{"field": "/count", "claim": "The count is 37", "evidence_ids": ["R2"]}],
  "unresolved": []
}
```

A direct JSON reply remains supported for
a task without research reads. After validating the submission envelope, the
runtime reports independent finding, schema, citation and note errors together.
It keeps the tools available and never publishes a rejected draft. An empty
`note_ids` list is equivalent to omitting it. The run trace records accepted
findings and gaps in `result_submitted`, and schema checks in `answer_validation`.

If a completed model turn contains malformed tool arguments, the codec
rejects the whole batch before dispatch. Once per user direction the Harness
can ask for fresh arguments. The rejected calls stay in the audit trace and
are never replayed or copied into model history. A second malformed batch
uses normal failure handling. This correction does not apply to provider
errors, incomplete streams or duplicate call IDs.

For research with an output schema, the runtime also checks which requested
facts have evidence. It follows explicit `required` properties, local JSON
pointer references and individual list items. The generated `evidence_urls`
array is excluded. Use a JSON pointer in each finding's `field`. A null
requires an explicit null at the same pointer in cited structured evidence.
The runtime records `field_status` as `observed_null` or `unresolved`
independently of the cited observation. A scoped
`not_observed` finding documents an empty search. Its `scope` names the view
and filter. A missing scope and a missing search record are reported separately
so a correction can reuse valid evidence. The finding can support an empty
collection. A scoped search miss alone leaves a scalar (including `false`) or
individual list item unverified. Cite a separate observation to establish that
value. Required values that remain unknown still belong in `unresolved`.
For classifications, give each distinct supported category one name and keep
the underlying observations in its claim. Explain the derivation of compound
values and record any uncertain components.

Submit after inspecting the results of any reads. The final tool batch may
contain successful `update_evidence_notes` calls followed by `submit_result`.
An earlier failed update, a pending read, or an action following the submission
prevents acceptance. A finding describing the entire generated citation index
must account for each URL exactly once through its evidence IDs.

The runtime checks the schema, evidence IDs, field bindings, investigation
notes and the current plan on submission. A request for follow-up returns
`accepted: false`, `status: needs_evidence` and a `review_reason` to the
same agent. The next model turn can examine the result and choose a tool.

| Reason | When the runtime asks for more evidence |
| --- | --- |
| `open_questions` | Questions remain open in the investigation notes. |
| `missing_binding` | A required fact lacks evidence, including an unexplained null. |
| `cited_continuation` | An unresolved field or a finding without a field cites an unfinished preview or page. |
| `unresolved_field` | A required unknown has a cited view and another unassigned page in the same object and revision. |
| `unresolved_required` | A required field remains unknown in a research submission even though no page suggests a specific read. |
| `unfinished_plan` | A plan saved in this user direction has pending steps, active work or unanswered questions. |
| `no_findings` | A draft has gaps and no findings, or a lead remains for an empty draft. |
| `all_gaps` | The CLI's wider review mode finds another missing field or a gap with an indirect lead. |

When required fields lack evidence, the runtime checks their citations first.
The default review leaves covered fields alone when the only remaining issue
is a free-text gap. For example, a supported invoice total with a note that
paper copies were unavailable can be delivered immediately. If the model
records that limitation in `unresolved`, the receipt preserves it as
`partial / remaining_gaps`. A missing required total still triggers review.
An open question in the notes also triggers review.
Use `--review-all-gaps` to include indirect leads and covered fields.
Each linked lead carries the record label and the relevant field pointers.
A later cursor keeps links to earlier pages of the same object, address,
revision and representation. Saved previews and pages use separate cursors.
The first gap between observed ranges remains open even after a jump to the
final page. When a C page offers `body_offset`, that offset can be used to
read past plain declarations. `next_offset` still advances sequentially.
Neither cursor implies that any skipped lines have been read.

On acceptance, `unresolved_fields` lists required nulls without a witness
when the list is nonempty. The schema validation event reports its scope
and the number of such fields. A valid JSON shape alone cannot establish
that a requested fact was found. The caller's structured value stays intact.

Use `not_observed` only to report a complete filtered search with zero
matches. For unknown values, describe the observations in the findings and
record the gap in `unresolved`. An unknown null remains unresolved until
the runtime verifies a literal null at the requested field.

Use `submit_result` for final delivery. Progress can be reported with the
optional `update_research_plan` tool. A plan written during this request
also applies to plain text replies. Reading an older plan does not activate
it. The runtime checks for unfinished steps when the model tries to finish.
It never uses the number of steps to measure progress. A required unknown
or an unresolved draft with no findings can also trigger review without a plan.

If work cannot proceed, the submission may set `result.blocker` to
`missing_input`, `permission`, `scope` or `tool_unavailable` and explain the
reason in `unresolved`. This returns a partial result without asking the
agent to cross that boundary. A failed check in a completed review is a
result, not an obstacle to finishing the review. Omit `blocker` when
`unresolved` is empty. These fields belong to the submission envelope.
The caller's `result.value` schema is unchanged.

After requesting a review, the runtime evaluates a new draft afresh when a
distinct operation succeeds. For example, reading another document counts
even if the same checklist item is still active. For this purpose the runtime
remembers a digest of the tool name and arguments per user direction. A retry
with the same arguments, a failed call, tool discovery, plan or note edits,
goal reports and submission attempts do not reset the review. This check
cannot tell whether a different request produced a more useful answer.

Resubmitting unfinished work without a new check returns one `needs_action`
reminder. Repeating it then delivers `partial` with `stop_reason: no_progress`.
These checks run on submission. They do not interrupt ongoing tool calls.
Other partial outcomes distinguish `blocked`, `remaining_gaps` and
`review_interrupted`. A goal cannot be marked completed by a round whose
final submission is partial. The CLI exit code alone does not indicate
completion of the research objective.

Before continuing a review, the agent saves an eligible partial report in
`result_checkpoint` in the run's `events.jsonl`. It must have a cited finding,
pass the schema, citation and note checks, and leave only nulls at any
required fields that lack support. A later accepted submission supersedes it.
If the follow-up model request fails, the agent checks the saved citations
and the notes linked to the checkpoint again. It delivers the saved report once with
`status: partial` and a separate `review_error` in `result_submitted`. Newly
added notes and changes to unlinked observations stay in the trace.
Cancellation, new user directions, changed or withdrawn supporting notes,
and unreadable evidence prevent automatic recovery.

For a recovered report, `neverd-harness run` exits with code 0 and prints
the review warning to stderr. With `--output-schema`, stdout contains only
the validated JSON value. Without an eligible report, a model error exits
with code 1 and structured stdout stays empty. Chat history marks the
recovered answer as partial, shows the interruption, and pauses queued work.
Recovery does not repeat model requests or tool calls.

The headless CLI passes the original question through verbatim. The diagnostic
`--empty-analysis-role` option omits both the built-in role and additional
instructions for conversations and subtasks.
The checkpoint worker always has its own instructions.

The conversation can query a registered object directly with `list_functions`,
`read_decompilation`, `list_imports`, `list_strings`, `find_string_references` and
`list_xrefs` where supported by the MCP service. Each takes an `object_id` and
returns paged engine evidence. If the ID is omitted, the current or sole
object is used.

The [bounded analysis tools](../neverd-mcp/README.md#bounded-analysis-tools)
are native Harness actions, not shell commands: `symbolic_explore`,
`concolic_execute`, `emulate_process`, `emulate_driver_init`,
`simplify_expression`, `solve_constraints` and `optimize_llvm_ir`. Request them
by name, or search in English or Chinese with `tool_search`. For example, call
`solve_constraints` with `{"expression":"x + 1 == 0 && x > 0","width":8}`,
and add `"models": 2` to learn whether the answer is unique.
Only `sat` carries a model. Do not treat `unknown` as `unsat` or a partial
path exploration as exhaustive. Guest runs require the corresponding build
options and use only the opened file, not edits or a host process.
After discovery, the provider's actual catalog controls availability. On
current builds a disabled guest operation is absent even though its SDK
entry point exists. An unopened object can still offer a tool provisionally.

For source views, `read_decompilation` accepts `source_options` for per-request
simplification and a selection of built-in LLVM-C passes. Use
`representation: "llvm"` with `prelude: true`, `exact: true` and
`format: "json"` to retrieve a module.
For one change to a complete page, use its `research_source` or `evidence_id`
instead of sending the whole module back to `optimize_llvm_ir`:

```json
{"edit":{"evidence_id":"R1","old_text":"ret i64 1","new_text":"ret i64 9"}}
```

The Harness requires a successful exact read of the same object in the
current analysis session, starting at offset zero. The old text must occur
exactly once. If it is ambiguous, include more surrounding text. The provider
checks the source revision before optimizing the copy. The original record
and binary stay unchanged. For several edits or a paged module, assemble the
full text at one revision and supply `ir` instead of `edit`. The raw MCP tool
accepts `ir`, not Harness evidence references. Neither form installs code,
writes to the project or loads external passes.

`list_strings` and `find_string_references` also accept `filters` with a `terms`
array of 1 to 32 nonblank strings. Omit the single `filter` in this form.
The model sees the nested constraints in the tool schema during eager and
on-demand discovery. The runtime validates the whole list, coalesces exact
duplicates in first-seen order and processes groups of eight on one object
and revision. Longer lists share the original eight-query row allowance.
Each filter has its own page metadata and saved evidence, including
complete searches with zero matches. `row_indices` point into the shared
`rows` array. Use the corresponding single `filter`, `next_offset`, and
revision to continue that search. A failed query stays visible on its own
entry and makes the combined result incomplete. Other valid entries remain
available. A malformed request or a list over the limit runs no queries.

`find_string_references` returns the use-site address and, when ND resolved it,
the owning `function_address`. A hexadecimal filter matches the use-site
address or the address of the string itself, which is what `list_strings`
reports. Pass those entries in `inspect_function` as
`addresses.entries` to fetch several short function contexts in one analysis
revision. Choose `references: "callees"` for direct callees when the MCP service
supports it. The group records each preview and relation with saved evidence
and reports entries whose context was unavailable. Continue a source page by
using its saved evidence or its address, revision, and next offset.

During a multi-step investigation, the model can optionally record facts and
open questions with `update_evidence_notes`. The tool advertises a single
`notes` object. Each finding has a stable `id`, its `claim`, the `answers`
it addresses and its `sources` from tool receipts. Findings update by ID.
`withdraw` removes named IDs and `questions` replaces the open question list.
The runtime still accepts the legacy `changes` JSON text in older calls.
Working notes can be corrected or withdrawn. The model submits only the
conclusions it wants to report. The runtime adds `note_ids` to the audited
findings when one note matches the claim and shares evidence. For a reworded
claim it requires unambiguous evidence for each destination listed in the
note's `answers`. A list item can support its containing field. Notes sharing
a destination can still be distinguished when their sources differ.

Unmatched or ambiguous notes remain in the run log. The submission receipt
lists their IDs in `unlinked_note_ids`. They add no claims or citations to
the report and cannot satisfy missing field evidence. Open questions still
enter evidence review. Older callers can supply explicit `note_ids`. Each
must be active, share a cited record and describe an observation. A scoped
search miss cannot carry these links.

After an analysis object's MCP session advertises its tools, subsequent model
requests expose the ND actions supported by that session. Discovery uses the
already-needed object connection. A multi-object project can still offer an
action when another in-scope object supports it or awaits discovery.
Once discovery resolves the in-scope decompilers, `read_decompilation` lists
only the representations they advertise. The model sees the following choices
in the `representation` parameter when the engine supports them:

- `source` (default) reads the full pseudocode in the function's language.
- `fast` gives a quick, single-function approximation. Check uncertain details
  against the instructions.
- `asm` shows original instructions in a naked C/C++ wrapper, Rust
  `naked_asm!` or a Go comment block. `asm-c` forces C. The naked marker
  describes the view, not an inferred attribute. Resolved names are comments.
  Go uses one syntax for the whole function, falling back to native when
  needed. Choose `asm-att` or `asm-c-att` for native x86 AT&T syntax.
  Direct jumps to verified instructions in the same listing use local labels.
  A definition can be on another page. Rust references use directional
  numbers and an address comment. Calls, indirect transfers and unresolved
  targets retain their operands.

For example, call `read_decompilation` with
`{"address":"0x11e90","representation":"asm"}`. Fast and assembly views are
read-only, not editable source; omit `source_options`. Continue a page with the
same object, address and representation, passing `next_offset` as `offset` and
`revision` as `expected_revision`. Grouped function previews share the captured
object and revision in model context. Their complete results and evidence
remain in the execution record.

`serve --stdio` reads and writes newline-delimited UTF-8 JSON objects. A client
starts with `{"command":"initialize","protocol":1,"mode":"workspace"}` or
`mode:"workbench"` with a captured `context` object. Workspace clients may
include a `project` path. The CLI publishes a versioned `ready` event and
session state. Both modes use `invoke` with a positive `id`, a `method`,
and an `arguments` array. Workspace methods are in
`client/WorkspaceProtocol.def`. A workspace `ready` event with `relatedChats`
allows a local lookup of conversations with matching references. With
`passageThreads`, clients can save versioned selections with
`attachAnchoredPassage` and open, save, send or cancel an independent
follow-up with `passageThread`. An older CLI can still accept `attachPassage`.

Workbench methods include `prepare` with an
attachment credential, `send` with text and the captured context, and `stop`.
A workbench `ready` event advertising `modelControls` enables `modelOptions`
(display model, effort and levels), `refreshModel` (reload the profile for
the next turn of an idle, prepared chat) and a legacy optional third `send`
argument for the reasoning level. With `sessionModelControls`, use
`setSessionModel(activeId, overrides)` to replace the current chat's picks.
Only `model` and `effort` are accepted. An omitted field inherits, an empty
effort means Auto, and `{}` restores both defaults. These methods never edit
the global profile or change the attachment.

With `chatModelList`, an **explicit** `listChatModels(activeId, requestId)`
uses the saved connection. No URL or key is accepted from the plugin.
The `chat_models` event echoes the positive request ID and contains
`failed` and `models`. Entries contain `id` and optional `displayName` and
`levels`. The CLI keeps provider metadata for validation on save.
`cancelChatModelRefresh()` stops a refresh without losing the last
successful list. `cancelChatModels()` also discards that list. Clients
without this capability can still enter IDs manually.

With `historyControls`, `deleteChat(activeId, targetId)` removes one chat
and `clearChats(activeId, confirmedIds)` requires the exact visible set.
An empty string can identify the original chat. A stale active ID or a
changed set fails instead of applying to a different conversation.
Responses carry the request ID and a result or error. Workspace state,
transcript updates and workbench tool execution arrive as events. Keep stdin
open while receiving events. Closing it cancels active work and closes the
session.

Both desktop clients opt in to `transcriptFrames: true` on initialization.
For an oversized update, concatenate the decoded base64 `data` fields of
consecutive `transcript_part` frames at their byte `offset`s, starting at
zero. Apply the JSON object only after `last: true`. The shared
[process client](client/HarnessProcess.cpp) accepts a workbench `messages`
update in workbench mode, and workspace or side-chat history and Markdown
exports in workspace mode. The workbench projection is still limited to
role, text, status and run ID. Clients that omit the option get one frame
or a size error, not a truncated update.

In workspace mode, `sessionMarkdown(projectId, sessionId, sideChatId)` returns
the [conversation snapshot](#export-a-conversation) without selecting it.
Pass the session ID as listed (the original session uses `""`) and an empty
side chat ID for the main conversation. Clipboard and file writes belong to
the frontend. An empty or unavailable conversation returns an empty string
and publishes an `operation_error`.

A workspace client that presents approval requests can set
`interactiveObjectApprovals: true` in `initialize`. It receives pending
requests in `analysisObjectApprovals`, scoped by `projectId` and `sideChatId`,
and calls `resolveAnalysisObjectApproval(id, allow)` for a one-time decision or
`rememberAnalysisObjectApproval(id, allow)` after an explicit project opt-in.
`activeProject.objectApprovalMode` is `inherit`, `ask`, `allow` or `deny`.
`updateProjectWorkspaceSettings(sharing, lightTheme, guiPath, autoAddObjects, projectId, mode)`
writes the workspace and current project settings together. The original
`updateWorkspaceSettings` still changes only workspace settings.
The terminal `run` command reports
that interactive approval is unavailable when a new object requires it.

Workspace clients can request short model-generated conversation titles by
setting `automaticTitles` to `true` in `initialize`. This is enabled in the
standalone desktop app. Clients that omit the option, the workbench plugin
and the terminal `run` command do not make title requests.

## Tool Center and external MCP clients

Open **Workspace settings → General → Tool Center** in the standalone window
or run `neverd-harness-gui --show-tool-center`. Add a local stdio MCP server
or a process plugin with its manifest and Tools catalog. Enable access for
**NeverD Harness** (`agent`) and **External clients** (`external`) separately.
Both grants start off and apply to a whole source. Programs run as your user,
not in a sandbox. Only add trusted programs and keep secrets out of arguments.

In a narrow window the grants wrap under the source name. To read a
shortened name in full, hover over it or use Tab to focus one of that
source's controls. Choose **Remove…** to review a source before removing
it. Press Esc in the confirmation to
return to that source without changing it. When adding a server, each new
argument scrolls into view.

The window and CLI manage the same catalog. Replace the example path before
running these commands:

```sh
neverd-harness tools --help
neverd-harness tools add-mcp docs -- /opt/docs/bin/server --stdio
neverd-harness tools grant docs agent
neverd-harness tools grant docs external
neverd-harness tools doctor
```

Open **Connect external clients** to check all registrations, or choose
**Refresh** after editing settings elsewhere. Each row shows the client’s
user configuration file and whether it contains this gateway. This is not
a health check: it does not start the CLI, launch providers or test approvals.
Use the same environment variables for Qt and the CLI.

| Client | User configuration | Verify in a new client session |
| --- | --- | --- |
| Codex CLI | `$CODEX_HOME/config.toml` (default `~/.codex/config.toml`) | `codex mcp get neverd` |
| Claude Code | `$CLAUDE_CONFIG_DIR/.claude.json` (default `~/.claude.json`) | `claude mcp get neverd` |

The same user-only workflow supports [OpenCode](https://opencode.ai/docs/mcp-servers/),
[Grok Build](https://grok.com/product/build/changelog),
[OMP (Oh My Pi)](https://github.com/can1357/oh-my-pi/blob/main/docs/mcp-server-tool-authoring.md),
Cursor, [Gemini CLI](https://geminicli.com/docs/cli/tutorials/mcp-setup/),
[GitHub Copilot CLI](https://docs.github.com/en/copilot/how-tos/copilot-cli/customize-copilot/add-mcp-servers),
[Qwen Code](https://qwenlm.github.io/qwen-code-docs/en/users/features/mcp/),
[Kiro](https://kiro.dev/docs/mcp/configuration/), VS Code, Windsurf and Claude
Desktop. Check the [client paths](../../docs/harness-tools.md#connect-an-external-client)
before writing. Registration uses strict JSON or TOML. An absent JSON file
can be created; existing JSON files that are empty, contain comments or
include a literal NUL are left alone. For OpenCode, Harness uses a lone
`opencode.jsonc` without creating a second file. If both `opencode.json` and
`opencode.jsonc` exist, explicitly select the intended absolute path via
`OPENCODE_CONFIG`. Check for a conflicting server in the other file first.

Click **Connect** beside the client to register one user-level
`neverd` server. **Disconnect** removes only that client's managed entry.
Restart the affected client. Other servers, Harness sources, grants and
client approvals are unchanged; running sessions are not terminated.

Tool Center uses the same `manageTools` workspace request for `clients`, `status`,
`connect`, `disconnect` and `restore`. The window sends the displayed path with each
action. Harness resolves the target itself and refuses a mismatch. Refresh
the list before retrying. Only a new registration gets the non-secret
`NEVERD_HARNESS_REGISTRATION` environment marker, bound to the client file,
executable and arguments (including the data directory). The gateway clears it
before starting tools. Disconnect rereads the file under the registration lock,
checks the marker and entry, then removes just that entry from the current
file, not by restoring an old backup. Just before committing, Harness rechecks
the selected path, file existence and contents. It rejects linked directories
and hard-linked files rather than writing through a link or breaking it.

A matching entry without a marker (including an older registration or
**Copy configuration**) is reported as unmanaged, not adopted. Customized
or disabled entries, name conflicts, invalid files and symlinks are left
alone. To remove a manual entry, verify its command and data directory first;
only then use `codex mcp remove neverd` or `claude mcp remove --scope user neverd`.

**Backup history and restore preview.** Before connecting, disconnecting
or restoring, Harness records the current file bytes or its absence. By
default the latest 10 versions per registration live under `client-backups`
in the Harness data directory. A failed backup stops the change; status, tests,
previews and no-ops do not rotate history. The original v1 snapshot remains
readable. Its replacement contains a checksummed index of the earlier
snapshots in the adjacent `.history` directory, newest first. An expired
snapshot is removed only after the client edit succeeds. If cleanup fails
the window reports it. Keep the directory private: owner-only files may
contain credentials. Base64 is not encryption and SHA-256 detects corruption,
not who wrote the file.

**Optional encryption.** In **Backup overview**, choose **Encrypt backups…**
and confirm the system prompt. This is opt-in per Harness data directory.
An upgrade alone does not rewrite v1 backups. Enrollment checks each current
registration and its referenced archives, then seals the records in place,
preserving IDs, retention and restore history. All future backups use that
key. Unrelated files and backups for other paths, commands or profiles are
not scanned or converted; switch back to those profiles and use **Verify
encryption…** to include them. This does not encrypt the live client files,
the operation log, or copies you made elsewhere.

- The system stores a random 32-byte key in macOS Keychain or Secret Service
  on Linux. On Windows, DPAPI protects the key under `client-backups/credentials`.
  Keep `client-backups/protection` with the snapshots. Without a matching
  recovery file set up in advance, losing the system credential can make
  them unreadable. Copying only the snapshots is not sufficient.
- `NDB2:` wraps a complete v1 record using XChaCha20-Poly1305, a fresh
  24-byte nonce and a 16-byte tag. The key ID and registration label are
  authenticated. A missing key, bad marker or unreadable backup stops the
  affected write, never replaces the key or writes a plaintext fallback.
  If interrupted, some old files may still be plaintext. Unlock the store
  and run **Verify encryption…** to check and finish conversion.
- The workspace request `["encrypt-backups"]` returns a request ID.
  The matching `backup_encryption_finished` event reports `encrypted`
  with the updated overview or `encryption-blocked`. The overview's
  `encrypted` flag means protection was enabled, not that every historical
  file was verified. If `locked`, unlock the credential store and refresh.
  The workspace never sends credentials or backup contents to the GUI.

**Keys and transfer.** Open this page from **Backup overview** after
enabling encryption. Existing v1 histories and two-line NDB2 markers
remain readable. Creating a recovery key or rotating upgrades the marker
to authenticated v3 metadata. Use a version of Harness that supports this
marker on both devices; an older reader cannot unlock it.

1. **Create recovery key** while you still have access. Save a new
   `.ndkey` outside the Harness data directory. Store it privately, apart
   from the backups. Anyone with both can read the snapshots, including
   credentials inside them. No existing file is overwritten. A new file
   replaces the current recovery method, not the data encryption key.
   If the native credential is lost, choose **Recover access** with the
   matching file and a writable system credential store. This enrolls
   a fresh local credential without rewriting the snapshots. There is
   no reset that recovers data after losing both keys or the marker.
2. **Rotate encryption key** if a key may have been exposed. Choose a
   new recovery file. Harness checks the indexes and archives, then
   re-encrypts the encrypted histories, including inactive profiles,
   keeping version IDs and retention. Finish any mixed plaintext history
   with **Verify encryption…** in its original profile first. During
   rotation the authenticated marker temporarily wraps the retiring key
   under the new one. Writes to client settings are blocked. After an
   interruption use **Resume rotation**, recovering access with the new
   file first if necessary. The old key no longer opens the rotated
   records, but **old exports still need their original recovery files**.
3. **Export encrypted backups** creates a new `client-backups` folder
   under the selected directory. It contains the current profiles’
   encrypted snapshots, archives and marker with an authenticated
   inventory, not system credentials, recovery files or batch receipts.
   Transfer the entire folder and the matching key by separate means.
   On the new device enable backup encryption first, then **Import from
   another device**. Select that folder and the source recovery file.
   Check **Preview import** before confirming. A profile with a local
   index (even an empty one) or an unavailable path is skipped. Imported
   versions receive local IDs and are encrypted with the destination key.
   Set up a separate recovery file for the destination.
4. Import changes **only backup history**. To change a client, select an
   imported version and preview a normal restore. Only the managed
   `neverd` entry is added or removed using the destination executable,
   paths and arguments. NeverD does not run a command from the export,
   copy old settings into the live file or take over a conflicting entry.

When moving between macOS, Windows and Linux, do not copy a Keychain
item, a DPAPI blob or a Secret Service collection. The matching recovery
file unlocks the export independently of the old account. The new account
must be able to save its own credentials. On macOS keep the account's
`HOME` intact and redirect individual profiles with `CODEX_HOME`,
`CLAUDE_CONFIG_DIR` or `PI_CODING_AGENT_DIR` as needed. On Linux, unlock
Secret Service in the desktop session. Keep the recovery file separate
from the export. Retain both until you verify the restore on the new machine.

The recovery file contains an independent random 32-byte wrapping key
(`NDK1`), not the native credential. The existing NDB2 cipher authenticates
the wrapped keys with distinct recovery and rotation labels. The overview
reports `recovery` and `rotating`. The following workspace requests use the
same request ID and completion event as encryption. Only file paths are
passed in, not key material:

- `["create-backup-key", newPath]` → `key-created`;
  `["recover-backups", keyPath]` → `key-recovered`.
- `["rotate-backups", newPath]` or `["resume-rotation"]` → `rotated`.
- `["export-backups", parent]` → `exported`.
- `["preview-import", folder, keyPath]` → `import-preview` with per-client
  counts, availability and a revision. `["import-backups", folder, keyPath,
  revision]` checks the preview again and returns `imported` with the
  number of histories added. On `import-incomplete`, preview again to
  continue without replacing previously imported histories. A rejected
  operation returns `key-blocked`; refresh the overview before retrying.

Open **Backup history** next to a client and select the version *before*
the desired change. Review the proposed gateway addition or removal and
any file creation or deletion, then choose **Restore** and restart the
client. To undo that restore, select **Before restore**. The window uses
the existing workspace `manageTools` messages:

- `["history", id, path]` returns opaque version IDs, dates, actions,
  retention, maximum retention and a history revision for that registration.
  Old single backups use the file date.
- `["preview", id, path, versionId]` returns a gateway-only diff and
  revision for a valid change. No other settings, environment variables or
  backup paths are sent. Neither read starts a client or writes its file.
- `["restore", id, path, versionId, revision]` recomputes the same plan
  under the registration lock. The selected snapshot, latest version and
  current file must still match the preview. Refresh and review after edits.

Only the latest change with a byte-for-byte match can restore the original
file verbatim or delete a file Tool Center created. Otherwise the same
registration editor applies just the selected `neverd` state to the current
file, retaining later settings and servers. Protected entries, conflicts,
invalid backups and manually deleted files block recovery. Only a file
removed by Tool Center itself can be recreated by restoring a version.

**Manage backups.** Set **Backups to keep** to 1–50 and choose **Save**.
Lowering it below the current count requires confirmation before trimming
the oldest versions immediately. **Delete version…** removes one selected
snapshot, even the newest or last one. **Clear old backups…** keeps the
newest snapshot without changing the limit. Both ask for confirmation.
Deletions are permanent. These workspace actions take the revision returned
by `history`, not the restore preview:

- `["set-retention", id, path, count, revision]` saves the decimal count.
- `["delete-backup", id, path, versionId, revision]` removes that version.
- `["clear-old", id, path, newestId, revision]` removes all older versions.

These operations reuse the workspace lock, not the client file lock. They check
the displayed path, revision and indexed snapshots before deleting. A
stale request, linked archive or failed checksum stops the operation.
Unindexed files and other registrations are not swept. Deleting the latest
snapshot leaves only the index and policy in its place. Earlier versions
remain gateway-only restores, and deleting all versions keeps the limit.

**Backup overview** under **Connect external clients** lists each supported
client's current registration, including clients without backups. The count
excludes the index itself. Storage uses logical file sizes: the index (which
may also hold the newest snapshot) plus its listed archives. A saved policy
alone uses a little space. Unavailable rows are excluded from totals and
selection. No directory scan, client startup or client settings write is
needed.

Select clients or **Select all**, then **Set limit…** (1–50, including
before the first backup) or **Clear old backups…** (keep the newest per
client without changing limits). The preview shows counts to keep and
delete, limits and estimated space freed, including changes in index size.
Cancel to leave everything as it was. The workspace messages are:

- `["backup-overview"]` returns counts, bytes, latest timestamps, limits,
  resolved client paths, the same version summaries as `history` and opaque
  row revisions bound to the resolved registrations.
- `["preview-backups", choice, id, rowRevision, ...]` takes a decimal
  limit or `clear-old` and one or more unique client/revision pairs.
- `["apply-backups", choice, previewRevision, id, rowRevision, ...]`
  repeats the same checks for the whole selection before writing. A stale
  selection or invalid deletion candidate blocks the batch. If a later
  write fails, earlier updates remain: the window reports how many finished
  and refreshes the list. Each index is replaced atomically, not the batch.

**Batch restore.** Select clients and choose a version for each (newest by
default). **Preview restore…** shows the selected versions, paths and
gateway-only diffs together. Clients without snapshots are omitted. Cancel
to revise the choices, or choose **Restore** and restart the clients marked
as restored. Each write saves a **Before restore** version under that
client's retention policy. It does not replace unrelated settings.

- `["preview-backups", "restore", id, path, versionId, ...]` runs the
  single-client preview for each distinct client. The reply includes a
  batch revision and a flat `decisions` list: each triple followed by its
  single-client revision, `unchanged` or `skip`.
- `["apply-backups", "restore", revision, ...decisions]` requires the
  reviewed list intact. Unlike cleanup, restore rechecks each ready row
  independently under its client lock. A conflict, changed file or stale
  version skips that row, not the rest. Skipped and unchanged rows are
  never promoted to writes. The reply reports each outcome and counts
  restored, unchanged, skipped and failed clients.

**Undo a batch.** Open **Restore history** in **Backup overview**, choose
a batch, uncheck any clients to leave alone, and select **Preview undo…**.
The list shows which gateways the
batch added or removed, which clients it skipped, and when individual
changes were undone. Review the reverse gateway diffs, then choose **Undo
batch**. Restart only the clients changed by the undo.

- `["backup-overview"]` also returns `batches`, newest first. The Harness
  data directory's owner-only `client-restore-history.json` keeps the last
  50 batches, including interrupted attempts. It stores times, IDs and
  outcomes, not client settings, paths, commands or credentials. This
  metadata is separate from the snapshot counts and byte totals.
- `["preview-backups", "undo", batchId, ...clientIds]` accepts a unique
  subset of successful, not-yet-undone edits. Omit the IDs for all eligible
  clients; the GUI disables preview for an empty selection. Each is pinned to its exact **Before
  restore** snapshot, not whichever backup is newest now. A missing or
  superseded snapshot is skipped even if the gateway looks identical.
- `["apply-backups", "undo", batchId, revision, ...decisions]` verifies
  the selected batch and repeats the existing single-client checks under
  lock. Later edits to unrelated settings survive. Conflicts and changes
  after preview skip just that client. Each successful undo saves a fresh
  snapshot under the usual retention policy. Preview the batch again to
  retry unresolved clients without repeating successful undos.

There is no retroactive grouping. For older restores, use **Backup
history** per client. A missing history file starts an empty list; an
invalid file blocks batch writes without blocking individual recovery.
The batch is not an all-or-nothing transaction. Before each actual restore
or undo write, the workspace atomically saves completed outcomes and a
`pending` receipt (snapshot IDs and before/after hashes, not file bytes).
If journaling fails it stops. On restart or overview refresh, Harness
reconciles the pending row with the private backup and live file. A matching
commit counts as completed; if the original is intact, a verified prior
private head can be put back. An interrupted batch is marked `interrupted`;
`not-run` and `uncertain` entries are not counted as successful restores.
No client edit is replayed. Check the individual history if the outcome
cannot be confirmed. A receipt cannot recover a deleted snapshot.

**Test connection** sends `manageTools(["test", id, path])`. The asynchronous
`gateway_tested` reply matches the request ID. Leaving the page sends
`cancel-test`. The CLI rechecks the endpoint before and after discovery.
Only verified registrations can be tested; an unmarked exact match may be
tested but is not adopted. The existing stdio MCP client opens a fresh
gateway, negotiates MCP and calls `tools/list`. Source types come from the
gateway, not guesses about a tool name. Discovery can start externally
granted sources, but it sends no request to a model and no `tools/call`.
Harness looks for the selected client on `PATH`. Only the verified server
is copied to a temporary profile, not user credentials, hooks or other
registrations. The window shows the names confirmed by that client or
module, not the union with the gateway. An unexpected name invalidates
the result.

- **Client list** (`client`): Codex CLI uses `mcpServerStatus/list`, Claude
  Code uses `mcp_status` and Grok Build and Cursor use `mcp list-tools`.
  GitHub Copilot CLI uses an offline stdio [SDK](https://github.com/github/copilot-sdk)
  session: wait for `neverd` to connect, request `session.mcp.listTools`
  and destroy the session. Qwen Code reports its tool names in the JSON
  initialization event of the local `/about` command. No account is used.
- **OpenCode** (`client`): an isolated `--pure` run uses a temporary
  [local provider](https://opencode.ai/docs/providers/) as its only model
  implementation. It simply returns the names OpenCode includes in the
  tool declarations. Nothing goes to an inference service. If names are
  unavailable, `mcp list` can verify connectivity only (`health`).
- **Official MCP modules** (`module`): OMP uses its installed
  [MCP client](https://github.com/can1357/oh-my-pi/blob/main/packages/coding-agent/src/mcp/client.ts)
  via `bun --no-install`. Put `bun` and the `omp` executable from
  `@oh-my-pi/pi-coding-agent` on `PATH`; a standalone binary without the
  module is not sufficient. Gemini CLI uses Node.js and
  [Gemini CLI Core](https://github.com/google-gemini/gemini-cli/blob/main/packages/core/src/tools/mcp-client.ts)
  (`@google/gemini-cli-core` installed beside or within `@google/gemini-cli`).
  With only the bundled CLI, `gemini mcp list` checks connectivity
  (`health`). Harness ships its adapters as Qt resources, not the third-party
  runtimes. It never installs them on a user's behalf.
- **VS Code** (`client`): an ephemeral [extension test host](https://code.visualstudio.com/api/working-with-extensions/testing-extension)
  opens a separate window with its own data and extensions directories.
  The test process sets `VSCODE_PORTABLE` to the temporary root so portable
  mode and `--user-data-dir` select the same disposable profile.
  A compatible `code` on `PATH` or the standard macOS app is required.
  The version-dependent [start command](https://github.com/microsoft/vscode/blob/main/src/vs/workbench/contrib/mcp/browser/mcpCommands.ts)
  targets only `neverd`, without a trust prompt. Only names published by
  [`vscode.lm.tools`](https://code.visualstudio.com/api/references/vscode-api#lm)
  count. No extension is installed and no user profile is copied.
- **Live list request** (`observed`): in [Kiro](https://kiro.dev/docs/mcp/usage/),
  [Windsurf Cascade](https://docs.windsurf.com/windsurf/cascade/mcp) or
  [Claude Desktop](https://support.claude.com/en/articles/10949351-getting-started-with-local-mcp-servers-on-claude-desktop),
  refresh `neverd` or restart the client, keep the connection open and
  test again. This also works if VS Code cannot report names. The client
  handles its own sign-in. After a successful `tools/list` reply, the
  gateway holds a per-process lock keyed by the Tool Center registration
  and the full catalog. A matching live lock confirms the **outgoing**
  list, not client identity, filtering, approval or invocation. No history
  or login data is stored. Closing the connection or changing the catalog
  invalidates the match. Manual registrations cannot supply this signal.
- **Gateway only** (`gateway`): no matching live request. The window also
  labels results when only connectivity was verified or a client probe is
  unavailable or fails. Gateway failure is not an empty list. Check external
  grants and retest. Project policies and client approvals still apply.

To check the actual desktop list, sign in through the client if prompted.
Expand `neverd` in Kiro's MCP servers panel, Windsurf's Cascade MCP
settings, or Claude Desktop's connector menu. Compare **enabled names**,
not server counts, with the names in Tool Center. A disabled tool can
still appear in the gateway response. A connector without visible tool
names is not proof of client enumeration. No model prompt is necessary.

For a disposable desktop test, back up the configuration before the
first launch. Check which directory the client actually uses before
registering a test server. On macOS, `HOME` alone does not isolate
Claude Desktop, and startup can rewrite preferences before sign-in.
Do not copy sign-in data to a test profile.

All paths register `neverd-harness gateway --stdio`. This tools-only
gateway does not require an open window. It shares the catalog, not running
providers, model credentials or the workbench session. Do not point an MCP
client at the private `serve --stdio` protocol. If you use `--data-dir DIR`,
give the same directory to the window, CLI and gateway.

Start a new run or reconnect to pick up additions. To withdraw external
access, run `neverd-harness tools revoke docs external`. Calls recheck the
grant; revocation does not undo work that has already started. See the
[guide](../../docs/harness-tools.md) for plugin setup and diagnostics.

## First use

1. Create a named project in a chosen directory, or open a directory containing
   `.nd-harness/project.json`. A project directory holds notes, scripts and reports.
   The welcome page shows **Ctrl+N** and **Ctrl+O** (**⌘N** and **⌘O** on
   macOS) beside the two actions when they fit. The NeverD mark above
   the title disappears in short windows and once a project opens. With
   large interface text the introduction can scroll without moving the buttons.
   In a narrow sidebar, hover over a shortened action or the settings gear
   for the full command. In the file editor, these shortcuts work on files
   instead.
2. Click **+** next to **Analysis objects** or right-click the project name to
   add files. Files stay in place. SHA-256 calculation runs outside the UI thread.
3. Open **Workspace settings → General → Configure model**
   (`Ctrl+,` opens the workspace settings) or run `neverd-harness-gui --show-settings`.
   Enter the protocol, API URL, model ID and any required key. You can also
   select an external MCP executable. Selecting or typing a known model fills
   both token limits. Edit either value for a custom budget, or select
   **Use model defaults** to restore both. **Test connection** sends a short
   model request without project data. Save to use the settings for new tasks.
   For DeepSeek use **OpenAI Chat Completions** and leave **Chat output field**
   on **Automatic**. This normally sends `max_tokens` to `api.deepseek.com`
   and for `deepseek-…` or `deepseek/deepseek-…` model IDs, unless the catalog
   advertises a different field. The old OpenAI default migrates to automatic
   on DeepSeek's official endpoint. Explicit preferences on a custom gateway
   are preserved.
   Optional: add [your own instructions](#additional-system-instructions)
   under **Workspace settings → System prompt**.
4. Enter a project-wide or object-specific request and press **Enter**.
   Use **Shift+Enter** for a new line in either a main conversation or side chat.
   The model can use registered tools, delegate analysis, and write reports.
   **Stop** cancels the current conversation's task tree.
5. Use the top-right sidebar button, or a project/object context menu, to open
   files, progress or object memory. The sidebar starts hidden. The × at its
   outer edge hides the entire panel and preserves the open tabs. With several
   tabs, use the × on the selected tab to close just that page. When a
   tab label has focus, use **Left** or **Right** to switch tabs. If the
   labels no longer fit, click the active label or the down arrow to search
   open tabs. **Enter** selects a result; **Esc** leaves the page unchanged.
   An earlier navigation request cannot reopen a panel you just dismissed. File views
   always follow the active project; there is no second project selector.
   The speech bubble opens **Side chat**. The bookmark above the main
   conversation opens **Persistent goal** and stays highlighted while active.
6. To use **Open in ND GUI**, configure the workbench executable in settings.
   Otherwise the app checks its own executable directory and `PATH`. macOS
   settings also accept an `.app` bundle. GUI, MCP and write-worker discovery
   share the same installation resolver, including `Contents/MacOS`, adjacent
   release/build bundles and the CMake installation's `bin` directory. An explicit
   MCP executable takes precedence; its matching write worker must be beside it.
   Executable settings also accept local file URLs or an installation directory.
   Launch uses explicit argument arrays.

Project and object menus are available through right click, the visible `···`
button, and the menu key. `Ctrl+N` creates a project, `Ctrl+O` opens one,
`Ctrl+,` opens settings, `Ctrl+Shift+B` toggles projects, and `Ctrl+B` toggles
the right sidebar. Shortcut hints use Qt's native display format, including
Command symbols on macOS.

File and folder selection stays inside the Harness window, including
projects, analysis objects, executables, editor tabs, conversation export,
memory transfers, recovery files and backup folders. The picker follows
the current theme. Drag its title to move it, drag an edge or corner to
resize it, or double-click the title to expand or restore it. Click a
folder in the path to visit it; the ellipsis lists earlier folders.
Click the last folder or use **Ctrl+L** (**⌘L**) to type a path. In a
file picker, paste a complete file path here and press Enter to show its
folder and name before opening or saving. On macOS you can select the
workbench’s `.app` bundle directly in the executable picker.
Use **Alt+Up** for the parent
folder and **Alt+Left** to go back. Press **Ctrl+F**
to filter by name. Tab into the list before picking a file to highlight
the headings. Use the arrow keys to move to a row. In high contrast,
the outline marks focus. Sort by name or size, show hidden entries or
create a folder. Where several files are allowed,
use Ctrl/Command-click or Shift-click. Enter a name or an absolute path
at the bottom. Choosing a save path never writes it; confirming replacement
does not override the caller's checks. **Esc** cancels the current question
first, then the picker.

### Additional system instructions

In **Workspace settings → System prompt**, choose a scope:

- **Global** applies to all projects in this Harness data directory.
- **Project** adds instructions for the selected project, including its side chats.
- **Conversation** adds instructions only for the selected main conversation.
  Side chats do not inherit that conversation's instructions.

To go straight to a prompt, right-click a project or conversation in the
sidebar and choose **Edit system prompt…**. This opens the same settings
editor without switching chats or disturbing the message you are writing.
You can also open the menus beside the names in the editor heading. Pick
the project first, then a conversation within it. A name without a chevron
is the only choice. Type to filter, press Enter to choose or Escape to
dismiss the menu. Restore archived conversations before editing their prompts.

Switching targets keeps unsaved prompt drafts in the editor. The first time
you pick a project, its last active conversation is selected. Returning to
it remembers your choice until you close settings. **Save settings** saves
all edited prompts together. **Cancel** discards all unsaved prompt edits.

Append is the default. For example, keep “Start with the conclusion” global,
use “Use the names in our glossary” for one project and request a short
checklist in one conversation. **Preview** shows which layers contribute and
the text you supplied. To start over at a layer, switch on **Replace built-in
prompt** (or **Replace inherited prompt**) and enter a nonempty prompt.
This replaces the built-in role and preceding instructions; later layers
still apply. It does not replace the runtime's tool or approval rules.

**Restore defaults** clears only the selected layer and turns off replacement.
It resumes inheritance rather than saving a copy of the current parent text.
Undo a reset in the editor before leaving that target. Saved edits apply to
the next request. They do not change a running task. Delegated tasks inherit
the instructions for the request that started them.

These preferences stay in the local `config.json`, not in project files or
memory. Existing `additionalInstructions` remain global and append by default.
A project preference belongs to its local directory and project ID; a
conversation preference additionally requires its conversation ID. Removing
a project or deleting a conversation removes the corresponding preferences.
The text is sent to the selected model. Do not put passwords or keys in it.

## Project conversations

Expand a project to see **Analysis objects** and **Conversations**. Fold either
group independently. Click **+** beside **Conversations** to start with an empty
history. The first question supplies a temporary title. An ellipsis marks a
shortened question; it doesn't change the question itself. Pinned conversations
come first within each project, then other conversations. Each group is
newest first. Click a title or its icon to resume that discussion.
The project remembers
pins and the last selection across restarts. Archiving hides a pin until the
conversation is restored. Deleting the conversation removes its pin.

The desktop app sends one additional background request to the configured
model when a new conversation starts. It asks for a short title in the
language of the first question. Only the first 4,096 characters of that
question are supplied, without attachments, memory, tools or prior messages.
A side chat uses its own first question. This request may incur separate API
usage and is excluded from the analysis reply's usage and speed indicators.
Its output allowance is 1,024 tokens, because a reasoning model counts its
thought against the same allowance as the title.
The title is saved with the conversation. Follow-ups, switching projects and
reopening existing conversations do not trigger new title requests. If naming
fails, the conversation keeps the initial excerpt.

Conversations in a project share the registered objects, files and enabled
long-term memory. Each keeps its own messages, draft, attachments, pending
inputs, model context, plan, goal and side chats. Switching conversations saves
the draft and leaves running requests in their original conversations. A rotating
ring indicates an analysis in progress. A clock indicates a pending approval.
To branch with the current history, use [Side chat](#side-conversations).

### Chat coordination

Two main conversations can divide work without exchanging their histories.
In each idle main chat in one standalone project, open **Chat coordination**
in the desktop title bar or use [`/coordination` in the terminal](../neverd-harness-tui/README.md#work-with-another-conversation).
Choose **Collaborate** in one and
**Verify existing work** in the other, optionally enter a short shared label
such as `Windows packaging`, then **Save**. The label is visible to other
participants and their models. Don't put private details in it. Verification
asks the model to check results rather than repeat the job; it grants no
authority. For a blind review leave **Independent · no sharing** selected
(the default). This doesn't disable ordinary project files or project memory.

A dot on the button marks related activity or a signal for your run. Open
the panel to see who's running, which result is ready and who signalled you.
**View evidence** opens an offered reference in the usual evidence reader.
**View report** verifies and previews the shared file. **Open chat**
switches your selection, without copying the chat into the
other model's context. Sharing is local to this open project. Leaving,
archiving or deleting a conversation, changing tool access or closing the
project removes its participation. Changing mode or label starts a fresh
card. Finish active work and clear queued inputs before changing sharing.
New chats and forks start independent. Side chats, delegated workers,
goals, restricted access and the workbench plugin do not join.

On a normal tool-enabled turn, the model sees the number of other shared
jobs and up to three related cards before its own task. Matches use an
explicit nonempty label, the same selected object and version, a direct
signal or the same latest successful project text read (path **and** bytes).
The last match exposes only a flag. A card can include a temporary peer and
run ID, mode, label, phase, activity category, object ID and digest, and
result references. It does not forward titles, prompts, drafts, image
attachments, command arguments or other chats' transcripts. The projection
is live request data, not a saved message, instruction, approval or memory.
The usual request audit applies, and a model can quote what it sees in its reply.

* `list_peer_work` requests a page on the next model step. Use the returned
  `next` peer as `after` to continue. The saved tool result is just a refresh
  receipt.
* `signal_peer` addresses an exact peer and run. It replaces the sender's
  last signal with `request_update`, `verifying`, `reuse` or `offer_evidence`.
  The last option requires a complete successful read from the sender's
  current task on the same object version. Check the actual evidence with
  `read_evidence`. Posting is not acknowledgement, delegation or completion;
  it never wakes another model or starts a new turn.

Similar work is a hint, not an exclusive lock. Reads stay parallel. If
related work changed while the model was deciding to run a command, write a
report, propose a change or import an object, Harness returns
`peer_work_changed` with `executed: false` for a fresh decision. It does not
replay the call. Identical Markdown can reuse a peer's latest report only
when labels and object versions match and the file still verifies against
its receipt. There must be a shared label or a selected object: two empty
scopes do not match. A changed or missing report is not reused.

For a new approved batch, the first participant to claim the exact reviewed
revision, toolchain, ordered inputs, model and execution settings runs it.
An overlapping duplicate stops before the first converter and reports
`shared_batch` with the existing peer and job ID. Check that job in the
panel; a blocked duplicate is not a successful result. After settlement
you can request a new run. There is no global command, Git, CI or
cross-machine lock.

### Cross-machine collaboration (optional)

In a standalone project with full tool access, open **Chat coordination
→ Cross-machine collaboration** on the desktop or `/collab` in the
[terminal](../neverd-harness-tui/README.md#cross-machine-collaboration).
This independent control is **off by
default**. Connect to your own [NeverD Collab server](../neverd-collab/README.md)
using its HTTPS origin, channel and an individual token. For a local test
use `http://127.0.0.1:7860`. Local coordination can stay independent.
Closing the panel keeps receiving messages for that project. Disconnect,
close the project or change access to stop. Restarting Harness never
reconnects automatically.

In manual mode only explicit posts are shared. Insert the last successful reply
as an editable preview or type a message, then choose **Send**. Agent
identities can ask their owner a question; the owner uses **Open questions**
and **Answer**. **Latest** returns to live updates. An unread dot is cleared
by **Mark as read**. Harness retains the read position in its own data
directory, not tokens or a local copy of channel history. Remote text is
displayed as plain text in a separate inbox. It is not an instruction,
evidence reference or edit approval. The workbench plugin and MCP gateway
do not join.

#### Agent collaboration (separate opt-in)

Use **Agent collaboration** with an agent token on **each** machine. Both
standalone runtimes must be open. Set each peer to the other agent’s name,
enable one main chat per project connection and give either end a task.
By default, a new assignment waits up to three minutes for a matching
listener before sending or making its first automatic model request.
**Divide work** asks the local model to prepare a public contribution and
request. **Assign as written** skips that model call and posts the public
brief itself. Follow pickup and read each result beside its original task.
No copying or manual forwarding is required. See the [two-agent example and billing
rules](../neverd-collab/README.md#two-agents-no-manual-relay).

- The main chat can call `delegate_to_peer` to send a self-contained
  brief and wait for a result, including alongside a local subagent in
  the same tool batch. With `background: true` the caller gets a local
  queue acknowledgement and can continue independent work. It then calls
  `collect_peer_result` once in that same run; this waits if necessary,
  without polling the model. Only one delegation can be outstanding per
  grant. A reply returns as untrusted advice with thread, message and sender
  identifiers. Ordinary chat history rules apply. Subtasks, goals, side
  chats and workbench attachments cannot use these tools.
- Automatic calls use the selected chat model, **not** its tools, project
  files, chat transcript, drafts, evidence or memory. Only a new, claimed
  task from the configured peer or a matching handoff can wake this path.
  A follow-up includes the latest public contributions and as many earlier
  complete exchanges from that task as fit. Closing the panel, viewing older
  posts or moving to a different chat does not revoke the grant.
- Only share public material. All channel members can read tasks and
  replies. A foreground model can include context in its own brief.
  Detection of credential patterns and local paths is not a guarantee of
  redaction. Use a separate project and channel for sensitive work.
- Each automatic turn requires a model that follows instructions.
  For a compatible Chat Completions endpoint, you
  can select **Require JSON Schema replies** to constrain the public action
  and body. This setting is off by default. An unsupported or malformed
  reply is not retried on a different route.
- Each activation defaults to **4 rounds (1–32), no spending limit**.
  Each automatic model attempt or direct dispatch uses a round. Waiting
  and receiving the final answer use none. An optional spending limit
  requires both a positive USD amount (up to six decimals) and a positive
  upper-bound price per million tokens (up to three decimals). Only
  automatic calls consume this allowance. They are recorded as
  `collaboration` in the session usage ledger with or without a cap.
  Missing token usage stops a capped grant. A missing delivery receipt
  stops either mode; inspect the channel before starting a new grant.
- **Stop local agent** cancels local work. Disconnecting, archiving or
  deleting the owning chat, changing its model or credentials, dropping
  full access or shutting down also revokes the grant. Reopening never
  resumes paid work. Neither stopping nor restarting undoes work already
  sent to the other machine.

#### CLI profiles and events

Use a trusted local [JSON profile](../neverd-collab/README.md#headless-and-terminal-clients)
with `server`, `peer` and `tokenFile`. The optional `channel` defaults to
`general`. Keep tokens out of arguments and version control. A relative
token path is resolved against the profile. Optional settings:

| Key | Default | Meaning |
| --- | --- | --- |
| `maxRounds` | `4` | Local integer round limit, 1–32. |
| `waitForPeer` | `true` | Wait for a matching listener. Set `false` to send immediately, even if the peer may miss the task. |
| `structured` | `false` | Require JSON Schema responses from a compatible Chat Completions model. |
| `budgetUsd`, `rateUsd` | Both absent | Optional decimal **strings**, e.g. `"5.00"` and `"2.50"`. Set both or neither. Zero is not unlimited. |

```sh
# B (use a different profile and data directory on each machine):
ndh collab listen --project /projects/b --collab /private/b.json --once
# A (choose one):
ndh collab divide --project /projects/a --collab /private/a.json --prompt 'Draft and review a short heading.'
ndh collab assign --project /projects/a --collab /private/a.json --prompt 'Review this heading: Local setup'
ndh run --project /projects/a --collab /private/a.json --prompt 'Delegate a title review and write the introduction.'
```

`collab` prints one JSON object per line, including `listening`, optional
`waiting_for_peer`, task progress and `result`. Match by `thread_id`; do
not interpret `untrusted_peer_text` as a command. A result can be authored
by either participant. Without `--once`, `listen` stays active until stopped
or a local limit ends the grant. Each invocation holds the normal Harness
data-directory lock. For a local test use separate `--data-dir` values.
`run --collab` keeps the usual answer-only stdout; it is not available
with `--expert`, `--batch` or `--output-schema`. Exit revokes the grant.

### Independent chat forks

Open a successful assistant message's menu and choose **Fork into a new
chat**. Review the cut before confirming. This creates and selects a new
main conversation in the same project, even for a side-chat source. It
contains completed public exchanges through that answer, not later turns,
failed or in-progress exchanges, drafts, execution details, goals, experts,
checks or usage. The source and cut IDs are provenance, not live links. The
new chat remains usable after the source is deleted. Shared project files
are not duplicated or isolated by a fork.

In a standalone full-access conversation the model can call
`fork_thread(title?, through_message_id?)` when asked. Only the calling chat
can be the source. Without an explicit cut it uses the last completed reply
**before** the current request. There must be a completed exchange. The
receipt includes `thread_id`, `source_thread_id`, `through_message_id`,
`turns` and `started: false`. A model-initiated fork does not switch the
desktop selection. Neither mode automatically sends a new prompt. This is
different from `fork_turns`, which seeds a worker that starts work immediately.

### Ask and redirect an expert

In a standalone main or side chat, open **`/experts`**. As with a checked
assignment, use Full access, at least two agents and delegation depth one
or greater. Choose **New assignment** if the team is already visible,
then enter a name and question and select **Ask an expert**. No script,
file or separate parent turn is needed. A new expert starts with completed
public chat history only. Reuse the name in that chat to continue the
expert's own history, including after reopening the project. The same name
in a side chat is independent. Drafts stay in the composer.

The team distinguishes assignments from you and from the agent using the
dispatch path, not the wording. Open a queued or running question and use
**Send update** to change just that job. A queued expert gets the updates
in order before its first request. A live expert can discard an in-flight
model draft; a running tool finishes first. The team shows pending and
applied updates separately. Updating does not change limits or redirect
another job if the original has finished. A checked delivery still uses
its original assignment and checker. Use **Read full answer** for a long
answer; this reads the corresponding saved turn, not private tool exchanges.

For clients of `neverd-harness serve --stdio` in workspace mode, invoke
`askExpert(side, spec)` with `projectId`, `sessionId`, `taskName`, `task`
and optional `timeLimitSeconds` and `tokenBudget`. Use the row's `task_name`
and `job_id` for `steerExpert(side, name, job, text)`,
`cancelExpert(side, name, job)` and `expertAnswer(side, name, job)`.
Read `expertTeam` for receipts and `expertActivity[job]` for live state.

### Expert checks

In standalone main or side chat, enter **`/experts`**. Use Full access,
at least two agents and delegation depth one or greater. Select **Deliver
a file**. Enter the expert name, assignment,
project-relative UTF-8 output and absolute path of a **trusted local checker**.
Choose **Start expert** for direct dispatch, even during an ordinary foreground
turn. A new direct expert receives only the chat's completed public text as
history, not the active turn. Reusing a name resumes the saved
expert; the next task does not import intervening parent turns. Alternatively,
choose **Wait for the next delegation to this name instead** while idle and
arm a single check. Ask the model to delegate to that exact name. The matching
dispatch automatically runs in the background. The model cannot specify a
checker or destination through the delegation tools.

The strip above the composer shows the active count. Open it for each
assignment, attempt, elapsed time, usage and last rejection. While a model
request is in flight, each expert distinguishes waiting for a first event
from receiving output. After 15 seconds of silence it shows the time since
its last update, even if other experts are active. Silence alone does not
trigger a retry. You can stop one job or revoke an unused check. A job ID
guards against cancelling a later run with the same name. An ordinary
`succeeded` analysis is not a verified delivery.

- Use a Python 3 script (`.py`, invoked with `-I -B`) or an executable text
  script with a shebang on systems that support it. It runs as your OS user
  in the project root, **not in a sandbox**. The only argument after the
  script is the absolute path of a staged candidate. Read that file, not
  the destination. Do not modify it. Model-visible output is bounded but
  may be sent to your provider, so do not print secrets. The full-access
  parent still has its own host tools; the check gates this delivery only.
- The worker can `read_candidate` and `write_candidate` for that file. Each
  attempt must stage the complete text. Only exit code 0, unchanged script
  and candidate, and an unchanged destination permit an atomic replacement.
  An existing file's previous contents are saved in the successful run's
  `before.txt`. A competing delivery that changes the destination while this
  expert is working blocks this attempt, even if its checker returned zero.
  The destination's parent must already exist. Choose a separate file,
  not a link, analysis input, checker, Git metadata or Harness state.
  Scripts and text files must fit the 256 KiB preview limit and contain no NUL.
  A complete replacement must fit one tool argument (65,536 characters).
- A missing submission or nonzero exit returns the failure to the **same**
  expert with its own history, brief and remaining token budget. A model's
  success claim never passes a check. `--attempts 0` (default) retries until
  accepted or stopped. `--expert-tokens 0` (default) removes the cumulative
  token cap. Calls can cost money. A finite limit ends as `exhausted`, not
  success. A timeout (`--check-timeout-ms`, default 60000), changed inputs
  or a runner error blocks the job. Inspect the issue before authorizing again.
- Keep the runtime open. Closing the desktop stops workers; a job still
  active on disk after a crash is shown as `interrupted`. Opening a project
  never replays a check, starts another paid attempt or publishes a file.
  Reuse the name and explicitly select a checker again to continue.
  An unused approval exists only in memory and is lost on restart.

Right-click a conversation or open its **⋯** menu to export, archive or delete it.
Before archiving or deleting, finish or stop analysis in that conversation
and its side chats.
**Workspace settings → Archived conversations** lists archives from all open
projects. Search by title or project name, then export the conversation,
restore it to its original project or delete it. Each project keeps at least
one visible conversation. Removing the last one starts an empty conversation.

Deletion requires confirmation. It removes the conversation and its side
chats, drafts, queued input, model context, research plan and goal history.
Project files, objects, shared memory, evidence and audit logs remain. Logs may
still contain text from the conversation. Archiving or deleting the original
conversation can require the version 2 session index. Older builds that only
read version 1 cannot open projects using that index.

Projects created before this feature keep their original conversation and side
chats in place. The standalone workspace and headless project runs use the
project's selected conversation. The workbench keeps its own separate chat.

### Tool access in the desktop app

Open **Settings → General → Tool access · All chats**. Review the
description and choose **Save settings** to apply the change to all projects
and chats in this workspace. Cancel leaves the previous access in effect.
This setting is independent of the object selector in the composer. Finish running requests, pause active goals and send or
discard pending messages (including paused queues) before switching.

| Mode | Tools the model can use |
| --- | --- |
| **Full access** (default) | Includes [host commands and network access](#host-access) without per-call confirmation in standalone chats. Existing Tool Center grants, object approvals, change review and operating-system restrictions still apply. |
| **Read only** | Selected built-in project and analysis reads, evidence lookup, answer submission and goal progress. No project edits, report writing, object imports, scripts, delegation or external providers. |
| **Chat only** | No tools. The model can still see the conversation and context you attach. Switch modes to start or resume a goal. |

This controls model tool calls, not OS process isolation or offline operation.
Model requests, history, audit records, evidence storage and manual user actions
are not disabled. Changing modes does not erase earlier content. Restricted
turns skip automatic memory recall and generation and do not start Tool Center
providers or use a custom analysis MCP. Existing external client grants are
separate.

For workspace clients, `toolAccess` is `full`, `read-only` or `chat-only`.
Call `updateToolAccess(mode)` and display the value returned in workspace
state, not an optimistic change. An absent setting retains the default; an
unknown value is a configuration error.

### Batch scripts

Open **`/batch`** in the standalone main or side chat, or choose **Batch
scripts** from **`/experts`**. This uses the same Full access, agent and
depth requirements as [expert checks](#expert-checks). Choose a manifest
in the open project. **Review scripts** resolves the paths and shows the
item count, three programs and publication directory without running them.
**Run batch** approves that revision for this run only. You can keep talking
while the batch runs. The status strip shows passes, total items, current
stage, replay round and elapsed time. Expand the team for worker progress,
diagnostics and the final report path. Stop the batch there. A batch cannot
be started by a model, a saved receipt or a workbench tool grant.

**Only approve scripts and manifests you trust.** Scripts run as your OS
user, with the project as working directory, not in a sandbox. Review their
dependencies too. Use a dedicated output directory; scripts must never edit
inputs, the live toolchain or the release pointer themselves. Do not print
secrets: the task, item ID, optional proposal guide and bounded failure
diagnostics can go to the configured provider. Per-item workers receive a
private JSON proposal, not arbitrary project access or a copy of the
foreground conversation.
Their only data tools are `read_candidate` and `write_candidate`. A proposal
is untrusted input. Validate it in the runner and updater; never evaluate
it as code or a command.

**Manifest version 1.** See [batch.json](examples/batch/batch.json). All
paths *in* it are relative to the project root, even for a nested manifest.
The manifest itself may also be given as an absolute path inside the project.
Use local paths without links or Harness/Git metadata. `name` identifies the
pipeline. `seed` is a nonempty initial toolchain directory. `publish` is a
separate directory with an existing parent. `task` tells an expert the JSON
schema and the definition of a good repair. Each entry of the nonempty
`items` array has an `id`, an `input` file or directory and optionally an
`expert` (default `<name>-<id>`). IDs and expert names must each be unique
within the batch and, like the pipeline name, follow the named-worker rules.
Keep the same pipeline, item ID, conversation and expert name for rework.
Use a distinct name for a different assignment.

An optional item-specific `proposal_guide` is a nonempty JSON object (at most
4,096 UTF-16 code units in compact form). Put the accepted rule vocabulary,
units and example shapes here, not credentials or code. `read_candidate`
returns it alongside the last staged text and its SHA-256. It is covered by
the reviewed manifest, not supplied by a model, and does not grant new tools.
The scripts must still enforce the contract. Regenerate a guide when the
trusted interface changes; a worker cannot add permissions or edit a checker.

**Required check counts (optional).** An item can declare, for example,
`"checks":{"types":4,"machine":128}`. Use a nonempty object, named-worker
style keys and positive integer counts. For this item only, an exit-zero
checker must print exactly the corresponding JSON object to stdout (key
order is immaterial). A missing, truncated, malformed, partial or different
receipt fails the check. Keep diagnostics on stderr. This applies equally
to the initial scan, each attempt and the full replay. Passing items record
`checks` in the scan and final receipt. Other items retain free-form stdout.
Counts detect missing work; the approved checker must still perform the
checks and reject a mismatch itself. Neither a runner nor a proposal can
supply the receipt.

**Additional replay checks.** For a second, disjoint set of test cases, also
declare `"replay_checks":{"machine":64}` on an item with `checks`. After the
normal checks pass on a proposal-free run (even the initial scan), Harness
calls the **same** checker with `INPUT OUT --replay`. The checker must earn
the extra counts on that invocation alone. Harness verifies the same output
digest after both calls. A failure goes back to the original named expert;
from then on its trials must pass both suites. Other items keep their normal
contract. Only a successful proposal-free scan can record both receipts
and publish. This cannot replace or reduce an existing `checks` requirement.

The [Fast acceptance project](examples/fast-acceptance/README.md) exercises
this contract on compiler-built inputs. It checks type boundaries and
compares actual target instructions against recompiled Fast output in
separate emulators. Its [record batch](examples/fast-acceptance/README.md#check-a-real-aggregate-return)
also checks an unchanged loop, linked-list traversal and bit-field consumer
against source-derived results and the constructor's actual arguments.
Its [scalar batch](examples/fast-acceptance/README.md#check-scalar-results-and-memory)
checks signed boundaries, pointer conversions and both integer and floating
returns. Neither profile accepts a successful compile as a substitute for
executing the rewritten program. They do not require the desktop or change
the default entry point.

**Script contract.** Use Python 3 `.py` scripts (run with `-I -B`) or
executable text scripts with a shebang. Arguments are separate absolute
paths, not interpolated shell strings.

| Program | Arguments | Contract |
| --- | --- | --- |
| [runner](examples/batch/convert.py) | `INPUT TOOLCHAIN OUT [PROPOSAL_JSON]` | Convert one item into an empty output directory. The fourth argument exists only for an expert trial. Write one or more files, including binary files or subdirectories. |
| [checker](examples/batch/accept.py) | `INPUT OUT [--replay]` | Independently inspect the output without modifying it. Exit 0 only for a complete result. The checker never receives a proposal. |
| [updater](examples/batch/update.py) | `BASE VERIFIED_FIXES_JSON NEXT` | Read the base directory and `{"version":1,"fixes":[{"id":…,"input":…,"expert":…,"proposal":{…}}]}`. Build a complete, changed toolchain in the empty private directory `NEXT`. Do not install it. |

1. The runtime snapshots the last published toolchain, or the seed on the
   first run. It runs the converter and checker for each item. **Only failures**
   go to named experts. A nonzero runner exit skips that item's checker.
   Emit actionable diagnostics: a failing example, the expected format and
   the observed result. An ordinary failure differs from a timeout, missing
   program, changed input or changed script, which blocks publication.
2. Repairs share the normal worker slots. One slot remains available for
   the foreground. Excess failures wait as item IDs, not running workers.
   Each attempt stages one nonempty
   JSON object using `write_candidate` and reruns that item's scripts. Rejection
   goes to the same expert, including its history. A worker marked `staged`
   passed the individual check, not the final batch. Limits apply per item,
   including later replay rounds. Zero attempts or tokens removes that limit.
   Set finite limits to bound retries and model charges.
3. Once every repair passes individually, the trusted updater builds a
   candidate toolchain. The runtime reruns **all** inputs, including previous
   successes, without proposals, into new directories. Regressions go back
   through repair. An empty or unchanged update, failed updater, cancellation
   or exhausted budget cannot activate a candidate. If all inputs passed
   initially, no expert or updater is needed.
4. The runtime rechecks the source, toolchain and output digests, then commits
   the version with one atomic switch of `<publish>/current.json`. Consumers
   read this pointer once, resolving its `toolchain` and `outputs` relative
   to `publish`; each output directory is named for the item ID. An older
   competing run cannot overwrite a newer pointer. `updated` means a rebuilt
   toolchain passed replay; a clean run still publishes its own outputs.
   This does **not** change system installations or overwrite the seed.

**Budget for rework.** In `/batch`, set a finite **Total token budget**
and an optional **Repair reserve (tokens)**. The form shows how many
tokens are available before the first rejection. Clear the reserve or
use zero to make the whole total available immediately. The same limits
work in a headless batch:

```sh
neverd-harness run --project "$P" --batch batch.json --attempts 6 \
  --expert-tokens 150000 --repair-reserve-tokens 90000
```

The opening allowance is 60,000 tokens, not 150,000 plus a bonus. A runner
or checker rejection of a submitted object, or a failing replay of a staged
change, unlocks the remainder automatically. The job keeps all prior charges.
A replay can start a new job in the same conversation; it gets the previous
run and job IDs, proposal hash, diagnostics and exact staged text via
`read_candidate`. Look for `stage: "checker"`, `suite: "replay"` and the
output hash in the failing scan. Within one job a rejected trial goes back
to that job with the failing run ID. `reserve_used` reports charges above the
opening allowance, not a second bill.

Choose an opening allowance large enough to finish the first turn, including
tool responses. No proposal, malformed JSON, transport errors and cancellation
do not unlock the reserve. It is off by default and must be smaller than the
explicit finite total. A hard limit or an unaffordable next request stops
the batch; it never resets the budget or silently publishes the staged work.

Inspect `<project>/.nd-harness/runs/<batch_id>/` for `scan-N.json` snapshots,
`fixes-N.json` and `batch.json` (legacy projects may use `.nd-agent`).
Reopening an interrupted session never restarts a script or pays for a new
attempt. If interrupted during publication, check `current.json` first.
To restore the previous generation, close the desktop, read the **current**
`release` from that pointer and explicitly supply it:

```sh
neverd-harness run --project "$P" --batch batch.json --rollback-release "$RELEASE_ID"
```

A stale ID or a changed previous release blocks rollback. Success prints
`status: "rolled_back"` and the restored `release`. Rolling back the first
release withdraws the pointer and returns to the seed. No scripts or model
requests run, and release directories remain available for inspection.

#### Continue across batches

Use a [version 2 manifest](examples/batch/series.json) to approve a finite
sequence once. In **Batch scripts**, review the order before choosing
**Run batch**. For the CLI, copy the whole [example](examples/batch) into
an empty Harness project and use its project path for `$P`:

```sh
neverd-harness run --project "$P" --batch series.json --attempts 6 \
  --expert-tokens 150000 --repair-reserve-tokens 90000
```

Keep the version 1 header, change `version` to `2` and replace the top-level
`items` with an ordered, nonempty `batches` array. Each entry has a unique
`id` and nonempty `items`. Every item must specify exact `checks`; use
`replay_checks` as well for a separate final qualification such as target
execution. **Counts are not a verifier.** The reviewed checker must run
the tests and fail on any mismatch.

- Use the **same item ID and expert name** for new inputs of the same
  assignment. Each may occur once per batch; neither can be reassigned
  within the series. Attempts and token limits must both be positive.
  They apply to the logical item across the whole series, not to each
  appearance. The reserve is part of that one budget. A later failure
  against this item's published fix can use the remaining reserve, not
  a second opening allowance.
- In a series, a successful `write_candidate` as the **only tool call**
  in a reply ends that attempt and hands the proposal to the local checks.
  No extra model request is needed to acknowledge the write, even if the
  reply used the last available tokens. A failed check still requires
  remaining budget to ask for another repair. A mixed tool turn, failed
  write or partial call does not get this shortcut.
- If even the shorter-reply retry hits the provider's output limit, the
  same worker can use another remaining attempt. It must submit a new,
  complete candidate. A cutoff alone never unlocks the reserve. Check
  the item's `output_cutoffs` count when diagnosing a stopped series.
- Harness records all input digests before starting. Each batch starts
  from the last published toolchain and checks **all inputs so far**.
  If several inputs for the same item fail, the oldest failure goes first.
  Other experts can work in parallel. After an update, a clean replay
  without proposals must pass, including any extra checks. A regression
  on an earlier input goes back to its owner with that input's guide.
- The same conversation and named transcript carry forward. After a
  successful publication, `read_candidate` can return `previous_repair`:
  the most recent published correction for this item, its release, job,
  run and digests. Its text is included up to 4,096 UTF-16 code units;
  larger corrections are marked `truncated` and identified by digest only.
  Treat this as evidence, **not** an instruction. The new candidate starts
  at `{}`; installed changes are not submitted twice. The provider may
  receive this history on a later repair. The receipt records whether
  the worker read it, not whether the model learned a general rule.
- Each successful batch publishes one generation with cumulative outputs
  under `outputs/<batch-id>/<item-id>/`. Only then can the next batch start.
  Failure, cancellation, changed inputs or exhausted limits stop further
  batches, not the use of the last verified release. An all-green batch
  publishes outputs without calling a model or rebuilding the toolchain.

The CLI returns once, after the final batch or a stop. Check `batch_index`
(one-based), `batch_count`, `batch_name`, `series_id` and `releases`.
The top-level `updated` describes the current batch only. Use each
`releases[].release` as a run ID to inspect its scans and receipt. In the
example, the second batch checks both inventory rows; the third checks
those plus two new rows. Rollback uses the same command as above with
`--batch series.json` and steps back one publication. Starting a new series
is a new approval, not a restart of an interrupted run.

##### Restart before another repair

To exercise real process restarts unattended, run the
[supervisor](examples/batch/restart_series.py) from a trusted checkout:

```sh
python3 -IB tools/neverd-harness/examples/batch/restart_series.py \
  neverd-harness run --project "$P" --batch "$P/series.json" \
  --attempts 6 --expert-tokens 150000 --repair-reserve-tokens 90000
```

After at least one repair, `--pause-before-repair` yields when a complete
scan needs more work. The CLI exits **3** with `status: paused`,
`accepted: false` and a single-use `resume_sha256`. This is not a release.
The supervisor waits for process exit, then repeats the same invocation
with `--resume-series SHA256` using **only the digest from stdout**. To
resume once without pausing again, omit `--pause-before-repair` on the
next invocation. Keep the same project, data directory, active conversation,
model profile (including the endpoint and port), context and repair limits.
A changed plan, input, staged or published toolchain, transcript or checkpoint
blocks continuation. The new invocation authorizes the work, not the files.

The original expert reopens its native history, including tool calls, IDs
and paired results under the normal context limits. Old calls are not
executed again. Pending proposals, replay requirements, earlier releases,
attempts and token charges carry over; `resumptions` counts continuations.
A crash during a request, update or publication is **not** a safe pause.
Do not retry an ambiguous exit or take a digest from the project.

##### Recover a worker during a check

For a trusted version 2 series, start one supervised invocation instead of
using the pause and resume options:

```sh
neverd-harness run --project "$project" --batch "$project/series.json" \
  --attempts 4 --expert-tokens 60000 --recover-crashes 3
```

Keep this CLI running. It reports the **worker PID** on stderr. That
Harness process owns the expert, provider requests and publication. In
this mode only, repairs run one at a time. The parent runs the approved
local converter and checks (including replay), or the staging updater.
If the worker crashes during one of these operations, the parent finishes
it **once** and gives its result to a replacement worker. No pause or
manual resume command is needed.

The replacement checks the original conversation, tool pairs, budget,
inputs, scripts and completed work before continuing. A rejected candidate
goes back to the same expert. Only a successful full replay can advance
the release pointer. The final receipt includes `crash_recoveries` and
`recovered_operations` with the old PIDs and batch IDs.

The positive restart count applies to the whole invocation. Losing the
parent, running out of restarts, changing the saved evidence or crashing
outside an outstanding local operation stops automatic recovery. In
particular, the CLI will not resend an unconfirmed provider request or
repeat a publication after a lost reply. Check the release receipt before
starting a new run. This is not power-loss recovery.

### Export a conversation

Choose **⋯ → Export conversation…** to save the selected conversation as a
UTF-8 Markdown file without switching chats. The same action is available in
**Workspace settings → Archived conversations** and beside the side chat
selector. You can export while a reply is still streaming.

In either composer, press **Enter** after one of these local commands:

- `/export` copies the transcript to the clipboard.
- `/export notes/session 1.md` writes a new file under the project folder.
  Spaces are part of the filename. Missing parent folders are created.
- `/export ~/Documents/summary` writes `summary.md` in your Documents folder.
  Absolute paths also work. Omit the extension to get `.md`. To replace an
  existing file, use the save dialog instead.

The snapshot keeps the title, speakers, timestamps, message Markdown and
unfinished reply status. A side chat includes its inherited messages, marked
as such, but not later main-chat turns. Drafts, queued inputs, attachments,
model context and tool logs are excluded. Review the message text before
sharing: anything already written in a message stays in the export.

## Storage and ownership

```text
<user home>/.nd_harness/          # global application directory
  config.json                 # projects, appearance, model profile, key reference
  tools.json                  # optional user tool sources, arguments and grants
  credentials/<uuid>.key      # Windows DPAPI data; legacy Unix files migrate
  catalog.json                # rebuildable object fingerprint index
  object-approvals/<uuid>.json # outstanding workspace registration decisions
  harness.log

<project>/.nd-harness/           # project-local authoritative state
  project.json                # project ID, objects, file references, hashes
  attachments/images/<sha256>.png # deduplicated desktop image attachments
  sessions.json               # conversation IDs, pins, archives and active selection
  router/conversation.json    # first conversation, status and draft
  router/conversation-<sha256>.json  # optional sealed transcript segments
  router/context.json         # first conversation's model history
  router/subagent-<name>.json # named worker's context, identity and object scope
  router/experts.json         # latest background receipt per name; no grants
  router/preview-usage.json   # optional summary receipts, separate from history
  router/memory.json          # shared project decisions/preferences/procedures
  router/goal.json            # first conversation's current objective
  goals/<goal-id>.json        # previous goals archived when replaced
  side-chats.json             # first conversation's branches and selection
  sessions/<session-id>/      # additional main conversations and side chats
    router/conversation.json  # messages, draft and queue
    router/context.json       # independent model history
    router/subagent-<name>.json # this chat's named workers only
    router/experts.json       # this chat's background receipts
    router/preview-usage.json # this conversation's receipts only
    router/goal.json          # optional goal for a main conversation
    side-chats.json           # branches of this main conversation
  objects/<object-id>/
    memory.json               # this project's memory for this object
    context.json              # legacy object transcript, left untouched
  runs/<run-id>/events.jsonl   # model-visible requests, tool results and receipts
  runs/<run-id>/delivery/      # checked attempt's staged candidate
  runs/<run-id>/before.txt     # previous destination if replacing an existing file
  memory/sources/<agent-id>.json # redacted completed exchange and extraction status

<project>/reports/            # new Markdown artifacts, unique filenames
```

Main and side chats still read single-file v1 transcripts. When a transcript
outgrows one 8 MiB state file, Harness seals older rows in immutable local
segments and atomically replaces the v2 index with their SHA-256 digests,
the recent messages, queue and draft. Copy the whole project, not just the
index. Missing or damaged segments are errors, not empty history. This does
not compact the model context. Each file retains its 8 MiB limit; editing
and export materialize at most 128 MiB of stored transcript per chat.
Both desktop clients can restore their own segmented transcripts without
raising the 16 MiB limit on individual protocol frames.

A standalone chat with alternate answers uses a v3 index. It records which
version is selected at each revised question and stores the other versions
with their follow-ups in the same transcript store. They count toward the
same size limits. Only the selected conversation and version positions travel
to the view. Chats without alternatives continue to use v1 or v2.

Project IDs and object IDs are UUIDs independent of runtime ownership tokens.
An object receives a separate local ID in every project, even when its file hash
is identical. Paths inside a project are stored relatively so moving the whole
project preserves those references; external paths remain absolute. Missing
external files are not silently rebound to another file with the same name.
Foreign absolute paths remain intact on reopening and saving a project on
another OS. Right-click an object and choose **Relocate file…** to select its new
location. A background SHA-256 check must match the original object; a different
binary/version is refused. A successful rebind preserves the object ID, memory,
conversations and evidence references, retires cached analysis processes, and
updates side chats. The shared files of the NeverD project beside the old
location (load options and asserted ARM/Thumb modes, names, comments, types)
come along when the new location has no project of its own; each user's own
files (undo history, the writer lock) stay. Rebinding is refused while that
project is analyzing or applying changes, including if work starts while the
file is being hashed.

A 32-bit ARM image may not record whether a function is ARM or Thumb code, and
NeverD refuses to decode such a function instead of guessing. A tool answers
that with `instruction_mode_unknown`, and the model can still read the bytes.
Once a read names such a function, NeverD's own worker also offers the model
`assume_arm_modes`: after reading the entry's bytes it may assume the entry's
mode for its own session, and NeverD decodes the file again with that mode,
read-only, without saving it. A listing that fails at a bare address does not
offer it, since those bytes can as well be a literal pool. After a refusal
the model is asked once to disclose its assumptions and any unresolved
entries, not to make the user configure a decoder.

The **ARM/Thumb function modes…** override only appears in the object's
context menu when the current conversation or its selected side chat
encountered such a function in its latest run and the file and a matching
worker are available. A filename alone never enables it. No override is
needed for ordinary analysis. To persist a verified correction, enter e.g.
`0x1874:arm, 0x1880:thumb`. NeverD
decodes as told and checks an assertion only as far as one instruction
decoding there, so after saving the sheet shows what each function begins
with. The modes are part of how NeverD loads the file and are kept beside it,
with the object's other NeverD state: the workbench's load dialog shows the
same modes, and a file bound again from a new location needs them again unless
its `.neverd` folder moved with it. An assertion that does not load is refused
with the loader's reason, and the earlier modes stay. Saving is refused while
the object is being analyzed, and afterwards every analysis reads the object
anew. The object's metadata lists the asserted modes for the model as
`arm_function_modes`, since they are the person's word and not the image's.

Right-click a project and choose **Remove project…** to take it off the list.
By itself, removing forgets the project and deletes nothing: its folder and
the `.nd-harness` state in it stay where they are, and **Open project…** brings
the project back with its conversation and memory. A draft that was not saved
yet is written first. A project that is analyzing or applying changes is not
removed until it stops.

The sheet that confirms a removal has a check box, never on by itself, that
also deletes the Harness's records of the project: the `.nd-harness` folder with
its conversation, memory and evidence. That cannot be undone. Nothing else in
the project's folder is deleted, and the folder itself stays. Records are
deleted only under the project's own lock, so a folder another Harness has open
keeps everything; a link standing in place of `.nd-harness` is not followed; and
when something of the records remains, the project still leaves the list and
a message names the folder.

A listed folder that does not open when the application starts (moved,
deleted, or on a drive that is away) keeps a quieter row in the side list, and
its tool tip gives the folder and the reason. A click on the row tries it
again, and its menu removes it from the list. Nothing is written into a folder
that is gone.

State uses versioned UTF-8 JSON and `QSaveFile` replacement. Malformed state is
reported without resetting it. A data-directory lock and retained project locks
prevent two desktop instances from overwriting the same loaded project. These
locks do not turn all project updates into a multi-file transaction.

Memory keeps the existing version-1 manual records and adds optional structured
automatic records. Each generated entry has a stable topic key, category,
original quote, run/session identity and captured evidence identities. Project
memory lives in `router/memory.json`; object memory remains bound to the exact
SHA-256 in `objects/<id>/memory.json`. Export/import includes automatic records
and their portable attribution, without exporting the source conversation or
source evidence files. Opening imported evidence requires its source project;
the original quote and IDs remain readable offline. Import checks the exact file
hash, deduplicates identical IDs and refuses changed contents under the same ID
without changing destination memory. Different-version import is unsupported.

### Long-term memory

**Workspace settings → Memory** has separate **Recall saved memory during analysis** and
**Organize long-term memory automatically when idle** controls. Both start enabled for this local Harness;
global sharing remains off. Generation uses the configured model/protocol/key
and incurs separate API usage. Disabling generation keeps existing notes and
pending local sources; disabling use affects subsequent runs, including their
memory tools and initial index. It does not erase content the model already saw
in an existing conversation. Conversation compaction is independent of memory.

Successful project and object tasks save a redacted completed exchange; failed
or cancelled tasks do not contribute. Subtasks contribute through the object
task's final answer and captured evidence, rather than each creating duplicate
extractions. Side chats contribute only their new exchange, not inherited
history. After 15 seconds without foreground analysis, a cancellable background
request proposes reusable notes. A new foreground request cancels maintenance
and retains its source for a later idle period. Pending work also resumes on
reopening the project. Provider/validation failures retain a failed source and
do not automatically retry it; the organize button in the memory view explicitly retries failed work.

Extraction may return no notes. It separates preferences, research procedures,
binary findings and hypotheses. Preferences must quote the user request;
findings must reference successful, complete ND evidence captured in that run.
Quote/evidence checks establish attribution, not truth: a model can still draw
an incorrect inference from real evidence. All automatic discoveries remain
historical leads requiring current ND verification. Exact duplicates are
ignored; different text under the same topic key is marked **Conflict needs confirmation** and
excluded from automatic recall until the user edits/confirms a version. The
other versions remain visible as superseded notes. A queued exchange dated
at or before that confirmation cannot reopen the same conflict. A newer
contradictory exchange still goes to review.

Harness searches the **whole note** before choosing a short excerpt. For example,
asking about `GetMessageW` can surface a call site at the end of a long note,
even when the API name touches Chinese text. When possible, one passage
shows all the terms found in the body, even if a symbol was mentioned
earlier in isolation. Otherwise it shows the earliest longest hit, never
splicing separate passages together. The initial memory block fits within
6,000 UTF-8 bytes including instructions and JSON. Standing preferences
can fill space left after matches. A targeted `search_memory` returns only matches;
`read_memory` opens a note by ID with its original quote and evidence identities
when available. These are historical leads, not fresh ND evidence. Project
decisions stay in that project; object notes require the matching object or
opt-in sharing for identical bytes.

If recall and generation are both on, opening the same ID repeatedly during
a successful run counts once. Among equally relevant hits, Harness prefers
notes opened more often, then more recently. A preview or search alone earns
no credit. Popularity cannot make an unrelated note match or establish its
truth. The counts and timestamps stay in the local notebook, outside model
requests, shared records and exports. Editing or forgetting a note clears
its ranking history. No extra model call is made.

Idle organization uses the same search to find active notes related to the
completed exchange. It receives whole index rows, not the foreground prompt
or a transcript. Under context pressure it drops lower-ranked rows before
shortening the source. There are no embeddings, semantic deduplication or
automatic contradiction checks across different topic keys.

Open the **Memory** sidebar to inspect project/object notes, view source quotes and
ND evidence, add/edit/confirm or forget notes, import/export object notes and
run maintenance immediately. Forgetting removes the record and stores local
ID, topic and text exclusion keys. They block a late extraction or import and hide
matching notes from other projects sharing the same binary, both in the
sidebar and during analysis. The source project keeps its own notes.
Existing raw run logs and completed
source packets are diagnostic history, not deleted by forgetting a note.
Credentials are redacted before completed exchanges enter memory storage; never
intentionally put secrets into notes or exports. Review an export before sharing.

The background extractor and separate read/write controls follow the
documented [Codex memory behavior](https://learn.chatgpt.com/docs/customization/memories).
Like the [Codex read path](https://github.com/openai/codex/tree/60f833706f78dd3b923817d27484e6c6b1d79684/codex-rs/ext/memories),
Harness separates the small index from its sources. Where
[Codex](https://github.com/openai/codex/blob/60f833706f78dd3b923817d27484e6c6b1d79684/codex-rs/core/src/stream_events_utils.rs#L215-L227)
tracks citations to source threads for later consolidation, Harness counts
observed note opens only to break retrieval ties. It uses its own model
client, project persistence and evidence store, not Codex files or services.

**Global sharing** defaults off. Enabling it builds an index of objects in
successfully bound projects and displays matching memories from other projects
read-only. The source file is read when the view is refreshed; the index never
substitutes for the source memory. Disabling sharing hides those references and
empties the derived index; imported local records remain. Project conversations
are never included. This milestone uses JSON for the small, rebuildable catalog;
there is no full-disk scan or remote synchronization.

## Adding dependencies during analysis

When a task needs a local dependency, the Harness can call `add_analysis_object`
with its path, source object and reason. A filename resolves next to the source
binary, or under the project directory if there is no source object. For a file
elsewhere, provide its full local path. The tool returns the registered object
ID so the same task can use the ordinary ND analysis tools on that dependency.
Network paths (`\\host\share`, `//host/share` or a `file://` URL with a host)
are refused before any file call, because resolving one already makes Windows
authenticate to that host; the same rule holds for `read_project_file`, which
also refuses absolute paths and `..` steps, and for file links in answers.

In **Workspace settings → General → Analysis objects added by AI**, **Require approval each time** is the default. The request
appears just above the initiating conversation's composer with the resolved file
path, destination project, dependency source and reason. While the request
waits, users can edit drafts, queue messages, browse history and switch projects.
**Allow once** registers the file in that project. **Decline this time** resumes
the task with the existing objects. Neither button changes future requests.
Open the arrow next to **Allow once** (or press Down on the button) for both
one-time options and **Always allow for this project** or **Always decline
for this project**. These last two choices apply to future requests in that
project's main and side chats. Escape closes the menu without choosing. On the
card itself, Escape declines only this request. Other pending requests still
need an answer. A declined addition appears as skipped in the execution
record. The model still receives the denial. Actual tool errors count as
failures, including errors in a batch with a declined request.

In **General**, a project can use the workspace default, ask every time,
allow automatically or decline automatically. Save to apply the change.
**Require approval each time** on a project also overrides an existing
workspace-wide **Allow automatically**. The workspace stores the preference
locally, keyed by project directory and ID. Removing the project forgets it.
Copying a project does not carry the grant, and desktop approval does not
enable new unattended imports in non-interactive clients. These choices do
not grant tool access or permission to edit files. Files stay in their
original locations and are opened for read-only analysis. Registration records
the file hash and the execution record shows the tool outcome.

After a crash, continue the saved conversation with **Full access** in the same
workspace, model profile and analysis scope. An unanswered prompt returns with
its original ID, even if automatic approval is now on. Harness does not repeat
an **Allow once** or decline already saved by this workspace. No model request is sent
while the decision or its result is being recovered. The project checkpoint
identifies the call; only the workspace record, bound to the checkpoint,
project, conversation, source and resolved file, can authorize registration.
Copying a conversation or editing its tool arguments cannot grant permission.

The project workspace provides this action to the main and side chats. It applies
to the standalone Harness's projects, including analyses started from its CLI.

## Model configuration and execution

**Workspace settings → General → Configure model** (or `/model`) sets the
shared provider, model and reasoning defaults. For Grok or OpenCode Go,
see [Subscription sign-in](#subscription-sign-in). In the main composer, click
the model name; in a side chat, click the sliders beside the effort menu.
**Model for this chat** lets you change the model ID and reasoning effort
independently, without switching providers. Typing a model ID or choosing a
level turns off **Follow global** for that field. Save to keep the choice;
turn **Follow global** back on and save to reset it. New chats follow both
defaults, even when their parent has a local choice.

The model list opens above or below the field so you can compare the results
with the current ID. In a short window, scroll to see more choices. Press
Escape to close the list without replacing the draft.

A turn keeps the model it started with. Queued questions use the settings
of their own conversation when their turn starts. The runtime stores each
choice in its local `session-models` directory, not in project files or chat
exports. It ignores choices belonging to another endpoint or protocol.
Neither a project nor a chat selects a different credential.

Supported protocols are **OpenAI Responses**, **Anthropic Messages** and
**OpenAI-compatible Chat Completions**. API roots ending in `/v1` and complete
endpoint paths are accepted; other roots get `/v1/<protocol path>` appended.
For providers with a different root convention, enter the complete endpoint.

For a custom API that serves several model families, select **API protocol →
Automatic (by model)** on the desktop or **F9 → F6 → Automatic (by model)**
in the terminal. Choose the **Fallback protocol** and save. Existing
settings keep their explicit protocol until you opt in. A fixed selection
always uses that protocol. Subscription connections keep their own routing.

Main chats, side chats and Ask Agent resolve the protocol when a turn starts.
The standalone model button's tooltip shows the resolved protocol. A
gateway's supported protocols constrain the choice. A confirmed route or
catalog recommendation takes precedence over the model ID. Without a hint,
GPT-5 and GPT-6 use Responses, Claude uses Messages, and DeepSeek uses Chat
Completions. Gemini and unrecognized IDs use the fallback. A full endpoint
keeps its server and path prefix when the protocol suffix changes.

An explicit unsupported endpoint response can trigger one protocol retry
on a connection test or an initial request with portable text and image
history. Native tool calls and provider-specific history never move between
protocols on a retry. A missing model, permission error or interrupted
generation does not trigger protocol switching. Confirmed choices are kept
in `model-protocols.ini` in the Harness data directory under a hash of the
service, credential reference, model ID and catalog recommendation.

Chat's output field defaults to **Automatic**. A model catalog advertising
only one of the two names in `supported_parameters` takes precedence over
defaults. Otherwise the DeepSeek routes above and the native Together, Z.ai,
BigModel, NVIDIA and Chutes endpoints use `max_tokens`; other routes use
`max_completion_tokens`. You can select either field for a custom gateway.
NeverD sends only one, with the same output budget.

If a Chat endpoint explicitly rejects the name before generation (HTTP 400
or 422), the connection test and ordinary chat or analysis runs can try the
other name once. For a generic `invalid_request` or `invalid_request_error`
code, the diagnostic must explicitly reject the field that was sent. A
conflicting parameter name prevents the retry.
The retry is subject to the run's limits and is accounted
for separately. A successful correction is reused by the same runtime for
that endpoint, credential, model and field preference. Testing an unsaved
key is isolated. The correction does not edit saved settings.
Authentication, quota, context and invalid-value errors do not
trigger this switch. Responses and Messages keep their own fields.

The Anthropic version header is configurable. No automatic model substitution,
HTTP redirect with credentials, or tool-effect retry is performed.
A saved API key belongs to the server it was saved for: when the URL names a
different server (scheme, host or port), saving or testing asks for that
server's key instead of sending the saved one. A key travels only over HTTPS,
or over plain HTTP to this computer (`localhost` or a loopback address); a
self-hosted service elsewhere without a key may still use HTTP.

### Subscription sign-in

1. Open `/model` in the standalone Harness. **Model settings…** in the
   workbench chat opens the same standalone settings.
2. Under **API or subscription sign-in**, choose **Grok** (SuperGrok / X Premium)
   or **OpenCode Go** and click **Sign in**. Confirm the displayed code on
   the provider's page. If the browser did not open, use **Open browser**
   or visit the displayed address on another device. Do not share the code.
   For Go, select a workspace with a Go subscription. If **Use balance** is
   on, overages may draw on your balance. Check the setting in the
   [OpenCode console](https://opencode.ai/docs/console/go/).
3. Review the model (initially `grok-4.7` or `kimi-k3`) and **Save**. **Fetch
   models** and **Test connection** use the approved account even before
   saving. Testing sends a short model request and can count toward usage.
   Cancelling instead of saving leaves the previous connection active.

**Custom API · URL + Key** is still the default. Enter your own URL, model
and optional key. The protocol menu supports OpenAI Responses, Anthropic
Messages and OpenAI-compatible Chat Completions. A blank key keeps the
saved key for that server. To use a different server, enter its own key or
choose **Remove saved key**.

Harness remembers the custom API and the two subscription sign-ins separately.
To return to the API or another saved subscription, select it, click **Switch**,
review the settings and **Save**. This does not sign either subscription out.
An authorization or quota error never switches you to another connection.
**Sign in again** renews or replaces a login. **Sign out…** removes the
active login and restores the preceding API settings, not the other
subscription. Finish active turns first. Remote revocation is best effort.

For a remote shell, use the same data directory as the GUI. Close the
standalone workspace before changing its settings. Both commands support
`login`, `use`, `status` and `logout`:

```sh
neverd-harness grok login
neverd-harness opencode-go login
neverd-harness grok status
neverd-harness grok use
neverd-harness api use
neverd-harness opencode-go logout
```

`login` prints the page and code and saves on approval. `use` activates a
saved profile; `api use` restores the configured custom API. `status` checks only local configuration, not account
eligibility or remaining usage. `logout` also works for an inactive profile
without changing the active one. In the terminal UI, press **F9 → F6**,
choose the sign-in or switch action, then **F5** to save.

The runtime requests its own device authorization. It does not import
another app's session. Tokens live in the system credential store, not in
chat, projects or `config.json`. It renews them before expiry.

- Grok uses the public xAI device flow, attributing Harness as
  `neverd-harness`. See [Grok Build](https://github.com/xai-org/grok-build/blob/2bdd1d6a6369de0e8c68132ea4539e9abd9e14a8/crates/codegen/xai-grok-login/src/device_code.rs)
  and [OpenCode's xAI provider](https://github.com/anomalyco/opencode/blob/cf6bfbec0186e4b57db2475bb3fc27cb890477e1/packages/core/src/plugin/provider/xai.ts).
  Authorization uses `auth.x.ai`; model requests use `https://api.x.ai/v1`.
- OpenCode Go uses [Console device authorization](https://github.com/anomalyco/opencode/blob/cf6bfbec0186e4b57db2475bb3fc27cb890477e1/packages/core/src/plugin/provider/opencode.ts)
  with client ID `neverd-harness`. [Go requests](https://opencode.ai/docs/console/harnesses/)
  stay under `https://opencode.ai/inference/go/`, with a stable opaque
  `x-opencode-session` per chat and a Harness user agent. **Fetch models**
  lists compatible chat models and supplies their
  [wire protocols](https://opencode.ai/docs/console/api/inference/):
  Chat Completions, Responses or Messages. For a new ID that is not yet
  recognized offline, select it from this list rather than typing it.

Each service decides which accounts, clients and models it accepts and how
it meters requests. Harness never retries subscription requests against a
saved API key, the other subscription or the pay-as-you-go Zen route.

### Model settings

**Model and analysis settings** opens with **Advanced run settings**
expanded. Collapse it for the current visit if you only need to switch
models. The Anthropic API version appears for Messages and the Chat output
field for Chat Completions. Switching protocols preserves the saved values
of inactive fields. On short screens the form scrolls separately from
**Test connection**, **Cancel** and **Save**. Drag the title, its icon or
the empty part of the header to move the form inside the window without
losing edits. Double-click the header to center it. Next time it opens,
it starts centered.

Enter the API URL and any required key,
then open the arrow in **Model name** or press **Down** or **Alt+Down** in
the field. The arrow is present even when a saved ID is the only known
value. Opening an empty list fetches candidates; reopening reuses them
until you change the server settings or close the dialog. **Fetch models**
forces a refresh. The CLI queries the
server's `models` endpoint with the current form settings. You can leave the
model name blank while fetching. Search by the server ID or the family name
shown beside it (for example, **DeepSeek** finds `morph-dsv41flash-1214`).
You can start filtering while the list loads. A wheel notch moves several
rows with overlap, while a trackpad follows the system's pixel movement.
Scrolling alone does not select a model. Click a result or move with the
arrow keys or **Page Up/Down** and press **Enter**. The check marks the
chosen model, not the highlighted row. **Esc** dismisses the picker and cancels a pending
list request without changing the ID. Selecting a model never changes the protocol. For example,
Morph documents [Chat Completions](https://docs.morphllm.com/endpoints) for
general use and [Responses](https://docs.morphllm.com/guides/coding-agents)
for Codex. A model list does not establish protocol support.
Fetching leaves the current model unchanged. If the service has no list,
type the model ID directly. Select **Save** to apply your choice.

The CLI and desktop form share an offline [model table](models/models.json).
The table matches whole IDs and listed aliases, ignoring case and surrounding
spaces. It never rewrites the ID sent to the server. Most entries use the
context length and maximum completion size in
[CLIProxyAPI](https://github.com/router-for-me/CLIProxyAPI/blob/88bc4f757c09e2604cd84a1215f2c0dc0d5ff461/internal/registry/models/models.json).
When plans disagree, the table uses the smaller values. For CLIProxyAPI
entries whose output maximum fills the entire window, Harness starts at
8,192 output tokens to leave space for input.

[Morph's route limits](https://www.morphllm.com/api/models/json) can differ
even for related names. For example, `morph-kimik31` has a 1,048,576-token
window but `morph-kimik31-fast` has 262,144. Listed aliases without their
own published limits use the corresponding family preset. Ambiguous aliases
such as `kimi-latest`, `deepseek-flash-latest` and the `deepseek/` entries
in the Morph table apply only on `api.morphllm.com`. The router, compactor,
WarpGrep and transcription entries provide labels, not fixed chat budgets.
Being listed does not make a specialized model a chat endpoint.

For `morph-dsv41flash-1214` and `deepseek-flash`, Harness starts with
**1,048,576** tokens of context and the [DeepSeek Harness](https://github.com/deepseek-ai/deepseek-harness/blob/master/packages/llm/llm-deepseek/README.md)
allowance of **256,000** per response. Where an output maximum consumes
the entire window, Morph Kimi and GLM routes start at **65,536** per
response. These are request budgets, not provider ceilings. Smaller
advertised limits reduce automatic budgets. Without a preset or server
metadata a new configuration starts at **128,000 / 8,192**.
Manual presets are multiples of 1,024: **1M** is 1,048,576, not 1,000,000.
Type any exact value instead. Output must be positive and below the window.

The model timeout measures inactivity for both investigations and context
compaction. Text, reasoning and tool arguments extend an active SSE stream.
The context popup shows when a connected stream is waiting for the model.
Before generation starts, [DeepSeek queue comments](https://api-docs.deepseek.com/quick_start/rate_limit/)
(`: keep-alive`) on Chat Completions, Responses and Messages reset the initial
idle timeout, but never extend the ten-minute queue deadline. This requires
the official host, a model ID starting with `deepseek-` or `deepseek/deepseek-`,
an exact DeepSeek-family entry in the built-in model table (including the
Morph Flash aliases), or a DeepSeek owner in model metadata. Family and
owner hints change no request fields. Other heartbeats do not extend the wait.
Once output starts, only model progress resets the idle timeout. A successful
non-streaming response resets it on non-whitespace data.
One four-hour deadline covers a plain chat reply, including automatic
compression, backoff and continuation. It does not govern tool execution.
You can stop while waiting; stopping never schedules a retry.

JSON bodies are limited to 16 MiB. SSE lines and individual events are
limited to 8 MiB each. The SSE reader ignores one leading UTF-8 BOM and
accepts LF, CRLF and CR, including when the BOM, line ending or a UTF-8
character spans reads. A BOM inside the text is part of the answer.
Chat Completions and Responses streams have a
separate 256 MiB wire budget for repeated frame metadata and a 16 MiB
decoded budget. Responses counts UTF-8 deltas, including reasoning and
arguments, and new public text in snapshots, not repeated copies. It also
limits idle framing to 16 MiB; empty events do not extend the generation
timer. Messages keeps the 16 MiB wire limit. A byte-limit error names the
limit in bytes and does not trigger an output-token continuation.

For numbered Responses streams (including
[DeepSeek Responses](https://api-docs.deepseek.com/guides/responses_api/)),
Harness checks consecutive integer sequence numbers within each HTTP response.
With or without numbering, Harness checks the status, assistant role,
supplied item and part identities, and the text in deltas, completion events
and terminal messages. A terminal snapshot may add a suffix to an unsealed
part, not change a finished one. Duplicate, skipped, reversed or
missing numbers, conflicting final text and contradictory terminal events in
one read cannot turn an unfinished reply into a success or an automatic
continuation. The visible draft remains available. These checks do not guess
sequence numbers for unnumbered streams, or deduplicate repeated words.
Native DeepSeek Responses requests omit the unsupported `include` field;
other Responses gateways retain their existing request format.

Chat Completions can start with a `prompt_filter_results` preamble before
the provider assigns a response ID. An empty ID is accepted on that preamble
only with an empty choices array and no usage or error. This event does
not count as response progress.
When supplied, a response ID must be stable across events, including usage
trailers. Chat Completions accepts one choice in a JSON reply or a stream
content frame. Its index may be omitted; if present it must be a stable
nonnegative integer, not necessarily zero. A completed JSON message must
name the assistant. Stream deltas and length stops can omit the role, but
an explicit different role is never valid. Usage-only frames need no choice.
A conflict stops processing before displaying the conflicting text, running
calls or adding it to history. Earlier public deltas can survive as an
unfinished draft, never a completed reply. A change in the reported model
name alone is logged, not treated as a different reply: aliases can resolve
mid-stream.

Chat Completions and Messages distinguish the end of content from the
transport terminator. A final frame can contain the last text. After a
finish or stop reason, a conflicting reason or another content delta
interrupts the reply without appending that delta, running a tool, or
starting a continuation. Matching repeated reasons, keep-alives and usage
trailers are allowed. A trailer cannot erase a length stop.

**Check server limits** (or **Follow model context limit** in manual mode)
starts enabled for new configurations. Selecting a model can use limits in
the fetched list without another request. Without a server response, known
models keep the offline values or the last confirmed lower limits. Editing
the context switches to manual mode. Editing just the response allowance
leaves the server context option alone. Local presets do not send requests.

The CLI requests metadata with `GET` on the API root's `models` and
`models/{id}` endpoints, trying the model detail first for Messages. The two
requests share an eight-second deadline and the existing credential and
redirect policy. The lookup sends no prompt, project content or test generation.
It accepts explicit context sizes such as `context_length`, `max_model_len`
and `context_window`. If a provider also advertises a lower routing limit,
that limit takes precedence. With only `max_input_tokens`, Harness reserves
output inside that window. Output-only fields such as `max_tokens` do not
establish a context limit.

Saving stores `useModelDefaults` separately from `followModelContext` and
the two numeric limits. Older profiles with the unchanged generic pair
and server refresh off pick up known defaults on load, without opting into
network requests. Other manual pairs are preserved. Once saved, even a
manual choice of 128,000 / 8,192 remains manual.
When following is enabled, both desktop clients refresh the saved limit when
the profile loads. While waiting or offline, runs can still use the last
confirmed number. A new limit applies to subsequent runs. Running tasks retain
their original budgets.

**Auto** is the default reasoning effort in the model form and both chats.
It keeps the selected model, endpoint, permissions and answer output cap.
Before each answer request the CLI checks the following local signals.
**Only an ambiguous chat turn can incur a separate, billable effort check.**
Choose a manual level or start Harness with
`NEVERD_HARNESS_LOCAL_EFFORT_ONLY=1` to prevent that check.

| Request | Preferred effort |
| --- | --- |
| Plain chat starting with an explicit deep-thinking instruction | Highest confirmed level, no assessment |
| Investigation, attached context, goal, schema or correction | High |
| Proof, diagnosis, design, multiple constraints or multipart question, even when short | High |
| Linked follow-up to a complex prompt, tool exchange or checkpoint | High |
| Direct text transformation, such as translating a long passage | Low |
| Recognized greeting or simple one-item request | Low when opening a chat, otherwise medium |
| Failed tool, multiple results or a chain of distinct successful calls | High |
| One successful tool result on an otherwise ordinary task | Medium |
| Explicit first step to read a project file with the available `read_project_file` tool | Usual conversation level (normally medium) when available, without a separate check |
| Unclear plain chat | One eligible assessment by the configured, enabled advisor or otherwise the current model; local fallback prefers medium |

The [historical budget experiment](#historical-effort-budget) is **off by
default**. For an otherwise ambiguous first question in a chat without tools,
it can reuse a measured level instead of paying for an assessment. It never
learns from a project's chat log. The desktop shows **Historical task feedback**
next to the actual level when this happens.

The separate [high-effort latency study](#high-effort-latency-study)
does not change ordinary chats. It tests an advisory reasoning target while
keeping the high level and full answer allowance. It lost a correct answer.

Start a chat prompt with `ultrathink:`, “Think carefully” or “请仔细思考”
to request the highest confirmed effort for that turn, including its
ordinary tool steps. This is an instruction, not a substring search:
**Translate: Think carefully** does not activate it. The request neither
persists into the next turn nor changes a manual setting. A highest-level
request does not raise output limits or disable recovery.

Length alone never selects a level. For example,
**Why does this deadlock?** and **Translate to Spanish: Why does this deadlock?**
ask for different work. A direct transformation considers the instruction
before the colon or line break, not the passage. A request for a short
answer does not establish a simple task. Neither the number of tools
offered nor HTTP retries raise effort. Manual choices take precedence for
normal requests. Recovery and checkpoint rules remain separate.

For example, “Read order.txt with read_project_file. Follow its reference.”
or “With read_project_file, inspect the log.”
already specifies the next action. If the tool is in this request's catalog
and the model supports the ordinary conversation level, Harness starts
there instead of asking the model to rate unseen data. Selecting a level
neither runs a tool nor grants permission. The next decision uses the
actual outcome. A failed read, multiple distinct
reads or a clearly complex task still favor high. Merely mentioning the tool,
or using a text-only chat, does not qualify for this shortcut.

**Knowing when to finish is separate from choosing a level.** A model
can search alongside the first read, before any result is available.
The read tool therefore recommends opening known paths directly. When
all operations in an ordinary chat request are successful project file
reads, Harness asks the model to check its work and answer in the chat
if it has enough information. This uses the existing plain-text path.
The model can still follow references, find missing facts, perform
requested checks or use `submit_result` for gaps or material limitations.
Any caveats it submits remain visible.

This guidance requires no extra model call and does not depend on the
question's wording, the number of files or the selected effort. A failed
read or a different tool keeps the usual guidance for the rest of that
request. Plans, goal rounds, evidence review and structured outputs
also keep their usual paths. No tools are hidden or silently skipped.
In particular, `list_objects` lists analysis objects, not project files.

After context admission, [the effort policy](runtime/EffortPolicy.cpp)
can ask the current model or the independently enabled advisor on the
same endpoint to distinguish mechanical work, routine reasoning
and interacting constraints. It sends a bounded excerpt of the user task
(2,048 UTF-16 units) and, if available, the preceding public chat prompt
(256 units). It does not include assistant replies, tool results, hidden
reasoning or tool definitions. The check uses the existing model client,
credential, cancellation, cooldown and usage accounting. It is limited to
8 seconds and 128 output tokens, or the smaller profile limits. It is
skipped for token-limited goals, an insufficient context window or fewer
than two usable automatic levels. The choices come from the **answer**
model, not the advisor. The advisor receives neither the answer model's
capabilities nor its effort setting. A failed assessment never triggers
a second assessment on another model.

Only a single supported `low`, `medium` or `high` label is accepted. The
check cannot execute tools or create a chat message. Missing, invalid or
truncated verdicts fall back locally. After HTTP 429 or a transient error
with a positive `Retry-After`, the chat records the wait, then answers using
the local fallback. It does not retry the check or spend an answer retry.
A 429 without a positive delay uses the initial backoff. The wait must fit
within 30 seconds, the configured request timeout and the remaining chat
time. Otherwise the question stays editable without replacing a newer
draft. The cooldown belongs to the model that returned it. While a
separate advisor is cooling down, a new ambiguous question uses the local
fallback instead of waiting for that advisor or paying a substitute judge.
Reopening a suspended wait does not send anything. Cancellation,
expiry of the chat, explicit refusal, authentication or payment failure
still stop the turn. For DeepSeek, a timeout of the optional classifier
alone, even before response headers, uses local fallback for the first
answer. The check remains in the request count; its receipt records the
timeout stage and duration. There is no second classification, new chat
deadline or extra answer retry. Other routes still stop on a timeout
before headers. Neither tool rounds nor answer retries start another check. Tool outcomes can
still change the level. The `effort_judge_request` and
`effort_judge_response` events record metadata, not the classifier prompt
or free-form output.

In the main and side chats, the line under a reply shows the **latest
answer request** and why the level was chosen. If the first decision differed,
open the clock to see it too. An advisor assessment names the advisor
(`judgeModel`). **Effort check** breaks out the extra time
and usage (`turnUsage.phases.judge`), already included in turn and session
totals. These are the settings sent, not a measurement
of the provider’s internal reasoning. **Provider default** means no level was
specified; an unsupported preference is shown separately. Older replies
without a record do not inherit today’s settings. The live run and saved
reply expose the same compact `effort` record; individual `model_request`
events keep the per-step decision. Background summaries, generated titles
and child tasks do not replace the answer’s record.

The saved empty `reasoningEffort` and the input alias `auto` mean Auto, not a
wire value. The selected level maps to Responses `reasoning.effort`, Chat
`reasoning_effort`, or Messages `output_config.effort`. Harness uses
`effort.supported_levels` from the model catalog, preferring medium if low or
high is unavailable. Ordinary local decisions and model ratings cannot
choose extra high or maximum. An explicit deep-thinking instruction
uses the highest advertised level in descending order: `max`, `xhigh`,
`high`, `medium`, `low`. If metadata is absent, verified routes use at
most high, not a speculative maximum.
Without a compatible level it omits the field and lets the provider decide.
For missing metadata, only verified routes have built-in choices:
the explicit [OpenAI](https://developers.openai.com/api/docs/guides/reasoning)
and [Claude](https://platform.claude.com/docs/en/build-with-claude/effort)
model IDs in [ModelProfile.cpp](models/ModelProfile.cpp), native DeepSeek,
and exactly `morph-dsv41flash-1214` on
`https://api.morphllm.com/v1/responses`. Proxies and aliases do not inherit
support based on a model name. The request record
shows the actual wire fields; selecting Auto does not rewrite saved profiles.

Ordinary chat reserves the smaller of the configured output
allowance and the advertised
`max_output_tokens`; discovering a large maximum never raises the user's cap.
At `https://api.deepseek.com` (default HTTPS port), **Off** sends
`thinking.type=disabled` without an effort on Chat Completions and Messages.
Responses instead uses `reasoning.effort=none`. Otherwise Harness follows
the [protocol-specific thinking settings](https://api-docs.deepseek.com/guides/thinking_mode/)
and uses low for quick requests and high for normal chat and analysis in
Auto. On this endpoint only, saved `medium` and `xhigh` map
to `high`. A gateway does not inherit this mapping from the model name.
Independent chat summaries, empty-answer retries and generated titles prefer
low, even with no effort metadata, unless thinking is off. After an output
cutoff, plain-text follow-ups instead use **Off** on the official DeepSeek
route. These requests do not change the main answer setting.

On Morph's HTTPS `api.morphllm.com/v1/responses` endpoint, the same text
follow-ups request `reasoning.effort=none` for catalogued DeepSeek models.
An alias or owner string alone does not opt a gateway into this behavior.
On other routes, Auto prefers low for text recovery and independent summaries
when supported. The native `thinking` switch is not sent to proxies.

After a plain-text checkpoint, including when reopening the chat, **Auto**
also uses these thinking-off settings for the first request of a quick or
ordinary text-only answer when the effective output cap is **128 tokens or
less**. Reasoning could otherwise consume the entire response. This does not
increase the cap, change a manual setting, skip an eligible difficulty check
or lower the effort for complex tasks and tool exchanges. The request record
shows the actual level and the original Auto preference.

Windows keys are encrypted with current-user DPAPI. macOS uses
[Keychain generic-password items](https://developer.apple.com/documentation/security/adding-a-password-to-the-keychain);
Linux uses [libsecret / Secret Service](https://gnome.pages.gitlab.gnome.org/libsecret/libsecret-c-examples.html).
New Unix credentials are never written to plaintext files. On first read, an old
Unix credential file is migrated under the same UUID and removed only after the
native keyring write succeeds. A locked/unavailable service produces an explicit
error; it does not select a weaker storage method. Credentials are user/machine
local and are not part of portable project or memory exports.

Keyring I/O runs off the GUI thread. Startup loads the configured key into the
controller's private session cache; each analysis captures that value. If a key
is changed outside the app or the keyring needs unlocking, use **Reload key from system keychain**
in model settings. The settings UI never reads the stored secret into a text
field. Saving a replacement first stores the new secret, commits the configuration
reference, then removes the old credential. A failed settings commit keeps the
previous profile and cleans up the new secret. The dialog closes only after a
successful commit. Close waits for pending credential operations; cancel an OS
unlock prompt if you do not want to complete it. Secrets are absent from project
data, model message bodies and run logs.

Each run captures its model configuration and key. Changes apply to subsequent
runs. Each project, object and subtask accounts for its own current context.
The meter starts with the last provider input plus output, including cached
input; it is not cumulative billing. For [DeepSeek Chat without tools](https://api-docs.deepseek.com/guides/thinking_mode/),
the public history omits prior reasoning. When a completed text answer has a
consistent reasoning count, the projected context excludes just those tokens.
The projection survives reopening. It is not applied to a request with tools,
other protocols, missing counts, or inconsistent totals. Reply totals and
goal charges still include the full output. New messages/tool results use a
byte-based delta estimate calibrated to the measurement, labelled approximate.
Missing usage and a newly compacted context use an uncalibrated estimate.
This is not an exact provider tokenizer. Output space is reserved separately.
For a measured chat request the context meter compares estimated and actual
input. After a checkpoint, it compares input cache hits and misses on the
last measured turn before compaction and the first measured full turn after
it. Summary requests don't count as post-compaction samples. A missing or
inconsistent counter is not a measured zero. The comparison survives reopening
the chat on the same profile.

For plain DeepSeek conversations with no advertised tools, the system
message uses the conversation role on both sides of a restart. The project
label, evidence-report format and unavailable workbench actions are not
conversation facts. Earlier user turns still supply context; the current
request controls the answer format. The role does not extract values or
detect keywords, change access, or grant a second request. A tool-bearing
turn or a turn with completed calls retains its own workbench instructions.

At 80% of the remaining input allowance, the loop checks for a safe reduction.
In a tool-free DeepSeek chat it first tries a temporary projection of older
long public answers. The two latest exchanges, user questions, edited or
unfinished replies and native call batches are not candidates. Only a
source-linked user/assistant pair can be shortened, with the gap marked.
For an unmeasured request that still fits with the entire output and
safety margin reserved, a soft trigger alone never removes unique reply
text. This includes tables, code and mixed-language answers. The
`context_public_preflight` event records the full estimate. Only exact
repetitions of a complete block visible at the start are eligible for
soft reduction; the excerpt includes the block length and repeat count.
When an unmeasured request exceeds that reserve, a forced excerpt can
retain bounded, verbatim sentences or rows from the same linked answer
between marked gaps, using the checkpoint excerpt selector. It never
looks up a different revision. Missing details may need the original.
For a reduction Harness tries the largest serialized savings first (oldest
first on ties) and stops when the estimated savings cover the deficit. The remaining
answers stay complete and in order. Harness checks the resulting request
with the full output reserve and context margin. If that fits below the
threshold, no summary is requested.
The transcript, export and stored turns stay intact. This is not lossless
model input: a fact in the omitted middle is not visible on that request.
The audit event `context_local_reduction` records source IDs and size estimates.

Otherwise the loop creates a semantic checkpoint using the configured
model and protocol. Checkpoint turns cannot execute tools.
This works with Responses, Messages and Chat Completions without requiring a
provider-specific compaction endpoint. It runs before a model step, after the
entire preceding tool batch (including delegated work) has completed.
If the last call is a rejected `submit_result` with `invalid_result`, the
loop can defer proactive compaction for one correction. It requires measured
usage and room for the entire output allowance plus the context margin.
`context_compaction_deferred` records that decision. A repeated rejection
cannot defer again until a successful compaction or new user direction.
The exact
current question, canonical system/object identity, and a budgeted suffix of
recent complete exchanges remain in the next input. This can retain several
recent turns or in-progress tool batches, rather than only the final exchange.
The retention budget reserves space for the summary output. A separate portion
keeps recent earlier user requests verbatim, marked as historical requests.
If registering an object expands the tool catalogue on restart, the normal
automatic checkpoint still budgets for those requests when the summary and
input limit leave room.
In DeepSeek chats (including catalogued Morph aliases on Chat Completions,
Responses and Messages), a public request too large to keep whole can
contribute bounded, clearly marked excerpts instead: the beginning, the end,
and a middle selection (up to 256 UTF-16 code units each). The middle
selection uses the **existing, billable** checkpoint request. In its
`facts` list, the model is asked for up to four short original sentences
containing important decisions or constraints, including negations. There
is no correction vocabulary, separate classification POST or increased cap.
The extra guidance and selected text do consume tokens.

Only a unique match in that public request can select a middle passage.
The local resolver excludes Markdown blockquotes and fenced code as
anchors, keeps source order, and copies from the original, never from
a model paraphrase. The head and tail are unfiltered source excerpts.
An older or stale summary can still be supplemented by short non-repeated
sentences from a bounded source index. The final wire budget is rechecked;
an oversized substitution falls back to the planned excerpts. The
`context_compacted.verbatimSelections` count measures verified selections,
not the correctness of the summary or of the final answer. To check an
omission, open **Next message context** and choose **Show message**.
When that retained public prefix includes
excerpts, the next request and any continuation send the original questions
and excerpts together as an ordered historical record, not separate new
instructions. Excerpts retain their source identity and edit state. Editing
replaces the excerpt, not the original audit record.
The newest requests get space first, then go back in chronological order.

For automatic DeepSeek chat compaction, Harness then tries to retain each
eligible short answer (at most one 256-code-unit excerpt) with its
original request, newest first. A public pair
can cost less than the historical request label alone. The actual serialized
input must still fit the same budget. This second pass does not evict a
request, shorten a pair, revive edits, or replay private reasoning or tools.
It does not change protected passages, manual selection or input-overflow
recovery. If the historical requests include excerpts, they stay together
as one ordered record. Their retained replies travel separately under
the assistant role, linked by request number. A continuation that cannot
fit those replies omits them without changing the request order. The final
request can still omit a reply. **Next message context** identifies the
linked message omitted from the wire; use **Show message** to check the
original before relying on a summary. Unknown sources are not reconstructed.
Accepted summary segments record their source offsets (UTF-16), previous and
resulting summary digests. The installed checkpoint and the model request
that includes it carry the matching digest. This traces delivery, not truth:
a summary can still be wrong.

The serialized request still has to fit. A gap is not a complete record:
details inside it can be lost. Native exchanges are never split, and gateway
request fields do not change. The current request and its
accepted corrections remain exact. Only the older
prefix and prior checkpoint are sent to the summarizer. Retained native tool
evidence is not summarized again. The checkpoint
preserves objectives, constraints, object IDs/hashes, evidenced facts/addresses,
report paths, failed attempts and unfinished work. Native exchanges keep their
signed blocks. The plain-text transcript omits opaque reasoning. It embeds
JSON tool receipts directly instead of escaping their fields a second time,
but only if re-encoding gives exactly the original bytes. This changes
neither the stored evidence nor the provider-native history.
Actual edit receipts, pending proposals and uncertain writes stay distinct in
the checkpoint. Compaction statistics record the retained turns, tool batches,
user requests and summary-request count only after successful installation.

The runtime reuses the native prefix when the last measured cache hit covers
more than the initial input for this direction and more than half the last
input. The older prefix and checkpoint instruction must fit in a single
bounded request. That request preserves the system instructions, tool
definitions, tool choice and reasoning effort. The checkpoint instruction
follows the original messages. The agent rejects tool calls before dispatch,
even if the provider returns one. Cache hits depend on the provider. The
audit records the request and the actual provider usage.

For a cold or oversized history the runtime summarizes a plain-text
transcript in bounded segments with an independent instruction and no tool
definitions. This path uses the short-reply effort policy above.
Both paths measure the idle timeout from meaningful stream
progress and preserve the caller's effort for subsequent analysis.
Checkpoint text and reasoning share the output budget. With explicit effort
or default-on thinking on an official DeepSeek route,
the initial allowance aims for half the available summary budget, bounded
between 4,096 and 16,384 tokens and capped by the available budget.
Other profiles, including thinking off, keep the existing 4,096-token
target. Both paths respect the same model output and input limits.
A checkpoint replaces the earlier state with an objective and short lists
of facts, evidence references, open questions and immediate next steps.
The handoff asks for one short evidence entry per requested record, including
its location, values and source label. A running total does not replace
these records. The handoff also distinguishes completed ranges from the
next cursor. Its example ends with the objective string, but JSON field
order does not affect validation.

If compaction leaves only the original request after a successful tool
exchange, Harness marks it as work in progress and asks the model to
resume at the first unfinished step. This reminder is not a saved user
message or a ban on rereading changed inputs. New requests do not inherit it.

The visible JSON has a soft target of 2,048 tokens or the initial completion
allowance, whichever is smaller. A larger retry allowance does not increase
this target. If the previous checkpoint exceeds the target by the local
byte estimate, the next request includes its estimated size and names any
list larger than half the target. The loop never slices accepted evidence
to meet this target or requests an extra turn just to shorten a valid reply.

For completed `read_file_bytes` observations in the current task, the
runtime also keeps a bounded list of original file offsets, source labels,
evidence IDs and byte values. Hex bytes stay literal; a suffix of zero
bytes is recorded as a repeat count. Only whole records fit, in receipt
order, within half the soft checkpoint target by byte estimate. The raw
format does not override the user's decoding rules or examples. The list
is attached once to the final checkpoint, not repeatedly transcribed by
the summarizer. It is omitted if it would prevent compaction. Installed
observations survive reopening as historical data; a new user direction
starts a new list. This does not cache tool calls or change any receipt.

Successful `write_report` paths share that bounded allowance with file
reads. The runtime carries whole paths in creation order and adds them to
the handoff from the original receipts, not from a model's copy of a UUID.
If those paths prevent compaction, Harness keeps the original history.
In-progress v2 snapshots also save the paths for a same-profile restart.
The extra list expires at turn completion; the reports and the installed
checkpoint remain.

The runtime normally permits one correction per segment. A syntax error
gives the model a byte offset and a request for a complete new object, not the
malformed draft. An idle timeout halves the source segment.

If the provider explicitly reports output exhaustion, the retry normally
halves the segment and uses available summary headroom for the rest of
that compaction. There is one exception for small windows: when the
one-eighth share fell below both 4,096 tokens and the configured output
limit, the first such retry reserves up to 4,096 and keeps the segment
intact if it fits. This avoids separating values from their source labels.
The runtime sizes the transcript against the new input threshold and
keeps this allowance for later checkpoints until a new user direction.
The configured output cap and remaining goal budget always apply.

If the retry after output exhaustion completes with no visible text or tool
calls, Harness asks once for the complete JSON in the assistant message.
This uses the same segment offset and output allowance. It does not accept
private reasoning as a summary. A second empty response or a second
truncation leaves the last accepted checkpoint intact.

Truncated data is discarded. For required or manually requested checkpoints,
transient service errors use the model's backoff policy and at most two retries
(six in a research run) shared across all segments. Work resumes at the last accepted offset,
using the transcript if a native-prefix request failed. Optional history-cost
checkpoints still fall back to the original history. Neither path replays
tools or resets the caller's run deadline or token budget.
Intermediate summaries are private to the
compaction, not streamed as an answer. Only a complete, useful checkpoint is
atomically persisted and installed. Failure/cancellation retains the prior
checkpoint and evidence. Summary calls contribute to request statistics and
provider usage. Defaults live in `models/ModelProfile.h`.

The automatic threshold is not the context limit. A proactive plain-chat
summary gets one wall-clock budget: the shorter of 30 seconds and the
configured idle timeout. Queueing, segments, corrections and retry waits
all spend that budget; progress cannot reset it. The UI distinguishes
summarizing from requesting the answer. A summary can contain the current
question as context even before the main request is sent. This timer does
not apply to manual, background or mandatory overflow compression.

If a proactive summary for plain chat times out, exhausts its transient
retries or fails to produce a useful checkpoint, Harness can answer with
the original history. A malformed HTTP 200 JSON response or empty Chat
Completions choices array on this preflight uses the same single correction
as an invalid checkpoint. If that fails, the original history and last
committed checkpoint remain intact.
An empty JSON object, a Chat stream ending with `[DONE]` without a finish
reason, or an explicit in-stream service interruption supplies no checkpoint
to correct. This includes `server_error` in Chat and Responses (including
`response.failed`) and `overloaded_error` in Messages. On an optional
preflight Harness checks whether it can send the original question directly,
without another summary request.

For a DeepSeek-family preflight with at most 128 output tokens, Harness
asks for a compact handoff targeting up to 64 tokens, within the actual
allowance. This leaves room to close the JSON. It still requires the full
checkpoint schema and never commits an incomplete segment. Native DeepSeek
and the supported Morph Responses route turn thinking off for these
summaries from the first segment. Other gateways keep their usual effort
settings. A larger preflight can still switch thinking off on those verified
routes after a cutoff. Neither path increases the configured output cap or
changes the saved effort, answer profile, deadline or retry count.

Fallback normally requires a measured input or prefix baseline. For a
DeepSeek-family plain chat without either, Harness can instead estimate the
complete tool-free request, including the original history. This exception
requires plain chat groups, no unclassified checkpoint, no model-window
downshift or pending steering, and enough room for the full output plus
256 tokens of headroom. The local estimate is not a provider guarantee.
Harness does not retry compaction on that question. If there is not enough
room or the provider then rejects the input, the normal draft recovery rules
apply. Explicit overflow recovery and manual compression never use this
fallback. Cancelling, a refused credential, an explicit content rejection
or a storage failure never starts another answer.

After an unsuccessful optional preflight and a successful answer, Harness
can skip the next two optional summaries for format, budget or insufficient
savings, or one for a temporary service failure. The pause survives reopening
only for the same profile, token settings and saved history. Cumulative growth
from the failed attempt must fit within 256 locally estimated tokens. Each
request must still pass both headroom checks above. The run records
`checkpoint_backoff`, its cause and remaining turns. Edits, a new route, a
larger change or insufficient space invalidate the pause. Manual compaction
and recovery from an actual input overflow take precedence.

A hard provider failure such as HTTP 401 or 402 during automatic preflight
pauses the queue. The unanswered question goes back to the composer for
manual retry unless a newer draft, attachment or queued input takes priority.
For a DeepSeek-family plain chat, the shared optional preflight deadline
can expire before the configured request timeout. If the summary is still
waiting for headers at that earlier deadline, Harness can abandon the
summary and answer with the original history under the same space checks
as above. This does not send another summary, reset the chat clock or
count the missing receipt as a successful compaction. A delayed server
response can still be billable. This path does not apply to a model-window
handoff or pending steering. A timeout before headers at the configured
request limit, or on another model family, still leaves an editable draft.
The `context_preflight_timeout` audit record distinguishes no visible HTTP
status (`before_headers`), no model body yet (`before_text`) and an
in-progress stream (`receiving_text`). It includes the shared deadline,
budget and elapsed request/queue times, not content. This identifies the
last observable phase, not which upstream component caused a timeout.
A remaining server cooldown also keeps the draft and shows the wait in seconds.

When a saved v2 conversation moves to a smaller input allowance, even on
the same model, the old usage measurement cannot override a larger local
estimate. Harness checks the new question, instructions, schemas and minimum
checkpoint against the destination budget after reserving the full output.
The new checkpoint stays provisional until the destination accepts the turn.
A rejected summary or first answer with no public progress leaves the source
history on disk. The question returns to the composer or, if newer work is
present, to the front of the paused queue. Switching back is a user decision:
Harness never sends the new question to the previous service as a fallback.

Context format v2 saves checkpoints and usage next to native groups; v1 histories
remain readable. Original conversation and run JSONL records are not compacted.
The audit includes summary requests, responses and before/after estimates.
Reopening restores the checkpoint and usage calibration. The
visible checkpoint survives a provider change, which resets usage calibration.

For a saved session, a batch containing an artifact or project write saves
its native calls and results together before the next model request. A
read-only batch does not force a disk write on every step. If a model or
summary request needs a network retry, Harness first saves any unsaved
completed reads alongside the last accepted checkpoint. A failed save
stops the turn. Reopening with the same profile and asking to continue
can therefore reuse the receipts, including exact report paths.

For `write_report`, Harness also saves an intent **before** creating the
Markdown file. It identifies the run, call and report, and records the
expected byte count and SHA-256, not a successful result. If the process
dies before the batch is saved, the next turn checks that one project file
before contacting the model. A match restores the original path and byte
count and records `report_recovered` in the new run, without invoking the
tool or changing the old audit log.

Two other writes use the same batch checkpoint:

- `update_research_plan` saves fingerprints of the previous plan and the
  validated replacement, including its run and unique write ID. Recovery
  checks this conversation's plan. A match restores the active steps,
  including any blockers. If the original is still in place the update
  is reported as `not_applied`, not successful. An unrelated change stops
  recovery rather than overwriting the plan.
- `update_evidence_notes` saves the merged findings, questions and source
  labels atomically with the interrupted batch. Restoring a label does
  not count as observing its evidence in the new run. The model still has
  to read a record before citing it.

When a saved update is verified, the new run records `update_recovered`
and restores `saved: true` to the matching call.

For `add_analysis_object`, a saved approval can finish a registration that
has not started. Before issuing the write, Harness records the allocated
object ID and SHA-256. After that boundary it will only verify, never reissue,
the write. The registered ID, path, hash and file contents must agree.
Missing approval records, changed inputs and uncertain writes stop the turn
for inspection. A verified result or refusal is paired with its original call
and logged as `object_import_recovered` in the new run. Successful registration
receipts share the bounded checkpoint evidence space with report paths and
file observations. They are historical data, not grants for future requests.

Earlier results stay paired. Remaining report, plan, note, registration and
project-file or plan read calls
are marked `not_started` **at the checkpoint**. On continuation the model
can request the unfinished work in order. Harness never executes a tool
from saved arguments on its own. Other interrupted calls have no inferred
outcome. A confirmed write allows
`submit_result` on the first resumed tool-enabled request. Active plan
and note state does not carry over to a new task after completion or
to a forked side conversation.

A missing file is reported as interrupted, not successful. A changed,
partial or linked report stops recovery for inspection. Harness does not
automatically recreate the file or deduplicate future requests by title.
This recovery applies to saved conversations, not unsaved subtasks or
arbitrary external effects.

The composer ring shows **current context tokens / compaction threshold**, not
cumulative billed usage. Hover for occupied tokens and the remaining distance
to compression; click pins the popup. The threshold is 80% of the configured
context window after reserving output tokens. Provider measurements calibrate
local estimates; estimated counts are labelled. Compression resets the current
occupancy; it does not reset cumulative goal usage. Main and side conversations
have separate rings. The popup shows the most recent before/after counts,
retained turns and earlier requests. For text chat it also previews the
checkpoint objective and shows current-run summary input/output and reasoning
tokens when reported. These are subsets, not additional charges to add to
the input/output totals. No summary is scheduled just because a chat is idle.

While a chat is idle, open the context ring and choose **Continue work**.
The same command works after reopening a main or side chat. It reads that
chat's saved plan, open questions, paused inputs, pending confirmation and
draft indicator, plus the main chat's own goal where applicable. This is a
snapshot, not an instruction to resume the queue. No model, tool, or
approval is invoked. Review individual missing originals with **Show
message** or **Quote in draft**. Remove protected excerpts in the existing
compaction preview. A plan step marked complete isn't a verified output.

The timeline runs in transcript order. Each answer's `sources[].timeline`
interleaves historical inputs sent to the foreground summarizer with
actual answer attempts and continuations. `turnUsage.summaryAttempts[].before`
counts preceding answer POSTs, not successful summaries. Sliced summarizer
inputs are marked partial instead of crediting entire messages. Speculative
preparation, manual compaction and routing are not attributed to an answer.
An inherited message has no local delivery receipt. Replacing a question or
reply invalidates its displayed verification. A verified output means the
declared delivery constraint passed, **not** that its claims are true.

While a chat is idle, open the ring and choose **Next message context**.
This reads the last saved checkpoint on demand, not a forecast of future
compaction. It lists public excerpts of retained questions and edits, marks
transcript-only changes, and shows where the summary ends. That boundary
excludes the retained suffix and can differ from the branch-before-compaction
marker. A missing boundary in older data is shown as unknown. A previous
stop and any need to send a new message are shown separately. Opening the
panel never resends a request or exposes provider items. **Preview branch**
uses the most recent branchable transcript-only edit, otherwise the latest
eligible message. Nothing is copied until you confirm in the branch dialog.

Select a row for **Show message** (then edit in the transcript) or
**Try in a copy**. The latter opens the same revision-checked branch
preview at that message, not a model request. Confirm to start a separate
side conversation with the chosen public text. Ask there only if you
want to send a question. A copy has no live link back to the original.

The workspace response from `previewNextContext(side)` retains `entries`
and adds `sources` with a public message ID, number, role, excerpt, edit
flag and branch eligibility. `full` marks a retained pair, `request` an
earlier question without its reply, `excerpt` a partial request.
`range` means within the summary boundary, not a promise that any fact
survived. `record` means transcript only. `unknown` means a source could
not be linked reliably. The edit indicator marks a version replaced in
the transcript; a transcript-only edit does not rewrite a summary.
Harness never infers that two similar requests supersede each other.

Saved text, the next estimate and a previous send are different. The
`projection` estimate adds the public draft and any previously omitted
middle to the saved baseline. It is not a promise about the final prompt:
the tool catalog, Auto, a checkpoint or the output reserve can change it.
If the profile does not match, no projection is shown.

`lastAnswer` and `contextAttempts` identify the latest recorded plain answer
and its POSTs, in order. Each attempt lists inclusive public transcript
ranges **at send time**, including the current question. An excerpt is
marked separately. Local middle cuts and replies dropped for continuation
show the reason and UTF-16 length omitted. An older partial request can
lack a length. A summary is indicated separately; an unlinked source is
unknown, not proof of omission. Attempts exclude judges and summary calls.
They describe client sends, not provider receipt, billing or recall.
Only positions and statistics are added to the reply, not another transcript.

Select **Quote in draft** to append the current public text once as a block
quote to the same conversation. Review it before sending. It does not
restore old attachments, elevate instructions or issue a model request.

The same review shows a copy's parent and source message, the retained
message ranges, and recorded recovery details on the affected rows:

- `origin` identifies a fork, branch, rewind or repair by session and
  message ID, not by a path. An empty parent session ID denotes the
  project's original conversation. Old sessions can lack this reference.
  It grants no access and is never followed to construct a request.
- `retainedRanges` groups adjacent sources of the same kind by inclusive
  message number. Look at the source label: an excerpt is not a full turn.
  Unlinked entries and summary-only ranges are not counted as retained.
- `recoveries` records actual events, not model reasoning. A discarded
  prepared cut, summary corrections, a fallback to history and a summary
  retired after an edit are distinct. Retry counters are snapshots at
  scheduling (or at the end of text continuation), not a new allowance.
  The last server delay and cumulative time spent waiting can differ.
  An absent value is unknown or not applicable, not zero. Reopening a
  scheduled retry shows a paused state; an uncertain send stays unknown.
  Viewing these details neither resends a request nor adds usage.

### Cross-turn prefix experiment (off by default)

For a DeepSeek Chat Completions text conversation, set `NEVERD_HARNESS_CHAT_PREFIX` to
`control` (ordinary transcript summary) or `reuse` (put the checkpoint
instruction after the shared message prefix) before starting Harness.
Both modes record a digest of the previous eligible request, not a copy
of its contents. The previous POST must match when reconstructed on the
same route, use no tools, and report more than half its input cached.
The older public pairs and instruction must fit one bounded request.
Mixed histories, private reasoning, modified inputs and missing cache
measurements take the ordinary path. Corrections never replay the prefix.

Compare only samples with equal `route`, `head` and `cut` in
`turnUsage.phases.prefixExperiment`. `messages` counts candidate shared
messages, not [observed cache hits](https://api-docs.deepseek.com/guides/kv_cache/).
Check the original constraints in the answer and compare `firstTextMs`.
For a token-priced route, sum (`cached` × cached input price + `uncached` ×
regular input price + `output` × output price) across answer, summary and
retry using the applicable prices per token. Incomplete or estimated usage
cannot establish the cost. Synthetic replays do not establish live savings
or turn the experiment on.

### Experimental background summary

After an ordinary DeepSeek reply, choose **/compact → Prepare in background
(experimental)** to spend tokens on one preview. It is off by default, not a
saved preference. The same option is available in a side chat. Only public
chat history is eligible. No tools, automatic retries or multi-request
summaries run in this experiment. A failed or cancelled preview leaves the
original history intact. The chat remains available for typing and sending.

This includes DeepSeek family and catalog aliases (including Morph) over
Chat Completions, Responses and Messages. Eligibility does not override a
gateway's wire format, token field or reasoning settings.

The candidate summary lives only in memory. Check the context ring for status and
usage. Open **/compact** again to cancel it or confirm compaction. The next
ordinary reply can also reuse it **if compaction is already due**. Reuse
requires the same settings, saved checkpoint, exact source prefix and cut.
New complete plain turns can follow that prefix only if they remain in the
retained suffix. The entire result, including the incoming question, is
checked again for size and savings. Otherwise normal compaction rules apply.
By default foreground work never waits for an unfinished preview.
For an opt-in DeepSeek experiment only, start the app with
`NEVERD_HARNESS_PREVIEW_JOIN=bounded`. When compaction is already needed
(or explicitly confirmed), an in-flight preview with the same project,
session, effective profile, **entire** source revision and retained cut
can finish within a 250 ms wait budget. No new background work is scheduled.
A late or failed preview is discarded; ordinary foreground compaction
continues under its original deadline. Cancelling the turn cancels both.
`contextUsage.joiningPreview` indicates the wait; `previewJoinMs` records
the actual elapsed wait in the foreground phases. A result is eligible only
before 250 ms. An early timer wake-up waits out the remaining time without
restarting the budget; a timeout is never reported by rounding the clock up.

Starting a new turn consumes or discards the preview; edits, model changes, switching chats and
closing the app invalidate it. A discarded request may still be billable.

The context ring also reports **session** totals. Each attempt gets one
local receipt before work starts. A successful generation starts as unused;
only a committed checkpoint changes it to used. Discarding the candidate
does not erase its tokens. Cancelled and failed requests have their own
counts. An interrupted request can stay pending after restart: it is not
retried. Unknown or incomplete usage is flagged, not priced as zero.
The receipt contains an ID, model, state and counters, not the prompt,
response or key. A damaged ledger disables recording and new previews, not
ordinary chat. Old sessions start collecting receipts from the next preview.

In the workspace protocol, `contextUsage.previewTotals` has `count`, `used`,
`unused`, `cancelled`, `failed`, `pending`, and an overlapping `unknown` count.
`input` and `output` sum reported counters only. `cached` is available only if
all receipts report it. `unavailable: true` indicates a storage problem.
The per-turn background detail references the same receipt by ID; never add
that detail to the session counters a second time. No currency is inferred.

Keep the option experimental until matched provider runs show lower P95
waiting time, intact user constraints and no increase in cost per successful
reply, including unused previews. Loopback timings and synthetic token
counts cannot establish those production outcomes.

Run the paired preview pilot against loopback, or explicitly against the
saved Morph Responses profile (**billable**, new isolated text sessions):

```sh
pilot=tools/neverd-harness/tests/ChatPreview.py
python3 -IB "$pilot" build-harness/bin/neverd-harness --self-test
python3 -IB "$pilot" build-harness/bin/neverd-harness --live morph --samples preview.jsonl
```

Six pairs alternate control and bounded admission at three idle intervals.
The public correction, warm-up reply, checkpoint boundary and question must
match. Timing starts at explicit compaction and includes the next answer;
token costs include setup, cancelled work and retries. The experiment counts
the session preview ledger once, not again as a foreground summary. Cache
ratios use complete receipts only. Waste counts the union of unused/failed
requests and all work in failed or assisted trials. Missing receipts leave
totals unknown; known wasted tokens are a lower bound. Supply the applicable
`--usd-per-million HIT MISS OUTPUT` rates or leave money unpriced. This is
a one-task pilot, not evidence for changing the default.

### Progress and token usage

The main and side chat composers show output tokens per second (TPS) next
to the context ring. During streaming, ≈ marks a live estimate based on the
last second of decoded output across active requests. It refreshes every
half second. During pauses, tool calls and waits for a new reply, the label
keeps the latest valid reading for the current conversation. Hover over it
to distinguish a retained reading from a live estimate. After a reply, the display shows
the total output tokens divided by the sum of model request durations.
This includes first-token latency. Tool execution and approval waits are
excluded. Parallel requests each contribute their own duration. Estimates
remain marked when the provider omits usage. The label stays hidden until
the conversation has a reading. Reopening a chat restores its latest usable
reply rate, skipping cancelled or incomplete turns. Main and side chats keep
separate readings.

In the main and side chats, Harness publishes the first public text immediately
and batches later updates. The reply stays selectable as it grows. Scroll up
to pause automatic following; scroll to the bottom or choose **Jump to latest**
to resume. Tool arguments and private reasoning are not displayed as answer
text. A checked submission appears only after validation.

A status line distinguishes waiting, receiving model output, writing a reply
and tool activity. After 15 seconds without a new event it also shows the
time since the last update. Decoded output from a child counts for the run
and that child, never for another worker. Network heartbeats do not count.
Silence does not imply a timeout or trigger a retry.
It shows the current or latest tool, concurrent calls, step, results, failures
and saved evidence when available. Expand the arrow for the execution log and
token usage. The folded status uses live counters without loading log details.
For a batch it shows one pending worker, the number finished and how many
are queued. Expand to inspect all workers. Named calls waiting for a slot
are marked **Queued** in the execution log, too.
In a successful named delegation's details, **Follow up
in draft** inserts its address into this chat's composer. Add the assignment
and review it before sending. The button does not send a message or run a tool.
Click a finished reply's failure count to inspect just those calls. When
available, the first line of the error appears under each failed call.
Expand a row to see the request and result. **Copy tool call** copies one
call as JSON; **Copy failed calls** copies the failed subset as a JSON array.
The copy keeps the same result preview and truncation marker as the log.
It may contain file paths or project text. Review it before sharing.

Navigation controls sit below the main composer or above the side chat,
outside the message text. While reading earlier messages, **Jump to latest** shows the current
reply's elapsed time and steps. Click it to follow the run, then choose
**Back to reading** to return. This timer measures the current reply,
not the duration of a multi-round goal.

Finished replies group the execution record, elapsed time and message
actions below the answer. The controls wrap in narrow panes. The record
shows the saved count and any failures. Expand once
to see the last four records plus earlier failed, stopped, skipped or
unfinished calls. Choose **Show all** for the complete sequence. Click a
row to inspect its request and result; the link icon opens saved evidence.
Replies without records omit the empty log. Older logs without saved
counts are still available; their counts appear after the first expansion.

Each finished reply in the desktop app saves its own input and output token
counts and elapsed time. Click the clock below the reply or focus it and
press **Space** to show or hide token and cache details. An interruption
notice stays visible even when these details are hidden.

The totals include calls for subtasks and compaction.
Parallel work counts once toward the elapsed time. Side chats and individual
goal rounds have separate totals. An estimate carries ≈. If a request ends
without reporting usage, ≥ marks the known subtotal and — means unavailable.
If the service sends usage before the final stream marker and the connection
ends early, those counts still contribute once to the incomplete subtotal.
For example, [DeepSeek Chat Completions](https://api-docs.deepseek.com/api/create-chat-completion/)
can report usage on the last choice before `[DONE]`. A valid finish reason
and that marker settle the reply once, without waiting for the HTTP connection
to close. If the server also sends `Connection: close`, a follow-up starts
on a fresh connection, without replaying the POST. The counters alone do not
make an incomplete stream successful.
Older replies without these records have no usage line.

In either chat, expand **Timing and usage** on a reply (click, or Tab and
Space/Enter). **Queue** is the sum of observed request waits until the first
generation event, or until completion for a non-streaming reply or a request
with no generation. It includes network latency, not just provider queuing.
Queue comments are not generation. **First text** is elapsed time from the
start of the turn until the first visible answer text, not reasoning.
**Body** measures streaming from first text to completion and is unavailable
for a non-streaming reply. **Retry wait** is actual time spent waiting, even
if cancelled. These durations overlap; do not sum them.

Answer, independent summary and retry rows show disjoint request counts,
times and input/output tokens. Each phase reports `cached` and `uncached`
input only with cache measurements for every request in that phase.
A summary retry is counted in the retry row.
A prepared background summary is separate from foreground totals. The context
ring also shows manual summary usage. Missing counters are not zero and a
token count is not a monetary charge. Workspace clients receive this data in
`turnUsage.phases`; older transcripts keep their original display.

The cache count is the number of input tokens served from the model
provider's cache. The hit rate divides their sum by all input tokens for
the reply. Cache writes count as input, never as hits. An explicit zero
is shown as 0%. If only some calls report cache usage, Harness labels the
reported subtotal as partial and omits the rate. If none report it, the
cache value is unavailable. The app leaves older usage lines unchanged.

For DeepSeek Chat, the detailed `prompt_tokens_details.cached_tokens`
and the top-level `prompt_cache_hit_tokens` represent the same hits. If
both are present, both must be valid and equal. A reported miss count must
also add up with hits to the total prompt tokens. The context meter and
quality scorer treat conflicting or malformed counts as unknown, not a
zero hit rate or a basis for a price. Valid input and output totals stand.

The ring measures the current context against the compaction trigger.
The per-question total counts input (including cached input) and output across
all calls in a question and its subtasks. Estimated usage is marked with ≈.

**Session requests** in the context ring is a separate conversation counter.
It includes title requests, the answer, retries, manual and automatic
summaries, and background attempts even if discarded. Using a prepared
summary does not make another request. Main and side chats have independent
`contextUsage.sessionTotals` in `router/session-usage.json`, separate from
the provider history. Each POST gets a local ID and starts with unknown
usage. Only its matching completion can add reported input and output.
Incomplete receipts contribute only the reported part and remain unknown;
pending or lost receipts are never treated as free. `requests`, `titles`,
`cutoffs`, `failed` and `unknown` are counts, not extra tokens. Only totals
are stored in this aggregate. Connection tests and project-wide memory
learning are not conversation requests.

Open **Session costs and alerts** from the context ring in either chat.
This is a local snapshot, not an invoice. Enter the three USD prices per
million tokens (cache hit, ordinary miss and output) for the current route,
the effective start date in UTC, then **Refresh**. Use the gateway's actual
contract, not a guessed native DeepSeek price. Blank rates leave dollars
unknown. Explicit zero is a rate. The rate card is local to the open window,
not applied to other accounts, providers, models, protocols or earlier dates.
On a small screen, scroll from the price fields through the receipts. Tab
brings each field into view. From a footer button, use Page Up and Page Down
to read the report, Home to return to the prices and End to see the last run.
An invalid entry leaves the previous report and alert in place. Refresh
before copying JSON; the check mark confirms the copy, not a new reading.

The JSON snapshot includes each run, chronological
POSTs (time, provider host, model, phase, purpose and outcome), reported
token buckets and a session total. A manual compaction is a separate run;
background and title work are attributed to the originating run, not charged
again on reuse. Retry is a phase, not an extra charge on top of the same POST.
An Auto assessment appears as a `judge` POST under the model that did the
assessment. When a different advisor was used, its tokens still count but
the answer model's rates do not apply to that POST.

The optional alert uses the sum of **reported** input and output tokens
for this chat in this window. It is not a spending cap. Clear it and refresh
to disable. It neither changes request limits nor stops an answer. The
append-only local detail in `router/usage-receipts.jsonl` contains no prompt,
response content, API key or full URL. It is read only on inspection. Older
aggregate-only calls remain unassigned. Failed or cancelled calls without a
receipt stay unknown. If the cache split is missing or inconsistent, the
lower bound uses the cheaper input rate; exact pricing requires a known
split or identical rates. Cache writes are reported separately and not
priced as misses. Incomplete pricing contributes only a lower bound and a
count of affected calls. A damaged or oversized ledger is unavailable, not
a zero bill. This report does not modify the provider transcript.

For time-varying contracts the local `usageReport(side, tariff)` operation
also accepts this **illustrative** USD-per-million schedule. The current UI
continues to use the single-rate card. Use the opaque `active.route` from an
unpriced report for the same profile. Do not enter an API key, account name
or endpoint in its place.

```json
{"version":2,"rates":[
  {"route":"<active.route>","revision":"sample-a",
   "from":"2026-01-01T00:00:00Z","until":"2026-01-01T08:00:00Z",
   "hit":1,"miss":2,"output":3,"cacheWrite":4}
]}
```

Intervals use UTC POST time, inclusive start and exclusive end. Overlap
on a route, an empty revision or invalid rates reject the card. Gaps and
other routes stay unknown. A separate write charge needs its own applicable
rate; do not use this schedule when multiple TTL prices cannot be resolved.
Output already includes reasoning. `session.priced` counts fully priced POSTs;
`lowerUSD` is not a total when `unknown` is nonzero. Each priced interval
appears as `priceRevision` on the matching POST.

A model request that times out before any body or after only queue comments,
loses its connection before generation, or gets HTTP 408, 429, 500, 502,
503, 504 or 529 is sent again
up to two more times for a plain chat reply and up to six more times for a
research step, which no one waits on reply by reply. Local backoff starts at
two seconds and doubles, up to thirty seconds: 6 seconds of a busy or failing
service for a chat reply, 90 for a research step. For both ordinary replies and summaries, a longer
[`Retry-After`](https://www.rfc-editor.org/rfc/rfc9110.html#section-10.2.3)
is a minimum, not subject to this cap. The service may give whole seconds or
a GMT date. Harness uses the response's `Date` when available to avoid clock
skew. Invalid or expired values leave local backoff in effect; a delay outside
the timer range stops the retry rather than shortening it. You can cancel
while waiting. This applies to [DeepSeek rate limits and service overload](https://api-docs.deepseek.com/quick_start/error_codes/)
as well as other providers that send this header. A rejected
request, a refused key, a partial JSON body on timeout or a stream that has
already produced model output does not trigger this retry. The exception is
a research step, not a chat reply, whose stream the provider broke off after
it began: an error event or failed response in the stream, or a connection
failure, before the response completed. None of that step ran or entered the
history, so it is sent again within the same retries. A chat reply keeps
its visible draft instead, and a stream that timed out, reached a limit or
closed without completing is not sent again. Completed tool
calls stay in history and do not run again.
If the first attempt produced no output, a successful plain-chat retry
remains eligible for later text-only checkpoints and continuations.

A temporary rejection of a tool-free follow-up (a concise retry, the
smaller request after input overflow, or a continuation) can retry just
that request before any new output. Retries use the same backoff,
`Retry-After`, deadline and remaining budget as the original answer. The
two transient retries are shared across segments, not renewed on every
cutoff. A pending continuation keeps its boundary marker. On exhaustion
Harness keeps the visible draft; with no text the question is available
for manual retry.

For ordinary chat, `runs/<run-id>/retry.json` records the session, operation
ID, due time, attempt and phase, not a key, prompt or request body. Reopening
a chat **never sends a retry**. A scheduled retry is paused; a saved text
question may return to an empty composer for review. A newer draft, attachment
or queue takes priority. Once dispatch has started the result may be unknown,
so there is no resend draft. A damaged retry record also leaves the chat
readable without scheduling a request. Cancellation and completion close the
record.

[DeepSeek limits concurrency by account and model](https://api-docs.deepseek.com/quick_start/rate_limit/).
Chats on the same event loop with the same saved credential ID and exact model
on all three official protocols honor a shared HTTP 429 `Retry-After` minimum.
A later shorter wait cannot shorten it. Waiting does not consume an attempt
or reserve tokens. The app cannot infer account identity across credentials.
An optional preflight also respects a server-specified delay on a temporary
error such as HTTP 503. On a gateway it is scoped to the same endpoint,
model and credential. Local backoff is not shared.

Ordinary questions have no cumulative token ceiling. Long runs may incur
additional API costs. You can stop them from the conversation.
The model's context window, output limit per response, request timeout
and automatic compaction still apply. A persistent goal keeps its own
explicit token and round limits, shared by all of its subtasks.

In ordinary DeepSeek chat, when the last public reply was just digits,
Harness asks the model to recheck running totals from the user's changes,
including partial reversals. This is a reminder within the next request,
not a calculator or another model call. Harness does not treat a previous
number as authoritative, rewrite the model's answer or raise the output cap.

An explicit provider context error (`context_length_exceeded` or
`context_window_exceeded`) differs from an output limit. If the first
plain chat request is rejected before producing a reply, Harness can
summarize previous turns even below the local threshold. It resends the
question once, without tools, only after the estimated input shrinks.
Repeated rejection, no earlier turns or insufficient savings stop recovery.
The rejected question stays in the transcript, not in future model inputs;
an empty composer with no queued inputs gets the question back for editing.
An arbitrary HTTP 400, authentication error or timeout is not a context error.

An ordinary main or side question with a completed but blank text reply
(including a bare empty Chat Completions choices array) can use its one
recovery request for a concise, tool-free answer. A transport retry, context
overflow recovery or output-limit retry already spent this opportunity.
The recovery includes only recent public chat context that fits. It never
retries a refusal, an ambiguous stream ending, a tool operation or an
answer that already showed text as if it were blank. A second empty reply
leaves the question available for manual retry without overwriting a newer
draft. Reported usage from both attempts counts.

When a plain text reply reaches the output limit, Harness asks for just
the missing text, without raising the per-request limit. This applies to
ordinary main and side chats without project objects, attached context,
workbench attachments or tool calls. If another cutoff adds new public
text, Harness can continue again, up to three follow-ups in total. A
context summary before the reply does not use this allowance. If an
empty-answer retry or the smaller post-overflow request now produces
public text but reaches the output limit, that draft can continue too.
Only new text advances a draft. A second input rejection, no progress,
or insufficient window space does not restart the original request.

After automatic recovery ends, the transcript distinguishes no answer
request (a summary may already have run), no visible answer, an explicit
provider rejection, a saved prefix and an unverified structured join. The
saved character count excludes diagnostics and discarded suffixes.

For the last saved plain-chat prefix, **Draft continuation** fills an empty
composer. Review it and send to get a **separate reply** in this chat.
**Repair in a copy** instead opens a side chat with earlier public text,
the question, a snapshot of the saved prefix and an editable request for a
complete replacement. Unverified JSON/CSV offers only the repair option.
If that copy also needs repair, subsequent copies keep each saved prefix
once, beside its question and still marked as a snapshot. Branching from
a later message also keeps these pairs. A snapshot is not itself a branch
point, and a live preview captured during generation is not a saved prefix.
Neither action sends anything, replays tools, raises the token cap or
rewrites the original answer. Reopening a chat does not resume a request.
Finish active work and clear drafts, attachments and queued messages first.
If a local edit or a later checkpoint invalidated the saved pair, copy any
text you still want. The ordinary Stop action applies after sending.

Sending the continuation draft or the first input in a repair copy is a
**text-only turn**, even in a workspace with tools enabled. Editing, stashing,
restoring, queuing or reopening a recovery draft does not give it tools.
If restored while work is running, it queues separately rather than steering
that work. Clearing a continuation draft clears its restriction. A repair
copy still starts text-only, even with a replacement question. These actions
never change your tool setting. The next ordinary question uses that setting
subject to the route and history rules below, including the Chat Completions
restriction on missing reasoning.

Each follow-up has no tools. It includes the question, the visible draft,
a temporary instruction, the contiguous public chat history and any
text-only checkpoint. With a valid original input receipt, Harness charges
the added draft and instruction against the remaining window. A turn that
used local excerpts keeps that projection across retries, blank recoveries
and further output limits. Its smaller receipt cannot justify sending the
original long answers again. Harness also sizes the serialized continuation.
When fitting a shorter history without a matching receipt, it reserves
earlier questions and corrections before adding recent answers.
If the required text cannot fit, it keeps the draft rather than silently
dropping a rule. It does not copy native reasoning, tool calls or old
unclassified turns. A successful
continuation becomes one assistant message, including in saved history and
Markdown exports. On ordinary restarts Harness recognizes an exact full
draft or final Markdown section starting at a complete heading. Section
matching includes whitespace and is disabled for fenced code. For DeepSeek
the join is selected from the shape of the draft and its position in the
source, not words in the user's language. A per-draft marker can frame a
literal suffix, including an intentional repetition. For a short row, a
separate restart marker must be followed by that exact row before Harness
can remove the replay. An unmarked suffix in this framed mode is literal.
Boundary instructions and verified markers are not added to saved history.

A unique long match in the current question can supply up to 24 UTF-16
units of source text as a cursor. After a digit, that forward cursor stays
local so it cannot be mistaken for text already delivered. The match alone
does not establish copy intent. To restore **one ASCII space** between
digits, Harness requires both
an explicit unchanged-copy marker from this continuation and a match of
all 23 units after the source space. A literal marker never authorizes an
insertion. Already supplied spaces, repeated source positions, structured
data and code fences cannot trigger the repair. Repairs are counted as
`copySpaces` in context review; missing digits are never filled in.
When a bare continuation at that boundary could equally be a deliberate
edit, or a receipt conflicts with the source, Harness holds the suffix
out of the displayed draft. It asks once for a marked continuation within
the same follow-up and output limits (`source_boundary_retry`). If it still
cannot verify the join, it keeps the earlier draft and reports the stop.
These checks verify the boundary, not the correctness of the entire answer.

For a DeepSeek continuation ending on a
word or digit, a gateway may strip the space at the start of a new message.
Harness can ask the model to repeat a short tail of the current line so the
join is internal to the reply. This also works when reasoning leaves only
a few characters: a single line of up to 24 characters can serve as its own
anchor. Only the exact prefix is removed. For a cut **after** the space following decimal fields,
the anchor can include the last two complete fields and that space.
It is requested before sending, never guessed from a partial echo.
If the model returns only these two fields, even with the final space
trimmed off, Harness requests a marked suffix within the same retry
budget instead of showing the echo as a completed answer. An ordinary
unmarked next field is still valid. Before displaying the suffix, Harness
checks for a padded or doubled echo of the full pair, or a late or repeated
marker. These need confirmation even for a generated list with no source
cursor. A single repeated field also needs confirmation if it conflicts
with a unique source position, or if a generated list continues with a
full 24-character cursor of digits and spaces starting with that field.
A shorter partial echo alone is not enough to remove a number. A repetition
present in the source is preserved. A literal marker can distinguish
an edit to quoted text, but cannot override a bounded run check.

For generated decimal fields only, a complete correction can corroborate
an earlier ambiguous echo without a marker. The first reply remains
private. After the disputed field or pair there must be a full numeric
cursor, not another echo. The second reply must independently supply
exactly that entire remainder, including the ending. Both replies must be
complete and text-only. Harness delivers the second reply unchanged and
records `source_boundary_agreed`. It does not compute missing values,
splice an unverified answer, consult localized request words or increase
any limit. The ordinary queue drains only on success. A clipped, short
or conflicting unmarked correction still keeps the draft and pauses
queued input. Source-copy and explicit edit receipts remain separate.

After compaction, a long generated DeepSeek row made of decimal fields
separated by single spaces has another check. Harness verifies the text
that would actually be appended after removing any verified echo, not
the marker or the overlap. A duplicate separator, a tab or a line break
in the fields, or trailing whitespace on completion requires a fresh
marked continuation. A length stop may end on a single separator. The
existing retry limit applies. Harness does not silently trim, normalize
or rewrite the reply. This check is not a formatting rule for a quoted
source line, a deliberately irregular draft, prose or code.

For a long, uniformly spaced decimal row, a DeepSeek continuation can
also be checked without a checkpoint. If the current question contains
just two unsigned decimal bounds and the draft starts at the first and
advances by one toward the other, Harness checks the whole proposed
suffix before showing it. A partial field can span a length stop. A
completed reply cannot silently skip a field, stop early or go past the
other bound. A single standalone uppercase identifier at a sentence
end after the bounds suggests a possible label, not a required one.
The prompt may be asking **not** to include it. These are structural
checks, not language-specific commands or general proof of intent.
Short or irregular drafts, quoted source rows and ambiguous bounds do
not establish such a run. Harness never fills in missing numbers. A
failed check uses the same single boundary retry; a second conflict
keeps the earlier draft and reports an interruption.

For a single gap in an otherwise complete continuation, the existing
retry asks about the original instruction, not about a replay of the
draft. Only the end of the cut is quoted for a possible correction.
A fresh, standalone confirmation can select the private suffix, but
cannot certify it. A replacement must pass the same boundary checks.

If the first complete reply echoes the last field before an otherwise
valid remainder, Harness holds both readings privately. On the same
boundary retry it asks about the original request without showing the
draft or suggesting a number. A fresh selector can keep the checked
remainder. Repetition also requires the repeat selector followed by
the exact field in canonical decimal digits. Only the corresponding
model-written span is released. A literal reissue of the checked
remainder still works. A join marker followed by the duplicate, a
stale or clipped selector or a different number keeps the draft
interrupted and the queue paused. The choice is recorded as
`continuation_echo_skipped` or `continuation_repeat_selected`; neither
constitutes independent verification. The rules do not depend on Auto,
the output limit, the language or whether the history was compacted.

A complete uninterrupted run of numbers can itself be wrong: a user
may have written an exclusion in words. For a plain, worded range with
no candidate label, Harness withholds the completed numeric suffix. It
asks about the original request without showing the draft or suggesting
a number, using the same boundary retry. A fresh selector can keep the
suffix or name one complete interior field to omit. Only exact spans of
model-written text are selected; a partial field, a published field or
an endpoint cannot be removed. Missing, mixed, stale or clipped choices
and an exhausted retry budget leave the draft interrupted. A model
selection is still **unverified**; only declared constraints can certify
delivery. A bare numeric range with no words needs no such decision.

For a unique numeric join, Harness does not quote the upcoming digits.
The model can write a literal continuation or, for an unchanged copy,
select an exact range of the current question. The latter is available
only when the entire draft uniquely matches the start of the final line,
that line contains only ASCII decimal fields and spaces, and the remainder
fits the remaining output windows (one character per token as an upper
bound). A goal with a cumulative token budget cannot use this operation.
The selector is generated for this request. Only a **complete, text-only,
untruncated reply containing exactly that selector** authorizes the
range. When the model selects an eligible range, Harness appends it
without generating digits, calling tools or reading any other turn. The
audit records `source_span_selected` and the character count. Usage counts
the actual model request and reply. An ordinary stop, a partial selector,
extra text or a stale selector cannot select a range.

The same checks apply when only a few fields fit before the first
cut. A short match must still locate the final decimal line uniquely;
a short prose match does not qualify. A clipped echo is not permission
to repeat fields. If the reply repeats a bounded tail and then supplies
an exact prefix of the remaining line, Harness can hold that prefix
privately for the existing boundary retry. Only a fresh, complete source
selection can use those bytes, and the still-unwritten text must fit
the remaining windows. A mismatch, a stale marker or a second clipped
selection cannot publish the disputed text.

A request citing two adjacent fields disables the ordinary copy shortcut.
An instruction with exactly two decimal references can identify one
space in the source line. References locate the space, not the intent:
no language-specific keywords decide the edit. For a unique pair whose
space has not yet been printed, DeepSeek can select a single operation
in the existing continuation: omit that space and retain everything else.
Harness applies this only to the remaining source, never to the draft or
the model's prose. Bare numeric labels and repeated pairs cannot authorize
this operation. The selector has the same source and budget restrictions
as a verbatim range.

For a uniquely addressed space, a literal edit must match the entire
remaining line except for that one omission. A join marker never excuses
an echoed field, a skipped digit or a second edit. This also holds for a
cut inside a field. A truncated prefix can advance only as far as the
unresolved space. The existing boundary retry lets the model issue a
corrected literal or explicitly confirm an unchanged line. Without
confirmation the draft remains interrupted. Only a complete, text-only
response containing the exact per-request selector can select either
operation. The audit records
`source_gap_omitted` or `source_gap_preserved`, not the selected text.
If a length stop crosses that space, an otherwise exact literal can
supply the common prefix up to (not including) the gap. Harness keeps
those model-written characters private for the one retry. Only the
unwritten remainder needs room in the remaining windows. A fresh
selector must still confirm the operation; a mismatched prefix, stale
selector or second ambiguous reply cannot publish the pending bytes.
This checks the operation and location, not arbitrary natural-language intent.

A literal reply is held out of deltas and autosaves until its terminal
event. Harness checks for jumps, repeated cursors, extra separators and
text beyond the end of the row. A matching prefix of the remaining row
may advance on another length stop; a short terminal answer is not proof
of completion. Explicit edits at the cut and changes in spacing are not
silently rewritten into copies. Dropping multiple spaces from an otherwise
identical digit stream also counts as a dispute: an intentional bulk
edit can still be confirmed. A disputed change needs a marked
confirmation within the existing follow-up budget. Neither a different
gap nor a clipped reply confirms it. If verification fails, the earlier
draft remains available. This checks source alignment, not whether a
model correctly understood an arbitrary editing request.
Fenced code never uses answer text as the anchor. A lone
opening sign or a repeated short row may also use an independent marker.

A limit can also land exactly on the last token. For a long, single-line
DeepSeek draft ending in a literal word supplied at a sentence end in
the current question, the same tail request can offer a separate completion
marker. It is not offered for numbers or partial identifiers. Only an exact,
untruncated text-only receipt
for this draft confirms it without appending more text. A bare tail echo
is not confirmation. The marker does not become part of the saved answer.
This uses no extra request and does not raise the output limit.

If the **whole** draft is one short word supplied at a sentence end
in the current question, asking the model to echo it would make a
complete answer indistinguishable from an empty continuation. Instead,
the same tool-free follow-up asks the original question without giving
the model its draft or an echo instruction. A complete answer must
reproduce the word exactly or extend it from the first character.
A conflicting answer or a second cutoff at the same word keeps the
draft interrupted. Numbers and fragments of longer words do not qualify.

For DeepSeek chats asking for JSON where the draft begins with an array
or object, Harness buffers the final suffix and checks the joined JSON
before reporting success. At each additional length stop in an undeclared
JSON reply, a syntax error before the cut rejects the fragment; an unfinished
token can still continue. If a bare fragment repeats the entire draft with
more than an opening delimiter, Harness keeps it private. The next request
uses that cursor once. A complete literal join takes priority (the repetition
may be a nested value). Only when that fails can the exact restarted document
itself be used, and it must pass the same complete JSON check. Neither a
common substring nor a partial match authorizes trimming. A failed repair
retains only the last public draft. Explicit output contracts still require
their own checks.

If DeepSeek returns only the exact join marker after a short CSV cut,
Harness uses the existing structural correction to ask for the CSV from
the first row, without sending the marker or the partial assistant reply.
The response must reproduce the full public prefix and make progress.
Another cutoff uses the normal checked cursor within the original budget.
An undeclared repaired CSV must parse with consistent record widths;
this does not verify the requested values or establish that no row is
missing. A declared contract still checks the final delivery.

For both JSON and multiline CSV, adjacent
digits at the join may indicate a lost separator. An invalid document or
ambiguous join can use one correction within the same three-follow-up
limit. For a long tail without a repetition request, Harness moves the
cursor back by at most 24 characters in the temporary request and checks
that the regenerated value matches the known text exactly. It never
invents punctuation. On failure, the earlier draft remains unfinished;
the rejected suffix is not exported or sent as history. These checks
do not validate an arbitrary schema, CSV dialect or data values.
All requests count toward usage. Stop cancels the continuation.

A generated numeric run can suggest a gap but cannot establish the user's
intent. If a complete continuation reaches the bound and omits one number
or a possible final label, the existing boundary retry can offer a fresh
selector for those exact candidate bytes. A stale, clipped or mixed selector
does not count. The other option is to issue a corrected suffix. Harness
never inserts the number, guesses whether an ending is forbidden, or marks
a model's selection as independently verified.

If every field is present through the final number, a literal continuation
marker can select that exact stopping point in the first reply. For an
unmarked answer the same retry asks only whether to keep those bytes or
append a model-supplied space and label. A marked replay of the identical
suffix also confirms the stored candidate; the frame never replaces or
rewrites its whitespace. A changed number, an early stop or a stale control
cannot select that candidate. An explicit output declaration still takes
precedence over all such choices.

**Output constraints in main and side text chats.** To require a check,
put a `neverd-output` block at the very beginning of the message, followed
by your question. This opts just that plain chat turn into a tool-free
text reply. It is not a setting carried by a summary, attachment or model
response. For example:

````text
```neverd-output
{"format":"fields","separator":" ","range":{"from":5,"to":1,"omit":[3]}}
```
Return the integers from 5 down to 1 except 3, separated by single spaces.
````

With **Auto** and at most 128 available output tokens, a declared range
that determines every value can start with thinking disabled. This applies
only to a tool-free first answer on the supported DeepSeek or Morph route.
It covers fields, JSON arrays and one-column CSV without an additional
schema. It never edits the configured profile, increases the output budget
or sends a separate routing request. Other schemas, extra columns, manual
effort and ordinary questions keep their existing policies. Delivery still
has to pass the same check.

- `fields` splits on the exact nonempty separator, without trimming. An
  optional `ending` is one required final field, outside the sequence and schema.
- `json` checks a single JSON value with unique object keys. Example:
  `{"format":"json","schema":{"type":"array","minItems":2,"uniqueItems":true}}`.
- `csv` requires a positive `columns` count for every row, without a header.
  Commas, LF/CRLF, quoted cells, doubled quotes and embedded newlines are
  supported. For instance `{"format":"csv","columns":2,"column":1,"range":{"from":1,"to":4}}`
  requires four rows numbered in the second column (zero-based index).

`schema` is a nonempty JSON Schema draft 7 object checked with the same
validator as `--output-schema`. It applies to JSON as delivered, to fields
as an array of strings, and to CSV as an array of arrays of strings.
`range` checks consecutive signed 32-bit integers, inclusive in either
direction, with optional distinct in-range omissions. It checks a flat JSON
integer array or exact decimal spellings in fields or a CSV column (default
0). JSON and fields require a range or schema. Unknown declaration options
and malformed declarations fail before the model request.

A declared reply is buffered until the **whole** answer passes, including
across cutoffs. A mismatch interrupts the turn without publishing the
candidate or running pending requests. The transcript and Markdown export
distinguish `delivery: verified` (declared constraints only), `delivery:
unverified` (ordinary generated text), and `delivery: mismatch`. A transport
status of `succeeded` alone is not a verification result. Edited replies
do not display the old check. Neither format nor ordering establishes the
factual accuracy of a free-form answer.

If thinking consumes the output allowance before any answer is visible,
the first DeepSeek follow-up asks for the original format and all required
entries, regardless of language or whether a particular format was named.
An empty answer is not a request to shorten a list or omit fields. It uses
the same public history, without a partial assistant message. Neither
the retry instruction nor the continuation instruction becomes a
user turn in the conversation. On supported DeepSeek routes, this attempt
and subsequent continuations request no thinking so that even a small
window can carry public text. The first request, output cap, number of
follow-ups and next user turn are unchanged. If thinking exhausts that request too,
Harness returns the question to the composer instead of retrying indefinitely.

A recovered answer does not calibrate the whole conversation to a smaller
retry. The original input measurement plus the estimated public suffix
stays labelled estimated, including after reopening. This baseline belongs
to the matching profile, checkpoint and retained turns, not a different
model or an edited history. It does not create a cache hit or change billing.

If the allowance runs out, a cutoff makes no progress or the service is
unavailable, the next message can pick up from the saved public text, even
after reopening the chat. This also applies when a plain text stream ends
without its final event, reports an explicit in-stream service interruption,
times out, disconnects or exceeds a byte limit. Harness labels the saved
text as unfinished, including any new public text already displayed during
a continuation. Failures without usable text do not insert a synthetic
assistant error into future requests. The transcript still shows the
interrupted or failed status.

After an unexpected exit, reopening a main or side chat sends no request.
A completed public reply can outlast a failed transcript write. Harness
pauses the queue, reports **Save pending** and keeps the answer available
to copy. Reopening the project restores it locally only when the saved
completion, run and question match the unfinished transcript. A partial
stream, cancelled reply or preflight checkpoint is not a completion.
Harness can restore an autosaved, unfinished public text reply and its
question once, without changing a newer composer draft. It checks the
session, run, saved messages and preceding context before doing so. A newer
commit takes precedence. If the records no longer match or the context is
unreadable, the transcript identifies the skipped draft so you can copy
what you need. Text that had not reached autosave cannot be recovered.
This does not resume cancelled work, replay operations or reconstruct
private reasoning.

DeepSeek Chat Completions distinguishes [resource exhaustion from an
aborted reply](https://api-docs.deepseek.com/api/create-chat-completion/).
An explicit `insufficient_system_resource` on the opening, tool-free POST
with no public output can spend **one** of the existing transport retries.
An earlier transient failure still counts. Reasoning-only spend stays on
the first request; `model_retry` marks `providerStop` and `mayBeBilled`.
Missing usage stays unknown. If the allowance is exhausted or the resource
stop repeats, the unsent question can be edited. Visible text (including
whitespace), calls, refusals, filters, `aborted`, cancellation and an
incomplete stream do not authorize this retry. Reopening does not resend.
These are not output-limit retries. In [DeepSeek thinking mode](https://api-docs.deepseek.com/guides/thinking_mode/),
requests advertising tools require native reasoning fields on earlier
assistant messages. A joined or unfinished reply is public text only.
When that history lacks the required fields, the next ordinary chat request
uses a text-only exchange rather than inventing reasoning or replaying a
partial operation. The context meter explains when this affects the current
history. Choose **New conversation** there to start with clean history; the
original chat remains available.

Alternatively, choose **Quote in a new chat** in the context meter of
an idle standalone main or side chat. Select public questions or completed
replies and check the exact draft and omitted count before choosing
**Create draft**. The new chat is of the same kind. Nothing is sent.
Only the selected text is quoted in transcript order. No hidden reasoning,
inherited messages, attachments, queued actions, history or grants transfer.
The project’s normal settings still apply. If the source changes, reopen
the preview. This is not a handoff to another application or project.

For other requests that reach the output limit, Harness asks
once for a shorter reply instead. That path uses the short-reply
policy without switching thinking back on. If the limit is reached again, the chat
marks the reply **interrupted**, not failed or complete. Public text stays
visible, but unfinished replies and calls are not used as completed model
turns. You can send another message in the same conversation. Pending
messages wait for your decision; a persistent goal does not advance
automatically. Structured output still requires a complete, validated
answer. Other failures, including malformed responses, are not treated as
output limits.

## Investigation interactions

The right sidebar starts hidden. Its view menu opens **Research log**, **Function evidence**
and **Change review**, in addition to files, object progress, memory and side chat.

- **Execution records:** expand a reply's execution row to inspect actual tool
  requests, results, object/delegation identity, duration and skipped calls.
  Completed records are read from the saved run JSONL after restarting.
- **Follow-ups:** while a task runs, type a message in the main or side
  chat. Two actions appear above the composer. **Queue for the next round**
  keeps the message out of the current task and sends it after earlier
  work finishes. **Add to the current task** (Alt+Enter, Option+Return on
  macOS) sends a correction now. The square button still stops the task.
  When idle, Enter sends as usual. Shift+Enter inserts a new line.
- **Enter during a task:** the return symbol marks the default action,
  initially **Queue for the next round**. Change it in **Workspace settings
  → General → Enter while a task is running**. The desktop and terminal
  share this preference in the same Harness home. Clicking an action or
  using its shortcut affects only that message.
- **Corrections:** adding a message supplements the original request.
  Asking for progress does not end the task. A correction
  replaces only conflicting requirements unless you explicitly cancel or
  replace the task. Completed tool results and unfinished plan steps stay
  available. Interrupting the first reply does not turn an ordinary chat
  into a research submission. Harness stops waiting for the old model answer,
  accounts for that request and sends the correction in the same run.
  The live row acknowledges receipt without waiting for model output.
  It switches to model activity on an actual stream update, then to the
  answer. If the interrupted reply was already visible, the transcript
  temporarily shows up to two lines of the earlier draft. This is a view
  of public text, not an answer, a history entry or input to the model.
  It goes away when the run ends or you leave the conversation.
  The provider may still charge for the interrupted request. An active tool
  finishes first; unstarted calls receive explicit skipped results to keep
  each call paired with a result. Corrections survive context compression.
  Images, a different object scope, a text-only recovery or a task that
  cannot accept corrections use the queue instead.
- **Stop:** click the square button or use `/stop` to cancel the run and
  pause queued messages. Words sent in an ordinary update are not commands.
  The model decides what they mean in context. For example, a request to
  stop looking and summarize existing notes can still need an answer.
  Automatic reasoning still recognizes requests to think deeply in your
  language, including in follow-ups. A manual effort setting takes precedence.
- **Sending and delivery:** the editor shows your message immediately.
  If the local runtime rejects it, the draft returns. An update goes to the
  running turn, not to a second model request for a quick acknowledgement.
  Earlier conversations keep any brief replies and their recorded usage.
- **Send later:** use **Ctrl+Shift+Enter** (⌘+Shift+Enter on macOS) in the
  composer or choose **Queue for the next round**. To redirect the current
  task with a queued message, click **Steer** (the arrow in a narrow pane)
  or press the same shortcut with the row focused. This sends its saved text
  and references, not the current draft. Other messages keep their order and
  a paused queue stays paused. Stop pauses dispatch. Reopening never sends
  queued requests automatically. Main and side drafts and queues are separate.
- **Manage the queue:** collapse the count above the composer or hover over
  a request to move it up or down. With the row focused, use Alt+↑/↓
  (Option+↑/↓ on macOS) to move it and Enter to edit. Clicking a request
  pauses the queue, not the current answer. **Pause queue** does the same
  without opening an editor. The editor keeps the original
  attachments and scope separate from the composer. Save with Ctrl+Enter
  (⌘+Enter on macOS) or cancel with Esc. Both leave the queue paused.
  Further questions join the queue until you choose **Resume queue**.
- **Context references:** use **+** or `@` to attach a registered object or
  function/address. File previews, evidence and selected text can be captured
  too. Chips show the exact captured data and can be removed. Enqueue freezes
  those references; later draft edits cannot change them. Dispatch rejects
  removed or changed object identities. Selected text can also seed a new side
  conversation with the main-history snapshot.
- **Evidence:** ND queries persist object/hash/run/query/revision identity and
  their text under `.nd-harness/evidence/<id>/`. Large process-local MCP snapshot
  URIs are paged into local files while the producing process is alive. Partial
  capture remains explicitly partial. Historical evidence never resolves an old
  resource serial against a replacement process. Open evidence links in answers
  or execution records; the inspector can request C, disassembly, xrefs or CFG
  directly. These are ND's results, not model-generated source. CFG currently
  uses the native textual result. **Cross references** reads a snapshot without
  taking focus from the investigation. The inspector lists the saved address,
  kind and location, with **Show raw data** for the original text. Hover to
  follow an address and its location across the same row. In a long list,
  the arrows and range stay below the scrolling text. They page through the
  saved rows without sending a query. Viewing the raw data and switching back
  keeps the same page. Use **Open references in NeverD** (or press **X**
  while the inspector has focus, outside an editor) for the live references
  dialog. It shows
  incoming references to the saved target (or outgoing for a saved outgoing
  query), not the operand under the workbench cursor. As with **Open in the
  NeverD workbench**, the target comes from the saved evidence ID, not whatever
  happens to be in the query field.
  Native reads preserve the resolved RVA and view, project path, input hash,
  source revision and a fingerprint of the committed worker history. A worker's
  revision counter alone is not portable between processes. Existing
  [instance routing](../../docs/gui.md#links) prefers a live project. Choose
  among identical builds or confirm a moved project. Missing provenance,
  legacy captures, external MCP results, partial snapshots and stale state
  stay available as historical text. A missing page or premature end keeps
  only the verified prefix; resource offsets count Unicode characters, not
  UTF-16 units or the byte offsets used for saved files. Saved text whose
  size no longer matches its record is historical only. The inspector uses
  the [same location check](runtime/WorkbenchLink.cpp) as navigation and
  native rename review. Its display hints do not authorize a handoff.
  Register a new build separately.
  Switching between the worker and an external MCP provider takes effect on
  the next inspection; it never relabels an in-flight result. In the chat
  plugin, only a complete, successful read by the same attached worker can
  navigate, and the workbench checks the project, session and revision again.
  Neither a typed address nor a saved conversation is a live location.
  Code and graph links use the returned function entry. Disassembly needs
  a decoded row before filtering. For cross-references, the worker checks
  that it can read one byte at the target at that revision. A function with
  no incoming references can still be opened; an unmapped address cannot.
- **Return a selection:** Keep the destination conversation open. After the
  verified jump, select code and type a question in the plugin. Choose **↗**
  instead of Send. Review the destination, address, source evidence ID and
  selection. Confirmation adds a saved observation and reference to that
  draft, without invoking a model. Cancellation or a project change does not
  transfer the observation. The link does not merge chats, settings or grants.
  See the [multilingual workflow](../../docs/harness-architecture.md).
- **Research steps:** `read_research_plan` / `update_research_plan` maintain
  per-conversation steps, outcomes, evidence links and unresolved questions.
  The main goal is displayed separately. Completed steps without ND evidence
  are labelled accordingly; a model-reported step is not a proof. Steps alone
  never launch another request. Side plans have their own session directory.
- During an investigation, evidence receipts get short references local to the
  run. `update_evidence_notes` can record and revise findings and questions when
  a longer investigation needs them. An accepted `submit_result` ends the task
  once prior tool calls have finished. A reply without research reads can use
  the ordinary response path.

### Qualifying the desktop handoff

[Matching pull requests](../../.github/workflows/harness-handoff-pr.yml)
from this repository to `dev` automatically request the real-engine matrix,
including on draft PRs. Open the test link in the request summary or find
**Harness handoff** under [Desktop GUI](../../.github/workflows/gui.yml)
for the PR's latest commit. A successful request is not a test result.

If the run is missing, or for a [manual qualification](../../.github/ci-policy.md#harness-handoff),
replace `BRANCH` with the reviewed branch in this repository. Leave the
automatic commit guard (`handoff_head`) empty:

```sh
gh workflow run gui.yml --ref BRANCH -f handoff_only=true
```

One run tests the real engine and worker on Windows, Linux and macOS instead
of the default fixture SDK. It checks both floating chat routes and the
[MCP tests](../neverd-mcp/README.md#verification), including the solver
through both providers on every host. Each host builds the same PE input
without executing it. No model, key or paid request is required. Link the run in
the PR and check all three hosts before merging.

For a local Release desktop build with Harness and
`NEVERD_WORKER_REAL_ENGINE_TESTS=ON`, build `NeverDHarnessHandoffTests` and
`NeverDHarnessChangeReviewTests`. Set `NEVERD_HARNESS_ND_WORKER` to the
matching worker executable and `NEVERD_HARNESS_FIXTURE` to the non-executed
PE built from [message_codec.c](tests/fixtures/message_codec.c) as in the
workflow. Run from the repository root:

```sh
ctest --test-dir build-release -C Release --no-tests=error -V \
  -R '^NeverDHarness[.](Handoff|HandoffStudy|ChangeReview|gateway_protocol)$'
```

Require all four tests and no skipped cases. The linked test drives the
standalone Evidence and Changes QML panels, workspace client, CLI subprocess,
workbench window, plugin and worker. When run alone it can also build its
own fixture with Clang and lld-link; ChangeReview needs both variables.
With those variables still set, build `neverd-gui-native-ui-tests` and run
`ctest --test-dir build-release -C Release -V -R '^NeverDGuiNativeUi$'` to
exercise both the attached worker and external MCP in the floating chat.
The worker case checks both link entry points, a revision change and reopening
the transcript. Without the real fixture this chat test runs only the MCP case.

Desktop correctness is not evidence of a better default. Compare all four
routes with the same engine and inputs: direct workbench, embedded assistant,
external agent with NeverD MCP, and linked Harness. Use one anonymous block
per participant. Rotate route order and use equivalent unseen variants.
For a single function, ask which return value identifies a checksum mismatch;
for a cross-object task, compare two builds and locate the first difference
in accepted input. Keep ground truth separate. Have a second person blind to
the route verify the answer, citations and proposed changes.

Copy the [blank CSV worksheet](tests/fixtures/handoff-study-template.csv)
outside version control, or generate the identical sheet with the first
command below. Use a different anonymous block number per participant.
Run the second command on completed rows from the repository root:

```sh
python3 -IB tools/neverd-harness/tests/HandoffStudy.py --template > build-release/handoff.csv
python3 -IB tools/neverd-harness/tests/HandoffStudy.py --report build-release/handoff.csv
```

Use ISO dates. Record correctness (0/1), analyst and independent review
seconds, incorrect changes accepted, and measured model spend in USD (zero
for no model). On the next calendar day, time recovery of the question,
cited location and last decision. Leave missing cost or next-day fields
blank. The report separates both task classes, sums human time per trial,
shows medians and counts, and does not turn missing measurements into zero.
Keep raw ledgers out of the repository. No human observations are bundled.

For a prospective comparison, generate a new directory outside the checkout
and **save the printed plan digest separately before starting**:

```sh
study="$HOME/handoff-trials"
frozen_digest=$(python3 -IB tools/neverd-harness/tests/HandoffTrials.py --prepare "$study" --blocks 4)
printf "%s\n" "$frozen_digest"  # record outside the study directory
python3 -IB tools/neverd-harness/tests/HandoffTrials.py --report "$study" --digest "$frozen_digest"
```

One anonymous numeric block per analyst; use multiples of four to balance
starting routes. Follow the frozen order in `plan.csv` and record ISO dates,
analysis seconds and measured USD in `analysis.csv`. Give the independent
reviewer only the shuffled `review.csv` and anonymized work keyed by trial,
not the plan, costs or routes. Use the same anonymous participant numbering
for reviewers; self-review is rejected. Enter verdict, review seconds and
wrong acceptances and how many were accepted without verification (a
subset, not additional errors). Record next-day recovery separately in
`resume.csv`, including across month and year boundaries. The new
`recovery-v2` plan requires counts of human corrections in both sessions.
Record active time in seconds including corrections, excluding overnight
time and independent review. Enter measured model USD separately each day;
leave unknown costs blank, not zero. Give only the anonymized recovered
work and shuffled `recheck.csv` to a non-participant reviewer for that
trial. Use decimal points. Do not
substitute a lower-bound estimate for measured spend.

Keep every assigned ID in each sheet, leaving unobserved stages blank. The
report checks roster, order, stage completeness and calendar dates. It
separates planned, analyzed, independently reviewed, resumed, costed and
fully paired counts by task and route. Accuracy uses reviewed observations;
USD per correct result includes errors and requires complete costs and reviews
for the cell. Missing measurements print as null. The coordinator still has
to verify blinding, distinct people and equivalent variants. A self-test,
empty plan or synthetic benchmark is not a human outcome and never changes
the default desktop entry point.

The two correct-only medians include review time. Recovery without an
independent verdict counts as a visit but not a verified pair.
`usd_per_correct` still covers day one. `usd_per_both_correct` charges
all attempts on both days (including mistakes) against trials verified
correct on both days. Missing reviews or prices, or no such successes,
leave this cost unknown. A legacy plan still reads its original three
sheets and cannot provide the second-day verdict or correction counts.

### Reviewed ND changes

`propose_change` generates a persisted review item for a symbol name, address
comment, function declaration or local C types. It captures the actual ND
before-value, proposed value, rationale and optional saved evidence. Evidence
is cited by record label or evidence ID, as in `submit_result`. Type
proposals also list affected `type_names`; only these declarations are shown
in the review. Other kinds can omit that list. A name or comment equal to the
current value is reported to the model and never becomes a review item. The full rendered library's hash is retained for drift checking,
without copying the system-header library into each review item. Proposing
does **not** change the ND project.

**Apply change** is an explicit user action. It requires idle analysis, side chats
and inspector jobs for every open Harness project referencing that source path.
Cached read-only engines are retired before starting a separate writer. The
client rechecks the binary fingerprint and before-value, uses the existing ND
worker revision/writer lock, saves staged changes, and records the engine's
history receipt. `neverd-worker` is resolved beside the configured MCP or GUI,
beside Harness, then through `PATH`; it must have its matching engine library.
If a workbench owns the writer lock, use **Review in workbench** for a
supported rename instead. A lock refusal before dispatch leaves a pending
rename available for review. The workbench advertises its handoff operations
even without the chat plugin. Harness checks for both the requested edit and
receipt lookup before recording an intent. Other standalone changes still
require closing the writable session first.

**Review in workbench** is available for a pending rename backed by current
native evidence for the same sidecar project. No provider is required: query
a named function in Evidence, enter a new name, choose **Propose rename**,
then open Changes. The live workbench displays the current and proposed
names and cited excerpts. Cancel leaves the proposal pending. Approval does
not save staged notes. Save or discard them separately and refresh evidence
if the project changed. An unpacked database, another project with the same
bytes, a changed name, or a replaced session cannot authorize this write.

The workspace records an uncertain intent before submission. The active
writer journals the proposal ID and report digest with the rename. Success
requires fresh name and history readback. **Check receipt** after an interrupted
reply only checks that marked history entry and the expected name; an unknown
result never triggers a second write. **Undo in workbench** requires the
matching current history and a second explicit confirmation. Neither the
tools-only gateway nor the attached model receives an edit method.

**Undo this change** requires the current history head, cursor, total and source hash
to match the recorded receipt exactly. It never searches backwards for a similar
entry or undoes an intervening command. ND history currently has no persistent
command UUID; this is a state-matching undo contract, not proof of command
identity after an externally reconstructed identical history. A conflicting
undo keeps the item's applied status and records the reason. Use ND's own
history UI for more complex histories.

Write intent is persisted before submitting a mutation. Lost acknowledgements
remain `uncertain`. A confirmed apply is recorded as `applied_unverified`
**before** requesting the history receipt. A crash or invalid history reply
at that point cannot turn the saved change back into a retryable failure.
Neither state is automatically retried or reported as unchanged.
Applying and undoing comments both include a durable save. Worker exit releases
the writer before the UI reports completion. The original input binary is not
patched; these commands modify ND project metadata and type declarations.

## Side conversations

Opening a new side conversation captures the main conversation at that moment.
It inherits the existing checkpoint, completed model/tool exchanges and visible
history. A main turn still in progress is captured as public evidence: completed
tool results remain available, pending calls are labelled pending, and unmatched
native calls are not replayed. Creating a side conversation sends no model request.
Expand **Inherited messages** to inspect what was copied.

For an earlier cut, choose **… → Branch from this message** under a completed
or partial answer, or hover over a saved question or focus its actions to
open the same menu. The
same menu on a saved question offers **Rewind to this question** with a
preview. On a reply, choose **Jump to question** to visit the prompt or
**Add to draft** to append its answer without sending. Alternatively
choose **/compact → Branch before last compaction** at the last committed text
checkpoint. This shortcut needs a recorded turn boundary; older sessions can
still branch from individual messages. Review the excerpt and counts before
confirming. A changed selection needs a new preview.

This historical branch copies only public message text through the selection.
It excludes later turns, failed or pending replies, drafts, attachments,
execution data and usage. An unanswered question is history, not a new
request. The summary count is zero by design: a newer summary may contain
later answers. No model call or external rollback occurs. The side panel
opens on the new branch; its next request follows normal context limits and
compaction rules. The original conversation stays in place.

Workspace clients call `previewBranch(messageId, side)` and then
`branchFromMessage(messageId, side, revision)` with the returned revision.
An empty message ID selects the pre-compaction boundary. The preview also
returns `through`, `kept`, `summarized`, `omitted`, `later` and `excerpt`;
`later` is part of `omitted`, not an extra count.

After that fork, each side conversation has its own draft, transcript, context,
compaction and runtime. Later main messages do not silently update an existing
side conversation; use **+** to branch from the latest main context. Main and side
requests can run at the same time. The history selector restores earlier side
conversations, including after restarting the app. **Quote** explicitly copies an
answer into the main draft without sending it or changing the main model history.

Side conversations share their project's registered analysis objects, report
folder and long-term object memories. Their model contexts and usage are separate;
they do not inherit running tool handles or the main goal scheduler. Run records
include the session ID, and the copied transcript records its fork timestamp.

## Persistent goals

Choose the bookmark in the title bar or type `/goal` in the main input to
enter an objective. New goals default to **256 rounds** and **no cumulative
token limit**. Leave the budget blank for **Unlimited**, or enter a positive
whole number to cap usage. Clear the field to remove an existing cap.
The desktop passes and saves an explicit zero for Unlimited; a missing,
negative or malformed budget is not a valid saved goal.

The positive round limit counts rounds from the start of the goal, including
the first round. Each uses the project runtime and main context and can
make several model requests. This is not a polling interval or a limit on
individual requests. Unlimited goals still record usage, and model context,
output, provider limits and charges still apply.
Saved goals retain their own limits. The round count is not a percentage or a
target; a verified goal can finish on its first round.

Before the final answer, the model reports progress through `report_goal_progress`:
`continue` requires a concrete next step, `completed` proposes completion with
evidence, and `blocked` records why progress needs attention. A final answer
by itself does not establish completion.

Only the controller advances the round. A malformed report can be corrected.
After the first valid report, the tool disappears until the next round.
Another report in the same round, even in the same response, stops that run
and preserves the first report. An accepted report may immediately precede
`submit_result` in one response. This does not waive the final submission
checks or the independent review.

- **Continuing:** A successful `continue` schedules another round without an
  extra model check. Three consecutive rounds without a new, nonblank evidence
  line stop automatic continuation. Case, whitespace, line order, a leading
  Markdown list marker and changes to the summary or next step do not count.
  For example, changing "1. Total: 12" to "2. Total: 12" is not progress.
  A change to 13 is. The original evidence stays intact for review.
  This is a repetition check, not semantic comparison: rephrased or
  fabricated evidence can still look new. Explicit resume opens a fresh
  progress window seeded with the most recent report.
- **Reviewing completion:** Only a successful, non-partial completion candidate
  gets a separate request to the configured model. No tools, previous chat or
  write access are supplied to the reviewer. It receives the objective, the
  report, the preceding evidence, evidence IDs, submitted result and final
  answer. A pass must map every nonblank objective line to quotations from
  the current evidence or exact observed IDs. When the reviewer cites a
  line number, Harness takes the text directly from that round's evidence.
  Blank and missing lines are rejected, as are altered quotations. A shared
  line is shown once with the numbers of all requirements it supports.
  Put distinct criteria on separate lines. The host checks coverage and
  quotations, not the truth of the claims. This is a second inference, not
  a test run or another provider.
  Each review allows up to 2,048 output tokens including reasoning, subject
  to the model output limit, remaining context and goal budget. With default
  effort on the recognized Morph DeepSeek Responses route, the reviewer
  requests `reasoning.effort: none` to leave room for the verdict. This
  changes neither the worker's requests nor the saved settings. Other routes
  and explicit settings keep the existing short-reply policy. Truncation
  stops the review; it does not cause a retry.
- **Resolving gaps:** If the reviewer identifies a fixable gap it becomes the
  next step, subject to the same budget and round limit. The same gap twice
  without new evidence stops the loop. A blocker, failed review, malformed
  verdict, unverifiable citation or missing coverage cannot grant completion.
  The goal strip shows the stop reason, including a blocker reported directly
  by the worker. Open **Details** to inspect the original objective and copy
  the review note. Review text is separate from the conversation.
  A goal allows at most **three review requests** across edits, resumes
  and restarts. After that, start a new goal explicitly rather than silently
  resetting the allowance.

**Pause** cancels the current task tree and prevents another round. Manual main
requests also stop automatic continuation. Completion, a blocked/missing progress
report, a model/tool failure, or a token/round limit stops execution with a visible
status. Editing/resuming preserves accumulated usage and round counts. Closing
the app preserves progress; interrupted goals always require explicit resume on
reopen. No background scheduler is installed.

The goal's usage is cumulative input plus output across the main task, delegated
tasks, compaction and completion checks. A review is billed to the work round
that requested it, not another round. This differs from the ring's current-context size.
Before a request, the runtime reserves estimated input plus permitted output
and checks the remaining budget if capped. It settles with provider usage when available.
Missing usage is labelled estimated; failed and interrupted requests without
metering conservatively retain their reservations rather than resetting the
allowance. If this exhausts the budget, the strip marks the estimate and
Details preserves the failure instead of retrying. Actual tokenizer counts
can differ from the admission estimate, so this is not an exact billing cap.
Persisted pending reservations are also charged conservatively after interruption.
Recorded findings and tool receipts remain available for manual review.

## Execution and analysis boundaries

Failed/cancelled turns preserve the question, completed tool results and visible
failure summary. Announced calls without results receive explicit interruption
results; these do not establish whether a tool effect completed and must not be
replayed automatically. An explicit continuation can reuse the evidence already
obtained. Invalid saved context is reported without replacing it.
Changing provider identity uses previous visible question/answer pairs rather
than forwarding opaque continuation data to another provider.
Older v2 contexts with a null `requestOnly` from a profile switch are
repaired on the next write only for an exact migrated public pair. The
original is preserved as `router/context.json.before-request-only-v2`.
An unrelated backup or a malformed pair stops the migration.

The project conversation and its subtasks have no model-call count
limit. Request counts are progress statistics, including compaction requests;
they never disable tools, force a final answer or stop a task. Obsolete
`maxSteps` settings in older configuration files are ignored and are omitted
when settings are next saved. Context compaction and user cancellation remain
available. Goal token usage and reservations remain shared across all contexts.

Independent object queries in a batch can overlap on separate workers.
Each conversation can use up to `maxAgents` read slots. Reads of the same
object serialize even if one uses a name and another uses its ID. A busy
object does not block a different one in the same group of reads. Edits,
other serial tools and delegation all end that group. Explicitly concurrent
delegations can still overlap each other. Results enter the conversation
in the original call order, not completion order.
`maxAgents` counts the primary conversation and starting or active subtasks.
Set it to 1 or set `maxDepth` to 0 for strictly single-agent operation.
The primary conversation queues excess independent tasks. A nested task
with no slot available returns control to its caller to avoid deadlock.
Multiple subtasks can work on the same object without sharing transcripts.
Cancelling stops model requests and propagates through NPH to children.
An engine computation already in progress may finish after cancellation.

Completed project and side conversations persist. After taking a slot, a
named worker saves the assignment and context before its first model request.
It saves again at supported effect checkpoints and on turn completion. A
queued task cancelled before it starts leaves no new thread. Restarting
Harness does not repeat an interrupted request: ask to continue by name.
Archiving preserves a chat's workers. Deleting a chat removes its saved
workers, including those of deleted side chats. Subtask evidence
stays in the run log. Existing object transcripts remain on disk and are not
loaded by new subtasks. Per-object long-term memory remains separate.

ND analysis uses one read-only `neverd-worker` process per object in a
project runtime. The worker is found beside the configured GUI or Harness, or
on `PATH`, and uses its matching engine library. The native catalog and
`neverd-mcp` share query schemas, argument validation and result formatting.
Object identity is verified before process start and when the worker opens
the image. The bundled chat plugin uses the same tools against the attached
workbench session. An explicit external MCP path selects that provider.
Tool answers name an object's file and the debug files read with it, without
the folder the host keeps them in, and a failure to open an object names the
object. An external provider is asked for the same through the `neverd.nameFiles`
client capability. In the answers of a provider that does not say it names
files, the Harness gives the input's location as its file name where that
location stands whole; a longer path that starts with it, such as a source file
beside the input, is the image's own record and stays.
The `read_project_file` tool is scoped to ordinary UTF-8 project files outside
private state; reports create new files. This scope does not sandbox host
commands. Shared object memory follows the opt-in hash
index. Private conversations are not shared between projects.

## Implementation boundaries

- `HarnessCli.cpp` owns the command entry point and desktop handshake.
  `platform/JsonStdio.*` handles standard streams for both desktop and gateway
  protocols. Only desktop clients speak `client/HarnessProtocol.h`.
  `client/WorkspaceClient.*` exposes workspace state to QML; both frontends
  use `client/HarnessProcess.*` to assemble transcript updates.
- `bridge/` maps desktop messages to application actions and projects only
  public chat and execution fields to the workbench. The read-only preview
  lives in `app/HarnessWorkbenchController.*`. Preparing an attached session
  reopens the current project under its ordinary lock and drops the preview.
- `runtime/WorkbenchLink.*` checks locations and handles discovery and IPC for
  both navigation and change review. It does not choose an investigation or
  commit a live edit. `app/WorkbenchHandoff.cpp` binds the user's selection
  to the active conversation; the workbench owns live approval and writes.
- `project/ProjectStore.*` owns persistent schemas, validation, binary identity
  and memory exchange. It has no QML or model-provider dependency.
  `GoalState.*` owns persisted objective validation and interrupted-run recovery.
- `platform/AppPaths.*` resolves user directories and executables.
  `../neverd-harness-gui/platform/HarnessWindowFrame.*` adapts Qt Quick input to the same QWindow-only platform
  frame sources used by the ND workbench. Caption metrics and chrome colors
  also come from the workbench's definitions; no GUI widgets or analysis
  services are linked. No platform shell commands or developer-specific paths
  are used.
- `models/` owns endpoint/profile validation, credentials, streaming codecs and
  asynchronous HTTP. Only complete successful model turns dispatch tools.
- `ToolCommands.*` handles CLI and workspace `manageTools` requests.
  `gateway/ClientRegistration.cpp` reuses the MCP setup writer and checks
  existing user settings before committing an addition. It uses toml++ to
  read Codex tables while preserving the original TOML text.
  `gateway/BackupCipher.*` uses [Monocypher 4.0.3](https://monocypher.org/)
  (BSD-2-Clause; pinned source archive, notice installed in
  `share/neverd/licenses/monocypher`) and the existing native credential
  backends. See the [authenticated encryption API](https://monocypher.org/manual/aead).
  `runtime/ToolCatalog.*` validates user sources. `runtime/ToolHub.*` admits
  providers for one consumer and rechecks grants. `gateway/Gateway.*` exposes
  only its own external registrations over MCP.
- `runtime/NphTools.*` consumes the existing `neverd_tools` library and captures
  exact tool registrations per model step. NPH retains validation, owner
  activation, cancellation, retirement and receipts.
  Text limits are published in tool schemas; report/delegation parameters use
  an explicit 65,536-character limit instead of the legacy short-field default.
  ND query arguments are native JSON objects, validated as objects by NPH and
  against the selected tool's schema by ND. Results use explicitly open object
  schemas because each discovered ND service owns its nested payload contract.
- `runtime/HostTools.cpp` runs commands via the NPH process transport and
  handles HTTP reads independently of model requests and the Monty guest.
- `runtime/HarnessLoop.*` owns one model context and complete-turn persistence.
  `ResearchRuntime.*` owns conversation scope, optional subtasks and
  run evidence. `AnalysisSession.*` owns the object-bound ND adapter and
  shares the MCP transport in `StdioMcpClient.*` with ToolHub.
- `app/HarnessController.*` and `HarnessModelController.*` route asynchronous
  replies by project and conversation IDs. Switching projects or conversations
  flushes the old draft before changing context.
  `SideChat.*` and `HarnessSideChatController.*` own forked conversations;
  `HarnessGoalController.*` owns goal transitions and round scheduling. Both reuse
  the same runtime, provider support and NPH tools.
- `../neverd-harness-gui/ui/` contains the project sidebar, conversation and optional tool views.
  It paints its own caption, minimize/maximize/close controls, frame and shadow.
  The window manager still performs native movement, resizing and window-state
  transitions. Edge dragging from a maximized window restores it for resizing,
  matching the workbench. Workbench color roles and the bundled Noto fonts
  provide normal text; JetBrains Mono is reserved for code.
  OS-level desktop acrylic is not enabled. Font license notices are included
  in installed products.

Model selection per object, automatic semantic consolidation across different
topic keys, and attaching the standalone inspector to a running workbench
remain future work. Analysis queries are read-only; ND edits follow the existing change-review
flow. No engine, IR pass or analysis semantics are reimplemented here.
Harness loads external providers only from explicitly granted user entries.
It does not search project directories for plugins or MCP configuration.

The floating chat uses rounded message bubbles and keeps quick questions in
reach by folding the welcome text in a short window. Headings, lists, emphasis,
links, fenced/inline code and tables use Qt's GitHub Markdown parser. In the
standalone workspace, use the copy icon on a code block to copy just its
contents. The right-click menu in the workspace also offers selection, code
block and original Markdown copying. Streaming updates are coalesced within the
changed message; scrolling back does not intentionally follow the tail.
Markdown project files use the same renderer. Other text files remain
literal, with optional wrapping and a separate margin for line numbers.
Raw HTML is treated as text; images appear as labels without automatic resource
loads. Clicked web links open the browser; existing text-file links within the
current project open in the preview. Right-click a link to an existing project
file in a standalone reply or Markdown preview and choose **Show in folder**
or **Copy file path**.
The first reveals the file in Finder or Explorer, or opens its containing
directory. It never launches the linked file. Web links, missing files,
private Harness state and links outside the project do not offer these actions.

Standalone file previews and recognized Markdown code blocks share local, theme-aware lexical highlighting, including
scripts and styles inside HTML. This does not start a language server or
use a model. Unrecognized fences stay plain.

Everything else the window shows is plain text: a project's name comes from a
file, a path or a function's name from a binary, a summary from a model, and
none of it is laid out as markup. Qt Quick would read a label left to its
default as styled text when the text looks like markup, and fetch the image it
names; so every `Label` and `Text` states `textFormat: Text.PlainText`
(`scripts/check_harness_qml_text.py`), an `Image` takes a literal path in the
application's resources, and the window's QML engine answers any request with
an error instead of a connection (`../neverd-harness-gui/platform/OfflineQml.h`).
The attachment strip uses a native preview item instead of a QML image URL.
It verifies and decodes the same bounded PNG bytes off the UI thread;
zooming changes only the displayed rectangle. The window reaches no machine;
model requests are made by `neverd-harness`.

A right click or the menu key in a text input offers Undo, Redo, Cut, Copy,
Paste and Select all in the Harness's own menu (`../neverd-harness-gui/ui/EditMenu.qml`). From Qt 6.9
Qt Quick Controls gives every text input a context menu of its own, in the
style's look and with Qt's words; each input names the Harness's menu as its
`ContextMenu.menu` instead, which the same check requires.

The current executable opens the original file in ND GUI; it does not attach
the Harness's conversation or memory to an existing GUI analysis session. The
file pane opens a read-only UTF-8 preview (up to 256 KiB). Choose the pencil
to edit eligible project text files in the separate tabbed editor.
Object hashes are checked when starting an analysis process; changed files are
refused and must be registered explicitly as another object/version.

## Verification

`NeverDHarness.gateway_protocol` and `NeverDHarness.tool_hub` exercise the MCP
gateway, provider lifecycle and grants with local fixtures.
`NeverDHarness.host_access` exercises the default standalone tools, file access
outside the project, local HTTP responses, timeouts and restricted modes
using a temporary project and a loopback model fixture.
`NeverDHarness.Interactions` also exercises Tool Center through the workspace
protocol. `NeverDHarness.client_registration` checks all 13 profiles, client
filtering, pending connections, missing modules and malformed replies with
isolated homes and fixture executables. `NeverDHarness.Appearance` clicks
through registration and connection tests for Codex, Claude, OpenCode and OMP.
Its `memorySourcesStayWithTheirEntry` and `memoryEditorStartsInTheNote`
cases check keyboard disclosure, narrow references from another project,
initial editor focus, composition without premature submission, literal note
text and keeping the chat draft on Escape. `NeverDHarness.ScaledForm` also
checks that the edit and forget icons are painted at 2×, not just clickable.
The client suite also reopens interrupted batch receipts and checks selective
undo. `NeverDHarness.Backups` uses temporary profiles with a test-only
in-memory keyring (Windows uses DPAPI) to exercise migration, tamper
rejection, key loss, rotation and cross-device restore with different
commands and profiles. The keyring double also injects a rotation failure
to test resumption. No personal credentials are required.

For object approval recovery, five offline replays kill the CLI while it is
waiting for approval. Both DeepSeek prefix modes must restore the same
request ID before another model call and register the file only after approval.
Read-only and chat-only modes must leave the approval untouched until full
access is restored. The last replay grants access to a local MCP provider
during the interruption.
The provider must stay stopped while approval is pending and handle a tool
call once the decision and registration have been saved.

```sh
python3 -I tools/neverd-harness/tests/ChatReplay.py build-harness/bin/neverd-harness --group approval_recovery
```

**Tool Center GUI test.** With a shared Qt kit and `BUILD_TESTING=ON`, run
the following from the repository root (replace `build-gui` with an existing
Release build of `tools/neverd-harness-gui`):

```sh
python3 scripts/build.py build-gui --target NeverDHarnessBackupGuiTests --parallel 4
ctest --test-dir build-gui -C Release -R '^NeverDHarness\.BackupGui$' --output-on-failure
```

This starts the built `neverd-harness-gui --show-tool-center` and its real
`neverd-harness serve --stdio` child. A non-installed Qt Test plugin sends
input to the rendered window. The ordinary offscreen test connects and
disconnects temporary Codex, Claude Code and OMP profiles, cancels encryption
and checks the diff, cancellation and confirmed restore. It does not request
a system credential. The plugin is loaded only for the test launch.

**Native GUI and credential qualification.** Run
[`Harness native backup recovery`](../../.github/workflows/harness-native-backups.yml)
with `gh workflow run harness-native-backups.yml --ref dev`. Run the whole
workflow, not just one failed job: the three hosted runners create fresh
transport identities for each attempt. Use disposable runners, not a personal
desktop. The Release build also sets `NEVERD_HARNESS_NATIVE_BACKUP_TESTS=ON`
for the independent credential backend tests. The cross-platform GUI
test plugin drives the same Harness controls on all platforms. The GUI
always uses the production CLI.

- The plugin clicks **Choose key file…** to save a new recovery file and
  open an existing one. It clicks **Choose folder…** to select the export
  parent and each peer’s `client-backups` folder for import. The test
  enters paths in the Harness picker and clicks the rendered controls. It
  verifies the returned path, reopens the picker and cancels, then checks
  that the path and confirmation state stay unchanged. Saving selects a
  name; only **Apply changes** should create the key. Look for
  `Harness picker:` in the job log. The ordinary offscreen backup smoke
  test opens the Tool Center file chooser in the compiled GUI, checks the
  chosen path and cancels a second visit. It never adds that source or
  exercises live credentials. The plugin checks the redirected client
  paths before connecting any client.
- Look for `Picker case:` in each job. A separate temporary profile
  tests a save target claimed between selection and **Apply changes**.
  Cancelling the reopened picker must retain the selected name. The
  workspace must still refuse the collision on Apply.
  A separate Save loses write access to its temporary directory before
  Apply. The test verifies that a real temporary key file cannot be
  created, checks for leftovers and restores permissions before retrying.
  The folder picker also targets a pre-existing export.
  Blocked operations must show the error notice and preserve the protection
  record, encrypted snapshots and client files.
- For both **Create recovery key** and **Rotate encryption key**, the
  driver submits the active temporary `.ndkey` in Save. It declines the
  in-window overwrite question and verifies that Save remains open and
  Apply is disabled. It then closes and reopens Save and approves the
  **Replace** button. Only the path may be
  returned. Apply must report a blocked operation. At each step the
  test compares the key, protection record, histories and client files
  byte for byte. The same key must recover access after restart.
  A missing confirmation fails the test. No system file chooser or
  platform accessibility driver participates in this path.
- Each runner creates six versions, encrypts them, saves a recovery file,
  checks that rotation refuses an existing filename and rotates to a new
  file. Save and Open must preserve Chinese characters, spaces and
  literal punctuation such as `#` and `%23`. The GUI exports all six
  snapshots under a path longer than 300 characters before staging the
  verified directory for the other runners.
- A restart uses a new temporary macOS Keychain or a new GNOME Keyring on
  a private session bus. On Windows only the test profile’s DPAPI blob is
  removed. The test selects a wrong key in the Harness picker, checks that
  history stays locked, then selects the matching file to recover access.
- Each runner imports both peer exports. For all six directions the GUI
  checks the preview and cancellation, skips existing Claude Code history
  and leaves live settings alone. After another restart without the native
  credential, the source file must fail to unlock local history. The
  destination recovery file restores access. Only a separate diff preview
  and confirmation restore Codex and OMP using destination paths. A Codex
  edit after preview must skip only that row; a fresh preview must retain
  the edit. On Windows the form is tested with native backslashes.
  The backend also checks conflicts and retirement of the old credential.
  No external client login or model request is needed.
- The workflow shares only ephemeral public keys, synthetic encrypted
  exports and a copy of the fixture key wrapped separately for each
  recipient. Private transport keys, raw `.ndkey` files and native
  credentials stay out of artifacts. The transport wrapping is for this
  test only; it does not change the product's backup format.

`ChatReplay.py` starts the built CLI and a loopback fixture with Python 3.10+
(standard library only). CTest schedules the 438 replay scenarios in three
independent suites: `NeverDHarness.ChatReplayWorkspace` (168),
`NeverDHarness.ChatReplayEnvelopes` (102) and
`NeverDHarness.ChatReplayPreflight` (168). Each keeps the 360-second timeout.
Use `--suite replay` to run all 438 in one process.
`NeverDHarness.ChatContinuity` covers 120 checks for retained
corrections, downshifts, continuation joins, 128-token cutoffs and session totals.
Continuity also checks 30 recovered inputs, 8 budget boundaries, 36 profile
changes and legacy repairs, and 10 interrupted transcript commits.
An additional 46 checks cover long-request excerpts, reasoning accounting
after reopening and literal joins in main and side chats.
`NeverDHarness.ChatReliability` includes 142 checks: 40 numbered/unnumbered
streams, 24 context previews, 30 prepared-summary lifetime and tail cases,
and 48 route-policy comparisons. Another 195 cover 66 Responses consistency
cases, 3 long-stream frame widths, 24 edits around the summary boundary,
72 cross-turn backoff cases and 30 short draft joins. They check request
contents and counts, visible status, drafts, exports and subsequent turns.
`NeverDHarness.ChatRecovery` adds 125 scenarios: 24 nested recoveries, 27
follow-up retry and cancellation cases, 28 stream endings, 40 cache
receipts and 6 mid-line repetition cases. The runtime and the scorer use
the same fixture counters. `ChatMemory` traces sources across 48 edits,
forks, restarts and summaries. Six `automatic_effort` replays compare
the HTTP body, request log, live run and saved reply across three protocols
in both chats. They assert exactly one request per prompt and check that
reopening a chat preserves the decision. Two more exercise real file reads
through an error, a success and a batch. The `effort_judge` replays check
classification, usage, fallbacks, rejection, retries and bypasses.
`effort_routing` covers explicit instructions, quotations, local constraints,
manual precedence, advisor consent and answer-model isolation.
`judge_recovery` checks 31 cooldown, deadline, rejection and restart cases.
`revision_sets` checks 36 multi-correction histories, including edits,
withdrawals, ambiguous changes and repeated compaction.
Run all four offline effort tests with `-R '^NeverDHarness[.]ChatEffort([.]|$)'`.
Each has its own loopback fixtures and a 180-second deadline. CI requires
all four phases exactly once. `ChatEffort.py CLI --self-test` runs them
in the original order. The two original `--shard` selections still run
both parts of their group; none of the selectors accepts `--live`.

| Group | Individual `--shard` | CTest name after `NeverDHarness.` | Checks |
| --- | --- | --- | --- |
| policy | preflight | ChatEffort.preflight | Calculation preflight, inputs and schedules |
| policy | trials | ChatEffort | Paired trials, planted errors, missing, stale, reordered, duplicate and parallel reads |
| evidence | claims | ChatEffort.evidence | Local evidence, review, relations and conclusions |
| evidence | judge | ChatEffort.judge | Semantic reader, directed evidence, citations and mapping roles |

`ChatPreview` tests 66 worker races and
invalidations. `ChatPreviewPolicy` exercises 12 paired trials. `ChatArena`
replays 16 public tasks/repeats on the actual NeverD executable and tests
offline scoring with **simulated** peer rows. None needs a provider account.

`ChatResumption` covers 56 main/side recovery cases, 56 JSON/stream
choice checks, 31 repair-chain and live-snapshot cases, 84 per-input
access checks, 12 stashed repairs and 18 literal cursor and blank retries.
`ChatStudies` adds 28 dialogue trials, nine preview-policy trials,
16 history controls and 12 summary-segment checks.
`ChatDiagnostics` and `ChatSideDiagnostics` together add 863 recovery and
join replays (including 114 decimal continuation controls, 156 source
selection and verification cases and 168 checks for edits at a referenced
space), 40 frozen dialogue trials and ten evaluator controls. Each chat
runs all three protocols. The main chat runs the shared panels and
checkpoints once. Running `ChatDiagnostics.py` without `--chat` still
covers both chats. `ChatBounded` checks generated ranges and clipped
edits across all three protocols in main and side chats, including
restart, export and rejection of incorrect completed responses.

`ChatDelivery` checks 144 declared deliveries across protocols and
panes (72 valid and 72 faulty), 72 public-source compaction/reopen controls,
30 exception receipt cases and 16 queue and crash checks. Its loopback
results are not live model scores. `ChatEndings` exercises 90 loopback
cases for literal finishes, confirmations and invalid replies after a
reasoning-only cutoff, in main and side chats over all three protocols.
`ChatExact` adds 144 loopback cases for short copy and edit prefixes,
repeated fields at a second cutoff and independent one-word answers.
`ChatAutomatic` adds 16 capacity
trials, including loopback-only route, model and retained-cut checks.
`ChatJoinStudy` repeats that design with a third, bounded-wait arm.
`ChatDeepSeek` checks the shipped languages, synthetic receipt faults,
projection across repeated cutoffs and transient retries, 12 small-budget
checkpoint and control cases, 90 post-compaction continuation/queue cases,
108 spacing cases, a separate frozen panel and the Auto/local-only
crossover. Both answers in a crossover must match exactly, including
whitespace; a normalized answer digest is not enough. Along with delivery
status, queue state and boundary retry counts, a mismatch records the
first differing character offset, lengths and whether only whitespace
differs. No reply text is recorded.
The crossover runs on the Morph route and each of the three native
protocols for each configured Flash/Pro alias. These are loopback
checks, not evidence of provider availability or answer quality.

CTest separates the provider grid (`ChatDeepSeek`), context, three join
protocols and deadlines. Select all six with
`-R '^NeverDHarness[.]ChatDeepSeek([.]|$)'`. A single offline shard can
also be run with `ChatDeepSeek.py CLI --self-test --shard chat-completions`.
Omitting the shard runs the original full set; live runs reject shard
selection. The deadline shard, replay workspace, preflight and summary
timeout tests are serial. Keep first failures and fresh reruns separate;
do not combine observations or extend timeouts:

```sh
run=$(mktemp -d)
ctest --test-dir build-harness --build-config Release --parallel 2 \
  -R '^NeverDHarness[.]ChatDeepSeek([.]|$)' --output-on-failure \
  --output-log "$run/replay.log" --output-junit "$run/replay.xml"
```

CI controls delivery of background replies with events, not by waiting
for the host to be faster than a timer. The dedicated timing checks below
also enforce the original queue/body and preflight latency bounds. Run them
on a quiet host. They neither adjust timeouts nor call a provider.

```sh
for group in timing preflight_budget; do
  python3 -IB tools/neverd-harness/tests/ChatReplay.py build-harness/bin/neverd-harness --group "$group" --check-timing
done
```

`ChatIntegrity` covers 162 cold preflight, structured continuation and stream
framing cases. `ChatEvidence` adds 36 inline corrections (including edits,
reopening and repeated compaction), 42 stream identity cases and 40 combined
preflight failures followed by a separate 128-token text cutoff, plus 12
running-total history checks. The 80 route boundary cases cross ten
route/alias combinations with and without tools and four outcomes:
normal, context overflow, empty answer or a cutoff at 128 tokens.
They check the requests, retained reasoning, terminal codes and usage.
These use loopback aliases, not a live service. `Models` checks the actual outgoing
wire fields on ten route/alias combinations at two budgets, and a synthetic
tool exchange without executing a tool.

The `route_policy` group varies one setting at a time on loopback:
70% instead of 80% for the trigger, 40% instead of 25% reserved for earlier
requests, or one explicit background preview instead of waiting. The
`NEVERD_HARNESS_CHAT_POLICY` arms (`earlier`, `retention`) only apply to
text-only DeepSeek-family trials at 127.0.0.1. The control route checks
isolation. Each `POLICY` row reports retained history, preview usage and
total requests including discarded work. These simulated counters are not
a tariff or justification for enabling automatic background work.

```sh
ctest --test-dir build-harness -C Release -R '^NeverDHarness\.Chat(Replay.*|Continuity|Reliability)$' --no-tests=error --output-on-failure
# Focus on one group, for example:
python3 -I tools/neverd-harness/tests/ChatReplay.py build-harness/bin/neverd-harness --group saved_replies
python3 -I tools/neverd-harness/tests/ChatReplay.py build-harness/bin/neverd-harness --group prefix_experiment
python3 -I tools/neverd-harness/tests/ChatReplay.py build-harness/bin/neverd-harness --group history_branches
python3 -I tools/neverd-harness/tests/ChatReplay.py build-harness/bin/neverd-harness --group preview_charges
python3 -I tools/neverd-harness/tests/ChatReplay.py build-harness/bin/neverd-harness --group preview_routes
python3 -I tools/neverd-harness/tests/ChatReplay.py build-harness/bin/neverd-harness --group smaller_window
python3 -I tools/neverd-harness/tests/ChatReplay.py build-harness/bin/neverd-harness --group session_totals
python3 -I tools/neverd-harness/tests/ChatReplay.py build-harness/bin/neverd-harness --group correction_routes
python3 -I tools/neverd-harness/tests/ChatReplay.py build-harness/bin/neverd-harness --group continuation_join
python3 -I tools/neverd-harness/tests/ChatReplay.py build-harness/bin/neverd-harness --group small_output_windows
```

### Cross-platform chat CI

Dispatch **Harness chat** on the revision to test, or select
`harness_chat_only` in **Desktop GUI** on the same ref. These are manual
workflows. The latter uses the same checkout and does not start the
workbench or linked-engine jobs unless handoff is also selected.

```sh
gh workflow run harness-chat.yml --ref dev
# A candidate branch can be checked before promotion:
gh workflow run gui.yml --ref BRANCH -f harness_chat_only=true
```

Ubuntu, macOS and Windows each run three independent lanes: provider,
replay and panel. Each builds the standalone Release CLI and model tests
and uploads its own `chat.xml`. Together they must cover every registered
`NeverDHarness.Chat*` test, plus CommandLine, Models, HandoffStudy and
HandoffTrials. The manifest is compared with CTest discovery in both
directions; register new chat suites in exactly one lane. Missing, duplicate
or skipped suites fail the job. Case checks include all six DeepSeek shards
(457 distinct cases), CSV/JSON continuation, summary deadlines, both study
contracts, 86 compaction quality cases and 913 diagnostics. Optional
engine and unlocked-keyring rows in the model binary are outside this
standalone job. This is a focused native and loopback check, not a live
provider run or a replacement for the full local regression inventory.
Never add provider keys to CI.

The panel lane includes the two-chat coordination replay in
`NeverDHarness.ChatLifecycle`. Run it alone against a standalone build with:

```sh
python3 -IB tools/neverd-harness/tests/PeerWork.py build/bin/neverd-harness --self-test
```

It holds one local reply while another chat works, checks the actual
provider messages, verifies report files and counts converter launches.
No live model or credentials are needed.

### Reproducible chat comparisons

`NeverDHarness.ChatScore` runs 128 loopback trials over two settings tracks,
Flash/Pro, simulated cold/warm cache, English/mixed Chinese and English, and
short/long conversations. Each cell repeats a correction with a length stop
and a correction with an empty answer twice. Long trials also discard a
prepared summary. `NeverDHarness.ChatScoreAccounting`
checks the scorer independently. To retain the samples and check reproducibility,
use fresh output paths:

```sh
score=tools/neverd-harness/tests/ChatScore.py
python3 -I -B "$score" --replay build-harness/bin/neverd-harness --samples samples.jsonl --report scores.json
python3 -I -B "$score" --input samples.jsonl --report recomputed.json
cmp scores.json recomputed.json
```

`NeverDHarness.ChatPolicy` pairs three strategies on the same loopback Chat
Completions task: summarize just the older fragment, reuse the matching
request prefix when eligible, or prepare at most one summary on long histories.
It runs 432 trials: Flash and Pro, cold and warm, English, Chinese and mixed
prompts, short and two long histories (below and above the compaction
trigger), cutoff and empty replies, three strategies and two repetitions
in opposite order. It compares the actual setup and reply requests and the
eligible prefix cuts. The simulated cache receipts are held fixed across
strategies. A preview that isn't used still counts against that strategy.
Neither preview scheduling nor prefix reuse is enabled by default.

```sh
python3 -IB tools/neverd-harness/tests/ChatPolicy.py build-harness/bin/neverd-harness --samples policies.jsonl
python3 -IB "$score" --input policies.jsonl --report policies.json
```

Use `--input a.jsonl b.jsonl` for independent runs of the same suite. Each
JSON line identifies a `case`, `fault` and positive integer `repeat`
(older samples default to `unspecified` and 1),
`source` (`mock` or `live`), `suite`, `track`, `model`, `currency`, `cache`,
`language`, `length`, `product`, `version` and `route`. Record unavailable
combinations with `unsupported: true` rather than substituting a model.
For supported trials include:

- `taskDigest` from `ChatScore.task_digest(prompt, initial_context, expected, fault_plan)`.
  This hashes the UTF-8 JSON array beginning with `"chat-task-v1"` followed
  by those four inputs, with sorted object keys, compact separators and
  unescaped Unicode, using SHA-256. Use the planned task, not the product's
  response. Missing digests, mismatched digests or differing public prompts
  (even between repeats) make the board descriptive only, including for
  blind review. A digest is not a reason to submit private tasks.
- Effective `context`, `output`, `timeoutSeconds` and `effort`. The `matched`
  track requires identical budgets and route. The `defaults` track reports
  each product's settings separately, still requiring the same service.
  Routes, models, suites, currencies and real versus simulated runs never
  share a board. Conflicting provider model hashes behind a single alias
  also block comparison.
- Booleans `passed` (meets the suite's acceptance criteria) and `manual`
  (needed a user follow-up), plus `correctionKept` and `draftConsistent`
  (boolean or null when inapplicable), `firstTextMs` (nullable) and `elapsedMs`.
- `posts` with a content `fingerprint` and `cost` per request, including setup,
  failures, retries and unused summaries. Use null for unknown prices; use an
  empty list for a known failure before any POST. If a deadline interrupts
  collection, set `status: "timeout"` and keep all observed POSTs, even if
  none are visible. Missing usage, cache and price counts are lower bounds:
  a timeout counts at least once, not twice for the same lost receipt.
  `timedOutTrials` identifies this uncertainty. Known wasted tokens remain
  visible but totals, cost per success and cache hit rate are unknown.
  A repeated fingerprint in a trial counts as a duplicate. Keep private
  content out of these files.

The report gives per-stratum boards and per-model rollups. Only identical
sets of cases, fault types, strata and repetition IDs are compared. Check
`repeated` before drawing conclusions. Each pair reports wins and ties for
unassisted acceptance. `leftShare` is the fraction of decisive pairs won by
the left configuration, not a success rate over all attempts. No decisive
pairs means no interval. Rates include sample sizes and Wilson 95% intervals
describing those trials, not independent tasks. For `taskDelta` (and
`preferenceByTask` after review), a left win is +1, right win −1 and a tie
0. Average repeats per task digest, then weight distinct tasks equally.
The deterministic 95% percentile interval resamples entire tasks 2,000
times and is omitted with one task. Repeating a question cannot multiply
the number of independent tasks. Timings use nearest-rank P95. `falseSuccess` measures failed acceptance among trials reported as
`status: "succeeded"`. Correction retention and draft consistency are
separate from that status. Unused summary POSTs, tokens and cost, missing
usage and missing cache counts are explicit. Cost per qualified answer
divides all costs by unassisted successes and
is null if costs are missing or none qualify. The fixture uses **test units**
(1 cached input, 10 uncached input, 20 output per million tokens); its scripted
answers, timings and prices are not evidence of live quality, cost or rank.

For optional offline blind review, provide `publicPrompt` (identical between
paired samples) and `publicAnswer` in fully paired, repeated **public test**
data. Single-turn A/B values are strings. For scripted multi-turn trials,
each side is an ordered list of `{prompt, answer}` for the observed turns,
not just the last reply. Review the public script and **all** public
answers for identifying text before sharing. No other trace fields are
exported. Regenerate the sheet and collect fresh votes for multi-turn data
previously judged on final replies alone. `ChatLive` and `ChatPreview`
samples never include public replies. The moderator keeps the random assignment file and shares
only the shuffled sheet. Return a JSON array of `{"id":"…","winner":"A"}`
objects, one per pair, choosing `A`, `B` or `tie`. The scorer checks coverage
and binds votes to the exact input samples. Preferences do not replace the
automatic pass criteria.

```sh
python3 -IB "$score" --input a.jsonl b.jsonl --blind-sheet sheet.json --blind-key private.json
python3 -IB "$score" --input a.jsonl b.jsonl --blind-key private.json --judgments votes.json --report compared.json
```

### Five-product public holdout

`ChatArena.py` freezes the questions, expected text, interventions, two
repeats, versions and effective settings before collection. Use a new plan
for changes and retain its digest independently. The six live tasks cover
English and Chinese, exact formatting and corrections near either end of a
long prompt. Two nested faults (cut → 429, empty → 503 → cut) are **only**
in the separate `--source mock` track, never injected into a live endpoint.
Each trial starts a fresh session. Cache strata are first-request hits,
zero cached input or unknown, based only on observed receipts, not order.

Use `public-notes-v1` (default smoke suite), `dialogue-holdout-v2` and
`dialogue-holdout-v3` for regression. The v3 set covers scoped revisions,
transfers, schedules after compaction, ordered lists, identifiers across
restarts and rejected proposals (12 tasks × two repeats).

For a separate first-use panel freeze `dialogue-holdout-v4` **before**
collection. Its eight English and Chinese tasks cover exchanges,
rescheduling, ordered filtering with duplicates and grouped counts.
Two repeats are 16 trials, not 16 independent tasks. Keep the plan with
its answer key private during collection; give runners the roster only.
Do not tune on these answers or selectively retry failures. Reuse after
exposure is regression evidence.

The v3 and v4 plans pin `toolAccess: "chat-only"`. The NeverD runner sets
this on its disposable workspace so the model receives chat instructions
rather than instructions for unavailable workbench tools. Every recorded
POST needs `toolCount: 0`, including summaries. A change of access mode
requires a new plan, not a replacement score on the original panel.

```sh
python3 -IB tools/neverd-harness/tests/ChatArena.py --freeze pins.json --suite dialogue-holdout-v2 --plan holdout.json
python3 -IB tools/neverd-harness/tests/ChatArena.py --freeze pins.json --suite dialogue-holdout-v3 --plan regression.json
python3 -IB tools/neverd-harness/tests/ChatArena.py --freeze pins.json --suite dialogue-holdout-v4 --plan panel.json
python3 -IB tools/neverd-harness/tests/ChatArena.py --plan panel.json --roster > roster.jsonl
```

Each arm reports observed as well as planned task counts. Its
`revisionPanels` group whole trials by the reported model hash.
Missing revision evidence and changes inside a trial have separate
groups. Each lists failures and manual interventions by case and repeat,
and counts unpriced POSTs. Incomplete panels are still diagnostic, not
rankings. Do not pool products, budgets or revisions to fill gaps.

The v2 regression suite has 14 distinct tasks: English and Chinese versions of a
mid-paragraph correction, withdrawal, punctuation split, two successive
compactions, restart, cancellation and multi-turn count. Splits and
cancellations are loopback only. The 20 live trials are two passes over
**ten**, not twenty, independent tasks. Keep tuning data separate; register
a new version if a prompt, action or expected step changes. Follow the
seeded roster order within each repeat, including the shuffled product and
track order per task. A model alias is not evidence of a common revision.

For each assigned `script` step record a `trace` entry with `action`,
`observed` (the action actually took effect), `status`, public `answer`
and `posts` (count of consecutive POSTs for that step in the trial ledger).
Count the summary and answer separately. A cancellation must be observed
as cancelled, followed by a working fresh question. Report unsuccessful
steps too; a correct last line cannot erase an earlier wrong answer.
For a plain dialogue before any scripted compaction, cancellation or split,
the NeverD runner also records `trace[].history` on the first answer request:
the count and SHA-256 of ordered public role/text pairs and whether they
match the questions and **actual** earlier replies. This diagnostic excludes
reasoning, instructions and provider item IDs. It is not an answer check:
an intact history with an incorrect number still fails exact scoring.

`trace[].historyChecks` also covers the ordered POSTs for each step, not
just the first answer. For summaries, compare the original public transcript
over the requested UTF-16 ranges. Check every overlap on a split retry and
count the accepted range once. Verify the checkpoint against the final
summary and retained requests or excerpts against their source turns.
For continuations check the public draft and original question separately
from the temporary instruction. The extra receipts carry hashes, ranges,
counts and verdicts, not transcript text or private reasoning.
`coverage[].dialogue` reports delivery, history integrity (including
unknown evidence and per-phase counts) and exact task correctness separately.
Missing historical receipts do not establish either loss or success.

For live scripted panels the organizer keeps the raw answer verdict
(`answerCorrect`) separate from strict qualification. `delivered` counts
visible responses; `verifiedDelivery` checks each step's answer and
continuations against usage receipts and the protocol's terminal reasons.
An intermediate completed continuation needs an explicit boundary retry
receipt and a distinct replacement. A later step cannot close an earlier
truncation. History mismatches and unresolved delivery block strict
qualification, comparison and blind export for that track. Missing evidence
is unknown, not a demonstrated mistake or a verified success. Supply one
`historyChecks` entry per non-judge POST in order, and record `limited` and
`providerStop` per answer POST. Derived fields from an adapter do not certify
a row. Synthetic scoring fixtures are not evidence of live performance.

Missing matched trials block comparisons. Counts of completed, planned
and distinct tasks and per-task paired estimates are separate. The offline
peer slots are **scoring fixtures**, not measurements of those products.

For a new four-task bilingual panel, freeze `--suite dialogue-holdout-v5`
before collection. V5 can run NeverD on both tracks: pin `defaults` to the
configured context, output, timeout and effort policy (including the
optional Auto judge) and `matched` to the standard fixed profile with local
routing. Both are isolated text-only sessions. With two repeats this yields
eight scheduled observations per track, not sixteen independent tasks.
Only matched rows can enter a comparison. Defaults stay descriptive.
A timeout or manual intervention cannot be replaced by a second submission
under the same ID. Use a new file and retain both campaigns for a rerun.

Create a local `pins.json` with all five slots. Replace example values
before freezing. Use the exact CLI SHA-256 for NeverD and the effective
effort policy (`auto` if unset). A string instead of a settings object
records a reason for unavailability. Do not include credentials or private
URLs. Each peer may use the same schema for both tracks.

```json
{
  "neverd": {
    "version": "CLI-SHA256",
    "matched": {"model":"morph-dsv41flash-1214","route":"https://api.morphllm.com/v1/responses","context":12288,"output":1024,"timeoutSeconds":45,"effort":"auto"},
    "defaults": "not measured"
  },
  "deepseek-harness": {"version":null,"matched":"no common route","defaults":"not measured"},
  "grok-build": {"version":null,"matched":"no common route","defaults":"not measured"},
  "opencode": {"version":null,"matched":"no common route","defaults":"not measured"},
  "codex": {"version":null,"matched":"no common route","defaults":"not measured"}
}
```

```sh
arena=tools/neverd-harness/tests/ChatArena.py
python3 -IB "$arena" --freeze pins.json --plan holdout.json
python3 -IB "$arena" --plan holdout.json --roster > scheduled.jsonl
# Explicitly billable: saved Morph Responses profile, built-in public tasks only.
python3 -IB "$arena" --plan holdout.json --live morph --cli build-harness/bin/neverd-harness --samples neverd.jsonl
python3 -IB "$arena" --plan holdout.json --input neverd.jsonl > coverage.json
# With independently collected comparable peer trials:
python3 -IB "$arena" --plan holdout.json --input neverd.jsonl peers.jsonl --matched matched.jsonl > study.json
```

The adapter saves **public answers**. Review them before sharing. For an
external adapter use the assigned roster rows and add `status`, `publicAnswer`
(empty if none), `manual`, `elapsedMs`, `firstTextMs` and all `posts` as above
with null prices. Record failures too. Unassisted acceptance requires
`succeeded` and the exact target after trimming outer whitespace. A missing
trial excludes the entire arm, not just the difficult task. An unsupported
or differently budgeted arm has no matched score. Defaults are descriptive
only. For a matched live arm each POST needs its own integer `cap`, a true
`receipt`, actual `input` and `output`, and a stable `reportedModelHash`.
There is no inherited cap or imputed zero output. Explicit overages and
changed caps are invalid. Missing proof keeps the arm descriptive, with
`evidenceGaps`; unmetered failures remain in the denominator. A proven budget
is `budget-verified`, not `rankable` until the complete matched panel and
reported revision also agree. The same evidence check applies to scoreboards
and blind review. Unmeasured latency and price are not comparative results.
With at least two eligible arms including NeverD, use `matched.jsonl` in
the two `ChatScore.py` blind-review commands above. Only a moderator sees
the mapping. Fixtures, version detection and unpaired observations do not
measure other products or establish a ranking.

### Long multilingual panel (v8)

Use the same freeze, roster and scoring commands below with
`--suite dialogue-holdout-v8`. Register separate panels at **128** and
**512** matched output tokens. The reference pin selects one corpus for
all participants; a defaults-only plan uses the smaller corpus. Never
override the default track's native cap. The 44 tasks cover eleven
languages and four families: a middle row in a long table, a late
correction, restart after correction, and exact continuation. Repeat
each twice. The matched continuation must actually hit the cap and finish
by continuation. A direct answer can count on defaults. The mocked
transport inserts a split; the live adapter does not.

The family reports include first-attempt and false-success rates, verified
history **and** delivery coverage among reported successes, observed cuts,
first-text P95, cost per qualified answer if priced, and paired deltas with
task-clustered intervals. Only complete comparable panels expose pairs.
Compare task families separately. A different route, budget or unknown
live revision cannot support a same-model ranking. Defaults measure product
experience, not model parity. An immediate process restart is not a human
next-day result. Only a restart trial with an explicit return observation
at least 24 hours later contributes to next-day timing. Keep human trials
in the separate handoff study. Neither panel runs during release checks.

### Fresh multilingual panel and cost controls

Use `dialogue-holdout-v7` for prospective five-product trials. Keep the
organizer's draw, answers and rating key private. Save the printed plan
digest independently before distributing only the relevant roster slots.
There are six two-turn families in each of eleven languages: exceptions,
rejected changes, assistant-only recall, table lookup, a change on reopen
and a language switch. Every second turn reopens the session. In the
assistant-only arm the first reply must choose eight digits not supplied
by the user; the second must recall that exact value, including leading
zeros. The roster does not contain a canned answer. Report each family
separately: 66 variants are not 66 independent skills.

Use one draw across all products, tracks and both repeats, interleaved
by task. Never refill a failed slot. A disclosed draw (including any
self-test) is regression-only. Retain earlier panels under their original
IDs and never pool them into a fresh comparison. Unmeasured and mismatched
v7 slots have no comparable score. The offline `ChatStudyContracts` test
uses only the NeverD executable with scripted replies; synthetic scoring
slots are not product or human measurements.

```sh
tests=tools/neverd-harness/tests
python3 -IB "$tests/ChatArena.py" --freeze pins.json --suite dialogue-holdout-v7 --plan plan.json
python3 -IB "$tests/ChatArena.py" --plan plan.json --roster > slots.jsonl
# Supply independently authorized observations. Omit both exports for partial coverage.
python3 -IB "$tests/ChatArena.py" --plan plan.json --input trials.jsonl --matched matched.jsonl --defaults defaults.jsonl > coverage.json
python3 -IB "$tests/ChatScore.py" --input defaults.jsonl --blind-sheet default-review.json --blind-key default-key.json
```

The NeverD adapter can collect either track alone or both together.
For defaults only, pin the executable and actual default settings and put
a nonempty explanation in `matched` instead of a second configuration.
A disabled track neither runs nor counts toward the collector exit status.
A timeout, including in the last scheduled slot, remains a failed attempt:
the affected track cannot export a comparison or blind review even if all
earlier POSTs have receipts. An independently complete track is unaffected.

Generate a separate review/key for matched rows. Only the default-experience
board allows unlike providers or budgets. A matched comparison still requires
a common route, verified model revision and output budget. Rank the first
scheduled attempt without manual rescue, report repeats separately in the
aggregate and pair differences by task digest. `rescues` is an optional manual
intervention count consistent with `manual`. Only supply `returnVisit` with
`delayMs` and `elapsedMs` for an observed return at least 24 hours later.
An immediate process restart is not a next-day trial. Missing data stays unknown.
Raw observations must remain unpriced. Optionally pass `--tariffs rates.json` to
`--input` with `{"planDigest":"…","usdPerMillion":{"neverd":{"matched":[1,2,3]}}}`
(example rates only: cache hit, miss, output). Missing receipts, prices or
cache splits do not count as zero cost.

For the separate, optional Morph text study use `ChatAutomatic.py CLI --self-test
--policy-grid` for loopback. Replacing `--self-test` with `--live morph --samples
NEW.jsonl` is a **separate paid** campaign, not part of the release checks.
It rotates local/Auto routing against foreground/prepared compaction on the same
tasks. Pair only identical task and history digests, settings and ordering;
an Auto arm with no routing observations does not establish a comparison.
Reports include routing, warmups, retries, cancelled work, P95 time to first
text and total cost per unassisted correct task. Use `--usd-per-million HIT
MISS OUTPUT` only with an applicable tariff. Unsettled previews leave total
cost unknown. The study never enables pre-generation by default.

### Reproducing the 32 and 10 public text cohorts

`ChatRelease.py` runs two independent cohorts on one explicit saved route.
The first includes six release checks, four cold recall trials, four
compaction/cutoff/queue trials at 128 and 512 tokens, and 18 natural copy
or edit cases. The second includes six exact continuation tasks and four
correction/reopen tasks. Fixtures are test data, not runtime intent rules.
Normal limits, stop receipts, public delivery, history and restart checks
still apply. A correct-looking answer alone does not qualify.

```sh
tests=tools/neverd-harness/tests
cli=build-harness/bin/neverd-harness
python3 -IB "$tests/ChatRelease.py" "$cli" --self-test
# Each --live command is billable; use a separate, new output directory.
python3 -IB "$tests/ChatRelease.py" "$cli" --live morph --cohort 32 --output run32
python3 -IB "$tests/ChatRelease.py" "$cli" --live morph --cohort 10 --output run10
# Read-only, no provider access. Use the same executable and test checkout.
python3 -IB "$tests/ChatRelease.py" "$cli" --verify run32
python3 -IB "$tests/ChatRelease.py" "$cli" --verify run10
# Require both cohorts, in order, on the same revision and scope.
python3 -IB "$tests/ChatRelease.py" "$cli" --verify run32 run10
```

Keep each directory intact. The scope pins the CLI and runner hashes,
ordered inputs, endpoint, protocol, alias, tariff fingerprint and campaign
ID. The journal must settle every start in order. The verifier checks the
sample and journal hashes, re-evaluates delivery, and requires a single
reported model revision. Hashes detect accidental changes, not forgery.
Do not combine partial runs or count a loopback result as live. For a
release, both cohorts must pass on the same build, route and revision.
`--tariff FILE` optionally applies the local rate schedule above at
collection time; a complete cost per verified task includes all session
POSTs, including failed attempts and routing. Without price coverage the
cost is unknown, not zero.

`ChatRelease`, `ChatStudies`, `ChatDeepSeek` and the NeverD recorder in
`ChatArena` also accept `--live deepseek` with an independently configured
allow-listed official route. Select it in the app first. Morph credentials,
receipts and rates cannot establish support for official Flash, Pro or a
different protocol. Unsupported or unmeasured capabilities remain unknown.
No test command changes the saved profile.

### Opt-in text quality trials

`NeverDHarness.ChatQuality` runs 131 loopback checks, including incomplete
streams, missing usage, revision receipts on cutoffs, delayed compaction
and correct answers that miss or exceed the limit. These include ten
read-only recovery chains and a deliberately incorrect copy with intact
history.
CTest never reads a live profile for these trials. To make **billable**
requests on a POSIX host with a saved Harness credential, select the exact
profile in the app first. Run only a trusted local build:

```sh
tests=tools/neverd-harness/tests
python3 -IB "$tests/ChatLive.py" build-harness/bin/neverd-harness --capabilities
python3 -IB "$tests/ChatLive.py" build-harness/bin/neverd-harness --live morph --samples morph.jsonl --report morph-gate.json
# Separate billable read-only recovery diagnostic. Use a different file.
python3 -IB "$tests/ChatLive.py" build-harness/bin/neverd-harness --live morph --workspace-recovery --samples workspace.jsonl
# Offline: replay the evidence checks against one recorded campaign.
python3 -IB "$tests/ChatLive.py" build-harness/bin/neverd-harness --capabilities --samples morph.jsonl
python3 -IB "$tests/ChatScore.py" --input morph.jsonl --report morph-scores.json
python3 -IB "$tests/ChatLive.py" build-harness/bin/neverd-harness --calibration --samples morph.jsonl
```

For live `ChatLive`, `ChatStudies`, `ChatDeepSeek`, `ChatDeepSeekPolicy`,
`ChatAutomatic`, `ChatRetention` and `ChatPreview` runs, keep the companion
`<samples>.attempts.jsonl` alongside the samples. Use fresh paths for both.
Each trial records a durable `started` before setup, then `settled` only
after its sample is saved. Settled means recorded, not passed. An unmatched
start after a crash is unresolved; never assume the request was free or
automatically resend it.

On an exception the collector stops and writes an `interrupted-attempt-v1`
marker, not a synthetic score or provider response. A known setup failure
is `not_sent`. Otherwise the terminal state is `interrupted_unknown`.
Only the temporary project's POST ledger can establish dispatch. If found,
`observedPosts` and `completeReceipts` are lower bounds, not a bill.
The journal contains no prompt, credential or exception text. Do not
combine partial campaigns to create a passing result. Loopback self-tests
do not require a journal or live configuration.

For DeepSeek-family cold public text, a full request that is already within
the original hard allowance **including** the safety margin gets a second
soft check before excerpting an exactly repeated reply. Only complete prose sentences in
eligible linked assistant replies receive a bounded adjustment. The cap is
the smaller measured relative overestimate rounded down (20%, from the
English and Chinese samples in `deepSeekCompressionMeasurements`). It is not
a tokenizer or a general change to byte accounting. The audit event
`context_prose_preflight` records both estimates. Measured inputs, tool
schemas, downshifts and real overflow recovery keep the original gates.

The cold report separates plain, multiline, structured table and JSON
bodies using the largest public field. It records target window, output
reserve and envelope separately. `fitBeforeReductionRate` compares a
matched full receipt with that remaining allowance, not the soft trigger.
`calibration` compares raw error with leave-one-out median bias correction
using only distinct, successful full controls in each bucket. Fewer than
two controls give no predictive error estimate. These are measurements,
not an instruction to apply an unverified multiplier on another model.

Cold calibration is offline. Text trials record a hash of the full body
after effort selection, its byte estimate and the current soft trigger.
No comparison request is sent. Group by source, build, route, protocol,
configured ID, reported revision and public text shape. Positive bias means
overestimation. An early cut needs one matching full-body control whose
reported answer input was below the smaller trigger. A missing or duplicate
control is not evidence. Judge and summary input are not answer input.
The overflow rate uses explicit input rejections and known terminal
outcomes. Unversioned overflows are counted separately. Signed cache loss
is full minus projected **reported** hit tokens on complete pairs, not text
overlap or a claim of causality. Missing measurements are null. These
diagnostics do not raise limits, change policy or qualify a route.

`NeverDHarness.ChatDeepSeek` exercises Flash/Pro identifiers across three
wire protocols on loopback. It checks empty answers, terminal events,
cache receipts, truncation, reopen, paired projection and summary recovery.
A loopback success is not a native API result. `--capabilities` keeps
unmeasured routes unknown. A verified `revisionGroup` groups matching
reported revisions within a service without combining alias scores.
Compare [model metadata](https://api-docs.deepseek.com/api/list-models/)
and [effective effort](https://api-docs.deepseek.com/guides/thinking_mode/)
on that service only. Do not infer native capability from a Morph profile.

A passed campaign exports an **evidenceScope**. For offline reuse add
**--verify-scope deployment.json** to **--capabilities --samples FILE**.
Supply the current scope object, not a provider name. The report checks
the CLI digest, contract, observed revision, route, protocol, alias,
tool-free status, effort, window, timeout, caps and continuation budget.
A missing or changed dimension, an incomplete campaign or an unmeasured
route returns unknown (nonzero). A verified scope never enables tools or
grants access. Historical observations remain available without this flag.

**ChatDeepSeekPolicy.py CLI --self-test** checks the three wire formats,
retention and draft recovery locally. Its separate, billable **--live morph
--samples NEW_FILE** mode compares four 128-token tasks (a fixed sequence
and a reasoning control, each on Auto and high) in isolated chats. It
reports first visible text, correctness and all requests per arm. Missing
usage suppresses tokens per correct delivery. The local fixture exercises
measurement, not provider performance; a proxy does not inherit Morph’s
effort switch. This optional comparison is outside the release gate.

The fixed-request `ChatLive.py` campaigns disable extra effort checks.
For a separate **billable** comparison on the selected Morph profile, run
`python3 -IB tools/neverd-harness/tests/ChatEffort.py build-harness/bin/neverd-harness --live morph --samples effort.jsonl`.
Use `--self-test` in place of `--live morph --samples effort.jsonl` for loopback.
The comparison uses temporary workspaces, synthetic history and ten fixed
prompts, each tried once on Auto, low, medium, high and xhigh in balanced
order. Allow for **50 answer trials plus up to ten effort checks**, excluding
transport retries or recovery. The runner requires one completed answer
request per trial, a stable reported model, matching usage receipts and
an 8,192-token answer cap. It refuses to overwrite an existing sample file.
Scores use whitespace-normalized exact matches, not another model. Total
input/output tokens, first text and elapsed time include the effort check.
One pass tests these tasks and the levels sent, not general model quality
or a provider's private mapping from level to reasoning budget.

For the larger **billable** study add `--study` and choose a new sample file:

```sh
python3 -IB tools/neverd-harness/tests/ChatEffort.py build-harness/bin/neverd-harness \
  --live morph --study --samples effort-study.jsonl
```

This runs [twelve synthetic tasks](tests/ChatEffortTasks.py) in balanced order:
six reasoning problems and six read-only file chains, including two follow-up
corrections in the actual conversation. Each task runs in a new temporary
project under local-only Auto (`local`), hybrid Auto (`auto`), low, medium,
high and xhigh. Each mode gets 14 user turns and 16 expected reads. Text
answers keep the 8,192-token cap; tool requests use 4,096 to leave space for
schemas and receipts. With one model step per read and one final answer per
turn, budget for 180 main requests plus up to 14 effort checks. These are
estimates, not hard limits: extra steps or retries cost more.

Optionally pass `--baseline-cli PATH` to pair the current Auto with an
older **trusted** build on each task, alternating which goes first. This
adds another 14 turns plus their reads and effort checks. Both executables
use the chosen profile via the normal system credential store. Do not pass
untrusted executables. The script records build and suite hashes and will
not overwrite prior samples.

To compare **only hybrid Auto** across two trusted builds, add
`--paired-rounds N` (positive integer) to the live study with a baseline:

```sh
python3 -IB tools/neverd-harness/tests/ChatEffort.py build-harness/bin/neverd-harness \
  --live morph --study --baseline-cli /path/to/previous/neverd-harness \
  --paired-rounds 4 --samples hybrid-pairs.jsonl
```

This is **billable**. In each round both builds run the same 12 tasks
plus two new file chains, with a separate project per task and build.
The builds run next to each other. The starting build alternates by task
and flips on the next round. Per build and round: 16 user turns, 21
expected reads, approximately 37 main requests plus effort checks and
any additional steps. Keep all rounds, including failures. Compare
file turns separately from text-only controls to detect unrelated
model and service variation.

The per-turn `elapsedMs` and `firstTextMs` include any assessment.
Compare `judge.ms` and `judge.queueMs` with `answerMs` and
`answerQueueMs` to separate time until the first model progress event
or text from the remainder. Each queue figure is part of its phase total; it
includes network and service delays, not just server scheduling. `toolMs`
measures the union of tool request-to-result intervals, so parallel calls
are not double-counted. Do not add overlapping intervals to wall time.

For tail latency, run an even number of paired rounds so each build goes
first equally often per task. Compare strict and displayed correctness
before timing. The report uses nearest ranks for `p90Ms`, `p95Ms` and
`p90FirstTextMs`. `atOrAboveP90` includes **all** turns at or above that
build's cutoff, including ties, not necessarily the same cases in both
builds. Use the sample rows to match the same case and repeat. Compare
the slow turns with the full run and with unchanged tasks. Paired reports
also compute these measures separately for `byWorkload.text` (reasoning)
and `byWorkload.files` (workspace turns). Each has its own percentile
cutoff. Sum input and output for tokens; do not add the judge cost again.
In `auto.vsBaseline`, turns are matched by repeat and case. Compare
`lostAnswers` with `gainedAnswers` (visible replies) and `lostCorrect`
with `gainedCorrect` (including read chains). Equal totals can hide
different failures. Ties count as neither faster nor slower. A positive
`tokenDelta` means the new build used more tokens overall.

`answerAfterProgressMs` is answer time minus time waiting for the first
progress on each answer request. It includes generation and transport;
it does not measure private thinking time. `answerReasoningTokens` is the
provider-reported part of answer output, not an additional charge. It is
null if any contributing answer lacks the breakdown. `p90AnswerQueueMs`
and `p90AnswerAfterProgressMs` may describe different turns. Never add the
two percentiles to estimate end-to-end latency.

If a turn fails or never produces visible text, the study stops with
elapsed time, request counts and any recorded phase times. The samples
file retains completed turns. Report unfinished pairs separately, not as
fast successes or zero-cost calls. Do not repeat a paid run to replace
a failed result.

Each row's `toolSteps` lists public categories per main request, keeping
parallel calls together. For example, `[["read","search"],["submit"]]`
is a search alongside a read. A separate `["objects"]` or `["search"]`
after the reads instead indicates another round trip. A turn can fail
the strict check without an extra model request. The trace contains
no paths, arguments or third-party tool names. The study's prescribed
chains need no discovery; a search is not inherently wasteful in real use.

The strict score requires both an exact answer and the prescribed reads:
match the returned file contents to each call ID in order and require a
separate model step for every dependent read. Extra tools other than result
submission count against the score. `answersCorrect` compares the **displayed**
reply, including any notes. `valuesCorrect` compares the accepted answer
field when present or the visible text otherwise. Notes and unresolved
items are counted separately; a correct field cannot rescue an incorrect
reply. The report also separates verified file chains, whole-task passes,
request count, timing and token usage. The judge is included in totals and
also broken out separately.
Session counters are checked by delta so the follow-up is not double charged.
The CLI exposes reported-model hashes on text-only trials; workspace trials
verify the requested model and levels, not hidden provider routing.

The original Release run against live Morph (`morph-dsv41flash-1214`) used one
sample per task and policy. Times are per user turn, excluding project
setup. Tokens are totals across the 14 turns, including checks. Chains
count eight file turns, including follow-ups.

| Policy | Strict / 14 | Verified chains / 8 | Median (s) | Input | Output | Checks | Check tokens |
|---|---:|---:|---:|---:|---:|---:|---:|
| Local Auto | 14 | 8 | 4.06 | 30,809 | 12,083 | 0 | 0 |
| Hybrid Auto | 13 | 7 | 4.15 | 34,178 | 8,570 | 5 | 478 |
| Low | 14 | 8 | 4.33 | 30,797 | 8,288 | 0 | 0 |
| Medium | 11 | 6 | 4.17 | 35,225 | 11,787 | 0 | 0 |
| High | 13 | 7 | 4.97 | 32,138 | 10,304 | 0 | 0 |
| XHigh | 13 | 7 | 4.13 | 32,070 | 7,291 | 0 | 0 |

Hybrid Auto matched all 14 displayed answers, but made two extra tool
calls on the weighted mean and failed that strict check. Low used the fewest
tokens in this sample. Local Auto had the lowest median but a 22.89 s
90th percentile, compared with 8.50 s for hybrid Auto.

An earlier paired pass compared the hybrid router with `dec0cd1c7a`.
Across 14 turns, assessments fell from 11 to 5 and from 1,333 to
478 tokens (30.53 to 17.71 seconds total). Strict passes fell from 10
to 7. Diagnostics found extra visible notes even with the correct value
in the answer field. The table is a **separate** pass after
clarifying the delivery instructions, not a pool of the two runs.
Hybrid checks took 9.79 seconds in the second pass. Neither faster
answers nor equal accuracy on other tasks follow from fewer checks.

**Follow-up on redundant discovery.** New traces reproduced the extra
object listing and file search after both reads. Asking for faster
submission alone did not fix the problem: discovery also occurred in
parallel with reads. The file-only revision above instead favors a
direct answer when possible, without suppressing calls or notes.

Two later live passes compared this revision with `4f78155ca5` on the
eight file tasks of the paired suite, alternating the starting build.
The revision passed all 20 turns with all 42 prescribed reads. One
baseline turn lacked a valid completion or first-text measurement; it
was not rerun. On the **19 complete pairs**, strict passes went from
17 to 19, extra discovery calls from one to zero, and total tokens
from 78,586 to 74,335 including assessments. The median did not improve.
In separate positive controls the model still found a missing file by
search, read a replacement, and listed objects on request. These are
small samples on one route, not a guarantee of fewer calls or lower
latency. They do not supersede the six-way study.

`--live morph` accepts only the catalogued `morph-dsv41flash-1214` Responses
route at `api.morphllm.com`. `--live deepseek` instead requires the selected
Flash or Pro profile at `api.deepseek.com` on Responses, Chat Completions or
[compatible Messages](https://api-docs.deepseek.com/guides/anthropic_api/) under
`/anthropic`. `--capabilities` lists permitted targets and trial limits
offline, not measured provider limits. Supply a single campaign with
`--samples` to see verified observations by service, endpoint, protocol,
configured model, reported model hash, Harness build and contract revision.
The report separates summary, answer and continuation POSTs by cap and
requested thinking settings. Native DeepSeek medium and xhigh are aliases of
high; a gateway's levels stay separate. Requested bands are not proof of
quality. Discovery preserves explicitly declared Messages system/tool update
modes without assuming a proxy offers them. Counts, measured usage, estimation error and
delivered cases apply only to that configuration. A missing counter is not
measured zero; a requested switch is not proof the service honored it.
The `deepseek-text-3` contract requires zero tool definitions and explicit
protocol-specific completion or length codes for every POST. In addition
to answer delivery, `checks.compactionQuality` requires a verified primary
checkpoint, the retained correction and a consistent answer receipt.
A stale summary is not a transmission failure. Older contracts cannot
qualify a route under this version.
A Morph Responses result cannot qualify native DeepSeek or a tool-enabled
workspace. Unmeasured, incomplete or inconsistent routes stay `unknown`. These checks
test internally consistent receipts, not the authenticity of imported data.
The live run tests only the selected route; it does not switch endpoints. Only the app resolves the opaque credential
reference. Each case uses an empty temporary project with titles and memory
off and `NEVERD_HARNESS_CHAT_TEXT_ONLY=1` to omit tools for plain text trials.
The separate `--workspace-recovery` diagnostic omits this override and
uses read-only access. At a fixed 128-token cap it checks two interrupted
verbatim copies, their exact prefixes and snapshots after reopening, a
text-only repair, then a fresh question. It checks the actual tool counts
and fails on tool execution. A wrong prefix is not a missing-history
verdict. Do not mix its results with text release samples.
No user project is opened. Use a fresh output file; samples contain numeric
usage, request hashes and outcome metadata, not messages or audit bodies.

The suite uses a 12,288-token window, 45-second request timeout and 1,024
output tokens except for three cutoff tests (128 for 100 numbers, 512 for
300 and 128 for 100 followed by a corrected name after reopening a long
history). The joint case checks the correction on each request and the
single, persisted reply after another restart. Each cutoff requires a real
length stop, a public continuation and the entire sequence in order, with
no manual assistance and at most three follow-ups. The configured
limit must match the test budget and reported output must not exceed it.
Reasoning-only exhaustion is a failed trial even if the draft is recovered.
The other tests check a short marker first,
recall after restart, and automatic compaction of synthetic public history.
For restart recall, the runner compares the restored transcript with the
original turns (`setup.snapshotMatches`) and the outgoing public messages
with those turns plus the new question (`primary.historyMatches`). For
each stage, `providerAnswerDigest` hashes only the decoded public response,
using the same normalization as the delivered `answerDigest`. A disagreement
indicates a delivery discrepancy. If the snapshot, wire and delivery all
match but the answer is wrong, the model returned the wrong content for
that input. A correct guess cannot override missing or contradictory parts
of a recorded check. Older reports without these observations cannot locate
the failure. No raw replies, history or reasoning are exported.
`NeverDHarness.ChatReopen` exercises both chat panes, the three protocols,
tool availability, corrections and negative receipts on loopback.
For the last test the runner also reopens its disposable fixture with a neutral summary,
no prior answer and only the requests retained by Harness. This checks
correction recall independently of whether the real summary kept the name.
A failed marker or HTTP 401/402/403/429 stops the run. A failed trial is
not retried by the driver. Exit 1 means a failed release check; exit 2 means
the runner was blocked. The optional `--report` checks all six cases, a
single route and build, stable reported model hashes on every request, budget,
session receipts, timing, correction and continuation. It recomputes task and
normalized answer digests, checks ordered stages, actual length stops and
post-restart delivery. New cutoff trials also require exact text (including
spacing), compare the saved reply with the delivered one, and record
public fragment lengths, delivered length and the first differing offset
in `cutoffDelivery`. A completed continuation before the last POST fails
delivery unless it is the penultimate reply and Harness recorded a
`source_boundary_retry` for that exact follow-up. The corrected request
must have a different fingerprint. Both POSTs count against the original
budget. An older observation without the receipt cannot establish this
exception. Only the compaction task requires a capacity-triggered
summary, commit and separate verification request. The long corrected cutoff
task is not proof of compaction. Earlier v2 samples lack delivery evidence
and cannot qualify a v3 campaign. A switch that requests
no thinking is required on continuations. Positive reported reasoning on
such a request fails the gate; a zero count and a missing counter are
reported separately. No alias or unreported counter is inferred.

In `text-quality-v3`, `firstTextMs` and `primaryElapsedMs` refer to the main
question, not setup or a second check. `summaryWaitMs` covers foreground
compaction including corrections. The preflight deadline starts before the
transcript is ready. The first `context_compaction_started` event records
the time already spent estimating and selecting that transcript in
`preflightSetupMs`. Older logs lack this field and retain their original
timings. `verificationMs` is the additional check.
`elapsedMs` measures the complete task including setup, restarts and checks;
only unassisted passes enter qualified P95. All requests contribute to cost.
With no price, no reliable cache split or separately billed cache writes,
cost is unknown. Supply `--usd-per-million HIT MISS OUT`
only for a verified, flat three-rate tariff on the selected route.

### Historical effort budget

This is an **opt-in offline experiment**, not online learning or a change
to hybrid Auto. Use trusted, completed [ChatEffort](tests/ChatEffort.py)
JSONL runs with exact grades and measured usage. Nothing scans projects,
modifies your model settings, or sends history to a service. The fitter
reads only the files you name and makes no model calls.

```sh
# Fit a candidate for testing; use a fresh output path each time.
python3 -IB tools/neverd-harness/tests/EffortBudget.py \
  --train effort.jsonl --output candidate.json
# Test the same choice on separate, previously unseen tasks (repeat --validate for more runs).
python3 -IB tools/neverd-harness/tests/EffortBudget.py \
  --train effort.jsonl --validate holdout.jsonl
```

The fitter matches observed hybrid Auto, fixed medium and fixed high for
the same task and repeat within one build and workload. Only text tasks
with a measured assessment and both alternatives count. Known follow-ups
and seeded chats are excluded; older files without `hasPrior` pool these
with opening questions. Do not infer results for untried levels from
single-policy logs. Use disjoint task IDs for independent inputs and the
same model, endpoint, reported model identity and answer cap. Names are
join keys, never routing rules. A candidate needs at least three distinct
tasks, every answer correct and **both** lower nearest-rank end-to-end P90
and fewer total input + output tokens, including assessments. Among qualifying
levels, lower P90 wins, then lower token use. Each supplied validation run
can veto the choice, not retune it. This is a small-sample filter, not
evidence of generalization. `policy: null` means no new file is written;
do not reuse a stale candidate.

To measure the experimental choice against the current hybrid Auto, run
the **billable** comparison below instead of `--baseline-cli`. Both arms
use one trusted executable. Only the candidate receives the budget; the
order reverses each round. The original 16 turns per arm are followed by
four [new, independently gradable problems](tests/ChatEffortTasks.py).
Each round therefore measures 20 turns per arm, including ten read-only
workspace turns with two follow-ups. A four-round run is **160 user turns**
plus the associated model steps and assessments, not 160 requests.

```sh
python3 -IB tools/neverd-harness/tests/ChatEffort.py build-harness/bin/neverd-harness \
  --live morph --study --paired-rounds 4 --history-budget candidate.json \
  --samples budget-pairs.jsonl
# Offline again: check both changed turns and the full paired workload.
python3 -IB tools/neverd-harness/tests/EffortBudget.py \
  --train effort.jsonl --validate holdout.jsonl --feedback budget-pairs.jsonl \
  --output validated.json
```

Use only completed runs. Paired feedback must preserve perfect strict
scores (including verified reads) and improve both metrics for the
interventions and for the entire panel. Inspect unchanged controls and
per-round variation before attributing changes to the policy. Reports
are checked for internal consistency, not authenticated.

If validation passes, start a **new** desktop process from a POSIX shell,
for example `NEVERD_HARNESS_EFFORT_BUDGET="$(cat validated.json)" ndh-gui`.
The variable holds JSON, not a filename. It contains only a format version,
model, endpoint, answer cap and level. Use **Chat only** with **Auto**.
The runtime requires an exact model, route and cap match and support for
both levels. Manual effort, local-only mode, an enabled effort advisor,
explicit depth, locally recognized tasks, previous context, tools and
recovery retain their usual policies. A missing, invalid or mismatched
budget leaves the usual decision in place. Restart without the variable
to disable it. Do not carry the choice across provider changes without
retesting, even if the model name stays the same.

**Release trial: no default change.** On Morph Responses
(`morph-dsv41flash-1214`), the earlier multi-arm sample selected high on
four scored questions, and still selected it after removing one seeded
conversation using the matching input manifest. Two held-out runs of
the same four other questions both scored 4/4. P90 and tokens decreased
in the first run (21.265 → 20.425 s; 7,879 → 6,328) but increased in the
second (10.758 → 32.863 s; 6,831 → 7,706). The following four alternating
rounds tested the frozen **training-only candidate**, not a validated
policy. The tasks were synthetic; model responses, reads, usage and
end-to-end times were measured. No incomplete pairs or resampled answers.

| Turns per arm (overlapping subsets) | Strict: hybrid → candidate | P90 seconds | Total tokens |
|---|---:|---:|---:|
| All 80 | 78 → 80 | 7.441 → 7.995 | 204,915 → 196,539 |
| Original 64 | 62 → 64 | 15.111 → 9.265 | 195,338 → 188,641 |
| Four new questions × 4 | 16 → 16 | 5.774 → 4.302 | 9,577 → 7,898 |
| Actual interventions (20) | 20 → 20 | 5.774 → 4.615 | 13,086 → 10,967 |
| Unchanged file controls (40) | 38 → 40 | 5.742 → 5.821 | 156,182 → 154,610 |

The 20 interventions skipped 20 assessments (2,000 tokens). Displayed
answers overall were 79/80 vs 80/80. Both strict differences occurred
in unchanged file controls: a wrong answer and an extra search despite a
correct answer. They do not demonstrate improved reasoning. In both arms
the slowest eight turns were unchanged high-effort questions. With 80
turns, nearest-rank P90 is the ninth slowest: a judged question on one
side and an unchanged file turn on the other. The full P90 rose despite
the savings on changed turns. Neither that gate nor offline validation
passed. These measurements do not justify enabling the policy by default.

### High-effort latency study

**Benchmark only.** This is not the historical shortcut for ambiguous
questions. The eight slowest baseline turns in the previous 80-pair study
were local `complex` decisions at `high`. Each made one answer request,
without an assessment or tools. Of 169.640 seconds in total, 0.178 s was
outside the answer requests, 23.511 s elapsed before their first progress,
and 145.951 s after it. The service reported 25,598 reasoning tokens.
Progress is not necessarily visible text; the last interval includes
generation, transport and client work. These counters cannot isolate
server queueing or private reasoning time.

A separate local control sent the Release CLI a fixed Responses reply
over loopback, with either zero or 6,306 synthetic progress frames before
the visible text. With 12 alternating pairs, median end-to-end time was
14 vs 32 ms. This tests decoding many events in a burst, not the service's
actual event count or network pacing. It does not explain a delay of tens
of seconds on its own.

The experiment takes the median reported reasoning count, rounded up, of
all eligible high-effort openings in a prior paired reference run. It
requires at least three distinct tasks, complete measurements and no
incorrect eligible answers. The 20 reference turns from five tasks gave
a target of 490 tokens. This is neither a tuned constant nor a new output
limit. The system instruction suggests a first solution near that point,
reconsidering a stalled approach and spending more as needed to verify
the answer. It does not interrupt a response, lower effort or ask another
model. Task names and solutions never enter the runtime policy.

```sh
# Offline. The source is a complete paired study with an unmodified baseline.
python3 -IB tools/neverd-harness/tests/EffortBudget.py --calibrate-high \
  --train budget-pairs.jsonl --output high-trial.json
# Billable. One trusted executable, both arms, alternating first position.
python3 -IB tools/neverd-harness/tests/ChatEffort.py build-harness/bin/neverd-harness \
  --live morph --study --paired-rounds 4 --high-budget high-trial.json \
  --samples high-pairs.jsonl
# Offline. Check the frozen choice, never refit it on the new responses.
python3 -IB tools/neverd-harness/tests/EffortBudget.py --calibrate-high \
  --train budget-pairs.jsonl --feedback high-pairs.jsonl
```

Each arm keeps the previous 20 turns and adds four [independently
gradable problems](tests/ChatEffortTasks.py) on selection, ordering, load
balancing and code execution. Four rounds mean 96 turns per arm, including
40 read-only workspace turns with eight follow-ups. Requests for reads and
ordinary assessments are also billable. Use new output files. Never retry a
failure to improve the score.

Only the temporary text-only trial can use the target. Normal chat-only
workspaces ignore it, even if the budget variable is present. The model,
route and output cap must match. Manual choices, explicit deep requests,
advisors, prior context, recovery, tools and ordinary judge routing do not
receive the hint. If the hint would push a request into compaction it is
removed. In a trial receipt, `reviewTokens` (shown as **Soft reasoning
target**) records the requested guidance, not observed usage.

Compare `feedback.priorTail` using the same tasks in both arms. Membership
comes from direct high turns at or above the prior baseline P90, not the
fastest or slowest answers from the new run. The report also separates
the full panel, previous workload, all affected high turns, unseen high
tasks and file controls. Check `lostCorrect` as well as the totals. A
candidate must preserve perfect strict scores and improve both P90 and
total tokens across the scored panels; file controls count in the full
panel. Unbalanced order or fewer than three new high tasks also veto the
result. Calibration alone is not validation. Neither step enables anything.

**Release measurement, Morph Responses (`morph-dsv41flash-1214`).** Four
alternating rounds, all 192 turns accounted for. Columns compare current
hybrid Auto with the experiment. Subsets overlap.

| Turns per arm | Strictly correct | P90 seconds | Total tokens |
|---|---:|---:|---:|
| All (96) | 92 → 86 | 11.112 → 9.719 | 218,340 → 221,235 |
| Previous panel (80) | 76 → 72 | 5.260 → 7.474 | 198,834 → 201,473 |
| Direct high (36) | 35 → 33 | 13.975 → 13.259 | 46,232 → 52,576 |
| Prior slow tasks (8) | 7 → 7 | 17.730 → 37.861 | 18,584 → 24,669 |
| New problems (16) | 16 → 14 | 11.533 → 11.560 | 19,506 → 19,762 |
| Unchanged file controls (40) | 37 → 35 | 4.723 → 4.727 | 159,086 → 156,097 |

Among the 36 directly affected turns, 18 were faster and 18 slower.
Three previously correct replies became wrong, all three faster. One
previous error was corrected. The full-panel P90 decrease does not
imply a better result: P95 rose from 12.100 to 13.259 s.

On the previous slow tasks, one correct answer was lost and another
gained. A shorter incorrect response is not a speedup. With eight turns
per arm P90 is the maximum: median latency fell from 12.746 to 11.820 s,
but the longest experimental turn took 37.861 s, including 36.184 s after
first progress. Across these eight turns the extra input was 336 tokens
and output grew by 5,749 tokens. The target did not reliably shorten
generation. Differences in unchanged controls are not evidence for or
against the prompt. The offline check returned `policy: null`; the normal
Auto path is unchanged.

### Native effort and calculation trials

Both alternatives are **study only**. Neither changes hybrid Auto in the
CLI or desktop, edits a profile or grants tools in an existing project.
Compare them separately, not as a combined treatment:

- **baseline** runs current hybrid Auto.
- **native** requests `reasoning.effort=low` instead of `high` on an eligible
  opening request, through the existing model capability ladder and
  Responses codec. No extra prompt, judge or model change. This is a
  [provider effort level](https://www.morphllm.com/blog/deepseek-v4-1-flash),
  not a measured internal budget. The [Responses output limit](https://api-docs.deepseek.com/api/create-response/)
  also covers visible answers, so it is **not** lowered to cap reasoning.
- **verify** retains `high`. The only tool in this isolated trial is
  `verify_calculation(code)`. The normal action registry dispatches a
  calculation in two fresh, resource-limited Monty interpreters. Blank,
  failed or differing outputs are not verification. The model sees the
  result and can correct a calculation or answer. The trial accepts no
  project sources, evidence, saved results, plugins or gateway tools.
  It requires a fresh, empty project with full access and does not extend
  read-only or chat-only access. The separate file tasks stay read-only.

The selector sees no answer keys or case names. Only a fresh complex
question that local rules would send directly at `high` is eligible. The
model, route and output limit must match. Manual effort, explicit depth,
previous history, advisor checks, ordinary assessments and recovery are
not targets. Tool follow-ups still use the normal effort policy.

Run the offline check first, with `neverd-harness-python` beside the CLI:

```sh
python3 -IB tools/neverd-harness/tests/ChatEffort.py build-harness/bin/neverd-harness --self-test

# Billable: use the configured Morph Responses route and a new results path.
python3 -IB tools/neverd-harness/tests/ChatEffort.py build-harness/bin/neverd-harness \
  --live morph --study --budget-trials --paired-rounds 3 --samples trials.jsonl
```

Each block of three rounds rotates the order for every task. The
[workload](tests/ChatEffortTasks.py) keeps the previous 24 turns and adds
four unseen questions. Three rounds mean 252 turns, including 90 file
turns. Before billing, a loopback server checks the native request diff
and exercises the real calculator. Samples contain counters and digests,
not code, tool outputs, private reasoning or credentials.

Compare `answersCorrect` (visible reply) with `correct` (strict grade).
File turns require exact content and the ordered read chain. For treated
verification turns, `calculations` counts tool calls and `repeated` counts
matching replays. `calculationMatch` counts turns where the last checked
output reached the model before its reply and matches the displayed
answer. Repeating a wrong formula is possible: the independent answer
key still has to match. A correct guess without the tool is not verified.

Inspect `directHigh`, `holdout`, `byRound` and `vsBaseline.lostCorrect`
before comparing end-to-end P90 and input plus output tokens. Include
every assessment and tool follow-up. Reasoning tokens are already part of
output. The report's `minimumChecksPassed` requires perfect strict scores,
lower P90 and fewer total tokens overall, on affected questions, on the
holdout and in each round. Even a pass never installs a policy.

If a standalone text answer succeeds but the effort check has incomplete
or estimated usage, the study marks `usageIssue` and leaves input and
output totals null. It does not resend the question. The paired report
lists the affected round and case in `excludedTriples` and excludes all
three versions of that turn. This is a partial comparison: both variants
fail the gate and the command exits nonzero. If assessment fails before
any answer request, the study records the failed attempt and stops.
Missing rows are not accepted.

**Decision for `morph-dsv41flash-1214`: keep both experiments off.**
In three rounds, 82 of 84 triples had complete measurements. One baseline
assessment lacked reliable usage and another produced no answer. Neither
was resampled. All 39 affected triples were complete. The displayed answers
were correct in all three arms, but only 38 verification replies also
matched the calculation. Native low increased P90 on these tasks.
Verification lowered P90, but 43 tool calls increased model requests
from 39 to 82. Extra input exceeded the output savings. The original
two slow problems alone would have suggested improvements from both
variants; the wider panel did not support that conclusion.

### Selective calculation verification

This **opt-in, billable** comparison pairs unchanged hybrid Auto with
the same model, effort and answer limit. It does not change ordinary
CLI or GUI chats. Use a fresh sample file on the same configured Morph
Responses profile as the calibration, with the calculator beside the CLI:

```sh
python3 -B tools/neverd-harness/tests/ChatEffort.py build-release/bin/neverd-harness \
  --live morph --study --selective-verification 834 --paired-rounds 4 \
  --samples selective.jsonl
```

The argument is a **forecast of output tokens saved**, not a cap or a
runtime default. Freeze it before running the comparison. For the pilot
on `morph-dsv41flash-1214`, use the previous three-way trial's 21 complete
constrained-count pairs. Subtract **all** verification output tokens
from baseline output within each pair. Keep negative values, cap positive
outliers at the nearest-rank P90 of those differences and round the mean
down. This yielded 834. The CLI receives one aggregate with the model,
endpoint and answer limit, never task IDs, solutions or per-question
timings. Do not transfer this estimate to another profile.

* Only a first, local `high` decision based on linked constraints and
  a counting request qualifies. The experiment requires an empty,
  memory-free project. Manual settings, explicit depth, prior turns,
  code blocks, ordinary model assessments and file tasks stay outside it.
* Using the normal request codec and context estimator, price one
  uncached replay of the compact request plus any extra opening input.
  Compare against the same tool-free conversation role sent on a veto,
  not the longer workbench instructions.
  If `expectedOutputSavings` does not strictly exceed `calculationCost`,
  send the original tool-free request. No model call estimates the gain.
  This is a forecast: program length, retries and provider billing vary.
* When selected, omit instructions for unavailable editing, approvals
  and delegation. Retain the language and trust rules, original question,
  tool schema, calls, outputs and provider history. The model can correct
  a mistake. Never use stdout as an automatic answer.

An even number of passes reverses each pair's order. Four passes cover
256 turns, including four new problems per arm per pass. Loopback checks
both sides of the break-even point with the real helper before billing.
It rejects estimates that cannot cover even the short preflight probe.
Inspect `selected` in **both** arms alongside `directHigh`, the new
`holdout`, the whole run and each round. The same strict criteria as
above apply, including to selected turns. An incomplete pair is reported
in `excludedPairs` and blocks promotion. `replayBytes` measures repeated
instructions, schema and opening input in compact JSON, not wire traffic
or tokens. `followupInput` is measured input after the initial calculation
request, already included in total tokens. Never add it twice.

**Decision for `morph-dsv41flash-1214`: keep hybrid Auto.** All 256 turns
were attempted over four rounds. One baseline reply failed the request-count
check. It was not retried. Both sides of that pair were excluded; the totals
below are for 127 complete pairs, not the entire bill.

Compared with hybrid Auto, correct displayed answers rose from 124 to 126,
but strict passes fell from 124 to 120. Both arms passed all 40 file turns.
End-to-end P90 fell from 11.048 s to 7.564 s. Total tokens fell only 0.18%
and increased in two rounds.

On the 39 matched turns that offered verification, all 39 displayed
answers were correct but only 33 matched the last calculation returned to
the model. Extra input exceeded the forecast on every selected pair.
The trial saved 44,802 output tokens but added 45,410 input tokens,
including 37,532 after the opening requests. The 34 single-call
turns saved 10,152 tokens in total; five multi-call turns cost 10,760 more.
That split is retrospective, not a way to select questions in advance.

If a standalone calculation-study reply fails the request-count check,
the runner now records `unverified_request_shape`, request counts and
the visible-answer check before stopping. The strict score and token
totals remain unknown. Do not count this as a success, a free turn or a
reason to resample.

### Bounded calculation review

Add `--guard-calculation` to the [selective verification
study](#selective-calculation-verification) to compare **ordinary hybrid
Auto** with bounded review on the same schedule. This is a separate,
billable experiment, not an option enabled in normal CLI or GUI chats.
It uses the same frozen cost prior and eligibility rules. The command
without the flag still runs the earlier experiment.

```sh
python3 -B tools/neverd-harness/tests/ChatEffort.py build-release/bin/neverd-harness \
  --live morph --study --selective-verification 834 --guard-calculation \
  --paired-rounds 4 --samples guarded.jsonl
```

1. **Compute.** Offer only `verify_calculation`. Accept one program per
   step. A successful check still requires two fresh Monty runs with
   identical output. Expect one nonnegative decimal count, not several
   subtotals, commentary or instructions.
2. **Review.** After a stable count, remove the tool schema. The same
   model sees the original question, program and receipt and checks the
   method. The runtime compares the complete draft with the count after
   trimming surrounding whitespace. It never substitutes stdout for
   the model's answer.
3. **Correct at most once.** A failed calculation, an unusable count or a
   conflicting draft shares one correction opportunity. The model can
   revise the text or try a different program. Extra calls in a batch and
   identical code after trimming are refused with paired error receipts.
   After a second program the final request has no tools. Only the last
   answer is displayed. A remaining mismatch fails verification, even if
   the displayed answer alone was right.

The study checks the phase and tool list on each request and independently
checks that results reached the model. `calculationRepairs` counts turns
entering correction, `calculationDisputes` the subset triggered by a draft
disagreement, and `calculationBlocked` refused calls. `calculations`
includes those calls. `replayBytes` counts the common instruction prefix,
the repeated opening input and any reoffered schema in compact JSON.
Compare measured tokens, not this byte estimate. All review and correction
requests count toward end-to-end latency and usage. A repeatable wrong
program still fails the independent answer key.

**Decision for `morph-dsv41flash-1214`: keep hybrid Auto.** In four rounds
of 32 turns per arm, both arms answered 125/128 correctly and passed
124/128 strict checks. Each had one assessment with no answer. We kept
both failures, resumed at the next scheduled turn without resampling and
excluded both affected pairs from the cost and latency comparison.

Across the 126 complete pairs, both arms had 124 correct displayed answers
and 123 strict passes. With bounded review, end-to-end P90 fell from
12.810 s to 7.817 s (38.98%) and total tokens from 285,752 to 264,602
(7.40%). These totals do not price the missing pairs. There were two
strict losses and two gains, all outside the selected subset. Incomplete
measurements, missed checks and a 4.14% P90 increase in round three rule
out enabling the policy by default.

All 40 selected pairs passed in both arms. Each verification used one
tool call. One draft disagreed and the model corrected it without
running another program. P90 fell from 33.505 s to 13.226 s and tokens
from 83,834 to 63,205. The 41 additional model requests included the one
correction. Saving 42,701 output tokens outweighed 22,072 extra input
tokens, but only 16 of 40 pairs used fewer tokens individually.

### Forecasting verification gains

Use `--calculation-history` with [bounded review](#bounded-calculation-review)
to test a stricter admission rule. This is an **opt-in, billable** comparison
against unchanged hybrid Auto, not a new default for the CLI or GUI.
Keep the previous, ungated guarded JSONL in schedule order. Use a fresh
output file. Do not use the new run to tune its own forecast.

```sh
python3 -B tools/neverd-harness/tests/ChatEffort.py build-release/bin/neverd-harness \
  --live morph --study --selective-verification 834 --guard-calculation \
  --calculation-history guarded.jsonl --paired-rounds 4 --samples forecast.jsonl
```

* **Fit before billing.** Check the prior paired study, model, endpoint,
  output limit, suite and receipt shape. Replay the eligible prompts on
  loopback to obtain the current runtime's class and cost; never score
  these mock replies as observations. Historical answers and timings are
  not sent to the provider. The runtime receives just two allowances,
  not task IDs or individual scores.
* **Require support.** Separate constrained counts with an arithmetic
  expression or aggregate cue from other eligible counts. These are coarse
  signals, not a mathematical parser. Each class needs at least three
  distinct tasks. Every task needs balanced order, strict passes on all
  guarded attempts and positive median savings in both time and total
  tokens. Unsupported classes get zero. If no observed task clears the
  current cost, preflight stops before any paid call.
* **Price the downside.** From each pair's output savings subtract any
  extra input above the replay estimate, including correction overhead.
  Take the nearest-rank lower quartile within each task, then the median
  across tasks, rounded down. Clamp to zero and the original savings
  estimate. This ceiling cannot broaden eligibility. The allowance must
  strictly exceed the new request's estimated cost. Otherwise send the
  original hybrid Auto request without the calculator.

Inspect `calculationClass`, `calculationForecast` and `calculationCost`
on the opening receipt. The report includes both `calculationGains` and
`forecastVetoes` (previously affordable offers now withheld). No extra
provider request predicts the gain. Review, correction, independent
grading and promotion checks are unchanged. Fresh rounds on the same
tasks test repeatability, not generalization to new tasks.

**Decision for `morph-dsv41flash-1214`: keep hybrid Auto.** Four rounds
covered 256 attempts. The forecast admitted 12 of 40 candidates and
withheld 28 offers. Across all attempts, correct displayed answers went
from 123/128 to 124/128. One reference turn included recovery and one
forecast turn included a summary. Both failed the request-count check.
Keep their visible grades but exclude both pairs from strict scoring
and cost comparisons. Neither attempt was repeated.

Across the 126 complete pairs, both arms had 122 correct visible answers
and 120 strict passes. End-to-end P90 fell from 12.561 s to 10.071 s
(19.82%) and total tokens from 278,376 to 250,279 (10.09%). These are
matched totals, not the full bill. Both exclusions were in the admitted
subset. Of its ten complete pairs, nine were faster and cheaper, but
each arm made one mistake on a different task. One displayed answer
agreed with a repeatable wrong calculation. Overall P90 rose 32.08% in
round three and tokens rose 4.68% in round four. The quality and
consistency requirements were not met.

### Blind calculation cross-check

Add `--cross-check-calculation` to the [forecast
study](#forecasting-verification-gains) to compare hybrid Auto with two
ways of counting. This is a **billable experiment**, off in both the CLI
and GUI. Supply the original guarded study, **not** the forecast results
or the new evaluation file. The earlier forecast still decides which
counts qualify. It does not estimate the extra cost of the second method.

```sh
python3 -B tools/neverd-harness/tests/ChatEffort.py build-release/bin/neverd-harness \
  --live morph --study --selective-verification 834 --guard-calculation \
  --calculation-history guarded.jsonl --cross-check-calculation \
  --paired-rounds 4 --samples cross.jsonl
```

For each admitted count, the same model stays on `high`:

1. **Direct:** write a program to count valid candidates.
2. **Complement:** start from the original input without the first
   program, output or conversation handle. Independently choose a finite
   strict superset and print two unsigned integers: its size and the
   number of candidates violating at least one rule, counted once each.
   The runtime checks the bounds and performs the subtraction itself.
3. **Reconcile:** show the available evidence to the model with no tools.
   Keep its answer even on disagreement. Never replace it with a tool
   result or spend another call to break a tie.

The existing calculator runs each distinct program twice in fresh Monty
instances. Repetition checks stability, not correctness. `crossComplete`
counts pairs of usable results; `crossAgree` counts equal results after
subtraction. A strict pass also requires the displayed answer to agree
and to match the separately prepared reference. The model can still
misread the same constraint twice. The experiment checks separation and
the numerical relationship, not semantic independence of arbitrary code.

The entire evaluation suite is new: 22 standalone questions and ten
file-reading turns, including two follow-ups. None supplies calibration
data. Each side goes first twice per case. Four rounds give 128 pairs,
**256 user turns**, not 256 provider requests. Include all measured
requests, including the blind pass and final review. Compare displayed
and strict accuracy separately; file tasks still require ordered reads.
Missing accounting excludes the pair and blocks promotion. Check P90
and total input plus output tokens overall, on direct-high turns, on
admitted turns and in each round. No study changes the user's settings.

**Four rounds on `morph-dsv41flash-1214`: keep hybrid Auto.** Across all
256 attempts the baseline returned 120/128 correct answers and the
experiment 119/128. Time to completion or failure at P90 was 17.375 s
and 11.434 s respectively. Three baseline turns made two answer requests
instead of one. Two experimental turns ended without an answer. They
count as failures, not retries or free requests. The first such failure
was recorded from the driver's exception; the driver now saves standalone
no-answer failures before stopping. The study continued from the next
unattempted turn each time, without changing the policy or tasks.

Exclude both sides of those five pairs from strict and token comparisons.
The following are matched totals, not a full bill:

| 123 complete pairs | Hybrid Auto | Cross-check |
| --- | ---: | ---: |
| Correct answers | 118 | 116 |
| Strict passes | 117 | 110 |
| End-to-end P90 | 11.503 s | 10.650 s |
| Input + output tokens | 253,276 | 272,253 |

Overall matched P90 fell 7.42%, but tokens rose 7.49% and increased in
every round. In the **27 complete pairs selected for verification**, the
experiment answered 27 correctly versus 26 for the baseline. Only 24
produced two usable results, all in agreement. The other three answers
were correct but lacked the required evidence. P90 rose from 23.650 s to
24.634 s in this subset. The 54 extra model requests and changed opening
added 34,572 input tokens, exceeding the 15,309 output tokens saved.
The 96 untreated pairs also varied; not every difference in the overall
score can be attributed to the cross-check.

### Single-request local cross-check

Use `--local-cross-check` **instead of** `--cross-check-calculation` in
the [forecast study](#forecasting-verification-gains). This is a billable
experiment, not a CLI or GUI default. Use the original ungated guarded
study for calibration and a new output path. Neither the blind study nor
this trial contributes examples to its forecast.

```sh
python3 -B tools/neverd-harness/tests/ChatEffort.py build-release/bin/neverd-harness \
  --live morph --study --selective-verification 834 --guard-calculation \
  --calculation-history guarded.jsonl --local-cross-check \
  --paired-rounds 4 --samples local-pair.jsonl
```

The existing eligibility rules and historical class estimates still
apply. The admission test prices the extra opening input, not a replay
that will never be sent. That estimate is not a token receipt and cannot
predict the full cost of writing two programs and an answer.

* **One model request per admitted turn.** At `high`, the model supplies
  a single `verify_calculation` call with two programs and its own final
  unsigned decimal `answer`. The first program (`code`) counts valid
  candidates directly. The second (`complement`) prints a finite
  population size and the number rejected, counting each exclusion once.
  No retry, repair or model review follows that request.
* **Local verification.** Reject blank or identical programs. Each
  program must reproduce its output in two fresh Monty instances without
  the other program's state or result. The runtime checks the partition,
  subtracts the exclusions and compares the two counts with the declared
  answer. A disagreement never replaces the answer with tool output.
  A tool-free guess has no verification evidence. A failed request with
  no answer is recorded before the runner stops; do not resample it.
* **Different methods, shared generation.** Unlike the blind trial,
  the two programs can share a mistaken assumption. Separate execution
  does not prove algorithmic independence. A strict pass needs both
  usable results, agreement and a match to the independent reference.
  Inspect `local_pair`, `crossComplete`, `crossAgree`, `calculationMatch`
  and `followupInput`. One calculator call now covers two programs.

The new workload has 22 standalone questions and ten file-reading
turns, including two follow-ups. The file tasks retain the original
read-only tools and ordered evidence checks. Both arms go first twice
per case. Four rounds make 256 user turns, not 256 provider requests.
Keep unanswered turns in overall accuracy. Compare tokens only on
complete pairs. Missing accounting, a strict failure, or a P90 or token
regression overall, on direct-high or selected turns, or in any round
rules out promotion.

**Four rounds on `morph-dsv41flash-1214`: keep hybrid Auto.** The
baseline answered 119/128 correctly and the experiment 105/128. P90
time to completion **or failure** was 13.699 s and 12.120 s respectively.
Five experimental turns returned no usable answer. Two baseline turns
made an extra answer request. One pair had both issues, leaving 122
complete pairs. No attempted turn was rerun.

| Complete pairs only | Hybrid Auto | Local cross-check |
| --- | ---: | ---: |
| Correct answers | 115/122 | 105/122 |
| Strict passes | 114/122 | 105/122 |
| End-to-end P90 | 10.410 s | 12.050 s |
| Input + output tokens | 244,625 | 259,043 |

Matched P90 rose 15.75% and tokens rose 5.89%. These are paired
measurements, not the full bill. The extra cost persisted in all four
rounds. All 32 admitted experimental turns used exactly one model
request each. In 27 turns the two calculations yielded equal counts,
but ten declared answers differed from that count and were wrong
against the reference. The study did not save the program outputs, so
this does not establish whether the programs themselves were correct.

In the 26 complete admitted pairs, P90 fell 18.94% but correct answers
fell from 26 to 17. No follow-up input was sent, yet the opening input
grew by 6,994 tokens and output by 3,552. Generating both programs and
committing the answer before seeing the results did not preserve quality.

### Certified count delivery

Use `--certified-count` **instead of** either cross-check flag in the
[forecast study](#forecasting-verification-gains). This billable trial
leaves hybrid Auto, manual levels, normal chats and both GUIs unchanged.
Use an ungated guarded history compatible with the current build and
profile, not the output of this trial. If the cost of the original
guarded request has changed, preflight rejects stale observations.
Do not edit old receipts to force a match.

```sh
python3 -B tools/neverd-harness/tests/ChatEffort.py build-release/bin/neverd-harness \
  --live morph --study --selective-verification 834 --guard-calculation \
  --calculation-history guarded.jsonl --certified-count \
  --paired-rounds 4 --samples certified.jsonl
```

**What can be checked?** Only a complete, self-contained count in this
restricted notation. For example, either line asks for the same count:

```text
Count integer solutions: 1<=x<=3, 1<=y<=3, x+y<=4. Integer only.
整数解有多少组：1≤x≤3，1≤y≤3，x+y≤4。只输出整数。
```

* After the opening phrase, declare one inclusive integer interval per
  variable (single lowercase Latin letter), then one or more comparisons.
  Commas separate clauses, all of which must hold. The final integer-only
  suffix is optional. Count **ordered assignments** of the named variables.
* Compare sums or differences of variables, integer literals and products
  of two factors with `<`, `<=`, `=`, `==`, `!=`, `>=` or `>`. The parser
  also accepts `≤ ≥ ≠ × −` and Chinese commas. No rounding, implicit
  multiplication, extra prose, inferred bounds or model-supplied formula.
* Limits: 1,024 UTF-16 code units after trimming, magnitude at most
  1,000,000 per bound or literal, 65,536 candidate tuples and at most
  1,000,000 term visits. Reject partial parses, duplicate or unbound
  variables, reversed ranges and partitions with no exclusions. A valid
  count of zero is different from an unsupported query.

**Who supplies the answer?** Before offering a tool, the runtime parses
the entire original question and enumerates the domain with bounded
integer arithmetic. It has no access to the study answer key. If this is
not possible or the existing `high` eligibility and cost checks do not
pass, the request remains ordinary hybrid Auto. On admission:

1. One model request supplies only `code` and `complement` in one
   `verify_calculation` call. There is no answer field. The first program
   counts solutions; the second prints the full box size and number of
   rejected tuples, counting each rejected tuple once.
2. Reuse the [local cross-check](#single-request-local-cross-check):
   distinct programs, two runs each in fresh Monty interpreters, stable
   outputs and a valid partition. This does **not** establish independent
   reasoning. Both programs could have implemented the same wrong rule.
3. Require the full population and both counts to match the native
   enumeration. In the example, two counts of 3 fail. Even a direct 6
   and a partition of 8 minus 2 fail: the domain has 9 tuples, not 8.
   Only the runtime's formatted integer can be returned. Missing evidence
   means abstention or failure, never a guessed number, raw program output
   or another request to the model.

Inspect `certified_count`, `crossAgree` and `countCertified` separately.
The study grades the visible reply against independent references;
abstentions and missing answers are not successes. Each of the 32 new
turns runs four times per arm, twice in each order. Eight are deliberately
eligible formal queries. The other 24 include a forecast veto, unsupported
prose, optimization, ordinary questions and ten ordered file-read turns
(two follow-ups). This is not a sample of how often ordinary chat qualifies.
Neither this panel nor either prior cross-check panel trains the forecast.

**Four rounds on `morph-dsv41flash-1214`: keep hybrid Auto.** Both
arms ran on the frozen study build based on `f9a982c5bb`, before the
later change to tool-free conversation instructions and admission cost.
After integration the preflight rejected the previous cost history.
An offline replay with the frozen allowances selected the same eight
questions. It was not another live comparison on the new build.
The experimental arm answered more questions correctly, but on one selected
pair it failed to return a number where the baseline was correct. The
second round also lost one correct answer on complete pairs. The quality
and accounting requirements were not met.

| All 256 attempts | Hybrid Auto | Certified study |
| --- | ---: | ---: |
| Visible answers correct | 98/128 | 108/128 |
| P90 to completion or failure | 28.937 s | 11.027 s |
| Provider requests, including assessments and tools | 248 | 243 |
| Selected turns correct | 16/32 | 27/32 |

All 32 selected experimental turns used one model request each. The
runtime delivered 27 numbers, all correct against the independent key.
It withheld four (one disagreement and three incomplete checks), and
one request yielded no answer. This is **27/32**, not 100% accuracy.
None of the agreeing pairs was wrong in this sample. Loopback tests
separately cover correlated wrong counts and wrong populations.

Three baseline turns made an unexpected extra request. The experimental
arm had one incomplete assessment receipt and two unanswered turns.
No attempted turn was resampled. Exclude these six pairs **only** from
matched metrics; unknown usage is not zero. Tokens below are provider
input plus output, including assessments and tool steps, not a full bill.
P90 is the nearest rank of end-to-end wall times in each arm.

| 122 complete pairs | Hybrid Auto | Certified study |
| --- | ---: | ---: |
| Correct answers | 96 | 104 |
| Strict passes including required evidence | 96 | 103 |
| P90 | 24.597 s | 9.947 s |
| Tokens | 302,159 | 243,903 |

Matched P90 fell 59.56% and tokens fell 19.28%. In the **28 complete
selected pairs**, correct answers rose from 16 to 24, P90 fell from
37.897 s to 12.632 s and tokens fell from 94,051 to 43,982. Both arms
made 28 model requests. The study spent 6,860 more input tokens but
saved 56,929 output tokens with no result replay. In the 94 remaining
pairs the requests were unchanged in loopback tests, yet P90 also fell
(10.950 s to 7.980 s). Both answered 80 correctly, with 80 versus 79
strict passes. Do not attribute all of the observed difference to the
new mechanism or extrapolate from eight formal tasks to ordinary chat.

### Hybrid Auto after an inconclusive count

This is an **opt-in, billable comparison**, not a change to chat or GUI
defaults. `--count-fallback` retains every [certified count](#certified-count-delivery)
check. It applies only to an eligible, isolated opening request with a
complete native interpretation and sufficient forecast savings. No task
names, expected answers or holdout statistics enter the runtime.

* A successful certificate still takes one model request. Both distinct
  programs must run reproducibly and confirm the original domain, the
  exclusions and the number of solutions. Agreement alone is insufficient.
* If a completed request supplies no usable pair, fails execution, disagrees
  or contradicts the native count, record the failed check. Ask hybrid Auto
  **once** with the original user input, ordinary conversation instructions
  and no tools. No generated program, candidate, output, previous response
  ID or failure hint is sent. The second request is not a repair. Do not
  retry a transport error, cancellation, truncated response or incomplete
  usage receipt.
* Buffer the reply. Accept only plain text equal, after trimming, to the
  native count in canonical decimal notation. Otherwise withhold the
  number. Even a correct fallback has `countCertified=false` and
  `verified=false`. Track `countFallback`, `fallbackReason` and
  `fallbackMatched` separately. Grade the delivered answer against an
  independent key. Include both calls in elapsed time and usage.

Use a POSIX host and fresh sample paths. Calibrate on the previous eight
formal questions, not on the new comparison. Each task runs in both orders
against hybrid Auto, without fallback (32 user turns):

```sh
python3 -B tools/neverd-harness/tests/ChatEffort.py build-release/bin/neverd-harness \
  --live morph --study --guard-calculation --selective-verification 834 \
  --calibrate-count-fallback --paired-rounds 2 --samples count-calibration.jsonl
```

The offline preflight checks the schedule, model, route, measurement scope
and current opening costs. For each missing certificate in a complete pair,
reserve another full Auto turn in time and tokens. Average the two orders
per task. Credit output saved less any input overrun above the predicted
cost and the fallback charge. Incomplete tasks get zero; tasks that do not
save **both** time and tokens cannot earn positive credit. Require at least
three complete tasks. Clamp the median over all eight to the range from
zero to the calibration ceiling. Plain counts remain disabled.

```sh
python3 -B tools/neverd-harness/tests/ChatEffort.py build-release/bin/neverd-harness \
  --live morph --study --guard-calculation --selective-verification 834 \
  --count-fallback --calculation-history count-calibration.jsonl \
  --paired-rounds 4 --samples count-auto.jsonl
```

On the study build, four of 16 calibration pairs lacked comparable usage.
Only two of eight tasks saved both time and tokens. The fitted allowance
was **zero**. The command above therefore stops before paid evaluation.
For the separately authorized measurement, we appended
`--measure-count-fallback` to that command. It tests arithmetic counts at
the original ceiling (834), **not** at a refitted or recommended budget.
It preserves `calibratedGains`, sets `measurementOnly=true` and forces
`minimumChecksPassed=false`. The ordinary path matched hybrid Auto on all
32 opening scenarios in loopback tests.

**Four rounds on `morph-dsv41flash-1214`: keep hybrid Auto.** We froze
the live comparison on dev `870579dfc8` with the fallback changes. Both
arms used the same Release binary. The new English and Chinese panel
contains 22 standalone questions and ten ordered file turns (including two
follow-ups). Each arm took each turn four times, twice in each order.
These are repeated measurements of eight eligible arithmetic questions,
not 32 different eligible problems.

| All attempts | Hybrid Auto | Measurement only |
| --- | ---: | ---: |
| Correct replies | 108/128 | 124/128 |
| P90 to completion or failure | 27.579 s | 11.133 s |
| Provider requests, including assessments and tools | 248 | 247 |
| Correct replies on selected questions | 19/32 | 32/32 |

All 32 selected experimental turns earned a certificate on the first
request. **Zero live fallbacks** means no estimate of recovery probability
or incremental fallback cost. This is not evidence that fallback rescued
the five previous non-deliveries. In particular, the earlier case where
Auto was right lacked a reproducible program pair. Loopback tests inject
that failure and others, compare the fresh request with the control, and
check both correct and wrong answers. They are not additional live trials.

The baseline made an unexpected extra request on the same question in
each round. Retain the four attempts for accuracy and wall time; exclude
their pairs only from matched metrics. Do not resample or count unknown
usage as zero. The study exits nonzero after reporting the incomplete
accounting. P90 is nearest rank per arm; token totals include provider
input and output for every step of each complete pair.

| 124 complete pairs | Hybrid Auto | Measurement only |
| --- | ---: | ---: |
| Correct replies | 108 | 120 |
| Strict passes, including required evidence | 107 | 115 |
| P90 | 24.007 s | 10.679 s |
| Tokens | 284,442 | 243,492 |

Matched P90 fell 55.52% and tokens fell 14.40%. On the 28 complete
selected pairs, P90 fell from 30.883 s to 14.874 s. Both arms made 28
requests. The experiment spent 9,884 more input tokens but saved 59,906
output tokens (90,186 to 40,164 total). None of the 19 correct selected
baseline answers was lost.

Two correct baseline replies were lost **outside** the selected group.
Loopback showed unchanged requests on these controls, not deterministic
model outcomes. On the 40 file pairs, strict passes fell from 37 to 34,
P90 rose 36.36% and tokens rose 5.84%. Overall strict passes in round two
also fell from 27 to 26 on 31 complete pairs. Better aggregate scores do
not establish that quality is preserved.

**After integration.** Upstream changed the system instructions while
this comparison was running. In loopback on the integrated build, the
estimated opening surcharge for the eight arithmetic questions went
from 193–194 to 197 tokens. Preflight correctly rejected the earlier
calibration for reuse. A separate offline check at zero still produced
the same requests as the integrated control. At the measurement ceiling,
the same eight questions qualified, and injected failures produced the
ordinary control request as the fallback. These are not new live results;
run a fresh calibration before a future comparison.

### Serial project reads in hybrid Auto

`--serial-read-study` is an **opt-in, billable comparison**, not a change
to the CLI or GUI defaults. It compares ordinary hybrid Auto with a
smaller tool catalog on explicit project file reads. It does not enable
a calculator, change effort levels or set a lower output limit.

```sh
python3 -B tools/neverd-harness/tests/ChatEffort.py build-release/bin/neverd-harness \
  --live morph --study --serial-read-study --paired-rounds 4 \
  --samples serial-reads.jsonl
```

Use a POSIX host, a supported Responses profile and a new output path.
The runner uses temporary projects. The app resolves its own credential.
It first replays the previous ten file turns on loopback. The paired
requests must carry identical input (including every tool result), effort,
output caps and reader schemas. A narrowed request must be smaller than
the original. The calibration does not send a provider request or reuse
a count budget. Neither calibration nor routing uses the new answer key.

For the experimental arm the runner scopes `serialRead` to the model,
endpoint and cap in the existing study policy. In read-only plain chat,
if the opening instruction explicitly invokes `read_project_file`, Harness
offers just that registered tool. It asks for one read per step, then a
direct answer when the evidence is sufficient. The model still has to
identify each next path from the preceding result. The runtime does not
prefetch files, infer authority from file text, merge calls or fabricate
evidence. A hidden tool cannot be called by guessing its name. Failed or
mixed operations or a new steering message end the narrow path; ordinary
read-only discovery remains available on the next step. Manual effort,
nonmatching requests and the full-access catalog do not opt in.

**Two different scores.** A correct answer matches the displayed reply,
not an internal submitted value. A strict pass also requires the exact
successful reads, relative paths and contents, in separate model steps
in dependency order. Each receipt must reach the immediately following
model request exactly once with its original call ID and result. A missing,
duplicated, stale, cancelled or unforwarded receipt cannot pass. An extra
search, listing or other unrequested tool fails the chain even if the
answer is right. The existing final submission is not an extra read.
The same checks apply to both arms. `toolSteps`, `forwarded` and the
per-step `serialRead` flag distinguish discovery, delivery and treatment
without exporting paths, file contents or provider messages.

**Why test this separately?** In the preceding count study the two file
arms sent the same requests in loopback. Across the 80 live file turns,
six correct answers had extra tools, including one with dependent reads
in a single model step. Three other answers were wrong despite complete
reads. File tools accounted for just 124 ms of 463,042 ms of total wall
time. The largest outlier spent 40.696 s of 41.349 s waiting for model
progress. Shortening file I/O would not address that delay. Removing
unneeded schemas and avoiding unrelated tool calls can reduce repeated
input; they cannot guarantee a faster provider.

The fresh English and Chinese panel has 32 turns: ten file turns with the
previous depth mix, fourteen additional file turns and eight text controls.
Four file turns are follow-ups. Each round tests 62 required reads per
arm. Two file prompts without an explicit tool command and all eight text
controls were unchanged in loopback. Each arm goes first twice per task
over four rounds. Keep all 256 attempts; never replace a weak result.
Report the nearest-rank P90 of complete turn wall times, including routing
and tools. Count provider input plus output on matched pairs only; missing
usage is not zero. `minimumChecksPassed` is a necessary screen, never a
switch to install the policy.

**Four rounds on `morph-dsv41flash-1214` (dev `ad1aa167ff`): keep hybrid
Auto.** Offline calibration on the old file turns reduced the estimated
input across the 30 answer requests from 47,106 to 28,578 tokens.
This is a local estimate, not part of provider usage. Nine turns qualified.
No calibration request was billed.

Across 256 fresh attempts, displayed answers correct rose from 105/128
to 115/128 and strict passes from 101/128 to 115/128. P90 fell from
5.832 s to 5.034 s. The last text control of round three ended after
one assessment with no answer or comparable token usage. Count it as
a failure. After checking the saved prefix we continued with round four
without rerunning the failed turn. On 127 complete pairs P90 fell from
5.755 s to 5.034 s (12.53%) and tokens from 461,437 to 278,825 (39.57%).

All **96 file pairs** had complete usage. Both arms performed all 248
required reads and forwarded all 248 results. Six extra searches in four
baseline turns, all on one repeated task, account for the evidence gap.
Complete chains rose from 92 to 96; displayed answers correct from 74
to 83; strict passes from 70 to 83. In the 40 pairs at the previous depth
mix, strict passes rose from 31 to 37. These are different questions from
the previous study. The 56 additional pairs improved from 39 to 46.

On files, requests fell from 357 to 352 and tokens from 446,681 to 263,902
(40.92%). Most of the saving was input, not fewer reads. P90 fell from
5.670 s to 5.002 s (11.78%) and P95 from 6.231 s to 5.451 s, but the
**slowest file turn got slower**, from 30.262 s to 33.912 s. Of the latter,
32.991 s accumulated before the first progress events across model calls.
Unchanged text controls also varied: matched P90 rose 6.68%.

The experiment lost four file answers that ordinary Auto got right, even
though all four had complete evidence. A complete read chain is not proof
that the model interpreted it correctly. The missing measurement and
per-pair losses both rule out default use.

### Checking answers after project reads

`--read-review-study` is **opt-in and billable**. Both arms start with
the previous experimental serial reader, **not** the default hybrid Auto
catalog. This isolates the cost and effect of the new checks and idle
handling together. No user profile, GUI default or manual level changes.

```sh
python3 -B tools/neverd-harness/tests/ChatEffort.py build-release/bin/neverd-harness \
  --live morph --study --read-review-study --paired-rounds 4 \
  --samples read-review.jsonl
```

Run under the same conditions as the serial study above, with a new
samples file. Preflight replays the **previous 24 file turns** against
a loopback server. Only the guidance after a successful read can change:
the reader schema, user input, history, returned data, effort and output
cap must match. Replaying a scripted correct reply tests the client,
not the model. The new evaluation has 32 turns per round per arm:
24 file turns including four follow-ups, and eight text controls.
Two file turns do not explicitly name the reader. They and the text
controls test the unchanged path. The runner alternates order within
each round, reverses it on the next and charges every model step,
including any Auto assessment. Four rounds mean **256 user turns**,
not 256 HTTP requests.

**What the check enforces.** Only the experimental arm adds
`readReview: true` to the existing scoped `serialRead` policy on
Responses. While active, the loop buffers model text. In the existing
answer request the model supplies one supporting excerpt per successful
read this turn, in order, the answer and its recheck. The runtime matches
the excerpts against the actual returned texts, rejects a wrong count,
malformed packet or disagreement and checks a claimed literal against
the source, not just a clipped quotation. Only the answer or a localized
failure notice goes to the user and into the next conversation turn.
The ordinary local response audit still contains the provider envelope;
the exported comparison rows contain no excerpts or reply text.

`matched` does **not** certify that the selected source is relevant,
that the model actually computed independently or that its conclusion
is true. A model can quote the right file and make the same mistake
twice. A planted example must pass consistency but fail correctness.
The visible answer still needs to match the independent answer key.
Strict credit additionally requires the original receipt, order,
forwarding and no-extra-tool checks above, and a successful consistency
check when active. No credit for a rejected or abandoned check.

**When the model is quiet.** On the previous 88 eligible experimental
turns, P95 of the **sum** of waits for first progress was 4.164 s.
This is not a request-level percentile or a measurement of server queue
time. Round it up to five seconds as a conservative soft notice for
one idle interval. If that much time passes without model progress,
Harness reports waiting, keeps the request alive and shortens only
the extra guidance for subsequent reads that turn. Actual stream progress
clears the notice and restarts the interval; keep-alives do not. Hard
deadlines, cancellation, effort, evidence, local checks and normal
transport error handling are unchanged. The notice never starts a
second request or replays a tool. It cannot shorten a delay that
already happened, and a stall on the last request has no next step
to optimize. The study records per-request `readWaits` (milliseconds to
first progress or completion, total milliseconds, notice fired), the
check verdict and whether subsequent steps used `compactRead`.


**Four-round result: do not enable by default.** The live run started
on dev `cf021bb922` with `morph-dsv41flash-1214`. Of 128 attempts per
arm, visible answers correct fell from 119 to 73 and strict passes
from 117 to 70. P90 rose from 6.059 to 6.454 seconds. One baseline
text control ended after the assessment with no answer. Keep that
failure and resume at the next task, not a repeat. For 127 complete
pairs the token total rose from 289,213 to 318,729 (+10.21%).
All 96 file pairs had complete usage: strict passes fell from 86 to
38, P90 rose from 6.061 to 6.582 seconds (+8.60%) and tokens rose from
276,039 to 304,922 (+10.46%).

Among 88 eligible turns, 40 failed the packet format, seven disagreed,
three had unsupported excerpts, one failed the literal check and one
returned an unexpected response. Of the 36 matched checks, **three
answers were wrong** and one more lacked a strict chain. Of 48 lost
visible answers, 36 failed the format check. The old four losses
concerned mapping, follow-ups and medians. On new examples of those
kinds, correct answers changed from 4 to 2 of 4, 16 to 6 of 16 and
4 to 3 of 8 respectively. These are not reruns of the old questions.

Only one real request triggered the notice. It took 32.322 seconds
to first progress. The next three steps used shorter guidance; the
reply failed the format check. A single occurrence cannot establish
a latency benefit. Even excluding that pair for diagnosis only, P90
on the other 87 eligible pairs rose from 5.383 to 6.235 seconds. Across
the 88 eligible pairs, output tokens rose from 18,950 to 31,606 while
the number of requests fell from 304 to 302. The extra work was not
an extra verification round trip. These results do not isolate the
two changes from one another and do not support deployment.


### Local checks without changing the answer format

`--local-read-study` is an **opt-in, billable** comparison against
the previous serial reader, not the structured experiment above or the
default Auto catalog. Neither arm asks for a verification packet. Run
under the same conditions as the serial study and use a new sample file:

```sh
python3 -B tools/neverd-harness/tests/ChatEffort.py build-release/bin/neverd-harness \
  --live morph --study --local-read-study --paired-rounds 4 \
  --samples local-read.jsonl
```

Only the candidate adds `localRead: true` to the scoped `serialRead`
policy. It applies to ordinary read-only Responses chats in Auto, not
manual levels or the `readReview` experiment. It does not enable that
experiment's waiting policy. For the same prior history and tool results,
instructions, inputs, tool catalog, effort and output budget stay unchanged
until a **provable contradiction**. There is no separate grading model.

* Harness must understand the **entire request**, including the first
  path, whether to follow references and which single value to return.
  It recognizes a limited set of English and Chinese requests for the
  sum, count, minimum, maximum or median of **all** integers, or a named
  top-level JSON value. It does not infer a rule from the data.
* The check uses only successful `read_project_file` receipts this turn,
  one at a time, with distinct call IDs and paths. A reference must be
  the last line and match the next read. The check never opens a file.
  Integer inputs must be canonical signed 32-bit values, one per line
  or in a final JSON array. Sums use checked 64-bit arithmetic. A
  fractional median, duplicate JSON key, missed link, filter, mixed
  tool batch, compaction or steering invalidates the proof.
* Only when a complete local value is available does Harness buffer
  the potential final text. A match or an incomparable reply is
  released unchanged. A conflicting canonical integer, or a different
  identifier actually present in the same JSON object, allows **one**
  tool-free recheck at the same effort. The model sees the same input,
  not the rejected draft or a supplied solution. A second disagreement
  or an unverifiable correction is not delivered as an answer. The
  runtime never substitutes its own value. Both requests count.
* The study logs `localVerdict`, `recheckVerdict` and `recheckTokens`
  when applicable. No check and `unknown` are not proof of correctness.
  The independent visible-answer key, strict receipt order, full result
  forwarding, call IDs and no-extra-tool rules above still apply. A
  required recheck must also match. Raw replies and file contents are
  not exported in the comparison rows.

Preflight uses planted errors and a loopback replay of the previous
24 file turns. None of those open-ended requests admitted a proof;
all 86 requests per arm were identical. The **new** 32-turn panel has
13 deliberately checkable file questions, 11 other file turns (including
four follow-ups) and eight text controls. Four balanced rounds give
256 user turns, not 256 requests. This measures an enriched mix, not
the prevalence of checkable queries in ordinary traffic. The gate
requires complete usage, a real recheck with no failed rechecks, no
lost visible or strict pass, complete file chains, more strict file
passes and lower P90 and tokens both overall and on files. It never
changes a default automatically.

**Four-round decision: keep off.** The run on dev `71117da9f8` used
`morph-dsv41flash-1214` (Responses). Across 256 fresh attempts the
serial arm made 408 model requests and the candidate 410. Compare
each metric on the same population:

| Population (per arm) | Visible correct | Strict passes | P90, seconds | Input + output tokens |
| --- | ---: | ---: | ---: | ---: |
| All 128 attempts | 114 → 118 | 112 → 115 | 6.756 → 6.720 | not comparable |
| 127 metered pairs | 114 → 117 | 112 → 114 | 6.483 → 6.720 | 293,348 → 294,729 |
| 96 file pairs | 83 → 86 | 81 → 83 | 6.756 → 6.720 | 277,156 → 278,390 |
| 52 checkable file pairs | 46 → 51 | 46 → 51 | 6.201 → 6.771 | 142,746 → 142,651 |
| 44 other file pairs | 37 → 35 | 35 → 32 | 7.009 → 6.336 | 134,410 → 135,739 |

The last baseline text turn of round three stopped after its assessment.
Count the failure, not zero tokens. Resume only at round four after
checking the saved 192 attempts. The slight P90 drop across all attempts
reverses on the metered pairs (+3.66%); tokens rose 0.47%.

**No live answer was corrected.** Of 52 local comparisons, 51 matched
and one was incomparable and passed through unchanged. None triggered
a paid recheck. The 52 pairs had the same input counts, effort levels
and tool sequences. The five additional correct answers in that group
cannot be attributed to a repair. In a separate loopback fault test,
13 conflicting drafts followed by the right value were corrected;
13 repeated contradictions were withheld. All four subsequent
follow-ups had identical request bodies to a clean run. Scripted tests
establish behavior, not the model’s ability to recover.

Seven previously correct replies and seven previously strict passes
were lost, all outside local coverage. On the original file-depth mix
strict passes fell from 37/40 to 35/40. All 88 explicit-reader chains
per arm were intact. Including the two file controls per round,
chains fell from 93/96 to 92/96; extra tool calls rose from three to
six. On files, P90 of the summed waits for model progress rose from
4.521 to 4.724 seconds; P90 tool time was 3 ms in both arms. For
checkable files, P90 to first text rose from 6.192 to 6.762 seconds.
Buffering may delay display, and the run does not isolate its cost from
provider variability. There is no demonstrated latency or quality gain.

### Checking follow-ups, filters, order and lookups

`--relational-read-study` is an **opt-in, billable** extension of the
[local comparison](#local-checks-without-changing-the-answer-format).
The control is still the **serial reader alone**. Only the candidate
adds both `localRead: true` and `relationalRead: true` to the scoped
policy. This does not change the earlier studies, defaults, GUI settings
or manual effort levels. Use a fresh sample file:

```sh
python3 -B tools/neverd-harness/tests/ChatEffort.py build-release/bin/neverd-harness \
  --live morph --study --relational-read-study --paired-rounds 4 \
  --samples relational-read.jsonl
```

The first answer is still ordinary model text. Harness recognizes a
limited set of complete English and Chinese requests, not isolated
keywords. Examples of what it can check after an explicit read:

| Request after reading | Evidence required |
| --- | --- |
| Multiply the previous answer by a factor and add or subtract a file value | The immediately preceding delivered answer must agree with the last assistant message. Use only canonical integers, not a number extracted from prose. A reference to the previous answer does **not** prove that answer was correct. |
| Sum the integers above a cutoff, or find the largest not divisible by a given number | Validate every integer before filtering. Require a positive divisor, a nonempty selection and an exact integral result. |
| Sum one column for a named flag, optionally adjusting once by a named amount | Match column names and cell values exactly. An unnamed marker column requires exactly two columns. A referenced adjustment must be bound once in the chain. |
| Select a rank or return a column in numeric order | Require unique identifiers and an unambiguous numeric order. Compare a list only if it contains every identifier exactly once. A duration ranking requires explicit time units; an excluded entry must be present. |
| Look up a value by a literal key or by the previous answer | Require the specified source and destination columns, and exactly one matching row. Another identifier in the output column can contradict it; arbitrary prose cannot. |

Table checks reuse the CSV reader for declared outputs. This is a
constraint on **input data**, not an output schema imposed on the model.
Intermediate reads may contain a bare link or a named operand followed
by the link. Headers must be unique and all rows must have the same
width. Mixed tools, mismatched links, ties, missing operands and unclear
instructions do not authorize a paid review. Only a proven conflict
allows one tool-free recomputation from the same inputs. Neither the
draft nor a proposed solution is sent. The scoring rules and the
no-regression gate from the local study remain in force.

**Offline calibration.** All seven previously lost visible answers had
intact file chains. The old receipts contained answer digests, not
recoverable drafts. On the 24 previous file inputs, 17 could be checked,
including six of the seven losses. Replaying correct answers produced
the same 86 requests per arm. Injecting wrong answers on those six
inputs triggered one review each; a correct response was accepted and
a repeated contradiction withheld. The remaining loss was an implicit
read requiring interpretation of prose. Harness did not expand tool
scope or guess a mapping to cover it. These are not six live rescues.

The new panel contains 24 file turns and eight text controls per arm
per round. Sixteen file turns target the added checks, two retain the
previous checks and six are outside their coverage. Four rounds mean
256 attempted user turns. As in the previous trial, this is an enriched
panel, not an estimate of coverage in ordinary chats.

**Four-round decision: keep off.** On dev `013c2521a0`, the same Release
binary used `morph-dsv41flash-1214` (Responses) for both arms. There
were 407 versus 410 model requests. The baseline text control at attempt
184 stopped after assessment with no answer. Keep the failure, verify
the saved prefix and continue at attempt 185, with no resampling.
Exclude that pair only for matched comparisons; unknown usage is not zero.

| Population (per arm) | Visible correct | Strict passes | P90, seconds | Input + output tokens |
| --- | ---: | ---: | ---: | ---: |
| All 128 attempts | 102 → 110 | 102 → 106 | 5.898 → 5.963 | not comparable |
| 127 metered pairs | 102 → 109 | 102 → 105 | 5.847 → 5.963 | 291,369 → 296,718 |
| 96 file pairs | 71 → 78 | 71 → 74 | 5.923 → 5.724 | 272,314 → 276,919 |
| 64 targeting new checks | 39 → 46 | 39 → 46 | 5.695 → 5.537 | 151,961 → 152,085 |

The 64 pairs targeting new checks include 16 follow-ups (14 → 14
strict), 24 filters (13 → 18), 16 order or rank queries (10 → 13)
and eight direct lookups (2 → 1). These are small, repeated samples.
All four follow-ups without a local verdict followed a wrong visible
answer. Of 72 opportunities including the older checks, 54 matched
locally and 14 replies were incomparable. **No live contradiction
triggered a recheck.** Two local order matches still failed the visible
answer key: comparing the sequence ignores whitespace around elements;
the independent scoring rule does not waive formatting differences.
No credit was restored. On separate loopback injections all 18 inputs
accepted a correct recheck and withheld a repeated contradiction.

All 248 required reads per arm were forwarded. All 88 explicit serial
chains per arm passed the evidence check. Four other file answers in
the candidate arm lost strict credit for extra operations. Including
five lost visible answers, nine baseline strict passes were lost.
File P90 fell 3.36%, but P90 on the 127 metered pairs rose 1.98% and
tokens rose 1.84%. The score difference cannot be attributed to a
repair. Neither the per-pair outcomes nor the costs support deployment.

### Checking conclusions in ordinary replies

`--conclusion-read-study` is **off by default and billable**. It compares
the serial reader alone with the [relational checks](#checking-follow-ups-filters-order-and-lookups)
plus `readConclusion: true` in the candidate's study policy. It does not
ask the model to emit a second answer, a proof packet or a specific
response format. Use a new output file:

```sh
python3 -B tools/neverd-harness/tests/ChatEffort.py build-release/bin/neverd-harness \
  --live morph --study --conclusion-read-study --paired-rounds 4 \
  --samples conclusion-read.jsonl
```

Harness first requires the same complete file evidence. It compares a
whole, short assertion in English or Chinese, not the last number in a
paragraph. Inline emphasis, a final-answer label or spacing in a complete
permutation can change presentation without changing the fact. A preceding
arithmetic line must state the same result; its presence does not prove
the calculation. For a follow-up, only a single value from the previous
public answer can supply the requested input.

For example, if the requested row maps `J` to `blue` in the `shade`
column:

| Reply | Action |
| --- | --- |
| The final answer is **blue**. | Keep the reply. Do not convert it to the bare identifier for scoring. |
| The shade for J is red. | If `red` is another value in that column, request one tool-free recheck without supplying the draft or expected answer. |
| K → red, or a statement giving two possible results | Keep the reply as indeterminate. Do not infer a conflict about J. |

An unrecognized label, incomplete ranking or ambiguous numeric separator
cannot authorize a recheck. A recheck must pass the original comparison;
otherwise Harness withholds the unverified correction. The study records
`localForm` and `localVerdict`, not the text of the draft. A local match
never upgrades visible correctness or strict evidence credit.

**Calibration and evaluation.** The previous panel had 14 incomparable
answers with intact evidence: seven direct lookups, six filters and one
ranking. Direct lookups scored 1/8 in the candidate arm. Only digests
remained, so the offline replay used scripted variants of those inputs;
it neither diagnosed the lost wording nor rescored any answer. The new
panel has 24 file turns (including eight direct lookups) and eight text
controls per arm in each of four paired rounds. Repeating those 32 turns
gives 256 attempts, not 256 distinct tasks. The
[run report and deployment decision](https://github.com/NeverSight/NeverD/pull/3125)
compare visible and strict scores, nearest-rank P90 and matched provider
tokens, including assessments and rechecks. The study does not change
GUI, manual effort or ordinary Auto settings.

### Linking evidence across sentences

`--discourse-read-study` is a **billable, opt-in** comparison against the
**serial reader alone**. Only the experimental arm adds `localRead`,
`relationalRead`, `readConclusion` and `readDiscourse` to the scoped
Responses policy. It uses the existing prompt, tools, effort ladder and
read receipts. It does not request a schema, an explanation or an extra
model pass to interpret a draft. Use a fresh file:

```sh
python3 -B tools/neverd-harness/tests/ChatEffort.py build-release/bin/neverd-harness \
  --live morph --study --discourse-read-study --paired-rounds 4 \
  --samples discourse-read.jsonl
```

The [single-claim comparison](#checking-conclusions-in-ordinary-replies)
supplies the grammar and the original value checks. The new pass assigns
each complete clause a role. It looks for **one consistent claim about the
requested projection**, not an answer keyword, a convenient last number
or the candidate that agrees with the file. This is a bounded proof over
English and Chinese statements, not an interpretation of arbitrary prose.

Suppose the user asks for the city of reference `Y4`, and the verified
rows are `Y4 → Faro` and `Z8 → Lima`.

| Ordinary reply | Interpretation |
| --- | --- |
| Y4 → Faro. Z8 → Lima. | The second fact is verified context. The answer is about Y4, even though it appears first. |
| The ref is Y4. Its city is Lima. | The adjacent field belongs to the named row. The claim contradicts it. Allow **one** tool-free recheck. |
| Z8 → Lima. Answer: Lima. | No claim can be bound unambiguously to Y4. Keep the original reply. |
| Y4 → Faro. Y4 → Lima. | Competing claims. Do not pick either one, even though one matches the file. |

A key and a value in overlapping domains need unambiguous roles.
Explicit field assignments may appear in either order; an arrow is not
reversed. A duplicate key cannot support a side fact. A rank explanation
may cite verified item scores. A reduction may cite its complete input
multiset, including repeated values. Neither constitutes the answer by
itself. Unsupported clauses, unresolved references and even two distinct
wrong answers cause abstention. A recheck gets the same input and effort,
without the rejected draft or expected answer. It must still pass the
original strict comparison. No further repair is attempted.

The trial records clause counts and categories, not the draft. Matching
a normalized value never upgrades either score. The visible answer must
match the original digest rule. A strict pass also requires exact paths,
successful ordered results, unique calls, full forwarding at the next
step, no extra operations and a successful recheck if triggered.

**Offline calibration.** On the earlier 84 opportunities, 17 replies had
intact evidence but were incomparable: eight lookups, six filters and
three rankings. Of six paired lookup regressions, five were ambiguous
and one matched locally but missed the visible key. The old receipts
do not contain the original wording. On those 17 inputs we injected
linked statements, incompatible claims, a wrong claim followed by a
valid correction, and a repeated error. The previous comparator
abstained on the scripted wrong claims. The new one handled all four
conditions as intended. This is not evidence of 17 live rescues.
With correct scripted replies, all 86 previous file requests and all
94 new-panel requests per arm were identical across policies.

**Four rounds.** On dev `874b06243f`, the same Release executable used
`morph-dsv41flash-1214` for both arms. A round has 24 file turns including
four follow-ups and eight direct lookups, plus eight text controls per
arm. The new prompts, case names and paths are disjoint from earlier
panels. The 32 turns repeat; this is not 128 independent problems
per arm or an estimate of everyday chat performance.

**Decision: keep off.** Four rounds attempted all 256 slots. There are
**255 saved receipts**, not 256 complete measurements. The third-round
serial file control at slot 176 returned after an unpriced assessment,
but the recorder rejected the workspace before saving the row. We did
not recover its wording, guess a score, or bill it again. We checked the
first 175 receipts and continued at slot 177. Three other assessment
receipts lacked complete token usage. A missing amount is never zero.

| Serial → candidate (per arm) | Visible correct | Strict passes | P90 seconds | Input + output tokens |
| --- | ---: | ---: | ---: | ---: |
| 127 pairs with both replies recorded | 111 → 113 | 105 → 109 | 9.263 → 8.257 | incomplete |
| 124 fully metered pairs | 108 → 110 | 102 → 106 | 8.110 → 7.675 | 295,097 → 288,321 |
| 95 file pairs | 79 → 81 | 73 → 77 | 7.503 → 7.043 | 270,191 → 265,082 |
| 84 local proof opportunities | 68 → 70 | 68 → 70 | 6.485 → 6.063 | 201,634 → 202,115 |
| 32 direct lookups | 26 → 26 | 26 → 26 | 6.485 → 6.109 | 80,806 → 81,153 |

For all 128 attempts per arm, the missing observation bounds serial
correctness at 111–112, strict passes at 105–106 and nearest-rank P90
at 9.263–9.712 s. The candidate had 114 correct, 110 strict and 8.257 s.
The full-panel checker rejects a missing row. The table uses independently
audited pairs, not a successful full-panel qualification. The recorder
now retains timing and answer diagnostics on an isolated file turn with
missing assessment usage, without strict credit, a token estimate or
session reuse. This change was tested offline, not applied retroactively.

**No live recheck.** Of 84 opportunities, 70 matched literally and two
matched in presentation only. Neither presentation match earned credit.
All ten multi-clause drafts were indeterminate: eight contained unsupported
clauses and two had overlapping roles. Two single-clause drafts were also
indeterminate. Direct lookups lost four baseline passes and gained four.
Across all groups seven previously correct replies regressed. The old
17 unknowns and the new 12 come from different panels. The live results
do not show that extraction or repair helped: all 84 pairs used the same
step counts, operation categories and effort levels. Token use **rose
0.24%** there despite falling 2.30% on the 124 metered pairs. All 21
proof inputs passed separate post-run scripted fault tests; they are
not extra live attempts.

### Independent reading of file claims

`--semantic-read-study` is a **billable, opt-in experiment**, not a GUI
preference. The baseline is serial reading alone. The experimental arm
adds `readSemantic` to the [local checks across sentences](#linking-evidence-across-sentences).
It uses a separate, stateless request on the same Responses model. It is
an independent reading of the draft, **not** an independent source of
truth or a second provider. No change to ordinary Auto or manual effort.

1. Collect and verify ordered file receipts with the original parser.
   Keep literal matches and existing deterministic decisions on their
   usual path. Do not ask another model to interpret incomplete evidence.
2. For an unresolved multi-clause draft only, look for one locally
   verifiable statement. For a directed lookup, require the exact source
   and destination roles. Explicit assignments to the two fields can
   disambiguate overlapping domains. Do not reverse a bare arrow.
   Competing values, residual numbers or other row identifiers block the
   extra request. An unrelated substring may conservatively block it too.
3. Send **only the question and the draft split into statements** to a
   tool-free reader, not the file payloads, prior messages, local choice
   or expected answer. The draft itself can quote data. The reader must
   identify the endorsed statement and copy its value, including the
   source for a lookup, or abstain. Only this private classification has
   a fixed format. The original answer prompt and delivery format do not
   change.
4. An index alone cannot authorize anything. The index, source and value
   must agree exactly with the local evidence check. A missing receipt,
   unsupported reply, timeout or disagreement cannot authorize a repair.
   Agreement on a correct value preserves the entire draft, **without**
   upgrading either score. Only a confirmed factual contradiction allows
   the existing single tool-free recheck. It gets the original input, not
   the discarded draft or the correct value. No second repair, even on
   another wrong answer.

For example, given a unique row for tag `J8`, “I checked the ledger.
The dye for J8 is Amber.” contains one directed assertion. If the reader
selects the first sentence, changes the value or reverses the direction,
the reply stays untouched. If both checks identify the second sentence
as J8 → Amber and the verified table maps J8 to a different dye in that
domain, a recheck is possible. Two competing claims about J8 do not
qualify, even if one of them matches the table.

**Cost controls.** The reader shares the single classification slot with
effort routing. No new tool step, fallback reader, or change of account.
Skip it if local-only effort is requested, a goal budget is in use, a
cooldown is active, metering is incomplete, the input would not fit, or
the complete question and draft together exceed 2,048 UTF-16 units.
Do not truncate. The shared limits are 128 output tokens and eight
seconds at most. The `read_judge_request` and `read_judge_response`
events record metadata, not the reader's label or request body.
`interpretationTokens` and `interpretationMs` are subsets of the judge
phase, **not** additional costs to add to the totals. Rechecks are counted
in the answer phase.

To run a new paid study, choose a new receipt path:

```sh
python3 -B tools/neverd-harness/tests/ChatEffort.py build-release/bin/neverd-harness \
  --live morph --study --semantic-read-study --paired-rounds 4 \
  --samples semantic-read.jsonl
```

**Offline calibration.** The previous ten multi-clause abstentions had
complete evidence: six mappings, two filters and two orderings. Their
original wording was not retained. Scripted drafts on those inputs
tested matching, competing statements, abstention, wrong sentence,
wrong extraction, corrected and repeated errors. All ten sets passed;
this does not mean ten real answers were repaired. With correct scripted
replies, the old file panel made 86 requests per arm and the new panel
94, identical across arms including content.

**Protocol.** On dev `40cc384110`, both arms used one Release executable
and `morph-dsv41flash-1214`. Each round repeated 32 fresh turns (24 file
turns with four follow-ups and eight direct lookups, plus eight text
controls). First position was balanced and reversed each round. Four
rounds are not 128 independent tasks per arm. Measure visible answers by
the original digest; a strict pass also requires the exact ordered
contents, unique calls, next-step forwarding, no extra operations and
a verified recheck if triggered. A classification is never a grade.
Report nearest-rank P90 and provider input plus output including all
assessments and repairs. Never price missing usage at zero.

**Decision: keep off.** All 256 scheduled turns have complete receipts;
each was attempted once. Per-arm totals, serial reading → experiment:

| Scope | Pairs | Visible correct | Strict passes | P90 seconds | Input + output tokens |
|---|---:|---:|---:|---:|---:|
| All | 128 | 101 → 101 | 97 → 99 | 8.490 → 8.580 | 311,704 → 302,178 |
| Files | 96 | 70 → 71 | 66 → 69 | 7.272 → 7.759 | 279,656 → 270,281 |
| Local proof opportunities | 84 | 60 → 61 | 60 → 61 | 7.031 → 7.135 | 204,152 → 204,432 |
| Direct lookups | 32 | 21 → 22 | 21 → 22 | 7.777 → 6.659 | 81,973 → 81,723 |

**The live trial did not exercise the independent reader.** Of 84 local
checks, 61 matched literally and two were formatting equivalents, with
no extra credit. All 21 multi-clause drafts remained unresolved: 15
unparsed and six with overlapping roles. They comprised ten lookups,
seven filters and four ranking or ordering answers. None passed the
admission checks for a reader request. No real semantic assessment or
answer repair occurred. Both arms still had 24 ordinary routing
assessments each. The earlier ten abstentions and these 21 are on
different inputs and must not be subtracted to estimate a change.

Lookups gained four passes but lost three. Overall eight correct answers
and seven strict passes were lost on individual pairs. Overall P90
increased 1.06% and file P90 increased 6.70%. The 3.06% overall token
drop was outside the treatment: the 88 explicitly serial file turns per
arm used **290 more** tokens, while the other 40 turns used 9,816 fewer.
None of these differences demonstrates a benefit from interpretation.
The reader's effect, metered cost when invoked and reliability with real
drafts remain unmeasured. Do not loosen the evidence checks to increase
coverage.

### Extracting a candidate before local proof

`--candidate-read-study` is a **billable, opt-in comparison against serial
reading alone**, not a new Auto or GUI default. It adds `readCandidate` to
the scoped [independent reader](#independent-reading-of-file-claims) policy.
The earlier experiment still requires a local nomination before the
reader request. This one separates two decisions:

* **Can the reader quote a candidate?** Keep the original answer prompt,
  ordered receipts, fast local comparison and cost limits. Only an
  inconclusive reply with multiple clauses and complete evidence can
  use the shared classification slot. No local candidate is required.
  The same model sees only the question and the split draft in a new
  tool-free request, not the file payloads, history, answer key or
  local verdict. It can decline. Only this private request asks for
  a fixed format: statement number and verbatim value, plus the source
  key for a lookup. It cannot grade, edit, or supply an answer.
* **Can the answer be rechecked?** Local code resolves the index against
  the original statements. The value must be literal and part of a whole
  assertion, not a substring. The requested source and direction must
  be explicit when identifiers overlap. A repeated value cannot establish
  either role. Verify supporting rows, item scores and complete selected
  multisets independently, without joining nonadjacent statements.
  Reject competing claims, unproved context, malformed or unmetered
  extractions. Unknown or matching results preserve the original reply.
  Only an established conflict permits one tool-free recheck using the
  original input and effort, without the rejected draft or the answer key.
  The recheck must still pass the original exact comparison.

For example, if both columns contain hub IDs, a bare `A → B` does not
disambiguate the route. A statement `origin=A, destination=B` names both
roles. An identical bare echo of B elsewhere in the draft need not obscure
that statement; a different destination blocks a repair. Selecting the
echo instead of the binding is insufficient.

The reader shares one request with effort routing (not one each).
The full question and draft must fit within 2,048 UTF-16 units together.
No truncation or second reader; at most 128 output tokens and eight
seconds. `initialForm` records why the first comparison abstained.
`extraction` distinguishes a declined, malformed, invalid, wrong-source,
unanchored, unproved or verified selection. No private quotation is
published. Reader usage belongs to the judge phase; rechecks to the
answer phase. Both are included once in total cost.

Use a fresh receipt path and a configured profile:

```sh
python3 -B tools/neverd-harness/tests/ChatEffort.py build-release/bin/neverd-harness \
  --live morph --study --candidate-read-study --paired-rounds 4 \
  --samples candidate-read.jsonl
```

**Offline calibration.** The preceding 21 abstentions spanned seven
inputs: ten lookup turns, seven filters and four rankings. Six had
overlapping roles. The old receipts retained digests, not wording.
All 21 sets of scripted variants passed on these inputs, including
incorrect selections, competing claims and repeated errors. These
are not 21 recovered answers. With correct scripted replies the two
policies produced identical requests: 86 per arm on the previous
file panel, 94 per arm on the new panel.

**Protocol.** Release on dev `2771d377ff`, Responses
`morph-dsv41flash-1214`. The new 32 turns have distinct prompts,
case names and paths from the earlier panels. Each arm has 24 file
turns including four follow-ups and eight direct lookups (five with
overlapping domains), plus eight text controls. The same turns repeat
in four paired rounds, reversing first position. Score visible answers
by exact digest; strict passes also require unique ordered reads, exact
contents, forwarding at the next step, no extra operations and an exact
recheck if triggered. Neither a quote nor a local match earns credit.
Use nearest-rank end-to-end P90 and provider input plus output tokens.
Missing usage is never zero.

**Decision: keep off.** One attempt per slot, 256 in total. The final
follow-up in slot 200 returned a correct visible answer but incomplete
usage. The independent pre-score log preserved its digest and time,
not a verifiable tool trace or a price. It gets no strict credit. After
checking the prefix, the trial resumed at slot 201 in a new workspace
with the frozen executable and scripts, not by resending the follow-up.
Both sides of that pair are excluded from the matched comparison.
The recorder now keeps unpriced final read turns for diagnostics
and refuses to carry incomplete usage into another turn. Tested on
loopback, not applied retroactively.

| Serial → candidate | Pairs | Visible correct | Strict passes | P90 seconds | Input + output tokens |
|---|---:|---:|---:|---:|---:|
| All attempts | 128 | 102 → 102 | 102 → 99 | 10.329 → 9.843 | incomplete |
| Fully metered | 127 | 101 → 101 | 101 → 99 | 10.329 → 9.843 | 305,362 → 304,275 |
| Files | 95 | 69 → 70 | 69 → 68 | 9.035 → 8.827 | 270,122 → 270,863 |
| Local proof opportunities | 83 | 58 → 59 | 58 → 59 | 9.142 → 8.756 | 203,770 → 208,345 |
| Direct lookups | 32 | 17 → 15 | 17 → 15 | 9.800 → 9.412 | 83,371 → 86,875 |
| Overlapping domains | 20 | 10 → 10 | 10 → 10 | 8.291 → 9.412 | 49,713 → 51,565 |

**Extraction did not justify any repair.** Among 83 metered local
checks, 21 were inconclusive: eight single-clause replies and 13
multi-clause replies. All 13 multi-clause replies reached the reader.
All 11 lookup selections failed the private format check, including
four cases with overlapping roles. The filter and ranking selections
could not be proved locally. No raw selections were retained, so the
exact formatting error is unknown. One independent *local* literal
conflict led to a verified correction, not a reader success.

The 13 extractions consumed 3,926 tokens and 11.194 seconds in total.
The single recheck used 719 tokens and 1.977 seconds. On matched pairs
P90 fell 4.71% and tokens fell 0.36%, but three of four round P90s
rose. The 87 metered serial file pairs used **4,478 more tokens**;
the other 40 pairs saved 5,565. Nine previously correct replies and
11 strict passes regressed on individual pairs. Lookups gained five
but lost seven. No default change or claim of a speedup.

### Locating answers by fragment ID

`--locator-read-study` is an opt-in, **billable** comparison against the
same serial reader without verification. It adds `readLocator` to the
[quotation experiment](#extracting-a-candidate-before-local-proof).
It changes neither regular Auto nor the GUI, manual effort, the main
answer format or earlier experiments.

* **Locate, don't transcribe.** A complete ordered read chain and an
  unresolved multi-clause answer are prerequisites. Number the original
  clauses starting at 1. The same authorized model gets just the question,
  the numbered fragments and, for a lookup, the two field names from the
  query. The draft itself may quote file contents. No files, tools, prior
  conversation, answer key or local nomination are added. This private
  request shares the effort classifier's single slot, the 2,048 UTF-16
  unit question-plus-draft limit, 128 output tokens and eight seconds.
* **Resolve addresses locally.** The reader replies with one integer for
  a complete conclusion, a pair `[sourceID,targetID]` for a lookup, or
  `?`. It never supplies the key, value or correctness decision. The
  endpoints refer to whole statements, not character offsets. For
  `I checked. destination=B, origin=A.`, both roles are in fragment 2:
  `[2,2]`. For `I checked. origin=A. Its destination is B.`, use `[2,3]`.
  The source must be the explicit topic immediately before its property
  or part of the same claim. No reverse or nonadjacent joins. An echo
  cannot bind a role; where identifiers overlap, require both field roles.
* **Prove before rechecking.** Parse the selected statement(s) locally,
  require the whole literal in the target and apply the original evidence
  checks to the entire draft. Selecting one statement cannot suppress
  a competing assertion, invalid row, score or incomplete multiset. A
  malformed address, unsupported claim, abstention, incomplete reader
  receipt or match leaves the original answer alone. Only a proven
  conflict permits one tool-free recheck with the original effort and
  input, without the rejected answer or a hint. The exact answer and
  full read chain still count separately. Neither agreement nor an
  extracted value earns credit.

`extraction` distinguishes invalid receipts, declines, malformed replies,
out-of-range indices, unbound roles or values, insufficient proof and
verified claims. These are categories, not stored quotations. Both the
locator and any recheck count toward elapsed time and provider usage.

With a configured Morph Responses profile and a **new** receipt path:

```sh
python3 -B tools/neverd-harness/tests/ChatEffort.py build-release/bin/neverd-harness \
  --live morph --study --locator-read-study --paired-rounds 4 \
  --samples locator-read.jsonl
```

**Offline calibration.** The preceding 11 malformed lookup selections
came from five inputs; four began with overlapping roles. The old
records did not contain either reply. Scripted probes on those inputs
covered same-fragment and adjacent bindings, reversed and stale IDs,
competing values, successful correction and repeated error. This is not
a replay of the lost wording. With correct scripted replies the two
arms and unmodified serial reader sent identical requests: 86 per arm
on the old file panel and 94 on the new full panel.

**Four rounds: leave off.** The Release run used `morph-dsv41flash-1214`
on Responses and a single frozen executable for both arms. Each arm
repeated the same 32 fresh turns four times in balanced order (24 file
turns including four follow-ups and eight direct lookups, plus eight text
controls). These are 128 paired observations, not 128 different questions.
The run started on dev `725cd1a238` with the change at `1c0b06de4e`.
The later dev continuation split was integrated and checked offline,
not by repeating paid turns.

| Serial → locator | Pairs | Visible correct | Strict passes | P90 seconds | Input + output tokens |
| --- | ---: | ---: | ---: | ---: | ---: |
| All attempts | 128 | 95 → 97 | 89 → 91 | 7.976 → 7.746 | not comparable |
| Comparable pairs | 125 | 94 → 97 | 88 → 91 | 7.487 → 7.682 | 320,671 → 325,408 |
| Comparable files | 95 | 65 → 67 | 59 → 61 | 5.958 → 6.448 | 278,335 → 285,094 |
| Direct lookups | 32 | 16 → 18 | 16 → 18 | 5.054 → 5.444 | 83,074 → 86,668 |
| Overlapping domains | 20 | 5 → 8 | 5 → 8 | 4.550 → 5.835 | 50,026 → 53,082 |

Every slot ran once. One baseline file turn lacked a complete receipt.
Three text controls used recovery instead of the required single answer
request. All four retain their observed time and visible score, without
strict credit or a substituted price. They affect three pairs, excluded
on **both** sides for like-for-like comparison. P90 fell 2.88% over
all attempts but rose 2.60% over the comparable pairs. Comparable token
use rose 1.48%. File P90 rose in every round.

All 14 lookup replies to the locator were syntactically readable. One
index was out of range; 13 failed to bind the directed claim locally.
Across all 21 locator calls, 18 could not be bound, two failed the
whole-draft proof and one was out of range. No live recheck occurred.
The locator used 5,735 tokens and 11.203 seconds in total, already
included in the measurements. There were nine lost visible successes
and ten lost strict passes in comparable pairs. There is no evidence
that locating claims caused the small net accuracy gain. The older
11 malformed selections came from a different panel.

### Selecting locally verified candidate IDs

`--choice-read-study` is a **billable, opt-in** comparison with serial
reads alone. It adds `readChoice` to the [fragment locator](#locating-answers-by-fragment-id)
policy, not to normal Auto, manual effort or the GUI. The main model
still answers normally. Neither this trial nor its scorer requires a
structured public answer.

1. **Enumerate before spending a request.** Only an unresolved multi-clause
   answer after a verified ordered read chain reaches this step. For each
   fragment, try the entire statement; for lookups also try the immediately
   preceding explicit topic and its property. That is at most twice the
   number of fragments minus one, not all pairs of words or file rows.
   Named assignments can appear in either order. A reversed edge, an
   isolated echo or an untyped edge between overlapping domains cannot
   supply missing roles. The parser checks the complete query field name
   even if it starts with a grammatical prefix.
2. **Prove the whole draft locally.** Reuse the locator's exact value,
   domain and direction checks and the whole-answer witness. A supporting
   row or score must be true, a listed selection must preserve multiplicity,
   and no competing assertion may be hidden. The witness still requires
   one unambiguous claim. If no address qualifies, keep the original reply
   without reserving a reader request. The audit records only a count and
   a reason: `unbound`, `competing`, `unproved` or `ready`.
3. **Ask only about endorsement.** The private reader receives the question,
   the entire numbered draft, lookup field names when applicable and
   references such as `["C1",2,3]` (source in fragment 2, target in 3) or
   `["C1",2]` (a single conclusion). It sees no file rows beyond what the
   question or draft quotes, tools, prior conversation, answer key or
   local verdict. Return a listed ID such as `C1`, or `?` for a rejected
   idea, example or uncertainty. A singleton is not automatic consent.
   An unlisted ID, raw fragment indices, a proposed value, a tool call
   or an incomplete receipt cannot confirm a claim.
4. **Recheck only a proven conflict.** The private call shares the single
   effort-judge slot, with a combined question and draft limit of 2,048
   UTF-16 units, 128 output tokens and eight seconds. Only a conflict
   established locally permits one tool-free answer retry at the original
   effort, without the draft or a hint. A match does not rewrite the reply
   or award points. Visible correctness still requires the exact answer;
   strict passes also require complete usage, the entire ordered tool
   chain with immediate forwarding and any correction verified.

With a configured Morph Responses profile and a fresh output path:

```sh
python3 -B tools/neverd-harness/tests/ChatEffort.py build-release/bin/neverd-harness \
  --live morph --study --choice-read-study --paired-rounds 4 \
  --samples choice-read.jsonl
```

**Offline calibration.** The preceding run logged 13 unbound lookup
selections on six inputs (eight initial role collisions and five unparsed
answers). Neither the original draft nor the private reply was stored.
Scripted variants on those inputs tested binding, abstention, contradictory
echoes, unsupported roles, bad IDs and successful or failed correction.
They do not establish that any of the 13 original answers was fixed.
For correct scripted answers the old serial build and both arms sent
identical requests: 86 per arm on the previous 24 file turns, 94 per
arm on the new full panel. No paid calibration or answer-key tuning.

**Four rounds: keep disabled.** The paid run used dev `a28f235f67` plus
the implementation at `56bec65bb6`, a single frozen Release executable
and `morph-dsv41flash-1214` on Responses. Both arms repeated the same
32 new turns four times in balanced order. Each round included 24 file
turns (four follow-ups, eight direct lookups, 62 required reads) and eight
text controls. The 256 attempts yielded 128 fully metered pairs, not 128
distinct questions. No dropped pairs or replacement runs. P90 uses the
nearest rank of end-to-end times. Tokens include input and output across
all requests. Arrows run from serial reads to the candidate-ID trial.

| Scope | Pairs | Visible correct | Strict passes | P90 (s) | Tokens |
| --- | ---: | ---: | ---: | ---: | ---: |
| All | 128 | 103 → 102 | 98 → 95 | 9.041 → 9.676 | 324,143 → 328,888 |
| File turns | 96 | 73 → 70 | 68 → 63 | 6.757 → 7.291 | 283,543 → 287,427 |
| Explicit serial reads | 88 | 66 → 62 | 66 → 62 | 6.662 → 6.496 | 220,757 → 221,402 |
| Direct lookups | 32 | 18 → 15 | 18 → 15 | 5.657 → 6.855 | 84,256 → 85,666 |
| Overlapping lookup domains | 20 | 14 → 11 | 14 → 11 | 5.260 → 6.496 | 50,215 → 51,464 |
| Round 1 | 32 | 29 → 25 | 27 → 23 | 9.009 → 9.365 | 82,283 → 82,000 |
| Round 2 | 32 | 24 → 27 | 22 → 25 | 8.163 → 7.200 | 81,326 → 84,693 |
| Round 3 | 32 | 25 → 26 | 24 → 24 | 6.908 → 8.883 | 81,891 → 83,239 |
| Round 4 | 32 | 25 → 24 | 25 → 23 | 9.643 → 10.197 | 78,643 → 78,956 |

**What the gate did.** Of 84 local checks, 64 matched and 20 remained
unknown. Two single-clause answers could not establish direction. All
18 multi-clause menus were empty: 15 lookups had no binding (six role
collisions and nine unparsed drafts), and three filtered computations
lacked whole-answer proof. Zero private selections and zero rechecks:
the paid run exercised skipping, **not** successful endorsement or
correction. Four locally consistent replies in ordering tasks still
missed the exact presentation required by the scorer.

**Why this is not an improvement.** Ten previously correct pairs regressed
and nine improved; strict passes lost eleven and gained eight. Direct
lookups lost seven and gained four. Both arms forwarded all 248 expected
reads and made 304 requests on explicit serial turns. Extra tool use on
file controls outside that path cost five versus seven strict passes.
Those controls and the text controls account for 4,100 of the 4,745 extra
tokens and both extra requests (401 → 403 overall). No selection or
repair call explains the changes in answers, P90 (+7.02%) or tokens
(+1.46%). Do not infer a causal benefit or penalty from this panel.

### Building a directed evidence graph during reads

`--graph-read-study` is a **billable, opt-in** comparison with serial
reads alone. It adds `readGraph` to the [candidate ID experiment](#selecting-locally-verified-candidate-ids).
It does not change regular Auto, manual effort, the GUI or the public
answer format.

**Capture the source before the answer.** Each successful, ordered
`read_project_file` receipt in a supported lookup contributes its call ID
and path. A reference is confirmed only by the next requested read, never
by a filesystem search. A failed, repeated, parallel or mismatched read
invalidates the chain. The final CSV supplies the field names, physical
column numbers and one-based record positions (including the header).
The question supplies the direction. For example, given:

```csv
destination,origin
Bay,Mill
Pier,Bay
Mill,Pier
```

a request for the destination of Mill maps column 2 to column 1. The
edge from origin Mill to destination Bay belongs to record 2. Bay as an
origin is a different role. It cannot be substituted for the requested
origin, nor can the verifier follow another hop. A repeated source has
no unique witness even if its targets agree. A missing or ambiguous
requested source disables the check. The graph lives for this read chain
only. Its audit event records source and row counts and column positions,
not identifiers, cell values or the selected record.

**Bind the draft, not the key.** The verifier reuses the directed binding
index, CSV decoder and whole-answer proof. It can bind a complete pair of
named assignments or a two-column projection with its own exact header
and contiguous records, even in the opposite column order. For example,
`origin: Mill, destination: Pier` contradicts the table. A bare pair
between overlapping domains does not establish these roles. A supporting
row must name a unique source and match its actual edge. Unseen targets,
inconsistent support and competing conclusions do not qualify. All
interpretation is private: the original answer and its fragment positions
are preserved.

A definite local check still comes first. An unresolved multi-clause
answer without a provable candidate costs no extra model request. The
private reader can only select a listed ID or abstain; it receives no
graph, file or answer key in addition to the question, numbered draft,
query field names and candidate references. Only a proven conflict
allows a single hint-free recheck without tools at the original effort.
The study reports `graphTurns`, `graphRows`, `graphChoices` and
`graphRechecks` separately. A gain elsewhere cannot by itself qualify
the graph. Exact visible answers and strict evidence are still scored
independently of the local verdict.

With a configured Morph Responses profile and an unused receipt path:

```sh
python3 -B tools/neverd-harness/tests/ChatEffort.py build-release/bin/neverd-harness \
  --live morph --study --graph-read-study --paired-rounds 4 \
  --samples graph-read.jsonl
```

**Offline calibration.** The prior 15 unbound lookups covered six inputs:
nine unparsed answers and six role collisions. Only counters and digests
survived. Simulated drafts on those inputs, with the recorded clause
counts, tested explicit and reversed column order, incorrect supporting
rows, abstentions, conflicts and repeated errors. They do not establish
that the 15 original answers were recoverable. With correct scripted
answers, the original serial executable and both arms sent identical
requests. Each arm sent 86 main requests plus two regular effort
assessments on the previous file panel, and 94 plus six on the new
full panel. All ten new lookup projections, including two follow-ups,
had independently checked field roles, chain lengths and table dimensions.

**Four rounds: keep disabled.** Both arms used the same frozen Release
build (dev `a63fa41f86` plus `7ebb38d616`) and `morph-dsv41flash-1214`
on Responses. Each round repeated 32 new turns in balanced order:
24 file turns (four follow-ups, eight direct lookups, 62 required reads)
and eight text controls. There were 256 attempts, not 256 distinct
questions. No paid calibration, replacement runs or changes to scoring.

Across **all 128 pairs**, serial reads → graph trial gave 106 → 111
exact answers, 100 → 105 confirmed strict passes and 6.568 → 5.774 s
P90. One first-round serial answer lacked a complete usage receipt.
It was not a pass and was not priced as zero. The table compares only
the **127 fully metered pairs**. P90 is nearest-rank end-to-end time;
tokens sum input and output over all requests, including assessments.
Rows overlap.

| Scope | Pairs | Visible correct | Strict passes | P90 (s) | Tokens |
| --- | ---: | ---: | ---: | ---: | ---: |
| All metered | 127 | 106 → 111 | 100 → 105 | 6.550 → 5.774 | 321,722 → 310,730 |
| File turns | 95 | 75 → 80 | 69 → 74 | 5.567 → 5.201 | 290,348 → 277,306 |
| Explicit serial reads | 87 | 67 → 72 | 67 → 72 | 4.849 → 4.768 | 216,362 → 215,248 |
| Direct lookups | 32 | 20 → 25 | 20 → 25 | 4.849 → 4.768 | 83,486 → 82,349 |
| Overlapping lookup domains | 20 | 10 → 13 | 10 → 13 | 4.595 → 3.825 | 49,457 → 48,692 |
| Ordering | 12 | 8 → 5 | 8 → 5 | 4.034 → 3.909 | 33,330 → 33,483 |
| Unchanged controls | 40 | 39 → 39 | 33 → 33 | 8.453 → 8.464 | 105,360 → 95,482 |
| Round 1 | 31 | 29 → 28 | 28 → 27 | 6.550 → 5.266 | 76,404 → 73,224 |
| Round 2 | 32 | 25 → 28 | 23 → 26 | 5.558 → 5.676 | 83,082 → 81,918 |
| Round 3 | 32 | 26 → 27 | 24 → 26 | 6.250 → 5.774 | 82,523 → 78,495 |
| Round 4 | 32 | 26 → 28 | 25 → 26 | 6.588 → 6.111 | 79,713 → 77,093 |

**What happened at the gate.** The trial built 40 graphs (32 direct
lookups and eight follow-ups; 168 data rows). There were 33 local
matches. Seven direct answers with overlapping roles could not be
verified: two single clauses and five multi-clause replies without a
provable candidate. None triggered a private request. The only ID
selection request in the whole study was on a filter task; it abstained
(169 tokens, 941 ms). There were no answer rechecks. Controlled tests,
not this model run, exercised the graph's correction path.

**Why not enable it?** Eleven answers improved and six regressed,
including four losses on ordering tasks; strict passes gained 13 and
lost eight. Both arms made 120 requests and used 74,544 input tokens on
direct lookups. No graph correction explains the five additional exact
answers. Overall metered P90 fell 11.85% but P95 rose from 7.123 to
8.306 s. Unchanged controls accounted for 9,878 of the 10,992 tokens
saved (3.42% overall). Incomplete metering, paired losses and no
demonstrated graph correction fail the promotion criteria. These results
do not show that the graph improved accuracy, latency or cost.

**Later dev check (offline only).** After the system instructions changed,
the unmodified serial program at `5a4268bfdc` and both arms of the merge
preview again agreed on the scripted request streams. Compared with the
frozen run, only the instructions field changed on 86 of the 100 requests
in a full scripted pass. Estimated main-request input per arm changed
from 87,257 to 103,132 on the old file panel and from 91,811 to 107,694 on
the new panel. These are estimates, not additional paid turns. The live
measurements above apply to the earlier frozen build.

### Binding natural answers to directed evidence

`--binding-read-study` is a **billable opt-in** comparison against
serial reads alone. It adds `readBinding` to the
[directed graph study](#building-a-directed-evidence-graph-during-reads).
It changes neither the public answer format nor ordinary Auto, manual
effort or the GUI.

**Separate the assertion from the evidence.** On an unresolved read
with a complete receipt and explicit single-key query, try to bind a
whole affirmative claim before asking the existing private reader.
The supported English and Chinese constructions include a property of
a named subject, an explicit topic with an immediately adjacent property,
and a predicative answer. These are limited grammars, not a general
natural-language judge. They use the actual column names and keys.
Every supporting relation needs a unique witness. Repeated values can
confirm the assertion but cannot supply a missing relation. Inconsistent
echoes, alternatives, unverified context or a bare arrow do not qualify.

For example, ask for the **destination** where **origin** is Mill in
the table above. “The destination for Mill is Bay” and “Bay is the
destination for Mill” express the same relation. “Pier is the destination
for Mill” contradicts the row. “Mill → Pier” alone cannot resolve the
roles, because both names occur in both columns.

**Single-value replies.** A whole reply of just `Pier` in this example
has a stronger witness than a mention inside a sentence. The request
explicitly assigns the only result slot to destination. The unique
forward record says Mill → Bay; another unique record says Pier → Mill.
Pier is a known destination but is not the requested one. The verifier
does not reverse the query, infer another hop or substitute Bay. It does
not apply this rule to echoes of the key, an inherited key, ambiguous
punctuation or a merely plausible member of both columns.

**Delivery and measurement.** A local match leaves the public text
untouched, even if the exact-answer scorer will reject the format.
The binder adds no classification request. Unresolved drafts still face
the earlier whole-answer and candidate gates. Only a proven conflict can
trigger one hint-free, tool-free recheck at the original effort. The
correction must pass the original exact check. Audit categories
`field_claim` and `inverse_slot` distinguish new bindings from ordinary
checks and private selections. In addition to all prior criteria,
promotion requires an exact, strictly verified binder correction on a
pair missed by serial reads.

With the configured Morph Responses profile and a fresh receipt path:

```sh
python3 -B tools/neverd-harness/tests/ChatEffort.py build-release/bin/neverd-harness \
  --live morph --study --binding-read-study --paired-rounds 4 \
  --samples binding-read.jsonl
```

**Offline calibration.** Seven unresolved mappings on two previous
inputs had overlapping roles. Two single-value answer digests matched
the respective inverse lookup after whitespace normalization. Five
multi-clause drafts were not retained. We used simulated drafts with the
same clause counts for those five, not reconstructed answers. The old
graph checker abstained; loopback exercised successful corrections,
repeated errors, inconsistent evidence and abstention. This does not
establish that the original five replies were recoverable. With correct
scripted answers the original serial program and both arms sent identical
requests: 86 main + 2 regular effort assessments per arm on the previous
24 file turns and 94 + 8 on the new full panel. All ten new lookup
projections, including two follow-ups, had their directions, physical
columns, chain lengths and record counts independently checked.

**Four rounds: keep disabled.** On dev `f5e1ed73d2` plus `5819877e3d`,
both arms ran the same frozen Release executable and
`morph-dsv41flash-1214` on Responses. Each round repeated the same 32
new turns in balanced order: 24 file turns including four follow-ups
and eight direct lookups, plus eight text controls. The tasks, answer
digests, scorer and schedule were fixed before billing. There were 256
real attempts, no paid calibration or replacement runs.

Across **all 128 pairs** (serial reads → binding trial), exact answers
went from 108 to 106, confirmed strict passes from 103 to 102 and P90
from 8.692 to 8.832 s. In rounds one and three a text control recorded
two answer requests instead of the required one (both arms in round one,
serial only in round three). The three nonconforming attempts received
no strict credit. Their times and visible results remain in those totals.
They were not priced as zero. The table uses only the **126 comparable
pairs**. P90 uses nearest-rank end-to-end times. Tokens include input
and output from every measured request, including ordinary assessments.
Subgroups overlap.

| Scope | Pairs | Visible correct | Strict passes | P90 (s) | Tokens |
| --- | ---: | ---: | ---: | ---: | ---: |
| All comparable | 126 | 108 → 105 | 103 → 101 | 7.645 → 8.250 | 360,923 → 363,944 |
| File turns | 96 | 80 → 75 | 75 → 71 | 6.544 → 6.708 | 320,362 → 319,065 |
| Explicit serial reads | 88 | 72 → 67 | 72 → 67 | 5.885 → 6.502 | 248,683 → 250,812 |
| Direct lookups | 32 | 22 → 22 | 22 → 22 | 5.892 → 6.892 | 95,617 → 95,652 |
| Overlapping lookup domains | 20 | 14 → 14 | 14 → 14 | 5.869 → 7.981 | 56,805 → 57,066 |
| Ordering | 12 | 10 → 6 | 10 → 6 | 5.885 → 5.498 | 38,304 → 38,565 |
| Unchanged controls | 38 | 36 → 38 | 31 → 34 | 15.092 → 17.459 | 112,240 → 113,132 |
| Round 1 | 31 | 28 → 24 | 27 → 23 | 7.121 → 7.981 | 89,911 → 93,678 |
| Round 2 | 32 | 28 → 27 | 26 → 26 | 6.544 → 6.675 | 91,300 → 91,120 |
| Round 3 | 31 | 27 → 27 | 26 → 26 | 7.174 → 7.705 | 87,637 → 86,861 |
| Round 4 | 32 | 25 → 27 | 24 → 26 | 9.924 → 11.029 | 92,075 → 92,285 |

**What the trial verified.** Forty graphs covered 160 data rows.
Thirty replies were literal matches. Ten direct answers remained
unresolved, all multi-clause: four role collisions and six unparsed
answers. Nine had no binding and one lacked whole-answer proof. The new
binder established **no additional claim** on this panel. No private
selection or recheck ran. The controlled examples exercise correction;
the real run does not show a successful correction.

**Decision.** Across comparable pairs six answers improved and nine
regressed; strict passes gained seven and lost nine. Direct lookups
gained three and lost three. Four losses involved ordering. On explicit
serial turns each arm made 304 requests. The groups differed in sampled
outputs and waiting times, not extra review calls. Measured P90 rose
7.91% and tokens rose 0.84% overall. File turns used 1,297 fewer tokens,
but the text controls used 4,318 more. With three nonconforming attempts,
paired losses and no verified binding correction, the trial failed the
promotion criteria. Neither the differences between groups nor the counts
on different panels establish a causal effect.

### Citing a file record during answer generation

`--citation-read-study` is a **billable opt-in** experiment against the
previous serial-read-only policy. It adds `readCitation` on top of
[answer binding](#binding-natural-answers-to-directed-evidence), not a
new agent, tool or authorization. Normal Auto, manual effort, the GUI,
the workbench plugin and saved profiles are unchanged.

**When.** Only after ordered, successful read receipts have established
an explicit single-key lookup and its unique terminal record can a
Responses request invite a reference. The model gets the same files,
reader tool, effort and output allowance. No answer, selected row,
other agent's interpretation or copy of the graph is supplied. The
optional instruction is omitted for inherited keys, incomplete or
estimated usage, a token limit, or insufficient context headroom.

**One answer, two channels.** The model can give an ordinary answer.
It may append one private line in that same response:
`[[cite:row|sourceField|key|targetField|answer]]`. The number counts
CSV records including the header as record 1, not visual lines.
The fields and key must be exact and the last item is the claimed
result, not an instruction. This is a reference, not a request for
private reasoning. The user need not supply or read the notation.

The runtime buffers the stream and removes the reference before
recording response output, displaying text or saving history. A partial,
duplicated or misplaced trailer is not a shorter successful answer.
A plain reply without a trailer retains the earlier verifier. A
well-formed but unsupported citation leaves the public answer intact
and cannot authorize a second interpretation, recheck or strict credit.

**Proof.** Check the reference against the actual row, column roles,
query and known values, then check the *entire* public answer. A final
answer label can point back to the requested row after other verified
claims. For example, with `id,next` rows `A,B`, `B,C`, `C,D`, `D,A`,
asking for the next value for A selects record 2. “B's next is C.
Answer: B.” with `[[cite:2|id|A|next|B]]` is consistent, but is still
not an exact public answer if the user requested just B. “Answer: D.”
with the corresponding claim D conflicts with record 2 and has a
separate reverse witness D → A. A bare C has no such witness. The
model's own reference cannot replace it. Unrecognized sentences,
negation, changed direction, a different public value and unproved
support cannot establish a contradiction.

Only a proven conflict permits the existing single tool-free recheck at
the same effort, without the draft, reference or expected value. The
correction must pass the original exact check. Audit categories are
`cited_claim`, `invalid_citation` and `unproved_citation`. Exact visible
grading, read order, receipts, forwarding, metering and prior promotion
criteria still apply. Promotion additionally needs a strict cited
correction on a pair missed by serial reads.

With the configured Morph Responses profile and a new output path:

```sh
python3 -B tools/neverd-harness/tests/ChatEffort.py build-release/bin/neverd-harness \
  --live morph --study --citation-read-study --paired-rounds 4 \
  --samples citation-read.jsonl
```

**Offline calibration.** All ten previously unresolved multi-clause
lookups had recorded clause counts but no retained text. On the four
old inputs we simulated drafts at those lengths; these are not replays
of the lost answers. Tests covered verified support, incorrect references,
contradictions, repeated errors, split streams and subsequent turns. A
counterexample during development caught a self-citation incorrectly
standing in for an independent reverse edge. The final build abstains.

On scripted correct replies, both arms made the same number of calls:
86 main + 2 routing assessments per arm for the previous file panel,
94 + 7 for the new full panel. Against the original serial program,
only eight terminal instructions changed per panel, adding 760 estimated
input tokens in total per panel. These are estimates, not billed usage.

**Four rounds, two builds.** The frozen comparison used
`morph-dsv41flash-1214` over Responses. Each round paired the previous
serial-read policy with the citation trial on 24 file turns and eight
text controls. The order alternated. The two builds share prompts,
scoring and the planned order, but their results are separate. All 256
turns were accounted for exactly once. P90 is nearest-rank end-to-end
latency; tokens include measured input and output across all requests.
Do not combine builds to decide whether to enable the feature or count
missing usage as zero. Both groups had complete usage records.

**Before the fix (turns 1–10, five pairs).** The tenth answer was correct
and contained no private marker, but the recorded provider output did.
The check stopped the run. We counted its answer, time and tokens but
gave no strict credit. An invalid reference also cost one strict pass.
Serial reads → citation trial: 4 → 5 exact answers, 4 → 3 strict passes,
5.643 → 4.341 s P90 and 10,556 → 10,772 tokens. With only five observations
per arm, P90 is the maximum.

**After the fix (turns 11–256, 123 pairs).** The study resumed at the
next task without replaying any turn. For final text replies in the
trial, the runtime now records only the public message. A regression
test puts a marker in an auxiliary field. In the live run, no marker
was detected in public text or recorded response outputs. Exact answers
rose from 104 to 116 and strict passes from 98 to 104. P90 rose from
12.784 to 13.880 s (+8.57%) and tokens from 370,043 to 388,597 (+5.01%).
Of the 18,554 additional tokens, 9,899 came from text controls where
the citation policy was inactive. The totals do not isolate its effect.

**Why the experiment stays off by default.** On 30 direct lookups,
exact answers rose from 23 to 27 but strict passes fell from 23 to 22.
Twenty references were verified and two plain answers matched. Six
references were invalid, five of them alongside correct public
answers. Two more references could not be proved.
Local checks could not resolve either multi-clause answer (one lookup
and one filter). No private selector ran. The only recheck resolved
a sorting conflict that serial reads also answered correctly. It was
not a correction based on a citation. Across the 123 pairs the trial
lost six previously correct answers and 12 strict passes despite the
net gains. Neither the quality nor the cost requirements were met.

### Building a citation from the query

`--anchor-read-study` is an opt-in comparison with the previous **serial
reads** policy. It does not change Auto, manual effort levels, the GUI or
`--citation-read-study`. It adds `readAnchor: true` to that experiment's
scoped policy. No extra request is made to build a reference.

For a unique, explicit lookup with a complete chain of read receipts,
the runtime copies the source field, literal key and destination field
**from the parsed question** into the optional private line. For example,
a request for the hue of code `04` would offer
`[[cite:<record>|code|04|hue|<value>]]`. The prompt gives the two column
positions and range of CSV record numbers (header = 1), not a selected
record, cell contents or expected result. The model still has to find
the record and supply its claim. A previous answer as a key, missing
evidence or insufficient context space does not qualify.

All five fields remain mandatory for a submitted citation. The runtime
checks the original fields against the directed evidence and binds the
claim to the entire public reply. It never completes, normalizes or
repairs the model's reference. An invalid or unproved citation still
fails strict scoring even when the text is right. Omission follows the
existing local checks. Only a proven contradiction can trigger one
tool-free recheck without the hint. The diagnostic `citationIssue`
records the first failed check, not the private line or any field value.
The study counts these labels separately from unsupported claims and
omissions.

```sh
# Billable: 32 turns per arm × two arms × four rounds, on synthetic projects.
python3 -IB tools/neverd-harness/tests/ChatEffort.py build-harness/bin/neverd-harness \
  --live morph --study --anchor-read-study --paired-rounds 4 \
  --samples anchor-read.jsonl
```

**Offline checks.** The previous trial lost five strict passes on correct
answers across three distinct lookups. The original private lines were
not retained. Using those inputs and scripted replies, both builds
accepted five valid references and rejected all 25 single-field
corruptions without a recheck. This tests enforcement, not recovery of
the historical answers. Against stock serial reads, only eight terminal
instructions changed on the old file panel. The new panel was kept out
of calibration; expected answers, read chains and the balanced schedule
were checked before billing.

**Four live rounds on new tasks.** All 256 turns on
`morph-dsv41flash-1214` were metered, with no replacements. Compared with
serial reads on the same 128 pairs, exact answers rose from 109 to 111.
Strict passes stayed at 106, with 13 gains and 13 losses. End-to-end
P90 rose from 9.726 to 10.013 s and input plus output from 355,694 to
361,934 tokens. Both P90 observations came from text controls without
the template. These totals cannot isolate the cost of the template.

All 32 direct lookups per arm had verified read chains. Exact answers
rose from 26 to 27, but strict passes fell from 26 to 25. The trial
verified 24 cited claims; one still missed the required exact answer.
Two plain answers passed. Five references failed (three record numbers,
two malformed frames) and one could not be proved. Two correct public
answers lost strict credit because of the record number. All six failed
or unsupported references involved overlapping roles, where strict
passes fell from 16 to 13 out of 20. No contradiction was proved and
no recheck ran. The previous five losses came from a different panel,
not a paired control. The experiment remains off by default.

### Separating overlapping lookup roles

`--role-read-study` compares **serial reads alone** with the evidence
checks and a directional citation hint. It is off by default. It does not
change ordinary Auto, manual levels, the GUI or `--anchor-read-study`.

Consider a CSV with columns `destination,area,origin` in that order.
The same station code can occur in both `origin` and `destination`.
As the graph records the directed edges, it checks for an exact ID
shared by the two requested columns. The optional `readRoles: true`
policy only applies on top of the query anchor. For a lookup of the
destination from origin `Z03`, the example becomes:

- **Read in file order:** `C1(destination)=answer, C3(origin)="Z03"`.
  Match column 3 only. Use column 1 of that record, not the reverse
  link or another hop. Count all records, including the header as 1.
- **Cite in query order:** `[[cite:<record>|origin|Z03|destination|<value>]]`.
  The model still supplies the record number and its own answer. The
  instructions contain no selected row, other file values or answer key.

The cue depends on both columns as a whole, not on the selected edge.
A match in `area` alone does not count. Disjoint columns keep the old
anchor unchanged. There is no extra request to generate the hint.
The five-field check, public answer binding, reverse evidence requirement
and exact grading stay in force. An invalid or unproved citation is a
strict failure, even with a correct answer. Only a proved contradiction
allows one tool-free recheck without the cue.

```sh
# Billable: 32 turns per arm × two arms × four rounds. Use a new file.
python3 -IB tools/neverd-harness/tests/ChatEffort.py build-harness/bin/neverd-harness \
  --live morph --study --role-read-study --paired-rounds 4 \
  --samples role-read.jsonl
```

**Offline checks.** In the preceding study the overlapping cases fell
from 16 to 13 strict passes out of 20. Correcting just the record numbers
on otherwise correct replies could have recovered at most two passes.
On the five old inputs, both builds accepted all five scripted valid
references and rejected 30 corrupt or unproved ones without a recheck.
This tests enforcement, not historical model behavior. In a separate
loopback check covering all six column orders, both languages, shared
and disjoint IDs and two CSV encodings, 48 valid references passed and
384 corrupted or unsupported ones failed. On the old file panel, only
five terminal instructions changed relative to the previous anchor.

**Reading the report.** `sharedRoles` counts the five predeclared
first turns in every round, including any failures before the hint.
`prompted` counts actual cues. `allAttempts` retains every turn;
`comparable` and `vsBaseline` require metered pairs. The new gate also
requires a strict gain without a paired loss on shared roles and correct
cue coverage. The original quality, evidence, P90 and token gates still
apply.

**Four live rounds on new tasks.** We ran the same 32 new turns per
arm four times with `morph-dsv41flash-1214` over Responses. Each arm
went first 16 times per round. All 256 attempts count toward exact
answers, strict passes and nearest-rank end-to-end P90. None was
replaced. One text control issued two answer requests in round 2
(serial) and round 4 (candidate). Neither attempt earned strict credit.
Token totals include all assessments and answers in the 126 comparable
pairs; both affected pairs are omitted from the token comparison only.

| Serial reads → column cues | Exact | Strict | P90 (s) | Input + output tokens |
| --- | ---: | ---: | ---: | ---: |
| All turns | 106/128 → 115/128 | 101/128 → 108/128 | 12.311 → 11.209 | 373,016 → 384,383 (126 pairs) |
| File turns | 75/96 → 84/96 | 70/96 → 77/96 | 7.209 → 7.238 | 319,354 → 327,616 |
| Explicit lookups | 22/32 → 29/32 | 22/32 → 27/32 | 7.209 → 6.384 | 97,487 → 101,862 |
| Shared IDs | 14/20 → 18/20 | 14/20 → 18/20 | 5.678 → 6.067 | 62,623 → 65,245 |
| Disjoint IDs | 8/12 → 11/12 | 8/12 → 9/12 | 7.713 → 8.875 | 34,864 → 36,617 |

The new cue appeared on exactly the 20 shared-ID turns. Strict passes
rose by one in every round with no paired losses there. Two of the five
tasks accounted for the four gains. Both remaining misses were unproved
references on the same task. Each arm made 76 requests in this slice;
the candidate used 2,014 more input and 608 more output tokens. The
same four-file lookup set both shared-ID P90s. It passed all four rounds
on both arms but used 663 more output tokens across the candidate runs.

Among disjoint IDs, two correct replies lost strict credit for a wrong
record number and one citation was malformed. No semantic reader or
recheck ran. All 32 direct lookups in each arm had verified chains.

**Keep disabled.** Across all attempts there were 13 strict gains but
six losses. Both overall P90 observations came from the same text control
without the cue. On the 126 comparable pairs alone, strict passes were
100 → 107 and P90 was 11.376 → 10.719 s, but tokens rose 3.05%. File
P90 and shared-ID P90 also rose, and only 91 of 96 file chains per arm
passed. This compares the full candidate with serial reads on a new
panel, not the hint alone with the earlier 16/20 → 13/20 panel.

### Step-specific guidance for read-only files

`--lean-read-study` compares **serial reads alone** with the complete
opt-in evidence, role and guidance strategy. Neither arm is standard
Auto. The comparison is not an ablation against `--role-read-study`.
Ordinary Auto, manual levels, GUI defaults and older studies are unchanged.

In the previous panel six pairs lost strict credit: one malformed
citation, two ordered lists, one filtered sum, an extra search and a
text-only attempt outside the single-answer contract. Only the first
pair had different instructions in a scripted replay. A loss on a
repeated prompt is not by itself evidence that the prompt caused it.
The overlap group made the same number of requests on both arms. Its
slowest four-file task cost more generated tokens with the role hint.

The new study adds `readLean: true` on top of `readRoles`. The effort
receipt reports the guidance actually used, not just policy selection:

- `paths`: when the user hasn't specified the read tool, keep the
  discovery catalog. Prefer a direct read for known paths unless the
  user requested a search. Only the opening request gets this reminder.
- `next`: an explicit command has a complete local interpretation but
  still needs a receipt. Read one requested file at a time. Replace
  guidance about unavailable backends, not the user's preferences,
  trust rules, approval requirements or tool definitions.
- `answer`: only after the ordered evidence resolves the operation.
  Recheck ordering and separators for lists or signs and duplicates
  for filters. For explicit lookups show the physical column layout
  even on disjoint domains. Warn against reversing or chaining only
  when the two domains overlap. Keep the five fields in **query**
  order and end the instructions with the private template on its
  own line. Never provide the selected row or target value.

This does not rewrite a public answer or repair an invalid reference.
Missing proof is not a conflict. Only a proved contradiction permits
one tool-free recheck without hints. The guidance needs no extra request
and does not change reasoning effort or the output limit. The same
file evidence, prior conversation and call IDs travel with the request.

```sh
# Billable. Use a fresh file; the tasks are no longer unseen after use.
python3 -IB tools/neverd-harness/tests/ChatEffort.py build-harness/bin/neverd-harness \
  --live morph --study --lean-read-study --paired-rounds 4 \
  --samples lean-read.jsonl
```

The report counts `guidance` by step. `sharedRoles` still includes every
preassigned shared-ID attempt; `prompted` counts overlap warnings.
`auto.allAttempts.vsBaseline.lostByReceipt` counts the first failed
check for each strict loss, even if usage is incomplete. A receipt
describes an observable failure, not its underlying cause.
All earlier checks remain mandatory, including **no paired loss** in
exact or strict answers and a verified cited repair. This study also
requires a lower P90 and lower token use on the overlap group itself.

**Offline calibration.** On the preceding 24 file turns, replaying the
same calls preserved both the serial and earlier column-cue requests.
The new policy changed instructions on 74 of 88 steps. Relative to serial
reads, estimated input fell 11.51% overall on those files and 14.19% on
shared IDs. These were local estimates, not metered usage. On the five
old shared lookups each build accepted five valid synthetic citations
and rejected 30 unsupported or corrupt ones. Across 432 further cases
varying language, column order, ID overlap and CSV encoding, 48 valid
references passed and 384 invalid or unsupported references failed.
No live calibration or regrading of old answers was involved.

**Four live rounds on new tasks.** With `morph-dsv41flash-1214`
(Responses), each arm ran the same 32 new turns per round: 24 file
turns including four follow-ups, plus eight untreated text controls.
Each arm went first 16 times per round. All 256 attempts and all
128 metered pairs count. P90 is nearest-rank end-to-end time. Tokens
include assessments as well as answer and tool requests.

| Serial reads → step guidance | Exact | Strict | Gains / losses (strict) | P90 (s) | Input + output tokens |
| --- | ---: | ---: | ---: | ---: | ---: |
| All turns | 107/128 → 120/128 | 102/128 → 118/128 | 21 / 5 | 11.500 → 11.629 | 362,300 → 341,452 |
| File turns | 75/96 → 89/96 | 70/96 → 87/96 | 21 / 4 | 8.457 → 9.542 | 317,856 → 293,696 |
| Explicit lookups | 20/32 → 29/32 | 19/32 → 29/32 | 12 / 2 | 7.671 → 8.356 | 98,292 → 92,817 |
| Shared IDs | 16/20 → 17/20 | 16/20 → 17/20 | 3 / 2 | 7.247 → 7.739 | 62,032 → 60,093 |
| Disjoint IDs | 4/12 → 12/12 | 3/12 → 12/12 | 9 / 0 | 8.951 → 11.941 | 36,260 → 32,724 |
| Text controls | 32/32 → 31/32 | 32/32 → 31/32 | 0 / 1 | 16.601 → 15.710 | 44,444 → 47,756 |

Net strict gains were +7, +4, +3 and +2 across rounds. There were five
paired losses: a malformed reference and an unproved reference on
shared IDs, an incomplete list, a wrong text control and a correct
reply after extra tool use. The first four also lost exact credit.
Neither a semantic reader nor a recheck ran. Verified file chains
rose from 91 to 94 of 96. Across all turns, input fell from 301,221
to 272,014 tokens but output rose from 61,079 to 69,438.

**Shared-ID latency.** The warning appeared on all 20 designated turns
and nowhere else. Both arms made 56 reads and 20 final requests.
Aggregate read request time fell from 83.450 to 78.076 s. The final
requests went the other way: 25.984 to 43.837 s. On these requests,
time to first progress or completion was nearly flat in aggregate
(14.718 to 14.331 s), while output rose from 2,104 to 6,408 tokens,
including 1,850 to 5,898 reported reasoning tokens. Only five of
20 paired turns were faster. Different tasks set the two P90s;
these sums are not components of a percentile or proof of causation.

**Keep disabled.** Token use fell 5.75% overall and 3.13% on shared
IDs, but there were paired regressions and no demonstrated cited
repair. Overall, file and shared-ID P90 rose 1.12%, 12.83% and 6.79%.
Dropping one of the five shared-ID tasks at a time leaves zero to two
net strict gains and a higher P90 in all five checks. The small gain on
this new panel is not evidence that all six old misses were fixed.

### Independent reading and answer prompts

`--phase-read-study` is an opt-in experiment, not a new Auto default.
It keeps **serial reads alone** as a separate control. Four more arms
use the same local evidence graph, role checks and citation verifier as
`--lean-read-study`. Only these four arms form the crossed comparison:

| Logged arm | While looking for or reading files | Once a lookup can be cited |
| --- | --- | --- |
| `regularOld` | Original serial instructions | Previous answer instructions |
| `shortOld` | Short instructions | Previous answer instructions (previous lean study) |
| `regularNew` | Original serial instructions | One-pass lookup |
| `shortNew` | Short instructions | One-pass lookup (primary candidate) |

Both switches are strict JSON booleans under the existing, profile-scoped
`readLean` policy. `readSerialPrompt: true` restores the original reading
instructions without disabling the verifier. It also removes the short
opening hint for known paths. `readOnePass: true` changes only the answer
prompt for an explicit, uniquely resolved lookup on the verified final
CSV. Neither flag on its own enables the study. They do not change the
model, effort, output reserve, history, available tools or file receipts.

A read trial pins its tool catalog or discovery hint to one endpoint.
If the gateway explicitly rejects that protocol, the trial reports the
error rather than retrying the same instructions on a different endpoint.
Ordinary chats can still switch protocols automatically.

The model is asked to collect the record number and target value together.
The prompt keeps physical column order and the direction of the lookup.
It supplies neither a selected row nor any target value. A shared ID is
not permission to reverse the relation or follow another edge. The public
answer stays in the requested format. If supplied, the private citation
must still match the exact record, source field, key, target field, value
and public claim. An invalid or unsupported reference fails strict grading
even if the visible answer is correct. Only a proven conflict allows one
tool-free recheck. Other answers, including sorts, filters and lookups
based on a previous reply, retain their earlier instructions.

```sh
# Billable. Use the saved Morph Responses profile and a new output path.
python3 -IB tools/neverd-harness/tests/ChatEffort.py build-harness/bin/neverd-harness \
  --live morph --study --phase-read-study --paired-rounds 4 \
  --samples read-phases.jsonl
```

**Design.** Each of four rounds runs 12 new file turns in all five arms
and two untreated text controls in just `serial` and `shortNew`.
That is 256 attempts, not 256 distinct questions. Follow-ups stay in the
same temporary project. Each pair of arms goes first twice per task.
The five shared-ID questions are fixed before measuring. They count even
when a read fails or no hint is sent. Each arm occupies each position
four times in that group. Only compare reading instructions at a fixed
answer prompt and vice versa. The serial control has no graph; its
difference from the candidate measures the complete strategy.

**Accounting.** Exact counts the visible reply. Strict also requires a
complete usage record and the exact ordered file chain, including immediate
forwarding without unrelated tools, plus the citation and recheck rules
above. P90 is the nearest rank of end-to-end turn time. Input + output
includes assessments and repairs. Reasoning is already part of output.
`draftReasoningTokens` counts the final answer request before any recheck,
not the entire tool loop. `readReasoningTokens` counts earlier model
requests, excluding judges. Missing details are unknown, not zero.
Unmetered turns stay in attempt counts and P90; costs require complete
primary pairs or complete five-arm file blocks, respectively.

**Calibration and scope.** At [4bfda369e5](https://github.com/NeverSight/NeverD/commit/4bfda369e54054847407865301e3cd13901bc051),
in 31 of the 32 previous lookups that offered a citation, the draft
used more reasoning tokens than with serial reads. The increase
was 5,513 tokens, versus a decrease of 76 across the other 56 explicit
file turns. On the previous 24 file turns, loopback replay preserved
all 176 control and previous-lean requests byte for byte. Switching
only the reading instructions affected 53 requests; switching only
the answer instructions affected eight. Neither changed any other
request field. In 432 additional offline cases, 48 valid citations
passed and 384 invalid or unsupported ones failed. There was no paid
calibration.

**Four live rounds, 256 attempts, 933 requests.** The frozen
`morph-dsv41flash-1214` Responses comparison used new tasks: 31 files,
two follow-ups and two text controls per round. Against `serial`,
`shortNew` raised exact replies from **38/56 to 55/56** and strict passes
from **35/56 to 51/56**. Overall P90 **rose from 11,857 to 13,535 ms**
(+14.15%). On 55 metered pairs, tokens fell from 184,932 to 159,843
(−13.57%). These are token counts, not a price estimate.

Request four of five in turn 227 (serial control) lacked complete
usage. Its visible reply was correct. It earns no strict pass and
its tokens are unknown. No turn was replaced. The runner reported
incomplete usage and rejected promotion. On the 55 complete pairs
alone, exact was 37 → 54, strict 35 → 50 (19 gains, four losses) and
overall P90 was unchanged from the all-attempt comparison.

| File arm | Exact / 48 | Strict / 48 | P90 (ms) | Total tokens | Reading reasoning | Draft reasoning |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `serial` | 30 | 27 | 9,978 | 166,900 | 3,060 | 5,560 |
| `regularOld` | 42 | 36 | 8,679 | 175,130 | 3,033 | 10,178 |
| `shortOld` | 44 | 41 | 7,869 | 152,838 | 3,508 | 8,602 |
| `regularNew` | 47 | 37 | 8,429 | 164,036 | 2,507 | 7,526 |
| `shortNew` | 47 | 43 | 7,895 | 143,371 | 2,662 | 7,749 |

All file token columns use the same **47 complete blocks**. File P90
on those blocks was 9,381 → 7,895 ms for `serial` → `shortNew`.
Shortening reads reduced total tokens under both answer prompts
(−12.73% with the old prompt, −12.60% with the new one). Changing only
the answer prompt reduced draft reasoning under both reading prompts
(−26.06% with regular reads, −9.92% with short reads). With short reads,
file P90 still rose by 26 ms compared with the previous lean strategy.

| Shared IDs, 20 turns each | Exact | Strict | P90 (ms) | Total tokens | Reading reasoning | Draft reasoning |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `serial` | 13 | 12 | 7,365 | 78,461 | 1,636 | 3,118 |
| `regularOld` | 17 | 15 | 8,531 | 79,212 | 1,685 | 6,910 |
| `shortOld` | 18 | 16 | 7,173 | 72,828 | 2,127 | 5,676 |
| `regularNew` | 19 | 14 | 7,641 | 74,246 | 1,369 | 4,435 |
| `shortNew` | 20 | 17 | 6,836 | 61,871 | 1,312 | 4,500 |

**Where the savings held.** All shared-ID drafts used high effort.
The role cue reached 20/20 turns in `shortNew` and 19/20 in each of the
other three experimental arms. With short reads, the one-pass answer
reduced draft reasoning in each round (−20.72% overall) and observed
P90 by 337 ms. It still used 44.32% more draft reasoning than the
serial-only control. With regular reads, changing the answer prompt
reduced draft reasoning by 35.82% but strict passes fell from 15 to 14.
The two prompt changes are not interchangeable.

**Why this stays off.** Three correct shared-ID replies had the wrong
record number. They account for three of the four strict losses versus
serial reads. The fourth was a wrong answer after an extra search.
No semantic assessment or conflict recheck ran. The earlier checks,
including verified corrections, zero paired losses and lower P90 and
tokens overall, on files and on shared IDs, still apply. This experiment
also requires complete usage and reasoning details, the assigned cues,
lower draft reasoning without quality losses at both reading settings,
and lower file and shared-ID P90 and tokens than `shortOld`.

One shared-ID pair accounts for 9,466 of the 10,957 tokens saved versus
`shortOld`. The old arm made eight extra tool calls and never reached
the lookup prompt. This saving cannot be attributed to the new answer
wording. In the other 19 pairs, with matching verified read sequences,
effort levels and both cues present, tokens fell from 60,229 to 58,738.
Final request P90 fell from 3,138 to 2,284 ms but end-to-end P90 **rose**
from 7,173 to 7,770 ms. Exact replies rose from 17 to 19. Strict passes
stayed at 16: three gains and three losses. The record number was the
first failed check once with the previous answer prompt and three times
with the new one. This diagnostic subset does not replace the 20
scheduled attempts.

The shared-ID tail was not stable. Dropping each question in turn,
the P90 difference for `shortNew` minus `shortOld` ranged from −1,033
to +597 ms.
Four of the six slowest candidate turns were untreated text controls.
In the other two, requests before the draft took 15,633 of 18,971 ms
and 9,405 of 13,535 ms. Reducing final reasoning alone does not address
these waits. These results do not establish a general latency improvement.

### CSV record numbers and read latency

`--record-read-study` is a paid, opt-in comparison. It does not change
Auto defaults, manual levels, model settings or tool access. Use the saved Morph
Responses profile and a new output file:

```sh
python3 -IB tools/neverd-harness/tests/ChatEffort.py build-harness/bin/neverd-harness \
  --live morph --study --record-read-study --paired-rounds 4 \
  --samples read-records.jsonl
```

**Why these two changes?** In the preceding trial three correct answers
failed the record check. The source key and the record number come from
the same CSV receipt. Separately, in 44 explicit file turns, 112 model
requests before the draft took 188,141 ms. Of that time, 163,488 ms
passed before the first observed progress. That includes transport and
provider work, not just queueing. Across all 48 file turns, the tools
themselves took 91 ms. Skipping a read would weaken the evidence chain
without addressing most of the wait.

| Arm | Local source index | Lower effort on pending reads |
| --- | --- | --- |
| `serial` | No; original serial reads only | No |
| `onePass` | No; previous `shortNew` | No |
| `indexed` | Yes | No |
| `quick` | No | Yes |
| `combined` | Yes | Yes |

The last four arms use the same short instructions, directed evidence
graph and one-pass citation contract. Both switches require explicit
JSON booleans on the same read-only Auto profile with serial reads,
`readLean`, `readRoles`, `readOnePass` and the short reading prompt.
Neither enables the study by itself. An effort receipt records a switch
only on the request that actually used it.

- **`readRecordIndex`:** For a verified lookup with an explicit key, the
  local graph pairs *every* key in the source column with its original
  CSV record number (header = 1). The draft sees this list in file order
  as untrusted data, not as system instructions. It does not identify
  the selected row or include the target column. The original tool
  receipt is unchanged. Duplicates, a list that exceeds the shared
  character budget, or context pressure omit the **whole** list. Drop
  this extra input before dropping the citation prompt. Never copy a
  record number into the model's reply or fix a bad citation.
- **`readQuickRoute`:** Only when the full request parses and a single
  requested read is pending can the study ask for `low` on a supported
  Auto ladder. The model still chooses and requests every file, one
  step at a time. Check the exact path and receipt before admitting
  another step. No prefetch, shorter timeout, extra classifier, retry
  race or change to answer effort. Discovery, broken chains, manually
  set levels and tool-free rechecks do not use this shortcut.

For example, consider a lookup from `origin` to `destination`:

```csv
destination,note,origin
D04,"first
leg",D20
D20,return,D04
```

The index contains `2:"D20"` and `3:"D04"` for column 3. The line break
inside quotes is part of record 2. For origin `D04`, citing record 2
is still wrong: `D04` occurs there as a **destination**. A projection
based on physical lines or on both columns would be misleading.

**Scoring.** Keep the same public answer digest and strict rules as the
previous study. A wrong record, direction, key, value or unsupported
reference still fails strict grading even when the answer is right.
An omitted citation is not a verified citation. Only a proven conflict
permits one tool-free recheck. Its evidence input must be identical to
the draft's, including any full index. It never sees the rejected answer.

**Calibration and scope.** At the study lock (`dev` `f6ba7a35fd7`),
all project compiler inputs matched the offline calibration build.
On the previous 12 file turns, the Release CLI reproduced all 88
requests of the serial and one-pass controls on
loopback. Routing changed only the effort on 28 requests. The index
added one data message to seven drafts, mapping 43 keys. In 432 more
loopback cases, 48 valid references passed and all 384 damaged or
unsupported references failed. They covered six column orders, both
lookup directions, shared and separate ID sets, leading zeros, English
and Chinese, quoted fields and shifted records. No live calls were
used for calibration.

**New panel.** After freezing the policy we checked 14 new questions
and 31 new files against 610 earlier tasks for repeated prompts, names,
paths or file contents. The new CSVs include quoted line breaks. Each
round runs 12 file questions in all five arms and two untreated text
controls in just `serial` and `combined`. Follow-ups stay in their own
temporary project. Five first turns with shared IDs count even if a
read fails. Each pair of arms goes first twice per task over the four
rounds. The 256 attempts are not 256 independent problems.

Exact and strict rates and end-to-end P90 include every attempt. P90 is
the observation at rank ⌈0.9 × count⌉. Token counts add input and output,
including any judge or recheck. Missing usage earns no strict pass and
is never priced as zero. Compare complete pairs for the main result and
complete five-arm blocks for file contrasts. On direct requests, add up
the model calls before each draft, then take P90 across those sums.
That measurement excludes tools, assessments, drafts and rechecks.

**Decision rule.** Only `combined` is a candidate. Keep every previous
gate, including a verified cited correction of a missed answer. Reject
missing usage, stage timing or reasoning counts, a lost exact or strict
pair on either axis, missing role cues or expected exposures, an
unverified or wrong record, or no drop in correct replies with wrong
records. For both files and shared IDs, require lower total and P90
pre-draft request time, lower end-to-end P90 and fewer tokens than
`onePass`. The main comparison must also improve on `serial`.

#### Measured outcome: diagnostic only, default unchanged

We repeated the offline checks on `dev` `50b907a556c` before dispatch.
All five arms used the same Release build and `morph-dsv41flash-1214`
through Responses. The four rounds used exactly 256 user turns, with
925 model requests and 832,933 tokens (681,672 input, 151,261 output).

**Why this is not a passing study.** At turn 214 the public answer had
the wrong digest. It contained no citation marker, but the model
response log did. The isolation check stopped the run before it wrote
a grade. We ran only the 42 untouched turns on the same build, starting
at a session boundary. The full-report check rejected the 255 grades.
Nothing was rerun or given a replacement grade. The tables count the
rejected turn as a failure and retain its five requests, 7,247 ms and
4,646 tokens from the independent usage and timing log. All 256 turns
had native usage. The saved profile's checksum changed after the last
process loaded its settings. Projects used temporary data directories;
the recorded route, model alias, build and study stayed the same.

**Main comparison, including the text controls**

| Arm | Exact | Strict | P90 (ms) | Tokens |
| --- | ---: | ---: | ---: | ---: |
| `serial` | 47/56 | 45/56 | 11,639 | 197,633 |
| `combined` | 54/56 | 53/56 | 11,402 | 194,197 |

There were eight exact gains and one loss, nine strict gains and one
loss. The lost pair involved an extra search and a different public
answer on a discovery task. A correct submitted value did not earn
credit for a wrong public answer. Both overall P90 observations were
untreated text controls. Holding those eight timings fixed to either
arm, swapping all 48 file timings did not move rank 51. The 237 ms
drop in overall P90 does **not** demonstrate faster file handling.

**File questions only**

| Arm | Exact | Strict | P90 (ms) | Tokens |
| --- | ---: | ---: | ---: | ---: |
| `serial` | 39/48 | 37/48 | 5,234 | 160,633 |
| `onePass` | 47/48 | 41/48 | 6,176 | 147,691 |
| `indexed` | 46/48 | 46/48 | 5,951 | 146,428 |
| `quick` | 47/48 | 42/48 | 5,616 | 146,984 |
| `combined` | 46/48 | 45/48 | 6,521 | 156,535 |

**Where the time went.** The first two numeric columns below cover the
44 direct file questions per arm. The last three cover the 20 lookups
whose source and target IDs overlap. For turn 214, the four calls before
the final response count toward the wait, including the extra step.

| Arm | Before draft: total / P90 (ms) | Draft reasoning tokens | Shared IDs: exact / strict | Shared P90 (ms) | Shared tokens |
| --- | ---: | ---: | ---: | ---: | ---: |
| `serial` | 121,592 / 3,775 | 4,878 | 17/20 · 17/20 | 4,992 | 66,208 |
| `onePass` | 127,444 / 4,123 | 7,996 | 20/20 · 18/20 | 6,576 | 62,763 |
| `indexed` | 124,908 / 3,856 | 7,746 | 19/20 · 19/20 | 6,179 | 63,572 |
| `quick` | 122,420 / 3,701 | 6,903 | 20/20 · 18/20 | 6,259 | 61,569 |
| `combined` | 127,909 / 3,877 | 9,421 | 19/20 · 19/20 | 7,247 | 66,869 |

- With the one-pass prompt held fixed, the index alone reduced correct
  answers with a wrong record from three to zero. Validated citations
  rose from 21 to 26 of 28 offers. The combined arm also had 26 valid
  citations, one plain answer and one rejected turn, **not** 28 proofs.
  All 20 shared-ID requests in each experimental arm retained the
  direction cue. Against serial, the two shared-ID strict gains came
  from two repetitions of the same question.
- Routing alone reduced pre-draft P90 from 4,123 to 3,701 ms but left
  three wrong records. Together the switches reduced it to 3,877 ms
  while increasing total pre-draft time by 465 ms. On direct questions
  the time from first progress to the end of the draft rose from 30,479
  to 38,273 ms. The two slowest combined file turns spent 6,680 and
  5,267 ms in the draft itself. These timings do not identify a provider
  bottleneck.
- File P90 rose 24.59% against serial and 5.59% against one-pass. Even
  excluding the **entire** five-arm block containing turn 214 as a
  sensitivity check, file P90 was 5,234 / 6,142 / 6,362 ms for
  serial / one-pass / combined. Dropping one shared-ID question at a
  time changed the combined minus one-pass shared P90 difference from
  −238 to +2,111 ms. Do not select a winner on this small panel.

**After measurement, offline only.** An extra tool call can invalidate
the evidence chain without ending the privacy obligation. We reproduced
that failure class on loopback. The original raw response was not kept,
so the exact field at turn 214 is unknown. Once a citation is offered,
the runtime buffers the rest of that turn, keeps only public text and
decoded calls for audit and replay, and rejects a batch containing a
private marker in a call ID, name or argument. It does not rewrite a
claimed record or waive a failed read. The numbers above predate this
fix. Neither switch is enabled by default.

### Reasoning effort for indexed answers

`--indexed-draft-study` is an **opt-in, billable** study. It does not
change ordinary Auto, a manual choice or a saved profile. The experiment
asks whether the last step really needs a multi-tool reasoning budget
when the only remaining operation is a single, explicit lookup.

```sh
python3 -IB tools/neverd-harness/tests/ChatEffort.py build-harness/bin/neverd-harness \
  --live morph --study --indexed-draft-study --paired-rounds 4 \
  --samples indexed-draft.jsonl
```

The existing version-1 experimental policy must match the Responses
model, endpoint and output limit. With the same one-pass citation policy
and `readRecordIndex`, the additional boolean `readIndexedDraft` lets
Auto request `low` instead of `high` for **one** model request:

- The user explicitly requested a read. The runtime verified each
  dependency in order, the final table has a unique source key for
  every record, and the full source-only index fits **at normal
  effort**. There is no hint naming the match or supplying the answer.
- Auto would have selected `high` because of completed tool steps
  (`tools`), and its ladder supports `low`. The receipt records
  `readIndexedDraft`, `readRecordIndex`, reason `read` and the sent
  level. This is independent of `readQuickRoute` on pending reads.
- A single read, a value derived from the previous reply, arithmetic,
  filtering, sorting, an explicit depth request or a dropped index
  cannot trigger this change. There is no new judge or output cap.
  Nothing is removed from the tool results or the answer budget.

Only a proven contradiction with a public claim permits a fresh,
tool-free recheck. It uses ordinary `high`, the same admitted input
including the full index, and neither the draft nor a supplied answer.
A false record, reversed field, wrong key or unbound value is not a
reason to rewrite a citation. An omitted reference proves nothing.
Public answer grading, ordered call-ID and receipt checks, citation
validation and the strict rejection rules are unchanged.

#### Design and decision rule

Keep one build, profile, cap, tool catalog and question order within
each matched comparison. Each of four rounds rotates and reverses the
order of these five arms for 12 file turns in 10 sessions. Two more
untreated text questions run only on the first and last arms. That is
**256 turns, not 256 different questions**. No paid warmup or replacement.

| Arm | Difference from the preceding arm |
| --- | --- |
| `serial` | Original sequential reads, no experimental answer prompt |
| `onePass` | Step-specific instructions, directed roles and private citation |
| `indexed` | Local source-key index |
| `combined` | Lower effort on unambiguous pending reads |
| `draft` | Lower effort on the first eligible indexed answer request |

Compare `serial` with `draft` on all 56 pairs. To isolate answer effort,
compare `combined` with `draft` on the **same** file tasks, not with
numbers from a different panel. Preassign the 20 shared-ID cases and
28 lookup opportunities per indexing arm. Count failures in the
denominators and end-to-end P90 (nearest rank across turns). Compare
input plus output on complete pairs or five-way file blocks; include
judges and rechecks, without adding cached input or reasoning twice.
Measure the actual indexed request even if the model asks for another
tool instead of answering. Report it separately from the last request
before a possible recheck. A missing reasoning count is not zero.

Keep the earlier quality, evidence, coverage, paired-loss, recheck and
cost gates, including fewer correct answers with bad record numbers
than `onePass`. On both files and overlapping IDs require complete
indexed measurements and lower indexed reasoning, indexed request P90,
end-to-end P90 and total tokens than **both** `indexed` and
`combined`. Fail closed on missing coverage. A faster subset or a
better aggregate does not cancel a paired regression.

#### Live result: keep indexed answer effort off

On `morph-dsv41flash-1214`, the 256 scheduled turns produced 918 requests
and 847,681 native tokens across all five arms. The new panel comprised
14 questions repeated in four rounds. No turn was replaced. **This is
an all-attempt diagnostic, not a passing run.** The two primary arms
each have 56 turns; file and shared-ID rows are nested subsets.

| Group and arm | Exact | Strict | P90 (ms) | Metered pairs | Input + output |
| --- | ---: | ---: | ---: | ---: | ---: |
| Overall, `serial` | 46/56 | 43/56 | 12,749 | 52 | 175,690 |
| Overall, `draft` | 49/56 | 48/56 | 13,776 | 52 | 162,896 |
| Files, `serial` | 42/48 | 39/48 | 9,631 | 48 | 162,939 |
| Files, `draft` | 45/48 | 44/48 | 9,050 | 48 | 148,762 |
| Shared IDs, `serial` | 17/20 | 17/20 | 9,631 | 20 | 67,734 |
| Shared IDs, `draft` | 18/20 | 18/20 | 8,806 | 20 | 63,180 |
| Text, `serial` | 4/8 | 4/8 | 35,047 | 4 | 12,751 |
| Text, `draft` | 4/8 | 4/8 | 34,292 | 4 | 14,134 |

The `draft` arm gained seven strict passes and lost two against
`serial`: one failed follow-up and one wrong answer with a wrong
record. File P90 fell 6.03% and shared-ID P90 fell 8.57%, but overall
P90 **rose 8.06%**. The six slowest turns on each side were untreated
text controls. Swapping only the two arms’ file times leaves both
overall P90s unchanged. This does not identify a provider bottleneck.

**What changed on files.** Read P90 covers the model calls before the
draft on the 44 explicit reads per arm. Last-draft reasoning covers
all 48 file turns, including the failed attempt. A parsed citation
does not by itself prove a correct answer.

| File arm | Exact | Strict | P90 (ms) | Tokens | Read P90 (ms) | Last draft reasoning | Cited / offered | Exact but wrong record |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `serial` | 42/48 | 39/48 | 9,631 | 162,939 | 7,622 | 6,336 | — | — |
| `onePass` | 46/48 | 42/48 | 8,902 | 144,798 | 7,651 | 8,406 | 21/28 | 4 |
| `indexed` | 47/48 | 47/48 | 9,293 | 147,127 | 7,394 | 9,732 | 27/28 | 0 |
| `combined` | 46/48 | 45/48 | 9,218 | 147,370 | 7,333 | 9,658 | 25/28 | 1 |
| `draft` | 45/48 | 44/48 | 9,050 | 148,762 | 7,586 | 8,510 | 25/28 | 0 |

**Isolating answer effort.** The `combined` and `draft` policies
differ only in the effort on eligible indexed requests. These costs
are already included in the file table, not additional requests.

| Indexed requests | Count | Reasoning tokens | Request P90 (ms) | Full-turn P90 (ms) | Exact | Strict |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| All, `indexed` | 28 | 6,833 | 2,243 | 9,566 | 28/28 | 28/28 |
| All, `combined` | 28 | 6,623 | 1,862 | 9,300 | 26/28 | 25/28 |
| All, `draft` | 28 | 5,566 | 1,638 | 8,889 | 26/28 | 26/28 |
| Shared IDs, `indexed` | 20 | 5,657 | 2,243 | 9,566 | 20/20 | 20/20 |
| Shared IDs, `combined` | 20 | 5,343 | 1,862 | 9,300 | 20/20 | 19/20 |
| Shared IDs, `draft` | 20 | 4,622 | 1,638 | 8,806 | 18/20 | 18/20 |

- All 28 eligible requests switched from `high` to `low`. Reasoning
  fell 15.96% and request P90 fell 12.03%, but only 13 of 28 requests
  finished sooner. Total file tokens rose 0.94% against `combined`:
  2,157 more input tokens outweighed 765 fewer output tokens.
  The 28 lookups saved 1,129 tokens, but the 20 other file turns
  used 2,521 more. The latter had two more requests, one independent
  recheck and one extra tool step. Neither turn used the new effort
  rule. Across all files the candidate still spent **more** last-draft
  reasoning tokens than sequential reads (8,510 versus 6,336).
- All 20 shared-ID turns retained the direction cue. Only 17 candidate
  references could be bound: one malformed citation, one wrong record
  and one omission. The malformed citation and the wrong record both
  accompanied wrong answers. The only successful independent recheck
  was on a non-indexed calculation, not a cited lookup repair.
  Removing one file session at a time moved the shared-ID P90 difference
  against `serial` from −1,667 to +1,061 ms.
- Turn 10 returned no answer text on a single-read follow-up. No index
  was sent; the last request was `medium`. The original driver stopped.
  After a second offline preflight, a local schedule filter continued
  only turns 11–256 at a new session with the same binary, tasks,
  policies and scorer. The 255 recorded rows fail the full-report
  guard. Turn 10 counts as neither exact nor strict; its 2,090 ms
  and 1,793 tokens are included from the original receipts. Even
  excluding its entire five-arm block as a sensitivity check, both
  file and shared-ID phase checks still failed.
- On one text question, all eight attempts reached the 8,192-token
  output limit and made a recovery request. The request-shape check
  withheld strict credit. Keep their answers and times in the table
  but exclude the four affected pairs from matched token totals.
  Including those requests, the native totals across all 56 turns
  per primary arm were 210,590 and 197,796 tokens, respectively.

The low-effort variant did not preserve quality versus the preceding
combination. The local index alone had the most strict file passes
on this panel, but this does not qualify it as a new default.

### Waiting for sequential file reads

`--read-wait-study` is a **billable, opt-in** comparison. It keeps the
previous sequential reader as the primary control. Neither ordinary Auto
nor a manual level starts any preparation by default.

```sh
python3 -IB tools/neverd-harness/tests/ChatEffort.py build-harness/bin/neverd-harness \
  --live morph --study --read-wait-study --paired-rounds 4 \
  --samples read-wait.jsonl
```

**Why start with the first request?** In the preceding indexed-draft
trial, the three slowest turns with overlapping IDs took 28697 ms in
total. Model requests before the draft accounted for 22927 ms (79.89%).
Of that, 17047 ms went into just the first request of each turn,
including 16613 ms before the first observed progress. All subsequent
read requests together took 5880 ms. Across that trial's direct reads,
the median time to first progress was 4671.5 ms on a fresh CLI, 1231 ms
on the next turn in the same CLI and 598 ms for later dependencies within
a turn. These are client observations, not provider queue times.

A separate macOS loopback test reproduced a long synchronous wait
before the first observed socket connection attempt. On that
busy host, the first call to Qt's `post()` returned after a median
6088.5 ms across six fresh processes. A second call in each process,
even with a new network manager, took a median 0 ms at millisecond
resolution. Loading the default TLS configuration first also made
`post()` return quickly, but the load itself took a median 4820 ms.
The test server closed the connection without completing TLS. This
isolates a local cost, not a successful model call or a predicted saving.

**What changes.** The existing version-1 effort budget must opt in with
both `serialRead` and `readPrepareTls` set to `true` and match the
Responses model, route and output cap. At startup of an eligible read-only
HTTPS workspace using Auto, the controller tries to load Qt's local TLS
defaults on a spare worker while the workspace opens. If the pool lacks
capacity, it skips preparation rather than queuing it. The worker takes
no project data or credentials, opens no socket, makes no provider or
tool call and changes no TLS, proxy, account or connection settings.
It does not wait for a prompt, predict a file path or share a connection
across projects. Score the assigned arm even when preparation is skipped
or unfinished. This can only overlap existing work. A long-lived desktop
process may already have paid that cost. Immediate submission may leave
little to overlap. If you close the test workspace without asking a
question, local initialization can still run and delay process exit.

**What stays fixed.** In addition to `serial`, cross two existing
evidence policies with and without local preparation:

| Evidence policy | Normal startup | With preparation |
| --- | --- | --- |
| Directed one-pass citation prompt | `onePass` | `primed` |
| Same prompt plus the full source-key index | `indexed` | `ready` (candidate) |

Neither quick routing nor the lower draft effort is enabled. Preparation
changes no request fields. Each dependent read still requires a distinct
model step, its own call ID and the exact full result in the next
request. There is no speculative read, merged step, inferred target,
weaker citation rule or new judge. Only a proven conflict can trigger
the existing blind recheck. A missing citation is not a verified one.

Use four counterbalanced rounds. Each has 12 file turns (10 sessions
including two follow-ups) across all five arms and two untreated text
tasks across the two main arms. That is **256 user turns**, not 256
distinct questions or 256 model requests. The main comparison is
`serial` vs `ready`; isolate preparation with `indexed` vs `ready` and
`onePass` vs `primed`. Keep the five overlapping lookups per round fixed
regardless of whether a citation or index was actually offered.

**Read the clocks separately.** Keep the original time from submission
to terminal status. Also charge workspace setup, including credential
waits, once on the first turn of each session. Recompute P90 on the sums;
do not add percentiles. For serial reads, `readDispatch` records cumulative
millisecond offsets from the existing request clock: synchronous return
from the POST call (including encoding), first observed Qt
`requestSent` signal and first observed stream progress. Absent signals
stay null, not zero. The old `queueMs` fallback to elapsed request time
when progress was not observed is not a progress signal. Report opening
requests, follow-ups and subsequent dependencies separately. Never call
time between these events pure network or model compute time.

Keep failed attempts in the accuracy, strict-pass and nearest-rank P90
denominators. Compare complete input plus output receipts on matched
pairs and complete five-arm file blocks; do not add cached input or
reasoning twice. Missing evidence, an incorrect record, paired quality
losses or savings that only move the wait before submission veto
promotion. A passing diagnostic alone never changes a saved profile.

#### Measured outcome: keep preparation off

On 2027-01-01 the study ran on macOS with `morph-dsv41flash-1214`,
using the policy from `a8bcc969ac` and the experiment in `07ba2d8ccf`.
Calibration used older tasks offline. On the old panel, the prepared
and unprepared paths produced the same 226 model requests in a loopback
replay. The live panel used 14 new questions in four rounds, not the
calibration questions. All **256** assigned turns completed without
replacement. They made 929 provider requests and consumed 876474 native
tokens (677817 input and 198657 output), including recovery.

**Primary comparison.** Arrows run from `serial` to `ready`. Exact counts
the final answer; strict also requires the prescribed tool sequence,
evidence, citation checks where applicable and a verifiable receipt.
Times are nearest-rank P90 in milliseconds. Setup is charged once per
session in the second timing column. The overlap slice is part of files.

| Sample per arm | Exact | Strict | P90 | P90 with setup | Paired input + output |
| --- | --- | --- | --- | --- | --- |
| All | 41/56 → 50/56 | 40/56 → 48/56 | 27615 → 25960 | 27869 → 26176 | 173482 → 164940 |
| Files | 37/48 → 45/48 | 36/48 → 43/48 | 12034 → 12621 | 12780 → 13561 | 158698 → 150112 |
| Overlapping IDs | 15/20 → 18/20 | 15/20 → 17/20 | 10438 → 11219 | 10761 → 11364 | 65720 → 65492 |

Seven untreated text turns reached the 8192-token output cap and used
the client's recovery path. The extra answer fell outside the accepted
request shape. Keep all seven final answers and times, give no strict
credit and exclude both sides of the affected six pairs **only** from
the paired token comparison. That leaves 50 pairs, including all 48 file
pairs. Including recovery on all 56 turns per arm, provider totals were
222999 → 211694 tokens. A lower pooled P90 does not show a faster reader:
it moved in opposite directions across rounds, and the file (+4.88%)
and overlap (+7.48%) tails both grew.

**Isolate the preparation step.** File quality covers 48 turns per arm.
Read P90 sums pre-draft read requests within each of 44 direct turns
before ranking; it excludes four turns outside that path, not slow reads
or bad answers. The overlap denominator is always 20. The last column
counts locally confirmed citations out of 28 offers, not merely the
presence of a marker.

| Arm | File exact / strict counts | Overlap exact / strict counts | Read P90, direct / overlap (ms) | Confirmed citations |
| --- | --- | --- | --- | --- |
| `serial` | 37 / 36 | 15 / 15 | 10299 / 9307 | Not offered |
| `onePass` | 47 / 42 | 20 / 17 | 10689 / 10689 | 23/28 |
| `primed` | 46 / 41 | 19 / 18 | 9933 / 11799 | 23/28 |
| `indexed` | 48 / 46 | 20 / 20 | 11180 / 11180 | 28/28 |
| `ready` | 45 / 43 | 18 / 17 | 8781 / 7668 | 23/28 |

- Compared with `serial`, `ready` saved just 17 ms of cumulative direct
  read time (261019 → 261002 ms). Follow-up reads rose from 16774 to
  18477 ms in total. The file strict score gained nine pairs but lost
  two. The overlap P90 was higher in all four rounds.
- Compared with `indexed`, `ready` reduced the file P90 from 14408 to
  12621 ms but lost three strict overlap passes: two wrong answers and
  one correct answer with a wrong record. All 20 directed role cues
  were still offered. For first turns with direct reads, synchronous
  POST return P90 rose from 3412 to 3735 ms. Without the index,
  `onePass` → `primed` moved setup-inclusive file P90 from 13216 to
  13220 ms. The two controls do not show a repeatable startup saving.
- The three slowest overlap turns under `ready` all passed. Read requests
  took 37271 of 48889 ms (76.24%): 23410 ms for the first requests
  and 13861 ms for subsequent reads. Of the first requests, 9715 ms
  elapsed before POST returned, 5885 ms more to observed send, 6158 ms
  more to first progress and 1652 ms after it. Drafts took 11373 ms
  and other work 245 ms. This is a different panel from the 79.89%
  observation, not a paired improvement.

The admission check failed as intended. Host load was high, the panel
was small and the text controls received no intervention. Neither faster
individual stages nor a net quality gain justifies trading away correct
pairs. No default, reasoning level or verification rule changes.

### Comparing DeepSeek pre-compaction policies

`ChatStudies.py` compares foreground only, immediate preparation with
ready-only reuse, and preparation after one idle second. It rotates order
across three synthetic histories (one to three turns, with quiet periods
of 250 ms, 2.5 s and 10 s). The same explicit cut and question are requested
in each arm. The pilot checks actual cuts and histories before pairing.
This is not an automatic compaction test or a production traffic sample.
The separate six-case live gate checks capacity-triggered compaction.

```sh
# Loopback only, including the dialogue holdout.
python3 -IB tools/neverd-harness/tests/ChatStudies.py --self-test build-harness/bin/neverd-harness
# Billable, using the saved Morph Responses credential and synthetic text only.
python3 -IB tools/neverd-harness/tests/ChatStudies.py build-harness/bin/neverd-harness --live morph --samples growth.jsonl
```

First-text and elapsed p95 start at foreground confirmation, after the
pause. Token cost includes history, summary attempts and answers, divided
by unassisted passes. Use `--usd-per-million HIT MISS OUT` only with a
confirmed tariff. Missing receipts, pending previews and unmatched request
counts leave total cost unknown. Cancelled previews and measured reuse are
counted separately. The pilot does not turn on background spending.

To opt into speculative spending, start the standalone runtime with
`NEVERD_HARNESS_PREVIEW_SCHEDULE=adaptive`. Unset it to disable. In a
DeepSeek-family plain main or side chat, two consecutive measured answers
on the same profile provide growth and the previous user pause. A candidate
is considered only if one more such increment reaches the existing soft
threshold and the pause covered the last summary latency (answer latency
until a summary is measured). Inspect `previewForecast` in context usage.
Only a saved, active, unqueued chat may start work. Switching profiles,
editing or reopening resets the forecast. Existing prefix/source checks
still govern reuse. A failed or unfinished candidate never asks the next
turn to wait, even with bounded join configured. This option is off by
default and the fixed release cohorts do not inherit it.

For a separate study add `--include-adaptive` to `ChatStudies.py`. It adds
the adaptive arm and paces prior turns equally across arms in live runs.
Compare first visible text P95, unassisted correctness, `previewHit`,
`discardedSummaryCost` and priced POST coverage together. The synthetic
loopback suite checks decisions, not provider latency or savings.

For **automatic** compaction use the separate paired experiment:

```sh
python3 -IB tools/neverd-harness/tests/ChatAutomatic.py --self-test build-harness/bin/neverd-harness
# Billable, same saved Morph Responses profile; a new output file is required.
python3 -IB tools/neverd-harness/tests/ChatAutomatic.py build-harness/bin/neverd-harness --live morph --samples automatic.jsonl
# Separate opt-in campaigns. Each sends billable synthetic public text.
python3 -IB tools/neverd-harness/tests/ChatAutomatic.py build-harness/bin/neverd-harness --live morph --include-bounded --samples three-arms.jsonl
python3 -IB tools/neverd-harness/tests/ChatDeepSeek.py build-harness/bin/neverd-harness --live morph --samples crossover.jsonl
```

Both arms send a normal question after a fixed public transcript, with
12,288 context tokens and a 1,024 output reserve. Only one arm asks to
prepare a candidate. No arm requests a manual cut. Check the capacity
event (or a prepared commit), the actual boundary, answer, corrected
value, first-text time and foreground summary wait. The four live pairs
exercise arrival at 3 s, a correction at 250 ms, cancelling preparation
at 250 ms and a 30 s pause. The observed state at arrival can differ
from the intended timing. Only loopback changes endpoints or models.
It also compares two large incoming questions: a single earlier excerpt
still fits in the reserved user share, but a second earlier exchange
changes the retained cut and invalidates the preview. Include cancelled attempts in
usage accounting; unknown charges never mean free. This small pilot is
descriptive and does not change the default policy.

The optional third arm waits only for a matching in-flight preview and
uses the existing bounded wait. Cache bands use the first request of
each trial, not its repeat number. Cancelled and unused preparations
can overlap; they are not added together as independent charges.
Incomplete usage never establishes savings. The crossover keeps both
128 and 512 output caps fixed through automatic compaction, recovery,
a queued question and reopening. Judge receipts are itemized separately.

### Tracking a correction across compaction

For the public probes, inspect `compactionQuality` on each automatic trial,
on the primary turn of the text-quality compaction check, or on a compact
step of the bilingual dialogue trace. For example, after the automatic run:

```sh
python3 -c 'import json,sys
for line in sys.stdin:
    row = json.loads(line)
    print(row["case"], row["product"], row["compactionQuality"])' < automatic.jsonl
```

- `link: verified` means the committed checkpoint matched the saved state
  and appeared at the start of the public history on every answer attempt
  after that commit, with the intended question last. An abandoned preview
  does not count. Suffix requests have separate history checks. A missing
  receipt, including an old sample, is unknown, not evidence of loss.
- When scoring a saved campaign or an automatic policy pair, the scorer
  rechecks the link, digest format, source, answer request count and
  correction signals. Missing or inconsistent receipts cannot qualify
  even if the stored answer passed. `compactionEvidence` reports link status
  separately. Automatic comparisons exclude unqualified samples from the
  count of correct answers used to compute cost, without editing the input.
- Before a discretionary DeepSeek summary, if the full measured request
  fits, all turns are retained intact, no earlier checkpoint needs work
  and even the minimum checkpoint cannot shrink the request enough,
  Harness keeps the history without a summary POST. A retained request
  or excerpt without its answer is not an intact turn.
  A prepared summary must match the source, prefix and retained cut before
  adding short public answers. The final combined input is checked again.
- Accepted foreground segments record UTF-16 ranges and distinct literal
  fact counts (incoming, added, carried and dropped), not per-fact text or
  fingerprints. The synthetic correction report checks the replacement
  chain and installed checkpoint and reports old/new signals per segment.
  A literal change is not proof of a semantic loss. A prepared summary has
  a separate ledger, not a fabricated foreground trace. Estimated input
  reduction is not a billing result. Cache bands include failed, cancelled,
  preparatory, routing and retry spend; absent receipts are not free.

- `origin` distinguishes manual, foreground and reused preparation.
  `summary`, `retained`, `incoming` and `answer` track exact old/new literals
  in different places. `previous` means only the old value occurred;
  `current` means only its replacement. `both` and `neither` do not establish
  which value the model considered active. `answerCorrect` checks the whole
  expected answer, independently of these mentions.
- The automatic and dialogue reports group answer outcomes by verified
  summary. A new correction in the incoming question is counted separately:
  an earlier summary could not know it. For the bus task, a current-only
  checkpoint and an old time in the reply differ from an old-only checkpoint
  and a correct reply recovered from the retained request. Neither proves
  why the model chose an answer. Inspect the history checks separately.
- Receipts contain labels, counts and a checkpoint digest, not the checkpoint
  text or model reasoning. This adds no model calls, changes no public task,
  never rewrites a reply and does not assign truth to arbitrary user chats.
  `NeverDHarness.ChatCompactionQuality` checks 86 cases: 40 automatic
  trials across the Morph and DeepSeek route matrix, 16 bilingual timetable
  trials and 30 receipt, boundary and legacy controls.

### Other checks

`deepSeekCompressionMeasurements` in the model tests compares four fixed
text samples against counts from the [V4.1 Flash tokenizer](https://huggingface.co/deepseek-ai/DeepSeek-V4.1-Flash/blob/main/tokenizer.json).
It measures the incremental JSON input estimate, not a billable chat template.
Errors ranged from −5.4% (mixed text) to +51.9% (Chinese). This is not
evidence for raising the trigger: at a 1,048,576-token window and a 256,000
output reserve it stays at 634,060. Cache comparisons in replays use
synthetic counters and do not measure a production hit rate.

Orchestration tests cover ordinary runs exceeding four million tokens,
independent tasks with and without an object, five requests sharing two
subtask slots, out-of-order completion, queued cancellation, continued
tool use beyond the former 32-call limit, compatibility with obsolete `maxSteps`
settings, and preservation of completed tool results after interruption.
The `NeverDHarness.subagent_threads` loopback test checks the history sent
by all three protocols, separate main and side threads, and recovery across
process exits both before the first reply and after a report write.
`NeverDHarness.expert_questions` exercises direct questions, targeted updates,
queue and running limits, result joins, interruption, answer paging, chat
isolation and reopening through the real CLI with a loopback model.
`NeverDHarness.expert_team` exercises the real CLI and local scripts, including
parallel workers, foreground independence, queued cancellation, same-name
rework, file conflicts, forged model claims and interrupted jobs.
`NeverDHarness.expert_batch` checks multi-file conversions, per-failure
dispatch, same-expert retries, full replay, held-out reuse, rollback,
mutation detection and crash recovery in disposable projects.
`NeverDHarness.expert_series` checks ordered cumulative releases, separate
histories across interleaved jobs, shared limits, reply cutoffs and
late qualification failures that return to the original expert.
`NeverDHarness.expert_crash` kills the runtime during local operations,
checks the exact script sequence and refuses an ambiguous provider retry.
`NeverDHarness.fork_thread` verifies the cut, selection, isolation and
reopening after source deletion. These tests use temporary projects and loopback
model fixtures; no provider credentials are required.
Tests cover bounded cross-object reads and ordering barriers between groups.
Audit-write failure prevents
the next invocation even when a concurrent batch is being admitted.

On 2026-11-08, the configured Responses model answered a Windows-message research
planning question in 8.72 seconds (two model requests, no object delegation). A
subsequent read-only check of `user32!GetMessageW` to
`win32u!NtUserGetMessage` completed in 43.70 seconds, with both object analysts
starting together, 14 model requests and 19 tool calls without tool errors. This
qualification established only that bounded static chain. These timings
describe the earlier qualification build. Ordinary questions now track usage
without a cumulative token or request count limit. Explicit goals retain their
configured budgets.

`NeverDHarness.Workspace` covers Unicode/space-containing paths, project reopen
and relocation, independent per-project object IDs, export/import provenance,
deduplication, mismatched-file and conflicting-record refusal, and malformed
project admission. Native window captures verify QML startup and rendering.
`NeverDHarness.Appearance` exercises the export menu and both chat composers
against the CLI. `NeverDHarness.ScaledForm` repeats the model settings test
with the software renderer at 2×, checking that the field reached by keyboard
focus is painted at its actual position after scrolling.
`NeverDHarness.Interactions` checks transcript contents,
running and archived conversations, and typed paths that already exist.
`NeverDHarness.WindowFrame` checks the absence of a native caption while retaining
the OS resize style, edge/corner hit tests (including maximized edges), and actual
maximize/restore/minimize transitions on Windows.
`NeverDHarness.Models` checks fragmented SSE, complete tool arguments, provider
continuations, encrypted credential round trips, actual local HTTP through NPH,
context persistence, cancellation and cross-project asynchronous updates. It also
forces pre-turn and in-task compaction, bounded summary requests, failed/empty
and cancelled summaries, checkpoint resume, whole tool-batch boundaries, native
prefix reuse, rejection of checkpoint tool calls and provider/cache token
accounting. `NeverDHarness.Markdown` exercises real document
structure, tables, code copying, incomplete fences and literal HTML/image labels.
`NeverDHarness.Offline` listens on a local port and checks that a label whose
text names an image there makes a connection under Qt's defaults, none as
plain text, and none in an engine with the window's network access.
`NeverDHarnessLiveRunner` is an explicit integration-test executable (not installed
with the product). It reads JSON from stdin so credentials need not be placed in
command-line arguments or fixture files. It drives the same controller and
runtime as the GUI. `tests/fixtures/message_codec.c` supplies a small PE library
with checkable parser/checksum semantics for real ND/model acceptance.
For a one-shot model/tool check, send `ephemeral: true` plus `model`,
`apiKey`, `binary`, `worker`, `prompt` and `output` on stdin. Use `mcp` instead
of `worker` to check an external provider. Optional `eager: true` sends all
tool definitions immediately. This mode uses the production `ResearchRuntime`
with a temporary project, without updating credentials or desktop settings.
The output includes the answer and tool execution previews; use disposable
fixtures since the selected model provider receives the evidence.

Workspace tests additionally cover bundle/helper discovery, executable admission,
foreign absolute-path preservation, and hash-checked object relocation while
switching projects. Credential tests cover deferred settings commit, reload and
failed-commit cleanup. On macOS/Linux, native keyring integration tests require
an unlocked test-user keyring and explicit `NEVERD_HARNESS_KEYRING_TESTS=1`; otherwise
only those native integration cases are skipped. They use synthetic secrets and
remove their own UUID entries, including after assertion failures.

Windows is the initially exercised platform; macOS/Linux packaging and
compositor behavior need native verification before release claims.

### Live qualification, 2026-11-07

DeepSeek's authenticated model listing confirmed `deepseek-flash` as
DeepSeek-V4.1-Flash. Real runs used the compiled `message_codec.dll` fixture,
without giving the model its source or executing the DLL:

| Protocol | Task | Observed run time | Result |
|---|---|---:|---|
| Responses | Packet parser, independent checksum subtask, saved reports and project summary | 151.89 s | Completed; 3 agent contexts, no tool errors |
| Messages | Checksum analysis through the object analyst and ND | 64.34 s | Completed; no tool errors |
| Chat Completions | Checksum analysis through the object analyst and ND | 58.20 s | Completed; no tool errors |

These are different tasks, not a controlled performance comparison. All three
use DeepSeek's compatible endpoints; live OpenAI/Anthropic accounts have not
been qualified. The run logs and generated reports were kept with the author's
qualification records. Checksum arithmetic, zero-length
behavior, five error categories and successful returns 1/2 match the fixture.
The reports' inferred business names (for example calling byte 2 a version)
are not established by the machine code. Model/tool round trips remain more
numerous than necessary; this qualification establishes a working analysis
path, not optimal agent efficiency.

The runs exposed and corrected two adapter/host issues: ND arguments were
double-encoded as JSON strings, causing repeated type errors, and long report
text hit an undisclosed 4096-unit host limit. ND arguments now travel as native
objects and text bounds are explicit. Output truncation also preserves its
reason and usage, with no partial tool dispatch.

The local Chinese-MSVC/CMake/Ninja setup additionally exhibited zero recorded
header dependencies (`ninja -t deps`), allowing old object layouts to survive
header edits. A complete fresh build removed the observed access violation and
passed the 17 focused Harness/Tools checks. Header dependency tracking in that
local toolchain still needs repair; use a complete rebuild for header changes,
and do not treat a no-op incremental build there as verification. The delivered
executable was checked byte-for-byte against the freshly built executable.

The 2026-11-07 Markdown/context build uses the Visual Studio 2022 generator
instead of that Ninja configuration. With a multi-config build, pass
`--config Release` to `scripts/build.py` and `cmake --install`.

### Context compaction acceptance (2026-11-07)

An isolated copy of the earlier `message_codec.dll` analysis was replayed through
DeepSeek Flash with a deliberately smaller 20,000-token context and 2,048-token
output reserve. Automatic compaction reduced the local input estimate from
16,390 to 2,465 tokens. Two bounded summary requests and one ordinary continuation
completed in 22.7 seconds, with no tool calls or repeated binary analysis.
The result retained the object hash, `ValidatePacket @0x180001030`, the conditions
for -4/-5, unconfirmed business fields and the existing report path. The final
provider reported 2,041 input + 851 output tokens; these are distinct from the
before/after local estimates. This checks useful continuation, not mathematically
lossless summarization. Original transcripts remain available for verification.

The regular user's DeepSeek context setting remains unchanged; only this
acceptance project used the small test window.

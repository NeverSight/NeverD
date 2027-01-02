**Languages**: [English](gui.md) | [简体中文](zh-CN/gui.md) | [繁體中文](zh-TW/gui.md) | [日本語](ja/gui.md) | [한국어](ko/gui.md) | [Français](fr/gui.md) | [Deutsch](de/gui.md) | [Español](es/gui.md) | [Italiano](it/gui.md) | [Русский](ru/gui.md) | [العربية](ar/gui.md)

# NeverD desktop workbench

The desktop workbench is a Qt Widgets application with separate
`neverd-worker` processes for browsing and expensive analysis views. It starts
in the classic interactive disassembler layout and keeps that layout's window
names, menus and default shortcuts, so
existing muscle memory carries over. Colors build on Visual Studio Code Dark+
(default), Light+ and high contrast themes, and most icons are Codicons, the
Visual Studio Code icons (CC BY 4.0, credited in *About NeverD*), each painted
in one solid color for its kind of command that suits the theme; operand
formats are outlines of JetBrains Mono NL; the control chrome, quick start
glyphs and the logo are NeverD's. The
workers link the same `libneverd` shared library as the CLI through its public C
ABI: analysis, function discovery and decompilation stay in that library, and Qt
owns presentation and request coordination. Source and graph requests use a
disposable read-only worker, so a long decompile does not hold up uncached
function-list pages or disassembly requests. The GUI executable does not link
LLVM or the CLI, and no model service is needed to browse binaries.

## Build

The normal engine/CLI configuration is unchanged. Qt is optional and is searched
only when `NEVERD_BUILD_GUI=ON`. To add the workbench to an engine build, use:

```sh
cmake -S . -B build -DNEVERD_BUILD_GUI=ON -DCMAKE_PREFIX_PATH=/path/to/Qt/6.12.0/platform
python3 scripts/build.py build --target neverd neverd-gui
```

For fast desktop development, build against a matching existing shared engine:

```sh
cmake -S tools/neverd-gui -B build-gui -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH=/path/to/Qt/6.12.0/platform \
  -DNEVERD_ENGINE_LIBRARY=/path/to/libneverd.so
python3 scripts/build.py build-gui
ctest --test-dir build-gui --output-on-failure
```

| Use | Command line (CLI) | GUI |
| --- | --- | --- |
| Analyze a binary | `neverd` | `neverd-gui` |
| Work with Harness projects | `neverd-harness` | `neverd-harness-gui` |

Short commands in `bin/`: `nd` and `nd-gui` for NeverD, `ndh` and `ndh-gui` for
Harness (CLI and GUI, respectively). Windows uses `.cmd` launchers, macOS
uses scripts for GUI shortcuts, and other shortcuts are relative symlinks. Configure with
`-DNEVERD_COMMAND_ALIASES=OFF` to omit them.

Windows adds `.exe` to the full names in the table. You can run the CLI programs
from a terminal, script or another process.
On macOS, open `bin/neverd-gui.app` or `bin/neverd-harness-gui.app`
in the build directory. To pass a file from Terminal, run
`open build-gui/bin/neverd-gui.app --args FILE`.
The two public command-line programs are `bin/neverd` and `bin/neverd-harness`.
The development bundle uses the matching `bin/neverd-worker`. Finder shows
one application each for Workbench and Harness, both with the NeverD icon.
Open the packaged `NeverD.app` or `NeverD Harness.app` at the root of the
distribution. The two CLI commands are in its `bin/` directory.
The portable macOS app carries its worker inside the bundle.

Windows ships a ZIP and Linux a tar.xz archive. Extract the whole directory
and open the Qt program from its `bin/` directory. Debian and Ubuntu also
support an optional `.deb`, and Arch Linux a native `.pkg.tar.zst`.
On Windows, Explorer reads the icon embedded in each GUI executable. On Linux,
run `build-gui/bin/neverd-gui FILE` or use the installed desktop entry. The
install registers icons for the `neverd-gui` and `neverd-harness-gui` filenames in
the shared MIME database and icon theme. For a private prefix, its `bin` must
be on `PATH` for menu launches and its `share` on `XDG_DATA_DIRS` for desktop
integration. GNOME Files can also show the icon on a local build when its
per-user file metadata service is available.

Requires C++20, CMake 3.24+, Qt 6.12+ Core, Gui, Widgets, Network, Svg, Sql
(with its SQLite driver), Concurrent and LinguistTools, the GuiPrivate and
WidgetsPrivate headers for the pinned KDDockWidgets frontend (Qt Test for
tests), and Python 3.10+ for tests and the MCP adapter. The first configure
downloads nlohmann/json 3.11.3 and KDDockWidgets 2.4.1 using pinned SHA-256
digests. Desktop CI pins Qt 6.12.0. See the [packaging guide](../tools/neverd-gui/PACKAGING.md#qt-baseline)
for the required security patches and matching license catalog before distribution.
Ship the exact Qt build used to compile its private headers. On Windows
set `NEVERD_ENGINE_LIBRARY` to the runtime DLL and `NEVERD_ENGINE_IMPLIB` to its
matching import `.lib`; make runtime dependencies available alongside the
worker.

Open a binary or a project with **File → Open**, or drag it from the system
file manager onto Quick Start, the workbench or a floating view. A folder,
a pair of binaries or saved reports can open a [review tab](#layout) instead.
Drops leave the originals in place. Web URLs are not accepted.

Drag a [Lua](lua-recovery.md), [Java](jvm-recovery.md) or
[Python](python-recovery.md) file onto Quick Start or the workbench. For a JAR
or Python package, choose a member above the listing. Select a function on the
left to read the original VM instructions in **Bytecode** and the recovered
body in **Pseudocode**. Where the reader supplies a line mapping, selecting a
line in either pane follows it in the other. Source files open as written,
without invented bytecode. Closing the document restores the native layout.

Open a [WebAssembly](wasm.md) binary module, a [.NET CLI](cil.md) assembly
or a local Web source file the same way. There is no separate viewer.
Choose a Wasm function or managed method to compare its original instructions
with recovered **C**, not reconstructed C#. A method the engine could not
recover keeps its diagnostic rather than borrowing another method's code.
A native DLL still opens as a native image.

For Web files the middle pane shows the original UTF-8 text, not invented
instructions. The right pane shows the selected section. The offline Web
reader can identify top-level JavaScript functions and inline HTML scripts.
For `.js`, it tries the ES module grammar if the classic script parse rejects
the syntax. Both panes keep the original line numbers. The right starts on
the first section; select the filename to see the whole file. Without a
usable parse the full file stays readable. Supported suffixes:
`.js`, `.mjs`, `.cjs`, `.html`, `.htm`, `.css`, `.jsx` and `.tsx`. The
reader does not fetch scripts, open URLs or run the page.

Press `G` in either pane to jump to a number in its gutter. Enter a displayed
line number for source, including the original line number in a Web section.
For VM instructions, enter an exact decimal PC in the current function. A
gap between instructions is not a destination. Use `Ctrl+P` to filter
functions, browse with the arrow keys and press Enter to open the selection.
Use `Ctrl+F` in the function list to filter names, or in a code pane to
search its text. Back and Forward restore both cursors, even across
members of the same JAR or Python package. If a member can no longer
be verified, the current view and history stay in place.

Opening a code citation raises just the target tab or floating pane.
If only source or only instructions are available, the workbench chat
uses the position in that pane.

With the workbench chat plugin enabled, review the current member, function
and line in the input chip. Remove the chip to omit that selection. Select a
citation to preview it without leaving chat, then **Open in workbench** to
reveal the cited line. Reopening chat restores the draft.

**File → New instance** starts another workbench, a process of its own with its
own worker from the same path, as IDA's command does. It starts as a start
without a file does, with Quick Start unless **Display at startup** is off, and
leaves this window and its program as they are. Closing either workbench leaves
the other running. A file another workbench has open does not open again, since
its writer lock keeps it to one workbench; **Output** says that it may be open
elsewhere, and a database is refused before anything is unpacked over the other
workbench's unsaved edits. With unsaved edits of its own, a workbench refuses
such a file before it asks to save or discard them, and keeps its program. A
binary and a database packed from it are separate copies with locks of their
own, so two workbenches can have one each; **File → Save** asks before it replaces
what another wrote into the database.

By default, **File → Open**, the File menu's recent list and a drop open
a second program in its own workbench.
As in IDA with its default `OPEN_IDB_IN_NEW_WINDOW`, the first workbench stays
as it is, unsaved edits included. For **File → Open** and a drop, the new
workbench asks how to load the file and closes if you decline
(`neverd-gui --ask-loader FILE`). A file another workbench has
open brings that workbench to the front instead of starting one that could not
have it, and the program this workbench has reopens here. **File → Quick start**
over the workbench replaces the program here, asking first about unsaved changes,
as IDA's does. **Open other files in a new instance** in **Options → General** turns
this off, and these then replace the program here too.

**Options → General → Automatically apply bundled signatures when opening a file**
is off by default. When enabled, each open uses [automatic selection](signature-selection.md)
from `signature/` beside the workbench or the `.app`, then
`NEVERD_SIGNATURE_DIR`. Only signed macOS releases fall back to Application
Support. Output reports byte matches or a warning if the tree could not
be loaded. This does
not change the current image or disable manual signature loading.

**File → Load file → Apply bundled signatures** applies that same tree to the
open image at once, without asking for a directory. The Functions window's
context menu offers it too, on a row or below the rows. Output names the tree,
then the byte matches. A build without the `signatures` submodule stages
no tree. If the library is missing, **Download signatures** shows the
destination before making any request: `bin/signature/` in a local build
or user Application Support in a certificate-signed macOS release.

The same window follows release discovery, checksum lookup, download and
installation. A known size shows bytes and a percentage, an unknown size
only the bytes received. **Cancel** or Esc discards an incomplete transfer.
Once extraction starts, **Run in background** lets the installation finish
without blocking the workbench. A file opened meanwhile does not inherit
the previous file's apply request. On failure, **Retry** starts a fresh download.
**Signature directory...** still applies any other tree.

When a PE capture omits its trailing TLS or certificate data, the loader
reports the unavailable metadata. The original header bytes remain available
in the hex view. TLS uses an image RVA and the certificate uses a file offset.
PE browsing tolerates complete legacy relocation layouts and reports unusable
entry/import metadata in **Output**. An unknown entry opens at a mapped code
region for browsing; this does not reconstruct the program's OEP. Invalid import
bindings remain unknown, and fixed-image semantic checks retain their stricter
requirements. Truncated or unmappable image structures can still prevent loading.

Local file paths passed between the GUI, worker, CLI and C ABI use UTF-8 on
all platforms. Windows paths are converted to native filesystem paths before
loading binaries, companion PDB/MAP files, signatures and project sidecars.
Chinese names, spaces and other Unicode characters are supported without
changing the Windows system code page.

Menus, tabs, lists, buttons and labels use bundled Noto families. Code views
and Output use bundled JetBrains Mono NL at the same reading size. Both start
from the desktop's interface font size. The Windows workbench uses at least
13 logical pixels, Noto Sans SemiBold for Latin interface text and JetBrains
Mono NL Bold for code. Qt builds with FreeType use grayscale rendering on
Windows. An explicit Qt platform selection takes precedence.
Qt applies the screen's high-DPI scaling once. For Simplified Chinese,
Traditional Chinese, Japanese and Korean, the interface language selects
the bundled letterforms and punctuation. Dates and numbers still follow
the desktop locale.

A saved code font overrides the default. Start `neverd-gui --default-code-font`
to try the bundled face for one session without changing your saved choice.
In **Options → Font**, choose **Restore Defaults** to preview the default.
Choose **OK** to save it or **Cancel** to keep your previous font.
At large sizes the preview gives the instruction and its operands priority
over the bytes and address. Text fields follow the chosen family at the
normal reading size.
Reset font size restores the workbench's reading size and keeps the chosen
family and style. Zoom preserves fractional point sizes and accepts fonts
specified in logical pixels.

Disassembly and source views preserve small wheel and trackpad movements,
including horizontal scrolling in source views. Control plus the wheel changes
the code font (Command on macOS); precision events accumulate until a font
point is reached, and empty gesture begin/end events do not change the size.
Menus and context menus show their action icons on every platform, including
macOS, where Qt otherwise hides them by default.
Menus taller than the screen's available area stay in a single column on all
desktop platforms. Use the arrows at the top and bottom or the mouse wheel to
scroll; keyboard navigation also brings offscreen commands into view.

In Pseudocode and the other code windows, the first level of the context
menu keeps jumps, rename, type, comment, bookmark and clipboard commands
within one click. **Cross references** groups the three reference commands
(`X`, `Ctrl+X`, `Ctrl+J`). **Functions** holds the current function's
properties, stack variables and deletion, separate from everyday edits.
**Variables and calls** and **Optimization** appear only where applicable.
**View** holds synchronization, folding, view changes and the font.
**Copy address** uses the `0x` icon to distinguish it from **Copy**.
The shortcuts and the disassembly's menu order are unchanged.

Double-clicking a function name in a code view follows it in that same window,
keeping its C or LLVM C representation even when the window is locked. Back and
forward navigation also stays in the active code window and returns it to where
it left, as Hex-Rays' Esc does: Back from the function puts the cursor on the
name that was double-clicked, with the view scrolled as it was, and Forward
returns to the place the function was left; within a function the cursor goes
to the row of the place it returns to. As in IDA, each jump adds one stop to
the history, and the stop follows the cursor: clicks and keys after a jump, in
the code or the disassembly, add none, so Back returns to where the jump began
and Forward to where the user left. The arrow beside the Back or Forward
toolbar button lists the stops it reaches, nearest first, as IDA's does: each
names its place, `main+1DA (2A2A)` or a segment and address outside a
function, then the instruction or data the listing shows there. With a code
window in focus, a stop it left names the line Back returns it to, numbered as
its margin numbers it: `main:83 (2A2A)`. Picking one goes that many steps at
once, and the stops on both sides stay. Imports and
global objects continue to open at their addresses in the disassembly or hex
view. In pseudocode, if a name or number has no matching symbol, double-clicking
it or pressing X adds no error to the Output window. The Jump dialog (G) still
reports unknown names.
Double-clicking a goto's label (`goto L_14024FAB5;`) moves the cursor to the
label and the disassembly to the block it labels, as IDA's labels do; Back
returns to the goto. Pseudocode and C name a label after its block's address,
so the label's row maps to that block: clicking it, or Tab, goes there too.
Cross references to a goto label use that same block address, from either
the goto or its definition, without looking up the label as an image symbol.
LLVM C numbers its labels, which name no address. In both HighC and LLVM C,
double-click a stack member such as `var_m32` to go to the instruction using
it, or its first mapped use from the declaration. The code stays in place.
With **Stack layout** on, double-click the HighC record (`frame_140003FE0`),
`stack_storage`, `frame_base` or the LLVM C storage name (`frame0`) to go to
the function entry.

In **Assembly only**, a direct branch to a verified instruction in this
listing names a local label, such as loc_11EC5. Double-click the reference
or press Enter on it to go to the definition. Back returns to the branch.
Copying the function includes the definitions. A selection copies only the
selected text. GNU templates use local names starting with .L. Rust uses
directional numeric labels with the address name in a comment. Indirect
jumps, calls, constants and unverified targets keep their operands.

The worker can also be built without Qt, either with `NEVERD_BUILD_WORKER=ON` in
the root build or by configuring `tools/neverd-worker` standalone. The shipped
worker never links the test engine.

## Layout

Choose **View → Review tools** in the workbench. From Quick Start, choose
**Go** or press **Esc** to enter the workbench without opening a file.
Each tool opens a dockable tab without replacing the current program.
Close the tab to hide it and use the same menu to return.

By default, local drops on Quick Start or the workbench open these tabs:

- If there is no open target, a folder or a single `.o`, `.obj`, `.a` or
  `.lib` opens **Object Inspector**. Use **File → Open** to load an object
  as a program instead.
- **Offline package review** previews `package.json`, `package-lock.json`,
  `npm-shrinkwrap.json` and tar, tgz or zip packages. A `.ndreview` file
  loads a journal without applying it.
- Two distinct binaries or object files open the
  [Binary comparison](binary-diff.md) tab (**Compare binaries** in the menu).
  **Primary** and **Secondary** follow drop order. You can also drop a file
  on either field. Check both before choosing **Compare**.
- One or more `.nddiff` reports go to the
  [Version comparison graph](binary-diff-lineage.md). A `.ndlineage` file
  reopens a saved graph. To reopen a report with its original inputs instead,
  drop it directly on **Binary comparison**.

In the workbench tab, capture makes the evidence controls available.
The filename suggests the container or manifest format. Check the selection
before inspecting an archive or assessing a manifest. Previewing a second
package alone does not change the current report.

**Swap sides** exchanges both paths, formats and image bases before a run.
After a binary comparison, select a function pair. The two instruction
listings scroll together. Copy an instruction with the button below its
listing or the Copy shortcut. A check briefly marks the side you copied.
With either listing focused, **F8** and **Shift+F8**
move to the next or previous changed instruction in that pair, wrapping
at the end. For saved reports, **Compare snapshots** shows both sides of the
selected report. **Differences only** hides matching fields on both sides;
the comparison uses full values even for shortened digests. In a package assessment,
select a finding to read **Details** or JSON. Use **Inputs**
to show the original settings again.

After saving the comparison, **Add to version graph** opens the saved revision
in the version tab. It does not submit review drafts.

Review details open in the same comparison tab. Choose **Back** or press
Esc to return one page at a time. A draft stays in memory; going back
does not submit it.

In **Offline package review**, drop a file or folder on the pane, choose
**Capture preview**, then select a manifest/lock file or an
available tar/tgz/zip member, and optionally select captured registry declarations.
For a loose manifest, archive controls stay out of the way. Choose an archive
in **Container** to show **Inspect archive** and **Manifest member**.
In a short window, scroll the form and findings; the review file commands,
**Stop worker** and status stay at the bottom. The filter has a clear button.
Return there does not open the file chooser. When no findings match, the
details clear and **No results** appears over the table. Clear the filter
to see the findings again.
The table keeps evidence, binding, confidence and analyst disposition separate.
Review files contain fixed assertions and opaque IDs; loading previews them and
explicit restoration verifies the whole chain against the same assessment.
Analysis uses the shared C++ backend and never launches the input. See the
[workflow and limits](web-package-review-journal.md).

A start without a file shows the quick start alone: the workbench appears
maximized once you choose how to start, and closing the quick start quits. The
questions asked before a file loads, **Load a new file**, **Symbol table
found**, **Load PDB file** and **DWARF info found**, greet alone too while the
workbench has not shown yet, after the quick start or for a file named on the
command line; the workbench appears as the file starts to load, or when you
cancel the load. A run that captures or measures asks nothing and loads the
symbol table and the debug information that discovery finds. Drag
its window edges or lower-right grip to resize it; the next opening remembers
that size. The action pane stays the same width while the recent files use the
available space. Its side pane holds the ways to start: **New** (N) asks for a
file to disassemble over the quick start, which stays if you cancel, **Go** (G)
or Escape works on your own and **Previous** (P) loads the selected recent
file. The shaded action with a filled shortcut key shows what Enter will do.
Pointing at another action does not move the filled key. A thin outline
shows keyboard focus. In high contrast it sits inside the selected row.
In Dark+ and Light+, the line icons distinguish **New**
(green), **Go** (blue) and **Previous** (apricot). Hover over an action
or focus it with the keyboard to emphasize its shortcut. Each recent file shows its
name above the folder and last-opened time. The folded page shows a label
as well as a color: for example, orange ELF, blue PE or teal BIN. Quick
start checks for a project or a known file header. The icons next to paths
in the **File** menu and the file picker are hints based on the filename
extension, not format checks. Long names in Quick start retain both ends;
hovering shows the full path and time. The count beside **Recent files**
includes missing entries. Select a file marked **Missing** to reveal
**Choose file…** (an open folder when space is tight). Activating a path that
is still missing also opens the file picker. Cancel keeps the selection; choosing
another file opens it as **New** without rewriting the old entry. Delete or
**Remove from list** forgets a single path. To clear the list, right-click
a file, empty space in the list, the **Recent files** heading or **Previous**,
then choose **Clear history**. Only a file row offers actions on that file.
Confirm to forget recent paths and opening times. **Cancel** is the default:
pressing Enter or Esc when the question opens keeps the list. Files on disk
and the separate jump history are unaffected.
When the list is empty, Enter chooses **New**. The Enter hint marks the
default action; hovering over another action does not move it. Drag files
over Quick Start to see where they will open. **Display at startup** decides
whether the next start shows it again; **File → Quick start** shows it any
time, restoring the existing Quick Start window if one is already open.
Quick Start can be minimized and restored from the macOS Dock, and system Quit
remains available while it is minimized. Reopening Quick Start over an already
visible workbench preserves the workbench's size and window state.

Without an open file, **NeverD View-A** stays blank. Choose **File → Open**,
use the folder button on the toolbar or drop a file onto the view. The File
menu shortens long recent paths from the left; hover for the full path.

**Help → Check for Updates…** asks whether a newer NeverD release is
available. **Help → About NeverD** opens over the main workbench window,
even when a floating pane has focus. It offers the same update check and lists
the release identity, short commit, Qt runtime and build architecture above the
license and credits. Select text in a build line to copy it. With no
selection, **Ctrl+C** (**⌘C** on macOS) copies those lines without the open
file, paths or machine name.

**Options → General → Updates** turns the startup check on or off and
chooses the Stable or Nightly channel. Nightly is the default unless the
install is stamped `stable` or Stable is requested. The startup check never
downloads a package. When a newer release is found, the status bar shows
**Update available**; click it or tab to it and press Space to open
**Software Update**. Short release notes expand to fit their wrapped lines.
Longer notes scroll independently so the actions stay within reach.
Development builds leave the startup check off.

The command line uses the same check: `neverd --check-update` or
`neverd update --check` prints the current release identity, install mode,
channel and whether a newer release is available. `neverd update` downloads
the matching archive into the user update directory, verifies `SHA256SUMS`,
and then follows the detected install mode. `--channel stable|nightly`
overrides the channel. NeverD Harness reads the same channel, startup-check
and skipped-version settings. **Workspace settings → General → Check for
Updates…** opens Software Update; a title-bar mark appears only after a
newer release is found. In Harness, save a channel change before checking.
Cancelling the settings sheet leaves the saved channel and startup check
unchanged.

**Software Update** downloads the archive that matches this install into the
user NeverD data directory and checks it against `SHA256SUMS`. A signed
macOS `/Applications/NeverD.app` install then opens the verified `.pkg` in
Installer. A portable Windows, Linux or macOS tree waits for the workbench
to exit, swaps the install directory, and relaunches. A Debian or Arch
install shows the downloaded package path and the `sudo apt install` or
`sudo pacman -U` command; **Open Package** opens the file and **Copy
Install Command** briefly shows a check when it copies the command.

Application settings restore the main window's position, size and
maximized state once at startup. F11 full screen lasts for the current run;
restarting returns to the normal or maximized state from before F11, with the
title-bar buttons visible. Older settings saved in full screen also reopen
windowed. Automatic desktop and project restoration arranges the panes within
that window; it does not move, resize, show or
unmaximize it. Detached panes keep their saved positions. **Windows → Load
desktop** explicitly restores the saved window geometry as well.
The workbench opens with the default desktop:

- the title bar the window draws itself, as Visual Studio Code does: the
  application icon, the menus, a command center that names the open file and
  opens the command palette (**Ctrl+Shift+P**), and the minimize, maximize and
  close buttons; the workbench owns this chrome on macOS too;
- the navigation band across the top: the whole address space colored by
  library functions, regular functions, instructions, data, unexplored bytes
  and external symbols. The yellow pointer marks the current position.
  Hover to preview a location without moving there. Short marks above and
  below the strip show the preview, and the matching legend key lights up.
  With room beside the legend, the address stays visible as you drag. The
  segment name gives way before the address does. Hover over a legend key
  to underline the matching ranges. Click or drag anywhere in the strip's
  row, including the space just above and below it;
- **Functions** on the left, paged from the worker so a million functions cost
  only their visible rows. Ordinary functions use a quieter version of the
  tab's cube. A blue import arrow marks a thunk, and a recognized library
  function has a teal name and a library icon. **Names** uses the same
  markings. Only hover and selection shade a row; addresses, lengths and
  symbol types keep the same contrast across kinds.
  The name takes the room the other columns leave, and the list shows
  as many of them as fit without a scroll bar: the start beside the name in
  the dock at its default width, then the length and the segment as it grows.
  The column the list is sorted by stays, and copying a row takes all of its
  columns. Hover over a shortened name for its full spelling and linkage
  name. Other list windows also show the full cell on hover. An empty list
  says "No results" when its filter matches nothing and "No items" otherwise.
  Each row shows the icon of what it is in the first column, as the
  rows of every list do: Names by kind (a function, a library function, an
  import or thunk, data or a string), Strings and Computed strings the string
  icon, Segments, Imports, Exports (an export, or an entry point the loader
  names) and Type libraries theirs, and a list whose rows have no icon of
  their own, such as String references, Cross references, Search results,
  Bookmarks and Patched bytes, its own icon on each row. Next to the teal
  function cubes, imports are blue, exports amber, segments and data cyan,
  and strings orange. String references and Pathfinder are blue. Narrow
  addresses with a segment name keep the last digits visible.
  The same symbols keep their colors in Names and jump
  results. A subview keeps the same symbol in its menu, toolbar and tab.
  In the main and focus toolbars, secondary tools use quieter ink until
  switched on. High contrast keeps the command colors.
  LowIR, MedIR and HighIR tabs use their commands' layer icons.
  In the standard themes, repeated icons, addresses and lengths
  are quieter than names.
  Library functions, thunks and entry points keep their distinctive icons.
  A selected row in a list or table has a cool gray background, stronger
  than hover. The highlight runs through the tree indentation and across
  the columns. Icons keep their colors, including in the Functions pane
  and focus-mode sidebar. High contrast outlines the selection. In lists with
  sortable columns, the sort arrow and its heading identify the active column.
  Only interactive headings respond to hover and press.
- **NeverD View-A** in the center with **Hex View-1**, **Imports** and
  **Exports** as tabs, and the status line under the listing;
- **Output** across the bottom, with a command line for expressions and
  workbench commands. A fresh layout gives it about 16% of the window
  height, within its size limits. Saved layouts keep their pane sizes;
- the status bar with the analysis indicator (a dot beside `AU: idle`, a slim
  progress bar while busy), the search direction and free disk space. The
  file summary at the other end stays visible during temporary messages.
  As the window narrows, the summary drops its icon first, then shortens
  in the middle. Hover for the full text and input path. Hover over free
  space to see which directory it refers to.

In **Output**, click **NeverD** beside the command line to show command
help. In a narrow pane only its terminal icon appears. Select lines in the
log and click **Copy** to copy just that text. A check mark confirms the copy.
**Clear output** clears the log. None of these actions changes the command
you are typing or its history. Press Up to browse previous commands.
The number at the end of the field shows your position. If the pane is too
narrow, hover over the field to see it. Escape or Down past the newest
command restores your draft,
including the cursor and selection. Echoed commands start with
`>`. A warning has an amber triangle and an error a red cross. These marks
stay beside the first line when scrolling horizontally and are not copied
with the text.

Opening a file never blocks the workbench with a wait box. While a file opens
into the empty workbench, a card over **NeverD View-A** names the file, the
current step with the engine's own words for it (for example `Parsing the
format · PE/COFF code literals`), the seconds spent and a slim bar; it takes no
input, a long file name loses its middle rather than its extension, a narrow
window narrows the card, and an open that takes less than half a second never
shows it. The status bar's indicator
follows the same open and then the background analysis: `AU: loading`,
`AU: finding functions`, `AU: indexing references` with a percentage, then
`AU: analysis finished` for a few seconds, and **Output** records how long the
initial analysis took. While busy, the indicator keeps room for its longest
text, so the status texts after it stay in place; a narrow window narrows its
bar before it cuts any text. A bar fills where the worker
reports a fraction, such as hashing a large input or indexing references, and
sweeps a segment where it reports only a step's start and end; both start at the
right in right-to-left languages. A bar animates only while it is on screen and
NeverD is the active application. Without idle-time analysis the indicator stays
idle until a query builds the reference index.

Every window is a dock: drag tabs to split, stack or float them. Rest the
pointer anywhere on a divider to highlight its full length. The line
stays lit as you drag to resize the panes. The current tab shares the
page background. Its title becomes bolder when the pane has focus.
In high contrast, a line across the top marks each group's current tab.
A tab shows its close button while it is current or under the pointer.
Its cross stays centered as you hover and press. A neutral highlight
distinguishes it from the red Close button on a window.
Docking tabs use the same style and close-button dimensions on every
desktop. When tabs get crowded, long titles keep both ends so you can
still tell View-A from View-B. Hover over a shortened title to read it
in full.
Double-click a tab to float it. In **Strings**, double-click a row instead
to jump to its address. Restoring a layout keeps floating sizes independent
of the main window. If an old size exceeds the desktop, the pane opens at
a usable size without resetting your other panes.

Floating windows keep an inner title bar: drag it onto a docking target,
double-click it or click its dock button to return. A floating tab also
offers **Dock back into
main window** in its context menu. On Wayland the outer system title bar moves
the window; use the inner bar to dock it. Menus and view dialogs belong to the
floating window that opened them, and workbench shortcuts remain available.
After docking, keyboard focus belongs to the pane in its new window; a late
activation of the retiring floating caption does not forward focus to its
former layout.
Closing a floating pane and opening it again from the workbench returns it to
the main window, using its last embedded position when available. Selecting an
already open pane keeps its current placement.
Docked windows are one hairline apart; drag the line to resize its neighbors, or double-click
it to share their space evenly. A window narrows to about the width of its tab:
a status line or a row of buttons that no longer fits is cut at the window's
edge. **Graph overview** appears under the function list in graph view, and the
pseudocode and IR windows open beside the disassembly.

Open **Strings**, **Local types**, **Pathfinder** or **Analysis queries**
to add a tab to the disassembly group you were using. If its disassembly
is closed, the workbench reuses another document group instead of adding
rows under Output. Adding a waypoint leaves the source tab in front.

If a saved desktop put **Strings** below the listing, click the Strings
toolbar button or press **Shift+F12**. The first request brings the tab
back into the listing group, even if it was closed when you saved. The
**Windows** menu just switches panes. You can still drag tabs apart.

For side-by-side reading, press **F5** or **Tab** in disassembly. The
first pseudocode or IR document opens to the right, even if the saved
desktop had it below the listing. Further documents share that column.

**Plugin tasks** also opens as a tab. **Search results** opens below
the document so you can follow matches without hiding the listing.
Where the desktop allows it, **Jump anywhere**, **Cross references** and
**Find in view** open over the pane you called them from.

### Workspace layouts

Use **Windows → Workspace layouts** to change the panes without moving or
resizing the main window:

- **Reading** puts Functions beside the listing and hides Output.
- **Type editing** groups Local Types, Type Libraries and the listing as tabs,
  with focus in the type filter.
- **Side by side** pairs the listing with the last code view that has a
  document, or with Hex View if there is none. It does not generate code.
- **Previous layout** swaps the current and previous arrangements. Opening
  another file, loading a desktop or resetting it clears this history.

Use **Save layout as…** to keep a named arrangement across launches. **Save**
becomes available when the name contains more than spaces. **Rename layout**
keeps the old name in view while you edit. Spaces at either end do not count
as a change. Select a saved name to apply it. Hover over a shortened name
to see it in full, including in the rename and delete menus.
The check marks the last choice or save; dragging a pane does not update
that saved copy. Saving under the same name asks you to confirm replacement.
Both replacement and deletion default to **Cancel**. Renaming keeps the
saved arrangement; deleting it leaves the visible panes alone. Layouts do not store a file, cursor or generated text.
In focus mode, saving captures the panes from before focus mode. Switching
layouts leaves focus mode.

**Windows → Save desktop** and **Load desktop** still use the single desktop
that is saved on exit. **Reset desktop** restores the default panes, forgets
closed panes' old positions and returns focus to the disassembly. **Strings**
opens in the same tab group. Press **F5** or **Tab** on a function to open
pseudocode on the right. The first IR pane also opens there. Without a
reset, closing and reopening a pane keeps a split you made by hand.
These commands leave named layouts alone.

## Views

Open [Object Inspector](object-inspector.md) from **View → Review tools**.
The tab follows the current program or script, including when the workbench
restores its layout before the file has finished loading. Closing the file
clears the inspector. Without a project you can drop a file or folder on the
empty tab or use **Inspect object file…** or **Inspect artifact folder…**
in the command palette. The page has no file picker buttons.

Right-click a writable row and choose **Edit value**, double-click it, or
press **F2**. Enter accepts the value in the table; Escape cancels. **Save
As…** writes a validated copy to a new path, never over the source. Enter
header values in decimal or hexadecimal (0x prefix). For a PE with a
certificate table, saving requires confirmation because changing the copy
can invalidate its signature. **Compare with original** opens supported
saved pairs in the workbench without replacing the current target.

In a narrow inspector, commands move below the filter and the page range
stays beside **Previous** and **Next**. Scroll the field table horizontally
to see columns beyond the field name, or drag the divider beside the
structure tree.

**Unwind information** opens with a short status message for the selected
address. A report expands the window to show its sources. Use **Tab** to
move between the read-only sections and scroll each one separately. If just one
source is absent, its section says so alongside the available information.

**Disassembly** is the whole image as one address-ordered listing in the classic
format: segment headers, function headers with their attributes and stack
variables, unwind frame markers, `proc`/`endp`, `loc_` and `locret_` labels,
data items, alignment and cross-reference comments, and the classic instruction
spellings (`jz`, `retn`, `[rbp+var_30]`, sizes only where no operand implies
them), with `segment:address` prefixes and optional opcode bytes (**Options →
General**). The x64 listing uses the shared LowIR stack analysis for each
instruction's entry-SP and frame-pointer coordinates, including noncanonical
prologues and recovered chunks. It names slots through either proven base
(`var_s10`, `[rsp+48h+var_30]`); overwritten or conflicting frame aliases stay
unformatted. Each slot is as wide as its widest observed access. Older engines
and 32-bit code retain the existing bounded listing interpretation.

Press **Shift+V** on an instruction, or right-click it and choose
**Inspect instruction…**, to open the instruction inspector. Its
**Explanation** page says what the instruction does, with examples, from the
[instruction reference](instruction-reference.md). For a native instruction in
a function, **LowIR** lists its bytes and ordered LowIR operations and
**MedIR** the operations of the optimized function that descend from them. The
inspector follows the cursor in its listing or graph. The
[instruction navigation guide](gui-instruction-navigation.md#inspect-one-instruction)
describes execution units, delay slots and the complete JSON report.

In a LowIR or MedIR window, right-click a line and choose **Explain
operation…** (also under **View → Intermediate representations**) to see what
that operation does, with examples, in the interface language; **Help → IR
reference…** browses every operation. The inspector's LowIR and MedIR pages
explain the selected row the same way. See the
[IR reference](ir-reference.md).

An instruction that other code refers to, whether a branch reaches it or an
address is taken (as a C++ catch funclet returns the address its parent
continues at), lists under its `loc_` label with those references.
A named object is as large as its symbol says (`stderr dq ?`), and data the
code reads or writes is laid out as wide as those accesses, under the name its
operands and the pseudocode use (`qword_A410 dq ?`, or `unk_` where the widths
differ); other unwritten bytes run as `db N dup(?)` up to the next item. Only a window of lines around the viewport is held; the scroll bar
maps to the linear address space. The arrow gutter draws branches, with the
current branch emphasized. Clicking an identifier highlights every
occurrence; a register brings the registers that
share it along, `eax` and `al` with `rax` or `w0` with `x0`, as in IDA.
Dragging the scroll bar replaces obsolete viewport requests and loads the new
visible rows before prefetching their context. A loading label shows the target
address while those rows are pending; a destination already in the current
window reuses its rows.
Large images keep a single reusable analysis process alongside the browsing
process, so opening several source panes does not duplicate the image's debug
indexes in another process. With automatic analysis enabled, the workbench
opens the browser as soon as the image and selected debug information are
loaded. Function discovery continues while you browse. For a large PE with
a verified PDB, a worker that supports interruptible in-place discovery can
start the source process alongside browsing. Other workers wait until
discovery releases its image snapshot. An early **F5** uses the same
analysis process, waiting for any preparation it still needs.
The Output pane reports preparation failures while browsing stays available.
Each function still undergoes its own analysis on demand.
**Search → Lock highlight** keeps up to eight words highlighted, each in its
own color, in every disassembly and code window while the cursor's highlight
moves on: Ctrl+Alt+1 through Ctrl+Alt+8 lock the word under the cursor in that
color or free the color again, and Ctrl+Alt+0 locks it in the first free color
or unlocks it. Closing the file frees every color. Names the engine leaves generic take
their classic forms in the listing, function list, jumps and source views:
import thunks after their import and the entry point `start` (`DllEntryPoint`
for a PE DLL). Pure direct forwarders carry a thunk attribute; a DLL entry's
generic destination receives a related name, while stated and user names win.
Available platform, header and user prototypes appear above the function
without requiring decompilation. Checked x64 PE runtime-function records are
shown as structures with navigable RVA fields and typed offset references;
exclusive range ends remain boundaries. Repeated bytes in code gaps fold as
`db N dup(value)` up to object, metadata, reference and user-item boundaries.
Their grouping changes no bytes or unwind ranges. The engine names
the function the entry passes the C runtime's start routine `main`, and its
pseudocode defines it as the runtime calls it, `int main(int argc, char **argv,
char **envp)`; a rename of the function still wins over that name.

**Graph view** (Space) lays the current function out in layers with the
conditional (green/red) and unconditional edges routed around blocks; panning
and zooming are local, and text is dropped at low zoom. The graph overview
shows the whole function and the visible area. As in IDA, a click on an edge
selects it and draws it over the others until the next click, and resting the
pointer on an edge shows the block at its far end: beside its arrow the block
it comes from, named by its branching instruction, and elsewhere the block it
goes to, a long block by its first and last rows. As in IDA, a block breaks
only where control does: the calls of a `try` the analysis splits apart, so
that each landing pad starts from the state at its own call, stay one block.

Opening a file or database starts with disassembly and keeps pseudocode and
IR windows closed, including when a saved desktop had them open. Generate the
desired representation to reopen its window. From disassembly, **F5** opens
an independent pseudocode window for the current function; **Tab** reuses
the last code window, creating one when needed. The first code window opens
on the right of disassembly, and additional windows become tabs that can be
split or floated independently. Repeated F5 from disassembly can open the
same function in multiple windows. Inside a source window, F5 refreshes that
window and preserves its chosen language. It explicitly rebuilds that function's
analysis; ordinary navigation reuses completed source or rejoins its running
request. A refreshed result becomes the current cached page and can receive
the next edit's updated rows without another decompile. Switching tabs lets an
already-started decompile finish in the background. **Cancel pending requests** and the source cancellation action still
stop work explicitly. **Generate MedIR** and the other
representation commands follow the same rule: refresh a focused window of
that representation, otherwise open a new one for the originating view's
function. The cursors follow each other, as
Hex-Rays' synchronized views do: a click or arrow key on a code row mapped to
an instruction moves the disassembly cursor there, keeping the focus in the
code and adding no jump to the history, and a move in the disassembly takes a
code window showing the same function to the instruction's rows and marks
them. A code window showing another function stays on it rather than
decompiling on every step; F5 opens another window and Tab reuses one. The code window's
context menu lets you turn **View → Synchronize with disassembly** off to
browse apart. The choice is kept. **Jump to disassembly** shows Tab's key, as
**Jump to pseudocode** does in the disassembly's menu. Following a cursor costs
well under a millisecond in a 50,000-line function: neither direction
decompiles, and the source side only searches the rows it shows. **Tab** from a code window selects its mapped instruction
in disassembly and moves the focus there; Tab from disassembly selects the
mapped source row in the last code window used, keeping its representation and
both panes visible. A folded target row expands, and a new function waits for
all its source pages before selecting the row. The source API can page functions
larger than 32 MiB, with text and transport limits applied to each page. The
engine indexes the emitted C's rows and function metadata once; Low, Med and High
IR pages likewise reuse a physical line index for the current function and stage.
Changing names, options or pipeline inputs invalidates the corresponding view.
The workbench retains recent documents within a 256 MiB memory cache. Evicted
documents keep their original engine pages in session-owned temporary storage,
so revisiting them does not rerun decompilation. Explicit refresh and changes to
bytes, types or analysis inputs invalidate the relevant results. A document
that would exceed that budget stores its text, original engine pages and
chunked row/name metadata in an owned temporary file. Later pages read only
intersecting chunks; local renames replay the retained original, and checked
edits still validate their original row or variable identity. Temporary storage
is removed when its analysis context closes or changes. Replayed pages retain
shared function metadata once. Large functions keep statement navigation when the separate optional
library-expression observation budget is exhausted.
Browsing recovered instructions prepares only the control-flow graph; source
and ABI recovery begin when an analysis view needs them. The listing retains
up to 262,144 detailed instructions per function. Larger bodies keep a compact
index of all recovered instruction boundaries and fetch further details by
page, preserving ownership and references beyond the retained prefix. These
pages display raw operands when no retained stack-frame facts are available.
The graph draws exceptional transfers to kernel fixups with dashed arrows.
These are not ordinary branches or fallthroughs.
Graph snapshots retain every node and edge in an admitted backend graph; the
backend response, optional layout vertices and viewport pages keep their own
budgets. An unmapped source row falls
back to its function entry with a message; an unmapped instruction reports that
no source row is available and keeps the existing source cursor. Closing or
hiding a pane stops its requests; showing it again resumes its own function.

Pseudocode writes a number in hexadecimal, as the disassembly shows it, unless
its decimal digits are its natural reading: a value up to 10 or a round decimal
number such as 100, 999 or 5000 (Ghidra's choice). Negative numbers read in
decimal, and a C literal keeps the type the decompiler gave it. The CLI's C
output follows the same rule; C through LLVM also keeps decimal where a
hexadecimal literal would need a suffix to keep its type.

Right-click a number in pseudocode and open **Number format** to preview
each base: the decompiler's own choice (**Number**, `#`),
**Hexadecimal** (`Q`), **Decimal**, **Octal**, **Binary** (`B`) and
**Character** (`R`). **H** toggles between hexadecimal and decimal, as in
Hex-Rays. A C literal keeps its type in every base, taking the suffix that
keeps it (`0xFFFFFFFF` reads `4294967295U`), and a character constant holds
only ASCII characters of an int (`'eliF'`); a base that would change the
number is refused with a message. The base belongs to the number on its line,
is a step of the history, and is kept with the project like a source comment;
a line the decompiler writes differently afterwards drops it.
Changing a number's base, undoing it or redoing it updates that function's
source view without restarting analysis or refreshing the function list.

The F5 toolbar keeps the view selector at the start and the function lock
at the end. Narrowing the pane hides the mode labels together. If even the
icons do not fit beside the selector, the buttons move below it. Hover for
a description or widen the pane to bring the labels back.

In an F5 window, switch on **Assembly only** beside **Fast** to keep the
function signature and replace the entire body with its recovered machine
instructions, one per line. Selecting an instruction follows its address in
the disassembly, even for instructions folded out of ordinary pseudocode.
Switch it off to return to the previous reading mode. This switch is local
to the window; it does not edit the function or change exported source.

The view includes the original prologue and epilogue. C and C++ show
`__declspec(naked)` for Intel blocks or `__attribute__((naked))` for GNU
blocks. Rust uses `#[unsafe(naked)]` and `core::arch::naked_asm!`. Go marks
the assembly comment block, not the function. It uses Go assembler syntax
only when every instruction has a supported spelling. Otherwise the entire
block uses the indicated native syntax, so operand order never switches
halfway through a function.

Direct branches to verified local targets use labels. Resolved call,
import and data names appear as comments beside the original operands.
Instructions and labels keep their colors even inside strings or the Go
comment. Copying preserves the text, not the colors. This read-only listing
does not establish the original attributes or promise compilable source.
An incomplete listing identifies unknown effects or undecoded bytes.

**Options > General > x86/x64 inline assembly** controls the spelling of
original instructions in F5 pseudocode, including C through LLVM. **Auto**
reads the input, not the host: Intel for PE/COFF, raw or unknown images,
AT&T for ELF and Mach-O. **Intel** and **AT&T** override it for all files.
Accepting the dialog updates open views and saves the choice for later starts.
An Intel block such as `__asm { mov ax, ds }` is a reading aid, not a promise
that the host C compiler accepts it. Hover over the replacement to see the
emitter's original source, including any compiler operand constraints.

Scalar port and MSR operations keep their short C expression. For example,
Intel shows `value = __inbyte(port); /* in al, dx */` when the original
instruction has that spelling. The input remains editable. Builtin,
intrinsic and assembly alternatives for recompilation live in the exported
unit's adapters, not in each expression.

In ordinary pseudocode, only a single matching mapped instruction is
projected. A scalar result can share a row with a consumer, but two
matching reads do not identify which one to display.
Multi-instruction helpers and ambiguous source stay as emitted. A partial
listing keeps its warning, addresses and original failure bytes. This does
not change the disassembly window, Fast, LLVM IR, patch assembler, source
edits or exported C.

Native HighC keeps ordinary cleanup but skips optional symbolic expression
simplification by default. Choose **Optimization → Symbolic simplification**
on the source toolbar or in the context menu. This includes bounded semantic
synthesis and modular affine fitting, with full-width equivalence
proofs, in both HighC and C through LLVM; no separate synthesis switch is
needed for these source views. C through LLVM
defaults to control-flow recovery and O2, with basic scalar cleanup, O0, O1, O3,
and a custom selection of InstCombine, EarlyCSE, SimplifyCFG and DCE available
in the same menu. Symbolic simplification is a separate choice for every LLVM
profile. **Recover LLVM control flow** has its own checked-by-default item;
disabling symbolic
expression simplification does not disable recovery or its targeted proofs.
The source switch enables expression rewriting; path exploration (`sym-explore`),
concolic testing (`concolic`) and interpreter devirtualization remain separate
operations. It does not request exhaustive symbolic execution of the program.
The CLI equivalents are `--llvm-opt=O2`, `--llvm-control-flow=true` and
`--symbolic-simplify`. LLVM-specific overrides require `--func --llvm`;
without `--func`, `--symbolic-simplify` simplifies every function of the whole
program in either route. These choices apply to the current function;
navigating to another function restores the defaults.
**Symbolic simplification for every function**, in the same menu and in
**Options > General**, makes symbolic simplification the default: every code
window applies it to the function it shows and to each function it opens, in
this session and later ones, as IDA's gooMBA does with `MBA_RUN_AUTOMATICALLY`.
One function can still turn it off.
An enhancement runs in the analysis worker while the previous source remains
visible. **Cancel transformation** stops that request, and **Restore default
source** returns to the defaults. Failed enhancements retain the preceding
source; a function that shows no source yet, as one opened under the
every-function default, shows its ordinary source instead, with the reason in
the status line. Required machine control-flow, ABI and exception recovery
still run.
These display defaults do not change the conservative binary patch pipeline.

The native **LLVM IR** view shows lifted IR with temporary slots promoted to
SSA. It does not run LLVMC's O2 profile or optional symbolic transformations.
Machine control-flow, ABI and exception recovery still run before emission;
the inspection and optimized source views keep separate cached modules.
LLVM views construct HighIR only if a later source view needs it, while keeping
shared ABI and return recovery in the initial preparation.

The LLVM IR view shows the function in a module of its own, as `llvm-extract`
leaves it, so the text reads and assembles alone. The target, types, globals
and functions it refers to are declared before it and fold into one line; the
attribute groups and metadata it uses follow it and fold into another. Comments
give the image behind what the IR names: each function's address, with the
listing's name where the IR names it otherwise (`; Address: 0x117F check`), and
beside an instruction each address it reaches through an image mirror, with
what the listing calls it or the string there
(`; 0x3FD8 __libc_start_main_ptr`, `; 0x2004 "%d\n"`). An image mirror such as
`@__nd_codeptr_3DB0` is NeverD's stand-in for a range of the image, which keeps
the IR free of absolute addresses; it is declared under a comment that says so:
how many image bytes at which address and in which sections it stands for,
whether they hold pointers the loader relocates, that an offset into it is an
image address, and the offsets the function uses with what the listing names
there (`+552 = 0x3FD8 __libc_start_main_ptr`). Double-clicking a global goes
where it stands for: a function to that function, and a mirror on an
instruction to the byte its constant offset reaches, such as the GOT slot
`_start` calls `__libc_start_main` through. Hovering a global shows the comment
over its declaration, the declaration and the address a double-click goes to.
A name the binary does not have, such as an LLVM intrinsic, goes to its
declaration. Double-clicking a value, block label, parameter, attribute
group (`#0`) or metadata node (`!4`) goes to the line that defines it, and an
address or name in a comment resolves as it reads.
`neverd export --format ir --func` writes the same module.

F5 and the C image view can refer to a mapped global whose full extent is
unknown. The declaration carries the comment `original image, unknown extent`.
The reference uses the address in the loaded image. Standalone C export
still requires enough information to define the storage.

**Pseudocode** and **IR** windows show pseudocode in the function's
own language, C, Rust, Go, C through LLVM, LowIR, MedIR, HighIR or LLVM IR of
the requested function. F5 or Tab pressed while a jump is loading decompiles the
function the jump lands in. Source arrives in 256-line pages; the view appends
new lines without recoloring all preceding pages. The engine emits a function's
source once and pages it from there; a function longer than one page keeps the listing's names,
such as `main`. The
LLVM views translate the current function alone,
with the others declared, so a function the engine refuses to translate shows
its reason without affecting other functions. Synchronization and Tab
navigate using explicit instruction mappings. C opens at the function: the includes, support types and
declarations before its definition fold into one line. Recognized library
operations in C can fold into one-line summaries too. A folded summary has a
fainter tint than the highlight linking rows to an instruction. Click a
summary or press Keypad + on it to expand it; Keypad - folds the declarations
again. **View** in the context menu expands or collapses either kind.
The declarations and an LLVM view's attributes and metadata also carry the gutter's fold
triangle on their first line, as a brace block does: a click there opens
them or folds them back. Hovering a type or macro the code
declares, such as an unaligned access type, shows its declaration, and
double-clicking it goes there. Double-click a NeverD inline helper such as
`neverd_x86_write_mxcsr` to unfold the declarations and jump to its definition
in the same pane. Press **Esc** to return to the exact call site, restoring
the scroll position and whether the declarations were folded. Click **Forward**
or press **Ctrl+Enter** to revisit the helper definition. Hovering the name of
an import a call names
shows its type, as Hex-Rays' hint does, without the name the code already
shows (`int32_t(char* __s1, char* __s2)` on `strcmp`), and under it each
parameter after where it is passed (`rdi  char *__s1`); the hint goes once the
mouse leaves the name. A function of the image shows no type there: only
decompiling it types it, which could hold up the next jump for seconds.
Double-clicking a function's name shows that function's pseudocode in place;
an import's name opens its thunk, or its slot when it has none, in the
disassembly, as do other names of data. Memory reads
and writes print through the standard scalar types, `*(uint64_t *)p`. That C
reads scalars at any address and through any type, so it is built for a target
that allows unaligned access and with `-fno-strict-aliasing`, as its prelude
notes; recovered bytecode and devirtualized sources, which are compiled to run,
declare one-byte-aligned, `may_alias` types instead. A call argument that points
to a string, directly or through a pointer the image holds, shows the string
beside it, after its encoding unless that is ASCII or UTF-8:
`puts(u8s /* "你好" */)`, `/* GBK "中文" */`. Copy and export always use the
complete code. Text selects as in an editor: drag with the mouse, which scrolls
while it is held beyond an edge, extend with Shift and the arrows or a Shift
click, or press **Ctrl+A** (also **Select all** in the context menu) for the
whole function; **Ctrl+C** or the context menu's **Copy** copies it, and a
right click inside the selection keeps it. Without a selection they copy the
highlighted word under the cursor (see **Edit → Copy**). As in Hex-Rays, the
bracket the cursor is on stands boxed with its partner, nested or lines away:
a parenthesis, square bracket or brace of the code, not one in a string or
comment.

Computed strings can appear as `conditional text` comments beside their
producing operations. Each comment lists the required input bytes and known
initializer locations. These conditions have not established that every
execution reaches those initializers, and the comment does not replace the
original operations. Both C views retain explicit `no recovered semantics`
or `no recovered machine state` checks where an observed value remains
unavailable; successful export and source navigation alone do not prove
whole-function equivalence.

**File → Create C file** (Ctrl+F5) writes the function's pseudocode in its
window's language. C that calls into NeverD's C support library, as C that
states exception flow or Go's defer, panic and recover does, names the files
it needs in a `neverd.support` note; the export writes those files beside the
source as the engine that wrote the C hands them out, the files the CLI's
`--support-dir` writes, so a program built from the C links them. With an
engine that does not carry the library, the output window says the files
were not written.

**View → Open subviews → Computed strings** lists this evidence without
generating C. **Scan all functions** advances one function at a time in an
existing analysis replica, keeping the main navigation worker available.
**Pause** finishes the current function before stopping; **Continue** resumes.
The worker retains the complete catalogue and filters/sorts its pages. Failed
or incomplete functions remain diagnostic rows, and newly discovered function
entries are included until the inventory stops growing. Finishing the scan
means every known function was attempted, not that every string or semantic
effect was recovered; the button then reads **Scan all functions** again and
stays unavailable until the analysis changes.

If the scan report no longer fits between the buttons it moves below them.
**Conditions…**, at the end of the row, is available once a row is chosen. It
shows that row's full text and bytes, required block-entry memory and
register values, and links to initializers, the block, observation and data.
“Observed after” can follow the last store in the supported instruction suffix.
These observations do not modify the image's literal strings or turn into
unconditional string cross references. Analysis changes or cancellation of the
analysis replica retire its catalogue; scan again to populate the new context.

Global data is declared the way C source declares it, with the value the image
holds: a string the code reaches by its address is its array
(`const char gbk[] = "\xD6\xD0\xCE\xC4"; /* GBK "中文" */`), a pointer the code
only reads that holds a read-only string's address is that string's pointer
(`const char *u8s = "你好";`, `const char16_t *w = u"宽字";`), and a scalar
shows its initial value (`int32_t counter = 5;`). Every initializer spells the
image's bytes exactly: text another encoding than UTF-8 holds is escaped, with
the decoded text in a comment beside it. Unnamed data is named as the listing
names it, so a name in the pseudocode matches the disassembly operand and
double-clicking it goes there: `off_3FC0` for a slot the loader relocates a
pointer into or one the code only calls through, otherwise the size of every
access the image's code makes to it (`qword_3FB8`, `dword_4010`), even where
the function shown only takes its address, and `unk_` where those accesses
differ or there are none. Literals and data that the debug information
places among the code, as a kernel keeps them in PAGE, read as their text and
their names, and a pointer slot whose target C declares no object for names
it in a comment (`= 0x140CFCA88; /* &KiNonNumaDistance */`). The command
line's `neverd decompile` prints the same declarations.

A function's address reads as the function: `_start` passes `main`, not
`0x1169`. A function the output defines is declared before the code that
names it, and one it does not define is declared as a callee is. A routine no
standard header declares is declared with the prototype the C library tables
give it: the start-up and exit routines (`__libc_start_main`, `__cxa_atexit`,
`__cxa_finalize`), the errno and ctype accessors (`__errno_location`,
`__ctype_b_loc`), the Itanium C++ runtime and unwinder (`__cxa_throw`,
`__cxa_begin_catch`, `_Unwind_Resume`), glibc's fortified and ISO C routines
(`__printf_chk`, `__isoc23_sscanf`) and, in a PE image, the Windows C
runtime's (`__getmainargs`, `_initterm`, `__stdio_common_vfprintf`). Each
argument converts to its parameter type as a disassembler's decompiler shows
it: `__libc_start_main((int (*)(int, char **, char **))main, argc, (char
**)argv, 0, 0, (void (*)(void))rtld_fini, (void *)stack_end)`. A pointer such
a routine returns keeps the integer the machine reads,
`(uintptr_t)__errno_location()`. A function passed to a standard function
converts to the type its header declares: `qsort(base, n, 4, (int (*)(const
void *, const void *))compare)`.

A C++ call retains the exact target's linkage symbol when DWARF supplies only
a short method name. The C++ view therefore shows the class-qualified method
and double-click resolves that symbol, including its overload. An adjusting
thunk keeps its own identity and `this` adjustment while its call links to the
separate target method. Explicit user-assigned call names remain intact.

Functions that share a symbol name, such as the static `helper` of two
files, are numbered as IDA numbers them: the one at the lowest address keeps
the name, and the others read `helper_0`, `helper_1` and so on in the
listing, the Functions window, Jump and the pseudocode, skipping a number
another symbol already holds.

Mangled names read as their language spells them: the listing keeps the
linkage name an instruction uses and adds the readable form as a comment
(`call _ZN8QDomNodeC1Ev ; QDomNode::QDomNode()`), a function with a mangled
name has the readable one above its header, and the Functions window lists
every function that way, PLT entries included, with the filter matching
either spelling. Itanium and Microsoft C++, Rust (legacy and v0), Swift and D
names are read. C++ names are as short as they can be without naming anything
else: `std::__cxx11::basic_string<char, std::char_traits<char>,
std::allocator<char>>::~basic_string()` reads `std::string::~string()` and
`std::vector<int, std::allocator<int>>` reads `std::vector<int>`. A legacy
Rust name loses its `::h<hash>`, and a Swift name reads as a declaration path
with its argument labels (`Demo.Box.update(with:)`).

The pseudocode is C that compiles, so a name C cannot spell reads by a C
identifier made from it, with its readable form in a comment: above a
definition, after an `extern` declaration and on the `neverd.image` line of a
global. A C++ function reads by its scopes joined with underscores:
`QDomNode_nodeType`, constructors and destructors as `QDomNode_ctor` and
`QDomNode_dtor`, operators by name (`QString_assign`), and the objects the C++
ABI emits by what they are (`QDomNode_vtable`). An object or a lambda local to
a function reads by that function's scopes and then its own name
(`Foo::get() const::cache` is `Foo_get_cache`, a lambda's call operator
`..._lambda_operator`), and a second local of the same name in that function
by the number the symbol gives it (`main_x_0`). Rust and D paths read the same
way (`core_fmt_write`; a trait's method keeps the trait,
`String_Write_write_fmt`), Swift by its declaration path
(`Demo_Box_count_getter`) and an Objective-C method as the GNU runtime names it
(`-[NSString length]` is `_i_NSString__length`). Punctuation in other names
separates words: Go's `fmt.(*pp).doPrintf` is `fmt_pp_doPrintf` and GCC's
`foo.constprop.0` is `foo_constprop_0`. Distinct symbols that read alike are
numbered (`QDomNodeList_ctor_2`), except MSVC C++ stems, which the MSVC rules
share between overloads. An imported function whose identifier is not its
symbol keeps the symbol in an `__asm__` label so that the code still links.
Other names keep every byte of their symbol (`__libc_start_main`), apart from
the underscore Mach-O and 32-bit Windows add to C names, the start-up
functions the C runtime defines itself (`_start` reads `start`) and the
leading underscores of globals (`__dso_handle` reads `dso_handle`). Wherever
an identifier is not its symbol, the comment above the definition or on the
global's `neverd.image` line names the symbol as the listing does
(`/* _fini */` above `fini`, or above `fini_2` in a program that defines a
`fini` of its own); hovering a renamed function shows its symbol, and
double-clicking it goes to the function. A name an image spells with control
characters, and that no scheme reads, is never copied into a comment.

Beside its representation selector the pseudocode window has a **Fast**
toggle, off when the workbench starts. Turning it on starts a background
read of the program, as does opening a file with Fast on (once its functions
are found) or renaming a function. The workbench can show a page earlier
when it can establish the same text and instruction map independently.

While that read is pending, a blank window may first show **Fast preview ·
current function only**. This is one page from the selected native function.
A preview uses the engine's names. The program page applies display aliases
and may revise call and return information.
The preview stops at its instruction limit. The window keeps waiting for
the program page if the preview is unavailable. Changing functions drops
the old request. The program page replaces the preview and follows any
instruction selected during the wait.

Fast pseudocode is for reading and less exact than the full decompilation.
Its names, types and edits are the full decompilation's, as are the window's transformations,
which stay hidden while Fast is on; an edit of a local name or a number taken
from the fast text is refused, and Ctrl+F5 still writes the full
decompilation. The line of each statement leads to its instruction, and the
status line says that the text is fast pseudocode. Renaming a function
renames it in the fast text too. The mode is one for every pseudocode window
and lasts until the workbench closes; **Options > General > Start in fast
pseudocode** makes every start begin with it on. The padlock that keeps the
window on its function stands at the end of the row.

If a fast page fails to load or the fast route skips the selected
function, the window shows the reason and stays in Fast. You can move
on to another function or turn Fast off to request full decompilation.
Only when the program itself is unsupported does the window switch to
full decompilation and disable the Fast toggle. Its tooltip and the status line
give the reason. Opening another program honors the selected mode again.
The toggle applies to Pseudocode and C. LLVM C and the IR views hide it.

For a 32-bit ARM file missing ARM/Thumb entry markers, **Load a new file** and
**Reload the input file** offer **ARM/Thumb function modes**. Enter each known
address and state, for example `0x0:arm, 0x18:thumb`. The loader checks the
selection against the image and saves it with the project. FAST and the full
view both use those states.

**Pseudocode** reads in the language the function was written in: a C++
function as C++, a Rust function as Rust, a Go function as Go and any other as C. The choice is made
for each function, from its symbol, and for a function without one from the
language the image was built in; the window says when it is not C
(`Pseudocode-A (C++)` or `Pseudocode-A (Rust)`). A program with C++, Rust or Go
code also offers **C** in the window's menu, to read every function as C; a
C-only program does not need that duplicate choice. The Rust and Go views
spell exactly what the C says. Each conversion C makes on its own is written out (`a as u32 + b as u32`,
`uint32(a) + uint32(b)`), conditions compare with zero (`v != 0`,
`!p.is_null()`, `p != nil`), memory is read and written through a pointer made
from the address (`*((v0 + 8) as *mut i64)`, `*(*int64)(v0 + 8)`), and names
read as their language spells them (`core::fmt::write`,
`<&str as core::fmt::Display>::fmt`, `internal/cpu.Initialize`). Such a name is
one name: a click highlights it everywhere, a double-click goes to it, and
hovering it shows the C identifier and the symbol it reads. A few forms keep
C's meaning where the language has none, as the first lines of the view say:
integers wrap, `abort()` and `trap()` stand for a value the decompiler does not
know and trap when computed, Go converts booleans and pointers as plainly as
integers, and `goto`, SEH and C++ handlers and inline assembly keep their C
spelling. A declaration a view cannot spell, such as a pointer into another
address space, is shown as C with the reason above it, and the status line
counts them. Rust that avoids those forms compiles: the test suite builds the
Rust view of a set of functions with rustc and checks that it computes what the
C does. `neverd decompile --language=rust`, `go` or `source` prints the same
views for the whole program or, with `--func`, one function, and refuses Rust
or Go for a program without that language's code; `source` reads native code
in the image's language, EVM bytecode as Solidity and an SBF program as Rust.
`neverd headers --json` lists the languages a program offers under
`language.pseudocode`.

Pseudocode, C and LLVM C also fold multiline brace blocks, including `if/else`,
`while`, `do`, `for` and `switch`. Click the arrow beside the header's line number,
or use Ctrl+Shift+[ to collapse the current block and Ctrl+Shift+] to expand it;
Keypad -/+ work too. The header and closing line stay visible, so an `else`
keeps its own arrow. Nested blocks retain their folding state when their parent
is expanded. Line numbers remain the original source numbers, and copying or
exporting includes the hidden code. Instruction and local-reference navigation
and text search expand every fold hiding the target. Refreshing the same function
preserves block folds while its brace structure is unchanged. Braces in comments
and quoted strings do not define folding ranges; incomplete source stays expanded.

Normal F5 in HighC and LLVM C hides unnecessary record wrappers and padding.
For example, `stack_storage.var_m30 = 2;` reads as `var_m30 = 2;`. A read
or write inside a known member can use its address plus a byte offset.
When a pointer can expose adjacent bytes, F5 keeps them together. You may
see a full-size buffer or an aligned array with local pointers into it.
For example, `uint16_t *const p = &a[4];` makes `p[1]` and `a[5]` the same
value, not two copies. F5 can show adjacent values as `p[0]` and `p[1]`.
It shows a preceding scalar separately only when the caller and callee
cannot reach it through the array. The length covers the entire remaining
storage, not just what one call writes. F5 omits `_Alignas` when the
array's natural alignment suffices for both functions. If the layout or
any use is uncertain, F5 keeps a C `struct` with `frame.member` accesses.
Required padding shares the preceding field's line. F5 keeps it explicit
when aligning the next member could enlarge the record or its final size
is unknown.

Turn on **Stack layout** beside the selector to inspect the original storage,
padding and qualified accesses. The choice applies to all full C pseudocode
windows until the workbench closes. A search for a hidden name reveals it
in just that pane. Neither action reruns analysis. Full-text copy and export
include the original layout either way. Fast pseudocode and IR are unchanged.

New source windows collapse long lists of local declarations and complete
exception metadata with no fallback regions. For 12 or more plain C locals
the first declaration and a count of the others stay visible. The list may
follow a stack record and include zero-initialized availability flags, but
stops before calls, other initializers, labels or diagnostics. **Stack layout**
does not expand or collapse the list. Use the same arrows, keyboard controls,
search and navigation to reveal hidden lines. Exception warnings and fallback
details stay expanded. Refresh preserves the user's block folds.

In an arm64 Linux Image, the EFI stub can place read-only data inside
executable `.text`. **Strings** (Shift+F12) includes that data when the
loader can verify both linker bounds in the file. It does not search the
surrounding instructions or change the segment permissions.

Strings are found by default in ASCII, UTF-8, UTF-16LE and UTF-32LE (the
`wchar_t` of Linux and macOS), and C strings that are not UTF-8 in the common
code pages: windows-1252, GBK, Big5, Shift-JIS and EUC-KR, all in one pass.
UTF-8 text such as Chinese, Japanese or Korean prints as itself
(`db '中文字符串',0`), each wide character two columns wide so the comments
after it line up, a string in another encoding under its label as
`text "Shift-JIS", '日本語',0`, and an instruction that refers to a string
quotes it in a comment (`; "Usage: %s"`). A code page's string is shown when
one of them reads it as text in a script it is made for and no code page for
another script reads it too: the Big5 bytes of 中文檔, which GBK reads as kana,
stay Big5, and KOI8-R text that GBK would read as ideographs is left alone.
**Options → String literals** chooses the encodings searched, including
UTF-16BE and UTF-32BE; whether the common code pages are detected; a preferred
code page (GBK, Big5, Shift-JIS, EUC-KR, Windows-1250 to 1258, ISO-8859, KOI8
or IBM866), which reads C strings first and wins where other code pages read
them too; and the minimum length in display columns, a wide East Asian
character counting two. The examples beside **Minimum length** show that
`A` takes one column and `中` takes two. The summary counts checked encodings
and distinct code pages separately. Hover over it for the names. A preferred
page already in the common set counts once. If nothing is selected, the
summary explains what to choose before you can press **OK**.

Text mostly beyond ASCII also needs three characters, since two random code
points read as text too often. The Strings window shows
each string's encoding in its Type column. Code pages decode by the WHATWG
Encoding Standard, and a string reads as text only when its characters keep to
one script. Settings from versions that searched one code page keep it as the
preferred one.

A string literal that a symbol names is a string wherever it lies and however
short it is. MSVC names each literal it pools by its type, its size and its
first bytes (`??_C@_15OHIPBLFN@?$AAS?$AAA@` is L"SA"), and a kernel such as
ntoskrnl keeps them among its code in PAGE and INIT. The string takes its
automatic name, `aSa` as IDA names it, instead of the symbol's, unless you
name it yourself, and shows whichever encodings are searched; `neverd strings`
lists it too. The image's bytes must start as the name spells them, so a
stale symbol file adds no strings.

**Search → String references** (Ctrl+Shift+F12, or `strref [text]` on the
command line) lists every instruction that refers to a string: directly, into
the middle of one (the text from that character on), or by reading a pointer
slot that holds its address. The list opens with its filter ready; the filter
matches the text, the function or the address, and every column but
Disassembly sorts. Enter goes to the instruction. In this list and in
Strings, Ctrl+X lists the references to the selected string.

In **Strings**, **String references** and **Computed strings**, the text
stays in view as you narrow the pane. Other columns give way as needed;
the sort column has priority, then the address. Hover over the text to see
the fields that no longer fit. Widen the pane to bring them back. **Copy**
still includes every column. Strings and String references center the
encoding under **Type** so that a `C` reads separately from a hex length.

If you drag an address or hexadecimal length column narrower, the list
keeps the low digits visible. Addresses with a segment name shorten in
the middle. Copying still gives you the full value.

**Hex View-1** follows the disassembly cursor; while it is the active view, a
jump (G or `g` on the command line) moves it and keeps it in front. Its
context menu's **Text encoding** reads the text column as ASCII, UTF-8,
UTF-16, UTF-32 or a code page; a character shows at its first byte, and wide
characters take two columns. The choice is kept for later sessions. A click
on a row's address goes to the row and selects the address, which Ctrl+C or
**Edit → Copy** then copies as shown; a click on a byte or a move with the
keys makes Copy take bytes again.
**Imports**, **Exports**, **Names**, **Strings**, **Segments** and
**Bookmarks** are lists with sortable columns. In lists that support quick
filtering, click the funnel at the end of the status line, press Ctrl+F or
start typing. The magnifier marks the filter field. Its clear button
removes the query without closing the field. Click the funnel again or
press Escape in the field to clear the filter and return to the list.
When a matching name or string is too long, the list keeps the matching
part in view if it fits. Copy still takes the whole value.

**Jump anywhere** (G) takes an address, a name or an expression such as `main+0x10`
and suggests names as you type. Beside the suggestions a disassembly preview
shows where Enter goes, the chosen suggestion or else the typed expression, as
in IDA; text that names nothing yet leaves the preview empty, and the typing
stays in the field. Cross references (X, Ctrl+X, Ctrl+J) list call
(`p`), jump (`j`), read (`r`), write (`w`) and offset (`o`) references from the
worker's reference index. The arrow beside Up or Down describes the reference
in address order. When there is no direction the row keeps the references
symbol. **Location** shows the symbol or description and takes the spare
width; **Address** shows the destination in hexadecimal. Drag the heading
divider to change the split. In a narrow list, the address keeps the low
digits. The footer always shows the selected destination in full. **Jump** and Enter wait for a row
with an address. **Close** dismisses the list without following it.
Fixed-order lists (references, search results, bookmarks and patched bytes)
have resizable headings but no sort arrows.

In **Bookmarks**, the empty list offers **Mark position** with its current
shortcut (Alt+M by default). The address stays beside the description as
you type. Mark the same address again to edit the existing description.
**Rename** updates the same bookmark without replacing its note. Cancel
keeps both unchanged.

The status line shows the quick filter's progress, elapsed time, result
count or error. A search with no matches says so in the empty list.
The progress strip shows
scanned rows when the worker knows a total; otherwise it animates. **Cancel**
stops the pending filter or page read and keeps loaded rows. **Retry**, scrolling
or keyboard navigation resumes loading; further typing replaces the old search.
Background catalog updates leave an explicitly cancelled search paused. The
global cancel action also releases the list's loading state. Function
and name search includes catalogs above one million rows: only requested result
pages become JSON, and narrowing a completed function filter reuses its matching
row order. Search progress belongs to the list, independently of file loading.

Plaintext embedded ELF objects also contribute relocation references (`e`).
Their descriptions identify the contained object by file offset and retain
source/target section offsets; they are not outer-image functions or native
control-flow edges. String references include these rows too. A reference to
a non-NUL control prefix can be found from the printable string, while the
record retains its actual target before the visible text. Encrypted payloads
are not decoded, and unsupported relocation forms do not create guessed xrefs.

Reference lists and jump browsers stay open while you use the workbench.
Reference selections retain their originating code or disassembly view, and
jump browsers keep their original navigation context when focus moves elsewhere.
Relative expressions such as `here+0x10` use the address where the browser opened.
Browsers follow their source pane when it floats or docks, and close with that
pane. Project-specific browsers also close when the project closes. Reopening
the same browser in a pane replaces its previous window.

**View → Open subviews → Type libraries** (Shift+F11, as IDA's) lists the
libraries of a system's headers whose types and prototypes join the
program's: the image's own first, in the order they join, then those the
user added, each with its data model, the record ABI its records are laid
out by, the types and prototypes it joined, and the records it left out
because the program sizes a type they hold otherwise (their names in the
tooltip). The library name takes the spare width in both the list and the
Add dialog. In a narrow pane, scroll horizontally to see the counts.
Ins offers the libraries whose records lay out as the program's
and adds the one chosen; Del leaves the selected library out, or takes back
one the user added. The program's types are read again, and the project
keeps the choice in `libraries.json`, outside undo history. `neverd types
<input> --libraries` lists the same, and `--add-library` and
`--remove-library` change the choice as Ins and Del do.

**View → Open subviews → Pathfinder**, as IDA's, finds the call paths between
functions. Shift+F9 (**Create a new path**) starts a path at the function
under the cursor, in the disassembly, a pseudocode window or a row of
Functions, Imports, Exports or Names, and Ctrl+Shift+F9 (**Add to the path**)
adds the next as the last waypoint; the code windows' **Pathfinding** context
menu and **View → Pathfinding** hold both. An address inside a function stands
for the function, and an import's slot or thunk for the import. Once two
waypoints are listed the search runs, and again whenever they, the exclusions
or the options change: between each two the list shows the segment,
`↓ N nodes (shortest: M)`, a direct reference or no path, and under it each
path, shortest first, with the function or import every step reaches and the
instruction that refers to it, where Enter goes. A function on a path can be
promoted to a waypoint or excluded from every path; Ins chooses a waypoint
among the functions and imports, Del removes one and Alt+Up or Alt+Down moves
it. The **Exclusions** panel lists the functions no path passes, and
Ins in that list adds an exclusion instead of a waypoint. **Options**
follow data references too, keep only the shortest paths or bound
a segment's depth (16 references by default, at most 64). The project keeps
the waypoints and exclusions with the user's place, this machine the options.
Where IDA opens a Pathfinder for each path, NeverD keeps one, which Shift+F9
starts over. The engine reads the graph from each function's direct
references without analysis (`neverd_call_paths_json`), so paths are found as
soon as the image loads, and MCP's `find_call_paths` answers the same
question.

In a pseudocode, C or LLVM C window, X on a declared local variable or parameter
lists its occurrences in the current function, with source line, column and
code. The list uses the variable's identity from the complete loaded document,
so similarly spelled names, member names, strings and comments are excluded.
Each row marks just that use, even if a line mentions the variable twice.
A narrow code column keeps the occurrence in view. Hover for the full line.
The footer counts occurrences, not source lines.

Single-clicking an occurrence or selecting it with the arrow keys immediately
reveals it in the originating code window, expands any fold that hides the row
and selects the identifier while the reference list stays open. Enter,
double-click or **Jump** closes the list. **Close** or Escape leaves the last
selected occurrence visible. The list is modeless: code and disassembly remain
usable, and the source pane can float, dock or switch tabs while the list is
open. Selecting a reference reveals its source tab. Renamed locals keep their
original identity. Reopening local references replaces the previous list; a
source reload, source-pane close or project close retires it.

The output window's command line evaluates expressions in hexadecimal by
default (`#10` is decimal) and runs `g`, `x`, `n`, `c`, `d`, `f`, `graph`,
`hex`, `strref`, `analyze` and `save`; `help` lists them. **Options → Show command palette**
(Ctrl+Shift+P) lists the commands available in the current view. Search by
translated or English command name, or by shortcut (for example,
`Ctrl+Shift+P` or its native spelling). Multi-word queries also search
command descriptions, so `view hex` finds **Hex dump**. Up and
Down wrap through matches. Page Up and Page Down move a page at a time.
The search field keeps focus. The footer describes the
selected command and shows its position in the results. Enter runs that
command; with no match it leaves the search open. Escape dismisses it.
The current result uses the same highlight as a selected list row. Its
shortcut matches the command text and its icon keeps its color. Command
icons use the same small size as the icons in **Functions** and the file
chooser's list and details views.

## Links

**Edit → Copy link** copies a `neverd://` link to the place the focused view
shows: the disassembly's address (in the graph when it shows the graph), a
function or a line of the pseudocode, a row of Functions, Names, Imports,
Exports, Segments, Strings or Bookmarks, a local type, or the hex view's
address; the output window shows it too. A link takes the form of IDA's,
`neverd:///<input>/<resource>?rva=0x1240&view=pseudocode`, with IDA's
resources (`functions`, `addresses`, `strings`, `segments`, `names`,
`imports`, `exports`, `types`, `bookmarks`) and views (`disasm`, `graph`,
`pseudocode`, `hexdump` and the lists), and the address relative to the image
base, so that it holds after rebasing. Beyond IDA's, copied links carry sixteen
hexadecimal digits of the input's SHA-256 in `sha256=`; parsing accepts 8–64
hexadecimal digits. This identifies the input after it has been renamed or
moved and lets NeverD refuse links to another build. An address shows in the
graph or at its line of the pseudocode, where IDA's links name only
functions there. **Jump → Jump to link…** follows a link, `neverd://` or
IDA's `ida://`, offering the one on the clipboard. A function link opens the
function that holds its address, and a link that names another file is
followed with a warning, as in IDA; a malformed link, another build, or an
address, type or bookmark the program lacks is refused in the output window.
String, import, export and name links require an actual row of that kind;
segment links accept an address inside a mapped region and select that region.
Numeric addresses reject embedded whitespace and overflowing relative addresses.
Table links clear a filter hiding their destination and select the row even
when its page has not been loaded yet, preserving the current sort order.

Each workbench answers other programs, as IDA 9.4's IPC server answers hcli.
`neverd-gui --list-instances` lists the running workbenches and their
programs, and `neverd-gui neverd://…` (or `--link URL`) sends the link to the
workbench that has its program, matching the SHA-256 when supplied, otherwise
the input's name, or the only workbench with a program open when neither is
supplied. A mismatched hash does not fall back to a matching name. The selected
workbench comes to the front, leaving minimization if necessary while keeping
its size and maximized/full-screen state.
When none has it, a recently opened file the link names opens in a new
workbench at the link, `neverd-gui FILE LINK` names the file, and
`--no-launch` only sends. `neverd-gui --register-link-handler` makes a
`neverd://` link clicked anywhere open this way (a desktop entry and
`xdg-mime` on Linux, the user's registry on Windows; the macOS application
declares the scheme), and `--unregister-link-handler` undoes it. The servers
live in the user's runtime directory, which only the user can enter, and
refuse another user's connections, where IDA's sockets lie in `/tmp`; the
`instances/disabled` setting keeps a workbench from serving. A server
answers one JSON object a line: `ping`; `get_info`, the program's path, name
and SHA-256, its analysis state and the cursor; `open_link` with `uri`;
`is_analysis_complete`; and `raise`, which brings the workbench to the front, with
the `token` that lets it take the focus on Wayland.
Running instances share places this way, not edits,
in IDA as in NeverD: a team shares a project's edits through git (see
*Working in a team through git*).

A supplied hash also finds a renamed recent input. For a recent `.nddb`, the
lookup uses the stored program's name and hash; unpacking still verifies its
bytes before the link can open. Instance listing and `--no-launch` forwarding
work without a display service. Instance probes run concurrently with one
bounded deadline, and a named link stops probing once a matching window answers.
Native operating-system URL events use the same routing while the receiving
window continues serving requests, including requests routed back to itself.
NeverD accepts IDA location links; it does not read IDA databases or download
Knowledge Exchange assets, and it registers only the `neverd://` scheme.

## Keyboard

With the optional [Harness plugin](../tools/neverd-harness/README.md#chat-in-neverd-gui),
click **Ask Agent** at the bottom right to open NeverD Harness.
**Ctrl+Alt+I** (**⌘⌥I** on macOS) opens the chat or returns focus to it.
Paste a screenshot into the prompt, drop image files on the composer or use
**Add images…**. Select a thumbnail to preview it before sending.
While chat has focus,
**Ctrl+Shift+P** searches chat commands, **Ctrl+/** lists shortcuts,
**Ctrl+F** searches messages and **Ctrl+S** swaps a local draft
instead of saving the analysis. Focus a workbench view for its shortcuts.
Entering focus mode during a jump loads the destination's pseudocode without
interrupting typing in chat or the command line. Leaving focus mode cancels
that pending preview.

The chat opens at **560 × 640** logical pixels or fits the available
workbench. Drag any edge to resize. The chat keeps that size as the
answer streams in. Drag the title past the workbench edge
or choose **⋯ → Open chat in a separate window**. Return it from the same
menu. Double-click the title to restore the default size and position.
Moving the chat never sends a selection. Confirmations, the Markdown save
dialog and the transfer preview from the composer open on the chat's
current window. For chat and draft confirmations, the question is the
title. **Cancel**, **Esc**, the **×** in the corner and closing the chat
all dismiss the question without discarding your draft.

Click a citation in a reply to read the saved excerpt above the composer.
Click another to compare it, or press **Esc** to dismiss the preview. This
does not move the workbench. **Open in workbench** appears only for a
verified live address. It brings the workbench forward and tucks the chat
away. Click **Back to chat** to return to the same conversation and draft.

Click the model name and choose **Set model for this chat…**. Type an ID
or press **Down** to search the configured provider's models. Choose an
effort beside the ID and click **✓** to apply both to this chat only.
**Esc** closes the list first, then cancels the edit. Type `/effort`
and a space to see the available levels without opening the editor.

During a reply, **Enter** uses the action marked **↵** above the draft.
It queues the message by default. Change this in **⋯ → Enter while a task
is running**. Click either action for one message, or press **Alt+Enter**
to guide the current task and **Ctrl+Shift+Enter** to queue. Images wait
for the next turn. **Shift+Enter** inserts a new line.

A live update appears immediately. The model interprets it in context;
receipt is not a reply.
Use **Stop** or `/stop` to cancel directly and pause queued questions.

Use **⋯ → Drafts → Save draft locally…** to keep a text-only copy for
this chat after closing the workbench. **Ctrl+S** only swaps in memory.
Right-click a chat in history to edit its system prompt, rename, pin,
archive or delete it without switching. Its actions open beside the list.
**Esc** closes just the actions, leaving the current chat checked.
Use **⋯ → Navigate chat** to jump to a question, heading, execution or
evidence. **Back to reading** returns to the original passage.

| Key | Action |
| --- | --- |
| G | Jump to an address, name or expression |
| Esc / Ctrl+Enter | Previous / next position (mouse Back/Forward work too) |
| Enter / Alt+Enter | Follow the operand / follow it in a new view |
| Space | Toggle graph and text view |
| F5 | Open an independent pseudocode window from disassembly; refresh the focused source window |
| Tab | Switch between disassembly and the last code window, reusing it |
| X / Ctrl+X / Ctrl+J | References to the operand / to the item / from the item |
| N | Rename the name under the cursor, or the address: a function at its entry, data, a label in code |
| P | Create a function at the address (**Edit → Functions** also deletes the current one) |
| D / A / U | Make data (again for the next size) / a string / bytes of the item |
| `*` / L / M | Make an array / mark alignment / display an operand as an enumeration |
| T | Show the operand as a structure offset, the local types ranked by the code's accesses |
| Y | Inspect or set a global object's type in the data listing or pseudocode; set a local, parameter or current function type, checked as you type |
| C | Define native instructions from the selected byte through a basic block |
| ; or / | Enter or edit the comment at the current address or source line |
| Alt+M / Ctrl+M | Mark a position / jump to a marked position |
| Ctrl+P / Ctrl+L / Ctrl+S / Ctrl+E | Choose a function / name / segment / entry point |
| Alt+T, Ctrl+T / Alt+B, Ctrl+B | Search text / bytes, and repeat |
| Alt+Up / Alt+Down | Previous / next occurrence of the highlighted identifier |
| Ctrl+Alt+1 … Ctrl+Alt+8 / Ctrl+Alt+0 | Lock or free a highlight color / lock or unlock in the first free color |
| Ctrl+Shift+Up / Ctrl+Shift+Down | Previous / next function |
| Shift+F3, Shift+F4, Shift+F7, Shift+F12 | Functions, Names, Segments, Strings |
| Shift+F11 | Type libraries |
| Ctrl+Shift+F12 | String references |
| F6 / Shift+F6 | Next / previous window |
| Ctrl+F | Quick filter in a list; find text in a disassembly, pseudocode or IR window |
| Ctrl+Shift+[ / Ctrl+Shift+] | Collapse / expand the current pseudocode brace block |
| Ctrl+F5 | Write the function's pseudocode to a C file |
| Ctrl+F9 | Declare the types of a C header file, in the Local Types editor |
| Alt+A | String literal options |
| Ctrl+W | Save the project |
| Ctrl+Shift+P | Command palette |

There is one comment command: **Enter comment...**. Both `;` and `/`
open the same editor and edit the same saved comment; `:` has no binding.
Menus show only the primary key `;` to keep the shortcut column compact.
Tooltips, shortcut help and the command palette list both bindings.

**Make array**, **Make alignment** and **Enum operand** show the current
address as selectable text. In Make array, Tab moves from element size
to count to the optional local type. **Total bytes** updates as you edit
either number. Above 64 MiB, the dialog explains what to reduce and disables
OK until the size fits again. The total measures the requested size, not
whether the whole range is initialized or the named type matches.

**Edit comment** shows the address the note belongs to, or the source line
number when the note belongs to the source alone. The count below the editor
is for the comment itself: wrapping a long line does not increase it. Return
inserts a line break. Ctrl+Return (Command+Return on macOS) confirms the edit
from the text field. Escape discards the draft.

Single-key shortcuts apply only while an analysis view has the keyboard focus,
so typing in a field or dialog keeps normal text editing. **Options →
Shortcuts** lists every command with its key. Menus, buttons and labels
underline their access keys while Alt is held, as on Windows and GNOME, and a
menu that Alt and its letter opened keeps them until it closes; Alt and the
letter work either way. In translations that put the access key in parentheses
after a command, the menu shows that suffix with the other access keys. Window
titles, the command palette and shortcut help omit the access-key markup.
If a filter in the palette or shortcut help matches nothing, **No results**
appears in the list. It is a message, not a command.

In a dialog, Return presses the default button, usually
**OK**, from a check box or radio button too, as in IDA and on Windows, where
GNOME would toggle the box; Space toggles it. Alt+P, Alt+O, Return thus states
that a function does not return.
A window of tools has no default button, because Return there belongs to
the field or list it is typed in: MCP connections, the plugin manager, the
shortcut list, x87 support, Unwind information, Inspect JVM classes and JARs,
Offline package review, the version comparison graph and Binary comparison's
review windows. Return acts in
the control that holds the focus and presses a button only while that button
holds it. The button in the accent color is the window's main action, as the
default button is a dialog's (**Import plugin…**, **Connect**, **Trace**,
**Close** where a window only shows things); in these windows the color marks
it and Return does not press it from elsewhere. A dialog that states a
correction (Change stack pointer, Stack variables, Set call type) applies it on
Return; **Reset** always takes a click.

In **x87 support**, filter by instruction, operand, a translated support
level or its original report value. Use Up, Down, Page Up and Page Down
to browse matches without leaving the filter. The details follow the
selected instruction. Hover over a support level or a profile selector
for its original value.

In a command row, secondary actions such as **Open folder** in Plugin manager
show an icon and a label. Point at one to highlight it, or use Tab to move the
focus frame. **Copy** and **Copy JSON** in Instruction inspector, **Copy** in
IR reference, **Reload** in x87 support and **Refresh** in Unwind information
also use this style. In Binary comparison's source view, **Reload source**
acts on both panes; each **Show instruction** belongs to the pane above it.

In Dark+, typing fields are lighter than the panel and drop-downs sit
between the two. In Light+, typing fields are white and choices lightly
shaded. Tab into a short field or a read-only panel such as the MCP tool
list to see a thin blue line along the bottom. Clicking inside clears the
line without moving the panel. Use the arrow keys to show it again.
In **Edit comment** and other multiline editors, the writing surface
lightens behind the caret instead. Both high contrast themes keep a black
or white surface and change the outline on focus. **System** follows the
desktop.

To choose a file, use the icon at the end of the path or press Tab from
the field and then Return. This opens the file chooser, not the primary
action. This works in Binary comparison, the Lua, Python and JVM windows,
the section file field and each command icon field in plugin menu settings.
The Lua, Python and JVM result selectors appear when there are results to
choose from. In Python and in the model and baseline fields of Model
Security Scan, use the file icon for one file and **Folder…** for a
directory. These controls also work with the keyboard.

The folder shortcuts in the file chooser have taller rows than the file
list. The sidebar opens wide enough for common folder names. Drag the
divider to give either side more room.
Switching between list and detail views keeps the divider where you put it.

In the Python and Lua windows, **Copy source** and **Export source…**
apply to the selected function or prototype. You can export original
bytes even when there is no text to copy. **Export report…** saves the
whole report, even if there is no source. It stays at the other end of
the row and moves to its own line in a narrow window. Changing the input
clears the result and hides these commands.

In **Inspect JVM classes and JARs**, the class and method selectors
appear when there are classes or members to choose from. **Copy view**
and **Export view…** act on the current tab. If that tab is empty, you
can still use **Export report…** to save the full result, including an
inventory without any methods.

In **Model Security Scan**, **Previous page** and **Next page** appear
together when there are multiple pages. **Export report…** appears
beside **Close** when a report is available. If you cancel a later page
request, you can still go back. The previous report is no longer
offered for export.

In **Offline package review**, **Binary comparison** and
**Version comparison graph**, Ctrl+F focuses the filter and Ctrl+S opens
the tab's save command when available, rather than saving the program.

In Binary comparison, commands for a function pair appear once a
comparison is available and wrap in groups as the pane narrows.
Widen the window to show more of each function name and both instructions.
Drag an instruction column edge to choose your own width. On a narrow screen,
scroll the table horizontally to see the other side.

In the version comparison graph, the snapshot list moves above the other
views in a narrow pane. In **Graph / sources**, use `Ctrl++` and `Ctrl+-` to
zoom and `Ctrl+0` to fit the diagram. Selecting a report highlights its line.
The selected snapshot has a separate outline. Selecting either keeps the
current zoom. Positions do not indicate release order. A long snapshot name
shows its beginning and end. Hover over the node for its full name and ID.
Select an assessment to read its original note and reference. Press Tab to
leave the note.
If a resource limit is out of range, the dialog selects its value and
names the field in the message. Editing another limit keeps that message.

Widen the window to see more of each snapshot, function or release name.
Drag a column divider to keep a custom width as the window changes size.
Paging controls appear when a page is requested. They stay
available for an empty result or a failed request so you can change the page
size or retry. Each pane shows the range beside the controls when there is
room. Longer messages wrap above the controls.

A command IDA also has takes IDA's default key: the legacy scheme of IDA's
`cfg/idagui.cfg`, and the decompiler's F5, Tab and Ctrl+F5.
`tools/neverd-gui/app/IdaActions.def` pairs each command with IDA's, and the
workbench unit tests fail when a default drifts from IDA's or when a command of
the workbench's own takes a key IDA gives another command. **File → Open**
therefore has no key: IDA's Ctrl+O makes an operand an offset into the current
segment. Deliberate differences are the unified comment command above and
Ctrl+F: in a disassembly, pseudocode or IR window it finds text, where IDA's
disassembly goes to the next error.

In **Text**, **Sequence of bytes** and **Immediate** searches, the button
reads **Search**. The last entry for each search stays separate. Examples
beside the byte and integer labels show the input format without filling
the field. **Jump to link** shows the accepted link schemes there and
still offers a link from the clipboard. Clear the field to replace a value,
or press Esc to cancel.

**Search → Find in view** shows the pane it searches and its scope. In
disassembly it searches the loaded lines, including visible addresses. In a
code pane it searches the current function, including folded text. The result
line keeps your position visible even when you reach either end with
**Wrap around** off. Switching the interface language keeps the current
match and translates the start or end message in place. In the field,
press Down or Up to step through matches.
Clicking **Previous**, **Next** or a search option keeps the caret and
selection in the query. To toggle an option by keyboard, Tab to it and
press Space.
Return or F3 steps forward; add Shift to step back. If **Match case** or
**Whole words** leaves no matches, **Clear filters** retries without those
two restrictions. It keeps the text and **Wrap around** setting. Esc closes
Find and returns focus to the pane.

For Linux kernels, **From BTF** selects types read from the loaded arm64
Image or the linked arm64 or x86 kernel ELF. **From system headers** shows
the common kernel declarations. Without BTF or matching DWARF, do not
expect build-dependent records such as `task_struct`. For a compressed
x86 boot kernel, load its uncompressed vmlinux to read BTF.

Local Types displays up to 256 rows at a time. When the results span
several pages, the Previous and Next arrows flank the current page and
page count below the list. You can also type a page number.
The first row stays in place as you filter. Matched text stands out in
the name. Use Up, Down, Page Up or Page Down to preview a different
type without leaving the filter. Keep typing to refine the results or
press Tab to move into the list. A filter with no matches leaves your
column widths intact, even when you filter only by origin.
Search, origin filters and column sorting apply to the entire library.
Following a member's type or returning to an earlier selection locates
its page automatically. The status line shows the match count, the range
for paged results and any skipped types. Hover for the first available
import diagnostic.
Toggle the **Type sources and data model** info button to see where the
program's types came from. These source counts describe the program,
even when the filter limits the results. Expanding the details leaves
the selected type and preview alone. In the layout, offset and size
columns refit when you change the code font. Switching colors alone
keeps the column widths and your selection.
C++ member pointers are shown as explicitly identified
ABI storage, with their owner and target retained in the layout response.

Buttons in Local Types, Type Libraries, Pathfinder, Declare and Find show
shortcut hints. In Pathfinder, **Add a waypoint** and **Exclude a function**
show their names because each list uses Ins for a different action. Their
tooltips still show the key. The main toolbars use icons only, with shortcuts
in their tooltips.
The title-bar command center shows **Command palette** until you open a
file, then shows the filename. The shortcut appears beside it when there
is room. Click the command center or tab to it and press Return or Space
to open the palette below it. The command center stays highlighted until
you dismiss the palette. **Ctrl+Shift+P** opens the palette over the
focused pane instead, even when the shortcut hint is hidden.
In the palette and shortcut list, use Up, Down, Page Up or Page Down
without leaving the search field. Return runs the selected command, not the
one under the pointer. Look for the stronger row shading, or the solid
outline in high contrast. Matching words stand out in
command names and, when there is space, their English aliases. If a shortcut
doesn't fit beside its command, hover over the row to see both. The clear button
removes the query without closing the list. **Options → Shortcuts**
matches words across action, key and scope (for example, `Functions Ctrl+E`),
includes commands with no assigned key, and distinguishes
workbench commands from analysis-view and list commands. In the Functions
list Ctrl+E edits the selected function; in Local Types it edits the selected
type. These list commands take priority over the workbench's Ctrl+E.
Adjacent key labels are alternatives. For example, either `;` or `/`
opens the comment editor. A multi-stroke shortcut stays on one label.
A dash in the **Shortcut** column means **Unassigned**. Hover over it
for the label, or type that label in the filter to find these commands.
Choose **Assigned only** to hide them without clearing the filter.
Drag the column dividers to make room for a longer action or shortcut.
Filtering and clearing the filter keep the widths you chose. The
footer shows how many entries match out of the total beside **Close**.
In a narrow window, the reminder about list commands moves above them.

In **Jump anywhere** (G), the preview follows the typed destination until
you select a match. Press ↓ to preview a candidate or ↑ from the first one
to return to the typed expression. Return uses the selected row (the solid
outline in high contrast). Pointing at another match does not select it.
If an expression resolves
without matching a name, the preview uses the full width. Clearing the field
removes the previous preview and restores recent jumps. Select a recent
item to enable **Jump** when the field is empty. Long expressions keep
their final offsets visible. Click a row or use Page Up and Page Down to
preview it without moving keyboard focus out of the field. The footer shows its
position in the history (for example, **2 / 4**). When you type a name
instead, the count is the number of matches. Hover over the input for
the keyboard reminder. Long names keep the matching text in view when
it fits. Hover over a shortened name to read it in full. Drag the
divider to narrow the list and addresses move below the names. In a
narrow window the preview moves below the list so both can use the
full width.

To clear recent jumps, leave the field empty, right-click a jump or the
blank area of the list, and choose **Clear jump history**. The preview
clears and focus returns to the field. Recent files and Back/Forward
navigation are unaffected.

**Jump → Jump to entry point** (Ctrl+E) opens an entry-point chooser, including
exported entries and the program's start, without switching to the Exports
dock. Ctrl+P, Ctrl+L and Ctrl+S likewise choose a function, name or segment.
The entry, function and name dialogs keep a filter above the list. Start
typing to narrow the results. **↑/↓** and **Page Up/Down** move through
the matches without leaving the field. While typing, **Esc** clears a nonempty field;
press it again or choose **Close** to leave without jumping. **Cancel** on
the progress line stops the pending search without closing the dialog.

The footer shows the target even if the address column is out of view.
**Enter** or **Jump** goes to the selected row once the filter has taken
effect. Accepted jumps use the usual Escape / Ctrl+Enter navigation history.

**Edit → Export data** (Shift+E) exports the selected items in the text listing
or selected Hex View bytes; without a selection it uses the current item.
The dialog shows editable inclusive address bounds, hexadecimal text, a C string
literal or C byte arrays. **Copy** is highlighted for text formats. For raw
bytes, **Save as...** is highlighted instead and Copy is unavailable. Return
in an address field triggers neither action. The status just above the preview
shows progress, the byte count or why the range cannot be read. It is
also the accessible description of the preview.
Check the marked address label if a bound is invalid. Changing the format
does not dismiss a range error. Changing the interface language keeps the
current read and preview.
Export reads the whole range at one project revision before enabling either
action; unreadable bytes reject the export. A range is limited to 1 MiB and
the preview to 4 KiB; copying and saving use the complete range.

`scripts/compare_gui_with_ida.py --ida <installation>` checks the table against
an IDA installation and reports, menu by menu, which of IDA's commands the
workbench has, plans and lacks. Against IDA 9.5 on 2026-10-21, all 117 rows
matched IDA's configuration, and the workbench had 104 of the 255 commands in
IDA's main menus, with 38 more planned. IDA 9.5 calls the commands of the
workbench's Copy (Ctrl+C) and Create C file (Ctrl+F5) `CopyListingAsText` and
`hx:BatchDecompile`, where 9.4 called them `EditCopy` and `hx:CreateCFile`.

**Edit → Copy** (Ctrl+C) copies from the window that has the keyboard focus:
the selected text of a disassembly, pseudocode or IR window, the selected rows
of a list with their columns separated by tabs, or the text selected in a
field. Without a selection, a disassembly window, in text or graph view, and a
pseudocode or IR window copy the word under the cursor, as IDA does: the name,
register, variable or number the highlight marks. The highlight follows the
cursor whether a click or a key moves it, so Copy takes the word it shows. On
blank space Copy leaves the clipboard as it was, and a folded summary copies
the code it stands for. Pseudocode, whether it reads in C, C++, Rust or Go,
splits a member access or qualified name at its dot, so a click on `var_m8`
in `stack_storage.var_m8` or on `Println` in `fmt.Println` copies just that
word and a click on the variable highlights every use of it; a decimal
number stays whole, and IR names such as `RSP.3` keep their dots. A click on a word in a
disassembly line's `segment:address` prefix, with either button, selects that
word: the segment name or the address. A prefix word copies only once a click
selects it. A drag still selects characters, and a right click inside a
selection keeps it.

**View → Calculator** (`?`) keeps a syntax example beside the field label
while you type. **Calculate** becomes available once you enter more than
whitespace. The result window keeps your expression above the numbers.
Copy hexadecimal, decimal, octal or signed decimal separately with the
button next to the number. Tab to a copy button and press Return or Space
to copy without closing the result. A check briefly marks the last value
copied. The copy contains only the displayed value,
including the trailing `h` for hexadecimal. The result stays open and
Output keeps all four representations. If evaluation fails, the expression
and the reason appear together instead of a set of values.

Export previews, Find, shortcut help, calculator results, connection and tool
schema information, and the Pathfinder, type-library and comparison counterpart
choosers also allow you to keep using their source windows. Type-library choices
close when project edits make their catalogue stale. The command palette
dismisses like a popup and runs its selection in the originating pane.

GNOME attaches a modal dialog to its parent window, so dragging the dialog
would drag the whole workbench. On GNOME the workbench keeps dialogs
free-standing: under X11 a modal dialog takes the utility window type, and
under Wayland the compositor is not told which dialogs are modal
(`xdg-dialog-v1`). File, color and font dialogs are Qt's own there, styled
like the rest of the workbench, because GTK's are another toolkit's windows,
which GNOME attaches. A modal dialog still blocks the workbench until it
closes.

Without a remembered size, a workbench opened directly uses three quarters of
the screen's width and four fifths of its height, centered on the screen. A
workbench opened from the startup Quick Start is maximized instead.

The workbench draws its own title bar. Drag the title bar's empty part to
move the window, and double-click it to maximize or restore the window (on
macOS, to do what the system setting for title bar double clicks asks). The
title bar dims while the window is inactive, and full screen hides its icon
and window buttons. The Close button stays neutral until you move the
pointer over it. It then takes a rose tint, distinct from the other controls.
Window buttons and small toolbar icons highlight just around the icon.
The surrounding space still accepts clicks. Tooltips have a soft background
in Light+ and Dark+ and an outline in both high contrast themes.
Dialogs draw a title bar of their own: the dialog's title
in the middle, Close, and Maximize for a dialog that offers it, such as the
quick start. A dialog, a message box included, is wide enough to show its whole
title. When you narrow Export data, Shortcuts or the plugin manager, the
window leaves room for fields and commands that move to a second line.
Widening it again lets you make it shorter. The logo in **Help → About**
sits beside both version lines; a message icon fits one line.

Menu commands keep their icons when switched on. A check mark appears at the
end of the row, after any shortcut, on the right in left-to-right languages
and on the left in right-to-left languages. In light and dark dialogs, checked
options have a quieter fill than the main action. Input fields have their
own outline, which brightens on focus in the dark theme. The cross-reference
and jump lists share the same inset as the buttons below them.

The pseudocode and IR views show the representation selector as a toolbar
label with a chevron. It gains a background on hover or when open, and an
outline on focus. High contrast keeps the outline visible at rest.
A combo box's list drops below it with a 4-pixel inset. A single rounded
gray highlight follows the pointer or the arrow keys. High contrast uses
an outline. Escape closes the list without changing the choice. Submenus,
tree branches, sorted columns and the arrows that scroll a tab bar take the
workbench's chevrons, message boxes its icons, and Qt's file dialog, which the
workbench uses on GNOME, its icons for folders, files, drives and its tool
buttons.

How the rest of the frame is drawn depends on the system:

- On Linux the window has no system frame. It resizes from every edge and
  corner, starting four pixels inside its visible edge. Under Wayland GNOME
  draws no shadow for such a window, so the window draws a ten-pixel shadow of
  its own, and that band resizes the window too, as GNOME's own windows allow;
  under X11 GNOME draws the shadow. Maximized edges remain inactive until
  the window is restored.
- On Windows native hit testing makes all edges and corners resizable, including
  after a file loads. Dragging a maximized edge restores the window and resizes
  it from its visible rectangle. The workbench paints its frame and shadow;
  Windows handles the sizing gesture. Full-screen windows cannot be resized.
- On macOS the window keeps its frame and traffic lights, and its title bar
  turns transparent with the workbench's own drawn under it.

In the standard themes a scrollbar thumb looks narrower at rest and expands
on hover or drag. Scrollbars retain their full clickable width even when they
touch the window's inner resize band. Clicking the track or dragging the
thumb scrolls the view; the surrounding frame and outer shadow still resize
the window.

To keep the system's whole frame instead, set `nativeTitleBar=true` in the
`[ui]` group of the NeverD settings (`~/.config/NeverSight/NeverD.conf` on
Linux); the workbench reads it at startup.

With the window manager's frame under Wayland, GNOME draws no frame and the
one Qt draws resizes only from a few pixels outside the visible edge, so the
last four pixels inside the left, right and bottom edges resize the window
too, under the matching cursor. When Qt updates the size limits of a maximized
window, as on leaving full screen, it tells GNOME the window has no maximum
width but a maximum height, which GNOME reads as a maximum width of zero: the
restored window stopped resizing sideways, and a vertical resize narrowed it.
The window therefore keeps a finite maximum size larger than any screen.

## Loading a new file

Opening a binary NeverD keeps no project for (no `.nddb` beside it and no
sidecar files) with **File → Open** or by dropping it on the window first shows
**Load a new file**, as IDA does. The file name has its own line above the
folder. Hover over the name to see the complete path. The **Load as** list
names every way the engine can read the file, the way IDA writes it: `ELF64 for x86-64 (Shared object) [elf]`,
`Portable executable for AMD64 (PE) [pe]` (listed first), `Mach-O file
(EXECUTE). ARM64 [macho]`, a row per slice of a universal Mach-O file, `EVM
bytecode [evm]`, and `Binary file` last among the built-in loaders.
A row NeverD cannot load is shown greyed
with the reason in its tooltip: a processor NeverD has no lifter for (`NeverD has
no MIPS processor`), a big-endian ELF file, the other slices of a universal file
(NeverD loads the host's slice, else the first). The first row loadable for
the file's contents is chosen, so Enter opens the file as before. A row a loader
took for the file's name alone (EVM bytecode for a `.bin` file whose bytes are
not bytecode) is listed but never chosen by default: the engine reads such a
file as EVM bytecode only when that row is chosen, and refuses to guess when
nothing is. For a format with a known processor, **Processor type** shows
the name and short code from the header instead of an inactive tree. The
processor cannot be changed. Choosing **Binary file** expands the processor
list and placement fields. Switching back hides them without discarding
values typed into the fields. The optional ARM/Thumb modes field still
appears for a 32-bit ARM image. If a value is invalid, the dialog marks
the first field to fix and explains why **OK** is unavailable just below
the fields, above **Analysis** and **Options**. Correcting the field clears
the mark or moves it to the next error.

**Plugins → Plugin manager… → Register processor…** adds a trusted Python
[processor plugin](architecture-plugins.md#open-the-sample-in-the-workbench)
to this list. A successful content probe can select a processor ahead of a
filename guess; a raw ISA can be selected by hand. The plugin owns the
logical address map. Its optional entry is a logical PC, not a file offset.
The same Functions, disassembly, **Space** graph and **F5** views apply.
Listing-only processors cannot supply a graph or pseudocode. Scripts run
with the user's privileges in the analysis process, including during
identification. A project remembers the choice but cannot install a script.

ARM64 and RISC-V Linux boot images with EFI stubs appear as
`Linux ARM64 Image (EFI)` and `Linux RISC-V Image (EFI)` in the load dialog,
Output, and the status bar. EFI applications and drivers show their UEFI type
and processor. These images use the PE loader.

**Binary file** reads any file as one processor's code, as firmware and memory
dumps need. Its processor list reads **Processor type (double-click to set)**
and offers the processors NeverD can decode: x86, x86-64, AArch64, and two ARM
rows, **ARM Little-endian, starting in ARM state** and **ARM Little-endian,
starting in Thumb state**. Both read ARM and Thumb code, as IDA's single ARM
Little-endian processor does; they differ only in the state the code starts in,
which IDA sets with its T segment register. The engine reads the processor from the bytes and the list opens on
it. Each instruction set leaves its own statistics of which byte follows which;
4 KiB windows of the file vote for the set that explains them best, padding,
text and compressed data are passed over, and a set settles the file only when
its family takes nearly all of the vote, from enough of the file and with
enough weight per window: code of a set the model lacks scatters a little
weight and settles nothing. Sets that differ in word size -- 32- and 64-bit
MIPS, PowerPC, SPARC, RISC-V and x86 -- are then told apart by their
instructions: the 64-bit set's code is full of encodings the 32-bit set has
none of (MIPS `ld` and `daddiu`, PowerPC `std`, x86-64 REX.W), read at the
alignment the set's byte-position statistics find. That alignment also tells a
file whose code starts mid-word where to start reading, and **File offset**
fills in. The model knows 28 instruction sets -- MIPS, PowerPC, RISC-V, SPARC,
z/Architecture, 68000, Hexagon, LoongArch, MSP430, AVR, Xtensa, eBPF, Alpha,
PA-RISC and SuperH besides the five NeverD decodes. `scripts/generate_isa_model.py`
trains it from code clang compiles for it and from Debian packages GCC built
(`scripts/isa_model_corpus.json` pins them by hash), and
`lib/loader/Raw/ISAModel.json` records how. `scripts/validate_isa_model.py`
runs the engine on real programs and libraries the model never saw -- Debian
packages for 19 architectures, OpenWrt builds for 10 targets, and builds for
ARC, IA-64 and the MIPS16e code OpenWrt builds busybox as, which the model
does not know -- each read whole and two bytes in: all 180 read right, those
of unknown sets settling nothing. The note under the list says what the bytes
showed ("Read from the bytes: MIPS big-endian (32-bit) 100% of the code, no
64-bit-only instructions"), or that they look like a set NeverD cannot decode
yet, like a family whose instructions do not tell its width, or like no code of
a set NeverD knows; then, as when nothing names one, the processor is the
user's to choose, and the one chosen last time is chosen again. A file that
opens with a Cortex-M vector table names Thumb, its entry point and where the
image sits, and the fields fill in. IDA, by comparison, reads every binary file
as its default processor until told otherwise. **Image base** is the address the bytes
map at, **File offset** and **Loading size** pick the bytes (the rest of the
file when the size is empty), and **Entry point** is where execution starts (the
image base when empty); all are hexadecimal. **Platform** is the platform the
code was built for, whose conventions decompiling follows: how calls pass
arguments, which registers they keep and the sizes of C types. It defaults to
**Detect from the code**: the engine reads it from where calls put their first
argument (`rdi` under System V, `rcx` under Windows), what prologues save and
spill, the thread block and system calls the code reaches, and the system
libraries its text names; when the code shows too little it assumes System V
and says so. IDA, by comparison, leaves a binary file's compiler unknown and
reads x86-64 arguments in System V order, so a Windows function gains phantom
parameters. The Output window reports the platform and the evidence ("Platform:
Windows, read from the code: calls set their first argument in rcx (212)"), and
the status line names it. A flat binary normally opens as one read and execute
segment, `seg000`. A complete arm64 Linux Image can describe its own layout:

- If the EFI sections match the flat file, the loader shows `.text` (read
  and execute) and `.data` (read and write). Early EFI stubs instead have a
  single writable, executable `.text`. The empty relocation placeholder has
  no storage. The boot prefix and any file tail stay separate. A certificate
  table stays on disk, not in kernel memory.
- Without EFI, a checked boot header identifies AArch64, even when the
  branch starts with two zero bytes. The loader uses embedded symbols and
  startup code to distinguish `.text`, `.rodata`, initialization and `.data`.
  Older images can map code and data together in `.init`.

The selected base and `start` still apply when reopening a saved binary
project. A partial file selection or insufficient evidence leaves the
file-backed bytes in `seg000`.

Idle-time function discovery finds
the functions its calls reach and, in x86-64 code, the functions it takes the
address of (`lea rdi, [rip+main]`). The engine keeps the choice, the detected
platform with it, in the project folder's `load.json` (packed into the `.nddb`), so
the file reopens the same way without the dialog. The command line takes the
same choice with `--loader binary --processor aarch64 --load-base 0x80000`
(plus `--load-offset`, `--load-size`, `--load-entry` and `--platform
auto|sysv|windows|darwin`), or `--loader evm`, keeps it too, and `neverd info`
prints the platform and its evidence.

**File → Load file → Reload the input file** reads the input file again
through a fresh worker, as IDA's command does: the bytes are the file's as it
is now, and the saved names, comments and other annotations come back with it.
Unsaved changes are saved or discarded first, as the user chooses. A binary
file shows the dialog again, opened on the choice it was loaded with, so a
wrong processor, base or offset changes without starting over; a processor or
platform the engine read from the bytes is read again.

**Analysis → Enabled**
turns idle-time analysis (function discovery, the reference index and rendering
functions ahead) on or off for the file, **Indicator enabled** shows or hides the status line's analysis
indicator, and **Options → Load debug information** reads the PDB, DWARF or
linker map that belongs to the input. Projects, recent files and files opened
from the command line skip the dialog. The command line lists the same rows with
`neverd identify <input>` (`--json` for the engine's `neverd_identify_json`).

Opening a PE that names a PDB in its CodeView record asks **Load PDB file**, as
IDA does, before the file loads and whether or not the PDB is on this computer.
The dialog shows the path the linker recorded and where a copy with the same
build identity is: at that path, beside the input, or in a directory or symbol
store of the search path. If the copy is elsewhere, the two paths line
up for comparison. The recorded path is secondary to the copy that
will load. Hover to read a shortened path in full. The answer
buttons' accessible descriptions include the full paths.
Choose **Load PDB** to use that copy or **Skip PDB** to open the file
without it. The project remembers your choice. The question does not appear
when opening projects or with **Load debug information** cleared.
If there is no matching copy, **Download PDB** asks the symbol servers
in order, sending only the PDB's name and build identity. The first server
that has the file supplies it. The byte count appears below the progress
bar without moving **Cancel**. The download goes into that
server's store, where every later load, the command line's included, finds it;
the engine checks its identity before the file loads. When no server has it, or
the transfer fails, the dialog offers to try again or to browse for the file on
disk. A copy beside the input that belongs to another build is named as such.

The search path is `_NT_ALT_SYMBOL_PATH` and `_NT_SYMBOL_PATH`, in the syntax
Microsoft's debuggers read (`srv*<store>*<server>;<directory>`). Without either,
NeverD searches the store `neverd/symbols` in the user's cache directory
(`XDG_CACHE_HOME` or `~/.cache`, `~/Library/Caches`, `%LOCALAPPDATA%`) and fills it
from [Microsoft's public symbol server](https://learn.microsoft.com/en-us/windows-hardware/drivers/debugger/microsoft-public-symbols).
A PE is not necessarily a Microsoft product, and a server may have no symbols
for its build. Transfers have a 2 GiB limit, a 30-second inactivity timeout and
a 10-minute overall deadline; a broken connection or a server error is tried
twice more before the dialog reports it. Windows also tries a server's
compressed `.pd_` variant. Symbol-store `file.ptr` indirection is not followed.
The command line searches the same stores, takes the search path as
`--symbol-path`, and with `--download-symbols` downloads a missing PDB the same
way before it loads the file, through the system's libcurl or WinHTTP.

The question is shown only for a newly opened input. Existing project folders,
packed databases and legacy sidecar projects reopen without another automatic
PDB offer, including older projects that did not record an answer. **Skip PDB**,
Escape and closing the question keep the declined choice with the project's
debug settings; reopening or reloading preserves it. To load symbols later,
use **File → Load file → PDB file...**. A manually selected PDB replaces the
declined choice.

Opening an ELF or Mach-O image with DWARF asks **DWARF info found** — *Load
DWARF debug information?* — as IDA does, before the file loads. When the DWARF
is not in the input itself, the dialog names the file that holds it, found in
GDB's order: the `.dSYM` bundle beside a Mach-O image, the file a debug
directory keeps under the image's build ID
(`/usr/lib/debug/.build-id/xx/yyyy.debug`, where distribution debug packages
install it; `NEVERD_DEBUG_FILE_DIRECTORY` lists other directories), the file the
image's `.gnu_debuglink` names, beside it, in `.debug/` beside it or under a
debug directory, and a split `.debug` file named after it (`<image>.debug`,
`<stem>.debug` or `.debug/<image>`). A companion that records another build ID
than the image, or a linked file of another CRC, is passed over, and compressed
debug sections are read expanded. **Load DWARF** loads it, and the Output window names
what loaded; for a `.dSYM` bundle it names the image the bundle belongs to.
**Skip DWARF**, Escape or closing the dialog opens the file without its DWARF, which
the project keeps, so reopening it does not load the DWARF either. IDA's import options
(global names, types, calling conventions, line numbers) are not offered,
because the engine reads DWARF whole or not at all. Projects, files opened with
**Load debug information** cleared, and SBF programs, whose debug information
is never read, are not asked. The command line reads the image without its
DWARF with `--no-dwarf`.

A linker MAP names functions and data by address and nothing more, so a PDB's
or DWARF's names outrank its own. The MAP beside the input (`<stem>.map` or
`<name>.map`) loads only for an image no PDB or DWARF describes: one that has
none, or whose PDB or DWARF the user declined. Only then does opening it ask
**MAP file found** — *Load the MAP file?* — after the PDB and DWARF questions;
IDA reads no MAP. The dialog names the file, the linker that wrote it (link.exe
and lld-link `/MAP`, whose layout Borland's and IDA's MAPs share, lld-link
`/lldmap`, ld.lld, GNU ld or ld64) and how many names it gives, with its first
names in the tooltip, and says whether it belongs to the input's build: a
link.exe MAP records the build stamp, and the others place the output sections
the input has. For a different build the dialog lines up the two build stamps
or the two placements of the same section, or shows how many functions fall
outside the input's code. **Skip MAP** opens the input without those names.
This is the default for a different build; **Load anyway** loads its names
unchecked. For other MAPs the default is **Load MAP**. Escape and closing the
dialog always skip the MAP. The project remembers the choice. The Output
window names the MAP that loaded and the names it added, and says so
when a binary file's MAP, which can be held against the image only as it
loads, does not fit it. The command line reads an image without the MAP beside
it with `--no-map`, names one with `--map`, which a PDB or DWARF still
outranks unless `--no-pdb` or `--no-dwarf` declines it, and takes one of
another build with `--map-unchecked`.

Anyone can write names into a symbol table, to mislead whoever reads the
program. Opening an image with a static symbol table, the table `strip`
removes, therefore first asks **Symbol table found** — *Load the symbol
table?* — before the PDB and DWARF questions. IDA asks no such question; it
follows the PDB and DWARF ones. The dialog shows the table — `.symtab` for ELF
and SBF, the COFF symbol table of a PE, or `LC_SYMTAB` for the symbols a
Mach-O image does not export — with its first function names, global ones
first, and its tooltip lists them. A MinGW PE's table also holds a symbol for
each section an object contributed, at that object's first function or
variable, and each object's `.file` record; like IDA and `nm`, NeverD takes no
name from them. **Load table** uses those names. **Skip table**, Escape or closing
the dialog opens the image as if it had been stripped: its functions take
`sub_` names and their extents come from the code, while the names dynamic
linking needs — imports, exports and `.dynsym` — still load. The project keeps
the answer. The `.symtab` and `.strtab` sections still show in the section
list, since the file has them. The answer covers the symbol table alone:
DWARF and PDB names have their own questions, and `main` is still named when
the analysis finds it from the start-up code. Object files, whose relocations
need their symbols, are not asked. The command line reads the image without
its symbol table with `--no-symtab`.

**File → Load file** loads a debug file into the open image: **PDB file...**
for a PE, **DWARF file...** for an ELF or Mach-O image — a split `.debug` file,
an unstripped copy or a `.dSYM` (the DWARF file inside it), whose machine and
any build ID or UUID must be the image's — and **MAP file...** for any image
but an EVM or SBF program. A MAP of another build asks before it loads. The
image is read again with every debug file it has, in rank order, so a PDB or
DWARF loaded after a MAP replaces the MAP's names, and a MAP loaded after them
fills only what they leave unnamed. The project keeps the files chosen, and
reopening it loads them again; one that no longer loads leaves the project open
without it, with a warning. The command line names a DWARF file with `--dwarf`.

**File → Load file → C header file...** (Ctrl+F9), as IDA parses a C header
into its local types, opens the Local Types editor with a header file's text.
The editor reads its declarations as it reads any, with object-like `#define`s
and `#pragma pack`, shows a problem at its place, and declares the types when
asked; undo takes them away again. In the same editor, a blank draft shows
a C/C++, Rust or Go example without inserting it. The footer tracks the
cursor's line and column. Activate a diagnostic to return to its line.
In a narrow editor the buttons move below the position. A diagnostic
takes space from the editor without moving **Declare**.
A diagnostic without a line clears the previous highlight and leaves the
caret in place. Switching themes preserves the draft and current diagnostic.
Editing the draft or changing language clears the old diagnostics.

**File → Load file → PDB file...** selects a PDB anywhere on disk for the
currently loaded PE. A matching CodeView identity applies its debug symbols and
refreshes function names, the listing and open code views while preserving
user renames, comments and other edits. Output reports the selected path and
whether the identity was verified. A missing, malformed or mismatched PDB
leaves the current session usable.

If the PE has no CodeView identity, the dialog asks whether to use the selected
PDB for analysis after machine and section-layout checks. Confirming loads it
through the same supported analysis path as a matching PDB, including symbols,
types, function signatures and available debug ranges. Output distinguishes
user confirmation from verified build identity. An existing but mismatched or
ambiguous identity cannot be overridden. This route currently supports modern
RSDS PDBs; a matching legacy NB10 PDB uses the ordinary authenticated loader.
The chosen file and analysis mode accompany read-only analysis replicas and
are remembered on reload and in saved databases. Older display-only selections
keep that mode until the PDB is selected again and confirmed for analysis.
The PDB remains an external file. Reopening the database checks a matching PDB
again by its identity, and a PDB confirmed without one must still be the file
that was confirmed. A selection that no longer loads leaves the database open
without it, and Output says why; select the PDB again to restore it. On the
command line, `--pdb <file> --pdb-unverified` makes the same choice for one run.

## Saving and sharing a project

A binary's project is one folder beside it, named after it: `ls` keeps its
project in `ls.neverd/`. Renames, function edits, data items, operand
formats, code edits, local types, bookmarks, the debug files and the type
libraries chosen are written as they are made; comments are staged until **File → Save** (Ctrl+W)
writes them. Saving and quitting write no database.

```text
ls                      the binary
ls.neverd/              its project: commit the folder
  project.json          which build of the binary the files describe
  annotations.json      comments
  renames.json          renames
  functions.json        created, deleted and edited functions
  items.json            code and data definitions
  operands.json         operand formats
  code.json             pseudocode edits: local names, line comments, number bases
  types.json            local types
  load.json             how a binary file is read
  bookmarks.json        bookmarks, as neverd bookmarks keeps them too
  debug.json            the PDB, DWARF, MAP and symbol table choices
  libraries.json        the type libraries added and left out
  .gitattributes        *.json merge=neverd text eol=lf
  .gitignore            /local/
  local/                each user's own, outside version control
    history.json        undo and redo history
    journal.json        the write-ahead journal of an interrupted save
    workbench.json      your location, graph mode and desktop
    writer.lock         the writer lock
```

The folder is meant for version control: a team shares a project through git
as it shares source, without a project server. It brings its own
`.gitignore`, which leaves each user's `local/` out, and `.gitattributes`. A
teammate who clones a repository holding the binary and its project folder
opens the same analysis by opening the binary. Each table is written with
two-space indentation, sorted keys and its rows by address, and the command
line writes the same bytes as the workbench, so a diff shows only the edits.
Files an older NeverD kept beside the binary (`ls.neverd-renames.json` and
its siblings) move into the folder the first time the binary opens.

The `<binary>.neverd/` folder beside the binary is written on purpose, the
first time something is saved there, such as an edit or a load option the
user chose (`--macho-slice`, `--loader`, `--archive-member`). When the
binary's folder cannot be written, as for `/bin/ls`, the workbench and the
command line keep the project in the user's data directory instead
(`~/Library/Application Support/NeverD/databases` on macOS,
`$XDG_DATA_HOME/NeverD/databases` or `~/.local/share/NeverD/databases` on
Linux, `%LOCALAPPDATA%\NeverD\databases` on Windows), beside a copy of the
binary, without a warning.

`project.json` records which build of the binary the project describes: its
name, size and SHA-256. A project opened with another build, as after a pull
brought a new binary but not its project, says so in the output window: its
addresses may not match. The next edit records the build it was made on.

### Working in a team through git

Run `neverd setup-git` once in each clone of the repository: it sets the
clone's merge driver, `neverd merge-project`, which the folders'
`.gitattributes` ask for, in its git configuration, which git does not share.
Commit the binary with its project folder; a large binary suits Git LFS.

- **Pulling while the project is open.** The workbench watches the project
  folder. When git, another tool or a person changes its files, it loads them
  as they are, says so in the output window, and starts the undo history
  there. A comment not saved yet stays on top of what arrived. Files changed
  while no workbench had the project open are taken the same way when it
  opens. Watch registration and project file reads run on a separate I/O
  thread: a slow filesystem or an OS permission prompt does not stop window
  input, opening another project, or closing the window. A completed read
  from a previous project cannot update the current project.
- **Merging.** Two people's edits at different addresses merge without a
  conflict, whichever rows they are beside: the merge driver merges each table
  row by row and a row field by field, and writes the result as the workbench
  writes the file. Only a row both changed differently is a conflict, marked
  as git marks one, both versions in full. Keep one, delete the markers and
  commit. A project file that still holds markers is named when the project
  opens or reloads, and is not loaded until it is resolved.
- **Without the driver**, as in a clone that has not run `neverd setup-git`,
  git merges the files line by line: rows added beside each other conflict.

### The files for scripts and AI agents

Each table is a JSON array of rows, one row per address, `"addr"` a
lowercase hexadecimal string such as `"0x401a2c"`:

| Table | A row's other fields |
| --- | --- |
| annotations | `text` |
| renames | `original`, `renamed` |
| functions | `state` (`created` or `deleted`), `noreturn`, `library`, `static`, `color`, `type` (a C declaration) |
| items | `kind`, `size`, `encoding` |
| operands | `operands`: `[{"operand", "base", "negate", "invert", "type", "delta"}]` |
| code | `views`: per representation, local `names`, line `comments` and number bases |
| bookmarks | `name`, `note` |

`types.json` is a list of declarations, `{"language", "source"}` in the order
they read, and `{"forget": [names]}` for types removed. A script or an agent
can edit the files directly, and an open workbench takes the change at once;
or it can use the command line (`neverd annotate`, `rename`, `function-edits`,
`items`, `operands`, `bookmarks`) while no workbench holds the project, or the
workbench's MCP connection while one does.

A debug file in the binary's folder or below it is recorded relative to that
folder, so the choice holds in a clone that keeps the file. Bookmarks made
before projects kept them stay in the machine's settings and still show; the
next bookmark writes them all into the project.

## Databases

**File → Pack database** writes the project, its binary included, into one
NeverD database, by default next to the input: `ls` packs into `ls.nddb`. It
saves staged comments first. A database is one SQLite file holding the input
itself, the project's tables and the workbench state (location, graph mode,
bookmarks and desktop): one file to keep or send. Each pack is a single
transaction, so a database is never left half written; the input is stored in
independently compressed chunks that compress and expand in parallel, and an
unchanged input is not rewritten.

Open a `.nddb` file directly to continue a project anywhere, even without the
original binary: the input is unpacked into a per-database working directory
and checked against its SHA-256 digest, and a damaged database is reported
instead of loaded. Edits made in an opened database are kept beside its
unpacked copy at once, and **File → Save** writes them back into the database.
Quitting, opening another file or reloading first asks to save them when the
database lacks them. If the project in the database changed after this workbench
opened it or last wrote it, Save asks before it replaces that; the default leaves
the database as it is and the edits unsaved, and **File → Pack database** can
write them to another file. A save that does not reach the database also stops
the quit or the opening it was for. Opening a binary whose `.nddb` sits beside it
restores the saved location, bookmarks and desktop unless the project's own files
say otherwise; when its comment files are missing they are restored from the
database, and a database that describes a different version of the file is
reported and left unused until the next pack replaces it. Closing the window
updates the saved location of a database you opened.

A binary in a folder you cannot write to, such as `/usr/bin` or a read-only
mount, opens all the same. IDA asks for another place for its database; the
workbench keeps the database, the comment files and the writer lock in the
user's data directory, beside a copy of the binary, and says where in the
output window. Opening or reloading the binary again finds them there, and a
copy whose original changed size or time is made again.

Every database carries the SQLite application id `NDDB` (`0x4E444442`) in its
header, so a renamed database still opens as a project and `file` tells it from
other SQLite files (`application id 1313096770`). Another application's SQLite
file is never read or written, even when it is named `.nddb`; it is reported as
not a NeverD database.

## Edits, history and analysis

Comments are staged and saved explicitly; renames, function edits and data
items commit at once (staged comments, even those still on their way to the worker,
are committed first, written behind like the edit; only Save and the questions
below wait for the files). Opening another file, restarting the
worker or quitting with unsaved comments, or with edits a database you opened
lacks, offers Save, Discard and Cancel. Edits
prepared for a session that has since closed are refused, never applied to the
new one. Annotation, rename, function edit and data item commands have bounded undo/redo
history bound to the input hash and sidecar contents; a write-ahead journal
recovers an interrupted save, and foreign edits disable replay instead of
silently applying commands to another state. One worker owns a writable input
through an operating-system advisory lock.

**Edit → Functions → Create function** (P) starts a function at the cursor,
inside another function or in code nothing reaches; **Delete function** stops
treating the current function as one. The last edit at an address decides over
symbols, the function detector and analysis, and the edits are kept in
the project folder's `functions.json`, which the command line reads too (`neverd
function-edits <input> --create <address>`, `--delete <address>`, `--list`).
A function edit drops whole-program analysis results: analysis continues
function by function until **Analyze** runs again.

**Edit → Functions → Edit function** (Alt+P, and Ctrl+E on a row of the
Functions window, as in IDA) opens IDA's Edit function dialog on the current
function: its name, its start and end, its color, the frame sizes IDA lists
and its flags. A new name is a rename. **Does not return** states that the
function never returns, which ends every call to it, over its name and what
analysis proves of its body, in either direction. As IDA passes the flag on,
a caller whose every path ends in such a call, or in a jump to the function,
never returns either: analysis of a single function proves it of the
functions it calls, as the whole program's analysis does, and the dialog
shows it checked for that caller. **Library func**, **Static
func** and the color are notes the dialog and the command line keep;
analysis does not read them, and the listing does not paint the color yet.
You can select and copy the bounds and any known frame sizes, but cannot
edit them here. A dash means the size is unavailable, not zero. **Default**
clears a custom color and is disabled when none is set. NeverD
shows the bytes x86's `ret imm` purges; the other sizes and the flags
**Far function**, **BP based frame**, **BP equals to SP**, **Fuzzy SP** and
**Outlined code** describe IDA's frame model, which NeverD does not keep,
and show disabled. The statements are kept in the function edits sidecar and
go with a deleted function. A rename and a change of the flags are two steps
of the history; a name the worker refuses, such as an automatic name or one
another address has, applies neither. The command line shows and states the same
(`neverd function-edits <input> --show <address>`, `--edit <address> --set
noreturn=true`, `--set color=#RRGGBB`, `--set library=default`).

**Edit → Rename** (N) names any address, as the listing and the pseudocode
show it: a name under the cursor renames what it denotes, otherwise the item
the cursor is on. The dialog shows the target address or identifies a local
variable. When a name already exists, it stays visible beside the reset arrow
below the field. **Restore original name** puts it back into the field and
selects it without applying an edit.

A data name replaces `qword_A410` in its label, every operand
(`mov rdx, cs:pname`) and the C (`fprintf(stderr, "%s: %s\n", pname, msg)`). A
name has no spaces, leads to one address and is never an automatic name such
as `sub_1234`; the engine keeps these rules for every front end
(`neverd_name_check`), and the listing adds its own names, such as a string's.
A local copy may take an import's name, as a PDB or a map file names one,
although the listing, which jumps by name, refuses it. Names are kept in
the project folder's `renames.json`, which the command line reads and writes too
(`neverd rename <input> --addr <address> --to <name>`, `--clear`).

Pseudocode that shows a function's name reads the new one at once, before the
engine has answered: the name stands in each place the text links the function,
as the engine writes it there. The engine's answer is read when it comes, and
where the engine refuses the name, because another address has it, the text
reads again as it did and Output says why. A name the text already spells as a
word, data's name and a local variable's show when the engine has answered.

After an edit the listing reads the lines in view ahead of the lines beyond
it. Where the listing is the view worked in, or the edit renames a function
those lines show, they come with the engine's answer itself; elsewhere they are
read right behind it, so that the pseudocode's page waits for none of them. The
view worked in is the last analysis view to take the keyboard; a dialog that a
command asks with leaves it so.

**Edit → Code** (C) defines native instructions from the selected byte through
one basic block, ending at a branch, return, unmodelled control transfer or
existing code. It uses the image's processor and instruction mode, validates
every instruction and refuses truncated bytes or overlaps with other defined
items. The bytes must be file-backed executable code. It does not create a
function; P does that separately. One press is one undo/redo step, with the
definitions kept in the item sidecar and `.nddb` database. Already defined code
is unchanged. C belongs to the disassembly; source windows keep their keys.

**Edit → Data** (D) makes the item under the cursor a value, and pressing it
again cycles the value through byte, word, dword and qword; **Edit → String**
(A) makes the string that starts there an item, read as the string scan reads
one; **Edit → Undefine** (U) shows the item's bytes as bytes, whatever
analysis reads in them. D or A inside undefined bytes takes just the bytes the
new item needs and leaves the rest undefined, and each press is one step of
undo history. Automatic code belongs to its function and cannot be made data
without deleting that function; code defined with C can be replaced or undefined. The items
are kept in the project folder's `items.json`, which the command line reads and
writes too (`neverd items <input> --data <address> --size 4`, `--string
<address>`, `--undefine <address> --size <n>`, `--clear <address>`).

**Edit → Operand type** shows an instruction operand's number the way the user
picks, as IDA's keys do: **Hexadecimal** (Q), **Decimal** (H), **Binary** (B),
**Character** (R, `'ABCD'` when every byte is printable), **Offset** (O, the
name of the address the number points at), **Change sign** (`_`, the two's
complement with a minus) and **Bitwise negate** (`~`); **Number** (`#`) goes
back to the listing's own choice. Right-clicking an instruction offers the same
forms under **Operand type**. The number under the cursor changes; with
the cursor elsewhere on the line, the line's last number does, and a line
without one is refused. x86, ARM, Thumb, AArch64, SBF and EVM instructions show
operand types; ARM-family immediates keep the decoder's `#` (`#0x1a`, `#-0x10`,
`#0b11010`, `#'A'`, an enumerator as `#NAME`, a structure offset as
`[x20, #_T.Size]`) and count in their first register's width, 32 bits for a
`w` register. An SBF immediate counts in its operation's width, 32 bits for
`mov32` and a store's data for `stb`, and a displacement takes a structure
offset as `[r1 + _T.Size]`; a call target and a byte swap's width keep their
numbers. EVM PUSH data counts in the PUSH's own width, up to the 256-bit word;
an enumerator or a structure offset names at most 64 of its bits. A form
the value cannot take, such as characters for unprintable bytes or an offset to
an address with no name, leaves the listing's number. Each change is one step
of undo history and is kept in the project folder's `operands.json`, which the command
line reads and writes too (`neverd operands <input> --addr <address> --operand 1
--base decimal`, `--negate`, `--invert`, `--clear`; the address lies in
executable code).

**Edit → Operand type → Structure offset** (T, as IDA's) shows the operand as a
member of a structure or union of the program's local types:
`mov rdi, [rcx+_KTHREAD.Process]`. The types are ranked by what the function's
code does through the same pointer. The engine gathers every load, store and
address the function takes through the register's value, copies such as
`mov rbx, rcx` included. A type whose members those accesses land on exactly,
at their widths, comes first; one some access falls outside of comes last. The
search matches type names and their typedefs as an editor's quick open does
(`kthr`, `PKAPC`), member paths after a dot (`irp.curstack`) and `.member` in
every type. The preview shows what the operand becomes and where each access
lands, marked when it lands inside a member, on padding or outside the type.
Green marks an exact fit, amber a partial fit or padding, and red an access
outside the record. The marks and member paths follow theme changes in place.
Here and in **Convert to struct `*`**, Apply waits for the current search.
If nothing matches, clear the filter to return to the previous type and its
preview.
A pointer into a record, as a list entry's is, gets the member it points at
and its delta (`[rcx+(_KAPC.Type-10h)]`). Apply shows the operand as a member
and, unless unchecked, every other instruction that goes through the same
pointer, in one step of undo history. A number (`add rcx, 18h`) takes a
structure offset as an address in the type. The format keeps the type's name,
so a member renamed in Local types shows its new name, and the number returns
where the type no longer has a member. The command line sets it
(`neverd operands <input> --addr <address> --struct _KTHREAD`, `--delta 16`)
and ranks the types as the window does (`neverd types <input> --fit --func
<function> --at <address>`, `--match <text>`, `--access 0x220:8`).

**Edit → Set type** (Y, as IDA's) gives a function a C declaration of the
program's local types, which the decompiler prints and binds each parameter
by, ahead of the debug information. In pseudocode, with the cursor on a
parameter, it types that parameter alone. On an ordinary local or global object,
it sets that value's source type. Elsewhere, and in the disassembly,
it edits the function's whole declaration. The dialog starts from the
declaration as the decompiler prints it. If the declaration cannot be
read, the dialog shows the reason instead of an example to edit. You can
select the explanation and copy it, or press Enter to close the dialog.

Each keystroke reads the text
against the local types, and the dialog then shows one of two things:
- the resulting declaration and, for each parameter, the register or stack
  slot it arrives in;
- where the text stops reading and why (`At column 26: 'NOPE' names no type`),
  where Enter puts the cursor.

The parameter list belongs to the current text only. It disappears when you
edit and returns on a successful check if there are parameters. The parameter
you are editing has an icon and a bold name. Hover over a shortened name or
type to read it in full.

Typing a name lists the local types it matches, ranked as the
structure offset search ranks them; Ctrl+Space lists them at once. A
declaration the user gave can go back to what analysis and the debug
information say. **Edit → Convert to struct *** (in the pseudocode context menu
after Set type, as Hex-Rays offers it) makes the parameter under the cursor a
pointer to a local type. The types are ranked by what the function does
through the register the parameter arrives in, with the same preview of each
access as a structure offset, and the parameter can take a new name in the
same step. Drag the divider to adjust the preview. The dialog remembers
that split. Hover over a shortened candidate to see the full name and score.
Either change is one step of undo history, kept in
the project folder's `functions.json`; callers see the new prototype. Names the user
gave the function's locals stay while the code keeps its locals. The command
line does the same (`neverd function-edits <input> --declaration <entry>`,
`--retype '0=struct _KAPC *Apc' --apply`, `--check '<declaration>'`,
`--edit <entry> --set 'type=<declaration>'`, `neverd types <input> --fit
--func <function> --param 0`).

In the Pseudocode and LLVM C context menus, **Variables and calls** offers
**Split variable**, **Map to variable…**, **Unmap variable**, **Unsplit
variable**, and **Reset variable associations**. Splitting separates
independent used reaching-definition
lifetimes; definitions that meet at one use remain together. Mapping needs a
whole-value copy relationship, compatible scalar widths and noninterfering live
ranges. An entry parameter can be the mapping destination, never the source.
Pseudocode supports scalar locals and exact negative frame slots, including
single-definition frame aliases in the straight-line entry prefix. LLVM C
supports complete scalar local storage and constant frame intervals; its SSA
values already have one definition and are refused as storage edits. Escaping
addresses, partial/overlapping accesses, dynamic indexes, exception entries and
incomplete or over-budget proofs report a reason without committing the edit.

Associations use image hashes, route-specific engine identities and an ordered
source-profile fingerprint, independently of displayed names. They persist in
the project and participate in undo/redo. Removing an association regenerates
the source from the original analysis; dependent later edits with obsolete
fingerprints stay unapplied with a diagnostic. Reset removes the whole chain.
The original machine IR, image, native ABI facts and rewrite authority are not
changed. Local type assertions tied to an older association profile need review.

Ordinary locals and global pointer/scalar objects accept a type from the local
library with the same byte width and floating-point class as the original value.
Select a global in the data listing, an instruction's data operand, or pseudocode
and press **Y** to inspect its declaration and address. This reads the debug
declaration directly and does not decompile an enclosing function. Without a
debug declaration, an exact sized data symbol or explicitly defined scalar data
item supplies its width; an unsized or interior address cannot invent a type.
Global record pointers retain their debug types through temporary values and
private stack spills, so member accesses use the declared layout when the
reaching paths agree. Partial loads and conflicting pointer types remain raw.
For example, setting a local to `struct DEVICE_CONTEXT *` makes accesses at known
member offsets read as `context->State`. Ordinary C uses the chosen declaration
and explicit machine-width conversions. LLVM C retains its scalar storage and
shows the chosen source type beside the declaration, casting that value at field
accesses so arithmetic and PHI copies keep their original bits. A global type
applies in both C routes; local values have separate identities in the two routes.
By-value records, arrays and changes of machine width are refused.

Y accepts existing catalog types with complete C++ names, including namespaces,
nested template instances, type and non-type arguments, and pointer qualifiers.
For example, `sample::Box<sample::Pair<int, unsigned int>, 3> *` selects that
instance's stored layout. Whitespace and adjacent closing `>>` are accepted;
an absent or ambiguous instance is reported rather than instantiated. Name
completion replaces the qualified prefix, and reopening Y retains the original
class identity instead of its generated C identifier. Accepted types restore
known fields and primary Itanium virtual slots in pseudocode, including their
navigation/xrefs. Calls still dispatch through the runtime vtable; unsupported
layouts or missing call evidence retain the raw indirect form.

Variable/object types are source assertions in `code.json`, with the same
transactional history, undo/redo, database packing and replica loading as code
names and comments. A local assertion binds an emitter value to a versioned
fingerprint of the unedited source graph and the input image's SHA-256. Changing the analysis or source options
can make it stale; the view reports this, retains the record and leaves the
analysis type in use. Reset hands the selected type back to analysis. These
assertions do not change machine IR, native ABI recovery or rewrite admission.

Opening a file never starts whole-program analysis. The listing, function list,
references and graph come from the loader and from per-function work: a
decompile, graph or IR request analyzes only the function it names. While the
window is idle the worker first lets the engine add the functions its detector
finds from the image alone (call targets, prologues and format tables), so
binaries without unwind tables list their functions too, and then builds the
reference index in parallel across all cores; references and labels appear when
it finishes, and an explicit cross-reference request completes it at once.
**Options → Analysis → Whole-program analysis** runs the full pipeline when
wanted, and the listing then shows the switch jump tables it recovered as a
classic disassembler does: the table under its `jpt_` name with one slot per
line (`dd offset loc_164C0 - 27444h`, or `dq offset`/`dd rva` for absolute and
image-relative tables), `switch 54 cases` on the compare of the bounds check (on
the instruction that loads the table when no bounds check guards it), `switch
jump` on the dispatch, and on each target a code reference from the dispatch and
a data reference from the table. The table reads with a read reference from each
instruction that loads it, and an image-relative table is named in that load as
`ds:(jpt_14000609A - 140000000h)[rdx+rcx*4]`. The code of each case says which
values reach it, `jumptable 000000014000609A cases 0,3,32` (three or more
consecutive values as a range, `cases 11-31`), and so does each branch to it;
where the bounds check sends the values the table does not cover is named
`def_14000609A` and says `jumptable 000000014000609A default case`. A two-level
switch, which reads a compact index table first (MSVC's sparse switches), also
shows that index table four entries a line under its `byte_` name, `indirect
table for switch statement` (`db 0, 1, 2, 0`). A table is laid out only when the
engine has checked that every slot holds its target, and an index table only
when every entry selects the slot holding its case's target. Cancel removes
queued work; a running engine call finishes unless the worker is restarted.

With idle-time analysis on, the first analysis worker also renders pseudocode
ahead of your first visit, once it has solved its call summaries: smallest
function first, one function at a time, and only after no view has asked it for
anything for a while, longer for a larger function. A function it has rendered
opens without being decompiled, with the text decompiling it gave when the job
reached it. One it has not reached, or one it left to the visit because it is
very large or its size is unknown, is decompiled when you open it. A comment, a new
name for a local or a function, or a number format keeps the renders and the
analysis, so the view reads it at once; a type you give a local or a call changes
that function alone; a function's colour and a data item change no view; a new name
for data costs the renders that spell it, and a function's declaration those of the
function and its callers, which the job renders again; a new type nothing uses yet
changes nothing; a change to a type something uses forgets the renders and the running
analysis reads it at once; any other edit, such as whether a function returns, also
starts the analysis over. The job takes idle time on one core and disk for the compact
text: on a Windows kernel of 25,800 functions, about ten minutes and 200 MB, in
the project's `local/render-ahead`, which you can delete at any time. It also keeps
what the disassembly reads of each function, about 170 MB in
`local/listing-facts`, so a function it has reached opens there at once as well.
Opening the file again reads those renders from the first function you open, with no
second process until you open something they do not answer, and
renders only what the job had not reached. With all of them there, the worker also skips
solving call summaries until you open something the renders do not answer, such
as an IR view or a function that was too large to render. A change to the inputs
(a new build of NeverD, a changed PDB, an edit to what the engine reads) starts
over. It is not repeated for a project in which a worker ended during it, and
it does not run when views open every function under symbolic simplification,
because they would read none of it.

## Call-site types

HighC follows record pointers through local copies, private stack saves and
branch joins, so member accesses retain their field names when those paths
agree on the type. Escaping stack addresses and conflicting types prevent that
inference; combined stores retain their original byte width.

For ordinary Itanium primary vtables in ELF and Mach-O, a typed receiver and
validated relocated slots can identify the declared virtual method. The call
shows a `virtual` comment with the method's name and address-point-relative
slot offset. It still loads the runtime target, so overrides continue to run.
A compatible debug prototype supplies argument types; otherwise the raw call
remains with the name annotation. Secondary tables, virtual-base prefixes and
unbound slots retain their existing representation.

Virtual-method annotations link to the declared method address in both C and
C++ views. C++ uses the qualified `Class::method` spelling; C keeps legal C
identifiers. Double-clicking any part of the published name follows its address,
including names inside these annotations. Ordinary comments and quoted text do
not acquire navigation targets merely by containing the same words.
If a type prevents C++ syntax conversion, certified function names and their
address links still survive in the retained C expressions. The conversion reason
remains visible, and single-line and multiline instruction mappings remain exact.
The same evidence adds `vcall` references to that method and `vslot` references
to its table entry, in both directions. Xrefs show the receiver type and slot
offset, and listing comments label these as virtual references. These describe
the static type's declaration; they do not prove the runtime override target.
Coverage follows functions rendered in this session, including accepted cached
renders. Re-rendering replaces a function's evidence; changing declarations or
invalidating the image clears it. An incoming xref query does not decompile
every unvisited function to infer additional virtual calls. Reopening a still
valid cached view restores its references after an unrelated declaration edit.
Source workers publish accepted evidence to the project owner before the page
is displayed, so xrefs also include calls rendered in another analysis worker.

In either **Pseudocode** or **LLVM C**, put the cursor on a call row and choose
**Variables and calls → Set call type…** from its context menu. Enter a
complete C declaration, for example `int log(const char *format, ...);`, and list the actual trailing types,
one per line, such as `unsigned int` and `const char *`. Use the promoted types
passed by C varargs (`int`/`unsigned int` and `double`, not `char` or `float`).
If a source row contains multiple mapped calls, select the original instruction
in the picker. The declaration's name is a placeholder; the original direct or
indirect target stays in use. The selected call gets this prototype in both C
views. Other calls and the target's global declaration keep their own analysis.
The dialog's **Reset** restores this occurrence; **Reset call-site declarations**
under **Variables and calls** resets every call policy of this function. Undo/redo,
database reopen and read-only replicas use the usual project history.

This feature currently accepts scalar and pointer C ABIs on x64 PE/ELF/Mach-O
and AArch64 PE/ELF/Mach-O. Windows ARM64 accepts fixed and variadic scalar
parameter lists, including floating arguments. Types declared in Local
types can be used as pointer pointees. By-value aggregates and special
conventions require additional ABI support. An unproved register value, incomplete outgoing stack
write or unsupported variadic floating carrier refuses the edit and reports its
reason in Output. No missing argument is filled with an invented value.

## Languages, analysis queries and MCP

The UI starts in English and bundles all 11 project languages; **Options →
Language** switches immediately without reloading the analysis, and Arabic
mirrors the window chrome while code and addresses stay left to right.
The workbench displays known diagnostics in the interface language when
opening files, restoring history, comparing versions and editing types,
operands or patches. Switching languages updates open F5 controls, Quick Start,
the Jump dialog and patch previews in place. It does not request new code or a
new preview, change the selected view or reset a typed jump. The F5 status
and folded section captions follow the language without unfolding the code.
Addresses, paths,
tool output and unrecognized messages stay as received. Previously logged
lines are not rewritten.

**Options → General** groups the theme and listing columns under **Appearance**.
**Pseudocode** and **Opening files** group the defaults for those tasks.
On short screens, scroll the settings without losing the OK and Cancel
buttons at the bottom.

**Theme** chooses NeverD's Dark+, Light+, Dark
High Contrast or Light High Contrast colors, or **System**, which follows the
desktop's light or dark mode and switches to the high contrast theme of the
same brightness while Windows runs a High Contrast theme or macOS has Increase
Contrast on, as Visual Studio Code's `window.autoDetectColorScheme` and
`window.autoDetectHighContrast` do. The high contrast themes outline the
selected or hovered item where the others fill it. Dialog headings,
jump targets and export status icons follow theme changes while the
window stays open.

In Dark+ and Light+, blue identifies instructions and keywords, plum
marks control flow, and warm gold picks out function names. Comments use
a quieter green. Addresses, line numbers and separator rules sit back
from the code. The same distinctions carry into the code blocks in both
Harness chats. A window caption uses the icon of the command that opened
it when there is room. Hovering Close shows a muted red face, not a
persistent change to the icon.

**Options → Colors** and **Options → General** preview the chosen palette
on a short example listing, even with no file open. With the theme list
open, hover or use the arrow keys to try a palette in the sample above it.
**Esc** closes the list and restores the previous choice. General also previews
the address prefixes and the width of the opcode byte column. A `+`
marks omitted bytes. Shorter instructions leave space so the mnemonics
line up. In **Options → Font**, **Appearance preview** shows the same
listing at the selected typeface and size below the writing-system sample.
Only **OK** applies the changes to the workbench;
**Cancel** leaves the current theme, font and listing alone.

**View → Open subviews → Analysis queries** runs the built-in image metadata,
functions and strings queries. Each row shows the query name, with its group
and kind at the other end when space permits. Hover for the full details.
The list gets focus first, so you can use the arrow keys right away.
It widens to fit the commands when space permits. Drag the divider to
choose your own width. Results use the workbench code font. Changing
its size preserves the text selection.
As the pane narrows, the toolbar shows just the icons, then moves commands
that no longer fit into its overflow menu. **Import queries…** adds query
definitions from a versioned JSON file.
**Remove group** applies only to imported groups and removes all queries in
the selected group. Address-based queries use the current address.
These definitions describe read-only analysis operations; they cannot run
scripts or register arbitrary engine operations. See the manifest schema in the
[worker protocol](../tools/neverd-worker/PROTOCOL.md#declarative-contribution-manifests).

### Analysis queries from the CLI

The CLI exposes the same categories of analysis directly. Each command below
accepts `--json` for scripts; its output schema and selection options belong to
that command, rather than to the GUI query registry.

| Query operation | CLI example |
|---|---|
| `metadata` | `neverd info binary --json` |
| `functions` | `neverd funcs binary --json` |
| `strings` | `neverd strings binary --json` |
| `disasm` | `neverd disasm binary --func=main --json` |
| `decompile` | `neverd decompile binary --func=main --json` |
| `xrefs` | `neverd xrefs binary --addr=0xADDRESS --json` |

Use `neverd <command> --help` for each command's options. To reuse a query,
save its command and options in a text argument file, for example
`functions.args`:

```text
funcs
--json
```

Run it against any input with `neverd @functions.args binary`. Quote argument
values containing spaces. Argument files contain CLI arguments, not the GUI's
JSON query definitions; GUI manifests are imported through Analysis queries.
The separate `neverd plugins` command lists or runs executable plugins.

### MCP connections

**View → Open subviews → MCP connections** starts connections only on
request. For a local stdio program, enter its arguments as a JSON array
of strings. Editing the array clears a validation message without connecting.
Streamable HTTP supports TLS verification, optional bearer credentials and
a custom CA file. Open **Schema** on **Tools** to inspect the selected tool.
The schema window keeps its original tool name even if you switch tabs.
**History** keeps parameters, results and cancellation states. Switching the
interface language keeps the current tool and its draft arguments. You can
disconnect while a connection is starting. For stdio, **Connect** becomes
available again when the previous process exits. After reconnecting, select
a tool again before calling it.

MCP is an interoperability client, not a model provider. NeverD's own MCP
server, the native, Qt-free `neverd-mcp` installed beside the worker, uses
MCP **2025-11-25** newline JSON-RPC and runs the engine
in its own process:

```sh
neverd-mcp --file /absolute/path/to/binary
```

To share the open GUI project, enable session sharing in MCP connections and
copy its credential-file path for:

```sh
neverd-mcp --attach /absolute/path/to/credentials.json
```

Attachment queries the same worker and revision, never starts another project
writer, and ends when sharing or the GUI closes or the project changes. See
[MCP details](../tools/neverd-mcp/README.md).

## Packaging and qualification

`cmake --install build-gui --prefix dist` invokes Qt's deployment script for
the Widgets, Svg and Sql plugins. The matching engine and its dependencies must
be included in a distributable package. Initialize the signature submodule
with `git submodule update --init signatures` before packaging. The desktop
installer ships the runtime packs under `bin/signature/` on Linux and Windows.
macOS release bundles omit the signature tree; download or extract
`neverd-<version>-signatures.tar.xz` into
`~/Library/Application Support/NeverD/signature`. Pass
`-DNEVERD_BUNDLE_MACOS_SIGNATURES=ON` or `package_macos.py --bundle-signatures`
to keep the previous in-bundle layout. macOS can create an ad-hoc signed
development bundle with:

```sh
python3 tools/neverd-gui/package_macos.py --build-dir build-gui \
  --engine /absolute/path/to/libneverd.dylib \
  --qt-dir /path/to/Qt/6.12.0/macos --output dist/NeverD.app
```

This produces an ad-hoc signed development application, not a notarized
release. Test native dialogs, IME, accessibility, mixed-DPI screens and platform
packaging on each target platform before a public release; automated offscreen
tests do not prove those properties. On macOS, native image/cursor conversion
and accessibility ownership require separate checks; a Cocoa plugin fix does
not repair QtGui's color-space lifetime. The packaging guide records the
corresponding upstream fixes and probe commands. `--startup-benchmark` writes startup
milestones from main entry to the first painted listing of the opened file; see
the [benchmark harness](../tools/neverd-gui/benchmarks/README.md).

See the [packaging guide](../tools/neverd-gui/PACKAGING.md) for dependency and
license inputs, and the [qualification record](gui-qualification.md) for
measured evidence and remaining release criteria.

## Interactive byte patches

Press **J** in an analysis view or Hex to open Patch. Fixed second keys are J (NOP),
A (assemble), B (bytes), F (fill a selected instruction range), G (always
branch), N (never branch), I (invert), S (skip call), K (skip with a return
value), C (immediate), W (rewrite function), R (restore), P (patched bytes),
and E (export). They apply only while the menu is open. The same actions appear
under Edit → Patch and in the context menu, filtered by engine evidence.
IDA 9.5 Hex-Rays uses Z for `hx:JmpStrucDef`; J avoids that conflict.

In disassembly and Hex, **JJ** applies NOP immediately; **JG**, **JN**, **JI**
and **JS** also apply the selected single-instruction change after engine
validation. **Ctrl+Z** undoes it; **Ctrl+Shift+Z** redoes it. Value edits,
selected-range fills and source edits retain their confirmation preview.
Fast second taps are retained while the menu loads its available actions;
Escape cancels them, and holding a key does not repeat a patch. A session
change closes the menu. **JR** restores the changed runs intersecting the
current instruction, including changes confined to its operands.

Keyboard Patch menus open beside the caret in the active listing, graph,
pseudocode/IR or Hex pane, including floating panes. They do not follow a
mouse pointer left in another pane. The originating view is retained while
the worker prepares the menu or editor.

Assembly edits appear in the listing with a live encoding and instruction
coverage preview. Intel and AT&T syntax, the current PC and the loaded ARM or
Thumb mode come from the engine. Shorter encodings are padded with NOPs;
replacing following instructions requires the explicit overlap checkbox.
Pasted frame-variable names use the listing’s explicit displacement bindings;
unknown or ambiguous names are refused. SDK and Python callers can supply their
own `symbols` map, and CLI callers can pass `--symbols` JSON.
Enter applies, Escape cancels, and Up/Down moves between loaded listing rows.
The blue Apply button uses the same primary-action style as Jump. The top-right
Close button and Cancel discard the editor's uncommitted input and return focus
to the originating view; Enter on either focused dismissal button also cancels.
The editor opens below the current row when it fits, or above it near the
bottom edge, and stays inside its pane. Drag its title to move it; preview
updates retain that position, and resizing the pane keeps it within reach.
The preview area is sized before the first paint and retains its size when
results or errors arrive. Longer output scrolls inside it without resizing
or moving the editor.
The title, buttons and other controls use the ordinary arrow pointer; text
fields and selectable preview text use the text cursor.
In Hex, **F2** edits the current byte; Enter or F2 applies and advances.
No editor commits a stale preview after the session revision changes.

Patch commits, undo, redo and restore retain the Functions and Names tables
while fresh pages are compared in the background. An unchanged inventory
does not reset the table, selection or scroll position. Actual name, order or
inventory changes are still published; opening another project discards the
previous project's rows. Analysis caches remain revision-fenced.

Patched listing rows have a marker and tint; patched hex bytes are underlined
and tinted. The patch tint remains visible on the current row and selected
bytes immediately after a successful edit. Output records the committed
address, byte count, before/after bytes and available decoded instructions;
restore, undo, redo and binary production also report their results. Previews
and cancelled edits do not produce a success entry. Long byte and instruction
summaries are bounded; the Patched bytes table retains the full details.
**Ctrl+Alt+P** opens original/current bytes and the action kind.
Select rows and use Delete or Restore selected original bytes to revert them
as one history command. Undo/redo, reopening and NDDB packing retain the
optional `patches.json` overlay. The input file remains unchanged.

Pseudocode constant edits currently admit direct scalar assignments or returns from an x86 MOV immediate. Folded arithmetic, casts and lines with several literals are refused. Pseudocode literal edits require one canonical instruction, one encoded
immediate and an exact value match. Branch actions require a unique mapped
conditional transfer. NOP requires complete instruction-effect coverage;
ambiguous, folded or unmapped source is refused. Source edits offer before and
after C in the preview details, or the decompilation failure with machine bytes.

Rewrite function in C prepares HighC, an entry mapping and original symbol
bindings. Choose clang, NeverC or GCC and optionally its executable. An optional
original-body binding names a declaration that calls the saved original
function. Compilation produces a new binary and a receipt, with Open and
Compare actions. Export and reopen existing byte patches before this operation.

Produce patched binary replays the overlay from the immutable input snapshot
into a new, exclusively created file. Existing destinations are refused. PE
checksums are recomputed when originally present. Authenticode and Mach-O code
signatures require explicit unsigned export, which removes their metadata;
this operation does not re-sign. Relocations, zero-fill, ambiguous mappings,
dyld shared-cache images and ELF load metadata are refused. The overlay limits
are defined in `include/neverd/patch/Limits.h`; the worker also bounds its
history payload. Edits made outside the worker require reloading its history.

```sh
neverd patch-bytes program --address 0x401000 --kind nop
neverd patch-bytes program --address 0x401000 --kind nop --apply
neverd patch-bytes program --address 0x401000 --revert
neverd patch-bytes program --export -o program.patched
```

Python exposes `preview_byte_patch`, `apply_byte_patch`, `revert_byte_patch`,
`byte_patches`, `save_byte_patches`, `load_byte_patches`, `assemble` and
`export_byte_patches`. Applying changes memory; saving is explicit. Saving
refuses an externally modified patch sidecar instead of overwriting it.

## External process plugins

Use **Plugins → Plugin manager…** to import a process manifest, change saved
enablement, retry activation, inspect a diagnostic or uninstall a registration.
Filter by name, ID or path. If only an ID or path matches, look for the
matching text in the name column. Use Up, Down, Page Up and Page Down to
browse the results while typing. Enable and Disable share a button, so
the controls beside it stay in place. In a narrow window, commands for
the selection move below Import and Register. Long names and versions keep
their endings so you can tell similar entries apart. The details keep the
full version and path. If nothing matches, the previous details disappear and
commands for that plugin are unavailable. You can still import. Clear the
filter to return to the last visible plugin, if it is still installed.

Widen the manager to read the list and details side by side. Narrow it to
put the details below the list. Text selected in the details remains selected
as the layout changes.

The details pane shows the version and ID beside the plugin name. Compare
**Enabled on startup** with **Activation** to see whether the requested
setting matches the current state. Any diagnostic follows these fields.
The full manifest path remains selectable, even when it wraps.
Commands and task history are grouped by plugin name and stable ID. Context
menu settings choose direct actions with optional icons or a Plugins submenu.
Hover over a shortened command to see its name and ID. Use **Tab** and
**Shift+Tab** to move between the placement, icon path and browse button.
Enter a built-in icon name or browse for an image to preview it beside the
command. The name stays in place while you type the path. If the icon
is unavailable, pressing **OK** scrolls to the field
and selects the path. **Restore Defaults** resets the placement and icon
for every command. Choose **OK** to apply the changes or **Cancel** to
keep the previous settings.
The task pane starts hidden and opens on invocation. Providers run outside the
GUI; their shared task runtime survives closing and recreating that pane.

See [GUI process plugins](gui-plugins.md), [NPH](plugin-host.md) and the
[independent SDK examples](process-plugin-sdk.md) for authoring and verification.

See [stack frame corrections](gui-stack-frame.md) and [arrays, alignment and enum operands](gui-data-presentation.md).

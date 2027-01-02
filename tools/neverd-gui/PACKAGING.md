# Desktop distribution

GUI, Harness and their analysis helpers belong to one installed desktop product.
The GUI's standalone build and the repository build with GUI enabled include
Harness by default. The `neverd-desktop` target builds GUI, Harness when enabled,
worker, MCP, the plugin-host CLI and the engine CLI when available. One install puts
the Windows/Linux executables together in `<prefix>/bin`, sharing the selected
Qt runtime and plugins. Harness stays a separate executable and does not link the
GUI or analysis engine.

Before packaging, initialize the pinned packs with `git submodule update --init
signatures` in the repository root. The desktop install and standalone macOS
packager require the runtime trees, including `linux-kernel` and `features`,
but exclude the checkout metadata, generators and test corpus. Verify
`bin/signature/` in Linux and Windows products. macOS release bundles omit
`Contents/Resources/signature` and the `MacOS/signature` and `bin/signature`
links so the signed app stays small. Build the standalone archive with
`python3 scripts/package_signatures.py --version <version> --output dist`.
Pass `--bundle-signatures` to `package_macos.py`, or
`-DNEVERD_BUNDLE_MACOS_SIGNATURES=ON` to a Darwin install, to keep the old
in-bundle layout. Automatic application on open is opt-in under
**Options → General**.

Initialize `signatures` in **each worktree** that should stage its own data.
After initialization, build `copy_sigs` via `scripts/build.py`. The build
tree's `bin/signature/` is a real directory; a local `.app` links to it as
`Contents/MacOS/signature -> ../../../signature`. Without the submodule,
a local download repairs the target, not the link. A local ad-hoc signature
uses the same layout. A certificate-signed macOS build without bundled data
downloads into `~/Library/Application Support/NeverD/signature/` instead.
See [signature lookup](../../docs/signature-selection.md).

Harness-enabled installs include `bin/neverd-harness`, which serves both the
standalone Harness window and the native chat plugin. On Windows and Linux the
plugin module and `plugin.json` are in `bin/plugins/neverd-harness-ui/`. The
workbench resolves `plugins/` beside its executable. On macOS the package is in the
workbench bundle's `Contents/PlugIns/neverd-harness-ui/`. The workbench registers
and enables the bundled package on first use. The plugin manager can disable
it and retains that preference when the installation moves or is upgraded.

When upgrading a manually staged installation, install into a fresh prefix
and replace the previous distribution as a unit. The CLI commands remain
`neverd` and `neverd-harness`. Update shortcuts and scripts that launch the
graphical applications:

| Previous executable | Current executable | Packaged macOS app (unchanged) |
| --- | --- | --- |
| `neverd-qt` | `neverd-gui` | `NeverD.app` |
| `neverd-harness-qt` (formerly `neverd-agent-qt`) | `neverd-harness-gui` | `NeverD Harness.app` |

Windows adds `.exe`. On Windows and Linux, run
`neverd-gui --register-link-handler` again if you registered `neverd://`.
Harness keeps [existing data directories](../neverd-harness/README.md#upgrading)
and resolves a missing saved workbench executable in the same installation.
The former `neverd-agent` CLI was called `neverd-agent-cli` in early builds.

For standalone development builds, configure a fresh build directory after
the source directory rename. CMake caches the absolute source path.

NeverD embeds zlib and its core acceleration libraries. The CLI, worker and MCP
server share `libneverd`; Qt libraries and required plugins ship dynamically
beside the desktop application. A prebuilt Qt library can depend on its own
dynamic zlib even though NeverD uses static zlib. Keep that private Qt dependency
in the package.

## Short commands

By default each program also has a shortcut in `bin/`:

| CLI | GUI | Product |
| --- | --- | --- |
| `nd` → `neverd` | `nd-gui` → `neverd-gui` | NeverD |
| `ndh` → `neverd-harness` | `ndh-gui` → `neverd-harness-gui` | NeverD Harness |

`ndh-tui` opens the [Harness terminal workspace](../neverd-harness-tui/README.md).

Only supplied programs get shortcuts. Use the full names for CMake targets
and application settings. Windows uses `.cmd` launchers. On macOS, GUI shortcuts
run the actual bundle executable so Qt finds its private plugins. Linux shortcuts
and macOS CLI shortcuts are relative symlinks. Add the product's `bin/` to
`PATH` to use them from other directories. No shell profile is modified.
For a prefix where a short name is already in use, configure a fresh build
with `-DNEVERD_COMMAND_ALIASES=OFF`. The single-app macOS packaging helper
does not produce a separate `bin/` directory.

## Qt baseline

Use Qt 6.12, currently pinned to 6.12.0 in the desktop CI. Rebuild the GUI
and native Qt plugins against the same Qt headers, compiler, architecture and
runtime shipped in the package. Private Gui/Widgets APIs do not provide a
version-independent ABI. The CI kit is a build/test input, not a qualified
redistributable.

Before distributing a source build of Qt 6.12.0, apply the official QtBase
security fixes from the [Qt 6.12 download directory](https://download.qt.io/official_releases/qt/6.12/):
`CVE-2026-105924-qtbase-6.12.diff`, `CVE-2026-105943-qtbase-6.12.diff`, and
both `CVE-2026-116337-qtbase-6.12-0001.diff` and
`CVE-2026-116337-qtbase-6.12-0002.diff`. Record source and patch hashes and
retain the patched corresponding sources. A prebuilt kit must independently
establish that it contains these fixes; its version string alone is insufficient.
Review advisories for any additional Qt modules shipped by a custom kit.

The checked-in older Qt license catalogs are historical inputs, not licenses
for Qt 6.12. Supply a catalog generated from the exact Qt 6.12 source/build;
do not rename an older catalog to satisfy the packaging check.

## Linux and Windows

The GUI's CMake install runs Qt deployment and then completes and audits the
runtime dependency closure. `NEVERD_BUNDLE_DESKTOP_RUNTIME` defaults to `ON`.
Standalone builds import the matching engine through `NEVERD_ENGINE_LIBRARY`
(and `NEVERD_ENGINE_IMPLIB` on Windows); set `NEVERD_DESKTOP_CLI` to include its
matching CLI executable, on Linux with the `neverd-cli` beside it. An integrated
build includes the `neverd` target.
`NEVERD_DESKTOP_QT_LICENSES` supplies the matching Qt license/attribution catalog;
the checked-in catalog is selected automatically only for Qt 6.11.1.
`NEVERD_DESKTOP_EXTRA_LICENSES` supplies notices for additional bundled runtime
libraries. Core, zlib and KDDockWidgets notices are installed automatically.
`NEVERD_DESKTOP_RUNTIME_LIBRARIES` lists additional libraries opened by name
instead of linked directly. On Linux it defaults to available HarfBuzz and
OpenSSL libraries, used by FreeType auto-hinting and Qt's TLS backend. Extend
this list for additional runtime-loaded features in a custom Qt kit.

```sh
cmake -S tools/neverd-gui -B build-gui -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=/path/to/Qt/kit \
  -DNEVERD_ENGINE_LIBRARY=/path/to/core/bin/libneverd.so \
  -DNEVERD_DESKTOP_CLI=/path/to/core/bin/neverd
python3 scripts/build.py build-gui --target neverd-desktop-archive --parallel 4
```

The archive target writes `dist/neverd-<version>-windows-<arch>.zip` on Windows
and `dist/neverd-<version>-linux-<arch>.tar.xz` on Linux. Extract the whole
directory. Run `bin/neverd` or `bin/neverd-harness` in a terminal, or open
`bin/neverd-gui` or `bin/neverd-harness-gui` for the corresponding window.
A standalone CLI archive without the GUI applications or `signature/` is
`python3 scripts/package_cli.py --source build-release --release-id <version> --output dist`,
or the `neverd-cli-archive` target. Those archives are named
`neverd-<release_id>-cli-<platform>.tar.xz` or `.zip`.
The archive target builds `neverd` (`neverd.exe` on Windows), with the optional
`nd` shortcut. If the input already contains `neverd-worker`, `neverd-mcp`,
`neverd-web-mcp` or `neverd-plugin-host`, the packager keeps those independent
programs and their dependencies. It does not require them in a CLI-only build.

The CLI archive includes `bin/neverd-harness-tui` and `bin/ndh-tui` (a relative symlink on Linux and macOS; `ndh-tui.cmd` on Windows), together with `neverd-harness`, the Monty runtime `neverd-harness-python`, and the Qt libraries and plugins they need. Shared libraries and the existing Python runtime are reused. The `neverd-cli-archive` target builds these programs when Harness is enabled. For release packages, pass `--require-tui` to `scripts/package_cli.py`; use `--tui-source <build-or-prefix>` if the terminal workspace was built separately from the engine CLI.

Both distributions include `bin/skills/neverd-cli/SKILL.md` and its local
references. The `wasm`, `cil`, `bytecode`, `bytecode-observe`, `sigmaker` and
`bench` commands are part of `neverd`. Use `emulate --options-file` for a
file-based process request. Keep the matching runtime libraries and the skill
tree when moving or updating an installation.

On macOS the standalone CLI archive embeds CPython and omits Tcl/Tk, tkinter and idle. The CLI does not use them, and the python.org Tcl framework cannot be ad-hoc signed because it carries unsigned helper scripts.

Both Windows ZIPs must contain `bin/neverd.exe` at the archive root. Keep
the version in the filename, not in a wrapper directory: older updaters
rename the staging directory in place and cannot move a nested payload.
For manual installs, extract into a dedicated empty folder. Do not wrap the
files again when publishing. Generate checksums and the update manifest from
the final ZIPs. `scripts/generate_update_manifest.py` rejects Windows update
ZIPs missing that root-level path. Linux and macOS tar archives keep their
top-level directory.

On macOS, pass the whole build or installation prefix, not an isolated copy
of `bin/`. The packager resolves dependencies in the original layout, including
the engine under `NeverD.app/Contents/Frameworks/` and the matching ICU data
library for the Web archive reader. Standalone commands use their local
libraries without keeping search paths into the app or build machine.
Re-signing preserves existing engine-host entitlements; it does not enable
a missing virtualization backend.
Windows CLI archives include the MSVC runtime DLLs imported by their binaries,
matched to the target x64 or ARM64 architecture. The CMake target passes the
compiler's redistributable directories to the packager. Direct invocation on
Windows discovers the installed Visual Studio redistributables; repeat
`--msvc-runtime-dir <directory>` to supply directories explicitly, for example
the `bin` directory of a matching desktop package. Packaging fails if a required
matching MSVC runtime DLL cannot be found.
Windows executables have the `.exe` extension. Harness entries are included when
Harness is enabled. The archive includes the deployed runtime, file icons and
the dependency audit. To inspect just that payload before compression, run
`cmake --install build-gui --component NeverDDesktop --prefix /path/to/stage`.

Debian and Ubuntu can also build a `.deb` with `neverd-desktop-deb`. Arch
Linux can build a `.pkg.tar.zst` with `neverd-desktop-arch`. Use the same
build command above with the desired target on the target distribution, with
`dpkg-deb` or Arch's `base-devel` installed. Run the Arch target as a regular
user. Both targets reuse the tar.xz payload and write the native package to
`dist/`. They place the private runtime in `/opt/neverd`, expose commands in
`/usr/bin` and register the Qt entries through `/usr/share`. Build on the
oldest supported distribution for each architecture. The native package declares
that build host's glibc baseline.

Nightly Debian packages for both amd64 and arm64 are named
`neverd_<version>.nightly.<YYYYMMDD>_<arch>.deb`. The packager replaces hyphens
in the release ID with dots and keeps the separate Debian revision `-1` in the
package's control file. To package a cross-built Linux archive with the same
naming, run:

```sh
python3 tools/neverd-gui/package_linux.py deb /path/to/neverd-<release-id>-linux-aarch64.tar.xz --version <release-id> --arch aarch64
```

### Cross-compiling Linux arm64 on an x86_64 host

Configure with a toolchain file that sets `CMAKE_SYSTEM_NAME Linux` and
`CMAKE_SYSTEM_PROCESSOR aarch64`, the aarch64 Qt kit in `CMAKE_PREFIX_PATH`,
`QT_HOST_PATH` pointing at the host Qt kit, and the arm64 Python development
library, for example `-DPython3_LIBRARY=/usr/lib/aarch64-linux-gnu/libpython3.13.so`
and `-DPython3_INCLUDE_DIR=/usr/include/python3.13`. Enable the arm64 multiarch
packages first:

```sh
sudo dpkg --add-architecture arm64
sudo apt-get update
sudo apt-get install gcc-aarch64-linux-gnu g++-aarch64-linux-gnu clang lld patchelf \
  libpython3-dev:arm64 zlib1g-dev:arm64 libssl-dev:arm64 \
  libgtk-3-0t64:arm64 libwayland-cursor0:arm64 libwayland-egl1:arm64 \
  libice6:arm64 libsm6:arm64
```

The GTK, Wayland, `libICE` and `libSM` runtime libraries are loaded by the Qt
platform and GTK theme plugins. Qt's dependency deployment resolves them from
the target multiarch directories, so the desktop package is incomplete without
them. `patchelf` relocates the bundled libraries.

Qt 6 does not generate Linux runtime deployment when `CMAKE_CROSSCOMPILING` is
set. For cross-built Linux packages the project generates the equivalent
deployment with Qt's generic deploy path, so the Qt libraries, plugins and QML
imports are installed as in a native build. The install also stages the target
`libpython` in the build tree's `bin/` with a RUNPATH into the package `lib/`
directory, so its `libz` and `libexpat` dependencies resolve to the bundled
copies instead of conflicting with the system copies.

The `neverd-desktop-deb` and `neverd-desktop-arch` targets are only defined for
native builds. Package a cross-built archive with `package_linux.py` as shown
above, using the archive's original CPack file name so the top-level directory
matches. For Arch packages the packager sets `CARCH` to the target architecture
(`aarch64` for arm64), so `makepkg` accepts the package on an x86_64 host:

```sh
python3 tools/neverd-gui/package_linux.py arch /path/to/neverd-<release-id>-linux-aarch64.tar.xz --version <release-id> --arch aarch64
```

Use the platform's engine/CLI filenames on Windows. Multi-config generators
also require `--config Release` for both build and installation. Build the
engine with `NEVERD_ENABLE_PYTHON_PLUGINS=OFF` for a package without Python.
For a Python-enabled Windows engine, set `NEVERD_DESKTOP_PYTHON_RUNTIME` to
the extracted official CPython embeddable distribution matching that engine's
Python version and architecture. Installation includes its DLLs, standard-library
archive, native extension modules, path configuration and license; the runtime
audit also checks the extension modules. The embedded runtime does not replace
the separately configured interpreter for process plugins. An unresolved Python
runtime dependency stops packaging. MSVC builds install the selected compiler's
redistributable libraries; the Python archive's bundled older VC runtime does
not overwrite them.

On a cross-compiled Windows ARM64 build, the interpreter found by CMake may be
the host x64 Python. The engine build stages that interpreter's runtime DLL only
when its PE machine matches the target. Otherwise it takes the DLL from
`NEVERD_DESKTOP_PYTHON_RUNTIME`, or from directories listed in
`NEVERD_WINDOWS_PYTHON_RUNTIME_DIRS`, such as an extracted ARM64 embeddable
distribution. The build and the CLI packager reject mismatched Python runtimes.

With the integrated Linux build, select the same Python major/minor interpreter
and development library. The installer stages its standard-library modules and
native extensions under `<engine-dir>/python/lib/pythonX.Y`, not site-packages
or user startup hooks. The installed engine uses this private home and looks
for its adjacent libraries before Linux's LD_LIBRARY_PATH. This keeps a
development interpreter with the same SONAME but different built-in modules
from overriding the packaged CPython. Windows
uses the embeddable runtime's `._pth`. Both install `sdk/python` and
`plugins/architectures/zenella` beside the engine. CPack rejects incomplete
Python-enabled archives. To keep that runtime in a standalone CLI archive,
pass the **extracted desktop prefix** to `scripts/package_cli.py --source`;
a bare build directory need not contain a portable Python runtime.

The manual [Desktop packages](../../.github/workflows/desktop-packages.yml)
workflow builds Windows x64 and Linux x86-64 Release archives with the real
Python host. It does not publish a release. To repeat its acceptance check,
build `neverd-desktop-archive` and `neverd-gui-processor-tests` with testing
and real worker tests enabled, then run
`python3 tools/neverd-worker/tests/installed_zenella.py build-package`
with Python 3.12. It extracts both products to a fresh path, uses the
installed example to make a synthetic image, and checks automatic recognition,
disassembly, CFG and source without a registry or explicit plugin path. The
Qt test drives Open and F5 against the extracted desktop worker.

Harness additionally needs Qt Quick, QuickControls2 and its platform credential
dependencies listed in the [Harness build guide](../neverd-harness/README.md#build-and-run).
`NEVERD_BUILD_HARNESS` is `AUTO` by default: the Harness is built when its
dependencies are present, and configuration says which one is missing
otherwise. Pass `ON` to require it, or `OFF` for a workbench-only desktop
product; the enabled component set determines the install and runtime audit.

Linux deployment requires `patchelf`. Libraries and plugins receive paths
relative to the installed package. Original absolute paths and build-relative
`$ORIGIN` paths remain available during dependency discovery, then external
paths are removed before the final audit. glibc, the ELF loader and graphics dispatch
libraries remain operating-system dependencies; other required libraries are
copied privately. Build on the oldest supported Linux baseline: bundling Qt
does not lower the glibc requirement of the compiled binaries. Windows keeps
system DLLs under the actual `SystemRoot` external and bundles non-system
dependencies with the executables. A vendor directory named `Windows` is not
treated as the operating system.
Build natively for the selected architecture and keep Qt, engine and CRT
configurations consistent.

Only Qt's local SQLite driver is retained. Missing required files, unknown SQL
drivers, unresolved dependencies, conflicting library names and dependencies
that still resolve outside the completed package stop installation.
`share/neverd/dependency-audit.txt` records hashes of the deployed runtime.
The collector validates parent directories before writing or removing files;
escaping, dangling and absolute symlinks stop installation. It replaces patched
files, copied libraries and the audit without modifying shared hard-link inodes.

The Linux collector regressions use small real ELF files to check transitive
dependency relocation, missing libraries and SQL drivers, and preservation of
files outside the installation:

```sh
python3 tools/neverd-gui/tests/test_desktop_runtime.py -v
```

With Clang, `lld-link` and `llvm-objdump` available, the same suite also checks
real PE import tables for x86, x64 and ARM64 in Debug and Release. Set
`LLVM_OBJDUMP=/path/to/llvm-objdump` when the executable has a versioned name.
These cross-compiled fixtures validate DLL collection and exclusions; they do
not execute Windows code or qualify native Windows runtime behavior.

To test upgrades from older Windows releases, run the packaging tests with
Windows PowerShell (or `pwsh` on other hosts). They replay the 20261226
updater's directory swap against newly generated x64 and ARM64 ZIPs and
compare the installed files with the archive, without launching the binaries.

```sh
python3 -m unittest scripts.tests.test_package_cli_windows -v
python3 tools/neverd-gui/tests/test_desktop_archives.py -v
```

Move the completed install directory away from the build tree and test it with
developer environment variables cleared. For Linux, launch a native X11 or
Wayland session (or `xvfb-run` for a headless local check):

```sh
env -u LD_LIBRARY_PATH -u QT_PLUGIN_PATH -u QT_QPA_PLATFORM \
  -u QML2_IMPORT_PATH -u QML_IMPORT_PATH \
  PATH=/usr/bin:/bin /path/to/moved/NeverD/bin/neverd-gui --smoke-test
```

Also open a binary through the bundled worker and run the bundled CLI. Verify
that loaded Qt and non-system dependency paths stay inside the package. Linux
checks do not qualify Windows or macOS runtime behavior. Before public release,
retain the matching Qt/dependency notices and corresponding sources, and apply
the platform's signing and release qualification process.

## Windows installer package

On Windows, `neverd-desktop-archive` builds both the portable ZIP and
`dist/neverd-<release-id>-windows-<arch>-setup.exe`, for `x64` and `arm64`.
The installer uses NSIS 3 because the same script builds on Windows and Linux.
It reuses the audited CPack staging tree, so its contents match the desktop ZIP
and include `bin/signature/`. The ZIP remains available for portable installations
and their automatic updates. Set `-DNEVERD_RELEASE_ID=<release-id>` when configuring a
nightly or stable release; the installer filename uses this full release ID.

NSIS is found on PATH and in its standard Windows installation directories.
Use `-DNEVERD_MAKENSIS=<path>` to select a compiler. If NSIS is not installed on
Windows, packaging downloads the portable NSIS 3.11 ZIP, verifies its pinned
SHA-256 and caches it in the build directory. Configure with
`-DNEVERD_WINDOWS_INSTALLER=OFF` to build only the ZIP.
`neverd-desktop-setup` builds the same combined output as `neverd-desktop-archive`.

To package an existing desktop ZIP or an extracted desktop installation prefix:

```sh
python3 tools/neverd-gui/package_windows_installer.py dist/neverd-<release-id>-windows-x64.zip
python3 tools/neverd-gui/package_windows_installer.py /path/to/stage --version <release-id> --arch arm64 --output dist
```

The installer defaults to a per-machine installation in
`%ProgramFiles%\NeverD`, which requires administrator approval (UAC). Users
can select a per-user installation in `%LOCALAPPDATA%\Programs\NeverD`.
It creates Start menu shortcuts and offers desktop shortcuts and a PATH entry,
both selected by default. A newer installer upgrades the existing installation
in the same scope. To change scopes, uninstall the existing installation first.
The uninstaller removes the installed files, shortcuts, its PATH entry and its
registry entry, while preserving user data in AppData.

Silent installation uses `/S`. Add `/AllUsers` or `/CurrentUser` to select the
scope, `/NoDesktopShortcuts` to skip desktop shortcuts, and `/NoModifyPath` to
leave PATH unchanged.

The packager adds or replaces the installer's entry in `SHA256SUMS` beside the
installer. Publish both architectures' setup executables alongside the ZIPs,
include the final setup executables in the published `SHA256SUMS`, and pass them
to `scripts/generate_update_manifest.py`. The generator assigns setup executables
`install_modes: ["WindowsInstaller"]` for the matching architecture's updater.

The installer writes `neverd-installer.ini` in the installation root. The built-in
updater recognizes this marker, or the uninstaller and file manifest of an
earlier installer, and downloads the setup executable for that architecture.
It verifies SHA-256 before closing and again after NeverD exits, then runs the
installer with `/S /AutoUpdate`, the registered scope (`/AllUsers` or
`/CurrentUser`), and `/D=<installation directory>` as the last argument.
Only per-machine upgrades request administrator permission; per-user upgrades
run without elevation. The installer retains the registered directory and the
saved desktop shortcut and PATH choices. When initiated by NeverD or NeverD
Harness, `/RelaunchGUI` or `/RelaunchHarness` starts that application again after
a successful upgrade; CLI updates do not relaunch a GUI. If verification fails
or UAC is declined, the updater reports the error and leaves the current
installation unchanged. Installer update failures are also recorded in
`windows-installer-update.log` in the update cache.
Portable ZIP copies continue to update with the portable ZIP.

On Linux, install the `nsis` package to build the same installer. These tests use
a small payload and do not build the project:

```sh
PYTHONDONTWRITEBYTECODE=1 python3 tools/neverd-gui/tests/test_package_windows_installer.py -v
```

## macOS installer package

Create the installer root directly from the unsigned desktop distribution: either
the extracted `neverd-<version>-macos-arm64.tar.xz` directory or the CMake
`NeverDDesktop` install prefix.

```sh
python3 tools/neverd-gui/package_macos_pkg.py --desktop "$DESKTOP" --stage-root "$PKGROOT"
# Sign the applications and command-line binaries in $PKGROOT with Developer ID here.
python3 tools/neverd-gui/package_macos_pkg.py --root "$PKGROOT" --version <version> unsigned.pkg
```

`--stage-root` must name a new directory. To build the installer in one step,
pass `--desktop "$DESKTOP" --version <version> unsigned.pkg` without `--stage-root`.
The source distribution is not modified.

| Desktop distribution | Installed location |
| --- | --- |
| `NeverD.app`, `NeverD Harness.app` | `/Applications/NeverD.app`, `/Applications/NeverD Harness.app` |
| `bin/`, including `bin/skills/neverd-cli/` | `/usr/local/bin/`, with the skill at `/usr/local/bin/skills/neverd-cli/`, beside the `neverd` executable where it looks for it |
| `include/`, including `include/neverd/gui/GuiPluginUi.h` | `/usr/local/include/` |
| `share/`, including the licenses and notices in `share/neverd`, `share/neverd-harness` and `share/neverd-harness-gui` | `/usr/local/share/` |

Staging rewrites command-line library paths and GUI launchers to use
`/Applications`. It omits the `signature` database and its links; the signed
application downloads that database on demand. Unknown top-level entries stop
staging so that no files are silently omitted. All bundles in the installer are
non-relocatable, so `NeverD.app` and `NeverD Harness.app` always install to
`/Applications`. Sign and notarize the resulting package afterwards.

```sh
python3 tools/neverd-gui/tests/test_package_macos_pkg.py -v
```

## macOS development bundle

The macOS build puts `neverd-gui.app` and `neverd-harness-gui.app` in `bin/`
beside the command-line programs and helpers. Each build application has
its own Finder icon. To create a joint distribution under `build-gui/dist/NeverD`,
build `neverd-desktop` and run
`cmake --install build-gui --component NeverDDesktop --prefix "$PWD/build-gui/dist/NeverD"`.
For an SDK build, set `NEVERD_DESKTOP_CLI` to the matching engine CLI.

A joint CMake install with Harness enabled places `NeverD Harness.app` and
`NeverD.app` under the same prefix, with helpers in `bin` and the chat
plugin inside the workbench bundle. The public `bin/neverd-harness` loads Qt
from `NeverD Harness.app/Contents/Frameworks`. The engine CLI, worker and MCP
load the shared engine from `NeverD.app/Contents/Frameworks`. Its Python
plugin SDK lives in `NeverD.app/Contents/Resources/sdk/python` and the official
Zenella processor in `NeverD.app/Contents/Resources/plugins/architectures/zenella`.
Windows places both under `bin`; Linux places both beside the engine library.
Move the whole directory
together. The distribution audit checks the installed files for embedded build
paths and records runtime dependencies relative to the application.
From the new prefix, run
`bin/neverd-harness --help` and `codesign --verify --deep --strict "NeverD Harness.app"`
to check the CLI and its bundled runtime.

To qualify a local macOS install, use an integrated Release build with
`NEVERD_BUILD_GUI`, `NEVERD_ENABLE_PYTHON_PLUGINS`, `BUILD_TESTING` and
`NEVERD_WORKER_REAL_ENGINE_TESTS` enabled. Run in a desktop session with
Python 3.12 or newer:

```sh
python3 scripts/build.py build-release --target neverd-desktop neverd-gui-processor-tests --parallel 4
python3 tools/neverd-worker/tests/installed_zenella.py build-release
```

This installs the `NeverDDesktop` component into a temporary prefix, moves
it, verifies the ad-hoc signature, and launches the installed Cocoa app.
It generates the synthetic sample with the installed Zenella example, checks
CLI and worker detection without registration, and verifies the worker loads
only the bundled Python framework even with a conflicting `PYTHONHOME`.
The Qt test uses that worker for Open, disassembly, Space (CFG) and F5
(pseudocode). This is a local check, not notarization or a release upload.

The helper below produces the separate
`NeverD.app` bundle. For an Harness-enabled build it includes the chat plugin and
Harness CLI in the bundle. Place the separately deployed `NeverD Harness.app`
beside `NeverD.app` to open model settings from the chat panel. Each application
has its own bundle-local Qt deployment and requires native qualification.

Build the GUI and worker in the same configuration as the selected engine, then
run the packaging helper on macOS. Pass the top-level build directory for a
joint build or the desktop build directory for a standalone build. Supply a
new output path.

```sh
python3 tools/neverd-gui/package_macos.py \
  --build-dir build-gui \
  --engine build-gui-core/bin/libneverd.dylib \
  --qt-dir /opt/homebrew/opt/qt \
  --kddw-source /path/to/KDDockWidgets-2.4.1 \
  --json-license build-gui/_deps/neverd_worker_json-src/LICENSE.MIT \
  --output build-gui/dist/NeverD.app
```

KDDockWidgets and JSON license inputs must match the sources used by the build.
The checked-in Qt license catalog matches Qt 6.11.1; a different Qt build requires
its matching `--qt-licenses` directory. Homebrew component notices and available
SPDX catalogs are collected from the libraries actually copied into the bundle.
The pinned static zlib notice and any notices staged beside the engine in its
`licenses` directory are retained too; build and package matching engine inputs.

`--qt-platform-plugin /path/to/libqcocoa.dylib` replaces only the bundle's Cocoa
plugin after Qt deployment, before dependency repair, audit and signing. Use a
plugin built for the exact Qt kit's private ABI; the helper records its original
path and hash in `build_inputs`. Keep its matching source/build notice with the
`--qt-licenses` catalog and validate it through a native accessibility probe and
an application launch. This supports a locally rebuilt Qt bug fix without
modifying the installed kit. Qt's upstream accessibility ownership fix for
[QTBUG-149612](https://qt-project.atlassian.net/browse/QTBUG-149612) is
[b74d6cb3c5e8418602494ae549b60839d88ef858](https://github.com/qt/qtbase/commit/b74d6cb3c5e8418602494ae549b60839d88ef858):
native accessibility element disposal must not delete interfaces owned by Qt's
accessibility cache and item views. A table selection/row-removal probe should
retain its native element while checking that the table interface stays alive.

Qt 6.11.1 also has a separate CoreGraphics color-space ownership regression
([QTBUG-147602](https://qt-project.atlassian.net/browse/QTBUG-147602)). A local
color-space owner expires before `QImage::toCGImage()` calls `CGImageCreate`;
toolbar and bitmap cursors can therefore crash in `CGColorSpaceGetType`.
Use a matching Qt kit containing
[the upstream fix](https://github.com/qt/qtbase/commit/08e464f85597), such as
6.11.3, or rebuild QtGui with that fix. Replacing the Cocoa plugin alone does
not repair this QtGui bug. The stock 6.11.3 Cocoa plugin still needs the
accessibility ownership fix above. Do not mix private headers or plugins
from different Qt versions. When rebuilding the plugin, use the kit's
deployment target (13 for the official macOS 6.11.3 kit); an implicit host
deployment target can reject Qt's compatibility calls to older macOS APIs.

Build `neverd-gui-mac-image-tests` and run it with `QT_QPA_PLATFORM=cocoa`
against the deployed frameworks and plugins. It checks color-space and pixel
ownership for default, sRGB, Display P3 and custom-gamma images, plus native
toolbar and bitmap cursors. Retain the failing kit's crash evidence and the
replacement kit's probe results separately from accessibility validation.

The helper copies the GUI, worker, engine, Qt plugins and recursive non-system
dependencies. It rewrites library IDs and dependencies, supplies
bundle-relative search paths, rejects unresolved references and escaping or
dangling symlinks, and derives `LSMinimumSystemVersion` from every bundled
Mach-O image. Engine frameworks' dependencies are collected before
`macdeployqt` rewrites their original paths, including Python extension
libraries such as Homebrew's keg-only SQLite. The final repair pass also covers
the plugins deployed by Qt. Version-only frameworks, such as Homebrew Python,
receive the relative framework links required for signing in the copied bundle;
the installed dependency is unchanged. `Info.plist` declares the `neverd` URL scheme
(`CFBundleURLTypes`), so that LaunchServices hands a clicked `neverd://` link
to the workbench; on Linux and Windows, `neverd-gui --register-link-handler`
registers it for the user instead. `Contents/Resources/dependency-audit.json` records that audit;
hashes are taken before signing. The app icon comes from the repository's SVG
logo. Every Mach-O image is ad-hoc signed before the complete bundle is signed
and verified.

Build a new bundle in a staging directory. Move it to the user-facing path only
after the helper completes and a native launch succeeds; a failed dependency
repair leaves an unfinished bundle whose Mach-O signatures are invalid.

For a smaller portable GUI, configure the engine with
`NEVERD_ENABLE_PYTHON_PLUGINS=OFF`; the GUI, worker and MCP server then do not
require Python. The MCP server is the native executable
`NeverD.app/Contents/MacOS/neverd-mcp`, which runs the bundled engine and, like
the worker, keeps the Hypervisor entitlement. It requires an explicit `--file`
input or `--attach` credential path, as described in the
[MCP guide](../neverd-mcp/README.md).

Verify the bundle with a native Cocoa launch in a clean environment:

```sh
env -u DYLD_LIBRARY_PATH -u DYLD_FRAMEWORK_PATH \
  -u QML2_IMPORT_PATH -u QML_IMPORT_PATH -u QT_PLUGIN_PATH -u QT_QPA_PLATFORM \
  PATH=/usr/bin:/bin:/usr/sbin:/sbin \
  build-gui/dist/NeverD.app/Contents/MacOS/NeverD --smoke-test
```

`macdeployqt` packages the native Cocoa platform plugin; the offscreen test
plugin used by development CTest runs is not part of this application bundle.
Available Qt base catalogs for the workbench languages ship in
`Contents/Resources/translations` so standard buttons follow the selected language.
The helper produces a local development artifact. It does not notarize an app,
produce a universal binary, or publish a release. A public distribution also
needs the matching complete corresponding sources and dependency sources
required by the licenses preserved in `Contents/Resources/Licenses`.

Qt SQL deployment is limited to the local SQLite driver that reads and writes
`.nddb` project databases. After `macdeployqt`, the helper validates the whole
SQL-driver directory before removing the known Mimer, ODBC and PostgreSQL
drivers. SQLite and QtSql remain in the bundle; external SQL connectors are
outside this GUI's deployment scope. Unknown entries, symbolic
links, invalid directories or a missing required SQLite driver stop packaging
before any optional driver is removed. Dependency repair and auditing remain
strict for all retained components.

The deployment-scope tests use only temporary files and require no Qt tools:

```sh
PYTHONDONTWRITEBYTECODE=1 python3 tools/neverd-gui/tests/test_package_macos.py -v
```

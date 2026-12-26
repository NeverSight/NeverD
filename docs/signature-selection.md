**Languages**: [English](signature-selection.md) | [简体中文](zh-CN/signature-selection.md) | [繁體中文](zh-TW/signature-selection.md) | [日本語](ja/signature-selection.md) | [한국어](ko/signature-selection.md) | [Français](fr/signature-selection.md) | [Deutsch](de/signature-selection.md) | [Español](es/signature-selection.md) | [Italiano](it/signature-selection.md) | [Русский](ru/signature-selection.md) | [العربية](ar/signature-selection.md)

# Automatic signature selection

`neverd sigs INPUT --auto --sig-base signatures` selects pattern files before
opening, parsing or mapping their cache entries. The same `SignatureDB`
selection is used by the SDK and GUI. Explicit `--sig-file` and `--sig-dir`
loads retain their caller-selected contents.
Directory selection includes ordinary `.pat` and NeverD `.npat` patterns.
Both use the same library stems and numbered parts. The latter carries explicit
context constraints; older readers ignore those files and retain ordinary packs.

The workbench does not apply bundled signatures on open unless enabled in
**Options → General**. A local build and the matching CLI share the
`signature/` directory beside the executable. For `bin/neverd-gui.app`
this is `bin/signature/`, not the shell's working directory and not a new
directory inside the app. A bundled tree still takes precedence. If the
build's `Contents/MacOS/signature` link dangles, a download creates its
external target. The adjacent tree also works without that link.

The CLI's `--auto` also tries legacy `signatures/` directories beside
`neverd` and in the working directory. `--sig-base` overrides the search.
Next, both clients try `NEVERD_SIGNATURE_DIR`, a read override, not a
download destination. Only certificate-signed macOS releases then check
`~/Library/Application Support/NeverD/signature` and
`/Library/Application Support/NeverD/signature`. Local ad-hoc signatures
do not select this layout. The override and data directories must contain
`pe`, `elf`, `macho` and `features`.

`neverd sigs --fetch` queries NeverSight/NeverD GitHub Releases and downloads
the newest `*-signatures.tar.xz` archive, including daily nightly prereleases.
It checks `SHA256SUMS` when that release publishes it. Local and unsigned
builds install alongside the program; a signed macOS release writes only
to the user's Application Support. The workbench offers the same download when
**Apply bundled signatures** or automatic application finds no local tree.
`NEVERD_SIGNATURE_URL` and `NEVERD_SIGNATURE_TAG` pin a specific archive.
`NEVERD_SIGNATURE_SUMS_URL`, `NEVERD_SIGNATURE_SHA256` and
`NEVERD_SIGNATURE_RELEASES_API_URL` override the checksum listing and the
releases query for tests. If the releases listing cannot be read, NeverD
falls back to `neverd-<version>-signatures.tar.xz` on the `v<version>`
release. Offline users can extract the archive into the indicated directory
themselves.

Selection proceeds through three independent dimensions:

1. The image format, architecture and pointer width choose the existing
   `pe`, `elf` or `macho` tree directory. Recognized Linux kernel images
   use the separate `linux-kernel` tree (linked arm64, amd64 and i386);
   compressed x86 boot payloads need unpacking first.
2. `loader/ImageProfile` classifies the declared operating system, execution
   domain and C runtime using metadata already retained by the loader.
   `sigs/SignatureScopes.def` describes reviewed bundled libraries. A file is
   skipped only when a known image dimension contradicts its recorded scope.
3. A checksum-valid PE Rich header selects the existing `vs<year>` release
   files. If the release is unavailable, the platform-compatible candidates
   remain. Parts of a library share its selection.

| Image | Evidence used |
| --- | --- |
| Windows user program | GUI/console subsystem or user runtime imports |
| Windows kernel/driver | Native subsystem plus system-image flag, or kernel provider imports |
| Windows CE / UEFI | Their distinct PE subsystems |
| Android native image | Android identification note or exact Android linker path |
| Linux / FreeBSD | Explicit OS ABI, GNU/FreeBSD ABI note, or a recognized runtime |
| glibc / musl | Recognized interpreter; glibc can also be named by `libc.so.6` |
| Linux kernel module | ELF relocatable object with module descriptor and terminated `vermagic` record |
| macOS / iOS / simulator | Mach-O build platform or supported legacy minimum-version command |
| Apple kernel extension | Mach-O `MH_KEXT_BUNDLE` file type |

PE native subsystem alone cannot distinguish a driver from a native user
process. System V ELF alone does not establish Linux, glibc or user mode.
An ordinary object, an unmarked static image or stripped kernel may therefore
remain unknown. Conflicting metadata keeps the candidates available. Neither
the filename nor an address heuristic supplies platform evidence. This
classification describes build targets; it does not prove the current CPU
privilege level or authorize execution. `user`/`kernel` cover the intended
ring 3/ring 0 distinction on x86 without applying ring terminology to ARM.

Selection is one part of the [signature quality and performance
contract](signature-quality.md). New packs need measured net coverage,
final-name accuracy and runtime/memory comparisons, not just more records.

WDK and Windows SDK packs contain both platform-specific code and common
helpers. WDK also contains user-mode libraries. Their aggregate files have
no kernel/user exclusion. Common MSVC, Intel math, Watcom and libgcc helpers
are not discarded merely because an image uses another compiler or is a
kernel. GCC/Clang producer strings do not identify the version of every
statically linked library, so they do not select an exact runtime release.
Unknown library names remain eligible; adding a scope requires reviewing the
contents of that exact bundled library, not its filename prefix.
Linux and Android share a kernel family: runtime evidence separates bionic,
glibc and musl packs, while common libgcc helpers remain eligible. A Linux ABI
note alone does not establish which of those user environments an image uses.

`neverd info INPUT --json` reports `target_profile`, including evidence,
conflicts and usable Visual Studio years. The text view shows system, domain
and runtime. After automatic loading, the session's header JSON additionally
reports `signature_selection` with available, selected and skipped file
counts. The text `sigs` command shows these counts too; its existing JSON
match-array contract is unchanged. A failed load preserves the previous
database and its selection statistics; successful manual changes clear them.

`NeverDSignatureTests` covers unknown/conflicting inputs, mixed WDK contents,
split packs, unavailable MSVC releases, custom names, Linux module metadata,
and real PE/ELF/Mach-O header readers. A deliberately malformed excluded
pattern proves automatic selection happens before pattern I/O. The PE reader
test includes restricted loads that omit the original file buffer. Malformed
or duplicate `PT_INTERP` records fail in the ELF loader.
`NeverDSessionSignatureProfileTests` exercises the public SDK from a real PE
header through automatic selection, JSON reporting and manual-load reset.

Format references: [Microsoft PE specification](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format),
[Linux module reader](https://github.com/torvalds/linux/blob/master/kernel/module/main.c),
and [Apple Mach-O declarations](https://github.com/apple-oss-distributions/xnu/blob/main/EXTERNAL_HEADERS/mach-o/loader.h).

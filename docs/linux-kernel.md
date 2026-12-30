# Linux and Android kernel images and modules

Use NeverD to inspect i386, x86-64 and arm64 kernels and modules offline.
The following commands work with execution disabled.

## Inspect the input

```sh
neverd headers --json /images/boot-lz4.img
neverd headers --json /images/vmlinuz
neverd headers --json /modules/cordic.ko.zst
neverd headers --kernel-config /images/boot-lz4.img > kernel.config
neverd headers --kernel-config --json /images/vmlinuz
neverd exports --json /images/Image
neverd disasm --func int_sqrt /images/Image
neverd cfg --json --func int_sqrt /images/Image
neverd decompile --func int_sqrt /images/Image
neverd fast-decompile --func int_sqrt /images/Image
```

Use a symbol actually present in the input for `--func`. The native loader
uses file signatures and extent checks. No filename heuristic, host kernel
lookup, external unpacker, `System.map` or companion `vmlinux` is required.
Supplying an ELF kernel directly is also supported.

On i386 and x86-64, normal and fast decompilation preserve the result
register across a direct jump to the linked
[`__x86_return_thunk`](https://github.com/torvalds/linux/blob/v6.12/arch/x86/lib/retpoline.S)
when its first instruction is an unmodified, plain `RET`. The x86-64
check includes the six-byte `2E E9` form found in GKI images. A `CALL`,
an adjusted return (`RET imm`) or a different target does not qualify.
Fast decompilation keeps calls to
[`__fentry__`](https://github.com/torvalds/linux/blob/v6.12/arch/x86/kernel/ftrace_64.S)
visible. At a listed tracing site, an intact return-only probe preserves
incoming register arguments even when only the caller was selected.
A linked i386 image may omit both table boundaries. In that case Fast
requires a direct call at the very start of the function to the unique
[`__fentry__`](https://github.com/torvalds/linux/blob/v6.1/arch/x86/kernel/ftrace_32.S)
whose first instruction is an unmodified `RET`. This preserves `eax` when
it carries the first argument. These checks describe the linked image
before runtime patching.

For example, `int_sqrt` in several x86-64 kernels branches on whether the
input is at least two before a `BSR`. When that edge proves the operand is
nonzero, the old destination contributes no argument to the scan. This
also works when the function spills the input and scans the same word on
the stack. A different value, a partial register write or an edge that
admits zero can still require the old destination.

On x86-64 images with recognized Linux patch sites, Fast also checks
private register saves in leaf functions. In [`__sw_hweight32` and
`__sw_hweight64`](https://github.com/torvalds/linux/blob/v6.12/lib/hweight.c),
a helper can save and restore `rdx` without using its incoming value.
Fast ignores the save only for a whole integer word below the entry stack
pointer when no read or exposed frame address requires it. Using the
restored value or writing to the caller's frame still consumes the input.

On i386 a stripped export may have no recorded size. For the
[software count helper](https://github.com/torvalds/linux/blob/v6.12/arch/x86/lib/hweight.S)
NeverD verifies the save of `edx`, its overwrite from `eax`, the intervening
register operations, the matching restore and the return. This keeps the
high input in `edx` and the first count in `ecx` across the two calls made
by `__sw_hweight64`. The output shows the low and high words separately.

* An [Android boot image](https://source.android.com/docs/core/architecture/bootloader/boot-image-header)
  must have an `ANDROID!` header version 0–4 and a complete, nonempty kernel.
  The loader ignores ramdisk contents and does not verify AVB, unpack
  `vendor_boot` or interpret `init_boot` as a kernel.
* An [x86 bzImage](https://docs.kernel.org/arch/x86/boot.html) needs a
  Linux setup header, high-load flag and boot protocol 2.08 or later. The
  protected payload's own offset and length select the ELF stream. Physical
  entry addresses are translated using the loaded segments and executable
  section evidence.
* [Unified Kernel Images](https://uapi-group.org/specifications/specs/unified_kernel_image/)
  can supply a single file-backed `.linux` section. The loader validates
  its bounds and the inner architecture. It also accepts an
  [arm64 EFI zboot](https://github.com/torvalds/linux/blob/v7.0/drivers/firmware/efi/libstub/zboot-header.S)
  payload on its own or nested inside the UKI. `linux_boot` reports
  `unified_kernel_image` and `efi_zboot` when present. The stored extent
  refers to the original file, including for nested payloads. With one
  `.initrd` and no `.profile` sections the loader also reports
  `initrd_offset`, `initrd_size` (excluding PE padding) and `input_sha256`
  for the whole file. NeverD does not run firmware, authenticate signatures
  or mount the initrd.
* [arm64 Image](https://docs.kernel.org/arch/arm64/booting.html) inputs may
  have a flat or EFI entry. Raw images retain their own address coordinates.
  A link address recovered from kallsyms is separate from an observed live
  relocation slide. `headers --json` includes `linux_arm64_image` for
  validated headers, including those found inside a boot container.
  `text_offset`, `image_size` and `flags` are integers. `endianness` and
  `near_dram_base` describe the Image flags. `page_size` is present only
  for an explicit 4096, 16384 or 65536 byte page granule. The enclosing
  Android boot header's alignment describes the container.
* Recognized codecs include gzip, bzip2, Linux legacy LZ4, Zstandard, XZ
  and legacy LZMA. A standalone stream must contain an arm64 Image or Linux
  module. The [arm64 Image.bz2 build](https://github.com/torvalds/linux/blob/v6.12/arch/arm64/boot/Makefile)
  produces a standalone stream. For an [x86 bzImage](https://github.com/torvalds/linux/blob/v6.12/arch/x86/boot/compressed/Makefile)
  with a bzip2 payload, NeverD also checks the length appended by Kbuild.
  The build needs a static bzip2 library suitable for linking into the
  shared core. Use `-DCMAKE_DISABLE_FIND_PACKAGE_BZip2=ON` to omit it.
  Zstandard uses the build's static zstd or LLVM facilities. The LLVM
  fallback requires a known size. XZ and legacy LZMA need LibLZMA.
  A compressed relocatable ELF also needs a writable module descriptor
  and a terminated, nonempty `vermagic` entry in `.modinfo`. The record
  limit is 64 KiB including the terminator. Multiple aliases share an
  aggregate 4 MiB metadata budget. The expansion limit is 512 MiB with a
  separate 128 MiB decoder workspace limit.

For both plain and compressed modules, `headers --json` reports `linux_module`
with `vermagic`, `alias_count`, `firmware_count`, and any declared `name`,
`description`, `srcversion` and `depends`. An empty `depends` array and a
missing record are distinct. These names help select providers.

For an x86 boot image with an ELF payload or a compressed Linux module,
debug discovery reads DWARF, the build ID and `.gnu_debuglink` from the
decoded ELF. Before accepting embedded DWARF it verifies both the input file
and the decoded bytes against their load-time digests. A separate debug
file can supply names and lines. It cannot authenticate in-image extents.
Use `--no-debug` to omit debug discovery.

### Embedded build options

For a kernel with [IKCONFIG](https://github.com/torvalds/linux/blob/v6.12/kernel/configs.c),
`headers --kernel-config` emits the original UTF-8 configuration. Adding
`--json` returns `text`, an `options` index with full `CONFIG_` names, the
SHA-256 and byte length of the text, and the gzip extent in the decoded
Image or ELF. `gzip_sha256` identifies the compressed stream and `gzip_hex`
contains its exact bytes. The compact header summary omits `gzip_hex`.
String values retain their quotes. Explicitly disabled options
map to `"n"`. Unlisted names remain unknown. The same query is available as
`neverd_linux_config_json` and Python's `Session.linux_config`.

For an unwrapped arm64 Image, the Image header and configuration
markers alone are insufficient. Without recovered kernel metadata,
the reader also requires the `Linux version ` marker in the image.

Ordinary `headers --json` includes a compact `linux_config` summary with
selected `features`. Its absence means the image supplied no such record.
The reader checks one gzip stream, both markers, architecture and storage
mode. It accepts a file-backed ELF `.rodata` in a read-only load, a flat arm64
kernel, or a Linux module declaring the name `configs` and
`CONFIG_IKCONFIG=m`. In linked x86 GKI kernels the load segment can be
read-only even when the merged section has the write flag. A relocatable
module needs a read-only allocated section. Compressed and expanded configurations are each limited
to 2 MiB with at most 65,536 options. A malformed record reports
`linux_config.error` and the explicit extraction fails. It does not prevent
other metadata queries or change execution settings. No configuration scan
runs in the loader or the decompilers.

### Inspect driver declarations

Use `headers --modinfo` to list every nonempty NUL-delimited record in
`.modinfo`. This includes device aliases, required firmware, licenses,
parameter descriptions (`parm`), parameter types (`parmtype`), imported
namespaces and soft dependencies. The loader keeps the original order,
repeated keys, empty values and any `=` after the first separator. The
text display escapes control characters.

```sh
neverd headers --modinfo /images/drivers/example.ko.xz
neverd headers --modinfo --json /images/drivers/example.ko.xz
```

The JSON `records` array is also available from `neverd_linux_modinfo_json`
and Python's `Session.linux_modinfo`. Each record gives a `file_offset`
in the decoded ELF and the UTF-8 `key` and `value`. Binary records and
records without a nonempty key followed by `=` use `raw_hex`, excluding
the terminating NUL. The detailed query allows 65,536 records. The compact
header summary and provider lookup do not materialize that list. Metadata
describes the module and cannot by itself load firmware, select a device
or assign a runtime parameter.

### Read kernel exports, including data

```sh
neverd headers --kernel-exports --no-debug --json "$KERNEL"
```

The result has `arch` and an `exports` array. Each entry has a `name`,
a hexadecimal `addr` and, when the image supplies version data, an
unsigned `crc`. Use `Session.linux_kernel_exports` or
`neverd_linux_kernel_exports_json` for the same query in the SDK.
[Linux export tables](https://github.com/torvalds/linux/blob/v6.12/include/linux/export.h)
can name code, ordinary data such as `tty_std_termios` and per-CPU
storage. Interpret each address in its own image. A per-CPU offset
needs the corresponding CPU base. The ordinary `exports` view retains
its existing code checks for flat arm64 kernels.

This query needs consistent table boundaries. A stripped image may
lack enough information. For versioned imports compare the exact symbol
name and CRC with `headers --module-imports` before using its data.
See [Linux module versioning](https://github.com/torvalds/linux/blob/v6.12/Documentation/kbuild/modules.rst).

### Inspect external references before running a module

```sh
neverd headers --module-imports /images/drivers/example.ko.xz
neverd headers --module-imports --json /images/drivers/example.ko.xz
```

`neverd_linux_module_imports_json` and `Session.linux_module_imports` return
the same `arch`, total `relocations` and name-sorted `imports`. Each row
describes an undefined global or weak symbol referenced by a relocation
in an allocated section. Unused declarations and debug-only references
are excluded. `binding`, `kind` and numeric `elf_type` come from the ELF
symbol table. A symbol with `kind: "unspecified"` still needs a definition
or a declaration when its role is ambiguous.

For x86-64 and arm64 the counts use the same relocation rules as module
execution. `branches` counts branch forms, `addresses` counts exact symbol
address forms and `other` includes offsets and memory access forms. Two
relocations for an arm64 page and low offset count separately. In an
x86-64 `.static_call_sites` record the second 32-bit field can reference
a `__SCT__` trampoline with the [tail-call flag](https://github.com/torvalds/linux/blob/v6.1/tools/objtool/check.c#L642-L658)
in bit zero. This counts as an address. The linker keeps the flag
without rewriting any call site.

For [i386 REL](https://github.com/torvalds/linux/blob/v6.1/arch/x86/kernel/module.c#L97-L113)
both the query and the linker read the original 32-bit word in a file-backed section.
In executable code a `PC32` or `PLT32` field counts as a branch only with
a `-4` addend and a matching near call or jump opcode. In data, `R_386_32`
and `R_386_PC32` with a zero addend count as addresses. For `R_386_32` in
code with zero addend, NeverD decodes from an unambiguous, sized function
symbol. It recognizes a 32-bit immediate moved to a register, stored into
memory, compared with a register or memory operand, or pushed onto the
stack. It also recognizes an absolute `lea` without an index. For
`movl $callback, slot` and `cmpl $callback, slot` only the immediate
counts as an address.
The destination displacement, loads and uncertain instruction boundaries
remain under `other`.

These counts describe relocation records. They cannot prove which
instructions run or whether a referenced object is dereferenced. Check
provider modules and the referenced types before configuring `import_kinds`
or `import_data`. The query does not resolve providers or supply a backing
store.

The separate `versions` array lists the module's [requested symbol
versions](https://docs.kernel.org/6.14/kbuild/modules.html#module-versioning)
in name order, including names such as `module_layout` without a matching
relocation. Each `crc` is an unsigned 32-bit integer, printed in hexadecimal
in text mode. The loader reads `__versions` using the ELF word size and
also supports paired `__version_ext_names` and `__version_ext_crcs`.
Duplicate entries must agree. An empty list gives no ABI evidence.

An optional `exports` array reports the module's own validated export table.
Each entry carries `name`, a link-time `addr` and an optional `crc`. Address
zero can identify the first function in a relocatable object. The loader
checks the relocation of the value and the name. A version can be a literal
or come from an absolute symbol, as in [arm64 Linux 5.15](https://github.com/torvalds/linux/blob/v5.15/arch/arm64/kernel/module.c#L280-L291).
A missing table gives no export evidence.

### Read split BTF from a module

A type such as `struct virtio_driver` can live in the module when the
kernel builds virtio as a module. Set `KERNEL` to the exact kernel that
provided the [base BTF](https://github.com/torvalds/linux/blob/v6.1/scripts/Makefile.modfinal#L40-L46) at build time. Use an arm64 Image
or a linked vmlinux with BTF. Set `MODULE` to the matching module.

```sh
neverd types --no-debug --btf-base="$KERNEL" --layout --json \
  --type=virtio_driver "$MODULE"
```

The queries use the combined type IDs and string offsets. A module can
[reuse only base strings](https://github.com/torvalds/linux/blob/v6.18/kernel/bpf/btf.c#L5089-L5096)
and have a zero-length string section. NeverD checks
the architecture, the release in `vermagic` against the kernel's UTS
release, and any comparable exported symbol versions. Two builds of
the same release can still differ. Keep the original pair together.
[Distilled bases](https://github.com/torvalds/linux/blob/v6.12/kernel/bpf/btf.c#L5872) in `.BTF.base` need type relocation and are
rejected.

For a loaded module, call `session.load_split_btf(kernel)` followed by
`session.local_type("virtio_driver")`. C callers can use
`neverd_local_types_load_split_btf` and `neverd_local_type_json`.
An unsuccessful replacement keeps the previous library. Loading a new
image clears the pairing. These queries work with emulation disabled.

### Match a device tree node to driver modules

Read a text `modules.alias` from the matching build or inspect the
`.modinfo` of specific modules. The following example uses the keyboard
node on the Tegra132 Norrin board. Replace the paths with your own
DTB, alias index and module files. A `vendor_boot` image must contain
the selected tree.

```sh
python3 scripts/match_linux_drivers.py /images/vendor_boot.img --dtb-index 0 \
  --node /spi@7000d400/cros-ec@0/keyboard-controller \
  --modules-alias /images/modules.alias
python3 scripts/match_linux_drivers.py /images/board.dtb \
  --node /spi@7000d400/cros-ec@0/keyboard-controller \
  --module /images/drivers/cros_ec_keyb.ko
python3 scripts/prepare_linux_modules.py --dtb /images/board.dtb \
  --node /spi@7000d400/cros-ec@0/keyboard-controller \
  --modules-alias /images/modules.alias --module-dir /images/drivers > modules.json
```

The first two commands list all candidates. Each result includes the
[Linux OF modalias](https://github.com/torvalds/linux/blob/v6.12/drivers/of/module.c),
the ordered compatible strings and the selected node's own availability.
The name drops the unit address. Spaces in compatible values become
underscores. A missing device type appears as `(null)`. A status of
`ok`, `okay` or no status makes the node available. A disabled node
can still have matching aliases. A match alone cannot establish which
devices the bus enumerates or whether probing succeeds.

Choose up to 256 distinct `--node` paths. Use either a text index up
to 32 MiB or up to 64 `--module` files. The latter mode also shows
firmware declarations for each file. The matcher normalizes hyphens
to underscores and supports `*` and `?` in OF aliases. It rejects
bracket expressions and escapes. It ignores other bus aliases,
built-in drivers and host configuration.

The third command requires one available node and one matching
module name. It checks the actual file's `.modinfo` before following
dependencies. Supply `--package` and a new `--stage-dir` instead of
`--module-dir` to select the primary driver from a package. Missing,
duplicate or stale candidates stop selection.

### Select Android vendor ramdisks

For a [Linux initramfs](https://docs.kernel.org/driver-api/early-userspace/buffer-format.html)
pass the ramdisk directly as `--package`. Android
[boot and init_boot](https://source.android.com/docs/core/architecture/partitions/generic-boot)
images can also supply a generic ramdisk. In that role `init_boot`
contains no executable kernel. Pass the corresponding kernel separately.

```sh
python3 scripts/prepare_linux_modules.py --package /images/vendor_boot.img --list-ramdisks

python3 scripts/prepare_linux_modules.py --neverd build/bin/neverd \
  --kernel /images/boot.img --package /images/vendor_boot.img \
  --ramdisk-index 0 --ramdisk-index 2 \
  --stage-dir early-drivers hci_uart.ko > modules.json
```

For [vendor_boot v4](https://source.android.com/docs/core/architecture/partitions/vendor-boot-partitions),
`--list-ramdisks` prints each fragment's zero-based table index, name, type,
vendor-defined board IDs, file offset and size. It reads the table without
extracting data or starting NeverD. Choose the indices for your board and
boot mode. The example uses two fragments so a driver in one can find a
dependency in the other. Replace the indices and module basename with
values from your image. When the table has multiple entries you must select
at least one. A v3 image has one ramdisk and takes no index.

All table extents are checked. The reader decodes each selected fragment
within its own boundary and searches the combined set of modules. It never
searches an unselected recovery fragment. Repeated indices and ambiguous
module names are errors.

The reader accepts leading NUL padding and concatenated
[Linux initramfs members](https://docs.kernel.org/driver-api/early-userspace/buffer-format.html).
An early uncompressed CPIO can precede compressed members. Python's standard
library handles gzip, bzip2, legacy LZMA and XZ. Zstd requires Python 3.14
or `backports.zstd`. Legacy Android LZ4 needs Python `lz4` and must end at
the fragment boundary or EOF. The selected fragments share limits of
512 MiB stored, 512 MiB expanded, 128 compressed members and 65,536 CPIO entries. Only
ordinary single-link files qualify as modules. The reader checks CRC-format
regular files, skips non-files, rejects truncated members and stages
no device nodes.

### Read DLKM partitions from an Android super image

List the [logical partitions](https://android.googlesource.com/platform/system/core/+/refs/heads/main/fs_mgr/liblp/include/liblp/metadata_format.h)
before selecting a module. Listing needs only the Python standard library.

```sh
python3 scripts/prepare_linux_modules.py --package super.img --list-partitions
python3 scripts/prepare_linux_modules.py --neverd build/bin/neverd \
  --package super.img --metadata-slot 0 --partition system_dlkm_a \
  --stage-dir gki-modules hci_uart.ko > modules.json
```

Use a name from the list. The first `--partition` supplies the target. Repeat
it to include dependencies from other partitions, for example when a vendor
module imports symbols from `system_dlkm_a`. `--package-root` applies to the
first partition only. The others use `lib/modules`. Selected partitions and
other provider packages count toward the same limit of four sources.
The reader runs read-only `debugfs` for ext4 or `dump.erofs` for EROFS.
It never mounts a filesystem.

`--metadata-slot` selects a table, with slot zero as the default. A slot
suffix is added only when the metadata marks a name as slot-dependent.
`--backup-metadata` reads the backup geometry and corresponding backup
table instead. The reader checks the SHA-256 digests of the selected
geometry, header and tables. It never silently changes copies or slots.
The manifest describes the image on disk. It cannot determine the active
boot slot, apply an update snapshot or verify AVB.

Use a single-device raw or Android sparse v1 image with metadata 10.0–10.2.
The input and logical image each have a 64 GiB limit. Metadata per slot is
limited to 4 MiB, with up to 65,536 rows per table and 65,536 sparse chunks.
The reader maps linear and zero extents in logical order. It copies at most
512 MiB of selected partitions in total to private temporary files. Sparse
CRC32 records still cover their entire declared prefixes. Multi-device,
missing, empty, disabled and overlapping selections fail before staging.

### Kernel identity

Use `headers --json` or Python's `Session.headers` to read `linux_identity`.
The loader checks the [linked build banner and UTS namespace](https://github.com/torvalds/linux/blob/v6.12/init/version-timestamp.c)
against each other and the image architecture. Repeated identical records
count once. A missing or ambiguous match omits the object. The initial
hostname and domain can change after boot.

The `uname` object can be copied into the [process options](process-emulation.md#linux-profile-semantics)
for a matching guest architecture. For example, with a loaded arm64 image
and an Android arm64 library on disk, use the following Python snippet.

```python
import json

build = session.headers["linux_identity"]
assert build["machine"] == "aarch64"
options = {"linux_kernel": {"uname": build["uname"]},
           "android": {"entry_symbol": "check_platform", "initialize": False}}
report = session.emulate_process("libcheck.so", "android-aarch64-api28-v1",
                                 json.dumps(options))
```

For an [Android release string with a KMI generation](https://source.android.com/docs/core/architecture/kernel/gki-versioning)
like `6.6.42-android15-3-example`, `android_branch` is `android15-6.6` and
`kmi_version` is `6.6-android15-3`. The labels describe the string. They do
not establish binary compatibility or select a [GKI contract](android-gki-kernels.md).

### Prepare process options from the image

Use the linked kernel and the user ELF as separate inputs. For example,
to run a Linux executable with its initial kernel identity, use

```sh
python3 scripts/prepare_linux_process.py --kernel /images/vmlinuz \
  --uts-files guest.elf > options.json
neverd emulate guest.elf --profile=linux-elf64-v1 --options=- < options.json
```

For Android native workloads, keep the entry and library options in a
separate file. This example explicitly selects the GKI label in a matching
arm64 image. The process parser checks that it names a released contract.

```sh
echo '{"android":{"entry_symbol":"check_platform","initialize":false}}' > base.json
python3 scripts/prepare_linux_process.py --kernel /images/boot.img \
  --options base.json --gki-from-image libcheck.so > options.json
neverd emulate libcheck.so --profile=android-aarch64-api28-v1 \
  --options=- < options.json
```

The script checks the two architectures, requires an unambiguous
`linux_identity` and copies `uname`. When available, the embedded
`CONFIG_HZ` supplies `linux_time.tick_hz`. Missing configuration leaves
that setting alone. On x86-64 the only valid `linux_kernel.page_size` is
4096. On arm64 the script uses an explicit Image granule or a matching embedded
`CONFIG_ARM64_*K_PAGES` setting. When both are absent it leaves this
option alone. Big-endian arm64 input, invalid configuration and conflicting
observations stop preparation. The ELF still has to load at the selected
[guest page size](process-emulation.md). An API level alone never selects
a kernel. A matching branch label cannot attest to image provenance.

Runtime placement and memory usage cannot be inferred from an Image.
To replay `getcpu`, `sched_getaffinity`, `sched_setaffinity`, `sysinfo` and Bionic processor and
memory queries, include [`linux_kernel.cpu` and `linux_kernel.sysinfo`](process-emulation.md)
in the base options as needed. Android `sysconf(_SC_CLK_TCK)` reads the
user ABI's `AT_CLKTCK` from `android.auxiliary_vector`, independently of
the kernel's `CONFIG_HZ`.

To supply placement and [CPU sysfs files](https://github.com/torvalds/linux/blob/v6.12/drivers/base/cpu.c)
together, pass `--cpu-topology topology.json`. For example, the following
observation describes seven possible CPUs, six present, four online and
two in the initial task mask. It assumes a kernel built for up to 64 CPUs.

```json
{"current":6,"node":1,"nr_cpu_ids":8,"mask_bytes":8,
 "configured":7,"affinity":[2,6],"possible":"0-4,6-7",
 "allowed_cpus":[{"cpu":2,"node":0},{"cpu":3,"node":0},{"cpu":6,"node":1}],
 "present":"0-3,6-7","online":"0,2-3,6","kernel_max":63}
```

The script writes `linux_kernel.cpu` and five newline-terminated files
under `/sys/devices/system/cpu/`. The three input lists use ordered CPU
IDs or inclusive ranges. `offline` is `possible` minus `online`, here
`1,4,7`. If the architecture reports additional offline CPUs, include
the observed `total_cpus`. When this exceeds `nr_cpu_ids`, the kernel
appends a comma and the extra range, even when the first list is empty.
`kernel_max` is `CONFIG_NR_CPUS` minus one. Supply it when the image lacks
that setting and does not explicitly disable SMP. The script checks for
contradictions, including a disabled sysfs or nonmatching base options.

`configured` is the observed configured count. `online` in the process
options is the number of online IDs. The affinity list must contain
`current` and only online CPUs. To change affinity at run time, supply
the optional `allowed_cpus` list. Each CPU must be online and have a
node. In this example, a one-byte `sched_setaffinity` mask of `0x08`
moves the thread to CPU 3 on node 0. System CPU lists stay fixed and
`getcpu` follows the new placement. No host CPU data, per-core directory
enumeration or hotplug behavior is implied.

A kernel built with `CONFIG_RSEQ=n` automatically adds `rseq` to
`linux_kernel.unavailable_syscalls`. The guest then receives `ENOSYS`
even for an invalid registration pointer. A missing configuration leaves
availability unknown. For an enabled target, supply the [registration
ABI and CPU observations](process-emulation.md) in the base options.
The script checks for contradictory absence, debug, concurrency ID and
time-slice settings. Neither the GKI label nor the CPU snapshot proves
that the syscall is enabled.

`--uts-files` opts into the [closed file catalogue](process-emulation.md).
It adds the initial [UTS sysctl](https://github.com/torvalds/linux/blob/v6.12/kernel/utsname_sysctl.c)
strings for `ostype`, `osrelease`, `version`, `hostname` and `domainname`
under `/proc/sys/kernel`. Each file contains the value and a newline.
Existing paths are preserved and a name collision is an error.
This supplies static bytes only. It provides no file metadata or sysctl
writes. Selecting the option when the kernel configuration is absent
asserts that these paths exist.

Two more flags request individual files from the same image.

* `--proc-version` adds the initial [`/proc/version`](https://github.com/torvalds/linux/blob/v6.12/fs/proc/version.c)
  line, available in `linux_identity.proc_version`. It requires a recognized
  [`linux_proc_banner` format](https://github.com/torvalds/linux/blob/v6.12/init/version.c)
  and matching release, compiler and UTS version. A distribution suffix
  present only in the boot banner is omitted.
* `--proc-config` adds [`/proc/config.gz`](https://github.com/torvalds/linux/blob/v6.12/kernel/configs.c)
  when `CONFIG_IKCONFIG_PROC=y`. The script checks the original gzip stream
  against the header digest and copies the bytes without recompressing them.

Both flags reject missing evidence or a disabled procfs. For example,
to read all seven files from a GKI with these options enabled, run

```sh
python3 scripts/prepare_linux_process.py --kernel /images/boot.img \
  --options base.json --gki-from-image --uts-files --proc-version \
  --proc-config libcheck.so > options.json
neverd emulate libcheck.so --profile=android-aarch64-api28-v1 --options=- < options.json
```

`--options=-` reads a single JSON object from standard input up to EOF.
It avoids an operating system's command-line size limit. The same SDK
byte and metadata limits apply to both forms.

### Read selected device tree properties

A board image can supply property bytes for a Linux ELF or Android native
library. Choose the board explicitly. For example, to read two files
from the second tree in `vendor_boot`, run

```sh
python3 scripts/prepare_linux_process.py --kernel /images/boot.img \
  --options base.json --dtb /images/vendor_boot.img --dtb-index 1 \
  --dt-property /proc/device-tree/model \
  --dt-property /sys/firmware/devicetree/base/compatible libcheck.so > options.json
```

The reader accepts [flattened device trees](https://devicetree-specification.readthedocs.io/en/stable/flattened-format.html)
with version 17 and compatibility version 16, [concatenated DTBs and Android DT tables](https://source.android.com/docs/core/architecture/bootloader/dtb-images),
the DTB section of [boot v2](https://source.android.com/docs/core/architecture/bootloader/boot-image-header)
and [vendor_boot v3/v4](https://source.android.com/docs/core/architecture/partitions/vendor-boot-partitions).
[Table v0 and v1](https://android.googlesource.com/platform/system/libufdt/+/refs/heads/main/utils/src/mkdtboimg.py)
entries may share an identical extent. Version 1 also supports zlib and
gzip entries. A tree has a 16 MiB limit before and after decompression.
A container holds up to 256 trees. Supply a zero-based `--dtb-index` for
multiple entries. The vendor ramdisk index is independent. The reader
does not search the kernel for appended trees or apply overlays.

Each `--dt-property` adds one literal catalogue path. Use the
[Linux device tree paths](https://github.com/torvalds/linux/blob/v6.12/Documentation/ABI/testing/sysfs-firmware-ofw)
the program opens. These entries expose selected property bytes without
recreating the procfs symlink or enumerating a complete sysfs tree.
Binary cells retain big-endian order. String lists retain NUL separators
and a zero-length flag creates an empty file. Files marked `security-`,
missing properties, conflicting paths and an explicitly disabled kernel
interface are rejected. Use a final tree if bootloader fixups matter.
No model, CPU count or device access is inferred from the file.

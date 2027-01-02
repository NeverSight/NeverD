# Linux and Android kernel images and module execution

Choose the entry point that matches the question.

| Goal | Entry point | Guest architectures |
|---|---|---|
| Inspect a kernel, its boot wrapper or a module | `headers --json`, normal analysis and decompilation | i386, x86-64, arm64 |
| Call a kernel function or link a group of `.ko` files in guest RAM | `execution` with `environment.kind` set to `linux-kernel` | i386 (scalar calls), x86-64, arm64 |
| Run a program that issues Linux system calls | `emulate` with `linux-elf64-v1` | x86-64, arm64 |
| Call an Android native library with Bionic and Linux services | `emulate` with `android-x86_64-api28-v1` or `android-aarch64-api28-v1` | x86-64, arm64 respectively |

The last two use the [Linux process model](process-emulation.md) and optional
[released GKI contracts](android-gki-kernels.md). Selecting a process kernel
contract neither opens an image nor selects an Android API level. The
supervisor environment runs bounded function calls. It has no boot sequence,
host module loader, hardware, interrupt routing, scheduler, live per-CPU state
or implicit device peers. A successful link does not imply a working driver.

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
  Android v0 and v1 may carry an arm64 [`Image.gz` followed by DTBs](https://source.android.com/docs/core/architecture/bootloader/dtb-images).
  They can also contain an [`Image.lz4-dtb`](https://android.googlesource.com/kernel/msm/+/android-msm-marlin-3.18-oreo/build.config).
  Both files work on their own. `linux_boot.payload_size` counts the
  compressed kernel through its last checksum or length trailer. The
  input digest covers the complete file, including the trees.
* An [x86 bzImage](https://docs.kernel.org/arch/x86/boot.html) needs a
  Linux setup header, high-load flag and boot protocol 2.08 or later. The
  protected payload's own offset and length select the ELF stream. Physical
  entry addresses are translated using the loaded segments and executable
  section evidence. A single executable segment may also map read-only
  data. On i386 and x86-64, padding and data-pointer scans check the code
  section and skip ranges already claimed by function symbols, import
  stubs or unwind records.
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
* Recognized codecs include gzip, bzip2, Linux legacy LZ4, standard
  [LZ4 frames](https://github.com/lz4/lz4/blob/dev/doc/lz4_Frame_format.md),
  Zstandard, XZ and legacy LZMA. An LZ4 frame (`lz4-frame`) can use linked
  or independent blocks. NeverD checks its descriptor, declared size and
  any block or content checksums. External dictionaries are unsupported.
  A standalone stream must contain an arm64 Image or Linux module. The [arm64 Image.bz2 build](https://github.com/torvalds/linux/blob/v6.12/arch/arm64/boot/Makefile)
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
missing record are distinct. These names help select providers. The runtime
opens only the images in the supplied module set.

For an x86 boot image with an ELF payload or a compressed Linux module,
debug discovery reads DWARF, the build ID and `.gnu_debuglink` from the
decoded ELF. Before accepting embedded DWARF it verifies both the input file
and the decoded bytes against their load-time digests. A separate debug
file can supply names and lines. It cannot authenticate in-image extents.
Use `--no-debug` to omit debug discovery.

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

Both this query and the `exports` array from `headers --module-imports`
include `namespace` for a named
[Linux symbol namespace](https://docs.kernel.org/core-api/symbol-namespaces.html).
For bytes outside UTF-8, `namespace_hex` gives the original bytes in lowercase
hexadecimal. Empty namespaces omit both fields. The text table adds a
`Namespace` column only when at least one export uses it. To check a
consumer, compare the namespace against its `import_ns` records in
`headers --modinfo`. A matching CRC alone does not establish this.

This query needs consistent table boundaries. A stripped image may
lack enough information. For versioned imports compare the exact symbol
name and CRC with `headers --module-imports` before using its data.
See [Linux module versioning](https://github.com/torvalds/linux/blob/v6.12/Documentation/kbuild/modules.rst).

The kernel export JSON also reports `bitmap_abi.next_bit_args` when
one export named `_find_next_bit` has a matching, unambiguous definition
in the kernel's BTF. See [bitmap search](#select-the-bitmap-search-abi).

### Use the matching kernel's per-CPU data

`headers --kernel-exports`, `neverd_linux_kernel_exports_json` and
`Session.linux_kernel_exports` also expose `per_cpu` when NeverD can locate
the initial template. The [BTF data section](https://github.com/torvalds/linux/blob/v6.18/Documentation/bpf/btf.rst#L404-L425)
gives byte offsets and sizes. A linked ELF supplies the address of
`.data..percpu`. For a flat arm64 image two unambiguous names at different
offsets must give the same base and all other matches must agree. The
object includes a hexadecimal `addr`, byte `size` and `variables`. Each
variable gives an exported `name`, `offset` and `size`. An alias also gives
the original `btf_name`. If a template check fails, inspect `per_cpu_error`.
A kernel with no usable BTF can still provide ordinary exports.

```sh
fixtures=build/unittests/emulation/kernel-fixtures
python3 scripts/prepare_linux_kernel.py --neverd build/bin/neverd \
  --kernel "$fixtures/X64-percpu.elf" --per-cpu --import-addresses \
  "$fixtures/X64-percpu.ko" > per-cpu.json
```

This fixture starts with 72 bytes at [address zero](https://github.com/torvalds/linux/blob/v6.18/arch/x86/kernel/vmlinux.lds.S#L309).
`--per-cpu` copies them into `environment.per_cpu.bytes_hex` and rounds
the guest allocation up to 4096 bytes. For the import `kernel_ticks`
it writes `{"per_cpu_offset":64,"size":8}` under `import_data`. This
writable slice starts at 35. The report shows its actual guest `address`,
`kind` set to `per_cpu` and the offset from `per_cpu_base`. Direct CPU
offsets and symbolic references access the same bytes.

For i386 use `I386-percpu.elf` and `I386-percpu.ko` in the same command.
The template is 68 bytes at `0xc1001000`. The four-byte `kernel_ticks`
starts at offset 64. Run `add_ticks` with argument 7 under Unicorn and the
guest returns 42. Each new execution starts from the original template.

For your own module use the kernel from its build. The script checks
architecture, release when available, export addresses, variable sizes
and the CRCs requested by the module. It rejects an untyped import inside
the template and conflicting declarations. Keep `bytes_hex` and `writable`
off individual slices. The initial image does not include runtime changes
made by the Linux scheduler or a device probe.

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
Duplicate entries must agree. An empty list gives no ABI evidence. The
runtime checks versions against the supplied providers when both sides
carry them.

An optional `exports` array reports the module's own validated export table.
Each entry carries `name`, a link-time `addr` and an optional `crc`. Address
zero can identify the first function in a relocatable object. The loader
checks the relocation of the value and the name. A version can be a literal
or come from an absolute symbol, as in [arm64 Linux 5.15](https://github.com/torvalds/linux/blob/v5.15/arch/arm64/kernel/module.c#L280-L291).
A missing table gives no export evidence. Use the execution catalogue to
look up the final guest address.

### Read BTF from a module

If the module contains a complete `.BTF` table, use
`neverd types --no-debug --layout --json --type=queue_tag "$MODULE"` with
a type defined by that module. The local type APIs also read the module
directly, including non-allocated sections and compressed modules. The
following pairing step is specific to split BTF.

A type such as `struct virtio_driver` can live in the module when the
kernel builds virtio as a module. Set `KERNEL` to the exact kernel that
provided the [base BTF](https://github.com/torvalds/linux/blob/v6.1/scripts/Makefile.modfinal#L40-L46) at build time. Use an arm64 Image
or a linked vmlinux with BTF. Set `MODULE` to the matching module.
The first command only queries types. The second uses a registration
from `driver.json` to prepare the guest layout.

```sh
neverd types --no-debug --btf-base="$KERNEL" --layout --json \
  --type=virtio_driver "$MODULE"
python3 scripts/prepare_linux_kernel.py --kernel "$KERNEL" --module-btf \
  --driver-layouts --options driver.json "$MODULE"
```

For `--module-btf`, request at least one layout using the matching
kernel and a single module. A compressed module works too. Use
`neverd headers --json` to inspect `linux_module.btf_kind`. A module
without `.BTF` omits the field. For `standalone`, the tool reads layouts
from the module alone and keeps the kernel for configuration. For
`split`, it combines the type IDs and string offsets of the two tables.
The presence of `.BTF.base` marks the module as `distilled`. Other modules
report `invalid` if the section or table header is unreadable. Classification
does not validate the type records or resolve a dictionary. Import performs
those checks.

[GCC 15](https://github.com/gcc-mirror/gcc/blob/releases/gcc-15/gcc/btfout.cc#L373-L383)
can emit a named forward enum with size zero and no values. When reading
standalone module BTF, NeverD preserves the tag in pointer and function
declarations, including callbacks such as `device_get_dma_attr`. It keeps
the type ID separate from any later definition. The declaration has no
known size. A field or array that uses it directly by value still fails
import. Kernel and split tables keep their existing validation.

A split module can
[reuse only base strings](https://github.com/torvalds/linux/blob/v6.18/kernel/bpf/btf.c#L5089-L5096)
and have a zero-length string section. NeverD checks
the architecture, the release in `vermagic` against the kernel's UTS
release, and any comparable exported symbol versions. Two builds of
the same release can still differ. Keep the original pair together.
For `distilled` modules, use the same pairing command. NeverD reads the
[compact dictionary](https://docs.kernel.org/bpf/btf.html#btf-base-section)
in `.BTF.base` and [relocates](https://github.com/torvalds/linux/blob/v6.12/tools/lib/bpf/btf_relocate.c)
type IDs and string offsets in a private copy. Records embedded in module
structures must match the kernel's size, including through arrays and
typedefs. A pointer can refer to a uniquely named record whose size changed.
If a required type is missing or multiple candidates still match, the
import fails and the session retains its previous types. The original
module and kernel remain unchanged.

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
bracket expressions and escapes. This query ignores other bus aliases
and host configuration. Use `--builtin-modinfo` to query built-in drivers.

The third command requires one available node and one matching
module name. It checks the actual file's `.modinfo` before following
dependencies. Supply `--package` and a new `--stage-dir` instead of
`--module-dir` to select the primary driver from a package. Missing,
duplicate or stale candidates stop selection. See
[package inputs](#select-android-dlkm-modules-without-mounting-a-filesystem)
for additional provider partitions.

### Match a device alias without a device tree

For a saved PCI, USB, ACPI, I²C, SPI or other device identifier, use a
literal `--modalias` with the matching build's text `modules.alias`.
For example, this PCI ID can select `virtio_pci` in a GKI distribution
that ships it as a module.

```sh
ALIAS='pci:v00001AF4d00001000sv00001AF4sd00000001bc02sc00i00'
python3 scripts/match_linux_drivers.py --modules-alias /gki/modules.alias \
  --modalias "$ALIAS" --modalias 'acpi:BCM2E00:'
python3 scripts/prepare_linux_modules.py --neverd build/bin/neverd \
  --kernel /gki/kernel-6.12 --check-symbols --module-dir /gki \
  --modules-alias /gki/modules.alias --modalias "$ALIAS" > modules.json
```

The first command needs no NeverD binary. Its `aliases` array preserves
query order and lists all matching candidates. Supply up to 256 distinct
literal aliases with a bus prefix. To query up to 64 individual modules
instead, replace `--modules-alias` with repeated `--module` options.
That mode also reports the module path and firmware declarations.

If a module package includes a text `modules.alias`, `--package-alias`
reads it directly. This USB ID can select `ftdi_sio` in a matching GKI
system DLKM image.

```sh
python3 scripts/match_linux_drivers.py --package /images/system_dlkm.img \
  --modalias 'usb:v0403p6001d0100dc00dsc00dp00icFFiscFFipFFin00'
python3 scripts/prepare_linux_modules.py --neverd build/bin/neverd \
  --package /images/system_dlkm.img --package-alias \
  --modalias 'usb:v0403p6001d0100dc00dsc00dp00icFFiscFFipFFin00' \
  --stage-dir selected > modules.json
```

The first command previews the index without extracting any module. It
reports the relative index path in `package_alias` and counts files for
each candidate in `package_matches`. A count of zero means the file is
missing from that release. More than one file needs disambiguation.
The query accepts one `--image` and one `--partition`. For a device tree
in the same archive, use `--dtb-image` and `--node` together.

Without a path, `--package-alias` requires exactly one index in the primary
package. With multiple releases, specify an exact path relative to
`--package-root`, such as `--package-alias 6.12.0-gki/modules.alias`.
The index directory limits the search for the target and its dependencies
in that package. Explicit providers remain available for dependencies.
The index stays in memory and must fit within 32 MiB. The selected module
must still declare the alias in `.modinfo`. The same option works with
`--node` and a device tree.

The matcher applies [kmod's dash normalization](https://github.com/kmod-project/kmod/blob/v34/shared/util.c#L65-L106)
and case-sensitive matching. Outside OF it understands `*`, `?` and
alphanumeric classes such as `[0-9A-E]` in [module patterns](https://github.com/torvalds/linux/blob/v6.12/scripts/mod/file2alias.c).
Wildcards belong in the module's declaration. A query must give a
literal identifier. Escape sequences and POSIX character classes are
unsupported.

The second command requires exactly one matching module name. It checks
the selected file's own `.modinfo` aliases before following dependencies.
It also accepts `--package` and `--stage-dir` in place of `--module-dir`.
Use `--node` with a device tree separately to check node availability.
Neither mode probes a device, applies host modprobe rules or selects
built-in drivers.

### Resolve a saved module request

To check a [guest module request](#replay-module-requests) against a GKI
system DLKM image, pass the recorded name without a bus prefix.

```sh
python3 scripts/match_linux_drivers.py --package /images/system_dlkm.img \
  --request-name rtnl-link-can --request-name char-major-108-0
python3 scripts/prepare_linux_modules.py --neverd build/bin/neverd \
  --package /images/system_dlkm.img --package-alias --request-name rtnl-link-can \
  --stage-dir selected > modules.json
```

The `requests` array preserves input order. Each `name` can contain up to
59 printable ASCII bytes, with no path, colon or wildcard. The guest ABI
may impose a shorter limit. A direct name takes priority over matching
aliases and sets `by_name` to true. The preview counts matching files
under `package_matches`. The second command requires a single file,
verifies its module name and, for an alias, checks its own `.modinfo`.

With `--modules-alias` alone, the query can see only declared aliases.
Add `--module-dir` to include direct names and `directory_matches`, or use
`--module` to check specific files instead of an index. The query does not
apply host configuration, load code or change a replay result. Use `--modalias` for device requests such as `pci:…`.

### Look up drivers built into the kernel

Use [`modules.builtin.modinfo`](https://docs.kernel.org/kbuild/kbuild.html#modules-builtin-modinfo)
from the same kernel build. Kbuild prefixes each field with the built-in
module name. This index can answer a `--node`, `--modalias` or
`--request-name` query even when there is no separate `.ko`.

```sh
python3 scripts/match_linux_drivers.py --builtin-modinfo /gki/modules.builtin.modinfo \
  --modalias platform:xhci-hcd
python3 scripts/match_linux_drivers.py --package /images/modules.tar \
  --package-builtin 6.12.0-gki/modules.builtin.modinfo --request-name xhci-hcd
```

For example, the Android 16 GKI 6.12 build declares `platform:xhci-hcd`
on `xhci_plat_hcd`. The first query reports the original alias, the
normalized name, `builtin: true` and the declared `module_files` and
`firmware` strings. The arrays can be empty. Repeated values appear only
once, in declaration order. A direct name takes precedence over a request
alias. The matcher never opens paths from metadata.

With `--package-builtin` alone, select a package with exactly one such
index under `--package-root`. Supply an exact relative path if the package
has multiple releases. A built-in query reads only that index and does
not merge it with `modules.alias` or stage a module. The input must fit in
32 MiB and contain NUL-terminated fields. The index identifies drivers in the
build. Establishing whether the device bound to a driver requires separate
evidence.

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
In a raw DTB image, only the last tree may be followed by zero padding
to the next block boundary (a power of two from 512 bytes to 64 KiB).
The listed size excludes this padding. Trees in the list remain contiguous,
and declared DTB extents in boot images still require an exact fit.
A container holds up to 256 trees. Supply a zero-based `--dtb-index` for
multiple entries. The vendor ramdisk index is independent.

For a standalone arm64 `Image.gz-dtb`, `Image.lz4-dtb` or the kernel field
of Android boot v0/v1, the first DTB must follow one gzip member, one LZ4
frame or the final legacy LZ4 block. The legacy stream may end in a zero
word or the exact expanded size in little-endian bytes. The Python tree
reader needs the `lz4` package for either LZ4 format. The list must fill
the rest of that field or file. Padding, a second stream, unrelated
suffixes and a tree in the ramdisk cannot supply a DTB.
Both the input field and expanded kernel are limited to 512 MiB.
`--list-dtbs` reports offsets in the original file. Reuse the same path
with `--dtb` and select a tree with `--dtb-index`.

To see the available indexes without applying any overlays, run

```sh
python3 scripts/linux_device_tree.py /images/Image.gz-dtb --list-dtbs
python3 scripts/linux_device_tree.py /images/vendor_boot.img --list-dtbs
python3 scripts/linux_device_tree.py /images/dtbo.img --list-dtbs
```

Each row of `entries` gives the zero-based `index`, `kind` (`base` or
`overlay`), absolute file `offset`, stored `size`, `compression` and
`decoded_size` in bytes. Overlay rows include the fragment count.
[Android table entries](https://source.android.com/docs/core/architecture/dto/partitions)
retain `table_version`, `id`, `rev` and `custom`. Version 1 has a separate
`flags` field. `shares_payload_with` points to the first index using the
same data. Board metadata remains separate for each entry.

Root `model` and `compatible` strings are included when available. Raw
values that cannot be represented as these strings use a `_hex` suffix.
Values over 4096 bytes are reported by size with a `_size` suffix.
Listing checks every entry. It needs no overlay tool and does not resolve
symbols or choose a board.

For a board with [device tree overlays](https://source.android.com/docs/core/architecture/dto/multiple),
put `fdtoverlay` from the device tree compiler on `PATH`. Only applying overlays
requires this tool. Select the base first, then list the overlay files and
their zero-based entry indexes in application order. This example applies
entries 2 and 0 of a single `dtbo.img` to tree 1 in `vendor_boot.img`.

```sh
python3 scripts/linux_device_tree.py /images/vendor_boot.img --dtb-index 1 \
  --dtbo /images/dtbo.img --dtbo-index 2 --dtbo-index 0 \
  --node /soc/sensor@48 --device 0x5a00
```

An index belongs to the preceding `--dtbo` or `--dtbo-image`. Repeat
the option to switch files. Omit the index only for a single entry. The same options work
with `match_linux_drivers.py`, `prepare_linux_modules.py`,
`prepare_linux_kernel.py` and `prepare_linux_process.py`. For those
preparation scripts, supply the base image with `--dtb`. Matching,
binding and property selection use the merged tree. NeverD does not
infer the board or choose overlays based on hardware IDs.

Use `--dtb-image` for an exact image in a local Android ZIP or full OTA.
Select overlays from that same package with `--dtbo-image`. Local `--dtbo`
files can be mixed in, using the order on the command line. Use the names
from `--list-images`. Offsets in `--list-dtbs` refer to the selected image.

```sh
python3 scripts/linux_device_tree.py /images/ota.zip \
  --dtb-image payload.bin/dtbo.img --list-dtbs
python3 scripts/prepare_linux_modules.py --neverd build/bin/neverd \
  --package /images/ota.zip --image payload.bin/vendor_boot.img --ramdisk-index 0 \
  --kernel-image payload.bin/boot.img --dtb-image payload.bin/vendor_boot.img \
  --dtb-index 1 --dtbo-image payload.bin/dtbo.img --dtbo-index 2 \
  --node /soc/sensor@48 --modules-alias modules.alias --stage-dir selected
```

For module selection, `--package` supplies the archive. Use `--dtb-image`
with `--image` and omit `--dtb`. A shared image such as `vendor_boot.img`
is extracted and counted once. Supply the matching `modules.alias` as a
local file or use `--package-alias` when it is inside the module tree.
To read only the tree from a package in the other commands,
supply the archive in place of the base DTB.

To prepare a module or process with a kernel from a package, pass the
archive as `--kernel` and select `--kernel-image`. With `--dtb-image`
and no separate `--dtb`, the kernel, tree and packaged overlays share
one selection and a combined 1 GiB limit. The module or user executable
remains a local file.

```sh
python3 scripts/prepare_linux_kernel.py --neverd build/bin/neverd \
  --kernel /images/ota.zip --kernel-image payload.bin/boot.img \
  --dtb-image payload.bin/vendor_boot.img --dtb-index 1 \
  --dtbo-image payload.bin/dtbo.img --dtbo-index 2 \
  --node /soc/sensor@48 --device 0x5a00 /modules/sensor.ko
python3 scripts/prepare_linux_process.py --neverd build/bin/neverd \
  --kernel /images/ota.zip --kernel-image payload.bin/boot.img \
  --dtb-image payload.bin/vendor_boot.img --dtb-index 1 \
  --dt-property /proc/device-tree/model /bin/guest
python3 scripts/verify_linux_kernel.py --neverd build/bin/neverd \
  --backend unicorn --edge-cases --kernel-image payload.bin/boot.img /images/ota.zip
```

For `verify_linux_kernel.py` the selector applies to every input archive.
Its output records the archive path as `image`, the selected name as
`kernel_image` and the SHA-256 of the selected image bytes as `sha256`.
Preparation and verification discard temporary images on exit. To keep
a kernel in a module catalogue, use `prepare_linux_modules.py` with
`--stage-dir`.

Each input must pass the FDT checks. An overlay must include a fragment
with a target. There can be up to 256 selected overlays and 64 MiB of
decoded overlays in total. The output must be a complete tree within
16 MiB. Missing targets, invalid output and tool failures stop preparation.
Only temporary copies are passed to [`fdtoverlay`](https://github.com/dgibson/dtc/blob/v1.7.2/fdtoverlay.c).

Each `--dt-property` adds one literal catalogue path. Use the
[Linux device tree paths](https://github.com/torvalds/linux/blob/v6.12/Documentation/ABI/testing/sysfs-firmware-ofw)
the program opens. These entries expose selected property bytes without
recreating the procfs symlink or enumerating a complete sysfs tree.
Binary cells retain big-endian order. String lists retain NUL separators
and a zero-length flag creates an empty file. Files marked `security-`,
missing properties, conflicting paths and an explicitly disabled kernel
interface are rejected. Use a final tree if bootloader fixups matter.
No model, CPU count or device access is inferred from the file.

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

For a decoded wrapper the JSON contains `linux_boot` or `linux_module` with
`compression`, `payload_offset`, `payload_size`, decoded `kernel_size` and
`kernel_sha256` or `module_size` and `module_sha256`. Boot metadata can include
`android_header_version` and `x86_boot_protocol`. The offset refers to the
innermost stored stream in the original file. Input identity remains the
original file's SHA-256. Analysis and virtual-address reads use decoded bytes.
File patch overlays on the wrapper are rejected.

Stripped x86 ELF recovery checks kallsyms token, index, marker, address and
name streams together. Validated exports and independent instruction and
section evidence distinguish callable entries from objects. A stripped
i386 or x86-64 kernel can also identify a function through one `T` or `t`
label in file-backed executable `.text` and exactly one matching function
definition in a read-only `.BTF` section. This covers local names such as
`put_dec_full8` on GKI builds without profiling markers. Weak or repeated
labels, declarations and malformed tables supply no such evidence. The
loader keeps the original address and does not infer a body length or
publish a new export.

Kernel exports come from ordered `__ksymtab` and `__ksymtab_gpl` records.
On flat arm64 images the recovered linker boundaries locate these tables
and their CRC arrays in read-only storage. Older images such as Android
3.18 can use [two absolute pointers](https://github.com/torvalds/linux/blob/v3.18/include/linux/export.h)
per entry. NeverD translates both pointers from the verified `_text`
address to the loaded image. The value can identify zero-filled storage
inside the boot allocation. The name must point into the file-backed
string pool. These records have no namespace. On 3.18, each optional
CRC occupies the low 32 bits of a zero-extended 64-bit slot. If the pointer
and relative formats both match, the loader rejects the table.

In some Android 4.4 and 4.9 kernels the export slots are initially zero.
NeverD checks the [early arm64 relocation loop](https://github.com/torvalds/linux/blob/v4.9/arch/arm64/kernel/head.S)
in `__relocate_kernel` or `__primary_switch`, its offset and size literals,
and the link address against kallsyms. It resolves contiguous public and
GPL tables in a temporary copy. Every pointer and 64-bit version slot needs
one matching `R_AARCH64_RELATIVE`, including a zero CRC. A missing record,
overlap, duplicate or conflicting on-disk value invalidates both tables.
This query leaves the image unchanged. Kernel execution separately validates
the other boot relocations.

Later kernels can use [32-bit CRC slots](https://github.com/torvalds/linux/blob/v4.14/include/linux/export.h)
alongside relocated 64-bit pointer pairs. For this layout the export
query reads the embedded configuration. Both tables need exactly one
32-bit word per export, `CONFIG_MODVERSIONS=y` and no enabled
`CONFIG_MODULE_REL_CRCS`. The words are read directly. An `R_AARCH64_ABS32`
at a version word is accepted only once, with symbol index, addend and
stored value all zero. Missing or damaged configuration and relative
CRC references leave this layout unsupported.

Some Linux 6.1 and later kernels include only text kallsyms. When the kernel version and read-only interval are known,
the loader can recover a unique pair of sorted PREL32 tables followed by
one CRC per record and a contiguous string pool. Both runs must agree
with independent text labels. Missing evidence, conflicting candidates or
damaged explicit boundaries supply no implicit bindings.
The same tables in a module are interpreted **after** relocation.

On arm64 Image inputs without an EFI export directory, `exports`,
`modules lookup` and `--func` use entries corroborated by an exact kallsyms
text name at the same address. The first instruction must fit in file-backed
executable code before the next symbol. Replacement storage and read-only
data are excluded. The name also works in `disasm` (including instruction
IR and register flow), `hex --addr` and `xrefs --addr`. Use `cfg --func`
with the exact export name or its starting address, even when `funcs`
has no entry there. An interior address alone does not establish a new
graph entry. Explicit queries leave automatic discovery unchanged.
For a single selected function with only a synthetic name, normal and
fast decompilation use a unique verified text export. If several names
share the address, the output retains the address-based name. A name
already present in the function list takes precedence over this fallback.
For example, the loader can identify two adjacent leaf functions from
their text labels and complete instruction ranges even when only the
first function is exported. `Session.function_at` and `Session.function_by_name`
then expose both entries. A verified lookup alone adds no entry to this list.

Some GKI builds keep code but trim its module export. For a name missing
from the ordinary symbol, export and debug results, `modules lookup` and
kernel execution can also use a unique global kallsyms text label (`T`)
with exactly one matching definition in embedded BTF. This works even
when the producer marks all BTF functions static. The same instruction
and mapping checks apply. Local, weak, repeated or declaration-only names
cannot establish an entry. This lookup uses the Image alone. It adds no
export, module import binding or automatic analysis entry.

You can use the verified name with `cfg --func`, `disasm --func`,
`hex --addr`, `xrefs --addr` and the normal and fast decompilers.
For an explicitly requested entry with no stated name, a unique verified
export takes precedence. Only when there is no such export does a single
verified definition supply the display name. Ambiguous exports still
retain the address-based name.

## Run a function

Build with `NEVERD_ENABLE_CPU_EMULATION=ON`. The C SDK, Python execution
binding and [JSON-lines CLI](runtime-modules.md) share one workload owner.
The following example uses the freestanding test fixtures.

```sh
python3 scripts/build.py build --target NeverDLinuxKernelExecutionTests
cd build/unittests/emulation/kernel-fixtures
cat >modules.json <<'JSON'
{"modules":[
  {"id":"core","image":"X64-linked.elf"},
  {"id":"counter","image":"X64-bridge.ko"},
  {"id":"demo","image":"X64-leaf.ko"}
]}
JSON
cat >execution.json <<'JSON'
{
  "environment":{
    "kind":"linux-kernel","cpu":{"backend":"unicorn"},
    "module_id":"demo","kernel_id":"core","dependency_ids":["counter"],
    "monotonic_ns":37,"symbol":"init_module"
  },
  "run":{"limits":{"instructions":100000,"events":10000}}
}
JSON
python3 - <<'PY'
import json, subprocess

cmd = ["../../../bin/neverd", "execution", "execution.json", "--modules=modules.json"]
with subprocess.Popen(cmd, text=True, stdin=subprocess.PIPE,
                      stdout=subprocess.PIPE) as cli:
    print(cli.stdout.readline().strip())
    for op in ("run", "inspect", "quit"):
        print(json.dumps({"id": op, "op": op}), file=cli.stdin, flush=True)
        reply = json.loads(cli.stdout.readline())
        if reply.get("id") != op or not reply.get("ok"):
            raise RuntimeError(reply)
        print(json.dumps(reply["result"], indent=2))
PY
```

Wait for the response to each command. The CLI runs `run` on a worker.
EOF or an early `quit` requests a pause.

With the fixture's expected providers, `environment_report.init_status` is
zero. The counter module calls a function in the linked kernel and uses the
explicit clock value. Replace the three `X64` prefixes with `AArch64` for
the same arm64 workload.

* `module_id` is the sole primary binary. For a kernel image it can name a
  linked ELF, arm64 Image or supported wrapper. For a module it names an
  ELF32 (i386) or ELF64 little-endian `ET_REL` Linux module, optionally compressed.
  Both analysis and execution assign each allocated module section its own
  address. For example, a nonzero `sh_addr` on GCC's
  `__patchable_function_entries` can overlap `.text` in the file. A module
  symbol keeps its offset within its own section when moved into guest RAM.
* `kernel_id` is an optional linked kernel provider for a module.
  `dependency_ids` lists up to 64 additional modules, prerequisites first.
  All inputs must share an architecture. Supply the files explicitly.
  Nothing walks the host's `/lib/modules`. By default dependencies are mapped
  without running their initializers. To call them, [select the providers](#run-selected-module-dependencies).
  Additional generic `bindings` are rejected.
* To derive the order from [modpost's dependency records](https://github.com/torvalds/linux/blob/v6.12/scripts/mod/modpost.c),
  replace `"dependency_ids":["counter"]` with `"resolve_dependencies":true` and
  change the provider's catalogue ID from `counter` to `guest_consumer`.
  NeverD reads `depends=guest-consumer` from the primary module, replaces
  hyphens with underscores and requests that exact catalogue ID. The
  selected file must declare the same normalized name. The primary
  `module_id` can keep its original ID.
  Each module needs one `name` and one `depends` record. An empty
  `depends=` ends the search. Shared prerequisites appear once, before their
  consumers, in first-visit order. Unreferenced lazy files remain unopened.
  Missing, malformed or conflicting metadata, cycles and more than 64
  distinct dependencies fail before mapping. The report sets
  `dependency_source` to `modinfo` and shows the resolved `dependencies`.
  Use explicit order for modules with incomplete metadata or other ID schemes.
  Soft dependencies, aliases and device discovery are outside this lookup.
* Only earlier declared exports can resolve imports. The linker validates
  relocation fields, signed ranges, instruction forms and overlap before
  publishing the group. It checks matching version entries in `__versions`
  or paired `__version_ext_names` and `__version_ext_crcs` against available
  export CRCs. `checked_versions` counts comparisons. Missing CRC evidence
  is not a match. This model does not certify module signatures, licenses,
  symbol namespace permissions, vermagic compatibility or kernel policy.
* Choose `symbol` for a callable primary symbol, or `entry` for an absolute
  executable guest address in a linked kernel. `arguments` takes native
  words or [explicit 64-bit integers](#run-an-i386-kernel-function).
  Use hexadecimal strings for full-width addresses. Omitting both
  targets prepares the mappings without calling an implicit boot entry.
  `cleanup:true` is valid only with `init_module` and no arguments. It
  calls `cleanup_module` only on a zero signed 32-bit initialization result.
* Older arm64 EFI kernels can put code and data in a single writable
  executable PE `.text` section. The entry branch normally targets the
  section start. On older relocatable EFI and raw Images with a verified
  early relocation loop, the header can branch to `_sinittext` instead.
  In that layout `_stext` and the first regular code page must agree.
  Both layouts require read-only bounds, `_sinittext`, `_einittext` and the
  [initial thread union at the start of writable data](https://github.com/torvalds/linux/blob/v3.18/include/asm-generic/vmlinux.lds.h).
  Permanent and init text pages are read/execute. Writable data and BSS
  are read/write. Other pages in the section are read-only. A partial
  final init page permits calls only within the text extent. Missing or
  conflicting evidence leaves the combined section unsupported.
* The checked CPU maps memory in 4 KiB units. A little-endian arm64 Image
  can still supply functions compiled for larger pages. For a direct call
  or a module with an Image provider, `kernel_page_size` reports the
  declared kernel granule in hexadecimal when available. On x86-64 it
  is always 4096. For standalone arm64 modules, explicitly supply 4096,
  16384 or 65536 when an attribute helper needs the granule. The model does
  not implement the kernel MMU or page table walks. Big-endian Images
  are excluded from execution.
* Guest memory defaults to 128 MiB and
  is capped at 512 MiB, including private stacks, return stubs, module
  mappings, any requested heap and arm64 task storage. Each module has a limit of 4,096 imports
  and 1,048,576 relocations. The kernel-owned space name is `kernel`.
  Executable file ranges are immutable. Addresses in a relocation gap,
  per-CPU template or a helper stub are not user-selectable call targets.

### Run an i386 kernel function

Select a little-endian i386 kernel, a supported boot wrapper or an ELF32
module. The CPU uses the `x86` architecture with `software-cpu-v1`, 4 KiB
pages and Unicorn. To inspect a mapped image before calling the function,
add `"pause_stages":["loaded"]` to `run`.

```json
{
  "environment": {
    "kind": "linux-kernel", "module_id": "core",
    "cpu": {"backend": "unicorn"},
    "symbol": "int_sqrt", "arguments": [1764]
  },
  "run": {"limits": {"instructions": 100000}}
}
```

For a reproducible example set `core` to `I386-linked-O2.elf` from
`NeverDLinuxKernelFixtures`. The expected result is 42. From the repository
root, this command also checks the integer square root at 19 boundaries.

```sh
python3 scripts/verify_linux_kernel.py --neverd build/bin/neverd \
  --backend unicorn --decompile --edge-cases --ticks \
  build/unittests/emulation/kernel-fixtures/I386-linked-O2.elf
```

For a nested call to an ordinary i386 function, use `linux_kernel_i386`.
Plain arguments and the default result are unsigned 32-bit words.
Pass a negative number as its bit pattern.
The [Linux i386 compile flags](https://github.com/torvalds/linux/blob/v6.12/arch/x86/Makefile#L108-L126)
select [regparm(3)](https://gcc.gnu.org/onlinedocs/gcc-14.3.0/gcc/x86-Function-Attributes.html).
The first three word slots use EAX, EDX and ECX. Stack arguments start
immediately after the return address, with four-byte alignment.

For an unsigned 64-bit parameter, use `{"u64":"0x8000000000000005"}` in
either the environment or the `invoke` argument list, even when the value
fits in one word. The low word goes first. If only ECX remains, the
[whole pair moves to the stack](https://github.com/llvm/llvm-project/blob/release/21.x/clang/lib/CodeGen/Targets/X86.cpp#L581-L610)
along with all following arguments. The unused ECX slot counts toward the
64-word limit. Set `"return_u64":true` to read EDX:EAX. The default reads
EAX alone. `init_module` always uses a signed 32-bit status. On x86-64 and
arm64 each `u64` occupies one native word and the result already has 64 bits.
For an i386 [asmlinkage](https://github.com/torvalds/linux/blob/v6.12/arch/x86/include/asm/linkage.h#L18)
or [variadic](https://gcc.gnu.org/onlinedocs/gcc-14.3.0/gcc/x86-Function-Attributes.html)
function, select `linux_kernel_i386_cdecl`. The first word is at ESP + 4.
Each `u64` takes two consecutive stack words, low word first. Supply the
promoted integer widths yourself. Aggregate and floating-point arguments
are unsupported. The selection applies only to the requested function.
Ordinary imported helpers retain their own calling conventions.

Bind `I386-services-O2.ko` as `core` to check the entry call below.
`stack_sum` calls `strlen` and returns `0x123456798765432C`. Use
`entry_abi` only with an explicit i386 symbol or image address outside
module initialization. For a nested `invoke`, set `"abi":"linux_kernel_i386_cdecl"`
on the invocation itself.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "core",
    "cpu": {"backend": "unicorn"},
    "symbol": "stack_sum",
    "entry_abi": "linux_kernel_i386_cdecl",
    "arguments": [1, 2, {"u64": "0x1234567887654321"}, 4],
    "return_u64": true
  }
}
```

For the default regparm(3) convention, use `I386-linked-O2.elf` as `core`.
Two single words leave only
ECX free, so the pair and the last argument go on the stack. The expected
`return_value` is `"0x9234567900000002"`.

```json
{
  "environment": {
    "kind": "linux-kernel", "module_id": "core",
    "cpu": {"backend": "unicorn"},
    "symbol": "spill_pair", "return_u64": true,
    "arguments": ["0x12345678", "0xffffffff", {"u64": "0x8000000000000005"}, 2]
  }
}
```

The module linker accepts `R_386_32`, `R_386_PC32` and `R_386_PLT32`. It adds
the symbol address to the original word and subtracts the relocation address
for a PC-relative field. It writes the low 32 bits, following the
[Linux module loader](https://github.com/torvalds/linux/blob/v6.12/arch/x86/kernel/module.c#L52-L67).
Standalone modules support entry and return handling, register thunks,
selected byte and string operations such as `memcpy` and `memcmp`, and
fixed-signature allocation helpers. Supply a private `heap` for `__kmalloc`,
`kfree`, `kmemdup`, `kmemdup_nul`, `kstrdup` and their supported variants.
A `kmalloc_caches` entry holds a 4-byte guest pointer on i386.
When guest code calls `printk`, `_printk`, `sprintf`, `snprintf`, `scnprintf`,
`alloc_workqueue`, `alloc_workqueue_noprof` or
[`__request_module`](#replay-module-requests), the variadic helper
[reads every argument from the stack](https://gcc.gnu.org/onlinedocs/gcc-14.2.0/gcc/x86-Function-Attributes.html).
`long`, `size_t` and `ptrdiff_t` use one 32-bit word, and `long long` uses
two consecutive words, low word first.
On i386 you can replay the [bus registrations](#replay-driver-registration)
listed below, [text search](#register-a-text-search-algorithm) and
[network notifiers](#register-a-network-device-notifier). Supply offsets
for the 32-bit module. Bus and ACPI registration, bus notifiers, firmware
requests, DMI, private slab caches, [workqueues and block majors](#track-a-workqueue-and-a-block-device-major),
qspinlocks and queued read/write locks (including IRQ variants), wait
queues, completions, socket buffers, mutexes, inline IDAs and cleanup of
empty IDRs and XArrays use the guest word size. Startup policy can declare
USB and firmware driver settings, empty PCI, ACPI and network device
inventories, a 32-bit DRM mask, disabled debugfs, no rescheduling and idle external queues.
64-bit layouts and user process adapters do not apply to i386.

### Call a kernel from Python

The Python SDK accepts the same configuration as the CLI. Set
`PYTHONPATH=pluginsdk/python` when running from the repository. This
example expects a CPU-enabled library and an image exporting `int_sqrt`.

```python
import ctypes
from pathlib import Path

from neverd_plugin import Execution
from neverd_plugin.ffi import HostAPI

host = HostAPI(ctypes.CDLL(str(Path("build/bin/libneverd.so").resolve())))
modules = {"modules": [{"id": "core", "image": str(Path("Image").resolve())}]}
config = {"environment": {"kind": "linux-kernel", "module_id": "core",
                          "cpu": {"backend": "unicorn"},
                          "symbol": "int_sqrt", "arguments": [1764]}}
with Execution(config, modules=modules, host=host) as guest:
    event = guest.command("run")
    assert event["state"] == "completed", event
    result = guest.command("inspect")["environment_report"]
    assert int(result["return_value"], 16) == 42
```

`modules` can also be a catalogue path. The native library owns the
stopped workload, guest memory and module bindings. `command` returns
the result object from the [execution protocol](runtime-modules.md).
A rejected command raises `NeverDError`. The context manager closes the
workload on exit.

### Initialize pointers in guest structures

A Linux `list_head` starts empty when its `next` and `prev` both point
back to the head. For an x86-64 or arm64 function taking a pointer to an
empty list, include the following fields in the `invoke` request along
with the entry and ABI.

```json
{
  "arguments": [{"buffer": 0}],
  "buffers": [
    {"size": 16, "pointers": [
      {"at": 0, "buffer": 0},
      {"at": 8, "buffer": 0}
    ]}
  ]
}
```

On i386 use a size of 8 and field positions 0 and 4. For a list embedded
at byte 24 of an LP64 structure, give the buffer at least 40 bytes.
Use `at` values 24 and 32 and set both target `offset` values to 24.
The argument can still point to the start of the structure.

After `invoke` and before `run`, issue `inspect` to get
`invocation.buffer_addresses`. This array contains the guest addresses
in request order, including buffers with `capture` set to `false`. For
example, `read` at the first address above returns the two initialized
links before the guest runs. The addresses are valid only for this
invocation. Recreate the [pointer fields](runtime-modules.md) for each
call. C++ clients using `ExecutionRunSnapshot` must rebuild.

### Prepare a distribution module set

From the repository root, [prepare_linux_modules.py](../scripts/prepare_linux_modules.py)
writes a catalogue for one target and its reachable prerequisites. Pass
each candidate directory explicitly with `--module-dir`. The script indexes
ordinary module filenames recursively and asks `neverd headers` for the
selected modules. For example, use these commands with a matching image
and module directory.

```sh
python3 scripts/prepare_linux_modules.py --neverd build/bin/neverd \
  --kernel /images/boot.img --module-dir /images/modules \
  /images/modules/example.ko > modules.json
printf '%s\n' '{"environment":{"kind":"linux-kernel","cpu":{"backend":"unicorn"},"module_id":"linux.target","kernel_id":"linux.core","resolve_dependencies":true}}' > execution.json
build/bin/neverd execution execution.json --modules=modules.json
```

The final command prepares a link without invoking guest functions.
Send `{"id":"check","op":"inspect"}` and inspect `environment_report`,
then send `{"id":"end","op":"quit"}`. With no `--kernel`, omit
`kernel_id` from the request as well. Provider filenames must follow
`name.ko` with an optional compression suffix. Ambiguous matches and
missing files fail without writing a partial catalogue. The script does
not follow directory links or consult host module configuration.

### Check symbols before staging modules

Add `--check-symbols` to a catalogue command with `--kernel`. Use the
script and CLI from the same build. For example, check a driver in
`vendor_dlkm_a` against both the kernel and its packaged dependencies.

```sh
python3 scripts/prepare_linux_modules.py --neverd build/bin/neverd \
  --kernel /images/boot.img --check-symbols --package /images/super.img \
  --partition vendor_dlkm_a --partition system_dlkm_a \
  --stage-dir ./checked-drivers example.ko > modules.json
```

The check reads only the selected modules. For each one, it looks up
imports in the kernel and the providers reachable through that module's
own `depends` records. It also checks [version requirements](https://github.com/torvalds/linux/blob/v6.18/kernel/module/version.c)
without relocations, including `module_layout`. Each requested CRC must
match. Missing [weak imports](https://github.com/torvalds/linux/blob/v6.18/kernel/module/main.c#L1455-L1469)
are counted separately.

For [symbol namespaces](https://docs.kernel.org/core-api/symbol-namespaces.html)
this check requires an exact `import_ns` declaration, even if a particular
kernel would allow it to be missing. For a `module:` restriction it checks
the consumer's module name against the export's list of names and trailing
wildcards. Only module names treat hyphens and underscores alike.

On success, standard output still contains the catalogue. The counts on
standard error are per consumer and symbol. On failure the script reports
the mismatch, discards its new staging directory and writes no catalogue.
The check reads metadata without running code. Relocations, supported
instructions, licensing and other kernel load policies are outside its scope.

### Prepare a standalone module environment from a matching kernel

Use [prepare_linux_kernel.py](../scripts/prepare_linux_kernel.py) when the
module needs settings from its build but will use standalone helpers.
The image supplies metadata and remains outside the module catalogue.
For a driver that uses [packet buffer helpers](#adjust-a-packet-buffer),
run the following commands with a kernel that contains BTF.

```sh
python3 scripts/prepare_linux_modules.py --neverd build/bin/neverd \
  --module-dir /images/modules /images/modules/example.ko > modules.json
python3 scripts/prepare_linux_kernel.py --neverd build/bin/neverd \
  --kernel /images/boot.img --sk-buff /images/modules/example.ko > execution.json
```

The second command emits execution JSON for `linux.target`. Use
`--module-id` for another catalogue ID or `--options` for an existing
execution JSON, including its CPU backend, import declarations, dependency
selection, arguments and limits. It checks architecture and any observed
UTS release against the module's `vermagic`. These checks cannot prove an
identical build. Supply the exact matching image.

It carries over `tick_hz` from `CONFIG_HZ` when present, uses 4096 for
x86-64 `kernel_page_size` and reconciles the arm64 Image flags with any
configured page size. `--gki-from-image` additionally requires the UTS
Android branch. `--sk-buff` reads the field layout from kernel BTF with
`types --no-debug` so a companion debug file cannot replace it.
For [packet queues](#queue-packet-buffers), add `--skb-queue` to
check the two list prefixes, queue size, lock offset and lock types in
BTF. It sets `spinlock_layout` to `qspinlock` only for the supported
layout. For [wait queues](#manage-a-wait-queue), use `--wait-queue` to
check both queue heads, the entry, the list links and both lock types.
For [completions](#signal-and-consume-a-completion), use `--completion`
to check the counter and the embedded simple wait queue. The four
layout options share the structure query. If the cursor type is
`sk_buff_data_t`, the script also checks its underlying type. Omit them when
the driver needs none of these layouts. The command rejects
conflicting settings. To use a [linked kernel](#bind-a-bus-driver-to-a-linked-kernel),
pass `--kernel-id` and omit standalone layouts and synthetic imports.
The command supplies no missing functions, packet contents or devices.

### Select images from an Android ZIP

For a local build ZIP containing `.img` files, first inspect the directory.
An [Android target-files build](https://android.googlesource.com/platform/build/+/refs/heads/main/core/Makefile#6748)
can put images under `IMAGES/`. Use the exact names in the listing, including
the directory when present.

```sh
python3 scripts/prepare_linux_modules.py --package target-files.zip --list-images
python3 scripts/prepare_linux_modules.py --package target-files.zip \
  --image IMAGES/vendor_boot.img --list-ramdisks
python3 scripts/prepare_linux_modules.py --package target-files.zip \
  --image IMAGES/system_dlkm.img --list-loads
python3 scripts/prepare_linux_modules.py --package target-files.zip \
  --image IMAGES/system_dlkm.img --kernel-image IMAGES/boot.img \
  --load-index 0 --stage-dir selected-modules --check-symbols
```

For ordinary images, `--list-images` reads the ZIP directory and reports
names, sizes, compressed sizes, ZIP methods and recorded CRC32 values.
For a catalogue, the first `--image` is the primary package. Further images
supply dependencies from `lib/modules` like `--provider-package`. Use one
image for a listing. A selected `super.img` still needs `--partition`
for module selection. Use `--ramdisk-index` as usual for `vendor_boot`.

`--kernel-image` keeps the selected kernel in `linux.core.img` alongside
the staged modules. You can select the same member for the kernel and its
ramdisk, or pass an external `--kernel` instead. A failed dependency or
symbol check rolls back the kernel and modules together.

Use regular stored or deflated entries. The reader checks their CRC32
during expansion and never turns member names into host paths. The ZIP
directory read is limited to 16 MiB, the index to 256 images and the
selected images together to 1 GiB after expansion. The kernel and modules
share the existing 512 MiB staging budget. ZIP signatures are outside
this check. Nested ZIPs are unsupported.

### Select full Android OTA partitions

The same commands accept [update_engine version 2 payloads](https://android.googlesource.com/platform/system/update_engine/+/refs/heads/main/update_metadata.proto).
List the package first. A raw `payload.bin` exposes `<partition>.img`.
A stored `payload.bin` at the root of an OTA ZIP adds the prefix
`payload.bin/`. Pass the exact listed name, including that prefix.

```sh
python3 scripts/prepare_linux_modules.py --package payload.bin --list-images
python3 scripts/prepare_linux_modules.py --package payload.bin \
  --image system_dlkm.img --list-loads
python3 scripts/prepare_linux_modules.py --package ota.zip --list-images
python3 scripts/prepare_linux_modules.py --package ota.zip \
  --image payload.bin/system_dlkm.img --kernel-image payload.bin/boot.img \
  --stage-dir ota-modules --load-index 0 --check-symbols
```

The index reports the partition size, block size, minor version, number of
operations and recorded SHA-256. Listing reads the manifest without applying
operations. Selecting an image requires a full payload (minor version zero),
a partition hash and complete nonoverlapping destination ranges. Supported
operations are `REPLACE`, `REPLACE_BZ`, `REPLACE_XZ` and `ZERO`. The reader
follows each operation's extent order and verifies any recorded operation
hash and the final partition hash. It rejects delta updates, `DISCARD`,
source-dependent operations and incomplete partitions.

The reader seeks directly to selected data. It does not verify the full
OTA ZIP member's CRC or authenticate the package. The manifest is limited
to 16 MiB and 65,536 operations. Each selected partition can describe up to
262,144 destination extents. The image and staging limits above still apply.
Only local temporary files are created. No updater or post-install code runs.

### Inspect an Android modules.load file

To see which modules a boot ramdisk or DLKM package requests, read its
[Android load lists](https://source.android.com/docs/core/architecture/kernel/kernel-module-support)
without extracting any module files.

```sh
python3 scripts/prepare_linux_modules.py --package system_dlkm.img --list-loads
python3 scripts/prepare_linux_modules.py --package vendor_boot.img \
  --ramdisk-index 1 --list-loads --load-list modules.load.recovery
```

`load_lists` contains the relative `path` of each regular `modules.load` or
`modules.load.*` file under `--package-root` (default `lib/modules`).
Each `requests` row has its zero-based `index`, one-based `line`, original
`entry`, normalized `name` and number of matching module files in that
tree. A `matches` value of zero means no file was found. A value above
one means the name is ambiguous. An empty list and a missing file are
distinct. Use one name or path per line. Comments and blank lines are
ignored, and repeated requests retain their positions.

Choose one request to prepare a normal single-target execution catalogue.

```sh
python3 scripts/prepare_linux_modules.py --neverd build/bin/neverd \
  --package system_dlkm.img --load-index 0 --stage-dir ./first-module \
  --kernel ./Image --check-symbols > modules.json
```

The default selection needs a single `modules.load`. Use `--load-list`
with the exact relative path from the listing to select another file.
For a `super` image choose a primary `--partition` for listing. When
preparing a target, additional partitions may provide dependencies.
As in [Android libmodprobe](https://github.com/aosp-mirror/platform_system_core/blob/main/libmodprobe/libmodprobe.cpp#L38-L56),
a request selects a normalized basename. NeverD also recognizes supported
compression suffixes. Paths in the list never become host paths. Each list
searches its own directory and descendants in the primary package.
Explicit dependency sources remain available. Staging rechecks the
module name and follows `.modinfo` dependencies. Request order can differ
from initialization order. This command does not apply soft dependencies,
blocklists, options or aliases, and loads nothing into the host kernel.

### Select Android DLKM modules without mounting a filesystem

Use `--package` and `--stage-dir` together. The positional argument
selects a module by basename. The script reads the module tree in an
[Android GKI module partition](https://source.android.com/docs/core/architecture/partitions/gki-partitions)
or a build archive. It writes only the target and the archive providers
reached through `.modinfo` to a **new** directory. Keep that directory
while the resulting catalogue is in use.

```sh
python3 scripts/prepare_linux_modules.py --neverd build/bin/neverd \
  --kernel /images/Image --package /images/system_dlkm.erofs.img \
  --stage-dir selected-modules zram.ko > modules.json
```

For [cross-partition dependencies](https://source.android.com/docs/core/architecture/partitions/gki-partitions),
add one or more `--provider-package` inputs. A vendor driver can use a
module from the system partition without copying either directory tree.

```sh
python3 scripts/prepare_linux_modules.py --neverd build/bin/neverd \
  --kernel /images/Image --package /images/vendor_dlkm.img \
  --provider-package /images/system_dlkm.img \
  --stage-dir selected-drivers sensor.ko > modules.json
```

Replace `sensor.ko` with a file in the selected partition. The positional
name is resolved only inside `--package`. To use a local target instead,
omit `--package` and supply a path to the file. Each provider package uses
`lib/modules`. The `--package-root` and `--ramdisk-index` options select
the tree and fragments in the target package only.

| Package | Reader | Default or explicit module root |
|---|---|---|
| `system_dlkm_staging_archive.tar.gz` | Python standard library | `lib/modules` or `--package-root flatten/lib/modules` |
| `unstripped_modules.tar.gz` | Python standard library | `--package-root unstripped` |
| Linux initramfs or Android ramdisk | `newc` or `crc` CPIO, optionally compressed | `lib/modules` or `--package-root usr/lib/modules` |
| UKI with one `.initrd` and no `.profile` | NeverD header ranges and CPIO | Same as a Linux initramfs |
| Android `boot` v0–4, `init_boot` v4 | Declared generic ramdisk only | `lib/modules` |
| Android `vendor_boot` v3–4 | One ramdisk or explicitly selected fragments | `lib/modules` |
| Raw ext4 image | `debugfs` on PATH | `lib/modules` |
| Raw EROFS image | [`dump.erofs`](https://github.com/erofs/erofs-utils/blob/master/man/dump.erofs.1) with `--ls` and `--cat` on PATH | `lib/modules` |
| Android sparse v1 ext4 or EROFS partition | Same as the corresponding raw partition | `lib/modules` |
| [Android super image](#read-dlkm-partitions-from-an-android-super-image) | Select ext4 or EROFS partitions with `--partition` | `lib/modules` |

The same procedure works with uncompressed tar files. It neither restores
archive permissions nor follows links to module files. The image readers
use read-only queries. For an [Android sparse image](https://android.googlesource.com/platform/system/core/+/main/libsparse/sparse_format.h)
the script expands one partition into a private temporary file, handles raw,
fill and skipped blocks and verifies declared CRC32 values. Skipped blocks
read back as zeros. The limits are 1 GiB stored, 512 MiB expanded and
65,536 chunks for a standalone partition. Additional `--module-dir` roots can provide external
dependencies. The helper rejects duplicate candidates for a required
provider, including names that differ only by hyphens and underscores.
Up to four packages share one 512 MiB staging budget. Each expanded tar
has a 512 MiB limit. Enumeration per package admits at most 65,536 entries, 4,096 filesystem
directories and a 4 MiB listing per directory. The helper leaves the
input files in place and refuses an existing staging directory.

### Select early boot drivers

For a UKI containing both the kernel and the early modules, pass the same
file twice. Use the module location and basename from your image.

```sh
python3 scripts/prepare_linux_modules.py --neverd build/bin/neverd \
  --kernel /images/linux.efi --package /images/linux.efi \
  --package-root usr/lib/modules --stage-dir early-drivers virtio_blk.ko > modules.json
```

The package reader checks the whole file's SHA-256 against the loader's
observation and indexes a private copy of the selected bytes. A UKI package
may be up to 1 GiB. The ramdisk limits below also apply. Profile selection,
external EFI add-ons and additional ramdisks are outside this operation.

Use `--list-bootconfig` to inspect a stored
[Linux bootconfig](https://docs.kernel.org/admin-guide/bootconfig.html)
in a raw initramfs, an Android boot or init_boot ramdisk, or a UKI.
For [vendor_boot v4](https://source.android.com/docs/core/architecture/bootloader/implementing-bootconfig)
the command reads the separate configuration section. Only a UKI needs
the NeverD executable for this query.

```sh
python3 scripts/prepare_linux_modules.py --package /images/vendor_boot.img --list-bootconfig
python3 scripts/prepare_linux_modules.py --package /images/initrd.img --list-bootconfig
```

`bootconfig` is null when absent. Otherwise `offset` and `size` describe
the payload in the input file. `text` excludes the reported `trailing_nuls`.
For non-UTF-8 bytes use `text_hex`. A Linux trailer also supplies `checksum`
and `padding`, the number of alignment bytes after the magic. The reader
checks the length (up to 32 KiB) and byte sum before excluding this footer
from module searches. It accepts up to three NUL alignment bytes. A
vendor section can consist of plain text without a trailer. The query
does not evaluate the configuration language or add bootloader options.
`--list-ramdisks` includes the vendor section's coordinates when present.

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

### List KUnit suites without executing a module

```sh
python3 scripts/list_linux_kunit.py --library build/bin/libneverd.so \
  --kernel /gki/kernel-6.12-gz /gki/kunit-example-test.ko
```

Supply the matching kernel for split BTF. For self-contained BTF the
script can read the module alone, even if you supply `--kernel`. The shared library can be built with CPU emulation
disabled. The script reads the module's [KUnit registration tables](https://github.com/torvalds/linux/blob/v6.18/include/kunit/test.h),
including the separate initialization suites. It uses the BTF layouts of
`kunit_suite` and `kunit_case` and follows i386 REL or x86-64 and arm64
RELA pointers. Keep the module's local symbols and relocations.

The JSON lists the architecture and suites in registration order. Each
suite includes its section, name, object symbol, case array and callbacks.
Each case includes its name, `run_case` and any parameter callbacks.
`imports` lists external callback names when present. A provider still
needs to supply those functions at link time. A module without registration
tables returns an empty `suites` array. An unresolved pointer, ambiguous
symbol or incomplete case array fails the command before it writes JSON.

### Check a real GKI module with KUnit

For a matching kernel, `kunit.ko` and `kunit-example-test.ko`, prepare
the catalogue and run the example parameter generator in guest RAM.
The generator needs module-local symbols. Use an unstripped build that
retains `example_gen_params` and `example_params_array`.

```sh
python3 scripts/prepare_linux_modules.py --neverd build/bin/neverd \
  --kernel /gki/kernel-6.12-gz --module-dir /gki \
  /gki/kunit-example-test.ko > kunit-modules.json
python3 scripts/verify_linux_kunit.py --library build/bin/libneverd.so \
  --modules kunit-modules.json --arch aarch64 --release 6.12
```

Select `x86_64` for a matching x86-64 set. The default backend is Unicorn.
On a compatible host use `--backend kvm`. The `--release` argument selects
the sample's function signature and expected array. The [6.6 sample](https://github.com/torvalds/linux/blob/v6.6/lib/kunit/kunit-example-test.c)
has three values. The [6.12 sample](https://github.com/torvalds/linux/blob/v6.12/lib/kunit/kunit-example-test.c)
has four. The [6.18 generator](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/include/kunit/test.h)
also takes a test context and records the array, length and element width.
The probe checks the returned addresses, values, description buffers,
registration fields and final NULL. It stays at the loaded stage and
does not run the module initializer or a complete KUnit suite.

### Check a registered KUnit parameter array

Use the case name from `list_linux_kunit.py`. For example, the ext4 inode
tests include a table of timestamp boundaries.

```sh
python3 scripts/prepare_linux_modules.py --neverd build/bin/neverd \
  --kernel /gki/kernel-6.12-gz --module-dir /gki --check-symbols \
  /gki/ext4-inode-test.ko > ext4-modules.json
python3 scripts/verify_linux_kunit.py --library build/bin/libneverd.so \
  --modules ext4-modules.json --case inode_test_xtimestamp_decoding
```

In this mode the module determines the architecture and BTF supplies the
generator signature. Add `--suite ext4_inode_test` to disambiguate repeated
case names or `--array test_data` to require a particular data object.
The script stops the guest after linking and invokes only the registered
local generator. It skips module initialization and never calls `run_case`.

The result includes the array symbol, element size, count and each
description with its byte offset. Non-UTF-8 descriptions use
`description_hex`. For a [two-argument generator](https://android.googlesource.com/kernel/common/+/5556e039c32fa02b239611dc8e5ebb958a7f12e1/include/kunit/test.h),
the first two results and the object size determine the stride.
For a [three-argument generator](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/include/kunit/test.h),
the script checks the array descriptor in the guest's `struct kunit`
against the linked object. Both paths check that the results visit each
element in order and terminate with NULL. Only nonempty static arrays
with no parameter setup or teardown are supported. The default limit is
256 parameters. Set `--max-params` to change it.

### Run a fixture-free KUnit case

Use `--run-case` to call the registered local test body in a stopped
Linux guest. Reuse the ext4 catalogue above.

```sh
python3 scripts/verify_linux_kunit.py --library build/bin/libneverd.so \
  --modules ext4-modules.json --run-case inode_test_xtimestamp_decoding \
  --suite ext4_inode_test --array test_data
```

An ordinary case runs once. For a static parameter array the tool first
checks the complete generator sequence, then calls the body once per
element in the same linked guest. BTF supplies the guest word layout,
the resource list fields and the values of `enum kunit_status`. The
[older loop](https://github.com/torvalds/linux/blob/v6.12/lib/kunit/test.c#L582-L623)
starts at index zero. With the [parent context](https://github.com/torvalds/linux/blob/v6.18/lib/kunit/test.c#L661-L701)
and three-argument generator, indices start at one. Each call gets fresh
test buffers, an empty resource list and a null log. Linked module data
can persist between calls.

`results` records the index, status and any status comment for each
return. Non-UTF-8 comments use `comment_hex`. `KUNIT_FAILURE` produces
JSON and exit code 1. `KUNIT_SKIPPED` stays visible in the output. A
guest stop, unknown status, modified parent, nonempty resource list or
unexpected context write fails without a partial report.

By default, use an ordinary suite without setup or teardown callbacks.
The script requires a four-byte `spinlock_t` and the supported
`struct kunit` fields. It skips module initialization and provides no
KUnit scheduler, log stream or assertion recovery. The current test
pointer is unset unless requested. By default it requires an empty resource list on return.
A returned status describes this isolated call. Run the kernel's KUnit
runner for a complete test result.

### Run the per-test KUnit fixture

Add `--with-fixture` to `--run-case` when the suite registers a local
`init` or `exit` for each case. All stages share the same guest addresses
and `struct kunit`, including `priv`. A parameter array gets a fresh
context per element. Following the [kernel's callback order](https://github.com/torvalds/linux/blob/v6.12/lib/kunit/test.c#L354-L393),
a nonzero `init` result marks failure and skips the body. The registered
`exit` and any requested resource cleanup still run. A guest fault stops
the sequence. Suite-wide callbacks, parameter hooks, imported fixtures
and initialization-only suites remain unsupported.

The `fixture` object lists registered callbacks. Each result records
`body_ran` and, when present, the signed 32-bit `init_result`. The
`calls` count includes only test bodies that ran.

For the [resource tests](https://github.com/torvalds/linux/blob/v6.12/lib/kunit/kunit-test.c#L498-L518)
in an x86-64 GKI 6.12 build, save this as `resource-heap.json`. The
test module allocates its own fixture, so both it and `kunit.ko` need
heap bindings. Check the cache offsets and imports against your build.

```json
{
  "size": 65536,
  "fill": 165,
  "linked_imports": {
    "kunit": ["__kmalloc_noprof", "__kmalloc_cache_noprof", "kfree"],
    "linux.target": ["__kmalloc_cache_noprof", "kfree"]
  },
  "kmalloc_caches": [
    {"offset": 8, "size": 96},
    {"offset": 48, "size": 64},
    {"offset": 72, "size": 512}
  ]
}
```

```sh
python3 scripts/prepare_linux_modules.py --neverd build/bin/neverd \
  --kernel /gki/kernel-6.12 --module-dir /gki --check-symbols \
  /gki/kunit-test.ko > resource-modules.json
python3 scripts/verify_linux_kunit.py --library build/bin/libneverd.so \
  --modules resource-modules.json --run-case kunit_resource_test_init_resources \
  --with-fixture --cleanup-resources resource-heap.json
```

### Set the current KUnit test

Some [resource callbacks](https://github.com/torvalds/linux/blob/v6.12/lib/kunit/kunit-test.c#L469-L497)
read `current->kunit_test`. With `--current-test` the script checks the
module and kernel BTF, then uses `inspect` to bind the first buffer to
this task field for each test, fixture and cleanup call. Parameter
generators run separately. Reuse the catalogue and heap above.

```sh
python3 scripts/verify_linux_kunit.py --library build/bin/libneverd.so \
  --modules resource-modules.json --run-case kunit_resource_test_action_ordering \
  --with-fixture --current-test --cleanup-resources resource-heap.json
```

On arm64, `SP_EL0` names the guest task block. On x86, the kernel must
have a matching per-CPU `current_task` or a `pcpu_hot` structure beginning
with that pointer. The script checks that CPU 0 points to `init_task`.
The `current_test` result records the source, task size and field offset.
The field must start empty. The script clears it after a return unless
[guest cleanup](https://github.com/torvalds/linux/blob/v6.12/lib/kunit/test.c#L840-L870)
already did so. A changed task or a different nonzero pointer stops
verification. This option leaves scheduler state, static keys and log
storage unchanged.

### Release KUnit resources in the guest

Use `--cleanup-resources` with `--run-case` for heap-backed KUnit resources.
The file contains just the [heap configuration](#select-heap-imports-for-a-linked-module).
Provide the matching `kunit.ko` under catalogue ID `kunit`. The script checks
its `kunit_cleanup` export and the BTF layouts shared with the test module.

For the arm64 GKI 6.12 IIO formatting test below, save this as `heap.json`.
The helper allocates the output buffer and a cleanup action. Verify the
allocator names and cache slot against your own module before reusing
this input. GKI 6.6 builds can use `__kmalloc` and `kmalloc_trace` in
place of the two `_noprof` functions.

```json
{
  "size": 65536,
  "fill": 165,
  "linked_imports": {"kunit": ["__kmalloc_noprof", "__kmalloc_cache_noprof", "kfree"]},
  "kmalloc_caches": [{"offset": 8, "size": 96}]
}
```

```sh
python3 scripts/prepare_linux_modules.py --neverd build/bin/neverd \
  --kernel /gki/kernel-6.12-gz --module-dir /gki --check-symbols \
  /gki/iio-test-format.ko > iio-modules.json
python3 scripts/verify_linux_kunit.py --library build/bin/libneverd.so \
  --modules iio-modules.json --run-case iio_test_iio_format_value_fixedpoint \
  --suite iio-format --cleanup-resources heap.json
```

The script checks both links of each heap-backed resource, then calls
[`kunit_cleanup`](https://github.com/torvalds/linux/blob/v6.12/lib/kunit/test.c)
with the captured buffers at the same guest addresses. Each result has a
`cleanup` object. In the example, one resource and two live allocations
remain after the body, with two frees and no allocation failures by the
end. Counts cover one test including cleanup. A changed outcome, broken
list or live block after cleanup stops verification. Each parameter
starts with an empty heap.

### Address placement and nested calls

For a flat arm64 Image, analysis keeps the addresses visible in the input.
Execution prefers the linked text base recovered from the image. A zero-based
image without that evidence runs at `0x40000000` to leave the CPU exception
and entry pages free. When the addresses differ, the report includes both
`analysis_base` and `base`. Translate an analysis address with
`base + (address - analysis_base)`. The initial `entry` also accepts an
analysis address when it does not already name executable guest code.
For nested invocations, use the guest address returned by `lookup`.
When the kernel's RELA boundaries are available, the guest applies
`R_AARCH64_RELATIVE` records to the session's copy at the verified link
address. On text-only images the address pair from `__relocate_kernel`
and the relocation of the kallsyms base can establish this placement.
For PC-relative kallsyms without a base pointer, the RELA destinations
and nonzero addends must constrain the base to one aligned candidate.
At least two distinct relocated pointers must agree with recovered code
labels. A zero addend at zero slide must leave a null pointer.
The [arm64 early relocation loop](https://github.com/torvalds/linux/blob/v6.12/arch/arm64/kernel/pi/relocate.c)
uses in-place RELR addends, which require no change at zero slide.
For the legacy literal loop, the `kimage_vaddr` field must match the
[link origin before the text offset](https://github.com/torvalds/linux/blob/v4.9/arch/arm64/kernel/head.S).
A 64-bit CRC slot must agree with an independently checked export version.
Packed fields require all eight bytes in a single file-backed data object
and a single writable mapping. A legacy raw Image ending before its page
directories can use zero-filled data pages through the verified
[boot allocation](https://github.com/torvalds/linux/blob/v4.9/Documentation/arm64/booting.txt).
These pages count towards the RAM limit and contain no executable code.

`relocations` counts explicit relative records. Overlaps, conflicting
initial bytes and out-of-bounds fields reject the mapping. Literal slots
are excluded from callable entries. Other boot-time changes, such as
device setup and task initialization, remain outside the model.

Some x86-64 kernels give `.data..percpu` its own zero-based load segment.
When the other load segments establish a common virtual-to-physical
displacement, NeverD copies the template into its linked load range and
sets GS to that guest address. The range must fit in unused pages inside
the kernel mapping. The loader keeps section offsets for relocations and
the execution session returns guest addresses for data lookups. For
example, a GS access at offset 64 reads the same bytes as a guest read at
`per_cpu_base + 64`. The report includes `per_cpu_base` and `per_cpu_size`
for this layout. Each session gets a fresh copy of the initial bytes.
There is no scheduler, CPU migration or initialization of a running task.

For standalone i386, x86-64 and arm64 modules without `kernel_id`, specify
`"per_cpu":{"size":4096,"bytes_hex":"000000000000000029"}` to allocate a
private block. Its base is [FS on i386 and GS on x86-64](https://github.com/torvalds/linux/blob/v6.12/arch/x86/include/asm/percpu.h#L4-L9),
or `TPIDR_EL1` on arm64. The byte at
offset 8 starts at 41. The size must be a multiple of 4 KiB up to 1 MiB.
The optional prefix starts at offset zero. The remainder starts at zero.
Nested calls share writes. The report gives `per_cpu_base`, `per_cpu_size`
and `per_cpu_source` set to `declared`. Use `import_data` slices for
named variables. A linked kernel keeps its own template.

Large zero fills in [arm64 `memset`](https://github.com/torvalds/linux/blob/v6.12/arch/arm64/lib/memset.S#L126-L196)
can select `DC ZVA`. The checked supervisor exposes 64-byte blocks in
`DCZID_EL0`. A zero operation clears the aligned block containing the
operand in writable guest RAM. A permission fault reports the original
address. Cancelling a write observer leaves the entire block untouched.
Checked user mode reports zero by address as prohibited.

On arm64, functions with per-task stack guards may read
[the current task through `SP_EL0`](https://github.com/torvalds/linux/blob/v6.12/arch/arm64/include/asm/current.h).
To supply a guest data block and a [shadow call stack](https://github.com/torvalds/linux/blob/v6.12/include/linux/scs.h),
add the following fields to `environment` as needed.

```json
{
  "current_task": {"size": 16384, "bytes_hex": "000000000000000029"},
  "shadow_call_stack": true
}
```

`current_task` provides writable, non-executable storage in whole 4 KiB
pages up to 64 KiB. An optional hex prefix initializes the first bytes and
the rest start at zero. In this example the 64-bit word at offset 8 starts
at 41. Choose data for the exact kernel layout being analyzed. NeverD
supplies no implicit task fields. `MRS Xt, SP_EL0` reads the reported
`current_task_base` only when the block exists. The report includes
`current_task_size`. Nested calls see the same bytes and retain their
writes. Writes to the system register remain unsupported.

To prepare a task from an arm64 kernel with BTF, run

```bash
python3 scripts/prepare_linux_kernel.py --kernel Image --image-only \
  --current-task --module-id core > kernel-execution.json
```

Use `--image-only` when `core` is the kernel. For an independent module,
replace `--image-only` with the module path and use its catalogue ID.
The script rounds `sizeof(struct task_struct)` up to a 4 KiB boundary and
sets the observed `thread_info.preempt_count` union to
[`PREEMPT_ENABLED`](https://github.com/torvalds/linux/blob/v6.12/arch/arm64/include/asm/preempt.h).
An all-zero block can request rescheduling when a spinlock is released.
An existing prefix in `--options` must agree where the fields overlap.
Supply any other task state explicitly. Missing BTF and incompatible
layouts stop preparation.

On arm64 without `per_cpu`, the top-level `environment.per_cpu_offset`
initializes the guest `TPIDR_EL1`. The two settings are exclusive. The default
is zero, which selects a linked per-CPU symbol at its own address. A value
such as `"0xfffffffffffffff8"` adds a displacement of −8. The field
does not allocate memory. The guest may read and write the register.
Nested calls restore the caller's register. The report shows the initial
value in `initial_per_cpu_offset`. Code using `TPIDR_EL2` is outside this
EL1 model. See the [Linux per-CPU accessor](https://github.com/torvalds/linux/blob/v6.12/arch/arm64/include/asm/percpu.h).

`shadow_call_stack` independently gives X18 a private 4 KiB stack for
the main call and another for nested invocations. Each stack has unmapped
guard pages. Returning with an unbalanced X18 fails the call. Inspect
`shadow_stack_base`, `invocation_shadow_stack_base` and `shadow_stack_size`
in the report. Leave this option off for code that treats X18 as scratch.

On x86-64, kernel calls use the six System V integer argument registers,
8-byte stack alignment and no red zone, following the [Linux x86 build
flags](https://github.com/torvalds/linux/blob/v6.12/arch/x86/Makefile#L152-L178).
A seventh scalar argument follows the return address. A nested caller
may still supply the stricter user-space alignment. On arm64 the stack
remains 16-byte aligned.

For a nested call, add `"pause_stages":["loaded"]` to `run`. Issue `run`
to reach the pause and `lookup` to resolve a function in a published
instance. Issue `invoke` with the resolved absolute address and the matching
`linux_kernel_i386`, `linux_kernel_i386_cdecl`, `sysv_amd64` or `aapcs64` ABI.
The [invocation format](runtime-modules.md)
accepts caller-owned buffers, scalar arguments and tighter limits. Passing
`instance_id` inside the invocation makes its entry an RVA. Use `resume`
and `run` to continue the original workload. Calls are admitted only at
`loaded` or `returned`. The optional final stage is `cleaned`.

## Standalone module helpers

An unresolved direct branch has an individually named call gate. Reaching
an unknown gate fails with the import name. Symbols bound to a kernel or
dependency use the actual guest code and data. Other references need a
provider such as the cache table, the jiffies sample or an explicit
[declaration of pointer identity](#declare-imported-addresses). Host kernel
functions never service a call.

| Guest call | Model |
|---|---|
| `__fentry__`, `__x86_return_thunk` | x86-64 tracing entry and return preserving the register result |
| `__x86_indirect_thunk_<reg>` | x86-64 register jump on the checked CPU for a call or tail transfer, excluding RSP |
| `ktime_get` and selected `ktime_get_*` variants | Independent fixed samples, including LP64 `timespec64` writes |
| `ns_to_timespec64` | Signed conversion with a normalized, nonnegative subsecond part |
| `mktime64`, `time64_to_tm` | Calendar conversion with signed 64-bit Unix seconds and a signed UTC offset for the output |
| `rtc_time64_to_tm`, `rtc_tm_to_time64`, `rtc_valid_tm`, `rtc_month_days`, `rtc_year_days` | Linux RTC calendar fields, date validation and day counts |
| `__netdev_alloc_skb` | [Receive buffer headroom](#reserve-network-receive-headroom) and a device pointer |
| `__dev_kfree_skb_any`, `dev_kfree_skb_any_reason`, `__dev_kfree_skb_irq`, `dev_kfree_skb_irq_reason` | [Device packet release](#release-a-network-packet-with-irqs-masked) with a private completion queue |
| `__alloc_skb`, `consume_skb`, `kfree_skb`, `kfree_skb_reason`, `sk_skb_reason_drop` | [Exclusive linear packets](#allocate-a-linear-packet-buffer) with `heap` and `skb_allocator` |
| `skb_put`, `skb_push`, `skb_pull`, `skb_trim`, `skb_copy_bits` | [Packet buffer cursors and reads](#adjust-a-packet-buffer) with an explicit guest `sk_buff_layout` |
| `nla_memcpy`, `nla_strscpy`, `nla_strlcpy` | [Copy a Netlink attribute](#read-a-netlink-attribute) from a guest `nlattr` |
| `nla_put`, `nla_put_64bit`, `nla_put_nohdr`, `nla_reserve`, `nla_reserve_64bit`, `nla_reserve_nohdr` | [Netlink attributes](#append-netlink-attributes) with `sk_buff_layout` |
| `skb_queue_head`, `skb_queue_tail`, `skb_dequeue`, `skb_dequeue_tail`, `skb_unlink`, `skb_queue_purge`, `skb_queue_purge_reason` | [Packet queues](#queue-packet-buffers) with an explicit four-byte qspinlock |
| `init_wait_entry`, `prepare_to_wait_event`, `finish_wait`, recorded `schedule` | [One task waiting for a condition](#check-one-task-waiting-for-a-condition) with an observed state field |
| `__rcu_read_lock`, `__rcu_read_unlock` | [Preemptible RCU nesting](#track-preemptible-rcu-read-locks) in one guest task |
| `__init_waitqueue_head`, `__init_swait_queue_head`, `add_wait_queue` variants, `remove_wait_queue`, `__wake_up`, `__wake_up_sync` and `__wake_up_sync_key` | [Wait queue membership and empty wakes](#manage-a-wait-queue) with one caller |
| `complete`, `complete_all`, `completion_done`, `try_wait_for_completion` and `wait_for_completion` variants | [Completion counters and immediate waits](#signal-and-consume-a-completion) |
| `__list_add_valid`, `__list_del_entry_valid` and their `_or_report` variants | [Adjacent links](#validate-the-links-of-a-kernel-list) in guest lists |
| `__mutex_init` and `mutex_init_generic` | [Initialize a module mutex](#initialize-a-module-mutex) with an explicit guest layout |
| `_raw_read_lock`, `_raw_write_lock`, trylock and unlock helpers | [Queued reader-writer locks](#use-a-queued-reader-writer-lock) with `rwlock_layout`, including IRQ variants |
| `_raw_spin_lock`, `_raw_spin_trylock`, `_raw_spin_unlock` and IRQ variants | [Single-caller qspinlocks](#use-a-module-spinlock) with an explicit layout and guest interrupt masks |
| `mutex_lock`, `mutex_unlock`, `mutex_trylock`, `mutex_is_locked`, `mutex_lock_interruptible` and `mutex_lock_killable` | Explicit single-caller owner for initialized non-RT mutexes |
| Driver registration and removal across 17 bus APIs | [Explicit bus API results](#replay-driver-registration) matched against module object addresses |
| Regulator lookup, voltage, current, load and enable counts | [Replay a regulator consumer](#replay-a-regulator-consumer) |
| `regulator_bulk_*` and `devm_regulator_bulk_get*` | [Replay bulk regulator calls](#replay-bulk-regulator-calls) |
| `__pm_runtime_*` and `pm_runtime_*` | [Replay runtime PM calls](#replay-runtime-pm-calls) |
| `reset_control_*`, `__reset_control_get` and `__devm_reset_control_get` | [Replay reset control calls](#replay-reset-control-calls) |
| `clk_get*`, `devm_clk_get*`, preparation, enablement, rates and release | [Replay clock consumer calls](#replay-clock-consumer-calls) |
| `gpiochip_get_data`, `gpiod_get*`, `devm_gpiod_get*`, direction, value, IRQ lookup and release | [GPIO chip data and consumer descriptors](#replay-a-gpio-consumer) |
| `regmap_read`, `regmap_write`, `regmap_update_bits_base`, `regmap_bulk_*` and `regmap_raw_*` | Ordered driver register observations |
| `pci_iomap`, `pci_iomap_range`, `pci_iomap_wc`, `pci_iomap_wc_range`, `pci_iounmap` | [Map a PCI memory BAR](#map-a-pci-memory-bar) |
| `pci_read_config_*`, `pci_write_config_*` and `pci_bus_*` counterparts | [Replay PCI configuration accesses](#replay-pci-configuration-accesses) |
| `usb_control_msg`, `usb_control_msg_send` and `usb_control_msg_recv` | Ordered synchronous control transfers, including short replies |
| `i2c_transfer`, `__i2c_transfer` and `i2c_transfer_buffer_flags` | [Combined I²C messages, partial completions and single-buffer transfers](#replay-i2c-message-transfers) |
| `i2c_smbus_read_*` and `i2c_smbus_write_*` | Observed byte, byte-data, word-data, SMBus block and I²C block transfers |
| Tick conversions | Explicit `tick_hz` for milliseconds, microseconds, nanoseconds and `clock_t` |
| `sscanf` | [Scan driver input using the kernel grammar and guest variadic ABI](#scan-formatted-driver-input) |
| `simple_read_from_buffer`, `simple_write_to_buffer`, `memory_read_from_buffer` and user copies | [File offsets, short transfers and residual counts](#copy-between-module-and-user-buffers) |
| `memcpy`, `memmove`, `memset`, `__memcpy`, `__memmove`, `__memset` | Guest RAM copy, move and fill, with overlap allowed for moves |
| `memcmp`, `bcmp`, `memchr`, `memchr_inv`, `memscan` | Bounded comparison and [byte searches](#parse-driver-strings) |
| `strlen`, `strnlen`, `strcmp`, `strncmp`, `strcasecmp`, `strncasecmp` | Lengths and comparisons using the kernel byte table |
| `strchr`, `strchrnul`, `strrchr`, `strnchr`, `strstr`, `strnstr` | [Guest character and substring addresses](#parse-driver-strings) |
| `strpbrk`, `strspn`, `strcspn`, `strsep`, `skip_spaces`, `strim` | Character sets, tokenization and whitespace |
| `strcpy`, `strncpy`, `strlcpy`, `strlcat`, `strscpy`, `sized_strscpy` | Copy, fixed-width padding and truncation reporting |
| `kstrtoull`, `kstrtoll`, `_kstrtoul`, `_kstrtol`, `kstrtouint`, `kstrtoint`, `kstrtou16`, `kstrtos16`, `kstrtou8`, `kstrtos8` | Integer conversion with signed and unsigned range checks |
| `kstrtobool` | One- or two-byte prefix, with optional GKI selection |
| `match_token`, `match_strlcpy`, `match_strdup`, `match_int`, `match_octal`, `match_hex`, `match_uint`, `match_u64` | [Parse mount options and substring values](#parse-mount-options) |
| `kstrto*_from_user`, `simple_strtol`, `simple_strtoul`, `simple_strtoll`, `simple_strtoull`, `memparse` | [Read user parameters and kernel numeric prefixes](#read-numeric-driver-parameters) |
| `down_read`, `down_write`, `up_read`, `up_write`, `downgrade_write` | [Exercise a reader-writer semaphore](#exercise-a-reader-writer-semaphore) |
| `__kmalloc`, `__kmalloc_noprof`, `kfree`, `kfree_sensitive`, `kmemdup`, `kmemdup_noprof`, `kmemdup_nul`, `kstrdup`, `kstrndup` | Optional private allocation arena |
| `vmalloc`, `vzalloc`, `vcalloc`, `is_vmalloc_addr`, `vfree` and variants | [Virtual kernel pages](#allocate-virtual-kernel-pages) |
| `kvmemdup` | [Copy to a regular or virtual allocation](#duplicate-a-kernel-buffer) |
| `ksize`, `krealloc`, `krealloc_noprof`, `krealloc_node_align_noprof` | [Resize ordinary allocations](#resize-ordinary-kernel-allocations) |
| `bitmap_alloc`, `bitmap_zalloc`, `bitmap_alloc_node`, `bitmap_zalloc_node`, `bitmap_free` | [Whole guest words in the private heap](#allocate-kernel-bitmaps) |
| `__kmalloc_node`, `kvmalloc_node`, `kvmalloc_node_noprof`, `__kmalloc_node_noprof`, `__kvmalloc_node_noprof`, `kvfree`, `kvfree_sensitive` | [Private heap with an explicit node ABI](#select-a-node-allocation-abi) |
| `bitmap_parse` | [Hexadecimal groups, partial writes and bit limits](#parse-a-hexadecimal-bitmap) |
| `devm_kmalloc`, `devm_kmemdup`, `devm_kstrdup`, `devm_kasprintf`, `devm_kfree` | Arena storage owned by one guest device |
| `kmem_cache_alloc_trace`, `kmalloc_trace`, `__kmalloc_cache_noprof`, `kmem_cache_alloc` | Allocation from an explicitly declared kernel cache slot |
| `printk`, `_printk`, `sprintf`, `snprintf`, `scnprintf`, `kasprintf` | LP64 integer, byte string and character conversions, %% and bounded widths and precision |
| `dev_err_probe`, `dev_warn_probe` | [Probe errors and deferrals](#check-probe-errors-and-deferrals) with the original errno |
| `dev_printk_emit` | Numeric priority, guest device address and returned message length |
| `_dev_printk`, `_dev_emerg` through `_dev_info` | Driver message body, guest device address and priority |
| `netdev_printk`, `netdev_emerg` through `netdev_info`, `__dynamic_netdev_dbg` | [Network device log](#inspect-network-device-logs) with the original interface pointer |
| `device_property_*`, `fwnode_property_*`, `of_property_*`, `of_get_property` | [Device tree](#read-device-tree-cells) presence, integers, strings and raw bytes |
| `request_firmware_nowait` | [Deliver a firmware callback](#deliver-a-firmware-callback) |
| `request_firmware_into_buf`, `request_partial_firmware_into_buf` | [Load firmware into a driver buffer](#load-firmware-into-a-driver-buffer) |
| `request_firmware`, `request_firmware_direct`, `firmware_request_nowarn`, `firmware_request_platform`, `release_firmware` | [Synchronous firmware requests](#replay-firmware-requests) and descriptor lifetime |
| `schedule_timeout`, `schedule_timeout_interruptible`, `schedule_timeout_uninterruptible`, `schedule_timeout_killable`, `schedule_timeout_idle` | [Observed waits](#replay-driver-delays) returning the remaining ticks |
| `msleep`, `msleep_interruptible`, `usleep_range`, `usleep_range_state`, `__udelay`, `__ndelay`, `__const_udelay` | [Observed waits](#replay-driver-delays) with explicit clock and counter changes |
| `sysfs_emit`, `sysfs_emit_at`, `sysfs_streq` | Page-bounded driver attributes and trailing newline comparisons |

A standalone x86-64 [indirect thunk](https://github.com/torvalds/linux/blob/v6.12/arch/x86/lib/retpoline.S)
executes a register jump in the guest. It retains the incoming return
address and flags. It models the architectural transfer only. With a linked
provider, execution uses the actual exported function.

Integer conversions support base 0 and 2 through 16. Base 0 selects
hexadecimal for `0x`, octal for other leading zeroes and decimal otherwise.
One final newline before the NUL is accepted. Syntax errors return
`-EINVAL`, overflows return `-ERANGE` and both leave the output untouched.
The helper writes exactly the destination width on success.

All modeled branches accept case-insensitive `y`, `n`, `1`, `0`, `on` and
`of` prefixes. For a version-dependent prefix, select a
[GKI branch](android-gki-kernels.md#module-parameters) explicitly in the
module environment, for example `"gki":"android16-6.12"`. The selector
applies only to modeled imports. A bound kernel function always executes
its own code.

For a locally modified kernel, the observed prefixes may differ from
the release. Choose `"kstrtobool":"basic"` for the common set,
`"kstrtobool":"true-false"` to include `t/f`, or
`"kstrtobool":"enable-disable"` to include both `t/f` and `e/d`.
Use only one of `gki` and `kstrtobool`. The report records the selection.

Enable allocations with `"heap":{"size":65536,"fill":165}` in `environment`.
The size must be a power of two from 4 KiB to 64 MiB. Every ordinary
allocation uses the supplied fill byte. `__GFP_ZERO` requests zeroes.
The allocator splits and coalesces aligned power-of-two blocks of at least
16 bytes. Zero-size requests return the kernel sentinel 16. Exhaustion
returns null. The model rejects zone-specific and no-fail requests,
unowned frees and double frees. Freed pages stay in guest RAM. This model
has no slab internals, DMA allocation or use-after-free detector.

### Save and restore interrupt masks

Bind `I386-irq-O2.ko`, `X64-irq-O2.ko` or `AArch64-irq-O2.ko` from
`NeverDLinuxKernelFixtures` as `demo`. The guest saves its mask, disables
and enables interrupts, then restores the initial value. The fixture
checks every intermediate value and returns `0x2A` on success.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_irq_masks"
  },
  "run": {
    "limits": {"instructions": 10000}
  }
}
```

On i386 and x86-64, checked `CLI` and `STI` operate on the
[guest IF bit](https://github.com/torvalds/linux/blob/v6.12/arch/x86/include/asm/irqflags.h#L53-L70).
Use the unprefixed instructions.
Checked arm64 EL1 implements the [Linux DAIF sequence](https://github.com/torvalds/linux/blob/v6.12/arch/arm64/include/asm/irqflags.h)
using `MRS`, `MSR`, `DAIFSet` and `DAIFClr`. The four DAIF masks start
set. The [checked CPU](cpu-execution.md) keeps these masks in each
guest context. It does not deliver asynchronous interrupts or model an
interrupt controller. User profiles reject these privileged forms.

### Parse mount options

Load `I386-tokens-O2.ko`, `X64-tokens-O2.ko` or `AArch64-tokens-O2.ko`
as `demo`. The module splits `file:0x2a:077`, copies a truncated name,
duplicates the full name, tests numeric limits and falls back to the
default token on a partial match.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_tokens",
    "arguments": [1],
    "heap": {"size": 8192, "fill": 165},
    "match_number": "stack"
  }
}
```

Expect `return_value` to be `0x2A`, `kernel_calls.match_token` to be
`0x3` and `heap.live` to be `0x0`. The argument is the fixture's expected
storage policy. To exercise the older policy change it to `0` and
`match_number` to `"heap"`. For the allocation failure case, keep that
heap configuration, set `symbol` to `guest_token_no_memory` and omit
`arguments`. The module holds the entire heap during `match_int` and
checks that `-ENOMEM` preserves its output.

The guest [token table](https://github.com/torvalds/linux/blob/v6.12/include/linux/parser.h)
contains pairs of an `int` and a naturally aligned pointer. A null
pattern selects the default token. The model accepts up to 4,096 table
entries and 4,096 pattern bytes per entry. It handles literals, `%%`,
`%s` with an optional decimal width, `%d`, `%u`, `%o` and `%x`.
The three `substring_t` slots hold guest pointers to the first byte and
one past the last byte. A rejected pattern may have already filled part
of a slot. Later candidates overwrite just the fields they reach.

For the numeric helpers choose `match_number` or `gki`. The GKI 5.10,
5.15 and 6.1 profiles use [a temporary allocation](https://github.com/torvalds/linux/blob/v5.15/lib/parser.c).
The 6.6, 6.12 and 6.18 profiles use [a 24-byte buffer](https://github.com/torvalds/linux/blob/v6.12/lib/parser.c)
and reject substrings of 24 bytes or more with `-ERANGE`. Verify this
choice for a vendor kernel. `match_int`, `match_octal` and `match_hex`
consume a signed prefix at the guest `long` width and then check the
`int` range. `match_uint` requires decimal input and `match_u64` uses
base 0. Both use the checked integer rules. `match_strdup` always needs
a guest heap.

### Read numeric driver parameters

Use `I386-numbers-O2.ko`, `X64-numbers-O2.ko` or `AArch64-numbers-O2.ko` as
`demo`. The module parses hexadecimal, signed and boolean values. It also
attempts a read that crosses the end of the declared user range.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_user_numbers",
    "arguments": ["0x68000000", 4096],
    "user_buffer": {"size": 4096, "bytes_hex": "307831660a006f6e002d3132380a00456e"},
    "kstrtobool": "enable-disable"
  }
}
```

Expect `return_value` to be `0x2A`. The two calls to `kstrtobool_from_user`
are included in the `user_buffer` totals of `0x18` bytes copied, one byte
zero-filled and one fault. The [user conversion helpers](https://github.com/torvalds/linux/blob/v6.18/lib/kstrtox.c)
copy at most three bytes for a boolean or the destination bit width plus
two bytes for an integer. A short copy returns `-EFAULT` before parsing,
even if it includes a NUL. An invalid number or overflow leaves the
destination untouched. Use `kstrtoul_from_user` and `kstrtol_from_user`
without a leading underscore. A guest `long` occupies four bytes on i386
and eight on x86-64 and arm64. On i386 use `kstrtobool` to select extended
boolean prefixes.

For kernel strings, change `symbol` to `guest_prefix` and omit `arguments`,
`user_buffer` and `kstrtobool`. Expect `0x2A` and three `memparse` calls.
The `simple_strto*` functions consume a prefix and optionally write the
first unconsumed guest address. [`memparse`](https://github.com/torvalds/linux/blob/v6.18/lib/cmdline.c)
uses base 0 and consumes one optional case-insensitive `K`, `M`, `G`, `T`,
`P` or `E`. Each step scales by another factor of 1024. Arithmetic wraps
at 64 bits and the guest ABI determines the return width. Use these rules
when checking a zram size followed by a unit or newline.

### Scan formatted driver input

Load `I386-scan-O2.ko`, `X64-scan-O2.ko` or `AArch64-scan-O2.ko` as
`demo`. After `run`, `return_value` is `0x2A` and `kernel_calls.sscanf`
is `0x4`. The first call crosses the register and stack boundary on
both 64-bit ABIs. On i386 even the two fixed arguments are on the stack.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_scan"
  }
}
```

[Kernel `sscanf`](https://github.com/torvalds/linux/blob/v6.18/lib/vsprintf.c#L3250-L3527)
reads NUL-terminated strings from guest RAM. Formats may contain up to
4096 bytes and there are up to 62 output pointers. It handles decimal,
octal, hex and auto-base integers, `hh`, `h`, `l`, `ll`, `L` and `z`,
byte and string fields, literal percent signs, suppression and `%n`.
Use a width for bracket fields. A hyphen is literal, so `%3[a-z]`
accepts only `a`, `-` and `z`. A signed field can start with `-` but a
leading `+` does not match. `%n` stores an `int` byte count and does
not add to the return value.

An input mismatch preserves fields already parsed. For example,
`guest_scan_bad` with `arguments` of `[2]` returns 1 and leaves 31 in
`scan_first`. A destination that cannot be written or overlaps another
destination stops execution before the helper publishes any assignments.

### Parse driver strings

Standalone modules use [Linux byte string rules](https://github.com/torvalds/linux/blob/v6.12/lib/string.c)
and the fixed [kernel byte table](https://github.com/torvalds/linux/blob/v6.12/lib/ctype.c).
Addresses refer to guest RAM. A match at the end of a mapping does
not require reading the next page. A search that still needs bytes
from an inaccessible page stops the invocation.

- [`bcmp`](https://github.com/torvalds/linux/blob/v6.12/lib/string.c#L646-L660)
  compares exactly the requested range until a mismatch. A zero byte is
  ordinary data. Only a zero result means equal. Use `memcmp` when the
  sign matters. Both count two bytes per pair, including the first mismatch.
- `memchr_inv` finds the first differing byte. An unsuccessful `memscan`
  returns the address just past the range. `strchrnul` returns the
  terminator address if the character is absent. For `strrchr(s, 0)`,
  [arm64](https://github.com/torvalds/linux/blob/v6.12/arch/arm64/lib/strrchr.S)
  returns null and x86-64 returns the terminator address.
- For `memscan`, [GKI 5.10](android-gki-kernels.md#module-parameters)
  compares the byte to the whole 32-bit `int`. The 5.15 and newer GKI
  profiles compare its low byte. If the two results would differ, select
  `environment.gki` explicitly. An empty range still returns its start.
- `strnstr` searches the specified byte range, including bytes after
  an embedded NUL. `strstr` stops at the first NUL.
- `strsep` takes the address of a guest pointer. It writes a NUL at the
  delimiter and updates the pointer, preserving empty fields. After the
  last field the pointer is null. [`strim`](https://github.com/torvalds/linux/blob/v6.12/lib/string_helpers.c)
  trims the end in place and returns the start of the trimmed text.
- The [bitmap weight helpers](https://github.com/torvalds/linux/blob/v6.12/lib/bitmap.c#L305-L335)
  count set bits in one bitmap (`__bitmap_weight`), an intersection
  (`__bitmap_weight_and`) or a difference (`__bitmap_weight_andnot`).
  The 32-bit bit count can be zero, which skips all reads. Each input must
  cover whole guest words (4 bytes on i386 and 8 on x86-64 and arm64).
  High padding bits in the final word do not contribute to the result.
- [Bitmap operations](https://github.com/torvalds/linux/blob/v6.12/lib/bitmap.c#L215-L275)
  take an unsigned 32-bit bit count. `__bitmap_and` and `__bitmap_andnot`
  clear padding in the final guest word and return whether any bit remains.
  `__bitmap_or`, `__bitmap_xor`, `__bitmap_complement` and `__bitmap_replace`
  write complete words including padding. In `__bitmap_replace` a set
  bit in the mask selects the new value. The destination can equal any
  input. Partial overlap with a different input address is unsupported.
  The service checks the ranges and byte budget before writing.
- [Bitmap comparisons](https://github.com/torvalds/linux/blob/v6.12/lib/bitmap.c#L33-L65)
  (`__bitmap_equal` and `__bitmap_or_equal`), `__bitmap_subset` and
  `__bitmap_intersects` ignore padding. They read each input through
  the first decisive word. Empty bitmaps compare equal, form a subset
  and have no intersection. A zero bit count skips all memory accesses.
- [Bitmap searches](https://github.com/torvalds/linux/blob/v6.12/lib/find_bit.c#L93-L200)
  use guest `unsigned long` bit counts. First and next searches return the
  bit count on a miss. A next search includes its starting bit and skips
  reads when the start reaches or exceeds the limit. The service charges
  complete guest words from each input through the match or last bit.
  A match before an unmapped page does not require that page.
  [Select the search ABI](#select-the-bitmap-search-abi) for `_find_next_bit`
  and version-dependent nth misses.
- [`__bitmap_set` and `__bitmap_clear`](https://github.com/torvalds/linux/blob/v6.12/lib/bitmap.c#L340-L399)
  accept a 32-bit unsigned start and a signed length. They preserve bits
  outside the interval and skip memory on a zero length. A negative length,
  a bit index above `UINT32_MAX`, address overflow, an unreadable or
  unwritable word, or an insufficient byte budget stops the call before
  editing the range. Both the read and the write count toward the budget.
- [`strlcpy`](https://github.com/torvalds/linux/blob/v6.1/lib/string.c#L127-L137)
  reads the whole source even with zero capacity, returning its length.
  [`strlcat`](https://github.com/torvalds/linux/blob/v6.1/lib/string.c#L302-L318)
  adds the original destination length. A destination without a NUL within
  its capacity stops the append. A positive capacity reserves the last
  available byte for the terminator. Neither operation pads the remaining
  space. Overlapping copies stop before writing.
- `strncpy` pads a short source with zeros and writes no terminator
  when the count is reached first. [`kstrndup` and `kmemdup_nul`](https://github.com/torvalds/linux/blob/v6.12/mm/util.c)
  allocate from the guest heap and append a NUL. The former copies a
  bounded string and the latter copies the exact byte count.

### Driver attributes

The [sysfs formatting helpers](https://github.com/torvalds/linux/blob/v6.12/fs/sysfs/file.c)
require the original page-aligned buffer. The offset in `sysfs_emit_at`
is a signed 32-bit byte count. Null or misaligned buffers and out-of-page
offsets return zero without reading the format. A valid call writes a
terminated string within the remaining page and returns the number of
bytes copied before the NUL. The 4,096-byte format budget still applies.
`sysfs_streq` allows one extra final newline on either side. These helpers
serve individual calls and do not register a host or guest sysfs tree.

### Write a seq_file record

A driver can append to an existing `struct seq_file`. Bind
`I386-seq-O2.ko`, `X64-seq-O2.ko` or `AArch64-seq-O2.ko` as `demo`. This probe returns
zero after checking the data, overflow marker and both string entry points.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_seq"
  }
}
```

The [first four fields](https://github.com/torvalds/linux/blob/v6.1/include/linux/seq_file.h#L17-L24)
are `buf`, `size`, `from` and `count`. Each is one little-endian guest word.
The count begins at byte 12 on i386 and byte 24 on x86-64 and arm64.
On i386 the fixed-argument writers take `regparm(3)` arguments, while
`seq_printf` reads all arguments from the stack, including the two words
of each `long long`.

A caller supplies the structure and buffer in guest RAM. The
[Linux writer helpers](https://github.com/torvalds/linux/blob/v6.1/fs/seq_file.c)
append at `buf + count` and leave `from` alone. The caller can detect
overflow by comparing `count` to `size`. To pass a buffer in a nested
invocation, put a [pointer at offset zero](#initialize-pointers-in-guest-structures)
of the structure. Provide enough storage for all fields that the callback
reads, including `private` when applicable.

| Helper | When the record does not fit |
|---|---|
| `seq_write` | Copies no bytes, marks overflow and returns −1. A successful binary write returns zero. |
| `seq_puts`, `__seq_puts` | Copies no bytes and marks overflow. Success copies the string without a terminator. |
| `seq_putc` | Can fill the last byte. A full buffer ignores the character. |
| `seq_printf` | Leaves a NUL-terminated prefix if space remains, marks overflow and skips the format entirely when already full. |

The last three rows return void. Only `seq_putc` can write a record
that exactly fills the remaining space. The formatted path uses the
same bounded grammar as `snprintf`. These helpers do not open files,
iterate callbacks or allocate replacement buffers.

### Device resources and diagnostics

Bind `I386-device-O2.ko`, `X64-device-O2.ko` or `AArch64-device-O2.ko`
as `demo`. This example copies a sensor value and formats a label. Four
of its five successful allocations belong to device `0x1230`. The driver
frees all five and returns zero. Inspect `printk` for four messages at
levels 6, 3, 4 and 0. The last message has a null device.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "cpu": {"backend": "unicorn"},
    "module_id": "demo",
    "symbol": "guest_device",
    "arguments": ["0x1230"],
    "heap": {"size": 4096, "fill": 165}
  }
}
```

On i386 the fourth fixed argument to `devm_kmemdup` is a stack word.
The variadic formatting and logging helpers read every argument from
the stack. Device and dynamic debug addresses use the guest pointer width.

For [device-managed allocation](https://github.com/torvalds/linux/blob/v6.12/drivers/base/devres.c),
the first argument identifies the device. Supply a non-null guest value
outside the error-pointer range. The arena tracks its ownership across
calls. A managed buffer requires `devm_kfree` with that device. A mismatched
owner or allocator stops execution before release. Ordinary `kasprintf`
allocations use `kfree`. The heap report adds `managed_allocations` and
`managed_live` when managed allocations succeed. Guest device detach and
devres callbacks are outside this model. Live buffers last until explicit
release or session teardown.

The [Bluetooth log helpers](https://github.com/torvalds/linux/blob/v6.1/net/bluetooth/lib.c#L201-L245)
`bt_info`, `bt_warn` and `bt_err` prepend `Bluetooth: ` and record
levels 6, 4 and 3 respectively.

[Device logs](https://github.com/torvalds/linux/blob/v6.12/drivers/base/core.c)
add `device` to each `printk` row. The helper supplies the level, or
`_dev_printk` takes a kernel priority prefix as its first argument.
The message retains bytes supplied by the driver, including embedded
priority-like prefixes. No host device, driver name or bus is consulted.

[`dev_printk_emit`](https://github.com/torvalds/linux/blob/v6.12/drivers/base/core.c#L4654-L4667)
takes a priority from 0 to 7, a nonzero guest device pointer and a
variadic format. It returns the number of bytes in the recorded body.
[The kernel log path](https://github.com/torvalds/linux/blob/v6.12/kernel/printk/printk.c#L2131-L2193)
removes leading kernel control prefixes and one final LF. The explicit
level wins even when it is zero. The record keeps the continuation flag
and sets `newline` even when the format supplies no LF. Each call records
one message. No console output or merging with earlier records occurs.
Try `guest_emit` in `device-O2.ko` with arguments `["0x1230",0]`. A return
value of 42 checks the three lengths 32, 0 and 5.

The [dynamic debug helpers](https://github.com/torvalds/linux/blob/v6.1/lib/dynamic_debug.c)
`__dynamic_pr_debug` and `__dynamic_dev_dbg` record a level 7 body and
the caller's nonzero `debug_descriptor` address. The device form also
reports `device`, including a null device. The caller must already
have taken the logging branch. NeverD does not change static keys,
read descriptor flags or synthesize source, driver or task prefixes.

### Check rate-limited logging

Bind `time-O2.ko` as `demo` on i386, x86-64 or arm64. The fixture calls
`___ratelimit` twice across a tick wrap. It returns 42 and records
`rate_sample: 1 callbacks suppressed` at level 4 in `printk`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "symbol": "guest_rate_printed",
    "cpu": {"backend": "unicorn"},
    "arguments": ["0x60000000"],
    "heap": {"size": 4096, "fill": 0},
    "jiffies": 3,
    "ratelimit_layout": {"lock_size": 4, "flags_first": false, "counter": "printed"}
  }
}
```

For a module that calls the helper directly, set `ratelimit_layout` to
`"btf"` and use `prepare_linux_kernel.py --driver-layouts` with matching
BTF. The report includes the resolved layout. If supplying offsets by
hand, use the actual raw spinlock size in bytes. Check whether `flags`
precedes `begin` separately from the choice of
[printed](https://github.com/torvalds/linux/blob/v6.12/lib/ratelimit.c)
or [remaining](https://github.com/torvalds/linux/blob/v6.18/lib/ratelimit.c)
credits. The latter requires `flags_first: true` and atomic counters.

Each guest state has its own window. Exactly reaching the deadline keeps
the current window. With the release flag set, misses stay in the state
for the caller to report. A busy lock blocks renewal. Only the atomic
layout can spend available credits or record a miss on this path.
Use nonnegative signed counters, an inline qspinlock and explicit
`jiffies`. The helper models a single caller, leaves lock metadata intact
and records messages locally. It does not run lockdep or schedule a
background console writer.

### Inspect network device logs

On i386, x86-64 and arm64, bind `device-O2.ko` as `core` and run
`guest_net_log` with `arguments` set to `["0x1230", 0]`. The fixture
returns 42 and records nine messages. A [network logging call](https://github.com/torvalds/linux/blob/v6.12/net/core/dev.c#L11087-L11143)
adds `net_device` to its `printk` row. This is the original
`struct net_device *`, including zero. The `device` field remains
reserved for `struct device *`. NeverD records the driver-supplied
message body without inventing an interface name or registration state.

The `netdev_emerg` through `netdev_info` helpers select levels 0 through 6.
`netdev_printk` reads an explicit kernel priority string (byte 1 and a
digit from 0 through 7). [`__dynamic_netdev_dbg`](https://github.com/torvalds/linux/blob/v6.12/lib/dynamic_debug.c#L860-L894)
records level 7 and the nonzero `debug_descriptor` from a site already
selected by the guest. Invalid level strings, error pointers and missing
debug descriptors stop the call before a message is added.

### Check probe errors and deferrals

Use `device-O2.ko` on i386, x86-64 or arm64. The fixture returns 42 after
checking the return value of each call. The example records two ordinary
messages and two deferred-probe reasons.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "core",
    "symbol": "guest_probe",
    "arguments": ["0x1230", 0],
    "driver_policy": {
      "probe_enomem_log": false,
      "probe_deferred_debug": false
    }
  }
}
```

`dev_err_probe` and [`dev_warn_probe`](https://github.com/torvalds/linux/blob/v6.18/drivers/base/core.c#L4764-L4821)
take the device, a negative Linux errno (−4095 through −1), a format and
its arguments. Both return that errno. Ordinary messages use the existing
`%pe` error names or a decimal fallback, at level 3 for errors and 4 for
warnings. On i386 the entire variadic call uses the guest stack.

- For `-ENOMEM` declare `probe_enomem_log`. Set it to true for the
  [Linux 6.1 behavior](https://github.com/torvalds/linux/blob/v6.1/drivers/base/core.c#L4558-L4575)
  or false for [suppression in Linux 6.12](https://github.com/torvalds/linux/blob/v6.12/drivers/base/core.c#L4751-L4778).
  Suppression skips even the format read. Check the target's behavior if
  the vendor backported the change.
- For `-EPROBE_DEFER` supply a nonzero device and declare
  `probe_deferred_debug`. Each call adds the device and rendered body to
  `deferred_probes` as `reason` or `reason_hex`, preserving the final
  newline. True also adds a level 7 `printk` record. No device is queued
  for reprobe. Up to 128 reasons of 512 bytes each are retained. The
  same size limit includes the error prefix on printed messages.

### Bind a bus driver to a linked kernel

Use `--kernel-id` to select the execution catalogue ID of `--kernel`.
Add that same kernel to the catalogue as `provider` and the module as
`demo`. Save this request as `bus.json`. The example uses x86-64.
Replace both `X64` prefixes with `I386` or `AArch64` to change the guest.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "init_module",
    "cleanup": true,
    "driver_registrations": [{"bus": "platform", "driver": "sensor", "errno": 0}]
  }
}
```

```sh
python3 scripts/prepare_linux_kernel.py --kernel "$fixtures/X64-linked-bus.elf" \
  --kernel-id provider --driver-layouts --options bus.json \
  "$fixtures/X64-linked-bus-valid.ko" > execution.json
```

The provider's `prepare_sensor` changes `sensor` from 17 to 42. The
primary module calls the two platform registration helpers through
local gates. The report shows one bound symbol, three checked versions,
two `declared_imports` of kind `bus_function` and a released record.
Set `errno` to 19 to get −19 and skip cleanup. To run the provider's
registration routine instead, remove `driver_registrations` and omit
`--driver-layouts`. The fixture then returns −11.

Only explicit `bus` records select these gates. The primary module must
directly call the registration helper. If it imports the release helper,
that use must also be a direct call or tail branch. Stored helper pointers,
missing function exports and conflicting version checks stop loading.
The kernel and dependency modules retain their own bindings. The provider's
export address remains available via `lookupExport`. Standalone options
such as `import_kinds`, `import_data`, `driver_policy` and `kernel_page_size`
cannot be combined with `kernel_id`. This runs selected guest code without
booting the kernel or attaching a physical device.

### Set integer module parameters

Use `X64-module_params-O2.ko` or `AArch64-module_params-O2.ko`.
For `I386-module_params-O2.ko`, change the second port to `"0xffffffff"`
to fit an unsigned long. The fixture verifies two written ports, the
unchanged third port, the count, the signed interrupt and the scalar
settings. It returns 42.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_parameters",
    "import_kinds": {
      "param_array_ops": "opaque",
      "param_ops_ulong": "opaque",
      "param_ops_int": "opaque",
      "param_ops_short": "opaque",
      "param_ops_bool": "opaque",
      "param_ops_byte": "opaque"
    },
    "module_parameters": [
      {"name": "port", "type": "ulong", "values": [768, "0xffffffffffffffff"], "count": "used"},
      {"name": "irq", "type": "int", "values": [-3]},
      {"name": "limit", "type": "short", "storage": "threshold", "value": -12},
      {"name": "quiet", "type": "bool", "value": true},
      {"name": "enabled", "type": "byte", "value": 255}
    ]
  }
}
```

`module_parameters` supplies 1 to 64 typed inputs to the primary standalone
module. At `loaded` the values are already in guest memory. The executor
checks the [relocated descriptors](https://github.com/torvalds/linux/blob/v6.12/include/linux/moduleparam.h#L62-L91),
owner, name, standard operations, writable storage and any count symbol
before writing. Use the following fields.

- `name` selects `__param_NAME`. `storage` defaults to the same name as the
  parameter. Specify it when the exported name differs from the variable.
- `type` accepts `bool`, `byte`, `short`, `ushort`, `int`, `uint`, `long` or
  `ulong`. Use booleans for `bool`, integers for signed types and unsigned
  integers or decimal or hexadecimal strings for unsigned types.
- Supply `value` for a scalar or `values` for 1 to 256 array elements within
  the declared capacity. Only that prefix is written. Supply `count` exactly
  when the array descriptor names a count variable. It receives the number
  of elements as an unsigned 32-bit integer.
- The preparation script supplies the opaque standard operations. In a
  direct run include the corresponding `import_kinds` as above. Custom
  setters, non-default parameter levels, unsafe flags and overlapping
  destinations are unsupported.

For a [hardware parameter](https://github.com/torvalds/linux/blob/v6.1/kernel/params.c#L94-L103)
the guest must supply the check result in `driver_policy.lockdown.module_parameters`.
Missing or denied checks stop setup before any write. Guest drivers that
query [`LOCKDOWN_DEV_MEM`](https://github.com/torvalds/linux/blob/v7.0/drivers/mtd/devices/phram.c#L388-L397)
use `driver_policy.lockdown.dev_mem`. Each observed result is zero or a
negative errno. The report records `lockdown_checks`. Neither observation
changes the host policy or grants access to hardware. The `module_parameters`
report retains the original bytes, guest addresses, widths and counts
even after guest code changes the variables.

### Replay driver registration

Bind `X64-drivers-O2.ko` or `AArch64-drivers-O2.ko` as `demo`. This
standalone module registers five driver objects, returns zero and
unregisters them in reverse order. Change the USB `errno` to 19 to
exercise its error path. The module unwinds PCI, I²C and platform,
returns −19 and skips `cleanup_module`. SPI remains pending.

For `I386-drivers-O2.ko`, set the SPI `driver_offset` to 16 in the
example. The embedded driver starts four guest words into this object.
Use the actual byte offset for other modules. Both `driver_offset` and
`owner_offset` must be positive, aligned to the guest pointer width and
leave room for a pointer within the object.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "init_module",
    "cleanup": true,
    "driver_registrations": [
      {"bus": "platform", "driver": "platform", "errno": 0},
      {"bus": "i2c", "driver": "sensor", "errno": 0},
      {"bus": "pci", "driver": "controller", "module_name": "guest_drivers", "errno": 0},
      {"bus": "usb", "driver": "bridge", "module_name": "guest_drivers", "errno": 0},
      {"bus": "spi", "driver": "spi", "driver_offset": 32, "errno": 0}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

For [module_driver](https://github.com/torvalds/linux/blob/v6.12/include/linux/device/driver.h#L226-L254)
wrappers, supply up to 64 ordered registration results. Each `driver`
is the exact data symbol in the primary module. The loader resolves it
and `__this_module` at their guest addresses. `errno` is required,
zero for success or a positive Linux error number up to 4095.
The module itself executes the branches after each registration.
If the call order or object differs, check the helper name and zero-based
`driver_registrations[i]` in the diagnostic. The failing record stays pending.
For example, a registration of a bus type can precede the bus driver. Supply
both observations in call order.

| Bus | Register | Unregister | Extra argument check |
|---|---|---|---|
| `platform` | `__platform_driver_register` | `platform_driver_unregister` | The owner follows the driver |
| `i2c` | `i2c_register_driver` | `i2c_del_driver` | The owner precedes the driver |
| `pci` | `__pci_register_driver` | `pci_unregister_driver` | `module_name` matches [KBUILD_MODNAME](https://github.com/torvalds/linux/blob/v6.12/include/linux/pci.h#L1471-L1475) |
| `usb_device` | `usb_register_device_driver` | `usb_deregister_device_driver` | The owner follows the driver |
| `usb` | `usb_register_driver` | `usb_deregister` | `module_name` matches the [third argument](https://github.com/torvalds/linux/blob/v6.12/include/linux/usb.h#L1244-L1249) |
| `spi` | `__spi_register_driver` | `driver_unregister` | `driver_offset` is the byte offset of the [embedded device_driver](https://github.com/torvalds/linux/blob/v6.12/include/linux/spi/spi.h#L343-L351) |
| `hid` | [`__hid_register_driver`](https://github.com/torvalds/linux/blob/v6.12/include/linux/hid.h#L854-L860) | `hid_unregister_driver` | `module_name` matches argument 3 |
| `serio` | [`__serio_register_driver`](https://github.com/torvalds/linux/blob/v6.12/include/linux/serio.h#L91-L98) | `serio_unregister_driver` | `module_name` matches argument 3 |
| `auxiliary` | [`__auxiliary_driver_register`](https://github.com/torvalds/linux/blob/v6.12/include/linux/auxiliary_bus.h#L241-L245) | `auxiliary_driver_unregister` | `module_name` matches argument 3 |
| `vmbus` | [`__vmbus_driver_register`](https://github.com/torvalds/linux/blob/v6.12/include/linux/hyperv.h#L1269-L1273) | `vmbus_driver_unregister` | `module_name` matches argument 3 |
| `hda` | [`__hda_codec_driver_register`](https://github.com/torvalds/linux/blob/v6.12/include/sound/hda_codec.h#L86-L90) | `hda_codec_driver_unregister` | `module_name` is argument 2, the owner is argument 3 |
| `mipi_dsi` | [`mipi_dsi_driver_register_full`](https://github.com/torvalds/linux/blob/v6.12/include/drm/drm_mipi_dsi.h#L451-L455) | `mipi_dsi_driver_unregister` | The owner is argument 2 |
| `wmi` | [`__wmi_driver_register`](https://github.com/torvalds/linux/blob/v6.12/include/linux/wmi.h#L67-L77) | `wmi_driver_unregister` | The owner is argument 2 |
| `soundwire` | [`__sdw_register_driver`](https://github.com/torvalds/linux/blob/v6.12/include/linux/soundwire/sdw_type.h#L17-L22) | `sdw_unregister_driver` | The owner is argument 2 |
| `serdev` | [`__serdev_device_driver_register`](https://github.com/torvalds/linux/blob/v6.12/include/linux/serdev.h#L202-L213) | `driver_unregister` | Unregister receives the address of the first member |
| `virtio` | [`__register_virtio_driver`](https://github.com/torvalds/linux/blob/v7.0/include/linux/virtio.h#L254-L256) | `unregister_virtio_driver` | The owner is argument 2 |
| `sdio` | [`__sdio_register_driver`](https://github.com/torvalds/linux/blob/v7.0/include/linux/mmc/sdio_func.h#L103-L105) | `sdio_unregister_driver` | The owner is argument 2 |
| `acpi` | [`__acpi_bus_register_driver`](https://github.com/torvalds/linux/blob/v7.0/include/acpi/acpi_bus.h#L626-L628) | `acpi_bus_unregister_driver` | The owner is argument 2 |
| `amba` | [`__amba_driver_register`](https://github.com/torvalds/linux/blob/v7.0/drivers/amba/bus.c#L480-L490) | `amba_driver_unregister` | The owner is argument 2 |
| `pnp` | [`pnp_register_driver`](https://github.com/torvalds/linux/blob/v6.1/drivers/pnp/driver.c#L254-L266) | `pnp_unregister_driver` | `owner_offset` identifies `driver.owner` |
| `dp_aux` | [`__dp_aux_dp_driver_register`](https://github.com/torvalds/linux/blob/v6.1/drivers/gpu/drm/display/drm_dp_aux_bus.c#L328-L339) | `dp_aux_dp_driver_unregister` | The owner is argument 2 |

Match the exact registration import. For the older one-argument
[`register_virtio_driver`](https://github.com/torvalds/linux/blob/v6.6/drivers/virtio/virtio.c#L329-L335),
[`sdio_register_driver`](https://github.com/torvalds/linux/blob/v6.6/drivers/mmc/core/sdio_bus.c#L253-L259)
and [`acpi_bus_register_driver`](https://github.com/torvalds/linux/blob/v6.6/drivers/acpi/bus.c#L909-L917),
supply `owner_offset` in bytes from the start of the driver to
`driver.owner`, `drv.owner` or `owner`, respectively. By default the field must
contain the relocated `__this_module` address. For a legacy driver that
leaves the field empty, such as [btsdio](https://github.com/torvalds/linux/blob/v6.1/drivers/bluetooth/btsdio.c#L350-L357),
also set `"owner_is_null":true`. The check then requires a zero pointer.
The single-argument [`amba_driver_register`](https://github.com/torvalds/linux/blob/v6.1/drivers/amba/bus.c#L479-L487)
checks `drv.owner`. PnP always uses the embedded field. Calls that pass an
owner argument reject both fields.

On i386, `prepare_linux_kernel.py --driver-layouts` checks for a direct
registration import for each bus. Supply `owner_offset` for a
one-argument call and `driver_offset` for SPI. No BTF query is needed.
At registration, NeverD checks a legacy owner by reading exactly four
bytes of relocated guest memory. For an ordinary 16-byte `work_struct`,
`--driver-layouts` can recover an omitted `function` from an `R_386_32`
relocation on the fourth word. For dynamically initialized callbacks,
supply the explicit function symbol.

On x86-64 and arm64, the same option derives the legacy owner offsets
from the matching kernel's BTF after checking the registration imports.
Keep the bus, symbol and desired result in the input. The option also
checks the `work_struct` and `list_head` fields when you supply
`deferred_work`. It rejects conflicting layouts. Missing types
in the selected image require separate evidence for an explicit
offset. Check `active` after a failed initialization. The count
decreases only when guest code unregisters an object.

`driver_registrations` in the report shows the owner, object addresses,
consumed and active counts, and the status of each record. A successful
unregister adds a one-based `release_order`. A mismatch, an overlapping
active object or an unmatched unregister stops execution. The replay
treats driver objects as opaque. It supplies no device-core field updates,
device matching, probe callbacks or hardware. Use it only for code that
does not depend on those effects.

An entry with `class` and `errno` identifies a device class. Put it in
the same `driver_registrations` list at the point where the module
registers the class. For example, the [Arvo HID driver](https://github.com/torvalds/linux/blob/v7.0/drivers/hid/hid-roccat-arvo.c#L405-L423)
registers `{"class":"arvo_class","errno":0}` before
`{"bus":"hid","driver":"arvo_driver","module_name":"hid_roccat_arvo","errno":0}`.
If HID registration fails, the guest calls `class_unregister`. Both
object types share the same `release_order` counter.

[`class_register`](https://github.com/torvalds/linux/blob/v6.12/include/linux/device/class.h#L73)
takes one class pointer, which may point to read-only data. The older
[`__class_register`](https://github.com/torvalds/linux/blob/v6.1/include/linux/device/class.h#L82-L91)
requires writable class data and a non-null, non-error lock class key.
The report records this second address as `lock_class_key`. No key bytes
are read. Neither call passes an owner argument. Use these observations
only when the driver does not rely on device-core state, sysfs creation
or lockdep side effects.

### Walk an empty driver device list

In `drivers-O2.ko` the guest registers `controller`, walks its empty list
and unregisters it. The return value is 42. Use a `device_driver_offset`
of 4 on i386 and 8 on x86-64 and arm64 for this fixture.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_driver_walk",
    "arguments": [0],
    "driver_registrations": [
      {"bus": "pci", "driver": "controller", "module_name": "guest_drivers", "errno": 0,
       "device_walk": {"devices": "none", "callback": "visit_device", "device_driver_offset": 8}}
    ]
  }
}
```

An optional `device_walk` on a successful PCI, USB or platform driver
names the guest callback and the offset of the embedded `device_driver`.
The offset must be pointer aligned and inside the object. The guest must
call [`driver_for_each_device`](https://github.com/torvalds/linux/blob/v6.1/drivers/base/driver.c#L110-L126)
while registered, with that address and callback and a null start.
With `devices` set to `"none"` the call returns zero without executing the
callback. The report counts matching walks.

A failed PCI or platform registration can separately declare
`"unregister_after_error":"warn"` when the driver still tries to
unregister that object. This records the [nonfatal warning](https://github.com/torvalds/linux/blob/v6.1/drivers/base/driver.c#L251-L259)
once as `unregister_warned`. The record remains failed, with no release
order. Without this explicit outcome an unmatched release stops execution.

### Register two SCSI target fabrics

In `drivers-O2.ko`, `guest_target_fabrics` returns 42 and unregisters the
two templates in reverse order. To test the guest's failure path, use
argument 1 and set `errno` to 12 in the second record.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_target_fabrics",
    "arguments": [0],
    "driver_registrations": [
      {"target_fabric": "fabric", "name": "demo", "errno": 0},
      {"target_fabric": "alt_fabric", "name": "demo_v", "alias": "virt", "errno": 0}
    ]
  }
}
```

Each `target_fabric` names the guest
[`target_core_fabric_ops`](https://github.com/torvalds/linux/blob/v7.0/include/target/target_core_fabric.h#L6-L19)
object. The supervisor checks its module owner, optional alias and name
at both registration and removal. Names and aliases require 1 to 31 bytes.
The result in `errno` supplies the registration outcome. No target, configfs
tree, storage device or transport callback is instantiated.

### Register AMBA, PnP and DisplayPort AUX drivers

Bind `X64-drivers-O2.ko` or `AArch64-drivers-O2.ko` as `demo`.
For `I386-drivers-O2.ko` set both `owner_offset` values to 12. These
offsets describe the fixture only. The guest checks an embedded module
owner, an explicitly empty owner and a separate owner argument. It
unregisters all three drivers in reverse order and returns `0x2A`. Set
the third `errno` to 19 to observe the two earlier releases after failure.
The observation covers registration and removal. It does not enumerate
devices, populate the driver core or call a probe.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_extra_buses",
    "arguments": [0],
    "driver_registrations": [
      {"bus":"amba","driver":"legacy_driver","owner_offset":16,"errno":0},
      {"bus":"pnp","driver":"pnp_driver","owner_offset":16,"owner_is_null":true,"errno":0},
      {"bus":"dp_aux","driver":"panel_aux","errno":0}
    ]
  }
}
```

### Track private slab caches

Bind `I386-drivers-O2.ko`, `X64-drivers-O2.ko` or `AArch64-drivers-O2.ko`
as `demo`. The guest creates two caches, allocates and frees one object
from each, then destroys the caches in reverse order. Expect `0x2A`,
`active: "0x0"` and release orders 2 and 1.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_slab",
    "arguments": [0],
    "heap": {"size": 4096, "fill": 165},
    "driver_registrations": [
      {"kmem_cache": "packets", "object_size": 62, "alignment": 4, "cache": "0x4B000000"},
      {"kmem_cache": "events", "object_size": 56, "alignment": 4, "cache": "0x4B001000"}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

Match each five-argument [`kmem_cache_create`](https://github.com/torvalds/linux/blob/v6.1/mm/slab_common.c#L366-L377)
or [`__kmem_cache_create`](https://github.com/torvalds/linux/blob/v6.12/include/linux/slab.h#L384-L389)
by name, size, alignment and flags. Pass a null constructor. Omit
`flags` for zero. An alignment of zero uses the default. Other values must be
powers of two up to the heap block size. Each successful `cache` is a
distinct, unmapped, 8-byte aligned guest handle. Set it to zero to exercise
creation failure. Omit `errno`.

`kmem_cache_alloc` and `kmem_cache_alloc_noprof` require an explicit
`heap`. Each cache reports `allocations`, `frees` and `live`. Use
`kmem_cache_free` with the allocating cache. Destroying a cache with
live objects, freeing an object twice or calling `kfree` on it stops
execution. This model does not run constructors or share caches.

### Check cache creation arguments

Use the flag values from the target kernel. The service checks these
values against the imported entry point and rejects any other nonzero
combination. Guest heap blocks are already aligned to the next power of
two. The service does not model reclaim or CPU placement.

| Entry point | Additional accepted `flags` |
|---|---|
| [`kmem_cache_create` in Linux 6.1](https://github.com/torvalds/linux/blob/v6.1/include/linux/slab.h#L32-L126) | `0x2000` for hardware cache alignment, `0x120000` for temporary objects with memory spreading |
| [`__kmem_cache_create` or `__kmem_cache_create_args`](https://github.com/torvalds/linux/blob/v6.12/include/linux/slab.h#L21-L76) | `0x10` for hardware cache alignment |

Use `X64-drivers-O2.ko` or `AArch64-drivers-O2.ko` as `demo`. This example
returns `0x2A` after creating and destroying one cache.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "symbol": "guest_slab_args",
    "arguments": [0],
    "driver_registrations": [
      {"kmem_cache": "items", "object_size": 24, "alignment": 8,
       "args_size": 40, "flags": "0x10", "cache": "0x4B000000"}
    ]
  }
}
```

Omit `args_size` for a five-argument call. For the four-argument
[`__kmem_cache_create_args`](https://github.com/torvalds/linux/blob/v6.12/include/linux/slab.h#L237-L301)
on x86-64 and arm64, set `args_size` to 32 or 40. The service reads the
aligned parameter block, checks the leading 32-bit `align` against
`alignment` and requires all remaining bytes, including padding, to be
zero. The [40-byte version](https://github.com/torvalds/linux/blob/v7.0/include/linux/slab.h#L275-L364)
includes `sheaf_capacity`. Use `args_size: 0` with `alignment: 0` for
a null parameter pointer. Try argument 1 for the 32-byte example or
argument 2 for a null pointer, changing the declaration accordingly.

With a paired image and module, set `"args_size": "btf"` in the **input
to the preparation script** and pass `--driver-layouts` to check the
import and obtain a numeric size. The script rejects a conflicting size.
Use only the resulting numeric value at execution time.

### Track a workqueue and a block device major

Bind `I386-drivers-O2.ko`, `X64-drivers-O2.ko` or `AArch64-drivers-O2.ko` as `demo`.
The guest drains the empty queue and returns the allocated major, `0xFC`. The virtio driver, block
major and queue are released in that order. Compare the actual
[virtio block driver](https://github.com/torvalds/linux/blob/v6.12/drivers/block/virtio_blk.c#L1559-L1591).

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_disk",
    "arguments": [0],
    "driver_registrations": [
      {"workqueue": "guest-storage-7", "flags": 4, "max_active": 1, "queue": "0x4B000000"},
      {"block": "guestblk", "major": 0, "assigned_major": 252, "errno": 0},
      {"bus": "virtio", "driver": "sensor", "errno": 0}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

- `workqueue` is the formatted name passed to
  [`alloc_workqueue`](https://github.com/torvalds/linux/blob/v6.12/kernel/workqueue.c#L5374-L5390)
  or [`alloc_workqueue_noprof`](https://github.com/torvalds/linux/blob/v7.0/kernel/workqueue.c#L5498-L5507).
  Use up to 23 bytes and supply the exact unsigned flags and nonnegative
  `max_active`. The result is a distinct unmapped 8-byte aligned
  `queue` handle. Zero requests a null result. Omit `errno` for this
  pointer-returning call. On i386, use a handle at most `0xfffff000`.
  A deferred item that names the same handle can
  be queued only during that lifetime. [`destroy_workqueue`](https://github.com/torvalds/linux/blob/v6.12/kernel/workqueue.c#L5425-L5447)
  stops if work would need to run before destruction.
- `block` is a block device name up to 15 bytes. Only
  [`__register_blkdev`](https://github.com/torvalds/linux/blob/v6.12/block/genhd.c#L175-L264)
  with a null probe is supported. With `errno` zero, a fixed `major`
  from 1 through 511 returns zero. A request for zero requires
  `assigned_major` from 1 through 254 and returns that number.
  A dynamic assignment requires an empty bucket in the
  [255-bucket table](https://github.com/torvalds/linux/blob/v6.12/block/genhd.c#L145-L160).
  Omit `assigned_major` for a fixed number or an error. `unregister_blkdev`
  must match both the effective major and the name.

This models the lifetime of each resource in one guest. It does not
create a disk, register anything on the host or simulate worker threads.

### Register CPU hotplug states

Bind `X64-drivers-O2.ko` or `AArch64-drivers-O2.ko` as `demo`. The guest
registers a dynamic state, a fixed state and a virtio driver. It removes
all three in reverse order and returns the assigned state `0xCD`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_cpu_states",
    "arguments": [0],
    "driver_registrations": [
      {"cpuhp": "guest:online", "state": 201, "dynamic_end": 231,
       "assigned_state": 205, "startup": "cpu_online", "teardown": "cpu_dead", "errno": 0},
      {"cpuhp": "guest:dead", "state": 10, "teardown": "cpu_dead", "errno": 0},
      {"bus": "virtio", "driver": "sensor", "errno": 0}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

The default is [multi-instance setup](https://github.com/torvalds/linux/blob/v6.1/include/linux/cpuhotplug.h#L342-L352).
Set `"multi_instance":false` on an individual record for the
[single-instance nocalls form](https://github.com/torvalds/linux/blob/v6.1/include/linux/cpuhotplug.h#L312-L319).
Without `online_cpu`, both forms require `invoke=false`. The final argument of
`__cpuhp_setup_state` must match that record's instance mode.
The guest's name, initial state and callback addresses must match.
Omit a callback only for a null pointer and supply at least one.
A successful fixed registration returns zero. For a dynamic request
give the [inclusive upper bound](https://github.com/torvalds/linux/blob/v6.1/kernel/cpu.c#L1743-L1765) in `dynamic_end`, and
`assigned_state` only on success. A positive `errno` returns the
corresponding negative status. [Removal](https://github.com/torvalds/linux/blob/v6.12/include/linux/cpuhotplug.h#L447-L450) must use the
effective state. Explicit invocation is described below.

Use the numbers of the selected kernel. With `--driver-layouts` you
can write `"state": "CPUHP_AP_ONLINE_DYN"` and `"assigned_offset": 4`
in the input to `prepare_linux_kernel.py` instead of giving the numeric
range and assignment. The script resolves `enum cpuhp_state` and checks
the bounds. It also accepts `CPUHP_BP_PREPARE_DYN` and fixed state names.
The numeric values above belong to this fixture.

### Run CPU hotplug callbacks

Add `"online_cpu": 0` to a single-instance state to declare CPU 0 as the
only present CPU eligible for this state. When the module passes `invoke=true`
at [setup](https://github.com/torvalds/linux/blob/v6.1/kernel/cpu.c#L1945-L1984)
or [removal](https://github.com/torvalds/linux/blob/v6.1/kernel/cpu.c#L2045-L2079),
the corresponding non-null module callback runs synchronously with
argument 0. The guest uses the caller's stack and execution limits.
Neither a CPU transition nor a worker thread is created.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_cpu_callbacks",
    "arguments": [0],
    "driver_registrations": [
      {"cpuhp": "guest:device", "state": 201, "dynamic_end": 231,
       "assigned_state": 205, "multi_instance": false, "online_cpu": 0,
       "startup": "cpu_setup_device", "teardown": "cpu_remove_device", "errno": 0},
      {"bus": "virtio", "driver": "sensor", "errno": 0}
    ]
  }
}
```

Use `X64-drivers-O2.ko` or `AArch64-drivers-O2.ko`. The startup callback
registers the next driver. Teardown unregisters it before the state is
released. The fixture returns `0x2A`. Check `startup_status` and
`teardown_status` for the signed return values of callbacks that ran.

A configured registration error stops setup before startup. If startup
returns a negative errno, the registration fails with that errno.
There is no earlier CPU to roll back. To exercise this case, change
`arguments` to `[1]` and set the **virtio** record's `errno` to 19.
The driver and CPU state both fail, no teardown runs and the fixture
returns `0x2A`. Teardown must return zero. Nested callbacks, multi-instance
invocation and nonzero CPU numbers stop execution.

### Track vsock transports and a filesystem

Use either architecture's `drivers-O2.ko` fixture as `demo` for the
following examples. Here the guest registers two transports and one
filesystem, unregisters them in reverse order and returns zero.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_transports",
    "arguments": [0],
    "driver_registrations": [
      {"vsock": "guest_transport", "features": 2, "errno": 0},
      {"vsock": "peer_transport", "features": 9, "errno": 0},
      {"filesystem": "guest_filesystem", "errno": 0}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

`features` is a nonzero mask of [vsock roles](https://github.com/torvalds/linux/blob/v6.12/include/net/af_vsock.h#L90-L98) from 1 through
15. A successful [registration](https://github.com/torvalds/linux/blob/v6.12/net/vmw_vsock/af_vsock.c#L2413-L2481) cannot claim an active role.
The transport object can be read-only. The [filesystem type](https://github.com/torvalds/linux/blob/v6.12/fs/filesystems.c#L66-L119)
must be writable. `unregister_filesystem` returns zero on a matching
release. These checks cover identity, order and status. They create no
sockets or mounted filesystems.

### Distinguish USB device and interface drivers

The [device registration](https://github.com/torvalds/linux/blob/v6.12/drivers/usb/core/driver.c#L939) passes the driver and module owner.
The interface registration also passes a module name. Check both
calls when inspecting a [driver that uses both](https://github.com/torvalds/linux/blob/v6.12/drivers/net/usb/r8152.c#L9589-L9602).

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_usb_selector",
    "driver_registrations": [
      {"bus": "usb_device", "driver": "controller", "errno": 0},
      {"bus": "usb", "driver": "bridge", "module_name": "guest_drivers", "errno": 16}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

Here the second registration fails with `-EBUSY`. The fixture returns
the positive error number `0x10` and leaves the selector active. The
report shows one active record and one failed record. Set the second
`errno` to zero to observe both releases.

### Match SAS transport handles

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_sas",
    "arguments": [0],
    "driver_registrations": [
      {"sas": "sensor", "transport": "0x4B000000"},
      {"sas_domain": "controller", "transport": "0x4B001000"}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

[`sas_attach_transport`](https://github.com/torvalds/linux/blob/v6.1/drivers/scsi/scsi_transport_sas.c#L1636) and [`sas_domain_attach_transport`](https://github.com/torvalds/linux/blob/v6.1/drivers/scsi/libsas/sas_init.c#L584-L598)
take a driver object. Supply an unmapped, eight-byte aligned opaque
`transport` distinct from the other transport and queue handles. Use
zero for a null return and omit `errno`. Each `sas_release_transport`
must match the returned handle. The fixture releases the domain first
and returns `0x2A`. An access through a handle is unsupported.

### Match Fibre Channel and parallel SCSI transports

Bind `I386-drivers-O2.ko`, `X64-drivers-O2.ko` or `AArch64-drivers-O2.ko` to
`demo`. This example attaches two SCSI transport templates. See
[`fc_attach_transport`](https://github.com/torvalds/linux/blob/v6.1/drivers/scsi/scsi_transport_fc.c#L2439-L2581) and
[`spi_attach_transport`](https://github.com/torvalds/linux/blob/v6.1/drivers/scsi/scsi_transport_spi.c#L1471-L1502).

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "symbol": "guest_fc_spi",
    "arguments": [0],
    "driver_registrations": [
      {"fc_transport": "sensor", "transport": "0x4B000000"},
      {"spi_transport": "controller", "transport": "0x4B001000"}
    ]
  }
}
```

Use a distinct, unmapped, eight-byte aligned handle for each successful
attachment, or zero for a null result. Omit `errno`. On i386 the handle
must fit a guest pointer and stay outside the error range. These rules
also apply to SAS. Each release matches both the API and the exact handle.
The example calls `spi_release_transport` before `fc_release_transport`
and returns `0x2A`. Mode 1 passes the FC handle to the SPI release and
mode 2 releases the same handle twice. Both stop execution. This models
ownership only. The guest cannot dereference handles, discover hosts or
transfer data. The separate bus selector `"bus": "spi"` registers a
serial peripheral driver.

For [iSCSI](https://github.com/torvalds/linux/blob/v6.1/drivers/scsi/scsi_transport_iscsi.c#L4521-L4597),
try `guest_iscsi` with argument 0 and a single record
`{"iscsi_transport":"sensor","transport":"0x4B000000"}`.
`iscsi_register_transport` also returns a handle, but
`iscsi_unregister_transport` takes the original template address.
Mode 1 passes the handle instead and stops.

### Allocate and register a serial TTY driver

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_serial",
    "arguments": [0, 1],
    "heap": {"size": 4096, "fill": 165},
    "driver_registrations": [
      {"tty_alloc": 4, "layout": "lp64-short", "flags": "0xC", "errno": 0},
      {"bus_type": "serial_bus", "errno": 0},
      {"tty": "ttyS", "driver_name": "serial", "ops": "serial_ops",
       "major": 4, "minor_start": 64, "errno": 0}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

With the `drivers` fixture the call returns `0x2A`. The allocation and
registration records refer to the same guest address. The bus record
names the separate object passed to `bus_register`. The module calls
`tty_unregister_driver`, `bus_unregister` and `tty_driver_kref_put`,
in that order. Try `"arguments": [11, 1]` to inspect all three active
records and the single live heap allocation.

* [Allocation](https://github.com/torvalds/linux/blob/v6.12/drivers/tty/tty_io.c#L3156-L3208)
  requires 1–4096 lines, `__this_module` and matching flags. A positive
  `errno` returns an error pointer. Success needs a guest heap large
  enough for 256 bytes plus four pointer arrays with one entry per line,
  rounded up to a power of two. Each line uses 16 bytes on i386 or 32 bytes
  on x86-64 and arm64.
* `lp64-magic` keeps the legacy magic before the reference count.
  `lp64-short` has no magic. `lp64-enum` has wider type and subtype
  fields. The i386 counterparts are `ilp32-magic`, `ilp32-short` and
  `ilp32-enum`. Use `--driver-layouts` with a matching image to fill or check
  the layout. With `--module-btf` the module needs definitions of
  `tty_driver`, `kref` and `ktermios`. For this fixture the second argument selects 0, 1 or 2
  respectively. The legacy wrapper can pass zero and set flags later.
* [Registration](https://github.com/torvalds/linux/blob/v6.12/drivers/tty/tty_io.c#L3252-L3290)
  accepts a normal serial driver using `REAL_RAW | DYNAMIC_DEV` (`0xC`)
  or also `RESET_SAVED_TERMIOS` (`0x20C`). The driver and device names,
  operations object, owner and line range must match. A successful
  request for major zero needs an explicit `assigned_major`. The driver
  keeps its installed bit until the last put. Port creation, open calls
  and I/O are outside this model.
* [Baud encoding](https://github.com/torvalds/linux/blob/v6.12/drivers/tty/tty_baudrate.c#L119-L183)
  is available for the allocated driver's `init_termios` before registration.
  The numeric speeds and the encoded control flags are separate fields.

For a real module such as [cdc-acm](https://github.com/torvalds/linux/blob/v6.12/drivers/usb/class/cdc-acm.c#L1947-L1985)
that imports `tty_std_termios`, supply its own `tty_alloc` and subsequent
records in `serial.json`. Select a matching kernel and module.

```sh
python3 scripts/prepare_linux_kernel.py --kernel "$KERNEL" \
  --driver-layouts --tty-termios --options serial.json "$MODULE"
```

`--tty-termios` checks the import, exported address, architecture, BTF
layout and any required CRC. It copies exactly 44 bytes of `ktermios`
into a read-only guest data page. An incompatible explicit declaration
stops preparation. Continue to supply other data imports and the target's
`xarray_mark_shift` if its exit path destroys an IDR.

### Check a USB serial driver array

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_serial_array",
    "arguments": [0],
    "driver_registrations": [
      {"usb_serial": "usb_group", "drivers": ["sensor", "bridge"],
       "driver_name": "group", "ids": "usb_ids", "errno": 0}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

The [USB serial wrapper](https://github.com/torvalds/linux/blob/v6.12/include/linux/usb/serial.h)
passes an array of driver pointers, a name and a USB ID table. Use the
array symbol for `usb_serial`. List the individual writable driver
symbols in guest order without the null terminator. Both the three-argument
legacy import and the four-argument import with `__this_module` are
checked. On i386 the fourth argument is read from the stack. ID table
entries occupy 24 bytes on i386 and 32 bytes on x86-64 and arm64.
The report records each relocated address. The fixture returns
`0x2A` after deregistering the same array. Argument 1 selects the legacy call.

### Track a heap-allocated USB parent

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_serial_core",
    "arguments": [0],
    "heap": {"size": 4096, "fill": 165},
    "driver_registrations": [
      {"bus_type": "serial_bus", "errno": 0},
      {"usb_heap": "guest_usb", "module_name": "guest_drivers",
       "size": 64, "driver_offset": "0x10", "attach_empty": true, "errno": 0},
      {"usb_serial_driver": "serial_child", "bus_type": "serial_bus",
       "driver_offset": "0x10", "usb_driver_offset": "0x40",
       "remove_file": "child_file", "errno": 0}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

This example exercises the [USB serial core](https://github.com/torvalds/linux/blob/v6.12/drivers/usb/serial/usb-serial.c#L1382-L1444).
`usb_heap` names the string at the start of the allocated `usb_driver`.
Use the allocation request size even if a larger kmalloc cache serves it.
`driver_offset` is relative to each containing object. The serial child
stores a pointer to the parent at `usb_driver_offset`. Its
`device_driver` starts with name, bus and owner pointers of guest width.
For the i386 fixture, keep the 64-byte allocation, set the parent's
`driver_offset` to 8, and set the child's `driver_offset` to 12 and
`usb_driver_offset` to 44. The parent pointer ends at the last byte of
the child object. For a real driver, use `--driver-layouts` with matching
BTF to obtain the sizes and offsets.
`remove_file` optionally names an attribute object whose removal the
guest can report. No host sysfs file is touched.

`attach_empty: true` explicitly selects a bus with no matching devices.
A successful `driver_attach` is recorded as `attached`. The child must
unregister before the bus goes away. A module that removes its declared
attribute first can deregister the parent before the child. It can only
free the parent after both registrations have ended. The example returns `0x2A` with no live
allocations. Use module-specific symbols, sizes and offsets for real
workloads, including any required cache slots and a mutex owner.
`--driver-layouts` derives the parent request size and both embedded
driver offsets from BTF, including older `usbdrv_wrap` layouts. It also
checks the child’s `usb_driver_offset`. Add `--module-btf` when these
types reside in a module’s split type table.

If the guest owns a lock in an imported object such as `usb_dynids_lock`,
set `writable: true` on that entry of `import_data` only. See
[private imported objects](#write-to-a-private-imported-object).

### Parse a hexadecimal bitmap

[`bitmap_parse`](https://github.com/torvalds/linux/blob/v6.12/lib/bitmap-str.c#L452) reads up to the byte limit, stopping at the first
NUL or newline. It consumes comma- or whitespace-separated groups from
right to left. Each group supplies up to eight hexadecimal digits for a
32-bit chunk, even on a 64-bit guest. It preserves completed chunks on
`-EINVAL` and `-EOVERFLOW`. On success it clears any missing bits up to
the requested width. Do not assume that padding beyond that width is zero.

Keep the text and destination separate. The supervisor rejects negative
bit counts and invalid guest memory. This `bitmap-O2.ko` example performs
eight calls including truncation, invalid input and overflow. It returns
`0x2A` on i386, x86-64 and arm64.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_bitmap_text",
    "arguments": [0, 0]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

### Select the bitmap search ABI

To prepare a standalone module that calls `_find_next_bit` directly,
supply its matching kernel. Set `NEVERD` to the CLI path.

```sh
python3 scripts/prepare_linux_kernel.py --neverd "$NEVERD" \
  --kernel "$KERNEL" --bitmap-abi "$MODULE" > module.json
```

The tool checks the architecture, the module import and the kernel
export, including the symbol CRC if the module requests one. The kernel
BTF must describe a word result and either one bitmap pointer followed by
two words, or two bitmap pointers followed by four words. Each word is
an unsigned integer of the target pointer width. A missing or conflicting
signature stops preparation. This option preserves an explicit `clamp_nth`
and rejects a conflicting `next_bit_args`. The signature alone cannot
establish the result of a failed Nth-bit search.

For standalone modules, `gki` selects the search ABI. Other kernels can
specify the relevant fields of `bitmap_abi`. Choose just one source. The
supervisor reports the selected fields in `bitmap_abi`. It never decides
whether the second argument is an address by looking at its value.

- [5.10](https://android.googlesource.com/kernel/common/+/b14525331e0d5d335b037d6ed17d40424ed47b0a/lib/find_bit.c) uses `find_first_bit`,
  `find_first_zero_bit`, `find_next_bit`, `find_next_zero_bit` and
  `find_next_and_bit`. These names need no selector.
- [5.15](https://android.googlesource.com/kernel/common/+/0b6028f1f30da3c2143bb40eee912c4974108e5c/lib/find_bit.c) uses
  `_find_next_bit(left, right, bits, start, invert, swap)`. A null right
  input selects the left word alone. Otherwise the search takes their
  intersection. It applies XOR with `invert` and reverses the bytes in
  each word when `swap` is nonzero. Set `next_bit_args` to `6`.
- GKI 6.1 and later use `_find_next_bit(data, bits, start)`. Set
  `next_bit_args` to `3`. The separate `_find_first_bit`,
  `_find_first_zero_bit`, `_find_next_zero_bit`, `_find_first_and_bit`,
  `_find_next_and_bit` and `_find_next_andnot_bit` need no selector.
- `__find_nth_bit`, `__find_nth_and_bit` and `__find_nth_andnot_bit`
  select a zero-based set bit in a nonempty range. GKI 6.1 and
  [6.6](https://android.googlesource.com/kernel/common/+/5556e039c32fa02b239611dc8e5ebb958a7f12e1/lib/find_bit.c) cap a miss at the bit count
  (`clamp_nth: true`). [6.12](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/lib/find_bit.c) and 6.18
  can return a larger position (`clamp_nth: false`). Without this field,
  only a miss where those results differ needs additional input.

With `I386-bitmap-O2.ko`, `X64-bitmap-O2.ko` or `AArch64-bitmap-O2.ko`
this example exercises the six-argument export six times and returns `0x2A`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_bitmap_combined",
    "bitmap_abi": {"next_bit_args": 6}
  }
}
```

### Replay CPUID instructions

Use `guest_cpuid` in `X64-cpuid-O2.ko` to execute two queries and return 42.
On i386 use `I386-cpuid-O2.ko` and remove `import_data`. Only the x86-64
fixture imports the additional paravirtual table.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_cpuid",
    "arguments": [5, 0],
    "import_data": {"pv_ops": {"size": 4096}},
    "x86_cpuid": {
      "queries": [
        {"op": "cpuid", "leaf": 5, "subleaf": 0,
         "eax": 64, "ebx": 128, "ecx": 3, "edx": 32},
        {"op": "cpuid", "leaf": 7, "subleaf": 1,
         "eax": "0xFFFFFFF0", "ebx": "0x80000001", "ecx": 9, "edx": 42}
      ]
    }
  },
  "run": {"limits": {"instructions": 10000}}
}
```

The `queries` array contains 1 to 4096 records. Match the operation,
input EAX (`leaf`) and input ECX (`subleaf`) in order. Each reply supplies
four unsigned 32-bit results. A native `CPUID` preserves flags and clears
the upper halves of the four registers on x86-64. A mismatch or exhausted
script stops execution before consuming another record. Inspect
`x86_cpuid.consumed` and `x86_cpuid.queries`. These replies are independent
of the `x86_cpu` description used by `x86_match_cpu`.

### Query a paravirtual CPU on x86-64

`guest_pv_cpuid` in `X64-cpuid-O2.ko` calls the `pv_ops.cpu.cpuid` slot
with four pointers. This example returns 42. A direct instruction cannot
consume an entry intended for the paravirtual call.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_pv_cpuid",
    "arguments": [0],
    "import_data": {"pv_ops": {"size": 4096}},
    "x86_cpuid": {
      "pv_ops_offset": 168,
      "queries": [
        {"op": "pv_cpuid", "leaf": 5, "subleaf": 0,
         "eax": 64, "ebx": 128, "ecx": 3, "edx": 32}
      ]
    }
  },
  "run": {"limits": {"instructions": 10000}}
}
```

The byte offset of the callback is kernel-specific. For a matching x86-64
kernel with BTF, `scripts/prepare_linux_kernel.py --driver-layouts` can
supply `pv_ops_offset` or check an explicit value. Keep the selected
eight-byte slot aligned, empty and inside the first page of the read-only
`pv_ops` import. No other slots are populated. The helper validates all four
distinct, aligned and writable output words before publishing any result.
Both CPUID forms require a standalone kernel module without `kernel_id`.

### Match an x86 CPU ID table

For a standalone i386 or x86-64 module that calls
[`x86_match_cpu`](https://github.com/torvalds/linux/blob/v7.1/arch/x86/kernel/cpu/match.c),
supply a boot CPU description. The guest matches the first eligible row
and receives its original address, or null if it reaches the terminator.
This example makes four calls and returns `0x2A` with `I386-x86_cpu-O2.ko`
or `X64-x86_cpu-O2.ko`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_cpu_ids",
    "arguments": [1],
    "x86_cpu": {
      "id_layout": "flags",
      "vendor": 5, "family": 6, "model": 15, "stepping": 2,
      "features": [17, 63]
    }
  }
}
```

Use Linux vendor numbers. `vendor`, `family` and `model` are bytes,
`stepping` is 0–15 and `features` holds distinct Linux feature indices
in 1–65535. Zero in the feature column of a table matches any CPU.
An empty array advertises no features. The explicit description is scoped
to this import and does not configure CPUID or inspect the host.

| `id_layout` | Table format | Extra fields in `x86_cpu` |
| --- | --- | --- |
| `legacy` | Stops at five zero match fields | None |
| `flags` | Stops when bit 0 of `flags` is clear | None |
| `typed` | Adds the CPU type after `flags` | `cpu_type` (byte), `hybrid` (boolean) |
| `platform` | Adds a platform mask before the CPU type | Both above and `platform_id` (0–7) |

Hybrid CPUs pass the type test. Otherwise a nonzero type requires a matching
Intel or AMD type. A nonzero platform mask selects the bit for `platform_id`.
The supervisor checks at most 4096 entries, including the terminator, and
stops on unreadable match fields. It never follows `driver_data`.

On x86-64, `scripts/prepare_linux_kernel.py --driver-layouts` checks
the direct import and the paired kernel's `struct x86_cpu_id` in BTF.
It fills `id_layout` when omitted and rejects disagreements. Backports
can change the layout within a release series. On i386 or without BTF,
supply the layout explicitly.

### Initialize a reader-writer semaphore

For standalone modules using [`__init_rwsem`](https://github.com/torvalds/linux/blob/v6.12/kernel/locking/rwsem.c),
select the initializer's writes for the guest build. The `rwsem-O2.ko`
fixture checks the initialized fields and the surrounding bytes and
returns `0x2A` on i386, x86-64 and arm64.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_rwsem_init",
    "arguments": [0],
    "rwsem_layout": "list-osq"
  }
}
```

- `list-osq` clears the count, owner, optimistic spin queue tail and raw
  spinlock. Both links in `wait_list` point to the guest list head.
  This writes 24 bytes on i386 and 40 on LP64.
- `list-osq-clear-android` also clears the vendor word at offset 40 and
  two OEM words at offset 48. This writes 64 bytes and requires LP64.
  Use `"arguments": [1]` for this fixture.

With `--driver-layouts` the preparation script checks the import and,
on LP64, the paired kernel's BTF. For i386, add `--module-btf` to check
the 24-byte semaphore and its eight-byte list head against the module
types. Without that option the fixed i386 layout remains available
on kernels without BTF. A 64-byte type alone cannot tell
whether the initializer clears the Android fields. Check the target
function before selecting this option. The entire range must be
aligned and writable before any field changes. Debug locks, lockdep,
RT layouts and `first_waiter` are outside this model.

### Exercise a reader-writer semaphore

Load `I386-rwsem-O2.ko`, `X64-rwsem-O2.ko` or `AArch64-rwsem-O2.ko` as
`demo`. This fixture initializes the semaphore, takes nested reads,
checks failed and successful trylocks, then downgrades a write to a read.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_rwsem_cycle",
    "arguments": ["0x12345000", 0],
    "mutex_owner": "0x12345000",
    "rwsem_layout": "list-osq",
    "rwsem_reader_release": "retain"
  }
}
```

The successful run returns `0x2A`. Check `kernel_calls` for three
`down_write_trylock` calls, one `downgrade_write` and five `up_read` calls.
The second argument tells the fixture which owner word to expect.
For a build that clears the reader task on release, change it to `1` and
select `"rwsem_reader_release":"clear"`. Both choices leave the reader
flag set. `retain` keeps the task address. `clear` removes it on the
first release even with a nested read outstanding. Verify the target's
[`up_read`](https://github.com/torvalds/linux/blob/v6.18/kernel/locking/rwsem.c)
before choosing this option. The type layout alone cannot settle it.

Acquisition and release use `rwsem_layout` and `mutex_owner`.
Only `up_read` requires the release choice. The model accepts a single
task and idle queues. It handles `down_read`, `down_write`, both trylocks,
both killable forms, `down_read_interruptible`, `downgrade_write`,
`up_read` and `up_write`. A busy trylock returns zero. A blocking wait,
a nonempty queue or an inconsistent owner stops execution. The model
does not schedule waiters or deliver signals.

### Supply memory page counts

A standalone module can call [`si_meminfo`](https://github.com/torvalds/linux/blob/v7.0/mm/show_mem.c#L69-L80)
with a writable guest [`struct sysinfo`](https://github.com/torvalds/linux/blob/v7.0/include/uapi/linux/sysinfo.h).
Supply all six counts in **kernel pages**. They describe one observation.
They do not resize the guest heap or use host memory statistics.
Set `kernel_page_size` on arm64. On x86 the unit is 4096.
With `I386-memory-O2.ko`, `X64-memory-O2.ko` or `AArch64-memory-O2.ko`
the following example checks the fields and returns `0x2A`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_memory_pages",
    "kernel_page_size": 4096,
    "arguments": [4096, 0],
    "memory_pages": {
      "totalram": 1024, "freeram": 512, "sharedram": 6,
      "bufferram": 12, "totalhigh": 128, "freehigh": 64
    }
  }
}
```

`si_meminfo` writes only the six guest words and the 32-bit `mem_unit`.
Both ranges must be writable before the first write. Uptime, load averages,
swap, process counts and padding keep their previous bytes. The service
charges 28 bytes on i386 and 52 on x86-64 and arm64. Counts must fit a
guest unsigned long. Each count must fit in total RAM and free high memory
cannot exceed either free RAM or total high memory. Without `memory_pages`
the import stops execution. For a process syscall see [Linux process
observations](process-emulation.md).

### Query guest WMI GUIDs

A standalone module may call [`wmi_has_guid`](https://github.com/torvalds/linux/blob/v6.1/drivers/platform/x86/wmi.c#L621-L630)
against an explicit inventory. Supply up to 256 unique, hyphenated GUID
strings. Lookup ignores ASCII letter case. The report normalizes the
inventory to lowercase in sorted order. An empty list answers false.
Omitting the list stops the call. The `notifier-O2.ko` fixture also
references `pci_bus_type`, which only needs an address here.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_wmi_search",
    "arguments": [0],
    "import_kinds": {"pci_bus_type": "opaque"},
    "driver_policy": {
      "wmi_guids": ["1a2b3c4d-5e6f-4123-9abc-defabcdefab1"]
    }
  }
}
```

The fixture returns `0x2A`. This query reads guest memory only.
It does not evaluate firmware methods or deliver WMI events.

### Start with no PCI devices

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_pci_search",
    "arguments": [0],
    "import_kinds": {"pci_bus_type": "opaque"},
    "driver_policy": {"pci_devices": "none"}
  },
  "run": {"limits": {"instructions": 10000}}
}
```

Use `I386-notifier-O2.ko`, `X64-notifier-O2.ko` or `AArch64-notifier-O2.ko`.
This example returns `0x2A` after five empty searches. With `pci_devices` set
to `"none"`, `pci_get_device`, `pci_get_class`,
[`pci_get_base_class`](https://github.com/torvalds/linux/blob/v7.0/drivers/pci/search.c#L390-L417),
`pci_get_subsys` and
[`pci_get_domain_bus_and_slot`](https://github.com/torvalds/linux/blob/v6.12/drivers/pci/search.c#L214-L225)
return NULL for a new search. [`pci_dev_get(NULL)` and `pci_dev_put(NULL)`](https://github.com/torvalds/linux/blob/v6.12/drivers/pci/pci-driver.c#L1435-L1454)
leave reference counts unchanged. The former returns NULL. Supplying
a non-null device stops execution. A non-null `from` would
[transfer a reference](https://github.com/torvalds/linux/blob/v6.18/drivers/pci/search.c#L274-L315)
and stops execution. Omitting the option leaves the inventory unspecified.
The guest never enumerates the host.

### Walk an empty ACPI namespace

The `drivers-O2.ko` fixtures for i386, x86-64 and arm64 can replay an
[ACPI device walk](https://github.com/torvalds/linux/blob/v6.1/drivers/acpi/acpica/nsxfeval.c#L520-L572)
with no matches. `acpi_walk_namespace` requires device type 6, the root
handle, a positive depth and at least one executable callback. No callback
runs and the output slot is unchanged. Expect `0x2A`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_acpi_walk",
    "arguments": [0],
    "driver_policy": {"acpi_devices": "none"}
  },
  "run": {"limits": {"instructions": 10000}}
}
```

### Search an empty ACPI bus

With `acpi_devices` set to `"none"`, [the ACPI match helpers](https://github.com/torvalds/linux/blob/v7.0/drivers/acpi/utils.c#L899-L961)
find no devices. `acpi_dev_present` returns false.
`acpi_dev_get_first_match_dev` and `acpi_dev_get_next_match_dev`
return NULL. A non-null previous device would transfer a reference and
stops execution. The hardware ID must be readable through its first NUL
or [16 bytes](https://github.com/torvalds/linux/blob/v7.0/include/linux/mod_devicetable.h#L200-L203),
whichever comes first. With no candidates, the UID is never read.
The `drivers-O2.ko` example returns `0x2A` after three searches that
read 8, 8 and 16 bytes respectively.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_acpi_match",
    "arguments": [0],
    "driver_policy": {"acpi_devices": "none"}
  }
}
```

### Query an empty ACPI table list

Declare the table list independently of `acpi_devices`. With valid
arguments, [`acpi_get_table`](https://github.com/torvalds/linux/blob/v6.1/drivers/acpi/acpica/tbxface.c#L277) clears the output pointer and
returns `AE_NOT_FOUND` (5). `acpi_get_table_header` leaves the header
unchanged and returns 5. `acpi_get_table_by_index` clears the pointer
and returns `AE_BAD_PARAMETER` (`0x1001`). Missing required pointers
produce `AE_BAD_PARAMETER` before any output write. Only a null pointer
can be released with `acpi_put_table` in this model.

`acpi_resources_enforced` supplies the boolean returned by
`acpi_resources_are_enforced`. The `drivers-O2.ko` example checks both
the output words and the status codes. It returns `0x2A`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_acpi_tables",
    "arguments": [0],
    "driver_policy": {"acpi_tables": "none", "acpi_resources_enforced": false}
  },
  "run": {"limits": {"instructions": 10000}}
}
```

### Query the selected ACPI backlight

Set `acpi_backlight.type` to the observed [selection](https://github.com/torvalds/linux/blob/v7.0/include/acpi/video.h#L40-L49).
Supported names are `none`, `video`, `vendor`, `native`, `nvidia-wmi-ec`,
`apple-gmux` and `dell-uart`. Choose a value defined by the target kernel.
`acpi_video_get_backlight_type()` returns this value. The two-argument
`__acpi_video_get_backlight_type(false, out)` also writes one byte if
`out` is non-null. Supply `auto_detect` in that case. A true first
argument would register a native backlight and stops execution.
The `drivers-O2.ko` example returns `0x2A`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_backlight",
    "arguments": [1],
    "driver_policy": {"acpi_backlight": {"type": "vendor", "auto_detect": false}}
  },
  "run": {"limits": {"instructions": 10000}}
}
```

### Flush an idle external workqueue

Use `idle_workqueues` for borrowed queues that have no pending work.
Supply distinct nonzero, unmapped, 8-byte aligned handles. To model a
queue stored in an imported pointer variable, place the same value in its
`import_data` bytes using the target pointer width. `drain_workqueue`,
`__flush_workqueue` and `flush_workqueue` accept these handles. The
`drivers-O2.ko` fixture calls each once and returns `0x2A` on i386,
x86-64 and arm64.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_idle_queue",
    "arguments": [0],
    "driver_policy": {"idle_workqueues": ["0x4B000000"]}
  },
  "run": {"limits": {"instructions": 10000}}
}
```

### Drain an idle CXL bus workqueue

When [`cxl_bus_drain`](https://github.com/torvalds/linux/blob/v7.0/drivers/cxl/core/port.c#L2159) is an import, set `cxl_bus_wq` to a
handle in `idle_workqueues`. Pending work on that queue stops the call.
The `drivers-O2.ko` example schedules one item, cancels it and then
drains the queue. Expect `0x2A` and zero pending items. When the CXL
core is a linked module, its guest code runs instead of this helper.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_idle_queue",
    "arguments": [8],
    "driver_policy": {"idle_workqueues": ["0x4B000000"], "cxl_bus_wq": "0x4B000000"},
    "deferred_work": [{"work": "task", "function": "worker", "queue": "0x4B000000", "cpu": 32}]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

### Observe a bus notifier

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_observer",
    "arguments": [0],
    "import_kinds": {"pci_bus_type": "opaque"},
    "driver_registrations": [
      {"bus_notifier": "observer", "bus_symbol": "pci_bus_type",
       "callback": "changed", "errno": 0}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

The guest registers and removes one [bus notifier](https://github.com/torvalds/linux/blob/v6.18/drivers/base/bus.c#L909-L933)
on an otherwise empty chain. The result is `0x2A`. `bus_symbol` identifies
an opaque or data import. The writable
[notifier_block](https://github.com/torvalds/linux/blob/v6.18/include/linux/notifier.h#L51-L55)
must contain the declared module function and a null `next` on both calls.
The report gives `bus_address` and `callback_address`. The callback is never
invoked. `--driver-layouts` checks the direct registration import and uses
the fixed 12-byte i386 layout or the BTF-verified 24-byte LP64 layout.
It can derive an omitted callback from a static relocation. On LP64
this can be combined with CPU hotplug
and platform registrations as in the [DWC PMU](https://github.com/torvalds/linux/blob/v6.18/drivers/perf/dwc_pcie_pmu.c#L771-L822).

### Register an ACPI bus type

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_acpi_glue",
    "arguments": [0],
    "driver_registrations": [{"acpi_bus_type": "guest_acpi_bus", "errno": 0}]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

The `drivers-O2.ko` fixture registers a module object with
[register_acpi_bus_type](https://github.com/torvalds/linux/blob/v6.18/drivers/acpi/glue.c#L29-L55)
and removes it with `unregister_acpi_bus_type`. It returns `0x2A`.
`acpi_bus_type` tracks this object independently of an ACPI driver.
Registration does not walk firmware tables or call a matching function.

### Copy between module and user buffers

Load `I386-user_buffer-O2.ko`, `X64-user_buffer-O2.ko` or
`AArch64-user_buffer-O2.ko` as `demo`. This driver reads a file in two
steps, copies data back into kernel memory, then makes short copies at
the page boundary. After `run`, `return_value` is `0x2A`. Read six bytes
at `0x68000000` to see `45 52 4e 45 4c 06`. The last byte came from the
original page.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_user_buffer",
    "arguments": ["0x68000000", 4096],
    "user_buffer": {"size": 4096, "bytes_hex": "010203040506"}
  }
}
```

For modules without `kernel_id`, `user_buffer` maps a read/write guest
range at `0x68000000`. Its `size` must be a multiple of 4096 from 4 KiB
through 64 MiB and must fit within `memory_limit` along with other mappings.
The optional `bytes_hex` initializes a prefix. Other bytes start at zero.
For a user pointer, only the prefix inside this range is accessible.
A pointer starting outside the range transfers no bytes, even if it
points to mapped kernel RAM. The model uses the mapped prefix
deterministically and does not emulate a process page-fault handler.

- The [file helpers](https://github.com/torvalds/linux/blob/v6.12/fs/libfs.c#L1044-L1124)
  `simple_read_from_buffer` and `simple_write_to_buffer` advance a signed
  64-bit file offset by the bytes actually copied, including on i386.
  A negative position returns `-EINVAL`. End of file returns zero.
  A user fault with no progress returns `-EFAULT`. Kernel-to-kernel
  `memory_read_from_buffer` does not require `user_buffer`.
- [User copies](https://github.com/torvalds/linux/blob/v6.12/include/linux/uaccess.h#L74-L105)
  return the number of **uncopied** bytes. `copy_from_user`,
  `_copy_from_user` and the copy inside `simple_write_to_buffer` clear
  the unfilled tail in kernel memory. `__copy_from_user` and arm64
  `__arch_copy_from_user` leave it unchanged. Outgoing copies support
  `copy_to_user`, `_copy_to_user`, `__copy_to_user` and arm64
  `__arch_copy_to_user`.
- `user_buffer` in the report counts transferred bytes as `to_user` and
  `from_user`, padding as `zero_filled` and incomplete user copies as
  `faults`. The example produces 7, 11, 6 and 5 respectively. An
  inaccessible kernel buffer or position stops execution without
  publishing a partial output or advancing the counters.

### Supply bytes for random helpers

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_random_stream",
    "arguments": [0],
    "random_bytes_hex": "0102830405060708098a0b0c0d0e0f101192"
  },
  "run": {"limits": {"instructions": 10000}}
}
```

The `drivers-O2.ko` fixture returns `0x2A` on i386, x86-64 and arm64.
On i386 the `get_random_u64` helper returns the high word in EDX and the
low word in EAX. This does not change the single-word result of a guest
invocation. Supply 1–65,536 bytes in hex
to a standalone module. One stream per instance feeds
[get_random_bytes and the u8, u16, u32 and u64 helpers](https://github.com/torvalds/linux/blob/v6.18/include/linux/random.h#L34-L38)
in call order. Integers are little-endian. The buffer form uses a
`size_t` length. A short stream or unwritable destination stops before
consuming that request. `random_bytes` reports `size` and `consumed` in
bytes. These are reproducible test inputs. The environment never draws
from the host random source. One use is checking the generation number
set by [Thunderbolt domain initialization](https://github.com/torvalds/linux/blob/v6.18/drivers/thunderbolt/xdomain.c#L2414-L2438).

### Destroy an empty IDR

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_idr_cleanup",
    "arguments": [0, 28],
    "spinlock_layout": "qspinlock",
    "xarray_mark_shift": 28
  },
  "run": {"limits": {"instructions": 10000}}
}
```

[`idr_destroy`](https://github.com/torvalds/linux/blob/v6.12/lib/radix-tree.c#L1463-L1470)
accepts a writable 24-byte [LP64 IDR](https://github.com/torvalds/linux/blob/v6.12/include/linux/idr.h#L18-L31)
with an idle lock, the free mark and an empty root. It preserves the
ID base and cursor. The fixture returns `0x2A`. The value 28 belongs
to this example. Check the target's mark bit as described below.

### Search an empty XArray

[`xa_find` and `xa_find_after`](https://github.com/torvalds/linux/blob/v7.0/lib/xarray.c#L2059-L2120)
accept the same empty root as `xa_destroy`. Searches require read
access only. The index points to a guest word. A miss returns null
and leaves that word unchanged, including at the largest possible index.
Select mark 0, 1, 2 or `XA_PRESENT` (8). The `drivers-O2.ko` example
checks both searches on i386, x86-64 and arm64.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_array_search",
    "arguments": [0, 27],
    "spinlock_layout": "qspinlock",
    "xarray_mark_shift": 27
  }
}
```

### Set up an idle network interface

Load `X64-netdevice-O2.ko` or `AArch64-netdevice-O2.ko` as `demo`. The
module's own setup function calls `ether_setup` and `dev_addr_mod`, then
checks the address and its shadow. The caller holds RTNL while naming
and registering `nd3`, releases the lock and unregisters the device.
The function returns 42. Look for `phase: freed`, `address_hex: 123456789ABC`
and two frees in the heap report.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_interface",
    "arguments": [0],
    "import_data": {"init_net": {"size": 4096}},
    "import_kinds": {"eth_mac_addr": "opaque", "eth_validate_addr": "opaque"},
    "heap": {"size": 4096, "fill": 165},
    "driver_registrations": [{
      "net_device": "nd%d", "unit": 3, "ifindex": 7, "errno": 0,
      "setup": "configure", "ops": "methods", "start_xmit": "transmit",
      "header_ops": "0x4d00e000",
      "layout": {
        "size": 512, "ops_size": 96, "name": 0, "flags": 16,
        "priv_flags": 24, "netdev_ops": 32, "ifindex": 40,
        "hard_header_len": 44, "mtu": 20, "min_mtu": 48, "max_mtu": 52,
        "type": 46, "min_header_len": 56, "name_assign_type": 57,
        "header_ops": 64, "addr_len": 58, "dev_addr": 72, "broadcast": 80,
        "num_tx_queues": 112, "real_num_tx_queues": 116, "num_rx_queues": 120,
        "real_num_rx_queues": 124, "tx_queue_len": 128, "reg_state": 59,
        "needs_free_netdev": 60, "priv_destructor": 136, "nd_net": 144,
        "dev_addr_shadow": 152
      }
    }]
  }
}
```

For the unlocked `register_netdev` wrapper, set the argument to 1.
For a registration failure, use argument 2, set `errno` to 19 and omit
`ifindex`. The guest then calls `free_netdev`. The record keeps the
failed status and the release order.

For a real module, omit `layout` and `start_xmit` and use
`prepare_linux_kernel.py --driver-layouts` with the matching kernel.
It checks the BTF types and derives `ndo_start_xmit` from the module's
relocations. The layout above belongs to the fixture only. The outer
`header_ops` is an opaque, aligned, unmapped guest handle. The value
inside `layout` is a byte offset.

This models one idle LP64 device in `init_net` with no private tail,
one transmit queue, one receive queue and automatic release. The setup
callback must install the operations and set `needs_free_netdev` before
`ether_setup`. It can select Ethernet or radiotap and supply a six-byte
unicast address. The operations table may contain only the transmit
function and the two declared Ethernet helpers. These pointers are
checked without executing them. Device notifications, traffic and host
interfaces are outside this model.

### Run network namespace callbacks

Load `X64-pernet-O2.ko` or `AArch64-pernet-O2.ko` as `demo`. This
fixture checks a zeroed private slot inside its own initializer, stores
a value, reads it back in the exit callback and returns 42. Use argument
1 to exercise an init error and verify that exit was skipped.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_pernet",
    "arguments": [0],
    "import_data": {"init_net": {"size": 4096, "writable": true}},
    "heap": {"size": 4096, "fill": 165},
    "spinlock_layout": "qspinlock",
    "xarray_mark_shift": 27,
    "driver_registrations": [
      {"pernet_device": "devices", "init": "start_net", "exit": "stop_net",
       "id_symbol": "net_id", "id": 3, "private_size": 32, "gen_offset": 96}
    ]
  }
}
```

For private data, use one `pernet_device` or `pernet_subsys` record with a writable
`init_net` page. The [registration sequence](https://github.com/torvalds/linux/blob/v6.1/net/core/net_namespace.c#L1069-L1173)
runs the module's own `init` and `exit` in the guest. The module must
supply both functions, a 64- or 72-byte LP64 operations object and a
zeroed 32-bit ID variable. Leave pre-exit and batch functions null.
The registry models one namespace. Supply an assigned ID from 3 to
511 and 1 to 65536 bytes of private storage matching the module.
The [generic slot](https://github.com/torvalds/linux/blob/v6.1/include/net/netns/generic.h#L25-L46)
and list head use a separate allocation. Both allocations are released
on init failure or after exit. The model restores the original null
`init_net.gen` and retains the assigned ID in the module.

`gen_offset` is the byte offset of `net.gen` within the supplied page.
The value 96 belongs to this fixture. For a real kernel,
`--driver-layouts` checks the nested BTF layout, obtains the offset
and resolves `init`, `exit` and `id_symbol` from the module's
relocations. Conflicting names, callbacks or offsets fail validation.
The callbacks can use ordinary helpers, including the inline ID
allocator below. No new namespaces are created and no other network
namespace callbacks run concurrently.

When the initializer uses the imported `init_net` directly, omit
`id_symbol`, `id`, `private_size` and `gen_offset` together. The
[pernet initializer](https://github.com/torvalds/linux/blob/v6.12/net/core/net_namespace.c#L113-L140)
can run without a private slot. The fixture's `guest_shared_net` uses
`pernet_device` named `shared` with `start_shared` and `stop_shared`.
It needs the same writable page and 16 bytes of heap for the list head.

### Create a network namespace proc directory

Load `X64-procnet-O2.ko` or `AArch64-procnet-O2.ko` as `demo`.
The guest receives a zeroed namespace with the supplied `proc_net`
parent at byte 248. Its initializer stores the directory handle in
the final word. Exit checks the same pointer and removes the directory
before the namespace is released. The fixture returns 42.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_procnet",
    "arguments": [0],
    "heap": {"size": 16384, "fill": 165},
    "driver_registrations": [
      {"pernet_subsys": "spaces", "init": "start", "exit": "stop",
       "net_size": 4480, "proc_net_offset": 248},
      {"proc_net_mkdir": "demo", "parent": "0x48001000", "directory": "0x48002000"}
    ]
  }
}
```

Use this LP64 form when a module gets the namespace through its two
callbacks, with no `init_net` import or private ID. Place one
`proc_net_mkdir` record directly after `pernet_subsys` or `pernet_device`.
Supply nonzero `parent` and a distinct `directory`, or use `directory: 0`
for a failed creation. The handles are unmapped. For this fixture use
argument 1 with the zero handle. Arguments 2 and 3 test init failure
before creation and after removal respectively. Neither invokes exit.

For real modules, `--driver-layouts` obtains `net_size` and
`proc_net_offset` from the matching `struct net` in BTF. The size
must be a multiple of eight, at most 65536 bytes. Reserve heap space
for its power-of-two allocation and a separate 16-byte list head.
The executor checks the five arguments of the inlined
[proc_net_mkdir](https://github.com/torvalds/linux/blob/v6.12/include/linux/proc_fs.h#L209-L213)
call to `_proc_mkdir`, including mode zero, the callback namespace and
`force_lookup` set to true. A successful directory must be removed
by name under the same parent before failed init or exit returns.
No host directory is created. Other namespace members start at zero.
This example does not populate device lists, create files or run readers.

### Track network proc files and a namespace timer

Use the same `procnet` fixture with argument 13. Its initializer creates
two files and arms a timer. On exit the module removes `reset`, `stats`
and the directory, then deletes the timer. A return value of 42 indicates
that both callbacks observed the expected values.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_procnet",
    "arguments": [13],
    "heap": {"size": 16384, "fill": 165},
    "jiffies": 1003,
    "tick_hz": 250,
    "module_timers": {
      "size": 40,
      "poison_delta": 0,
      "items": [{"pernet_offset": 4328, "function": "update", "initial": "zero"}]
    },
    "driver_registrations": [
      {"pernet_subsys": "spaces", "init": "start", "exit": "stop",
       "net_size": 4480, "proc_net_offset": 248},
      {"proc_net_mkdir": "demo", "parent": "0x48001000", "directory": "0x48002000"},
      {"proc_create_net_single": "stats", "parent": "0x48002000",
       "mode": 420, "show": "show_stats", "data": 0, "file": "0x48003000"},
      {"proc_create_net_single": "reset", "parent": "0x48002000",
       "mode": 292, "show": "show_reset", "data": 3, "file": "0x48004000"}
    ]
  }
}
```

- Put [`proc_create_net_single`](https://github.com/torvalds/linux/blob/v6.12/fs/proc/proc_net.c#L198-L212)
  entries immediately after the network directory, in call order.
  The parent must be that directory's nonzero handle. Supply a literal
  component, permission bits (420 is octal 0644), a module function
  symbol and the observed data value. The runtime compares all five
  arguments. `file` is a distinct unmapped handle, or zero on failure.
  The guest must remove each successful file by name before the directory.
  No host file is opened and `show` is never called.
- One LP64 `module_timers` item may use `pernet_offset` in place of
  `timer`. Give a positive, 8-byte-aligned offset in the zeroed namespace.
  The complete 40- or 56-byte object must fit and stay clear of the
  `proc_net` pointer. The callback belongs to the module that owns
  the namespace. The timer attaches during registration. A pending
  timer or damaged links prevent namespace release. After release,
  `attached` is false and `address` is zero. The last expiry remains
  available for inspection. No time elapses and the timer never fires.
- In a preparation file with `--driver-layouts`, use
  `"pernet_member":"can.stattimer"` for the
  [CAN statistics timer](https://github.com/torvalds/linux/blob/v6.12/net/can/af_can.c#L741-L786).
  The script resolves a direct `struct net` member or a timer inside
  one embedded structure. It checks both member layouts against BTF
  and writes `pernet_offset`. An explicit offset must agree. Use the
  actual function symbol, such as `can_stat_update`. A split module
  BTF needs the matching kernel and `--module-btf`.
- To test a failed first file, use argument 14, set the first `file`
  to zero and set the timer size to 56. With argument 15 and the original
  fields, init removes both files, cancels the timer and returns -12.
  Neither case leaves a live allocation.

### Run an exit-only namespace callback in a dependency

Save this example as `netns.json`. Build `NeverDLinuxKernelFixtures`
and use a matching pair of `X64` or `AArch64` modules. The main module
and `mac` deliberately have callbacks with identical names.

```json
{
  "environment": {
    "kind": "linux-kernel", "module_id": "core", "symbol": "init_module",
    "cleanup": true, "cpu": {"backend": "unicorn"},
    "dependency_ids": ["mac"], "dependency_lifecycle": ["mac"],
    "share_imports": true, "heap": {"size": 4096, "fill": 165},
    "import_data": {"init_net": {"size": 4096, "writable": true}},
    "driver_policy": {"network_devices": "none"},
    "driver_registrations": [
      {"dependency_id": "mac", "pernet_device": "namespaces", "exit": "depart"},
      {"dependency_id": "mac", "class": "device_class", "errno": 0},
      {"dependency_id": "mac", "netdevice_notifier": "listener",
       "callback": "observe", "errno": 0},
      {"dependency_id": "mac", "genl_family": "family", "name": "net_sample",
       "version": 1, "module_offset": 96, "id": 37, "errno": 0}
    ]
  },
  "run": {"instruction_quantum": 1}
}
```

```sh
fixtures=build/unittests/emulation/kernel-fixtures
python3 scripts/trace_linux_driver.py --library build/bin/libneverd.so \
  --options netns.json --import-provider "mac=$fixtures/X64-netns-O2.ko" \
  "$fixtures/X64-netns_user-O2.ko"
```

At the five stops, the active count goes from 0 to 4, stays at 4
through primary cleanup and returns to 0 after dependency cleanup.
Look for release orders 4, 3, 2, 1 and `rtnl_pairs: "0x1"` in the
final records. The primary cleanup writes 41 to `init_net`. The
dependency's `depart` increments that word to 42.

Use this form for an LP64 `pernet_device` or `pernet_subsys` object
with only an `exit` callback, like the
[802.15.4 registration](https://github.com/torvalds/linux/blob/v6.12/net/ieee802154/core.c#L328-L387).
Omit `init`, `id_symbol`, `id`, `private_size` and `gen_offset` together.
The other callbacks, ID pointer and size must be zero. The guest needs
a writable `init_net` and 16 bytes of heap for the list head.
[Registration](https://github.com/torvalds/linux/blob/v6.12/net/core/net_namespace.c#L113-L132)
leaves `net.gen` untouched. Unregister unlinks the object before
[calling exit](https://github.com/torvalds/linux/blob/v6.12/net/core/net_namespace.c#L156-L176).
Only a pernet exit callback with `driver_policy.network_devices` set
to `none` can use the modeled `rtnl_lock` and `rtnl_unlock` pair.
Nested locks, unmatched unlocks and returning while locked stop the run.
The model has one namespace and no network devices. It does not send
packets or dispatch notifier events.

For a real module, pass `--driver-layouts` and the corresponding
`--import-provider` files. The preparer checks the operations layout
and relocations against the selected provider. The family offset
and ID above are values for this fixture.

### Track bottom halves on arm64

Bind `AArch64-softirq-O2.ko` as `demo`. The guest disables bottom
halves twice, once inline, then enables them twice. It returns 42 after
checking the original preemption state.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_bh",
    "arguments": [0, 8],
    "current_task": {"size": 4096, "bytes_hex": "00000000000000000000000001000000"},
    "driver_policy": {
      "need_resched": false,
      "softirqs": {"pending": 0, "preempt_count_offset": 8}
    }
  }
}
```

For real modules use `--current-task` to derive the [arm64 counter](https://github.com/torvalds/linux/blob/v6.1/arch/arm64/include/asm/thread_info.h#L21-L38)
offset (8 or 16) and set the idle reschedule word. Both of these
bottom-half examples require non-RT process context, no pending
softirq and no reschedule request. The [enable helper](https://github.com/torvalds/linux/blob/v6.1/kernel/softirq.c#L347-L379)
and `__local_bh_disable_ip` accept the disable step `0x200`. An
underflow, overflow, other preemption state or task switch stops the
call. Only calls through the helper gates contribute to `enables` and
`disables`. These counters do not count inline instructions.

### Track bottom halves on i386 and x86-64

Bind `I386-softirq-O2.ko` or `X64-softirq-O2.ko` as `demo`. Each runs the
same nesting check and returns 42.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_bh",
    "arguments": [0, 0],
    "per_cpu": {"size": 4096, "bytes_hex": "000000000000000000000080"},
    "import_data": {"__preempt_count": {"size": 4, "per_cpu_offset": 8}},
    "driver_policy": {"need_resched": false, "softirqs": {"pending": 0}}
  }
}
```

The [x86 counter](https://github.com/torvalds/linux/blob/v6.1/arch/x86/include/asm/preempt.h#L8-L25)
is a four-byte `__preempt_count` in `per_cpu`. The guest reads this slot
relative to FS on i386 or GS on x86-64. This
fixture places it at offset 8 with bit 31 set. The report includes
the effective guest address and the two helper call counts.

### Combine bottom-half masking with spin and reader/writer locks

Bind `I386-softirq-O2.ko` or `X64-softirq-O2.ko` as `demo`.
The guest takes nested locks, tries a busy lock, then releases the
locks. It returns 42 after checking the lock words and the counter.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_bh_locks",
    "arguments": [513, 8],
    "per_cpu": {"size": 4096, "bytes_hex": "000000000000000000000080"},
    "import_data": {"__preempt_count": {"size": 4, "per_cpu_offset": 8}},
    "driver_policy": {
      "need_resched": false,
      "softirqs": {"pending": 0, "lock_offset": 513}
    },
    "spinlock_layout": "qspinlock",
    "rwlock_layout": "qrwlock"
  }
}
```

Match [SOFTIRQ_LOCK_OFFSET](https://github.com/torvalds/linux/blob/v6.12/include/linux/preempt.h#L155-L163)
to the module build. Set `lock_offset` to 513 with `CONFIG_PREEMPT_COUNT=y`
or 512 without it. The guest argument 513 in this example is the same
value. On arm64 use the `current_task` and `preempt_count_offset`
settings above in place of `per_cpu` and `import_data`. When an x86
module has no `__preempt_count` import, declare the four-byte counter
in `softirqs.per_cpu_offset` within `per_cpu` instead. Reserve a separate
slot for it.

This enables the [spin](https://github.com/torvalds/linux/blob/v6.12/include/linux/spinlock_api_smp.h#L114-L165)
and [reader/writer](https://github.com/torvalds/linux/blob/v6.12/include/linux/rwlock_api_smp.h)
`_raw_*_lock_bh` and `_raw_*_unlock_bh` imports for the selected layouts.
The model updates the lock and the counter together. A busy
`_raw_spin_trylock_bh` returns zero with both unchanged and records a
disable and an enable. Counters in the report cover modeled calls only.
Use the guest counter for inline operations. Pending softirqs, rescheduling
and RT layouts are unsupported.

### Read a device's driver, bus or class name

Bind `X64-device_names-O2.ko` as `demo`. This standalone module checks
which name the helper selects and returns 42.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_driver_name",
    "arguments": [0],
    "device_name_layout": {"driver": 16, "bus": 8, "class": 24}
  }
}
```

The offsets are byte positions of three distinct, pointer-aligned
members of `struct device`. These example values match the fixture.
For `I386-device_names-O2.ko` use 8, 4 and 12 respectively. For a real
module set `device_name_layout` to `"btf"` in the options file and
run `prepare_linux_kernel.py` with `--driver-layouts`. It checks for a
direct import and verifies each pointer type and the initial
`const char *name` field in each owner. If BTF is unavailable, supply
the three offsets from the matching build and omit `--driver-layouts`.

[Linux's `dev_driver_string`](https://github.com/torvalds/linux/blob/v6.12/drivers/base/core.c#L2249-L2267)
selects the first present owner in driver, bus, class order. The service
returns that owner's guest name pointer, even if null. When all three
owners are absent, it returns a stable pointer to a read-only empty
string. It reads only the selected path. Keep the device, owners and
names in guest memory while using the result. No registration or
driver binding takes place.

### Allocate and reuse small IDs

Bind `I386-ida-O2.ko`, `X64-ida-O2.ko` or `AArch64-ida-O2.ko` as `demo`.
The fixture fills the inclusive range 2 to 3, checks `-ENOSPC`,
reuses 2 after freeing it and verifies the highest inline ID in
a second allocator. It returns 42.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_ids",
    "arguments": [0],
    "spinlock_layout": "qspinlock",
    "xarray_mark_shift": 27
  }
}
```

[`ida_alloc_range` and `ida_free`](https://github.com/torvalds/linux/blob/v6.1/lib/idr.c#L345-L501)
update the tagged value at offset 8 in the guest's IDA. IDs 0 through
30 fit on i386, 0 through 62 on x86-64 and arm64. The first free ID
must fit here. A wider upper bound is fine. If the requested range is
exhausted, the guest gets `-ENOSPC`. If allocation would need a bitmap
or node, execution stops. Freeing an unallocated nonnegative ID also
stops. `ida_destroy` clears the inline value, leaving the lock and flags
intact. Use the target's mark shift as described below.

### Check an empty ID allocator or XArray

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_array_cleanup",
    "arguments": [0, 27],
    "spinlock_layout": "qspinlock",
    "xarray_mark_shift": 27
  },
  "run": {"limits": {"instructions": 10000}}
}
```

The fixture calls [`ida_destroy`](https://github.com/torvalds/linux/blob/v6.1/lib/idr.c#L513) and returns `0x2A`. Use
`"arguments": [2, 27]` for [`xa_destroy`](https://github.com/torvalds/linux/blob/v6.12/lib/xarray.c#L2108). Both examples use
a writable, initialized guest object with an unlocked four-byte
qspinlock, flags at offset 4 and a null head at offset 8. `xa_destroy`
requires an empty array. IDAs can also contain an inline value as
described above. A held lock, unexpected flags or a node pointer stops
execution.

Set `xarray_mark_shift` from the target's [mark definition](https://github.com/torvalds/linux/blob/v6.12/include/linux/xarray.h#L252-L262)
and build options. Values from 5 through 29 leave room for the control
bits and all three marks. The example value 27 is build-specific.
`--driver-layouts` checks the BTF fields and spinlock type when the
shift is supplied. BTF field offsets alone cannot determine a macro.

If a module contains an initialized [IDA](https://github.com/torvalds/linux/blob/v6.12/include/linux/idr.h#L230-L234),
[IDR](https://github.com/torvalds/linux/blob/v6.12/include/linux/idr.h#L32-L36) or
allocating XArray, name its root in the module to recover the shift.
This example assumes your GNSS options already specify the planned
registrations and heap.

```sh
python3 scripts/prepare_linux_kernel.py --neverd build/bin/neverd \
  --kernel "$KERNEL" --xarray-root gnss_minors \
  --options gnss-base.json gnss.ko > gnss.json
```

`--xarray-root` enables `--driver-layouts`. Repeat it to require agreement
across roots. The command requires unique, writable, file-backed storage.
On i386, specify `"spinlock_layout":"qspinlock"` explicitly. The IDA or
XArray occupies 12 bytes and the IDR 20. On x86-64 and arm64, the sizes
are 16 and 24 bytes. A zero lock and head, the allocation
flags and one unambiguous free mark are required. IDR also requires
a zero next ID. The check uses `relocs --json`, where `section` names
the relocation table, `target_section` comes from ELF `sh_info` and
`addr` is the offset within that target. Relocations that may touch the
root are rejected. A root initialized only at runtime or a policy with
no free mark still requires a build-specific shift.

### Check whether rescheduling is needed

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_reschedule",
    "driver_policy": {"need_resched": false}
  },
  "run": {"limits": {"instructions": 10000}}
}
```

This explicit policy returns zero from `__cond_resched` and the
i386 and x86-64 [dynamic call targets](https://github.com/torvalds/linux/blob/v6.1/kernel/sched/core.c#L7945-L7966) `__SCT__cond_resched` and
`__SCT__might_resched`. The fixture returns `0x2A`. Omit the policy to
stop at the first such call. A request to switch tasks is unsupported.
`flush_workqueue`, [`__flush_workqueue`](https://github.com/torvalds/linux/blob/v6.12/kernel/workqueue.c#L3647)
and [`drain_workqueue`](https://github.com/torvalds/linux/blob/v6.1/kernel/workqueue.c#L2759-L2808)
return only for a live declared queue with no pending work. Pending work
stops the run and remains queued. All three calls leave the queue live.

### Register protocol handlers and run header setup

Use the `protocol-O2.ko` fixture for either architecture.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_header",
    "arguments": [0],
    "random_bytes_hex": "F0",
    "driver_registrations": [
      {"lowpan_nhc": "old_header", "next_header": 17, "id_setup": "setup_id", "errno": 0}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

The [older 6LoWPAN interface](https://github.com/torvalds/linux/blob/v5.15/net/6lowpan/nhc.c#L181-L213)
calls the module's ID initializer during registration. The 96-byte LP64
object must point to the named function and two distinct writable bytes
for the ID and mask. The gate verifies the next-header byte and a length
of one. The callback runs on the guest CPU within the same instruction
budget. Its helper calls can consume declared input. The report includes
`id_setup_address` and sets `setup_returned` only after return. An
interrupted callback leaves registration pending. The example returns 42.
To exercise the [newer interface](https://github.com/torvalds/linux/blob/v6.12/net/6lowpan/nhc.c#L133-L158),
pass `[1]`, select `"lowpan_nhc":"header"` and omit `id_setup`. This
48-byte layout stores the ID directly.

Use `"ppp_compressor":"ppp_deflate","protocol":26` for the primary
[PPP deflate registration](https://github.com/torvalds/linux/blob/v6.12/drivers/net/ppp/ppp_deflate.c#L570-L591).
Its draft variant requires a separate record with protocol 24. A
`tty_ldisc` record names the [line discipline](https://github.com/torvalds/linux/blob/v6.12/include/linux/tty_ldisc.h)
and gives its `number`. A `sock_diag` record gives the handler and
`family`. NeverD reads each selector from guest memory and checks owner
fields in the supported compressor and diagnostic layouts. Active
selectors must be unique within their kind. `rtnl_link` and `rate_control`
require the operations object and `errno`. These calls track registration
and removal only. They do not send packets or open sockets.

### Register power management notifiers

The [system PM chain](https://github.com/torvalds/linux/blob/v6.1/kernel/power/main.c#L69-L78)
and [CPU PM chain](https://github.com/torvalds/linux/blob/v6.1/kernel/cpu_pm.c#L64-L91)
each accept one active guest `notifier_block`. At registration and removal
the callback must match the named guest function and `next` must be null.
`--driver-layouts` can recover a missing static callback from a relocation.
The model observes the two lifetimes without suspending a CPU or sending
power events. The two blocks can name the same callback.

Use `I386-modrequest-O2.ko`, `X64-modrequest-O2.ko` or
`AArch64-modrequest-O2.ko` as `demo`. The guest registers both blocks,
calls the two-argument AMBA entry point and unwinds, returning `0x2A`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_power_notifiers",
    "arguments": [0],
    "driver_registrations": [
      {"pm_notifier":"suspend_nb","callback":"power_event","errno":0},
      {"cpu_pm_notifier":"cpu_nb","callback":"power_event","errno":0},
      {"bus":"amba","driver":"monitor","errno":0}
    ]
  }
}
```

### Register a Netlink notifier

Use `I386-notifier-O2.ko`, `X64-notifier-O2.ko` or `AArch64-notifier-O2.ko`
as `demo`. The module registers and removes one notifier, then returns
42. Another entry in this fixture references `pci_bus_type`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_netlink",
    "arguments": [0],
    "import_kinds": {"pci_bus_type": "opaque"},
    "driver_registrations": [
      {"netlink_notifier": "observer", "callback": "changed", "errno": 0}
    ]
  }
}
```

The [Netlink registration pair](https://github.com/torvalds/linux/blob/v6.1/net/netlink/af_netlink.c#L2629-L2638)
uses a separate blocking notifier chain. Registration and removal check
the relocated `notifier_block`, the executable callback and a null
`next`. `--driver-layouts` can derive the callback. No Netlink messages
or host notifications are delivered.

### Register a network device notifier

[Network device notifier registration](https://github.com/torvalds/linux/blob/v6.12/net/core/dev.c#L1661-L1730)
can replay existing devices. Set `driver_policy.network_devices` to `none`
to register one observer on an empty chain. The model checks its module
callback and null next pointer on both registration and removal. There is
no event delivery or query to host network interfaces.
A [`notifier_block`](https://github.com/torvalds/linux/blob/v6.12/include/linux/notifier.h#L51-L55)
uses 12 bytes on i386 and 24 bytes on x86-64 and arm64. The i386 layout
can be prepared with `--driver-layouts` using the ELF relocation at byte
zero. Bind the matching `modrequest-O2.ko` fixture as `demo`. This example
uses priority 17 and returns `0x2A`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_netdev_notifier",
    "arguments": [0],
    "driver_policy": {"network_devices": "none"},
    "driver_registrations": [
      {"netdevice_notifier":"net_observer","callback":"network_event","errno":0}
    ]
  }
}
```

### Register IPv4 and IPv6 address notifiers

Bind the matching `modrequest-O2.ko` fixture as `demo`. This example
registers three distinct notifier blocks, then removes them in reverse
order. They can use the same callback. NeverD verifies each callback
and null `next` pointer on entry and removal. A second active block on
the same chain, or the same block on two chains, stops the run.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_address_notifiers",
    "arguments": [0],
    "driver_policy": {"network_devices": "none"},
    "driver_registrations": [
      {"netdevice_notifier":"net_observer","callback":"network_event","errno":0},
      {"inetaddr_notifier":"ipv4_observer","callback":"network_event","errno":0},
      {"inet6addr_notifier":"ipv6_observer","callback":"network_event","errno":0}
    ]
  }
}
```

The [IPv4](https://github.com/torvalds/linux/blob/v6.12/net/ipv4/devinet.c#L1404-L1414)
and [IPv6](https://github.com/torvalds/linux/blob/v6.12/net/ipv6/addrconf_core.c#L86-L96)
helpers register on separate chains without replaying existing devices.
To exercise just those two chains, use argument 7, remove the first
record and omit `driver_policy`. No packets, interface enumeration or
address change events are involved. `--driver-layouts` can resolve a
static callback from a relocation and the matching notifier layout.

### Allocate a platform device

Run `guest_platform` from `platform-O2.ko` on x86-64, arm64 or i386.
The guest allocates `sensor`, supplies two resources, adds the device,
then unregisters it and returns 42.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_platform",
    "arguments": [0],
    "driver_registrations": [
      {"platform_device":"sensor","id":-1,"device":"0x4B000000",
       "resources":"guest_resources","resource_count":2,
       "resource_errno":0,"add_errno":0}
    ]
  }
}
```

Use the exact name and numeric ID passed to `platform_device_alloc`.
The IDs −1 and −2 mean no ID and automatic assignment, respectively.
`device` is a unique, aligned, unmapped handle. Set it to 0 and omit
the resource and error fields to return NULL. For a call to
[`platform_device_add_resources`](https://github.com/torvalds/linux/blob/v7.0/drivers/base/platform.c#L597-L625),
supply the module's complete `struct resource` array symbol and element
count. The default element size is 64 bytes on LP64 and 32 on i386.
Use `"resource_size":96` for a matching Android layout with four extra
64-bit reserved fields, or `"resource_size":40` for i386 with 64-bit
resource addresses. Only a single copy attempt is supported. The report records
the array address and signed `resource_status`. To simulate a failed
copy, set `resource_errno` to 12. To fail the subsequent add, use
`add_errno` between 1 and 4095. `add_status` appears only if the guest
actually calls `platform_device_add`.

The guest can release a successfully added device with
[`platform_device_unregister`](https://github.com/torvalds/linux/blob/v7.0/drivers/base/platform.c#L774-L787)
or call `platform_device_del` followed by `platform_device_put`. Deletion
records `"deleted":true`. The allocation reference and any name mapping remain
live until the put. On add failure, call `platform_device_put` directly. Wrong handles, repeated adds and
unmatched releases stop execution. The opaque `device` handle has no
readable fields. Allocation alone performs no bus probe, I/O reservation
or host device access.

### Read a platform device name

Some drivers use `pdev->name` to label resources. Set `name_pointer` to
`true` and omit `device` to let the supervisor allocate a guest address.
This option is specific to `platform_device_alloc`. In `*-region-O2.ko`,
`guest_platform_name` reads the name, adds the device and unregisters it
before returning 42.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_platform_name",
    "arguments": [0],
    "import_kinds": {"ioport_resource": "opaque"},
    "driver_registrations": [
      {"platform_device": "sensor", "id": -1, "name_pointer": true}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

Each declared name counts 4096 bytes against `memory_limit`. The private
read-only page starts with the NUL-terminated name and ends with the
guest-width pointer to it. The rest is zero padding. The pointer occupies
the first field of the device at `device` in the report. The next page
stays unmapped. Reading any later device field or writing the name stops
execution. Both `platform_device_put` and `platform_device_unregister`
remove the page. The report retains `device` and `name_address` after
release for diagnostics.

### Read a platform device after registration

Use `platform-O2.ko` for the selected architecture. The fixture reads
two little-endian words, 161 and 43, after `platform_device_add`. It
unregisters the device and returns 42.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_added_view",
    "arguments": [0],
    "driver_registrations": [
      {"platform_device": "sensor", "id": 1, "added_prefix_hex": "a10000002b000000"}
    ]
  }
}
```

Supply only bytes known for this guest layout, in whole pointer-sized
units up to 4,096 bytes. `added_prefix_hex` excludes `device`, `name_pointer`
and injected failures during setup. A successful add exposes the bytes at the
end of a read-only page with an unmapped page immediately after it.
`platform_device_del` and `platform_device_unregister` revoke access.
The record retains `added_prefix_size` and `prefix_mapped`. There is no
implicit probe or synthesis of pointed-to data.

### Register a platform device from a descriptor

This example calls `guest_platform_full` in `platform-O2.ko` and
returns 42. It checks the name, ID, resource pointer and count in
[`platform_device_info`](https://github.com/torvalds/linux/blob/v7.0/include/linux/platform_device.h#L105-L123).
Leave the parent, firmware node, node reuse flag, data, data size, DMA
mask and properties empty. For a descriptor without resources, omit
`resources`, `resource_count` and `resource_size`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_platform_full",
    "arguments": [0],
    "driver_registrations": [
      {"platform_device_full":"sensor","id":-1,"device":"0x4B000000",
       "resources":"guest_resources","resource_count":2,"errno":0}
    ]
  }
}
```

On success, `platform_device_register_full` returns the declared
handle. Unregister it with `platform_device_unregister`. On failure,
set `device` to 0 and `errno` to the positive error number. The guest
gets an encoded error pointer. This helper consumes a single record.

### Register static platform devices and drivers

For a standalone x86-64 or arm64 module, `--driver-layouts` checks
`bus: "platform"` and `platform_drivers` against `struct platform_driver`
in the selected kernel's BTF. The embedded `device_driver` must fit the
reported size. The module's named objects must each have that exact
`platform_driver` size, and a group must name a pointer array of the
declared length. Use the driver object itself. A pointer to per-device
state may also appear in both init and exit, but its size is different.
The guest still checks the driver addresses at registration and removal.
Use the matching kernel build when checking layouts. The compact fixture
below uses explicit input without a BTF query.

For one direct platform registration, you can supply
`{"bus":"platform","errno":0}` and omit `driver`. With `--driver-layouts`
the tool requires a single call site and exactly one initialized,
writable module object of the measured size. It checks that the probe
relocation identifies a local function and that `driver.name` points
into read-only data containing a short printable name. If these checks
fail, supply the object name. Multiple drivers, linked modules and i386
require explicit names. An explicit name is never replaced.

In `platform-O2.ko`, `guest_platform_groups` returns 42 after registering
a single device, a pair of devices and a pair of drivers. All three forms
work on i386, x86-64 and arm64.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_platform_groups",
    "arguments": [0],
    "driver_registrations": [
      {"platform_devices":["standalone"],"errno":0},
      {"platform_devices":["left","right"],"array":"panels","errno":0},
      {"platform_drivers":["sensor","hub"],"array":"drivers","errno":0}
    ]
  }
}
```

Without `array`, `platform_devices` names the single module object
passed to `platform_device_register`. Supply `array` to name the module
pointer table passed to [`platform_add_devices`](https://github.com/torvalds/linux/blob/v7.0/drivers/base/platform.c#L514-L528).
For [`__platform_register_drivers`](https://github.com/torvalds/linux/blob/v6.1/drivers/base/platform.c#L966-L1000)
the table is required and the owner must be `__this_module`. The guest
can fill in the table during initialization. The count and the first
1 to 64 entries must match the declared names in order.

A group has one result and contributes one active record until all
members are gone. `unregister_order` gives the removal sequence number
for each member, or zero if it has not been removed. Devices are
unregistered individually. `platform_unregister_drivers` checks the table
again and removes the drivers in reverse order. A failed group call
leaves no members active. No probe or remove callbacks run.

### Initialize an empty resizable hash table

Load `X64-rhashtable-O2.ko` or `AArch64-rhashtable-O2.ko` as `demo`.
The guest checks the initial bucket array and work item, destroys the
table and returns 42. Its report retains the 16 buckets, two-word key
length, seed `0x44332211` and one paired heap allocation and release.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_table",
    "arguments": [0],
    "heap": {"size": 4096, "fill": 165},
    "random_bytes_hex": "11223344",
    "driver_registrations": [
      {"rhashtable": "cells", "params": "fixed",
       "hash_function": "0x4D003000", "resize_function": "0x4D004000",
       "work_size": 32, "work_shift": 5}
    ]
  }
}
```

Declare separate module objects for a zeroed `rhashtable` and its
40-byte `rhashtable_params`. The [Linux 6.1 initialization rules](https://github.com/torvalds/linux/blob/v6.1/lib/rhashtable.c#L904-L1019)
determine the initial bucket count and key units for a fixed-length
key. This LP64 model supports up to 4096 flat buckets. Supply four
random bytes per table and sufficient guest heap space. The default
hash and resize function identities must be distinct unmapped
addresses. Neither is called. Custom callbacks are unsupported.

`--driver-layouts` checks both symbols and the nested BTF layouts and
fills `work_size` (32 or 48 bytes). Set `work_shift` to the target
kernel's `WORK_OFFQ_POOL_SHIFT` (5 or 21). Layouts with `alloc_tag`
are unsupported. The table must stay empty and unchanged until
`rhashtable_destroy`. A modified header or bucket, direct `kfree`
or a second destruction stops execution. Insertion, resizing and
background work are outside this model.

### Track a guest trace array reference

Use `I386-trace-O2.ko`, `X64-trace-O2.ko` or `AArch64-trace-O2.ko` as
`demo`. The module acquires one reference, selects all events in the
`guest` system, clears `idle` and drops the reference. It returns 42 and
both selections report `consumed: true`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_trace",
    "arguments": [1],
    "driver_registrations": [
      {"trace_array": "demo", "systems": "guest", "instance": "0x4D001000",
       "events": [
         {"system": "guest", "enable": true, "errno": 0},
         {"system": "guest", "event": "idle", "enable": false, "errno": 0}
       ]}
    ]
  }
}
```

Each distinct name represents one call to `trace_array_get_by_name`.
Omit `systems` for the [one-argument API](https://github.com/torvalds/linux/blob/v6.1/include/linux/trace.h#L36-L38)
(argument 0 in this fixture). For the [two-argument API](https://github.com/torvalds/linux/blob/v6.12/include/linux/trace.h#L46-L48)
supply the exact string or use `null` for a null second argument
(fixture argument 2). The instance is a distinct, unmapped 8-byte-aligned
handle. Zero models a failed lookup and disallows `events`.

If present, `events` lists 1 to 64 ordered calls to
[`trace_array_set_clr_event`](https://github.com/torvalds/linux/blob/v6.1/kernel/trace/trace_events.c#L1063-L1085).
Omit `event` for the whole system. Each match returns the negative of
`errno` (0 to 4095) and consumes exactly one selection. A mismatched or
undeclared call stops before consumption. `trace_array_put` releases the
guest reference once. No trace buffer is collected or host tracing
configured.

### Replay a regulator consumer

Bind `I386-supplies-O2.ko`, `X64-supplies-O2.ko` or `AArch64-supplies-O2.ko`
as `demo`. The driver checks a voltage range and a load, enables `vdd`,
reads 1.8 V, disables it and releases the consumer. This example returns
`0x2A` with seven calls consumed and no outstanding references.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend":"unicorn"},
    "symbol": "guest_supplies",
    "arguments": ["0x1230"],
    "regulators": {
      "transactions": [
        {"op":"devm_regulator_get_optional","device":"0x1230","supply":"vdd","consumer":33},
        {"op":"regulator_set_voltage","consumer":33,"min_uV":1780000,"max_uV":1820000},
        {"op":"regulator_set_load","consumer":33,"load_uA":8000},
        {"op":"regulator_enable","consumer":33},
        {"op":"regulator_get_voltage","consumer":33,"value":1800000},
        {"op":"regulator_disable","consumer":33},
        {"op":"devm_regulator_put","consumer":33}
      ]
    }
  }
}
```

Use `regulators` for a standalone module without `kernel_id`. Supply
1–4096 calls in order. [Single consumers](https://github.com/torvalds/linux/blob/v6.12/include/linux/regulator/consumer.h)
and `regulator_bulk` groups have independent histories.

- Supply up to 4096 borrowed handles as `initial`, for example
  `[{"consumer":88,"enabled":1}]`. The initial enable count defaults to zero
  and is limited to 4096. The caller retains ownership.
- `regulator_get`, `regulator_get_optional`, `regulator_get_exclusive` and
  their `devm_` forms check the device and the supply name. Only unmanaged
  lookups allow device zero. Return a distinct nonzero consumer or a positive
  `errno` through 4095. Successful exclusive lookups may inherit one enable
  reference via `"enabled":1`.
- `regulator_set_voltage` takes `min_uV` and `max_uV`. For
  `regulator_set_current_limit` use `min_uA` and `max_uA`. For
  `regulator_set_load` use `load_uA`. These are nonnegative signed 32-bit
  values. Record the actual `value` for `regulator_get_voltage` and
  `regulator_get_current_limit` in the same units. `regulator_is_enabled`
  reports a separate observed 0 or 1. A failed read takes `errno` only.
- Successful `regulator_enable` and `regulator_disable` calls change the
  consumer’s count by one. `regulator_put` and `devm_regulator_put` require
  a matching owner and zero outstanding enables.
- The [managed helpers](https://github.com/torvalds/linux/blob/v6.12/drivers/regulator/devres.c)
  `devm_regulator_get_enable`, `devm_regulator_get_enable_optional` and
  `devm_regulator_get_enable_read_voltage` each keep one enabled consumer
  on success. They take no consumer handle. The last also needs a voltage
  `value` on success. The report includes these references in `live` and
  `enabled` until the session ends. The host’s power state never changes.

### Replay bulk regulator calls

Load `I386-regulators-O2.ko`, `X64-regulators-O2.ko` or
`AArch64-regulators-O2.ko` as `demo`. This standalone driver gets two
supplies. Enable writes `-5` and `-22` into the two `ret` fields and returns
the first error. The group stays disabled, so the driver can free it. The
example returns `0x2C` with both consumer pointers cleared.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend":"unicorn"},
    "symbol": "guest_regulators",
    "arguments": ["0x1230", 1, 0],
    "regulator_bulk": {
      "layout": "supply-consumer-load-ret",
      "transactions": [
        {"op":"regulator_bulk_get","group":"aux","device":"0x1230",
         "supplies":[{"name":"vdd","consumer":33},
                     {"name":"vcc","consumer":34,"init_load_uA":350}]},
        {"op":"regulator_bulk_enable","group":"aux","errors":[5,22]},
        {"op":"regulator_bulk_free","group":"aux"}
      ]
    }
  }
}
```

Select the exact [regulator_bulk_data](https://github.com/torvalds/linux/blob/v6.12/include/linux/regulator/consumer.h)
field order. `prepare_linux_kernel.py --driver-layouts` can fill in the
layout using BTF, including `--module-btf` for a driver with type data.
For manual selection use `supply-consumer-ret` for the three-field form,
`supply-load-consumer-ret` when `init_load_uA` precedes the consumer, or
`supply-consumer-load-ret` when it follows the consumer. Load defaults
to zero and is only accepted for the four-field forms.

- Record 1–4096 calls in order without `kernel_id`. Each `regulator_bulk_get`,
  `devm_regulator_bulk_get` or `devm_regulator_bulk_get_exclusive` names a
  group of 1–64 supplies, up to 4096 supplies in total. Match the device,
  names, order and nonnegative initial loads. Provide a distinct nonzero
  consumer handle for each successful slot.
- For a lookup failure supply a positive `errno` up to 4095. The zero-based
  `failed_index` defaults to zero. Only earlier slots take handles. Their
  pointer values remain visible after rollback, but no group is live.
  Later calls on a live group must use the same array and consumers.
- `regulator_bulk_enable` accepts one unsigned errno per slot in `errors`,
  defaulting to all zeros. Only a complete success increments the group
  count. A failed `regulator_bulk_disable` with a positive `errno` keeps
  the count unchanged. `regulator_bulk_free` requires a disabled, unmanaged
  group. Inspect `regulator_bulk.live` for live groups and `enabled` for
  the sum of their outstanding enables. Managed handles remain bound for
  the session. No regulator hardware or asynchronous work is run.

### Replay runtime PM calls

Load `I386-runtime_pm-O2.ko`, `X64-runtime_pm-O2.ko` or
`AArch64-runtime_pm-O2.ko` as `demo`. The driver enables a suspended
device, resumes it, releases references and defers one autosuspend.
After a failed resume it drops the reference in guest code, restores
active status and disables runtime PM. The entry returns `0x2A`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend":"unicorn"},
    "symbol": "guest_runtime_pm",
    "arguments": ["0x60000000"],
    "heap": {"size":4096,"fill":0},
    "runtime_pm": {
      "layout": {"usage_count":4,"disable_depth":8,"runtime_status":12,"last_status":16,"runtime_error":20},
      "transactions": [
        {"op":"__pm_runtime_set_status","device":"0x60000000","status":2},
        {"op":"pm_runtime_enable","device":"0x60000000"},
        {"op":"__pm_runtime_resume","device":"0x60000000","flags":4,"usage":0},
        {"op":"__pm_runtime_idle","device":"0x60000000","flags":4,"usage":2},
        {"op":"__pm_runtime_suspend","device":"0x60000000","flags":12,"defer":true},
        {"op":"pm_runtime_get_if_active","device":"0x60000000","ignore_usage_count":false},
        {"op":"pm_runtime_get_if_active","device":"0x60000000","ignore_usage_count":true},
        {"op":"__pm_runtime_suspend","device":"0x60000000","flags":0,"usage":0},
        {"op":"__pm_runtime_resume","device":"0x60000000","flags":4,"errno":5,"latch_error":true},
        {"op":"__pm_runtime_set_status","device":"0x60000000","status":0,"usage":0},
        {"op":"__pm_runtime_disable","device":"0x60000000","check_resume":true}
      ]
    }
  }
}
```

For a standalone module, supply one to 4096 ordered calls. Each names
an exact `op` and a four-byte-aligned guest `device`. The optional `usage`
checks the counter just before the call. Inlined `pm_runtime_get_noresume`
and `pm_runtime_put_noidle` instructions update the same counter. A
failed `pm_runtime_get_sync` retains a reference. The
[resume-and-get wrapper](https://android.googlesource.com/kernel/common/+/79480508eb1eed09620f1cd5484dbfa4a677d0a9/include/linux/pm_runtime.h)
releases it on failure.

All layout offsets are in bytes from `struct device`. The example uses
a compact fixture. For a real module, `--driver-layouts` checks the direct
imports and derives offsets from the selected BTF. Use `--module-btf`
for matching module types. The counter must be a four-byte `atomic_t`,
`disable_depth` the low three bits of a 32-bit word and `runtime_status`
a four-byte enum. Omit `last_status` when absent. Include `runtime_error`.
The model reads and updates the fields in guest memory, preserving other
bits and checking writes before publishing the changes.

- `pm_runtime_enable` and `__pm_runtime_disable` update nesting. The latter
  requires the boolean `check_resume`. `__pm_runtime_set_status` accepts
  `status` 0 (active) or 2 (suspended).
- `__pm_runtime_resume`, `__pm_runtime_suspend` and `__pm_runtime_idle`
  require `flags`. The low four bits denote asynchronous requests, no
  waiting, get or put, and autosuspend. Resume excludes autosuspend.
  An eligible asynchronous request leaves status unchanged. Use
  `defer:true` for a synchronous idle or autosuspend observed to defer.
- An optional positive `errno` models a failed synchronous callback.
  For a failed resume also supply `latch_error` to record whether the
  kernel keeps `runtime_error`. Error handling differs between
  [6.1](https://android.googlesource.com/kernel/common/+/79480508eb1eed09620f1cd5484dbfa4a677d0a9/drivers/base/power/runtime.c)
  and [6.12](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/drivers/base/power/runtime.c).
  Callback `EACCES` on suspend or resume is outside the model.
- For `pm_runtime_get_if_active`, set `ignore_usage_count` to the boolean
  argument in the [older ABI](https://android.googlesource.com/kernel/common/+/5556e039c32fa02b239611dc8e5ebb958a7f12e1/include/linux/pm_runtime.h).
  Use `"implicit"` for the
  [one-argument ABI](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/include/linux/pm_runtime.h).
  `pm_runtime_get_if_in_use` requires an existing positive count. Its
  standalone import can only be paired with the one-argument ABI. Older
  callers inline it as `pm_runtime_get_if_active(dev, false)`.

This models a quiescent device with ordinary callbacks and no active
parent or supplier dependencies. It does not run callbacks, schedule
workers, expire timers, maintain accounting clocks or control hardware.
Unbalanced releases, transitions in progress and unused callback outcomes
stop the run. The report gives `transactions` and `consumed`.

### Replay USB interface power management

With the same module, `guest_usb_pm` tests a failed resume, a successful
retry and a mix of synchronous and asynchronous references. It checks
both devices in guest memory before returning `0x2A`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend":"unicorn"},
    "symbol": "guest_usb_pm",
    "arguments": ["0x60000000"],
    "heap": {"size":4096,"fill":0},
    "monotonic_ns": "0x123456789abcdef0",
    "runtime_pm": {
      "layout": {
        "usage_count":16, "disable_depth":20, "runtime_status":24,
        "last_status":28, "runtime_error":32, "usb_interface_dev":16,
        "device_parent":8, "last_busy":40
      },
      "transactions": [
        {"op":"usb_autopm_get_interface","device":"0x60000010","usage":0,"errno":5,"latch_error":false},
        {"op":"usb_autopm_get_interface","device":"0x60000010","usage":0},
        {"op":"usb_autopm_get_interface_async","device":"0x60000010","usage":1},
        {"op":"usb_autopm_put_interface_no_suspend","device":"0x60000010","usage":2,"parent":"0x60000200"},
        {"op":"usb_autopm_get_interface_no_resume","device":"0x60000010","usage":1,"parent":"0x60000200"},
        {"op":"usb_autopm_put_interface_async","device":"0x60000010","usage":2,"parent":"0x60000200"},
        {"op":"usb_autopm_put_interface","device":"0x60000010","usage":1,"parent":"0x60000200"},
        {"op":"usb_autopm_get_interface_async","device":"0x60000010","usage":0},
        {"op":"usb_autopm_put_interface_no_suspend","device":"0x60000010","usage":1,"parent":"0x60000200"}
      ]
    }
  }
}
```

- For the [USB interface helpers](https://github.com/torvalds/linux/blob/v6.12/drivers/usb/core/driver.c),
  `device` identifies `&intf->dev`. The guest passes `intf`. The
  `usb_interface_dev` offset connects those two addresses. The other
  offsets are relative to `struct device`. With `--driver-layouts`, BTF
  supplies all three additional offsets. When the interface uses a
  separate device type, the script checks the fields it will access
  against the primary type.
- `usb_autopm_get_interface` and `usb_autopm_get_interface_async`
  return zero on success and drop the acquired reference on failure.
  `usb_autopm_put_interface` can use `defer` or a synchronous idle
  `errno`. Asynchronous get and put only change the reference count,
  leaving the power state unchanged. No worker runs.
- `usb_autopm_get_interface_no_resume` increments the count without
  resuming. `usb_autopm_put_interface_no_suspend` decrements a positive
  count without triggering idle. For these two calls and every USB put,
  specify `parent` and `monotonic_ns`. The model checks `intf->dev.parent`
  at `device_parent` and writes the timestamp to the parent's 64-bit
  `power.last_busy` at `last_busy`. A pointer mismatch leaves both
  devices and the transaction cursor unchanged.

### Replay autosuspend policy

Load `I386-runtime_pm-O2.ko`, `X64-runtime_pm-O2.ko` or
`AArch64-runtime_pm-O2.ko` as `demo`. The driver holds one reference for
a negative delay and a second while runtime PM is forbidden. It releases
them independently. The entry returns `0x2A`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend":"unicorn"},
    "symbol": "guest_autosuspend",
    "arguments": ["0x60000000"],
    "heap": {"size":4096,"fill":0},
    "runtime_pm": {
      "layout": {"usage_count":4,"disable_depth":8,"runtime_status":12,"last_status":16,"runtime_error":20,"autosuspend_delay":24},
      "transactions": [
        {"op":"pm_runtime_set_autosuspend_delay","device":"0x60000000","delay":-1},
        {"op":"__pm_runtime_use_autosuspend","device":"0x60000000","use":true},
        {"op":"pm_runtime_set_autosuspend_delay","device":"0x60000000","delay":-7,"usage":1},
        {"op":"pm_runtime_forbid","device":"0x60000000","usage":1},
        {"op":"pm_runtime_forbid","device":"0x60000000","usage":2},
        {"op":"pm_runtime_allow","device":"0x60000000","usage":2},
        {"op":"pm_runtime_allow","device":"0x60000000","usage":1},
        {"op":"pm_runtime_set_autosuspend_delay","device":"0x60000000","delay":25,"defer":true},
        {"op":"__pm_runtime_use_autosuspend","device":"0x60000000","use":false},
        {"op":"pm_runtime_forbid","device":"0x60000000","usage":0},
        {"op":"pm_runtime_allow","device":"0x60000000","usage":1}
      ]
    }
  }
}
```

The four policy calls require `layout.autosuspend_delay`, a four-byte
offset after `runtime_error`. This extended layout also declares bits 7
(`runtime_auto`) and 11 (`use_autosuspend`) relative to the start of
`disable_depth`. With `--driver-layouts`, the preparer checks the exact
BTF bit positions and accepts unsigned word or boolean storage.

- `delay` is a signed 32-bit number of milliseconds. A negative delay
  blocks suspend only while `use` is true. Changing one negative delay
  to another keeps the same reference.
- Changing either setting can cause an immediate idle. For an active,
  enabled device with no references, `"defer":true` records a positive
  delay that has not expired. Otherwise eligible idle completes immediately.
- `pm_runtime_forbid` and `pm_runtime_allow` are idempotent. Forbidding
  can resume the device. Allowing it drops the reference and leaves the
  asynchronous idle pending outside the replay.

The model assumes successful policy callbacks. It preserves unrelated
bits and stops on an unbalanced release or a deferral that cannot apply.

### Replay reset control calls

Load `I386-resets-O2.ko`, `X64-resets-O2.ko` or `AArch64-resets-O2.ko` as
`demo`. The driver takes two references on the shared reset line and drops
both before issuing a pulse. A provider error of `-EIO` restores the pulse
count. The entry returns `0x2D` and leaves one managed handle live.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend":"unicorn"},
    "symbol": "guest_resets",
    "arguments": ["0x1230"],
    "reset_controls": {
      "get_abi": "booleans",
      "transactions": [
        {"op":"__devm_reset_control_get","device":"0x1230","connection":"bus","flags":3,"reset":33},
        {"op":"reset_control_deassert","reset":33},
        {"op":"reset_control_deassert","reset":33},
        {"op":"reset_control_status","reset":33,"status":0},
        {"op":"reset_control_assert","reset":33},
        {"op":"reset_control_assert","reset":33},
        {"op":"reset_control_reset","reset":33,"errno":5}
      ]
    }
  }
}
```

- For a standalone module, supply 1–4096 ordered `transactions` and up to
  4096 borrowed `initial` handles. Each nonzero handle identifies one live
  line. The model covers single consumers. Bulk calls, multiple acquisitions
  of the same live handle, automatic device teardown and hardware are outside
  its scope.
- For `__reset_control_get` and `__devm_reset_control_get` choose `get_abi`
  from the module's actual declaration. [Linux 6.12](https://github.com/torvalds/linux/blob/v6.12/include/linux/reset.h)
  uses `booleans` for shared, optional and acquired. [Linux 6.13](https://github.com/torvalds/linux/blob/v6.13/include/linux/reset.h)
  uses `flags`. On i386 the trailing arguments follow the first three register
  arguments on the stack. Both forms take a `device`, optional `connection`
  (up to 256 bytes, omitted for NULL), `index` (default 0) and a `flags`
  value. Use 0 for released exclusive, 4 for acquired exclusive or 1 for
  shared. Add 2 for optional and, with the managed flags ABI, 8 to deassert
  a shared or acquired line on success. Return a `reset` handle, 0 for an
  absent optional line, or a positive `errno` (1–4095) for failure.
- An initial record such as `{"reset":7,"flags":1,"deassert_count":2}`
  accepts flags 0, 1 or 4. Only shared lines can start with a nonzero
  `deassert_count` or `triggered_count` (at most 4096 each, mutually exclusive).
  `reset_control_deassert` increments the first count and `reset_control_assert`
  decrements it. `reset_control_reset` and `reset_control_rearm` use the second.
  Only the first deassert or pulse and the last assert can report a provider
  error. A failed pulse rolls back its increment.
- Use `reset_control_acquire` and `reset_control_release` on exclusive lines.
  A busy acquire takes `errno:16`. Operations driving a released line require
  `errno:1`. `reset_control_status` takes a nonnegative `status` or an error.
  `reset_control_put` drops an idle unmanaged acquisition. Null handles use
  successful no-op calls. The report tracks `consumed`, `live`, `acquired` and
  shared counts through the last call whose name and arguments matched.

### Replay clock consumer calls

A standalone module can use `clocks` to replay a driver’s
[clock calls](https://github.com/torvalds/linux/blob/v6.12/include/linux/clk.h)
in order. Load `I386-clocks-O2.ko`, `X64-clocks-O2.ko` or `AArch64-clocks-O2.ko`
as `demo`. The example fails `clk_enable` with `-EIO`. The driver drops its
prepare reference and releases the handle. It returns `0x2E` with all eight
calls consumed and no live handles.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend":"unicorn"},
    "symbol": "guest_clocks",
    "arguments": ["0x1230"],
    "clocks": {
      "transactions": [
        {"op":"devm_clk_get_optional","device":"0x1230","connection":"bus","clock":33},
        {"op":"clk_round_rate","clock":33,"rate":24000001,"result":24000000},
        {"op":"clk_set_rate","clock":33,"rate":24000000},
        {"op":"clk_get_rate","clock":33,"rate":24000000},
        {"op":"clk_prepare","clock":33},
        {"op":"clk_enable","clock":33,"errno":5},
        {"op":"clk_unprepare","clock":33},
        {"op":"devm_clk_put","device":"0x1230","clock":33}
      ]
    }
  }
}
```

Supply 1 to 4096 `transactions` with the exact imported name in `op`.
The report shows the total, `consumed`, `live`, `prepared` and `enabled`.
The last two count references. A mismatch stops before consuming that call.

- `clk_get` and `clk_get_optional` take a `device` and an optional `connection`
  string of up to 256 bytes. Omit the string for a null argument. The
  [managed forms](https://github.com/torvalds/linux/blob/v6.12/drivers/clk/clk-devres.c)
  use `devm_` and require a nonzero device. They also support `_prepared`,
  `_enabled` and `devm_clk_get_optional_enabled_with_rate`. The last takes
  `rate` in Hz. Record the actual import when the caller inlines an optional
  wrapper. A successful call supplies a unique live `clock` handle. Use
  zero for an absent optional clock. For a failed call, supply `errno`
  from 1 to 4095 and omit the handle.
- `clk_prepare`, `clk_enable` and `clk_set_rate` accept an optional `errno`.
  Successful enablement requires preparation. Balance explicit references
  using `clk_disable` and `clk_unprepare`. `clk_put` releases an unmanaged
  acquisition. `devm_clk_put` requires the same `device` and also drops the
  acquisition’s automatic references.
- `clk_get_rate` reports `rate`. `clk_set_rate` and `clk_round_rate` check
  the requested `rate` against a guest unsigned long. Rounding requires
  a nonnegative guest long `result` on success or an `errno` on failure.
  Supply each observed rate independently.
- For a caller that already holds clocks, set `clocks.initial` to an array
  of up to 4096 borrowed handles, for example
  `[{"clock":7,"prepared":1,"enabled":1}]`. Both counts default to zero and
  are bounded by 4096. Borrowed handles cannot be put. `clk_is_match`
  compares `clock` with `other`. Set the same positive `core` on distinct
  handles to represent a shared provider. Otherwise the handle identifies
  its own provider.

This checks the consumer’s reference counts and arguments. No host clock,
provider callbacks, frequency propagation or automatic device teardown runs.

### Replay a GPIO consumer

A standalone module on i386, x86-64 or arm64 can match 1 to 4096 GPIO
calls in order. In `gpio-O2.ko`, `guest_gpio` returns 44 after seeing a
missing optional line as `NULL` and a missing required line as `ERR_PTR(-ENOENT)`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "core",
    "symbol": "guest_gpio",
    "arguments": ["0x1230"],
    "gpio": [
      {
        "op": "devm_gpiod_get_index_optional",
        "device": "0x1230",
        "connection": "reset",
        "index": 9,
        "flags": 11,
        "errno": 2
      },
      {"op": "gpiod_get", "device": "0x1230", "flags": 1, "errno": 2}
    ]
  }
}
```

Use the exact [consumer function](https://github.com/torvalds/linux/blob/v6.12/include/linux/gpio/consumer.h)
as `op`. For `gpiod_get` and its `_index`, `_optional` and `_index_optional`
variants, including [managed acquisitions](https://github.com/torvalds/linux/blob/v6.12/drivers/gpio/gpiolib-devres.c),
supply `device` and numeric `flags` (0, 1, 3, 7, 11 or 15). Omit `connection`
for a null pointer. Otherwise use the exact name (1 to 256 UTF-8 bytes).
Supply an unsigned 32-bit `index` only for indexed calls. On success give
a new `descriptor`. For failure give a positive `errno` up to 4095 and
omit the descriptor. Only optional calls convert error 2 to null. Devices
and descriptors are opaque nonzero guest pointers outside the error range.

Later calls require a live `descriptor` except for
[`gpiod_put(NULL)`](https://github.com/torvalds/linux/blob/v6.12/drivers/gpio/gpiolib.c).
Record that cleanup as `{"op":"gpiod_put","descriptor":0}`. It consumes
one call and leaves the live count unchanged. `gpiod_direction_input` and
`gpiod_direction_output` require `errno` (0 on success). Give the output
`value` for the latter. `gpiod_get_value`, `gpiod_set_value` and their
`_cansleep` forms use logical values 0 and 1. Omit `value` on a failed read.
For a write, omit `errno` for the [void interface](https://github.com/torvalds/linux/blob/v6.1/include/linux/gpio/consumer.h#L87-L114)
and supply it for the [int interface](https://github.com/torvalds/linux/blob/v6.18/include/linux/gpio/consumer.h#L90-L115).
`gpiod_to_irq` takes a positive signed 32-bit `value` on success or a
positive `errno` on failure. Use `gpiod_put` for an unmanaged descriptor
and `devm_gpiod_put` with the original `device` for a managed one.

A controller may also look up its
[private data](https://github.com/torvalds/linux/blob/v6.12/drivers/gpio/gpiolib.c#L787-L791).
Record `{"op":"gpiochip_get_data","chip":"0x1230","data":"0x8010"}`
as one `gpio` row. The nonzero `chip` must match the argument. Supply
`data` explicitly, using zero for null. Both must fit the guest pointer
width and stay outside the error range. The call returns the recorded
value without acquiring or releasing a descriptor. If the driver
dereferences it, supply readable guest storage at that address.

The `gpio` report counts `transactions`, `consumed` and `live` descriptors.
Mismatches stop before consumption. There is no automatic device teardown,
electrical simulation or access to host GPIO lines.

### Check IRQ requests and releases

On i386, x86-64 and arm64, `guest_irq_action` in `irq_action-O2.ko` returns
42 after requesting two handlers for IRQ 17 and releasing them in reverse
order. The guest checks the original name pointer returned by `free_irq`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "core",
    "symbol": "guest_irq_action",
    "arguments": [0],
    "driver_registrations": [
      {
        "irq_action": "sensor",
        "irq": 17,
        "handler": "status_irq",
        "thread_fn": "sample_irq",
        "flags": "0x2081",
        "dev_id_symbol": "cookie",
        "errno": 0
      },
      {
        "irq_action": "second",
        "irq": 17,
        "thread_fn": "sample_irq",
        "flags": "0x2081",
        "device": "0x41000400",
        "dev_id": "0x42000400",
        "errno": 0
      }
    ]
  }
}
```

Each record matches a [request](https://github.com/torvalds/linux/blob/v6.12/kernel/irq/manage.c#L2014-L2053)
in order. `irq_action` is the exact guest name. Set `handler`, `thread_fn`
or both to module function symbols. Supply one of `dev_id_symbol` (a module
object) and `dev_id` (a guest value). A nonzero `device` selects the
[device-managed pair](https://github.com/torvalds/linux/blob/v6.12/kernel/irq/devres.c)
`devm_request_threaded_irq` and `devm_free_irq`. Otherwise the pair is
`request_threaded_irq` and `free_irq`. The emulator reads the arguments
from registers and the guest stack, including the seventh managed argument.

Use an IRQ below 2³¹ and a positive `errno` up to 4095 for an expected
failure. It consumes that record and returns the negative error. Successful
requests (`errno` zero) stay active until an exact release by IRQ, cookie
and, where applicable, device. A second release stops execution.
[Flags](https://github.com/torvalds/linux/blob/v6.12/include/linux/interrupt.h#L70-L84)
cover trigger bits, shared, no balancing, oneshot, no suspend, no thread,
conditional suspend and no auto-enable. Two active users of one IRQ must
both set `IRQF_SHARED`, have distinct nonzero cookies and agree on trigger
and oneshot bits. The report retains callback addresses and release order.
This checks ownership only. It does not deliver interrupts, schedule
threads or release managed objects implicitly.

### Create a guest IRQ hierarchy

`guest_irq_domain` in `irq_domain-O2.ko` returns 42 on i386, x86-64 and
arm64. It allocates a named firmware node, creates an empty ACPI IRQ domain,
then removes the domain before freeing its private data and the node.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_irq_domain",
    "arguments": [0],
    "heap": {"size": 4096, "fill": 165},
    "driver_registrations": [
      {"irq_fwnode": "vector", "node": "0x4d001000"},
      {
        "acpi_irq_domain": "vector_ops",
        "node": "0x4d001000",
        "domain": "0x4d002000",
        "size": 96,
        "host_size": 64,
        "alloc": "give_irq",
        "free": "drop_irq",
        "activate": "enable_irq_line"
      }
    ]
  }
}
```

The node and domain are distinct, aligned, unmapped guest handles. A zero
result models failure. When the node allocation fails, omit the domain
record. The [ACPI hierarchy](https://github.com/torvalds/linux/blob/v6.1/drivers/acpi/irq.c#L301-L328)
takes zero flags, the declared number of IRQs, the active node and the
exact `irq_domain_ops` symbol. Its final argument must point to a live
guest heap allocation of `host_size` bytes. That allocation stays owned
by the domain until `irq_domain_remove`. Freeing it or its node early
stops the guest.

`--driver-layouts` checks the LP64 [operations table](https://github.com/torvalds/linux/blob/v6.1/include/linux/irqdomain.h#L101-L125).
The loader accepts 10 or 11 guest pointers, including the optional
[trailing slot](https://github.com/torvalds/linux/blob/v7.0/include/linux/irqdomain.h#L113).
Only `alloc`, `free` and `activate` may be nonzero. All three must point
to the declared module functions. No interrupt is routed and no
callback is invoked. A driver may intentionally leave the hierarchy
active, as in [arm64 Hyper-V PCI](https://github.com/torvalds/linux/blob/v6.1/drivers/pci/controller/pci-hyperv.c#L866-L901).
The report retains both records and the live allocation.

### Queue and remove module timers

Use `timers-O2.ko` on i386, x86-64 or arm64. The module queues four timers,
moves one between occupied buckets, then cancels them. At `returned`, their
expiry times are 234 and 734 after unsigned wraparound. At `cleaned`, all
buckets are empty and the fourth timer has been shut down.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "init_module",
    "cleanup": true,
    "jiffies": "0xfffffffffffffff0",
    "module_timers": {
      "poison_delta": 0,
      "items": [
        {"timer": "first", "function": "fire", "initial": "zero"},
        {"timer": "second", "function": "fire", "initial": "static"},
        {"timer": "third", "function": "fire", "initial": "zero"},
        {"timer": "fourth", "function": "fire", "initial": "static"}
      ]
    }
  }
}
```

* Supply 1 to 64 writable `timer_list` objects and exact callback symbols.
  `zero` requires dynamic initialization with `init_timer_key` or
  `timer_init_key`. `static` checks the relocated callback and
  [static entry marker](https://github.com/torvalds/linux/blob/v6.1/include/linux/timer.h#L72-L81).
  Set `poison_delta` to 0 or, on LP64, `"0xdead000000000000"` to match the
  module. The default `size` is 20 on i386 and 40 on LP64. A 56-byte Android
  layout with two reserved words requires `size: 56`. `--driver-layouts` can
  check the LP64 BTF fields and supply the size. For i386, add `--module-btf`
  to check the 20-byte timer and its two 4-byte list links against the module.
* The clock stays at `jiffies`. Use a standalone module without `delays`,
  lockdep, pinning or timer flags. CPU 0 accepts unsigned expiry distances
  below `63 << 18` ticks across the first seven
  [wheel levels](https://github.com/torvalds/linux/blob/v6.1/kernel/time/timer.c#L486-L533).
  No callback runs. Pending timers expose guest list links, bucket indices
  and expiry values. A corrupt link stops the operation before any update.
* Supported calls include `add_timer`, `mod_timer`, `mod_timer_pending`,
  `timer_reduce`, `del_timer`, `timer_delete`, `timer_shutdown` and their
  deletion or shutdown `_sync` variants. Shutdown clears the callback.
  A shutdown timer cannot be reinitialized in this model.

### Round guest jiffies

Load `I386-timers-O2.ko`, `X64-timers-O2.ko` or `AArch64-timers-O2.ko`
as `demo`. The relative delay of 250 ticks gives a target of 1253.
CPU 0 rounds it to 1250, so the guest returns 247 (`0xF7`).

```json
{
  "environment": {
    "kind": "linux-kernel", "module_id": "demo", "cpu": {"backend": "unicorn"},
    "symbol": "guest_round", "arguments": [2, 250],
    "jiffies": 1003, "tick_hz": 250
  }
}
```

The first argument selects `round_jiffies` (0), `round_jiffies_up` (1),
`round_jiffies_relative` (2) or `round_jiffies_up_relative` (3).
All four need both observations. They use [CPU 0 rounding](https://github.com/torvalds/linux/blob/v6.12/kernel/time/timer.c#L333-L367)
with guest word wrap. A remainder below `tick_hz / 4` rounds down unless
the caller asks to round up. If the candidate is no longer in the future,
the helper retains the original value. The counter does not advance.

### Delete an idle timer

A driver that never ran its probe can still call
[`timer_delete_sync`](https://github.com/torvalds/linux/blob/v7.0/kernel/time/timer.c#L1571-L1579)
or `del_timer_sync` on exit. Identify the zero-initialized timer by its
module symbol and byte offset. This example runs `guest_idle_timer` in
`platform-O2.ko` on x86-64 or arm64. Both calls return 0 and the guest
returns 42. For the i386 fixture, change the offset to 4 and size to 20.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_idle_timer",
    "arguments": [0],
    "driver_policy": {
      "idle_timers": [
        {"symbol":"timeout","offset":8,"size":40}
      ]
    }
  }
}
```

Use the actual `timer_list` size. The supported sizes are 20 on i386
and 40 or 56 on LP64, with the larger layout including two Android
reserve fields. Each of the 1 to 64 entries must be aligned, writable,
inside its module object and entirely zero at each call. The report
shows the resolved `address` and number of successful `checks`.
Initialized timers, queued callbacks, lockdep layouts and asynchronous
delivery are outside this policy.

### Register a CAN protocol with an empty device inventory

Run `guest_can` from `protocol-O2.ko` to register a notifier and a CAN
protocol, then remove both. The expected result is 42.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_can",
    "arguments": [0],
    "driver_policy": {"network_devices": "none"},
    "driver_registrations": [
      {"netdevice_notifier": "observer", "callback": "on_netdev", "errno": 0},
      {"can_proto": "raw_table", "protocol": 1, "socket_type": 3,
       "ops": "raw_ops", "prot": "raw_socket", "name": "CAN_RAW", "errno": 0}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

The [CAN protocol table](https://github.com/torvalds/linux/blob/v6.12/include/linux/can/core.h#L21-L33)
contains the socket type, protocol number and two distinct pointers.
On [registration and removal](https://github.com/torvalds/linux/blob/v6.12/net/can/af_can.c#L693-L740),
NeverD checks both pointers, the CAN address family in `ops`, and the
module owner, name and nonzero object size in `prot`. The protocol range
is 0–7 and the supported socket types are datagram (2), raw (3) and
sequenced packet (5). Set the second `errno` to 16 to observe the
[raw driver's unwind order](https://github.com/torvalds/linux/blob/v6.12/net/can/raw.c#L1013-L1039)
in the fixture. The protocol fails, the notifier is removed and the guest
returns 16.

### Register a socket protocol and a packet handler

Run `guest_packet` from the same fixture. The expected result is 42.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_packet",
    "arguments": [0],
    "driver_registrations": [
      {"proto": "datagram", "name": "datagram", "alloc_slab": true, "errno": 0},
      {"packet_type": "packet", "ethertype": 246, "receive": "receive_frame"}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

The `proto` record matches [`proto_register`](https://github.com/torvalds/linux/blob/v6.12/net/core/sock.c#L3791-L3830)
by table, owner, inline name and the `alloc_slab` argument. The caller
supplies the registration outcome. Guest code that uses the allocator,
protocol list or sockets themselves needs additional services.
For the [packet handler](https://github.com/torvalds/linux/blob/v6.12/include/linux/netdevice.h#L2566-L2583)
the `ethertype` number is given in host notation. The guest stores it in
network byte order, so 246 has bytes `00 f6`. The supported 72- and
104-byte layouts have a null device pointer and a receive function at
offset 16. [`dev_add_pack`](https://github.com/torvalds/linux/blob/v6.12/net/core/dev.c#L563-L571)
returns void and takes no `errno` observation. The model matches removal
by address and leaves the receive callback uncalled. No frame is sent.

For these four registration kinds, `--driver-layouts` verifies the
corresponding imports, symbol sizes and BTF fields. It recognizes 416-,
432-, 448-, 456- and 464-byte LP64 `proto` layouts. Use `--module-btf`
with the matching base for split types. For static initializers the
preparer can resolve `callback`, `ops`, `prot` and `receive` through
absolute relocations to unique symbols. It can also read `proto.name`
and decode `packet_type.ethertype` from the two network-order bytes.
For CAN, a record such as `{"can_proto":"raw_table","errno":0}`
lets the preparer follow both pointers, check the CAN family and
protocol owner, and fill `name`, `socket_type` and `protocol`.

When inferring a value, the tool checks any supplied names or numbers
for the same identity against the module. Keep all runtime-initialized
fields explicit. Supply call arguments such as `alloc_slab` and
registration outcomes separately.

### Register a text search algorithm

Bind `demo` to `I386-textsearch-O2.ko`, `X64-textsearch-O2.ko` or
`AArch64-textsearch-O2.ko` from `NeverDLinuxKernelFixtures`. This call
sets the optional destructor, registers the algorithm, unregisters it
and returns 42.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_search",
    "arguments": [2],
    "driver_registrations": [
      {"textsearch": "demo_ops", "name": "demo", "errno": 0,
       "init": "demo_init", "find": "demo_find", "destroy": "demo_destroy",
       "get_pattern": "demo_pattern", "get_pattern_len": "demo_length"}
    ]
  }
}
```

The [`ts_ops` table](https://github.com/torvalds/linux/blob/v6.1/include/linux/textsearch.h#L36-L47)
has nine guest words, 36 bytes on i386 and 72 on x86-64 and arm64.
The model checks the algorithm name, four required callbacks, the optional
`destroy` pointer, `__this_module` and both self-links of the list head.
Omit `destroy` for a null pointer. The table must be writable. For static
64-bit initializers, `--driver-layouts` can fill omitted callback names
from the matching BTF and ELF relocations. On i386 this option uses the fixed
36-byte layout and `R_386_32` instead. It requires a direct registration
import and the original REL words. Omit `--module-btf` for that path.
Supply explicit names for callbacks assigned at runtime, including
`demo_destroy` in this example.

[Registration](https://github.com/torvalds/linux/blob/v6.1/lib/textsearch.c#L138-L191)
consumes the supplied `errno`. A second active registration of the same
name cannot succeed. Removal must match the active table and its contents.
Each callback name has a corresponding `_address` field in the report.
These calls leave the list head untouched and do not invoke the algorithm.
Use a separate guest invocation to exercise a callback.

### Register a Generic Netlink family

Run `guest_genl` in `*-genl-O2.ko`. The guest checks its assigned family
and multicast numbers, unregisters the family and returns 42. For i386,
change `module_offset` to 68. The fixture uses a 72-byte family on i386
and a 104-byte family on x86-64 and arm64.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_genl",
    "arguments": [0],
    "driver_registrations": [
      {"genl_family": "first_family", "name": "sensor", "version": 1,
       "module_offset": 96, "id": 33, "errno": 0,
       "groups": ["sample", "change"], "group_size": 17, "mcgrp_offset": 40}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

`genl_family` names a writable module object. The environment checks the
inline name, version, module pointer, ordered group names and count.
Names are limited to 15 bytes plus a terminator. On 64-bit targets,
`--driver-layouts` checks the matching kernel BTF and fills the byte
offset of `module` and the size of each group. The supervisor checks
the module's symbol extent again at execution time.

For a statically initialized family, `--driver-layouts` also accepts this
shorter record in the same `driver_registrations` array.

```json
{"genl_family": "first_family", "id": 33, "mcgrp_offset": 40, "errno": 0}
```

Omitting the name or version asks the preparer to read them and the
ordered group names from the module. It checks the owner relocation
against `__this_module` and uses the selected dependency's own symbols
when `dependency_id` is present. On i386 it reads the REL addend from
the input field and uses the supported 72-byte layout. This check also
runs when `mcgrp_offset` is present without `groups`. Keep runtime
assignments and `errno` explicit. Use the full record for a dynamically
initialized object. Both forms are checked again in guest memory.

Use an ID from 19 through 1023 for a dynamic assignment. The reserved
families `VFS_DQUOT` and `pmcraid` use 17 and 18 respectively. Omit all
group fields for a family without multicast groups. For one to 64 groups,
`mcgrp_offset` is the first assigned number. Simultaneous families must
have distinct names, IDs and disjoint group ranges. To supply a rejection
before number assignment, use `errno` 17 or 22 and omit `id` and
`mcgrp_offset`. Unregistration checks the numbers that the guest received.
Socket-private allocation and message delivery are outside this model.

### Register a socket family and 9P transports

The `protocol-O2.ko` fixture registers a family, registers two transports,
removes them in registration order and finally drops the family. The
expected result is 42. The create callbacks remain uncalled.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_p9_family",
    "arguments": [0],
    "driver_registrations": [
      {"sock_family": "family", "family": 24, "create": "create_socket", "errno": 0},
      {"p9_transport": "tcp_transport", "name": "tcp", "create": "create_tcp"},
      {"p9_transport": "fd_transport", "name": "fd", "create": "create_fd"}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

[Linux socket family registration](https://github.com/torvalds/linux/blob/v6.12/net/socket.c#L3048-L3094)
takes a [table](https://github.com/torvalds/linux/blob/v6.12/include/linux/net.h#L219-L224)
and removes it by family number. NeverD accepts the
[family range 0 through 45](https://github.com/torvalds/linux/blob/v6.12/include/linux/socket.h#L228)
for the 24-byte LP64 layout. It checks the family, module owner and create
callback on both calls. For [PPPoX](https://github.com/torvalds/linux/blob/v6.12/drivers/net/ppp/pppox.c#L129-L142)
use `pppox_proto_family`, family 24 and `pppox_create`.

[9P registration](https://github.com/torvalds/linux/blob/v6.12/net/9p/mod.c#L60-L78)
takes a [transport object](https://github.com/torvalds/linux/blob/v6.12/include/net/9p/transport.h#L37-L53)
and returns void. Omit `errno`. For both the 104-byte layout and
the [96-byte layout](https://github.com/torvalds/linux/blob/v7.0/include/net/9p/transport.h#L47-L56)
the model checks the name, owner and create function. The model tracks live registrations by object
address, with distinct active names. It does not construct the kernel's
transport list or open any connections.

For `sock_family`, `p9_transport` and `sysfs_bin`,
`prepare_linux_kernel.py --driver-layouts` checks the registration import,
the accessed fields, the callback signature and the size of each named
module object. Add `--module-btf` when the type lives in a module's split
BTF. Pair it with the kernel that supplied the base types.

For a statically initialized table you can omit `create`, `read`, or
the `function` of a deferred work item when using `--driver-layouts`.
For `sock_family` you can also omit `family` if the initialized table
has a local `create` function and points to its own `__this_module`.
The tool reads the absolute pointer relocation for the BTF member.
`relocs --json` reports the ELF `symbol_type` and, for a symbol defined
in an ordinary section, `symbol_section` and `symbol_value`. These identify
the referenced section and offset before adding the relocation addend.
For a named entry such as `.cfi_jt` the exact function name is retained.
A section reference must identify one symbol at the computed address.
Supply the callback explicitly for runtime initialization or ambiguous
names. In all cases the executor compares the relocated guest pointer
with the declared function address.

For i386 REL, `relocs --json` reports the signed `implicit_addend` for
complete `R_386_32`, `R_386_PC32` and `R_386_PLT32` fields in allocated
`PROGBITS` sections. This value comes from the file before relocation.
The separate `addend` field stays zero for REL. A `hex` query reads the
mapped image and can already contain the final pointer.

### Remove a proc directory tree

For `proc_mkdir` and `kobject_create_and_add`, declare a single component,
its parent and the returned directory handle. A zero parent selects the
namespace root. Use a distinct unmapped, eight-byte-aligned value for a
successful allocation, or zero for a null result. The parent can be an
earlier directory of the same kind or a borrowed handle. For a borrowed
root such as `acpi_root_dir`, provide the same pointer via `import_data`
in the target's byte order and pointer width. The guest handles are opaque.
No host directories are created.

[`remove_proc_entry`](https://github.com/torvalds/linux/blob/v7.0/fs/proc/generic.c#L665-L768) matches a name and parent and requires
an empty directory here. `proc_remove` uses a handle, and
`remove_proc_subtree` uses a name and parent. Both remove children first,
ordered by component length and then by bytes. Unknown or released
directories stop execution. This `driver_files-O2.ko` example returns
`0x2A` on i386, x86-64 and arm64. The release order is `a`, `z`, `stats`,
then `driver`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_proc_directories",
    "arguments": [5],
    "driver_registrations": [
      {"proc_mkdir": "driver", "parent": "0x4A000000", "directory": "0x4B000000"},
      {"proc_mkdir": "stats", "parent": "0x4B000000", "directory": "0x4B001000"},
      {"proc_mkdir": "z", "parent": "0x4B000000", "directory": "0x4B002000"},
      {"proc_mkdir": "a", "parent": "0x4B000000", "directory": "0x4B003000"}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

### Track a sysfs object and its parent

Each successful creation starts with one reference. A child holds a
reference to its declared parent. [`kobject_del`](https://github.com/torvalds/linux/blob/v6.1/lib/kobject.c#L562-L644) detaches an
object and drops its parent reference. A detached object remains active
until the last `kobject_put`. Final release of an attached object also
detaches it. `kobject_get` and `kobject_get_unless_zero` retain a live
object. The report includes `references`, `detached` and, after the last
put, `release_order`.

This model tracks objects created by `kobject_create_and_add`. Direct
access to object internals, arbitrary sysfs files and deleting a parent
with attached children are outside its scope. The `driver_files-O2.ko`
example drops the caller's reference to the parent first. The child's
final put releases the child, then the parent. Expect `0x2A` and zero
active registrations.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_sysfs_objects",
    "arguments": [5],
    "driver_registrations": [
      {"kobject_create_and_add": "driver", "parent": "0x4A000000", "directory": "0x4B000000"},
      {"kobject_create_and_add": "stats", "parent": "0x4B000000", "directory": "0x4B001000"}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

### Register PCI driver attributes

Run `guest_driver_files` in `driver_files-O2.ko`. The guest registers
`controller`, adds two attributes and removes them before unregistering
the PCI driver. Expect 42 and release orders `[3,2,1]`. On i386 set
both `device_driver_offset` values to 16 for this fixture.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_driver_files",
    "arguments": [0],
    "driver_registrations": [
      {"bus":"pci","driver":"controller","module_name":"guest_files","errno":0},
      {"driver_file":"status","pci_driver":"controller","device_driver_offset":32,
       "name":"status","mode":292,"show":"show_status","errno":0},
      {"driver_file":"level","pci_driver":"controller","device_driver_offset":32,
       "name":"level","mode":420,"show":"show_level","store":"store_level","errno":0}
    ]
  }
}
```

Each [`driver_create_file`](https://github.com/torvalds/linux/blob/v6.1/drivers/base/driver.c#L165-L190)
call names a module `driver_attribute` and an active PCI driver.
The offset is measured from the start of `struct pci_driver` to
its `driver` field. JSON modes 292 and 420 mean octal 0444 and 0644.
Supply `show` for read access and `store` for write access.
The name, mode, parent pointer and both callback pointers are checked
at registration and removal. The callbacks are not invoked and no host
sysfs files are created. Remove each active attribute explicitly before
`pci_unregister_driver`.

For a real LP64 module, `--driver-layouts` can fill `device_driver_offset`
from matching BTF and resolve missing static callbacks from relocations.
For i386 supply the offset and use the 16-byte `driver_attribute` layout.
For example, setting the second attribute's `errno` to 16 makes this
guest release only the first attribute and its PCI driver and return 16.

### Register and read a binary sysfs attribute

Use `binattr-O2.ko` to test a module that reads three bytes starting at
offset one. The result is 42 after checking the bytes, the unchanged
neighboring bytes and an empty read at EOF.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_sysfs_binary",
    "arguments": [0],
    "import_data": {"kernel_kobj": {"size": 4096, "bytes_hex": "0050341200000000"}},
    "import_kinds": {"sysfs_bin_attr_simple_read": "function"},
    "driver_registrations": [
      {"sysfs_bin": "new_attr", "parent_symbol": "kernel_kobj", "name": "guest.bin",
       "read": "sysfs_bin_attr_simple_read", "errno": 0}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

The [binary attribute](https://github.com/torvalds/linux/blob/v6.12/include/linux/sysfs.h#L277-L290)
requires mode 0444, a nonempty bounded extent and a single read callback.
The supported LP64 sizes are [56](https://github.com/torvalds/linux/blob/v5.10/include/linux/sysfs.h#L157-L167),
64 and 72 bytes with a 16-byte `attribute`, or 88 and 96 bytes
with a 40-byte `attribute`. The imported pointer names an opaque
parent. The example stores the little-endian value `0x12345000` in the
first word of `kernel_kobj`. The parent, name, reader, private data and
size must remain consistent through removal.

For [older kheaders modules](https://github.com/torvalds/linux/blob/v6.12/kernel/kheaders.c#L28-L51)
specify `kheaders_attr`, `kheaders.tar.xz` and the local `ikheaders_read`
function. [Newer modules](https://github.com/torvalds/linux/blob/v6.18/kernel/kheaders.c#L29-L38)
may import [`sysfs_bin_attr_simple_read`](https://github.com/torvalds/linux/blob/v6.18/fs/sysfs/file.c#L762-L769).
When `read` is omitted, `--driver-layouts --import-addresses` also
declares that function if the reader relocation names it. Otherwise
declare this function import explicitly when present. Its bounded reads use
the registered guest data and stop on an invalid range, mismatched parent
or inactive object. No host sysfs file is created.

### Allocate an idle USB request

Use `I386-urb-O2.ko`, `AArch64-urb-O2.ko` or `X64-urb-O2.ko`. The guest allocates a USB
request with space for three isochronous descriptors, checks its two empty
lists and takes and drops a second reference before freeing the request.
The header is initialized separately. The descriptor bytes use the heap's
fill policy.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_requests",
    "arguments": [0, 184],
    "heap": {"size": 4096, "fill": 165},
    "usb_urb_size": 184
  }
}
```

Set `usb_urb_size` to `"btf"` with `prepare_linux_kernel.py --driver-layouts`
to check `struct urb`, `kref` and the 16-byte descriptor against the kernel.
Use `--module-btf` for a standalone module with these types. The supported
header sizes are 124 or 132 bytes on i386 and 184, 192, 216 or 224 bytes on
LP64. On i386 the two list heads start at bytes 20 and 28 and contain
32-bit links. Set both `usb_urb_size` and the second fixture argument
to the selected size, for example 132 on i386 with 64-bit DMA addresses.
`usb_init_urb`
requires a sole reference, and `usb_get_urb` and `usb_free_urb` validate the
idle header. Direct `kfree`, a second free or an externally changed header
stops the run. The `usb_urbs` report counts allocations, failures, frees,
live requests and outstanding references. There is no submission, device
traffic or completion callback.

### Register a UART driver

Use `I386-uart-O2.ko`, `X64-uart-O2.ko` or `AArch64-uart-O2.ko`. The
guest checks that registration publishes two different handles and that
unregistering clears both, then returns 42.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_serial",
    "arguments": [0],
    "driver_registrations": [
      {"uart_driver": "sample", "driver_name": "uart-demo", "dev_name": "ttyTest",
       "major": 0, "minor": 0, "nr": 32, "state": "0x35000000",
       "tty_driver": "0x35100000", "errno": 0}
    ]
  }
}
```

The module must own the descriptor. Its strings and minor range must match
the record, the console must be null, and both private pointers must start
null. `state` and `tty_driver` are opaque, distinct, aligned guest identities.
Use `"errno":12` without handles to model failure of the first allocation.
`--driver-layouts` checks the LP64 fields against kernel BTF. The i386
descriptor uses 36 bytes. Serial port enumeration and traffic are outside
this model.

### Allocate character device numbers

Run `guest_characters` in `I386-character-O2.ko`, `X64-character-O2.ko`
or `AArch64-character-O2.ko` to exercise both forms of
[character device registration](https://github.com/torvalds/linux/blob/v6.12/fs/char_dev.c#L178-L287).

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_characters",
    "arguments": [0],
    "driver_registrations": [
      {"chrdev_region": "demo", "major": 0, "minor_start": 7, "count": 5,
       "devt": "first", "assigned_major": 240, "errno": 0},
      {"chrdev": "ports", "ops": "operations", "major": 0, "minor_start": 3,
       "count": 16, "assigned_major": 511, "errno": 0},
      {"chrdev_region": "fixed", "major": 240, "minor_start": 12, "count": 2, "errno": 0},
      {"chrdev": "aux", "ops": "operations", "major": 240, "minor_start": 14,
       "count": 1, "errno": 0}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

`chrdev_region` reserves a range. With `major` zero, `alloc_chrdev_region`
writes the first device number to a writable four-byte location on
success. An optional `devt` names that exact module object. With a fixed
major, use `register_chrdev_region` without `devt`. A `chrdev` record
matches `__register_chrdev` and its `file_operations` object. The owner
must point to `__this_module` unless `owner_is_null` explicitly requires
zero. Success returns the allocated major for a dynamic `chrdev` and
zero for a fixed one. On i386 the owner occupies the first four bytes.
The register arguments end after the count for `__register_chrdev`.
The name and operations pointers follow on the guest stack.

Each range must fit within one major below 512 and use the
[20-bit minor field](https://github.com/torvalds/linux/blob/v6.12/include/linux/kdev_t.h#L6-L11).
Only a successful dynamic request supplies `assigned_major`. Use 234–254
or 384–511, respecting the [allocator's bucket checks](https://github.com/torvalds/linux/blob/v6.12/fs/char_dev.c#L61-L80).
Live TTY and character ranges share the same number space. Release must
match the registration kind, range and, for `__unregister_chrdev`, name.
The report includes `devt_address` or `ops_address` when applicable.
Changing the second record to `"errno":16` and deleting its assigned major
exercises the guest's rollback of the first allocation.

### Create a device in a registered class

The same three fixtures expose `guest_class_devices`. The guest registers a
static class, formats the name `ttyN7`, removes the device and then releases
the class. The return value is `0x2A`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_class_devices",
    "arguments": [0],
    "driver_registrations": [
      {"class":"port_class","errno":0},
      {"device_create":"ttyN7","class_record":0,"major":240,"minor":7,
       "device":"0x4B100000","errno":0}
    ]
  }
}
```

- [`device_create`](https://github.com/torvalds/linux/blob/v6.1/drivers/base/core.c#L3981-L3994) accepts a null parent and null driver data.
  `class_record` is the zero-based position of an earlier `class` or
  `class_create` record. Its registration must be active. The guest pointer,
  complete formatted name and 32-bit `dev_t` must agree with the observation.
  i386 passes the entire variadic call on the stack. The name must be one
  path component. The major and minor occupy 12 and 20 bits, respectively.
- A successful creation returns the supplied aligned, unmapped `device`
  handle. It has no readable `struct device` or host device node. For a
  failure omit `device` and set a positive `errno`. The guest receives an
  error pointer. The report records the class address in either case.
- [`device_destroy`](https://github.com/torvalds/linux/blob/v6.1/drivers/base/core.c#L4043-L4056) takes the active class and the
  matching number. A live name or number cannot be reused within the same
  class. Both `class_unregister` and `class_destroy` require all of the
  class's devices to have been removed.

### Release a module-allocated class

In `AArch64-heapclass-O2.ko` or `X64-heapclass-O2.ko` the module allocates a
zeroed class, sets the name and callbacks, then registers and unregisters it.
The release callback frees the class exactly once and the caller returns 42.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_heap_class",
    "arguments": [0, 120],
    "heap": {"size": 4096, "fill": 165},
    "driver_registrations": [
      {"heap_class": "guest", "class_size": 120,
       "class_release": "guest_class_release",
       "dev_release": "guest_dev_release", "errno": 0}
    ]
  }
}
```

`heap_class` is the literal class name. `class_release` and the optional
`dev_release` are module function symbols. The supervisor checks the full
object, allocation size and identity at registration and removal. The keyed
`__class_register` takes 120 or 152 bytes, and `class_register` takes 96 or
128. Use `--driver-layouts` with matching BTF to supply the size. Only the
named class release runs, on the caller's guest stack. It must call `kfree`
on this class. A registration error leaves cleanup to the module.

### Create and destroy a device class

This example uses dynamic class storage in `X64-character-O2.ko` or
`AArch64-character-O2.ko`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_device_class",
    "arguments": [0, 0],
    "heap": {"size": 4096, "fill": 165},
    "driver_registrations": [
      {"class_create": "demo", "class_size": 96, "class_release": "0x38100000", "errno": 0}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

[`class_create`](https://github.com/torvalds/linux/blob/v6.12/drivers/base/class.c#L250-L289)
allocates a zeroed class of 96 or 128 bytes on the declared heap. It
preserves the guest's name pointer and installs the opaque release
identity. This lets the guest set its own groups and event handler.
For [`__class_create`](https://github.com/torvalds/linux/blob/v6.1/drivers/base/class.c#L212-L237),
pass `[0,1]` in this fixture, select 120 or 152 bytes, and add
`"class_private":"0x38200000","dev_kobj":"0x38300000"`. The older call
also checks the module and lock class key. `--driver-layouts` verifies
the imported API, the selected class layout and the offset of
`file_operations.owner` when relevant.

Successful creation requires aligned, unmapped identities. To inject
an error, omit these handles and supply a positive `errno`. The caller
receives an error pointer. Only `class_destroy` can release a created
class. The model checks the retained identity fields and tracks the heap
allocation. It creates no host device, sysfs node or file descriptor.

### Unwind a misc device and LED triggers

Bind `I386-drivers-O2.ko`, `X64-drivers-O2.ko` or `AArch64-drivers-O2.ko`
as `demo`. The guest returns `0xC` after the second trigger fails. In the report, `led_a` has
`release_order` 1 and `misc_device` has 2. No device is left active.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_accessories",
    "arguments": [0],
    "driver_registrations": [
      {"misc": "misc_device", "errno": 0},
      {"led_trigger": "led_a", "errno": 0},
      {"led_trigger": "led_b", "errno": 12}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

[`misc_register`](https://github.com/torvalds/linux/blob/v6.12/drivers/char/misc.c#L199-L258)
and [`led_trigger_register`](https://github.com/torvalds/linux/blob/v6.12/drivers/leds/led-triggers.c#L286)
each take one writable object. Pair them with `misc_deregister` and
`led_trigger_unregister` respectively. Supply the object key, `errno` and
optionally `dependency_id` for an object in a managed dependency.
Classes, misc devices, LED triggers and bus drivers can
share one ordered list. The guest must perform its own unwind, as in
[rfkill initialization](https://github.com/torvalds/linux/blob/v6.12/net/rfkill/core.c#L1326-L1369).
The model leaves minor numbers, internal lists and trigger callbacks alone.

For `led_trigger_register_simple`, use a record such as
`{"led_trigger_simple":"trigger_slot","name":"test-tx","trigger":"0x32000000"}`.
The helper writes the result into a writable pointer-sized slot. A nonzero
handle must be unmapped. Zero records a failed registration.
`led_trigger_unregister_simple` takes the resulting value and accepts null.

### Run one kernel thread

Run `AArch64-thread-O2.ko` with the following configuration. The worker increments
`steps` twice, yields to its caller and adds ten on exit. The caller checks the
counter and the worker's signed result (`-37`), then returns 42.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_worker_example",
    "current_task": {"size": 4096},
    "shadow_call_stack": true,
    "kernel_thread": {
      "function": "guest_threadfn", "data": "steps",
      "name": "guest-test", "node": -1, "errno": 0,
      "task": {"size": 4096}, "stop_check": 2
    }
  }
}
```

For `X64-thread-O2.ko` remove `current_task` and `shadow_call_stack` and add
`"per_cpu":{"size":4096},"import_data":{"const_current_task":{"size":8,"per_cpu_offset":0}}`
to the environment. For `I386-thread-O2.ko` just remove the two arm64 fields.
The worker has its own stack and shares guest memory and the execution budget.
On arm64 the worker task must match the parent task size when supplied, and
`--current-task` prepares both from the same BTF. A supplied x86 current task
import must identify one pointer in the per-CPU area. An omitted task page
leaves the worker handle opaque.

The standalone module calls `kthread_create_on_node` with a function symbol,
a null pointer (use `"data":0`) or a data symbol, an explicit node and a
literal name of at most 15 bytes without percent signs. Error 4 or 12 returns
an error pointer and excludes `task`, `wake_queue`, `stop_check`, `bind_cpu` and `nice`.
The first `wake_up_process` runs the worker. With `wake_queue` it instead
makes the worker ready until the caller successfully calls `__wake_up` on
that named empty queue. This requires `qspinlock` and a matching
`waitqueue_abi` or GKI profile. At the selected one-based `kthread_should_stop`
check the caller resumes. A matching `kthread_stop` answers the suspended
check with true, runs the worker to its return and receives its signed result.
Stopping before any wake returns `-EINTR`. Without a stop check the worker
can return independently. The report retains the actual state if the module
leaves a worker ready or paused. There is no host scheduler, blocking sleep,
second worker or automatic teardown.

### Run a worker inside a CPU callback

Use `AArch64-thread-O2.ko`. The startup callback binds the worker to guest
CPU 0, wakes it and regains control at the second stop check. The teardown
callback stops the same worker. The fixture checks that each callback recovers
its own task and returns 42 after teardown.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_cpu_thread",
    "arguments": [8],
    "current_task": {"size": 4096},
    "shadow_call_stack": true,
    "kernel_thread": {
      "function": "guest_threadfn", "data": "steps", "node": 0, "errno": 0,
      "name": "guest/0", "name_format": "guest/%d", "bind_cpu": 0, "nice": -20,
      "task": {"size": 4096}, "stop_check": 2
    },
    "driver_registrations": [
      {"cpuhp": "guest:thread", "state": 201, "dynamic_end": 231,
       "assigned_state": 205, "multi_instance": false, "online_cpu": 0,
       "startup": "cpu_thread_start", "teardown": "cpu_thread_stop", "errno": 0}
    ]
  }
}
```

On x86-64 use the same per-CPU changes as in the preceding example. On
i386 also omit `driver_registrations`. The i386 fixture calls the two
functions directly. Optional `name_format` accepts a single final `%d`
or `%u` with argument 0. The rendered text must match `name`. With
`bind_cpu: 0` the guest must call `kthread_bind` once before waking the
thread. A configured `nice` from −20 to 19 permits one matching
`set_user_nice` call by the worker. The report shows `bound_cpu` and
`nice` when observed. The host affinity and scheduler stay unchanged.

### Queue and cancel deferred work

Bind `I386-drivers-O2.ko`, `X64-drivers-O2.ko` or `AArch64-drivers-O2.ko`
as `demo`. With argument 0, `guest_deferred` returns
`0x2A` after two queue and cancel cycles. Argument 2 returns with one
item still pending. Inspect `deferred_work.pending` even on a failed run.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_deferred",
    "arguments": [0],
    "deferred_work": [
      {"work": "task", "function": "worker", "queue": "0x4B000000", "cpu": 32}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

A standalone module can declare 1 to 64 ordinary work items.
`work` and `function` name the module's writable `work_struct` and
executable callback. `queue` is an 8-byte aligned nonzero guest identity
that fits the guest pointer size outside the error range, and
`cpu` is the exact nonnegative C `int` passed to
[`queue_work_on`](https://github.com/torvalds/linux/blob/v6.12/kernel/workqueue.c#L2215-L2229).
The fixture uses 32 as the unbound CPU value. Use the guest build's
value, independent of the host CPU count. For a queue pointer imported
from `system_wq`, supply that identity in little-endian order at the
start of its `import_data` page.

Each item begins with a guest word holding the idle value, an empty
self-linked list and the declared function. The pool ID occupies at most
31 bits. Its shift is [5 in Linux 6.1](https://github.com/torvalds/linux/blob/v6.1/include/linux/workqueue.h#L61-L79)
or [21 with a 16-bit disable count](https://github.com/torvalds/linux/blob/v6.12/include/linux/workqueue.h#L46-L66).

| Guest | List offsets | Function offset | Idle with shift 5 | Idle with shift 21 |
| --- | --- | --- | --- | --- |
| i386 | 4, 8 | 12 | `0xFFFFFFE0` | `0xFFE00000` |
| x86-64, arm64 | 8, 16 | 24 | `0xFFFFFFFE0` | `0xFFFFFFFE00000` |

A successful queue sets only the pending bit. A second queue returns false.
[`cancel_work_sync`](https://github.com/torvalds/linux/blob/v6.12/kernel/workqueue.c#L4074-L4085)
clears pending and returns whether it cancelled an item. The report
counts enqueues, duplicate queues, cancellations and idle cancels
separately. The worker never runs. This covers cancellation before a
worker can start. Disabled work, debug object layouts,
direct inspection of pool internals and concurrent execution are unsupported.

### Queue and cancel delayed work

Load `I386-delayed_work-O2.ko`, `X64-delayed_work-O2.ko` or
`AArch64-delayed_work-O2.ko` as `demo`. This example queues a static
item twice, changes its deadline, cancels it and tests an immediate
requeue. It returns `0x2A` with two successful enqueues, two cancellations,
two modifications of pending work and one duplicate queue.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_delayed",
    "arguments": [0, 1003],
    "jiffies": 1003,
    "import_kinds": {"delayed_work_timer_fn": "function"},
    "deferred_work": [
      {"work": "first", "function": "worker", "queue": "0x4b000000", "cpu": 32}
    ],
    "module_timers": {
      "poison_delta": 0,
      "items": [{"delayed_work": "first", "initial": "static"}]
    }
  }
}
```

A [delayed work item](https://github.com/torvalds/linux/blob/v6.12/include/linux/workqueue.h#L103-L110)
contains a work item and a timer. Use the same name and optional
`dependency_id` in both lists. The work function is module code.
`delayed_work_timer_fn` is a function import. For `DECLARE_DELAYED_WORK`
use `initial: "static"`. For a zeroed symbol initialized by
`INIT_DELAYED_WORK` use `"zero"`. The latter must receive the expected
timer function and `TIMER_IRQSAFE` flag. Add `"deferrable": true`
for a deferrable item with a [separate timer base](https://github.com/torvalds/linux/blob/v6.12/kernel/time/timer.c#L907-L916).
Use the guest's positive `WORK_CPU_UNBOUND` for `cpu`, with a fixed
`jiffies` value and no simulated delays. Bound CPUs, timer migration,
timer firing and worker execution are outside this model.

- [`queue_delayed_work_on`](https://github.com/torvalds/linux/blob/v6.12/kernel/workqueue.c#L2317-L2384)
  returns false for an already pending item. A zero delay leaves the
  timer idle. A positive delay sets the queue, CPU and expiry in guest
  memory. A change to the pending bit and the timer links commits together.
- [`mod_delayed_work_on`](https://github.com/torvalds/linux/blob/v6.12/kernel/workqueue.c#L2387-L2418)
  returns whether the item was pending. Rearming moves it to the front
  of its timer bucket, even if the bucket number stays the same.
- [`cancel_delayed_work` and `cancel_delayed_work_sync`](https://github.com/torvalds/linux/blob/v6.12/kernel/workqueue.c#L4090-L4122)
  report whether a pending item was cancelled. `flush_delayed_work` on
  an idle item returns false. A pending flush stops with the state intact.

#### Work embedded in a device

On i386, `--driver-layouts --module-btf` checks the 16-byte `work_struct`,
20-byte `timer_list` and 44-byte `delayed_work`. For a named container it
also checks the exact member type, size and 4-byte alignment. Without module
BTF, supply explicit sizes and offsets for an embedded item.

If there is no standalone symbol, provide a private zeroed device object.
For example, on an arm64 or x86-64 build where `WORK_CPU_UNBOUND` is 32
and the no-pool ID starts at bit 21, use the following `deferred_work`
entry with `--driver-layouts --module-btf --import-addresses`.

```json
{
  "work": "poll_work",
  "function": "rfkill_poll",
  "queue": "0x4b001000",
  "cpu": 32,
  "container": {"type": "rfkill", "pool_shift": 21}
}
```

Pair it with `{"delayed_work":"poll_work","initial":"initialized"}` in
`module_timers.items`. The preparation script looks up `struct rfkill`
and its `poll_work` member in the paired BTF. It replaces `type` with the
device `size`, member `offset` and `member_size` in bytes. In raw execution
JSON give these numbers explicitly. The supported member sizes are 44
on i386 and 88, 104 or 136 on LP64. The 136-byte Android layout uses a
56-byte timer. Verify `pool_shift` (5 or 21) against the actual initializer.

Each container occupies up to 64 KiB outside the guest heap. Inspect
`deferred_work.items[].container.base` at the `loaded` pause. The first
object starts at `0x30400000` and subsequent objects follow at 4 KiB
boundaries. The supervisor initializes the work and timer. Populate the
other device fields needed by the selected function before invoking it.
For example, [rfkill polling](https://github.com/torvalds/linux/blob/v6.12/net/rfkill/core.c#L825-L851)
reads `ops->poll` and the suspended flag. The observed queue identity must
match the value stored in `system_power_efficient_wq`. No host device is
registered.

### Flush an idle work item

In `drivers-O2.ko`, `guest_flush` returns 42 when the item is idle and its
data word stays unchanged.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_flush",
    "arguments": [0],
    "deferred_work": [{"work": "task", "function": "worker"}]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

Omit `queue` and `cpu` together to allow checks on an idle item only.
The [flush operation](https://github.com/torvalds/linux/blob/v6.12/kernel/workqueue.c#L3942-L3957)
returns false for a verified idle item. If work is pending, execution
stops with its pending bit intact. A queued item would require running
the worker. A call to `queue_work_on` needs both fields.

During [9pnet_fd shutdown](https://github.com/torvalds/linux/blob/v6.12/net/9p/trans_fd.c#L1132-L1139),
declare `p9_poll_work` and `p9_poll_workfn` as the work and function.
The guest checks the item before removing the TCP, Unix and FD transports.

### Trace initialization and cleanup

Save the [five-bus example](#replay-driver-registration) as `driver.json`. Run the
[driver trace](../scripts/trace_linux_driver.py) from the repository root
with the CPU-enabled library and the fixture built by `NeverDLinuxKernelFixtures`.

```sh
python3 scripts/trace_linux_driver.py --library build/bin/libneverd.so \
  --options driver.json build/unittests/emulation/kernel-fixtures/X64-drivers-O2.ko
```

When configured, each snapshot also shows the guest heap, firmware
lifetimes and how much of each delay, register, SMBus, USB control or random input
has been consumed. Compare `heap.live` before and after cleanup. The
last snapshot on a stopped run retains the resources still held.

The script adds stage pauses and preserves the execution limits.
Use `AArch64-drivers-O2.ko` for arm64. Inspect `stages` in order.
`loaded` lists pending objects. `returned` shows the signed `init_status`
and any releases performed by `init_module`. With `cleanup: true`,
a zero status leads to `cleaned` after `cleanup_module` returns. A
nonzero status skips that call. A completed guest makes the command exit
with zero even if initialization failed. A stop such as an object mismatch
or an exhausted budget gives a nonzero exit code, the last snapshot and
the reason in `stop`. A setup error goes to standard error.

To trace providers, use `execution.json` from the
[linked bus driver](#bind-a-bus-driver-to-a-linked-kernel) and save the
[dependency example](#run-selected-module-dependencies) as `life.json`.
The two commands below run independent examples. Replace all `X64` prefixes
with `I386` or `AArch64` to switch architectures.

```sh
fixtures=build/unittests/emulation/kernel-fixtures
python3 scripts/trace_linux_driver.py --library build/bin/libneverd.so \
  --options execution.json --kernel "$fixtures/X64-linked-bus.elf" \
  "$fixtures/X64-linked-bus-valid.ko"
python3 scripts/trace_linux_driver.py --library build/bin/libneverd.so \
  --options life.json --import-provider "life_bridge=$fixtures/X64-lifecycle-2.ko" \
  --import-provider "life_base=$fixtures/X64-lifecycle-1.ko" "$fixtures/X64-lifecycle-3.ko"
```

Pair `--kernel` with `environment.kernel_id`. The first report includes
`kernel_sha256`, `checked_versions` and `bound_symbols`. Pass one
`--import-provider ID=MODULE` per `dependency_ids` entry. With
`resolve_dependencies` the supervisor resolves `depends=` among the
explicit files. In the second example the order of flags is reversed.
Check `dependencies` at `dependencies_ready` for initialization in link
order and at `dependencies_cleaned` for cleanup in reverse order.
A dependency failure can skip the main entry. Inspect `failed_dependency`
and `stop` before assuming the main driver ran.

For a matching arm64 GKI `cdc_eem.ko` that registers `eem_driver` via
`usb_register_driver`, save this input as `eem.json`. Set `IMAGE` to
the corresponding kernel with BTF and `DRIVER` to the module.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "cpu": {"backend": "unicorn"},
    "symbol": "init_module",
    "cleanup": true,
    "shadow_call_stack": true,
    "driver_registrations": [
      {"bus": "usb", "driver": "eem_driver", "module_name": "cdc_eem", "errno": 0}
    ]
  },
  "run": {"limits": {"instructions": 200000, "events": 2048, "timeout_microseconds": 30000000}}
}
```

```sh
python3 scripts/prepare_linux_kernel.py --neverd build/bin/neverd \
  --kernel "$IMAGE" --gki-from-image --current-task --import-addresses \
  --options eem.json "$DRIVER" > execution.json
python3 scripts/trace_linux_driver.py --library build/bin/libneverd.so \
  --options execution.json "$DRIVER"
```

For the x86-64 GKI build, replace `"shadow_call_stack": true` with
`"per_cpu": {"size": 4096}` and omit `--current-task`. Check the driver
object and module name for your build. Setting `errno` to 19 should yield
`init_status` of −19 and no `cleaned` stage for this driver.

### Declare idle subsystems at teardown

A standalone module can finish the following void calls only when the
corresponding subsystem has explicitly been declared empty.

- `rcu_callbacks` covers [`rcu_barrier`](https://github.com/torvalds/linux/blob/v6.1/kernel/rcu/tree.c#L3676-L3687) with no callbacks in flight.
- `mmu_notifier_callbacks` covers [`mmu_notifier_synchronize`](https://github.com/torvalds/linux/blob/v6.1/mm/mmu_notifier.c#L1036-L1055)
  with no pending notifier releases.
- `vga_switcheroo` covers [`vga_switcheroo_unregister_handler`](https://github.com/torvalds/linux/blob/v6.1/drivers/gpu/vga/vga_switcheroo.c#L246-L260)
  with no active switch, clients or handler.

Each field accepts only `"none"` and applies independently. These declarations
do not schedule callbacks, advance a grace period, switch a GPU or supply a
hardware response. The supervisor reports the declarations and call counts.
Use `I386-modrequest-O2.ko`, `X64-modrequest-O2.ko` or
`AArch64-modrequest-O2.ko` as `demo`. This entry checks all three paths and
returns `0x2A`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_quiet_teardown",
    "arguments": [0],
    "driver_policy": {
      "rcu_callbacks": "none",
      "mmu_notifier_callbacks": "none",
      "vga_switcheroo": "none"
    }
  }
}
```

### Record a guest kernel warning

Use `X64-warnings.ko` or `AArch64-warnings.ko` as `demo`. For
`I386-warnings.ko` change `layout` to `absolute`. The entry reads back the
guest taint mask after one warning and returns `0x200`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "init_module",
    "driver_policy": {"taint": {"initial": 0, "panic_on_taint": 0}},
    "kernel_warnings": {
      "layout": "relative",
      "panic_on_warn": false,
      "sites": [
        {"offset": 0, "file": "drivers/guest/example.c", "line": 42,
         "message": "Example device unavailable\n"}
      ]
    }
  }
}
```

Supply `driver_policy.taint` and 1 to 64 sites in the main module's writable
`__bug_table`. An offset is in bytes from the start of that section. Supply
the exact source file, line (1–65535) and literal message, including any
trailing newline. File and message must each be 1 to 512 UTF-8 bytes with no
NUL. A message containing `%` is unsupported. A linked `kernel_id` is
unsupported.

| Layout | Bytes | Checked diagnostic path |
| --- | ---: | --- |
| `absolute` | 12 | i386 `__warn_printk` followed by `UD2` |
| `relative` | 12 | PC-relative fields, `__warn_printk` then x86 `UD2` or arm64 `BRK #0x800` |
| `relative-format` | 16 | x86-64 `__SCT__WARN_trap` with a pointer to the entry and an embedded format offset |

The older form accepts only flags `0x909`. The static call uses `0x913`
and records `BUGFLAG_DONE` on the first call. For `X64-warnings-once.ko`
use `relative-format`. The same site executes twice and reports one
diagnostic and one suppression. The model checks the relocated fields,
direct call, return address, source and message against module memory.
Unlisted calls, fatal `BUG` entries and other trap opcodes cannot resume
through this model. Guest code bytes are unchanged.

`kernel_warnings.sites` reports the guest entry address, PC, `reported`
and `suppressed` counts. Each new warning appends a level-4 `printk`
record. With `panic_on_warn` set, execution stops here before setting bit
9. Otherwise the guest gains `TAINT_WARN` and the updated mask is tested
against `panic_on_taint`. See [the panic order](https://github.com/torvalds/linux/blob/v6.1/kernel/panic.c#L561-L594)
and [the once flag](https://github.com/torvalds/linux/blob/v7.0/lib/bug.c#L209-L232).

### Track guest kernel taint

The `guest_taint` entry in `drivers-O2.ko` starts with bit 12 set, adds bit 2
twice and checks for `0x1004`. Each session has its own mask. The example
returns 42 on i386, x86-64 and arm64.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_taint",
    "arguments": [0],
    "driver_policy": {
      "taint": {"initial": "0x1000", "panic_on_taint": 0}
    }
  }
}
```

Both masks are required. The model accepts [flags 0 through
18](https://github.com/torvalds/linux/blob/v6.1/include/linux/panic.h#L47-L78)
and supports `test_taint`, `get_taint` and `add_taint` with
`LOCKDEP_STILL_OK`. When the updated mask intersects `panic_on_taint`,
execution stops with `panicked: true` in the report. The host kernel is
never queried or modified. See [the kernel implementation](https://github.com/torvalds/linux/blob/v6.1/kernel/panic.c#L449-L460).

### Set driver startup options

Bind `I386-drivers-O2.ko`, `X64-drivers-O2.ko` or `AArch64-drivers-O2.ko` as `demo`. This
example returns `0x6` and records one line, `video 1:1`, in `printk`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_driver_policy",
    "driver_policy": {
      "usb_disabled": false,
      "firmware_drivers_only": true,
      "drm_debug": "0x8"
    }
  },
  "run": {"limits": {"instructions": 10000}}
}
```

Use `driver_policy` for a standalone module. Each setting is optional.
A query for an omitted setting stops execution. These values are local
to the guest and do not change the host’s boot configuration.

- `sysfs_links` lists up to 64 distinct parent and name pairs, for example
  `[{"parent":"platform_bus","name":"vhci_hcd","present":false}]`.
  Declare the parent as `opaque` in `import_kinds`. Each matching
  `sysfs_remove_link` sets `present` to false and increments `remove_calls`
  even if the link was already absent. Unknown pairs stop execution.

- `usb_disabled` answers [usb_disabled()](https://github.com/torvalds/linux/blob/v6.1/drivers/usb/core/usb.c#L48-L59).
- `hyperv_initialized` supplies the boolean result of
  [hv_is_hyperv_initialized()](https://github.com/torvalds/linux/blob/v6.1/include/asm-generic/mshyperv.h#L240).
  For example, [the Hyper-V PCI driver](https://github.com/torvalds/linux/blob/v6.1/drivers/pci/controller/pci-hyperv.c#L3771-L3789)
  returns `-ENODEV` before registering when this is false. A true result
  lets the driver continue. Any VMBus registration still requires its own
  observation. No hypercalls, interrupts or host devices are provided.
- `firmware_drivers_only` answers both [drm_firmware_drivers_only()](https://github.com/torvalds/linux/blob/v6.1/drivers/gpu/drm/drm_nomodeset.c#L5-L11)
  and [video_firmware_drivers_only()](https://github.com/torvalds/linux/blob/v7.0/drivers/video/nomodeset.c#L6-L12).
  A module can reject registration or choose its own fallback.
- `drm_debug` is the [category mask](https://github.com/torvalds/linux/blob/v7.0/include/drm/drm_print.h#L138-L156)
  for `___drm_dbg` and [`__drm_dev_dbg`](https://github.com/torvalds/linux/blob/v7.0/drivers/gpu/drm/drm_print.c#L312-L329)
  with a null descriptor. It has 32 bits on i386 and 64 on x86-64 and
  arm64. Enabled categories record formatted text, level 7 and
  `drm_category`. The device variant also records the `device` argument
  as a guest address. Disabled categories skip the format string and
  device checks. Dynamic DRM descriptors are unsupported.
- `"debugfs":"off"` selects [disabled debugfs](https://github.com/torvalds/linux/blob/v6.12/fs/debugfs/inode.c#L882-L905).
  `debugfs_initialized` is false and `debugfs_lookup` returns null.
  Directory and regular file creation return
  [`ERR_PTR(-EPERM)`](https://github.com/torvalds/linux/blob/v6.12/fs/debugfs/inode.c#L322-L328).
  This includes [full and short file operations](https://github.com/torvalds/linux/blob/v7.0/fs/debugfs/inode.c#L342-L350)
  and the unsafe variant. [`debugfs_create_blob`](https://github.com/torvalds/linux/blob/v6.12/fs/debugfs/file.c#L1082-L1088)
  masks the mode to permissions and returns the same error pointer.
  `debugfs_create_file_size` and `debugfs_lookup_and_remove` have no effect.
  The void [value and array helpers](https://github.com/torvalds/linux/blob/v6.12/fs/debugfs/file.c#L514-L1245)
  with prefix `debugfs_create_` and suffix `u8`, `u16`, `u32`, `u64`,
  `x8`, `x16`, `x32`, `x64`, `size_t`, `atomic_t`, `str`, `regset32`
  or `u32_array` check for a regular file mode and leave the data untouched. [`debugfs_remove`](https://github.com/torvalds/linux/blob/v6.12/fs/debugfs/inode.c#L769-L772)
  accepts null and error pointers even without this option. A live
  entry cannot be removed in this mode. No filesystem is created.

With `"debugfs":"off"`, `debugfs_create_bool` and `debugfs_create_ulong`
follow the [selected GKI](android-gki-kernels.md). On both 5.10 branches
they return `ERR_PTR(-EPERM)`. From 5.15 they return `void`. With no GKI,
the default remains `void`. Set `driver_policy.debugfs_bool_ulong_dentry`
to `true` for a build with the older prototypes. The flag requires disabled
debugfs and cannot be combined with a GKI label.

### Match guest DMI identifiers

Bind `X64-dmi-O2.ko` or `AArch64-dmi-O2.ko` as `demo`. The function
returns a stable, read-only pointer to `Beam 7`. It checks a table in
the module, including an exact OEM match.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_dmi",
    "dmi": {
      "bios_date": "",
      "sys_vendor": "NeverD Labs",
      "product_name": "Beam 7",
      "board_name": "K1",
      "oem_strings": ["panel-la"]
    }
  },
  "run": {"limits": {"instructions": 10000}}
}
```

For standalone modules, `dmi` supplies the complete guest inventory.
Use lowercase [field names](https://github.com/torvalds/linux/blob/v6.12/include/linux/mod_devicetable.h#L514-L551)
without the `DMI_` prefix. An omitted identifier is absent, distinct
from an empty string. `"dmi": {}` means no identifiers. Omitting `dmi`
leaves these helpers unavailable. Values may contain up to 4,095 UTF-8
bytes without embedded NUL. Supply up to 128 `oem_strings`.

`dmi_get_system_info` returns an address listed in `dmi.addresses` or
null. `dmi_match` checks exact equality, including two null pointers.
For little-endian i386 and LP64 [system tables](https://github.com/torvalds/linux/blob/v6.12/drivers/firmware/dmi_scan.c#L796-L885),
`dmi_first_match` returns the first matching guest entry and
`dmi_check_system` counts matches. It runs each selected callback on
the guest CPU, passing the matching record address. Zero resumes the
walk at the next entry. A nonzero result ends it and the count includes
the last match. `dmi_first_match` does not dispatch callbacks.
The scan allows 4,096 entries including the terminator. Each entry can
match up to four case-sensitive substrings or exact values. OEM strings
always require an exact match.

### Run DMI callbacks in the guest

Bind `I386-dmi-O2.ko`, `X64-dmi-O2.ko` or `AArch64-dmi-O2.ko` as `demo`.
The first callback changes a later entry so it matches as well. The
second callback returns −7 and `dmi_check_system` returns 3. One of
the three matches has no callback. Set the argument to 1 to visit all
four entries and complete three callbacks.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_dmi_callbacks",
    "arguments": [0],
    "dmi": {"board_name": "K1"}
  },
  "run": {"limits": {"instructions": 10000}}
}
```

`dmi.callbacks_returned` counts completed callbacks for the instance.
The callbacks share the caller's stack and execution budgets. They may
query the inventory. An invalid entry address or another synchronous
callback inside an active callback stops the run.

### Declare imported addresses

Some standalone modules store an external callback or an operations table
pointer even when the selected routine never uses it. A relocation alone
does not establish the kind of an untyped ELF symbol. Use `import_kinds`
when the declaration is known from the matching kernel or module source.
By default it applies to the primary module without `kernel_id`.
A declaration cannot replace a supplied export. To handle references in
a dependency, [enable sharing](#share-external-addresses-across-a-module-group).

The following example runs `guest_imports` from `X64-imports-O2.ko` or
`AArch64-imports-O2.ko` bound as `demo`. It checks pointer equality, calls
`ktime_get` directly and through a callback, and returns `0x2A`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_imports",
    "arguments": [0],
    "monotonic_ns": 42,
    "import_kinds": {
      "ktime_get": "function",
      "deferred_callback": "function",
      "parameter_ops": "opaque",
      "other_ops": "opaque"
    }
  }
}
```

To prepare these declarations from the actual module, use
`--import-addresses` on [the preparation script](../scripts/prepare_linux_kernel.py).
The option reads `headers --module-imports`. Exact address references
become `function` for function symbols or symbols also used by a direct
branch. Other exact identities become `opaque`. An explicit function
declaration can refine an untyped identity. Pure direct calls already
have gates. A reference needing bytes requires an explicit provider or
`import_data`. A conflicting or unused declaration stops preparation.

- `function` gives the symbol one named call gate. The original RAM
  pointers and direct calls share that gate. It does not implement an
  unknown function. Calling `deferred_callback` in this example stops
  execution with its name.
- `opaque` supplies a distinct, unmapped guest address. The module can
  store and compare the identity. Reading or writing the object's contents
  faults. It cannot be a direct call target.
- Each declared name must appear in an allocated relocation. Explicit
  ELF types still apply. The linker accepts exact absolute pointers, arm64
  ADR or ADRP/ADD address materialization, and ordinary direct calls.
  Non-executable tables can also hold a signed offset to the exact
  symbol, measured from the field itself (x86-64 PC32 or arm64
  PREL32/PREL64). For example, an x86-64 `.static_call_sites` record
  can reference a declared trampoline. No call-site patching takes place.
  An interior pointer or a relocation that needs to load actual bytes
  requires a real provider. Undeclared data references still fail to link.
- The environment report includes `declared_imports` with each symbol's
  `kind` and guest `address`. These addresses belong to the workload.

### Run selected module dependencies

Use the three `lifecycle-1.ko`, `lifecycle-2.ko` and `lifecycle-3.ko` fixtures
from one architecture. Assign them the catalogue IDs `life_base`,
`life_bridge` and `demo` respectively. The example works on i386, x86-64 and
arm64. Reading the little-endian 32-bit word at `life_events + 4` after
the last exit gives 123654.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "init_module",
    "cleanup": true,
    "resolve_dependencies": true,
    "dependency_lifecycle": ["life_base", "life_bridge"],
    "share_imports": true,
    "import_data": {
      "life_events": {"size": 4096, "writable": true, "bytes_hex": "00"}
    }
  }
}
```

`dependency_lifecycle` selects a nonempty subset of `dependency_ids` or the
resolved order. Each selected ID occurs once, in link order. The main module
must use `init_module` with no arguments and `cleanup: true`. Every selected
provider must define executable `init_module` and `cleanup_module` functions.
Other providers stay mapped without automatic calls.

After `loaded`, the supervisor enters each selected provider. The
`dependencies_ready` stage precedes the main entry. After `returned` and, on
success, `cleaned`, it calls the initialized providers' exit functions in
reverse order. `dependencies_cleaned` follows the last exit. The report
preserves each provider's addresses, signed status and call order.

A negative dependency status skips the main entry. Previously initialized
providers unwind before a stop that identifies `failed_dependency`. A negative
main status skips only its own exit. For this managed sequence, positive
statuses remain visible and count as initialized, as in
[Linux module loading](https://github.com/torvalds/linux/blob/v6.1/kernel/module/main.c#L2304-L2318).
All calls share one guest and service budget. Unexpected traps and unsupported
imports stop execution immediately. The supervisor does not attempt further
guest calls after such a stop.

### Bind driver objects in a managed dependency

Reuse the three modules from [the dependency example](#run-selected-module-dependencies).
Save this as `life.json` and run the second [trace command](#trace-initialization-and-cleanup).
The value `05` in `life_events` enables registrations. For i386 use
`driver_offset` 4 and the three `I386` files.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "init_module",
    "cleanup": true,
    "resolve_dependencies": true,
    "dependency_lifecycle": ["life_base", "life_bridge"],
    "share_imports": true,
    "import_data": {
      "life_events": {"size": 4096, "writable": true, "bytes_hex": "05"}
    },
    "driver_policy": {"debugfs": "off", "cxl_einj": "off"},
    "driver_registrations": [
      {"dependency_id": "life_base", "bus": "platform", "driver": "life_platform", "errno": 0},
      {"dependency_id": "life_bridge", "bus_type": "life_bus", "errno": 0},
      {"dependency_id": "life_bridge", "device_driver": "life_child",
       "driver_offset": 8, "bus_symbol": "life_bus", "name": "life", "errno": 0}
    ],
    "deferred_work": [
      {"dependency_id": "life_bridge", "work": "life_work", "function": "idle"}
    ]
  }
}
```

The optional `dependency_id` selects one module from `dependency_lifecycle`.
It applies to bus driver records, `bus_type`, `device_driver`, `deferred_work`,
`class`, `misc`, `led_trigger`, `genl_family`, `pernet_device`, `pernet_subsys`
and the notifiers
`netdevice_notifier`, `inetaddr_notifier`, `inet6addr_notifier`,
`pm_notifier`, `cpu_pm_notifier` and `netlink_notifier`.
Without it the primary image supplies the symbols. The chosen image supplies
both the object and its owner or callback. The loader never searches other
images for a same-named object. The record's `owner` identifies the selected
module. The outer `driver_registrations.owner` identifies the primary module.

For [driver_register](https://github.com/torvalds/linux/blob/v7.0/drivers/base/driver.c#L212),
`driver_offset` points from the declared object to a `device_driver` with
three leading pointers for name, bus and owner. Use zero for a direct object.
The bus must already be active in the same module. The supervisor checks all
three fields again on removal. Release the driver before its bus. No device
probe runs. With `--driver-layouts` and `--import-addresses`, pass each
`--import-provider ID=MODULE` in link order. Check the BTF layout of the
matching kernel before using an offset in a different build.

To exercise two more registration types in `life_base`, change
`life_events.bytes_hex` to `"09"` and insert the two records below
immediately after the platform driver. The three modules have
same-named local objects. Check that both addresses come from
`life_base` and the release orders of all five records are 5 to 1.

```json
[
  {"dependency_id": "life_base", "misc": "life_misc", "errno": 0},
  {"dependency_id": "life_base", "led_trigger": "life_led", "errno": 0}
]
```

If a provider uses `INIT_WORK` at runtime, set `function` in the
corresponding `deferred_work` item. For example, `rfkill` initializes
`rfkill_global_led_trigger_work` with `rfkill_global_led_trigger_worker`
at runtime. The BSS object contains no static callback relocation.
The supervisor checks the address written by the guest before queueing.

The example also registers and removes an idle work item using the
[single CXL protocol error handler](https://github.com/torvalds/linux/blob/v7.0/drivers/acpi/apei/ghes.c#L712-L730).
The supervisor checks the declared work object and callback. A second
registration or removal without the matching registration returns `-22`.
`deferred_work.items[].cxl_cper` counts successful transitions. No record
is delivered and no worker runs. The only supported `cxl_einj` value is
`"off"`, which answers the [availability query](https://github.com/torvalds/linux/blob/v7.0/include/cxl/einj.h#L38)
with false. With `debugfs` off, [debugfs_create_bool](https://github.com/torvalds/linux/blob/v7.0/fs/debugfs/file.c#L947-L953)
creates no entry. At `dependencies_ready` expect three active registrations
and one registered work item. At `dependencies_cleaned` expect zero active
registrations and one idle cancellation.

### Share external addresses across a module group

Use `--import-provider ID=MODULE` once per dependency, prerequisites first.
The ID is its name in the execution catalogue. Supply the same files under
the same IDs at execution time. Keep `kernel_id` and `resolve_dependencies`
out of this example. Preparation reads the listed files and does not add
them to the catalogue or run any module.

With `--import-addresses`, the script resolves each file against
earlier exports before checking `--per-cpu`, `--tty-termios` and
`--bitmap-abi`. These options can therefore select a kernel symbol
needed only by a dependency. If two modules request CRCs for the same
external symbol they must agree. A real provider definition takes
precedence over a kernel symbol with the same name.

For example, if an x86-64 module imports only the stack guard and a
dependency also uses `__preempt_count` and `cpu_number`, `--per-cpu`
places all three slices into one template. Omit manually allocated
`import_data` pages and `import_kinds` for those symbols. Verify that
their reported addresses equal `per_cpu_base` plus the corresponding
offsets. The template contains initial values. Runtime task placement
and later writes still need guest evidence.

Try the `shared-user.ko` and `shared-provider.ko` fixtures with the same
architecture prefix. Set `USER_KO` and `PROVIDER` to their paths and
`KERNEL` to the matching linked ELF. Save the input as `inputs.json`.

```json
{
  "environment": {
    "cpu": {"backend": "unicorn"},
    "symbol": "init_module",
    "import_kinds": {"strlen": "function"},
    "import_data": {
      "shared_data": {"size": 4096, "writable": true, "bytes_hex": "28"}
    }
  }
}
```

```sh
python3 scripts/prepare_linux_kernel.py --neverd build/bin/neverd \
  --kernel "$KERNEL" --options inputs.json --module-id consumer \
  --import-addresses --import-provider support="$PROVIDER" "$USER_KO" \
  > execution.json
```

The script checks architectures, release tokens, dependency order and
available version pairs. It writes `dependency_ids`, omits symbols resolved
by earlier exports and combines remaining references by name. A direct
call in one module can identify a stored function pointer in another.
Conflicting types, duplicate exports and unused declarations are errors.

When declarations remain, `share_imports: true` gives each declared name
one guest address throughout this run. An `import_data` object has one
private backing store. A function has one call gate. Opaque addresses
remain unmapped. Manual configurations can also enable sharing with a
resolved dependency list. The default scope is the primary module.

With `consumer` and `support` bound as above, expect `init_status` zero,
`checked_versions` equal to `0x1` and two calls to `strlen`. The provider
updates the same byte from 40 to 42. Inspect `declared_imports` for the
addresses. The real `shared_update` export is absent from that list.

### Supply read-only module data

Use `import_data` when a standalone module reads an external object.
Bind `X64-data-O2.ko` or `AArch64-data-O2.ko` as `demo`. The probe
checks the first word of `flags`, then adds the second word (37) to
the first word of `limits` (5). The expected result is `0x2A`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_data",
    "arguments": [0],
    "import_data": {
      "limits": {"size": 4096, "bytes_hex": "0500"},
      "flags": {"size": 4096, "bytes_hex": "7856341225000000"}
    }
  }
}
```

Provide up to 256 named objects. Each `size` is a multiple of 4096
from 4096 through 65536. Optional `bytes_hex` supplies a prefix in
guest byte order. All remaining bytes are zero. Each private
mapping counts toward `memory_limit` and has a trailing unmapped
guard page. The report lists `kind`, `address` and `size` under
`declared_imports`. These allocations contain the supplied values
only. A pointer in the input must already use a valid guest address.

The main module must reference each object. Names cannot duplicate
`import_kinds` declarations, replace existing providers or stand in
for functions. The combined declaration limit is 4096. Writing a read-only
object or accessing a guard page faults. Use `kernel_id` separately when the intended
source of data is a linked kernel.

On x86-64, `movabs r64, imm64` can compute a base just before the
object, for example `array - 8` for a one-based index with eight-byte
elements. A negative `R_X86_64_64` addend in this immediate can reach
the preceding guard page. This does not map that page. The same offset
in a stored pointer or an absolute memory operand is rejected. For
references that depend on the kernel's address layout, use the matching
linked kernel.

### Check an i386 direct-map address

An i386 module can compute `__pa_symbol(S)` by loading the address of
a kernel object minus `CONFIG_PAGE_OFFSET`. To model that arithmetic,
set `i386_page_offset` on the object in `import_data`. Bind
`I386-page-3g.ko` to `demo` to try the 3 GiB split.

```json
{
  "environment": {
    "kind": "linux-kernel", "module_id": "demo",
    "cpu": {"backend": "unicorn"}, "symbol": "page_address",
    "import_data": {
      "empty_zero_page": {"size": 4096, "i386_page_offset": "0xc0000000"}
    }
  }
}
```

The return value equals `declared_imports.empty_zero_page.physical_address`.
The page is accessible at `address`, the sum of `physical_address` and
`i386_page_offset`. The physical number has no mapping. It is local to this
run and provides no access to host memory or to a real page descriptor.

Choose one [x86 Kconfig split](https://github.com/torvalds/linux/blob/v6.1/arch/x86/Kconfig#L1373-L1380)
for all selected pages. Supported offsets are `0x40000000`, `0x78000000`,
`0x80000000`, `0xb0000000` and `0xc0000000`. The preparation script checks
the kernel's embedded setting when available. The linker accepts the exact
negative offset in an `R_386_32` address value decoded from a sized function.
A memory displacement or a stored data pointer must still stay within the
object. Omit this field for ordinary pages.

### Write to a private imported object

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_data",
    "arguments": [1],
    "import_data": {
      "flags": {"size": 4096, "bytes_hex": "7856341225000000", "writable": true},
      "limits": {"size": 4096, "bytes_hex": "05"}
    }
  },
  "run": {"limits": {"instructions": 10000}}
}
```

Only `flags` is writable. In the `data` module this invocation stores 1 in
the first word and returns zero. Read eight bytes at its `declared_imports`
address to see `0100000025000000`. The report includes `writable: true`
on this object. A new execution starts with the original bytes.

All imported pages are non-executable. The default is read-only.
Use `writable` only on a guest object that the workload must update,
such as an external mutex with a known initial state. The guest-side
change never updates the file, another execution or the host kernel.

### Adjust a packet buffer

Standalone [socket buffer helpers](https://github.com/torvalds/linux/blob/v6.12/net/core/skbuff.c#L2437-L2527)
operate on a guest `struct sk_buff` in ordinary RAM. For LP64 kernels
[tail and end](https://github.com/torvalds/linux/blob/v6.12/include/linux/skbuff.h#L666-L674)
are 32-bit offsets from `head`. The `head` and `data` fields are 64-bit
pointers. On i386 all four fields are 32-bit pointers. The guest stores
addresses directly in `tail` and `end`. Supply the struct size and each
field's **byte offset** in `sk_buff_layout` on all three architectures. They
can differ between builds of one kernel release. Inspect the type with
`neverd types --no-debug --layout --type=sk_buff --json IMAGE` or use the
[preparation script](#prepare-a-standalone-module-environment-from-a-matching-kernel).

The following layout belongs to the test fixtures `X64-skb-O2.ko`
and `AArch64-skb-O2.ko`. Bind either as `demo`. The function checks
pointer returns, preservation of adjacent data, an overlong pull and
movement of the linear prefix of a fragmented buffer. It returns `0x2A`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "symbol": "guest_packet",
    "arguments": [0],
    "sk_buff_layout": {
      "size": 232, "len": 112, "data_len": 116,
      "tail": 188, "end": 192, "head": 200, "data": 208
    }
  }
}
```

For `I386-skb-O2.ko`, use the same call with `size` 192 and offsets
84, 88, 160, 164, 168 and 172 in the order shown above. For another
module, check the layout against its own build.

* `skb_put` extends a linear buffer and returns the old tail pointer.
  `skb_push` consumes headroom and returns the new data pointer.
* `skb_pull` returns null when the requested count exceeds the total
  length. A successful pull returns the new data pointer. Crossing from
  the linear prefix into fragment bytes stops execution.
* `skb_trim` shortens a linear buffer. A length at least as large as
  the current length leaves the buffer unchanged.

To check [`skb_copy_bits`](https://github.com/torvalds/linux/blob/v6.12/net/core/skbuff.c#L2776-L2866)
with the same fixture, change `arguments` to `[9]`. This copies from the
linear prefix and from headroom into a separate guest buffer. The signed
offset is relative to `data`. Negative offsets may reach `head`. A nonempty
copy must end by `tail`, even when the packet has fragments. A range
beyond the total length returns `-EFAULT` without touching the destination.
An in-range zero-length call returns zero without accessing the payload.
A successful copy returns zero and preserves both cursors.

The report includes the supplied layout, call counts and charged header
bytes. Each copied payload byte costs one read and one write. Invalid
geometry, insufficient cursor space, length overflow and shrinking a
fragmented buffer stop the call. Copying fragment bytes, overlapping
source and destination ranges, reading before `head` and lengths outside
the nonnegative signed 32-bit range also stop execution. These helpers
operate only on guest RAM.

### Allocate a linear packet buffer

Standalone modules can use [`__alloc_skb`](https://github.com/torvalds/linux/blob/v6.12/net/core/skbuff.c#L604-L650)
on i386, x86-64 and arm64. Set `heap` and `skb_allocator`. With
`prepare_linux_kernel.py --sk-buff`, a matching BTF source supplies both
`sk_buff_layout` and `skb_allocator.layout`. Explicit offsets must agree.
The latter layout gives byte offsets in `sk_buff`, except for `shared_size`
(the size of `skb_shared_info`) and `dataref` (an offset in that record).
`cloned` identifies the byte containing the clone and head flags.
Omit `_nfct` or `active_extensions` if absent from the target type.

Supply the target's [alignment](https://github.com/torvalds/linux/blob/v6.12/include/linux/skbuff.h#L266-L268)
and the **usable head capacity** in bytes for each exact request size.
BTF alone does not tell us the allocation size class. List 1 to 4096 distinct
requests, each with an aligned capacity at least as large as the request.
Alignment is a power of two between the guest pointer size and 4096.
The third argument must be zero and the NUMA node must be `-1`.
An undeclared request stops execution. An exhausted heap returns null.

The small layouts below belong to `X64-skb_alloc-O2.ko` and
`AArch64-skb_alloc-O2.ko`. Bind either as `demo`. On success the guest
returns `0x2A` and the heap reports four frees and no live objects.
Use `[2]` to request a 4096-byte head plus metadata and check the null
return path (`0x63`).

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "symbol": "guest_skb_cycle",
    "arguments": [0],
    "heap": {"size": 4096, "fill": 165},
    "sk_buff_layout": {
      "size": 96, "len": 48, "data_len": 52,
      "tail": 64, "end": 68, "head": 72, "data": 80
    },
    "skb_allocator": {
      "alignment": 64,
      "capacities": [{"size": 42, "capacity": 128}, {"size": 4096, "capacity": 4096}],
      "layout": {
        "sk": 16, "_skb_refdst": 24, "destructor": 32, "_nfct": 40,
        "cloned": 56, "active_extensions": 57, "transport_header": 58,
        "mac_header": 60, "truesize": 88, "users": 92,
        "shared_size": 32, "dataref": 8
      }
    }
  }
}
```

One guest heap block holds the aligned header, linear head and aligned
shared record. Their combined size is `truesize`. Both reference counts
start at one. The initial data and tail point to the start of the head.
The payload uses the heap fill policy. `consume_skb`, `kfree_skb`,
`kfree_skb_reason` and [`sk_skb_reason_drop`](https://github.com/torvalds/linux/blob/v6.18/include/linux/skbuff.h#L1251-L1258)
(with a null socket) accept null buffers or exclusive allocations from
this service. Unlink the packet before releasing it. Cloned or fragmented
buffers, modified shared records, external owners, double frees and
cross-allocator frees stop execution. This model has no slab cache,
device delivery or drop tracing.

### Release a network packet with IRQs masked

For a single process-context caller, [`__dev_kfree_skb_any`](https://github.com/torvalds/linux/blob/v5.10/net/core/dev.c)
and [`dev_kfree_skb_any_reason`](https://github.com/torvalds/linux/blob/v6.18/net/core/dev.c#L3213-L3241)
check the guest mask at the call site. Enabled IRQs allow immediate release.
A clear IF on i386 or x86-64, or a set DAIF.I on arm64, defers the release.
[Checked arm64 starts with IRQs masked](#save-and-restore-interrupt-masks).
`__dev_kfree_skb_irq` and `dev_kfree_skb_irq_reason` always defer. All four
helpers accept null and otherwise require the same exclusive ownership as
`consume_skb`.

Deferred release needs `skb_allocator.layout.cb`, the byte offset of the
48-byte control buffer. `--sk-buff` reads it from BTF when available.
An older explicit layout without `cb` still permits immediate release.
The guest writes the 32-bit reason to the start of `cb`, sets `users` to
zero and prepends the packet to its CPU's completion list using `next`.
Inspect `skb_allocator.tx_completion.head` and `pending` after the first
enqueue. Pending packets remain live on the guest heap and cannot be
released twice. This model does not run a network transmit softirq.
Re-enabling interrupts leaves the queue intact.

### Reserve network receive headroom

[`__netdev_alloc_skb`](https://github.com/torvalds/linux/blob/v6.12/net/core/skbuff.c#L676-L736)
stores the device pointer (which may be null) and advances both `data`
and the tail by [`NET_SKB_PAD`](https://github.com/torvalds/linux/blob/v6.12/include/linux/skbuff.h#L3002-L3004).
Supply `skb_allocator.netdev.padding` as a power of two from 32 to 4096.
The corresponding `netdev.capacities` records use the request **before**
padding, and the total usable capacity **including** padding. The ordinary
`skb_allocator.capacities` is optional for receive-only workloads.
Together the two tables accept at most 4096 entries.

Use `--sk-buff` to validate `layout.dev` just after the two queue links.
For each receive request, set `head_frag` to the observed page-fragment
flag. This choice depends on the target kernel and allocation flags.
The model stores the flag in the header, checks it on release and keeps
the linear data in its own guest block. It does not allocate from a shared
page pool or simulate network input.

Run `guest_netdev_cycle` from `X64-skb_alloc-O2.ko` or
`AArch64-skb_alloc-O2.ko` as `demo`. Both paths should leave the heap empty
and return `0x2A`. The following compact offsets apply to that fixture only.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "symbol": "guest_netdev_cycle",
    "arguments": [0],
    "heap": {"size": 4096, "fill": 165},
    "sk_buff_layout": {
      "size": 96, "len": 48, "data_len": 52,
      "tail": 64, "end": 68, "head": 72, "data": 80
    },
    "skb_allocator": {
      "alignment": 64,
      "netdev": {
        "padding": 64,
        "capacities": [
          {"size": 42, "capacity": 256, "head_frag": false},
          {"size": 43, "capacity": 256, "head_frag": true}
        ]
      },
      "layout": {
        "dev": 16, "sk": 24, "_skb_refdst": 32, "destructor": 40,
        "cloned": 56, "active_extensions": 57, "transport_header": 58,
        "mac_header": 60, "truesize": 88, "users": 92,
        "shared_size": 32, "dataref": 8
      }
    }
  }
}
```

### Append Netlink attributes

Use the [packet buffer example](#adjust-a-packet-buffer) with
`"symbol":"guest_attributes"` and `"arguments":[0]`. The fixture exercises
six [attribute helpers](https://github.com/torvalds/linux/blob/v6.12/lib/nlattr.c#L848-L1078)
on i386, x86-64 and arm64. It returns 42 after checking the packet length,
tail, flags, padding and remaining capacity.

| Import | Success | Insufficient room |
| --- | --- | --- |
| `nla_put`, `nla_put_64bit` | Copy the payload after the header and return zero | `-EMSGSIZE` |
| `nla_put_nohdr` | Copy a raw payload and return zero | `-EMSGSIZE` |
| `nla_reserve`, `nla_reserve_64bit` | Write the header, preserve the payload bytes and return the header address | Null |
| `nla_reserve_nohdr` | Clear the entire reservation and return its start | Null |

The four-byte header contains the little-endian length including the
header, then the low 16 bits of the type. Each append rounds up to four
bytes and clears padding. The [64-bit payload variants](https://github.com/torvalds/linux/blob/v6.12/include/net/netlink.h)
use the same alignment because both [x86](https://github.com/torvalds/linux/blob/v6.12/arch/x86/Kconfig)
and [arm64](https://github.com/torvalds/linux/blob/v6.12/arch/arm64/Kconfig)
select `HAVE_EFFICIENT_UNALIGNED_ACCESS`.

A fragmented packet has zero tailroom. A failed capacity check leaves the
packet unchanged and does not read the source. A zero-byte raw append
requires a linear packet. Unsupported lengths, overlapping input and output
and inaccessible memory stop the call. Metadata and attribute bytes commit
together. The guest only builds the message in memory.

### Read a Netlink attribute

Run `guest_attribute_copies` with argument zero in `I386-strings-O2.ko`,
`X64-strings-O2.ko` or `AArch64-strings-O2.ko`. It returns 42 after
checking binary and string copies. These standalone imports use the
length in the guest's four-byte `nlattr` header and need no packet layout.

* [`nla_memcpy`](https://github.com/torvalds/linux/blob/v6.12/lib/nlattr.c#L779-L798)
  copies the smaller of the payload length and the requested count. It
  returns the number copied, excluding any zero padding.
* [`nla_strscpy`](https://github.com/torvalds/linux/blob/v6.12/lib/nlattr.c#L716-L755)
  returns the source length on success and `-E2BIG` on truncation or zero
  capacity. A size over 65,535 stops execution at the kernel warning path.
* The older [`nla_strlcpy`](https://github.com/torvalds/linux/blob/v5.10/lib/nlattr.c#L670-L697)
  returns the source length even when the destination is too small.

The string helpers exclude one trailing NUL from the source length,
preserve embedded NULs and reserve space for a terminator whenever the
capacity is positive. All three helpers zero-fill unused destination bytes.
Invalid lengths, overlapping payload and destination ranges, inaccessible
memory and an exhausted helper budget stop the call.

### Queue packet buffers

Bind `I386-skb_queue-O2.ko`, `X64-skb_queue-O2.ko` or
`AArch64-skb_queue-O2.ko` as `demo`.
The driver inserts packets at both ends, removes a middle packet,
and reuses an unlinked packet. Success returns `0x2A`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_queue_round_trip",
    "spinlock_layout": "qspinlock"
  },
  "run": {"limits": {"instructions": 10000}}
}
```

Verify the [queue layout](https://github.com/torvalds/linux/blob/v6.12/include/linux/skbuff.h#L2135-L2147)
against the matching build. Both links of an empty `sk_buff_head` point
to itself. Its 32-bit `qlen` is zero and its four-byte qspinlock is
unlocked. The table gives sizes and offsets in bytes.

| Guest | Size | `next` | `prev` | `qlen` | Lock |
| --- | ---: | ---: | ---: | ---: | ---: |
| i386 | 16 | 0 | 4 | 8 | 12 |
| x86-64, arm64 | 24 | 0 | 8 | 16 | 20 |

Each detached packet starts with two null links. Insertion and removal
need no payload offsets or `sk_buff_layout`.

`skb_queue_head` and `skb_queue_tail` insert a packet. `skb_dequeue` and
`skb_dequeue_tail` return the removed packet or null for an empty queue.
`skb_unlink(packet, queue)` can remove a packet from the middle. Removal
clears both links. The end operations check the sentinel and adjacent
links. An interior unlink also follows the chain to verify membership.
Guest reads and writes count towards `helper_bytes`. Each update checks
all destinations before writing. The single stopped caller retains its
interrupt mask and unlocked lock word. A busy lock stops execution.
Debug locks, RT locks and concurrent writers require a different model.

[`skb_queue_purge`](https://github.com/torvalds/linux/blob/v5.10/net/core/skbuff.c)
and [`skb_queue_purge_reason`](https://github.com/torvalds/linux/blob/v6.12/net/core/skbuff.c#L3691-L3707)
accept an empty queue with just `spinlock_layout: "qspinlock"`.
A nonempty queue needs [`skb_allocator`](#allocate-a-linear-packet-buffer).
Every packet must be a live, exclusively owned linear buffer from that
allocator. Both helpers check the full chain, count, ownership and write
destinations before unlinking any packet. Success restores the empty
sentinel and frees all packets immediately. A pending device completion
cannot be purged this way. The reason argument does not emit a drop trace.

### Track preemptible RCU read locks

For a standalone module, `rcu_read` binds [`__rcu_read_lock` and
`__rcu_read_unlock`](https://github.com/torvalds/linux/blob/v6.18/kernel/rcu/tree_plugin.h#L364-L423)
to one task in guest memory. Bind `I386-rcu-O2.ko`, `X64-rcu-O2.ko` or
`AArch64-rcu-O2.ko` as `core`. The fixture below checks nested reads and
returns `0x2A` when the depth returns to zero.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "core",
    "symbol": "guest_rcu",
    "cpu": {"backend": "unicorn"},
    "heap": {"size": 4096, "fill": 0},
    "arguments": ["0x60000000", 0],
    "rcu_read": {
      "task": "0x60000000",
      "nesting_offset": 16,
      "special_offset": 20
    }
  },
  "run": {"limits": {"instructions": 10000}}
}
```

The offsets above belong to this fixture. For a real module supply the
task address and use `prepare_linux_kernel.py --task-state` with matching
BTF. It checks `task_struct.rcu_read_lock_nesting` (signed 32-bit integer)
and `rcu_read_unlock_special` (four-byte union). Without BTF provide both
aligned byte offsets explicitly. Use `"task":"current_task"` with an
arm64 `current_task` block to check `SP_EL0`. A configured `mutex_owner`,
`wait_event` or `schedule_task` must identify the same task. The RCU fields
cannot overlap the sleep state. The report records the task and offsets.
The guest counter persists between invocations.

This models one PREEMPT_RCU caller, with no strict grace-period work,
context switches or callbacks. A negative nesting count, an unmatched
unlock or a lock beyond `INT_MAX / 2` stops execution. Only the outermost
unlock checks the special word. A nonzero word stops before changing the
depth. The model does not run a grace-period thread.

### Check one task waiting for a condition

Use `wait_event-O2.ko` on i386, x86-64 or arm64. The fixture reserves a
zero-filled page for a synthetic task and expects its state at byte 16.
It returns 42 after checking the queue links, a repeated prepare, an
exclusive waiter and an interrupted wait.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "core",
    "symbol": "guest_wait_event",
    "arguments": [0],
    "heap": {"size": 4096, "fill": 0},
    "spinlock_layout": "qspinlock",
    "wait_event": {
      "task": "0x60000000",
      "state_offset": 16,
      "wake_function": "0x51000200",
      "prepare": [
        {"state": 1},
        {"state": 2},
        {"state": 258},
        {"state": 1, "interrupted": true}
      ]
    }
  }
}
```

For a standalone driver, use an aligned task address and the byte offset of
its writable state field. On arm64 with a `current_task` block, select
`"task":"current_task"` to use the same task as SP_EL0. If you set
`mutex_owner` it must agree. Use `--wait-queue` with
[the preparation script](../scripts/prepare_linux_kernel.py) to read
`task_struct.__state` or the older `state` from BTF alongside the queue
layout. Supply `--module-btf` to select the module's types. An explicit
`state_offset` or `state_size` must match BTF. Without BTF, `state_size`
defaults to four bytes and may also be eight on LP64.

[`init_wait_entry`](https://github.com/torvalds/linux/blob/v6.12/kernel/sched/wait.c#L242-L249)
stores the task and `autoremove_wake_function` identities. When the module
imports the latter, mark the address-only import as `"function"` in
`import_kinds` and omit `wake_function`. Otherwise supply its observed
guest address. The emulator never calls that pointer.

Give one `prepare` record per `prepare_to_wait_event` call, up to 256.
The supported [task states](https://github.com/torvalds/linux/blob/v6.12/include/linux/sched.h#L95-L129)
are interruptible (1), uninterruptible (2), normal (3), killable (258)
and idle (1026). Interruptible and killable may also carry the freezable
bit (`0x2001` and `0x2102`). For an interruptible or killable state, `interrupted`
on a detached caller records a pending signal and returns `-ERESTARTSYS`
(−512). Otherwise an ordinary waiter joins after priority entries, an
exclusive one joins the tail and a second prepare keeps its position.
[`finish_wait`](https://github.com/torvalds/linux/blob/v6.12/kernel/sched/wait.c#L333-L357)
restores the running state and self-links. Inspect `wait_event` for the
consumed count, interruptions, active entry and state. This single-caller
mode excludes `kernel_thread`, actual scheduling and callback delivery.

#### Replay a wake in a wait loop

On the same fixture, `guest_wait_resume` returns 42 after two recorded
calls to `schedule`. The example checks the queue between the wake and
the next prepare.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "core",
    "symbol": "guest_wait_resume",
    "arguments": [0],
    "heap": {"size": 4096, "fill": 0},
    "spinlock_layout": "qspinlock",
    "wait_event": {
      "task": "0x60000000",
      "state_offset": 16,
      "wake_function": "0x51000200",
      "prepare": [
        {"state": 2, "resume": "event"},
        {"state": "0x2102", "resume": "signal"},
        {"state": "0x2102", "interrupted": true}
      ]
    }
  }
}
```

Add `resume` only when this prepare reaches `schedule` or `schedule_timeout` in the
[wait loop](https://github.com/torvalds/linux/blob/v6.1/include/linux/wait.h#L278-L298).
An `event` records a successful [autoremove wake](https://github.com/torvalds/linux/blob/v6.1/kernel/sched/wait.c#L385-L395)
and restores the entry's self-links. A `signal` records a
[direct task wake](https://github.com/torvalds/linux/blob/v6.12/kernel/signal.c#L715-L729).
The task is runnable and still linked. Follow it with an interrupted
prepare for the same state. That call unlinks the entry and returns
`-ERESTARTSYS`. A missing, unexpected or repeated schedule stops execution.
The `event_wakes` and `signal_wakes` counts appear in `wait_event`. The
model does not run another task, set signal bits, freeze the process or
change the driver's condition. For a separate check before waiting, declare
`driver_policy.need_resched` false only when the check observed no pending
reschedule.

#### Replay a timed wait

A [timed wait loop](https://github.com/torvalds/linux/blob/v6.1/include/linux/wait.h#L358-L388)
uses the same task as `wait_event`. Omit `schedule_task` and pair each
`schedule_timeout` call with a [delay record](#replay-driver-delays).
The observed state must match the active wait entry.

Run `guest_timed_wait` from `wait_event-O2.ko` as `core`. An event wakes
the first wait with three ticks left. Its next wait expires, then the
driver checks the condition and calls `finish_wait`. A separate exclusive
wait receives a signal. The fixture returns 42 and leaves `jiffies` at 14.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "core",
    "symbol": "guest_timed_wait",
    "arguments": [0],
    "heap": {"size": 4096, "fill": 0},
    "spinlock_layout": "qspinlock",
    "jiffies": 7,
    "wait_event": {
      "task": "0x60000000", "state_offset": 16,
      "wake_function": "0x51000200",
      "prepare": [
        {"state": 1, "resume": "event"},
        {"state": 1, "resume": "timeout"},
        {"state": 1},
        {"state": 258, "resume": "signal"},
        {"state": 258, "interrupted": true}
      ]
    },
    "delays": [
      {"op":"schedule_timeout","state":1,"timeout":5,"ticks":2,"elapsed_ns":20},
      {"op":"schedule_timeout","state":1,"timeout":3,"ticks":4,"elapsed_ns":40},
      {"op":"schedule_timeout","state":258,"timeout":3,"ticks":1,"elapsed_ns":10}
    ]
  }
}
```

Use `"resume":"timeout"` only when the timer expires. The remaining count
must be zero. The task becomes runnable and its entry remains linked
until the next prepare or finish. The guest evaluates its condition at
the deadline, including the case that returns one tick for a true
condition. A successful timer wake increments `wait_event.timeout_wakes`.
The entry links, task state and tick counter change together.

### Manage a wait queue

Bind `X64-wait-O2.ko` or `AArch64-wait-O2.ko` as `demo`. The two arguments
tell this fixture which priority bit and exclusive behavior to expect.
It checks link order, preserves the callback and private data, exercises
a busy priority insertion and returns `0x2A` on success.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_wait_round_trip",
    "arguments": [16, 1],
    "spinlock_layout": "qspinlock",
    "gki": "android17-6.18"
  },
  "run": {"limits": {"instructions": 10000}}
}
```

For `I386-wait-O2.ko`, replace `gki` in the example with
`"waitqueue_abi":{"priority_flag":16,"wake_returns_count":true,"separate_exclusive":true}`.
i386 uses an explicit ABI for branch-dependent behavior.

For a standalone module, `--wait-queue` on
[the preparation script](../scripts/prepare_linux_kernel.py) verifies the
following layout in kernel BTF. Both `__init_waitqueue_head` and
`__init_swait_queue_head` clear a four-byte qspinlock at offset 0 and
initialize a circular list at offset 4 in a 12-byte head on i386, or at
offset 8 in a 24-byte head on LP64. Simple wait queues also support the
[completion helpers](#signal-and-consume-a-completion) below. Debug locks and RT locks require a
different layout.

For regular [wait queues](https://github.com/torvalds/linux/blob/v6.12/kernel/sched/wait.c#L7-L66),
each entry starts with 32-bit flags. The two links start at offset 12 in
a 20-byte i386 entry or offset 24 in a 40-byte LP64 entry.
To insert, use zero links, a self-linked node or a node detached by
`remove_wait_queue`. Removal preserves the flags and writes
[Linux list poison values](https://github.com/torvalds/linux/blob/v6.12/include/linux/poison.h#L15-L22).
On [i386](https://github.com/torvalds/linux/blob/v6.12/arch/x86/Kconfig#L1540-L1543)
these are `0x100` and `0x122`.
The helper checks membership, reciprocal links and all write targets
before updating the list. A held lock or invalid chain stops execution.

- `add_wait_queue` clears the exclusive bit and inserts after leading
  priority entries. `add_wait_queue_exclusive` sets it and appends.
- `add_wait_queue_priority` uses the [selected branch](android-gki-kernels.md#wait-queue-helpers).
  On the [split API](https://github.com/torvalds/linux/blob/v6.18/kernel/sched/wait.c#L36-L62)
  `add_wait_queue_priority_exclusive` sets both bits. If the first waiter
  has priority, it returns `-EBUSY` with those flags set and no link changes.
- `__wake_up`, `__wake_up_sync` and `__wake_up_sync_key` accept empty
  queues only. A populated queue needs callbacks and scheduling. The
  helpers leave the caller's interrupt mask unchanged.

Select `gki` or provide `waitqueue_abi` for priority helpers, potentially
ambiguous leading flags and the return type of `__wake_up`. For example,
[upstream Linux 6.1](https://github.com/torvalds/linux/blob/v6.1/kernel/sched/wait.c#L136-L156)
uses `"waitqueue_abi":{"priority_flag":32,"wake_returns_count":false,"separate_exclusive":false}`.
The Android 6.1 branch returns a count. Supported priority values are
0 (unavailable), 16 and 32. The separate exclusive helper requires 16 and
a count return. The report exposes the selected ABI. BTF layout checks
alone cannot establish these branch contracts.

### Signal and consume a completion

Bind `X64-completion-O2.ko` or `AArch64-completion-O2.ko` as `demo`. The
fixture checks two signals, timed waits, interrupt masks, a broadcast
and saturation. Success returns `0x2A`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_completion_round_trip",
    "spinlock_layout": "qspinlock",
    "gki": "android16-6.12"
  },
  "run": {"limits": {"instructions": 10000}}
}
```

For `I386-completion-O2.ko`, omit `gki`. For a standalone module,
`--completion` on the [preparation script](../scripts/prepare_linux_kernel.py)
checks `struct completion` against BTF. The four-byte `done` counter starts
at offset 0. The `swait_queue_head` starts at offset 4 in a 16-byte i386
completion or offset 8 in a 32-byte LP64 completion. Clear
`done` and initialize the embedded head with `__init_swait_queue_head`
or the equivalent inlined guest code.

- `complete` adds one up to `UINT_MAX`. `complete_all` sets `UINT_MAX`,
  which stays available across waits. Both require an empty wait list.
- `completion_done` queries availability. `try_wait_for_completion`
  consumes one available signal. Both return false on an empty counter.
- An immediately satisfied `wait_for_completion` or `_io` wait returns
  void. The `_interruptible`, `_killable` and `_state` variants return 0.
  On the supported GKI branches, `wait_for_completion_state` requires 6.1
  or later. The four `_timeout` variants return the full timeout, or 1
  for a zero timeout. They consume no guest time.
- Successful waits leave guest interrupts enabled. Signals, queries and
  nonblocking attempts preserve the incoming mask. With no signal, execution
  stops by default. With `spinlock_layout` set to `qspinlock`,
  set `driver_policy.completion_timeouts` to `"expire"` to supply a timeout
  for `wait_for_completion_timeout` or `wait_for_completion_io_timeout`.
  This requires a timeout below guest `LONG_MAX` (`0x7fffffff` on i386) and
  an empty wait list. It returns
  zero, increments `expired_completions` and leaves the completion and guest
  clock untouched. It runs no other task.

See the Linux [completion implementation](https://github.com/torvalds/linux/blob/v6.12/kernel/sched/completion.c)
for the counter and return conventions.

### Validate the links of a kernel list

On i386, x86-64 and arm64, `__list_add_valid` and `__list_del_entry_valid`
check the guest's `struct list_head`. Both the [Linux 6.1 helper names](https://github.com/torvalds/linux/blob/v6.1/lib/list_debug.c)
and the [newer `_or_report` forms](https://github.com/torvalds/linux/blob/v6.12/lib/list_debug.c)
are supported. Initialize an empty list by storing its own address in both
pointer fields, `next` at offset 0 and `prev` at offset 4 (i386) or 8 (LP64).

Insertion checks that the two neighbours point at each other and the new
entry is distinct from both. Removal checks that the neighbours point back
to the entry. Valid checks return 1 and charge two or four pointer reads
to `helper_bytes` (8 or 16 bytes on i386, 16 or 32 bytes on LP64).
The driver's instructions perform every pointer update. These
checks visit only adjacent nodes. An unaligned, null, inaccessible or
inconsistent link stops execution at the helper. The model omits kernel
warning and panic handling.

### Use a module spinlock

Set `spinlock_layout` to `"qspinlock"` for a standalone module built
with a four-byte, little-endian [queued spinlock](https://github.com/torvalds/linux/blob/v6.12/include/asm-generic/qspinlock.h)
at the supplied address. Bind `I386-spinlock-O2.ko`, `X64-spinlock-O2.ko` or
`AArch64-spinlock-O2.ko` as `demo`. This example saves and restores two
nested interrupt masks. The result is `0x2A` and the report counts two
acquisitions, two releases and `0x1A` helper bytes.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_spinlock",
    "spinlock_layout": "qspinlock",
    "arguments": [0, 0]
  },
  "run": {
    "instruction_quantum": 1,
    "limits": {"instructions": 10000}
  }
}
```

The [Linux lock operations](https://github.com/torvalds/linux/blob/v6.12/include/linux/spinlock_api_smp.h)
use the guest word. A successful acquisition changes zero to one and
release clears just the low byte. `_raw_spin_trylock` returns zero if
the word is busy. A blocking acquisition, unlocking an unlocked word,
or releasing a lock with pending or queued waiters stops the run.

`_raw_spin_lock_irqsave` and `_raw_spin_unlock_irqrestore` use the
[guest interrupt mask](#save-and-restore-interrupt-masks). The `_irq`
pair disables and then enables interrupts unconditionally. On i386,
[`regparm(3)`](https://github.com/torvalds/linux/blob/v6.12/arch/x86/Makefile#L105-L116)
passes the lock address in EAX. The save call returns the flags in EAX
and the restore call takes them in EDX. The checked CPU executes the mask instructions and charges them to the instruction
budget. An import must be entered at its first byte. The model assumes
one synchronous caller. Only `_bh` calls with `softirqs.lock_offset`
adjust the preemption counter. Scheduling waiters, lockdep and RT/debug
layouts are unsupported.
Omit this setting with `kernel_id` to use the linked kernel.

### Use a queued reader-writer lock

Bind `I386-rwlock-O2.ko`, `X64-rwlock-O2.ko` or
`AArch64-rwlock-O2.ko` as `demo`. The fixture takes two read references,
checks that a writer cannot enter, releases both and repeats the check
with an exclusive writer. It returns `0x2A`.

```json
{
  "environment": {
    "kind": "linux-kernel", "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "rwlock_layout": "qrwlock",
    "symbol": "guest_rwlock", "arguments": [0]
  },
  "run": {"instruction_quantum": 1}
}
```

Use `rwlock_layout` for a standalone module that imports the
[raw read and write helpers](https://github.com/torvalds/linux/blob/v6.12/include/linux/rwlock_api_smp.h).
On LP64, `--driver-layouts` checks the target's `rwlock_t`, counter and
wait lock in kernel BTF. On i386, add `--module-btf` to validate the
same fields from the module types. The setting selects an eight-byte,
four-byte-aligned
[queued lock](https://github.com/torvalds/linux/blob/v6.12/include/asm-generic/qrwlock_types.h#L11-L29).
A spinlock or a sleeping `rw_semaphore` uses a different layout.

- `_raw_read_lock`, `_raw_read_trylock` and `_raw_read_unlock` use a
  [reader increment of 512](https://github.com/torvalds/linux/blob/v6.12/include/asm-generic/qrwlock.h#L24-L114).
  The write variants use `0xff` in the low byte. A conflicting trylock
  returns zero without changing either word.
- On i386, x86-64 and arm64, the `_irq` and `_irqsave`/`_irqrestore` pairs
  change or save and restore the guest interrupt mask. Run
  `guest_rwlock_irq` without arguments to check nested restoration.
- The model has a single caller and no scheduler. A blocking conflict,
  a mismatched release, reader count overflow, a pending writer or a
  nonempty wait lock stops the run. Only `_bh` calls with
  `softirqs.lock_offset` adjust the preemption counter. RT and debug
  layouts are unsupported.

### Use a module mutex

A standalone module can run an uncontended critical section when the
[Linux mutex layout](https://github.com/torvalds/linux/blob/v6.12/include/linux/mutex_types.h)
has the ordinary non-RT, non-debug owner word at offset zero. The
[owner](https://github.com/torvalds/linux/blob/v6.1/include/linux/mutex.h#L59-L65)
occupies four bytes on i386 and eight on x86-64 and arm64.
Set `mutex_owner` to the caller's nonzero, eight-byte-aligned task
identity. This is a guest value. It does not allocate a task structure.
If an arm64 `current_task` block is present, use `"mutex_owner":"current_task"`
or the exact guest address of that block. A linked `kernel_id` supplies
its own implementation and cannot use this option.

For example, bind `X64-mutex-O2.ko` or `AArch64-mutex-O2.ko` from
`NeverDLinuxKernelFixtures` as `demo`. The probe returns `0x2A` after
checking ownership, a failed trylock and bytes surrounding the owner.
For `I386-mutex-O2.ko` change both the argument and `mutex_owner` to
`"0xabc00100"`. The owner must fit in 32 bits. Its low three bits are
[reserved for lock state](https://github.com/torvalds/linux/blob/v6.1/kernel/locking/mutex.c#L59-L76).

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_mutex",
    "mutex_owner": "0xffff8000abc00100",
    "arguments": ["0xffff8000abc00100"]
  }
}
```

With an initialized mutex, the [fast path](https://github.com/torvalds/linux/blob/v6.12/kernel/locking/mutex.c)
reads its actual guest owner word, replaces zero with the caller identity
on acquisition and clears it on a matching unlock. Inline reads and later
invocations see those writes. A busy `mutex_trylock` returns zero without
a write. Successful interruptible and killable acquisitions return zero.
`mutex_is_locked` masks the three low state bits. Changes involving
waiters, handoff or pickup, an acquisition that would block and an unlock
by the wrong caller all stop execution. The model has no wait queues,
lock debugging, task signals or scheduling. Destruction and nested
lock classes are unsupported.

### Initialize a module mutex

When a standalone driver calls [`__mutex_init`](https://github.com/torvalds/linux/blob/v6.12/kernel/locking/mutex.c)
or [`mutex_init_generic`](https://github.com/torvalds/linux/blob/v7.0/kernel/locking/mutex.c),
supply `mutex_layout` after checking the target build. These layouts
require a non-RT, non-debug mutex with a four-byte raw spinlock and
`CONFIG_MUTEX_SPIN_ON_OWNER=y`. Initialization clears the owner, wait
lock and spin queue. Both links of the embedded wait list point to
the list head. On i386 the links are at offsets 12 and 16. On x86-64
and arm64 they are at offsets 16 and 24.

| `mutex_layout` | Guest writes | `helper_bytes` |
|---|---|---|
| `ilp32-osq` | Initialize an i386 mutex with four-byte alignment | 20 |
| `lp64-osq` | Initialize the shared prefix and leave later fields untouched | 32 |
| `lp64-osq-clear-oem` | Also clear the two 64-bit Android OEM words at offsets 32 and 40 | 48 |

With `mutex_layout` in the options file, `--driver-layouts` checks for
a direct initializer call and verifies the mutex, both locks and the
list links in BTF. Add `--module-btf` to use the module's own type data.

Use `lp64-osq-clear-oem` only if the build enables `CONFIG_ANDROID_VENDOR_OEM_DATA`
and its initializer clears both words. Compare the [Android 15 6.6 initializer](https://android.googlesource.com/kernel/common/+/5556e039c32fa02b239611dc8e5ebb958a7f12e1/kernel/locking/mutex.c)
and [Android 16 6.12 initializer](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/kernel/locking/mutex.c).
The size of `struct mutex` alone does not distinguish these behaviours.
A missing layout or an unwritable range stops the call before any bytes
are written. `mutex_owner` is required only for subsequent lock operations.
A linked `kernel_id` uses the kernel's own implementation.

With either mutex fixture above, the following call checks the cleared
OEM words, list pointers and adjacent guards. It returns `0x2A`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_mutex_init",
    "mutex_layout": "lp64-osq-clear-oem",
    "arguments": [5, 0]
  }
}
```

### Read device tree cells

To supply an actual node to a standalone driver, run

```sh
python3 scripts/linux_device_tree.py /images/board.dtb \
  --node /spi@7000d400/cros-ec@0/keyboard-controller --device 0x5a00 > node.json
```

Merge the resulting `device_tree` field into `environment`. Use a node
that exists in your image and the guest pointer passed to the driver.
The script accepts the same [tree inputs](#read-selected-device-tree-properties)
as process preparation. `--device`, `--of-node` and `--fwnode` declare a
`struct device *`, `struct device_node *` and `struct fwnode_handle *`
respectively. One node can have all three typed identities. This binds
only the property helpers. Inline structure access needs actual guest RAM.

To add one node directly to a standalone module configuration, supply
`--dtb`, `--node` and at least one handle. Existing entries in `--options`
are retained. Duplicate handles of the same type are rejected. These
arguments bind properties and do not set function arguments or allocate
a device.

```sh
python3 scripts/prepare_linux_kernel.py --neverd build/bin/neverd \
  --kernel /images/boot.img --dtb /images/vendor_boot.img --dtb-index 1 \
  --dtbo /images/dtbo.img --dtbo-index 2 --node /soc/sensor@48 \
  --device 0x5a00 --options base.json /images/modules/sensor.ko > execution.json
```

Typed handles must fit the guest pointer width and avoid zero and the
Linux error pointer range. On i386 the fourth and fifth arguments are
stack words and string pointers occupy four bytes each. Numeric cells
retain their declared width, including 64-bit cells.

Bind `I386-of-O2.ko`, `X64-of-O2.ko` or `AArch64-of-O2.ko` as `demo`.
The fixture reads an empty flag and a big-endian gain cell. It returns
`0x2A` on all three architectures.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_sensor",
    "arguments": ["0x5a00"],
    "device_tree": [
      {"device":"0x5a00","properties":{"enabled":"","gain":"0000002a"}}
    ]
  }
}
```

Supply 1 to 256 nodes without `kernel_id`. Each node has a complete
`properties` object containing raw hex strings, including `""` for a
zero-byte flag. Across nodes, the limits are 4096 properties and 1 MiB
of decoded values. The script also supplies the missing `name` value
as [Linux does when unflattening](https://github.com/torvalds/linux/blob/v6.12/drivers/of/fdt.c).
A property omitted from a declared node is absent. A handle missing
from the selected API stops the call. The report gives node, handle,
property and byte counts under `device_tree`.

* [Device and firmware-node calls](https://github.com/torvalds/linux/blob/v6.12/drivers/base/property.c)
  support `present`, `read_bool` and `read_u8_array` through `read_u64_array`.
  A null array output counts elements. Otherwise a fixed read copies
  the requested prefix in guest byte order and returns zero.
* [Open Firmware calls](https://github.com/torvalds/linux/blob/v6.12/drivers/of/property.c)
  support `of_property_count_elems_of_size`, `of_property_read_bool`,
  32- and 64-bit index reads and variable arrays of 8-, 16-, 32- or
  64-bit elements. A zero maximum copies just the minimum. A positive
  maximum checks the entire byte length and returns the number of
  complete elements copied.
* Missing integer properties and nonintegral counts return `-EINVAL`.
  Short reads and values exceeding a supplied maximum return `-EOVERFLOW`
  before changing the destination. Presence includes an empty property.
* [`of_get_property`](https://github.com/torvalds/linux/blob/v6.12/drivers/of/base.c)
  returns a read-only guest pointer. A non-null length output receives
  the byte count, including zero for a flag. An absent property returns
  null and leaves the length unchanged.
* `of_property_read_string` and the device and firmware-node
  `read_string` helpers return zero and write the first string pointer.
  `of_property_read_string_helper` supports a starting index. It and the
  device and firmware-node `read_string_array` helpers return the number
  copied, or the remaining count for a null output. They accept empty
  strings and leave earlier pointers intact if a later string lacks a
  terminator. A limited read stops at the requested number of strings.
* `match_string` on each of the three property APIs returns the first
  case-sensitive index. OF can stop at an early match. Firmware-node
  and device calls validate the whole string list first. A missing
  property returns `-EINVAL`, no match or an exhausted list returns
  `-ENODATA` and an unterminated string returns `-EILSEQ`. See the
  [GKI zero-byte exception](android-gki-kernels.md#device-tree-cells).

The same property always refers to the same guest bytes within a run.
For example, `"colors":"7265640000626c756500"` holds `red`, an empty
string and `blue`. The third pointer is five bytes past the raw value.
The report gives the raw byte count in `bytes` and the page-rounded
guest storage, including alignment, in `mapped_bytes`. That storage
counts against `memory_limit`. The model omits secondary firmware nodes,
ACPI, pointers to `struct property` and live device discovery.

### Look up an optional module symbol

In `modrequest-O2.ko` the guest checks for `optional_read`, requests the
module and checks again. It returns 42 after the two misses and a request
result of −2.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_optional_symbol",
    "arguments": [0],
    "driver_policy": {"missing_symbols": ["optional_read"]},
    "module_requests": [
      {"name": "symbol:optional_read", "wait": true, "result": -2}
    ]
  }
}
```

`driver_policy.missing_symbols` accepts 1 to 64 distinct names, each up to
255 bytes. Only the declared [`__symbol_get`](https://github.com/torvalds/linux/blob/v6.1/kernel/module/main.c#L1133-L1149)
lookups return null. The query does not load a module, acquire a reference
or search the host. An undeclared name stops execution. `symbol_misses`
counts each name separately. A separate `module_requests` record supplies
the result of the guest's request.

### Replay module requests

Drivers can call [`__request_module`](https://github.com/torvalds/linux/blob/v6.12/kernel/module/kmod.c#L108-L168)
with a formatted name. The [`request_module` and `request_module_nowait` macros](https://github.com/torvalds/linux/blob/v6.12/include/linux/kmod.h#L22-L24)
select `wait` true and false respectively. Supply `module_requests` on a
standalone module. Bind the matching `I386-modrequest-O2.ko`,
`X64-modrequest-O2.ko` or `AArch64-modrequest-O2.ko` as `demo`. This example
returns `0x2A` and reports all three calls, including the repeated name.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_requests",
    "module_requests": [
      {"name":"nhc_udp","wait":false,"result":-2},
      {"name":"demo-7-net-0f-4294967297-13","wait":true,"result":256},
      {"name":"nhc_udp","wait":false,"result":0}
    ]
  }
}
```

Declare 1–256 ordered records. Each `name` must be nonempty, with no NUL,
and fit [`MODULE_NAME_LEN`](https://github.com/torvalds/linux/blob/v6.12/include/linux/module.h#L31)
including the terminator. The [limit](https://github.com/torvalds/linux/blob/v6.12/include/linux/moduleparam.h#L19)
allows 59 name bytes on i386 and 55 on x86-64 and arm64. `result` accepts
zero, a negative errno from −4095 to −1 or, for a synchronous call, a
positive wait status up to 65535. The example uses a status of 256 for an
exit code of 1. Unsupported formats, exhaustion or a mismatch stop at the
call without consuming the affected record. Inspect `module_requests.consumed`
and `module_requests.records` for the matched calls. A request never invokes
the host loader or changes the guest's linked dependencies.

### Replay I/O port transfers

Use `guest_port` in `*-port-O2.ko` to check the same six transfers on i386,
x86-64 and arm64. This example returns 42. The x86 path checks scalar `IN`
and `OUT` instructions. The arm64 path checks the corresponding `logic_*`
imports. No port is forwarded to the host.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_port",
    "arguments": [768],
    "port_io": [
      {"op": "outb", "port": 46, "value": 32},
      {"op": "inb",  "port": 47, "value": "0xE9"},
      {"op": "outw", "port": 768, "value": "0xABCD"},
      {"op": "inw",  "port": 768, "value": "0x1234"},
      {"op": "outl", "port": 128, "value": "0xA5A5B6B6"},
      {"op": "inl",  "port": 768, "value": "0xFEDCBA98"}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

`port_io` is an ordered list of 1 to 4096 transfers. Match the operation and
the full port range (0 through 65535). Supply an unsigned 8-, 16- or 32-bit
value to return on input or to compare on output. A mismatch, missing entry
or exhausted list stops execution before consuming that transfer. Inspect
`port_io.consumed` and `port_io.transactions` to check for unused input.

### Reserve an I/O port range

`guest_region` in `*-region-O2.ko` requests and releases a multiplexed pair
of ports. Its second argument selects a 64-bit `resource_size_t`, including
on i386. The successful path returns 42 and leaves zero active records.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_region",
    "arguments": [0, 1],
    "import_kinds": {"ioport_resource": "opaque"},
    "driver_registrations": [
      {"io_region": "sensor", "start": 46, "length": 2, "flags": "0x400000",
       "address_bits": 64, "region": "0x4A000000"}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

Declare `ioport_resource` as an opaque import. Match the requested name,
start, length and flags (0 or `0x400000` for multiplexed access). Set `region`
to an opaque guest handle or zero for a busy range. Successful reservations
must be disjoint while active. Release uses the same parent and exact range.
For a 32-bit `resource_size_t` on i386, set `address_bits` to 32 and the
second fixture argument to zero. All records must agree on the address width,
including `io_mappings` when present.

### Copy platform I/O resources and data

`guest_platform_ports` in `*-region-O2.ko` builds two resources and four
bytes of platform data on the guest stack. The example returns 42 after
adding and unregistering the device. On i386 change `resource_size` to 32.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_platform_ports",
    "arguments": [0, 0],
    "import_kinds": {"ioport_resource": "opaque"},
    "driver_policy": {"acpi_resource_checks": "off"},
    "driver_registrations": [
      {"platform_device": "guest", "id": 7, "device": "0x4B000000",
       "resource_size": 64, "data_hex": "0001ff03",
       "io_resources": [
         {"start": 768, "length": 8, "name": "ctrl"},
         {"start": 776, "length": 2}
       ]}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

Use `driver_policy.acpi_resource_checks` set to `"off"` only for a guest
where ACPI resource enforcement is disabled. This selects the early return
from the conflict check. A negative answer to `acpi_resources_are_enforced`
alone does not imply that conflicts are ignored.

Each of the 1 to 64 `io_resources` entries describes a pure `IORESOURCE_IO`
range with an optional exact name. Omit the name for a null pointer. Choose
the actual size of the guest's `struct resource` in bytes, 32 or 40 on i386
and 64 or 96 on 64-bit targets. Supply 1 to 4096 exact bytes in `data_hex`
when the driver copies platform data. To test cleanup, set `resource_errno`
or `data_errno` to 12 for a failed copy, or set `add_errno` for a failed
registration. Inspect the individual statuses in `driver_registrations.records`
to distinguish a failed step from a skipped one.

### Map a PCI memory BAR

Use [`io_mappings`](#read-a-guest-io-mapping) for a read-only snapshot
of a PCI memory BAR. The module must call a
[PCI mapping helper](https://github.com/torvalds/linux/blob/v6.12/drivers/pci/iomap.c#L28-L144).
Use the exact `op` and provide the guest `device` pointer, `bar` (0–5),
`bar_start` and `bar_size` in bytes, and the `maxlen` argument. Range
helpers also require `offset`. On i386 the resource fields follow
`address_bits`, but the device, offset and maximum length are 32-bit
[ABI arguments](https://github.com/torvalds/linux/blob/v6.12/include/asm-generic/pci_iomap.h#L10-L19).

The effective address is `bar_start + offset`. The length is the
remaining range, capped by a nonzero `maxlen`. Zero starts or offsets
at or beyond the end require `fail=true`. Supply full guest pages in
`bytes_hex` for successful requests. Reported `physical` and `size`
describe the selected subrange. Release it with `pci_iounmap` using
the original device and the exact returned pointer. PCI and ordinary
mappings share the 16 MiB limit and cannot overlap active physical pages.

Bind `pci_config-O2.ko` as `core`. This example returns `0x2A` after
three releases and one failed mapping. The last request exposes four
bytes of the BAR despite the larger maximum length.

```python
page = bytearray(4096)
page[35:39] = bytes.fromhex("23010276")
bar = dict(device=7, bar_start="0x112340000", bar_size=39, bytes_hex=page.hex())
requests = [
    dict(bar, op="pci_iomap_range", bar=2, offset=35, maxlen=4),
    dict(bar, op="pci_iomap", bar=2, maxlen=0),
    dict(op="pci_iomap_wc", device=7, bar=3, bar_start=0, bar_size=0,
         maxlen=8, fail=True),
    dict(bar, op="pci_iomap_wc_range", bar=4, offset=35, maxlen=1024),
]
environment = dict(kind="linux-kernel", module_id="core", cpu=dict(backend="unicorn"),
                   symbol="guest_pci_map", arguments=[7, 0], kernel_page_size=4096,
                   io_mappings=dict(address_bits=64, requests=requests))
```

This covers memory BARs only. The model records the caller's mapping
variant without simulating cache attributes, posted writes or host hardware.

### Map a whole PCI memory BAR

For [`pci_ioremap_bar` and `pci_ioremap_wc_bar`](https://github.com/torvalds/linux/blob/v6.12/drivers/pci/pci.c#L211-L242)
use the same `io_mappings` table. Supply `device`, `bar`, `bar_start`
and `bar_size`. Omit `offset` and `maxlen`. The helper takes only the
device and BAR index. The resource address may be zero. The size must
fit an unsigned guest word even with 64-bit resources on i386.

A successful request describes an assigned memory resource and supplies
complete pages in `bytes_hex`. For an unavailable BAR or failed mapping,
set `fail=true` and omit the bytes. Unmap the exact returned pointer
with `iounmap`. The write-combining variant also exposes a read-only
snapshot. The guest does not interact with a host device.

### Read a guest I/O mapping

Bind `X64-firmware-O2.ko` or `AArch64-firmware-O2.ko` as `demo`. For
`I386-firmware-O2.ko` set `address_bits` to 32 for this entry point. The
example checks the driver's null return path and returns `0x2A`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_io_memory",
    "arguments": [1],
    "kernel_page_size": 4096,
    "io_mappings": {
      "address_bits": 64,
      "requests": [
        {"op": "ioremap", "physical": "0x12340023", "size": 4, "fail": true}
      ]
    }
  },
  "run": {"limits": {"instructions": 10000}}
}
```

To read from a mapping instead, load that JSON as `config` and supply the
complete page containing the four bytes. The address retains the offset
`0x23`. The fixture checks the signature, reads the values and releases
the mapping before returning `0x2A`.

```python
page = bytearray(4096)
page[0x23:0x27] = bytes.fromhex("3700f12a")
env = config["environment"]
env["arguments"] = [0]
request = env["io_mappings"]["requests"][0]
del request["fail"]
request["bytes_hex"] = page.hex()
```

Standalone modules can replay up to 64 ordered calls to `ioremap`,
`ioremap_cache`, `ioremap_uc`, `ioremap_wc`, `ioremap_wt`, `ioremap_np`,
`ioremap_prot` and arm64 `__ioremap_prot`. The last two require the exact
`prot` argument. On i386 declare the module's actual `resource_size_t`
width (32 or 64 bits). On x86-64 and arm64 it defaults to 64. Use 4 KiB
pages on x86. Set `kernel_page_size` to 4096, 16384 or 65536 on arm64,
including Android GKI.

Each request matches `op`, the physical identifier and the byte count.
Use `fail: true` alone for a null result, or supply `bytes_hex` for all
covered pages, including any prefix and suffix. Each request is limited
to 16 MiB and the total page data must fit both 16 MiB and the guest
memory budget. Pages are private, read-only snapshots. No operation
accesses host devices or models cache attributes, writes or device
side effects. Active physical pages cannot overlap. `iounmap` requires
the original returned address. Replaying the same range later gives a
new address, so stale reads fail. `check_signature` compares bytes until
the first mismatch and counts the bytes read against the helper budget.

Inspect `io_mappings.records` for `pending`, `failed`, `active` or
`released`. After the read above, `consumed` and `released` both equal
`0x1` and `active` equals `0x0`.

### Replay firmware requests

A driver can request a different name from those listed in `.modinfo`.
Supply the exact calls in order, including expected failures. Bind
`I386-firmware-O2.ko`, `X64-firmware-O2.ko` or `AArch64-firmware-O2.ko` as `demo` to try this
example. The driver uses the second object after releasing the first and
returns `0x2A`. The report shows four consumed requests, two released
objects and no active objects.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_firmware",
    "firmware": [
      {"op":"request_firmware","device":"0x5a00","name":"board/radio.bin","bytes_hex":"008012ff"},
      {"op":"firmware_request_nowarn","device":"0x5a00","name":"board/missing","errno":2},
      {"op":"request_firmware_direct","device":"0x5a00","name":"board/extra.bin","bytes_hex":"2a"},
      {"op":"firmware_request_platform","device":0,"name":"platform.bin","errno":5}
    ]
  }
}
```

Use `firmware` with a module and no `kernel_id`. Each record names one
of the four [loader-owned operations](https://github.com/torvalds/linux/blob/v6.12/drivers/base/firmware_loader/main.c)
above. The device is the guest pointer passed to that call, including zero
for a null device. The name is a nonempty UTF-8 string of at most 4095
bytes. An operation, name or device mismatch stops before consuming the
record. Choose exactly one outcome.

* `bytes_hex` supplies the nonempty, decoded firmware bytes. Success
  writes a pointer to a read-only [firmware object](https://github.com/torvalds/linux/blob/v6.12/include/linux/firmware.h)
  and returns zero. `size` counts the supplied bytes, `data` points to
  read-only guest memory and the loader's private pointer is null.
  These fields are three guest words, 12 bytes on i386 and 24 on LP64.
* `errno` is a positive value from 1 to 4095. The helper clears the
  caller's output pointer and returns the negative error.

`release_firmware` consumes no request record. It unmaps the descriptor
and data for a live object. [Releasing a null pointer](https://github.com/torvalds/linux/blob/v6.12/drivers/base/firmware_loader/main.c#L1092-L1099)
succeeds even when no `firmware` list was supplied. A repeated release
or a different nonzero pointer stops the run. Requests and releases persist across
nested calls. The `firmware` report gives `requests`, `consumed`, `active`,
`released` and `reserved_bytes`. The budget covers a 4 KiB descriptor
page and page-rounded payload per success, reserved against `memory_limit`
even before the first call. The same list also accepts [driver buffers](#load-firmware-into-a-driver-buffer).
It allows 1 to 256 requests and up to
16 MiB of decoded data in total, subject to the input size limit.

The guest receives only the supplied bytes. Execution omits host and
platform searches, decompression, userspace fallback, shared caches,
background workers and transfers to hardware.

### Prepare firmware from a directory

To use the [callback example](#deliver-a-firmware-callback) with a local
file, save its configuration as `request.json`. Replace the request's
`"bytes_hex":"00ff2a"` with `"from_file":"raw"` and put those three
bytes in `firmware/radio.bin`. Prepare the standalone module against a
matching kernel. The fixture uses `X64-linked.elf`.

```sh
python3 scripts/prepare_linux_kernel.py --kernel X64-linked.elf \
  --firmware-dir firmware --options request.json X64-fwasync-O2.ko > execution.json
```

The preparation script embeds `bytes_hex` in the output. The execution
host needs only the resulting configuration and the module. Choose one
source per row. Inline data and explicit failures in other rows stay intact.

| `from_file` | File below the specified directory for `name: radio.bin` |
| --- | --- |
| `raw` | `radio.bin` |
| `xz` | `radio.bin.xz` |
| `zstd` | `radio.bin.zst` |

Use relative paths with ordinary files and directories. The script
requires descriptor-relative open with `O_NOFOLLOW`. It refuses symlinks,
empty or missing files, traversal and additional compressed members.
It never tries a different suffix. Zstd requires Python 3.14 or
`backports.zstd`. Compressed inputs together may occupy up to 32 MiB.
The printed execution JSON including hex data must fit 2 MiB.

A [partial request](https://github.com/torvalds/linux/blob/v6.12/drivers/base/firmware_loader/main.c#L862-L873)
requires `raw`. It reads up to `size` bytes starting at `offset` and
can end early at EOF. A full buffer request must fit the entire decoded
file. A missing file stops preparation. To replay a missing response,
supply `errno` or the asynchronous `missing` field instead of `from_file`.

### Deliver a firmware callback

Load `I386-fwasync-O2.ko`, `X64-fwasync-O2.ko` or
`AArch64-fwasync-O2.ko` as `demo`. The module submits a
[firmware request](https://github.com/torvalds/linux/blob/v6.12/drivers/base/firmware_loader/main.c#L1112-L1124).
At the wait, `fw_received` reads the final byte, releases the firmware
and signals `fw_done`. The waiting driver resumes and returns `0x2A`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend":"unicorn"},
    "symbol": "guest_static_async",
    "spinlock_layout": "qspinlock",
    "firmware": [
      {"op":"request_firmware_nowait","name":"radio.bin","device":"0x5a00",
       "uevent":true,"gfp":"0xdc0","callback":"fw_received",
       "delivery":"on_wait","completion_symbol":"fw_done","bytes_hex":"00ff2a"}
    ]
  }
}
```

Record `request_firmware_nowait` in the same `firmware` list. The guest
must pass the main module’s `__this_module`, a matching boolean `uevent`,
name, nonzero device, 32-bit `gfp` flags and the address of the named
local callback. The optional guest word `context` checks the sixth
argument. The actual context is always forwarded unchanged.

- A positive `errno` rejects submission. Leave out `delivery` and the
  result data. There is no callback.
- On acceptance, supply `bytes_hex` for a regular read-only firmware
  object or `"missing":true` for a null firmware pointer. The helper
  returns zero in both cases.
- `"delivery":"before_return"` runs the callback before returning to
  the caller. `"delivery":"on_wait"` queues one callback until a
  `wait_for_completion` variant uses the selected object. Set
  `spinlock_layout` to `qspinlock` and provide either a guest address in
  `completion` or the name of a local data object in `completion_symbol`.
  The original wait, including its timeout, resumes after the callback.

Only one callback can be pending. The guest continuation shares the
caller's stack, CPU and execution limits. The model replays the specified
ordering without starting a worker thread. Nested asynchronous submissions
are unsupported. Check `async_requests`, `pending`, `callbacks`, `missing`
and `rejected` in the `firmware` report. A pending request may span
successive invocations in one session.

### Load firmware into a driver buffer

Load `I386-fwbuf-O2.ko`, `X64-fwbuf-O2.ko` or `AArch64-fwbuf-O2.ko`
as `demo`. Here the two [buffer requests](https://github.com/torvalds/linux/blob/v6.12/drivers/base/firmware_loader/main.c#L1044-L1087)
overlap. The driver reads the same bytes through both descriptors, releases
them and still owns the buffer. The third request fails with `-ENOENT`.
The driver returns `0x2A`, leaving `a500812a80a5a5a5` at `0x60000000`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend":"unicorn"},
    "symbol": "guest_fwbuf",
    "arguments": ["0x60000000"],
    "heap": {"size":4096,"fill":165},
    "firmware": [
      {"op":"request_firmware_into_buf","device":"0x5a00","name":"eeprom",
       "size":7,"bytes_hex":"0081ff"},
      {"op":"request_partial_firmware_into_buf","device":"0x5a00","name":"rom",
       "size":4,"offset":"0x12345678","bytes_hex":"0a80"},
      {"op":"request_firmware_into_buf","device":"0x5a00","name":"absent",
       "size":8,"errno":2}
    ]
  }
}
```

The two calls share the ordered `firmware` list and its total data limit.
Set `size` to the caller's nonzero capacity in bytes, up to 16 MiB. Only
`request_partial_firmware_into_buf` takes `offset`, a guest-sized file
offset. Use `bytes_hex` for the response starting at that offset. The
emulator checks the offset and copies the given bytes once. A short
response leaves the rest of the buffer untouched.

The complete capacity must be writable on success and disjoint from the
output pointer slot. The read-only descriptor, pointer and bytes are
published together. The descriptor's `size` is the response length and
its `data` points into the caller's memory. Each success reserves only a
4 KiB descriptor page. `release_firmware` unmaps just that page.
An observed loader failure (`errno`) clears the output pointer and leaves
the buffer intact. Check `firmware.buffer_requests` for the number of
configured buffer calls and `copied_bytes` for the bytes copied so far.

### Replay driver register accesses

Use `regmap` to call a standalone driver with a known sequence of
[synchronous register accesses](https://github.com/torvalds/linux/blob/v6.12/drivers/base/regmap/regmap.c).
The map handle identifies a guest object. It must fit the guest pointer
width, be nonzero and fall outside Linux's error pointer range. A handle does not allocate or dereference
host storage. No live bus or device is involved.

For a runnable example use `I386-regmap-O2.ko`, `X64-regmap-O2.ko`
or `AArch64-regmap-O2.ko`
from `NeverDLinuxKernelFixtures` as the module named `demo`. The first
argument is the opaque handle. The last argument points to the first
four bytes of a private guest arena.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "heap": {"size": 4096, "fill": 165},
    "symbol": "guest_read",
    "arguments": [8, 1, "0x60000000"],
    "regmap": [{"op": "read", "map": 8, "reg": 1, "value": 42}]
  }
}
```

After `run`, a `read` of eight bytes at `0x60000000` returns
`2a000000a5a5a5a5`. The report includes `regmap.transactions` and
`regmap.consumed` as hexadecimal counts. Nested calls share the cursor.
A mismatch, exhausted sequence or inaccessible buffer stops the call
before advancing it. Supplying `kernel_id` and `regmap` together is
an error. A definition supplied by a dependency still runs in the guest.

Each of the 1 to 4096 records names `op`, `map` and a 32-bit unsigned
`reg`. The operation name follows the `regmap_` prefix in the import.

| `op` | Additional fields and effects |
|---|---|
| `read` | Write the unsigned 32-bit `value` in little-endian order. For a failed read give `errno` instead and leave the output unchanged. |
| `write` | Match the unsigned 32-bit `value` even when `errno` is present. |
| `update_bits_base` | Match `mask`, `value` and optional `force` (default false). A success requires `changed`, true for a forced write. On error omit `changed`. A non-null output receives one boolean byte, false on error. Asynchronous updates are unsupported. |
| `bulk_read`, `bulk_write` | Give `bytes_hex` in guest order and the register `width` in bytes (1, 2 or 4). The count must equal the number of complete registers. |
| `raw_read`, `raw_write` | Give `bytes_hex` in transfer order. The count is in bytes. |

Scalar accesses return zero or the negative of the declared `errno`
(1 to 4095). Bulk and raw transfers require a complete successful
observation of 1 to 65536 bytes. The execution JSON and helper transfer
budgets also apply. A write checks its observed input. Any subsequent
read needs its own observation.

### Replay PCI configuration accesses

For a standalone module on i386, x86-64 or arm64, supply 1 to 4096
observed `pci_config` calls in execution order. Omit `kernel_id`. In
`pci_config-O2.ko` the following example returns zero and writes
`78 56 34 12` to the guest output buffer.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "core",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_pci_read",
    "arguments": [7, "0x60000100"],
    "heap": {"size": 4096, "fill": 165},
    "pci_config": [
      {"op": "pci_read_config_dword", "device": 7, "offset": 4, "status": 0, "value": "0x12345678"}
    ]
  }
}
```

- Use the exact [device helper](https://github.com/torvalds/linux/blob/v6.12/drivers/pci/access.c#L526-L578)
  name `pci_read_config_byte`, `pci_write_config_word` or another
  combination of read/write and byte/word/dword. Match `device` to the
  first argument. For [bus helpers](https://github.com/torvalds/linux/blob/v6.12/drivers/pci/access.c#L22-L74)
  such as `pci_bus_read_config_dword` use `bus` and `devfn` (0–255)
  instead. Identities are nonzero guest pointers outside the error range.
- Give a byte `offset` from 0 through 4095 and a [PCI BIOS status](https://github.com/torvalds/linux/blob/v6.12/include/linux/pci.h#L717-L723)
  (`0`, `0x81`, `0x83`, `0x86`, `0x87`, `0x88` or `0x89`).
  Use `value` for the observed input of every write and the output of
  each successful read. It must fit the unsigned access width.
- For an unaligned access specify `0x87`. An unaligned read omits
  `value` and leaves the destination intact. Other failed reads default
  to all ones. Supply an explicit `value` to reproduce
  [older bus behavior](https://github.com/torvalds/linux/blob/v5.15/drivers/pci/access.c#L32-L45).

The `pci_config` report includes `transactions`, `consumed`, `reads`,
`writes` and `errors`. A mismatched call or an unwritable output stops
execution before consuming the row. Each read uses its own observation.
Writes do not change future rows. The model performs no host PCI access.

### Negotiate driver DMA masks

Use `dma_masks` with a standalone i386, x86-64 or arm64 module. Bind
`I386-pci_config-O2.ko`, `X64-pci_config-O2.ko` or `AArch64-pci_config-O2.ko`
as `demo` for this example. It returns 42 after checking both masks,
including two rejected requests and a null streaming pointer.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_dma_masks",
    "heap": {"size": 4096, "fill": 0},
    "arguments": ["0x60000100", 64, 0],
    "dma_masks": {
      "layout": {"dma_mask": 8, "coherent_dma_mask": 16, "address_bits": 64},
      "transactions": [
        {"op":"dma_set_mask","device":"0x60000100","mask":"0xffffffffffffffff","supported":true},
        {"op":"dma_set_coherent_mask","device":"0x60000100","mask":"0x1ffffffff","supported":true},
        {"op":"dma_set_mask","device":"0x60000100","mask":"0x7fffffff","supported":false},
        {"op":"dma_set_coherent_mask","device":"0x60000100","mask":"0x7fffffff","supported":false},
        {"op":"dma_set_mask","device":"0x60000100","mask":65535,"supported":true},
        {"op":"dma_set_mask","device":"0x60000100","mask":"0x10000ffff","supported":true}
      ]
    }
  }
}
```

Supply 1 to 4,096 ordered `transactions`. Each `op` matches an exact
`device` pointer and the original 64-bit `mask`. `supported` records whether
the device accepts the mask after conversion to `dma_addr_t`. Following the
[Linux helpers](https://github.com/torvalds/linux/blob/v6.12/kernel/dma/mapping.c#L800-L832),
`dma_set_mask` writes through the `dma_mask` pointer and `dma_set_coherent_mask`
updates the inline `coherent_dma_mask`. Both destinations hold eight bytes,
even with 32-bit DMA addresses. The fields can share a destination.
Rejection or a null streaming pointer gives `-EIO` and preserves both values.
An unexpected call stops before consuming a row.

For a real driver, give the two byte offsets in `struct device` and
`address_bits` (64, or 32 on i386). With `--driver-layouts`, omit `layout`
to use matching BTF. `scatterlist.dma_address` supplies the width.

For direct DMA on [kernels that track synchronization](https://github.com/torvalds/linux/blob/v6.12/kernel/dma/mapping.c#L409-L428),
give `dma_skip_sync_bit` and, if present, `dma_coherent_bit` as absolute
bit offsets in `struct device`. A successful streaming call copies the
coherency flag into the skip bit or sets the bit when the architecture
[assumes coherence](https://github.com/torvalds/linux/blob/v6.12/include/linux/dma-map-ops.h#L213-L228).
When the device has an operations pointer, supply `dma_ops` as a byte
offset. A non-null operations table stops the update. BTF can provide
these fields too. Without a skip bit, only the mask changes.

The report gives `transactions`, `consumed` and `errors`. This models mask
negotiation only. DMA transfers, IOMMU mappings, cache synchronization
and host hardware are outside this model.

### Set carrier state before network device registration

For a standalone driver, list the guest `net_device` addresses it can use
before registration. The [Linux helpers](https://github.com/torvalds/linux/blob/v6.12/net/sched/sch_generic.c#L550-L596)
`netif_carrier_on` and `netif_carrier_off` clear or set
[`__LINK_STATE_NOCARRIER`](https://github.com/torvalds/linux/blob/v6.12/include/linux/netdevice.h#L298-L305)
in the same guest word that `netif_carrier_ok` tests inline.
`netif_carrier_event` leaves the device unchanged at this stage.
Bind a PCI fixture above as `demo` to run this example. It returns 42.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_carrier",
    "heap": {"size": 4096, "fill": 165},
    "arguments": ["0x60000100", 0],
    "netif_carrier": {
      "devices": ["0x60000100"],
      "layout": {"state": 16, "reg_state": 32}
    }
  }
}
```

The offsets above are for the fixture. For a real driver, omit `layout`
and use `--driver-layouts` with matching BTF, or supply the byte offsets
of the native word `state` and the registration byte `reg_state`.
The latter can also occupy the first eight bits of an enum field.
Unlisted devices and states other than `NETREG_UNINITIALIZED` stop before
any write. The report counts transitions in `up` and `down`, repeated
requests in `unchanged` and event calls in `events`. Linkwatch work,
registered device counters and watchdog timers are outside this model.

### Hold references to initialized devices

For a standalone module, list the guest device addresses whose lifetimes
are already established. [`get_device` and `put_device`](https://github.com/torvalds/linux/blob/v6.12/drivers/base/core.c#L3543-L3557)
change the same 32-bit reference count that the driver reads inline.
Bind a PCI fixture above as `demo`. This example returns 42.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_device_refs",
    "heap": {"size": 4096, "fill": 165},
    "arguments": ["0x60000100", 0],
    "device_refs": {"devices": ["0x60000100"], "refcount": 16}
  }
}
```

`devices` accepts one to 4,096 distinct, nonzero, pointer-aligned addresses.
`refcount` is the byte offset of `kobj.kref.refcount.refs.counter` within
`struct device`. Supply a multiple of four or let `--driver-layouts`
derive it from BTF. The device must already hold a positive, unsaturated
reference. A null argument is a no-op. A successful get returns the device
and increments the count. A put decrements the count unless it would trigger
[final release](https://github.com/torvalds/linux/blob/v6.12/include/linux/kref.h#L59-L68).
Final release, overflow and unlisted devices stop before the count changes.
The report exposes `gets`, `puts` and `null_calls`. This models one
guest execution thread and does not run device teardown callbacks.

### Allocate and release coherent DMA buffers

Use `dma_buffers` and `heap` with a standalone module on i386, x86-64
or arm64. Bind one of the three PCI fixtures above as `demo`. This
example returns 42 after checking a zeroed buffer, a failed request,
release, reuse and the width of the returned bus address.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_dma_buffers",
    "heap": {"size": 131072, "fill": 165},
    "kernel_page_size": 4096,
    "arguments": ["0x20010000", 64, 0],
    "dma_buffers": {
      "address_bits": 64,
      "allocations": [
        {"device":"0x20010000","size":71,"gfp":"0xcc0","handle":"0x123400000000"},
        {"device":"0x20010000","size":39,"gfp":"0xcc0","handle":null},
        {"device":"0x20010000","size":4097,"gfp":"0xcc0","handle":"0x123400000000"}
      ]
    }
  }
}
```

Declare one to 4,096 ordered `allocations` for
[`dma_alloc_attrs` and `dma_free_attrs`](https://github.com/torvalds/linux/blob/v6.12/kernel/dma/mapping.c#L545-L601).
Each allocation matches the guest `device`, requested `size` in bytes
and 32-bit `gfp` flags. Both helpers require zero attributes. A `null`
handle returns a null pointer without writing the output slot. A numeric
`handle` of zero is a valid bus address.

Set `address_bits` to 64 or, on i386, 32 if the kernel uses a narrow
`dma_addr_t`. It must agree with `dma_masks` when both are present.
`--driver-layouts` can infer the width from kernel BTF. The bus address
must align to the next power of two covering the request, with a minimum
of one guest page. On arm64 supply `kernel_page_size`. Live ranges on
the same device cannot overlap. A successful observation needs enough
guest heap and service budget to clear the block and store the handle.

[Release](https://github.com/torvalds/linux/blob/v6.12/Documentation/core-api/dma-api.rst#L27-L66)
requires the original device, byte count, guest pointer and bus address.
The report counts `consumed` requests, `failed` observations, `freed`
buffers and `live` allocations. The model does not transfer data to a
device, set up an IOMMU, map physical memory or simulate cache behavior.

### Reserve PCI BARs

Use `pci_regions` with a standalone module on i386, x86-64 or arm64.
Declare one to 64 distinct nonzero guest device pointers. Each entry
gives a complete inventory of the endpoint's six standard BARs.
`memory` and `io` are disjoint bitmasks. Supply at least one. An
explicit zero denotes no resources of that kind. Optional `busy`
marks a subset held by other users for the entire run.

Bind `pci_config-O2.ko` as `core`. This example returns `0x2A`.
An initial request for all BARs on device 7 encounters busy BAR 5.
The next request for BAR 0 succeeds because the first call rolled back.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "core",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_pci_regions",
    "arguments": [7, 8, 0],
    "pci_regions": [
      {"device": 7, "memory": 37, "io": 2, "busy": 32},
      {"device": 8, "memory": 5}
    ]
  }
}
```

- [`pci_select_bars`](https://github.com/torvalds/linux/blob/v6.12/drivers/pci/pci.c#L5935-L5949)
  accepts [`IORESOURCE_MEM` and `IORESOURCE_IO`](https://github.com/torvalds/linux/blob/v6.12/include/linux/ioport.h#L35-L36)
  individually or together. This inventory excludes ROMs and bridge windows.
- [`pci_request_region`](https://github.com/torvalds/linux/blob/v6.12/drivers/pci/pci.c#L3720-L3770)
  selects one index from 0 to 5. `pci_request_regions` selects all six.
  `pci_request_selected_regions` uses the low six bits of the caller's mask.
  Both plural forms support `_exclusive` for memory BARs. A conflict returns
  `-EBUSY` without acquiring any of the requested BARs.
- [Release](https://github.com/torvalds/linux/blob/v6.12/drivers/pci/pci.c#L3772-L3858)
  with `pci_release_region`, `pci_release_regions` or
  `pci_release_selected_regions`. Empty BARs are skipped. Attempting
  to release an unowned resource stops the call before any change.

Inspect `pci_regions.devices` for `owned` and `exclusive` masks and
`pci_regions` for `requests`, `releases` and `conflicts`. The state
is per device. No host resources are acquired. Resource names are
opaque. These reservations do not map memory or grant port access.

### Track PCI device enables and bus mastering

Use `pci_device` with a standalone module on i386, x86-64 or arm64.
Each transaction matches one helper and one aligned `struct pci_dev *`
in guest memory. Bind `pci_config-O2.ko` as `core` for this example.
The fixture initializes a small test object and returns `0x2A`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "core",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_pci_enable",
    "heap": {"size": 4096, "fill": 0},
    "arguments": ["0x60000100", 0],
    "pci_device": {
      "layout": {"enable_cnt": 4, "is_busmaster_bit": 77},
      "transactions": [
        {"op": "pci_enable_device_mem", "device": "0x60000100", "count": 0, "errno": 16},
        {"op": "pci_enable_device", "device": "0x60000100", "count": 0},
        {"op": "pci_set_master", "device": "0x60000100", "count": 1},
        {"op": "pci_enable_device_mem", "device": "0x60000100", "count": 1},
        {"op": "pci_disable_device", "device": "0x60000100", "count": 2},
        {"op": "pci_clear_master", "device": "0x60000100", "count": 1},
        {"op": "pci_set_master", "device": "0x60000100", "count": 1},
        {"op": "pci_disable_device", "device": "0x60000100", "count": 1}
      ]
    }
  }
}
```

For a real module, supply the **byte** offset of `enable_cnt` and the
absolute **bit** offset of `is_busmaster` from the start of `pci_dev`.
The count is an aligned 32-bit atomic integer. Both fields must be
disjoint and fit in the first 64 KiB. With `--driver-layouts` omit
`layout` to infer these fields from BTF. The script checks each named
import and rejects conflicting offsets.

- Initialize guest memory before entry. Optional `count` checks the
  reference count **before** that call. Inline checks use the same bytes.
- [Enabling](https://github.com/torvalds/linux/blob/v6.12/drivers/pci/pci.c#L2002-L2062)
  with `pci_enable_device` or `pci_enable_device_mem` increments the
  count. On the first enable only, an observed `errno` of 1 through
  4095 returns its negative and leaves both fields unchanged.
- [Disabling](https://github.com/torvalds/linux/blob/v6.12/drivers/pci/pci.c#L2128-L2139)
  decrements the count. Only the last disable clears the master bit.
  [Setting or clearing the bit](https://github.com/torvalds/linux/blob/v6.12/drivers/pci/pci.c#L4017-L4089)
  leaves the count and neighboring flags intact.

The `pci_device` report gives `transactions`, `consumed` and `errors`.
An observed failed enable counts as consumed. Mismatch, overflow and
unbalanced disable stop execution before changing the device. The
model covers these two driver-visible fields only. It performs no
bridge, power, DMA or host configuration operations.

### Find a PCI capability

Place [PCI capability lookups](https://github.com/torvalds/linux/blob/v6.12/drivers/pci/pci.c#L431-L576)
in the same `pci_config` sequence as configuration reads and writes.
For example, bind `pci_config-O2.ko` as `core`. The entry returns
`0x2A` after seven lookups and one byte read.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "core",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_pci_lookup",
    "arguments": [7, 8],
    "pci_config": [
      {"op":"pci_find_capability","device":7,"cap":9,"value":64},
      {"op":"pci_read_config_byte","device":7,"offset":67,"value":8,"status":0},
      {"op":"pci_find_next_capability","device":7,"start":64,"cap":9,"value":252},
      {"op":"pci_find_next_capability","device":7,"start":252,"cap":9,"value":0},
      {"op":"pci_bus_find_capability","bus":8,"devfn":0,"cap":255,"value":128},
      {"op":"pci_find_ext_capability","device":7,"cap":65535,"value":256},
      {"op":"pci_find_next_ext_capability","device":7,"start":256,"cap":65535,"value":4092},
      {"op":"pci_find_next_ext_capability","device":7,"start":0,"cap":1,"value":0}
    ]
  }
}
```

- For `pci_find_capability` and `pci_find_next_capability` use a
  `device` and an 8-bit `cap` ID. For `pci_bus_find_capability`
  use `bus` and `devfn` in place of `device`.
- Supply the observed position in `value`. Zero means no match.
  Conventional positions are multiples of four from 64 to 252.
  For `pci_find_ext_capability` and `pci_find_next_ext_capability`
  use a 16-bit ID and positions from 256 to 4092, also four-byte aligned.
- Only the two `next` helpers take `start`, the previous position.
  `pci_find_next_ext_capability` also accepts zero to begin the search.
  A nonzero result must differ from `start`. Omit `status` and `offset`.

Each matching lookup increments `consumed` and `lookups`, including
a search that returns zero. The environment replays the helper result
directly. It does not walk guest configuration bytes.

### Replay USB control transfers

Load `I386-usb_control-O2.ko`, `X64-usb_control-O2.ko` or
`AArch64-usb_control-O2.ko` as `demo`. This driver requests four bytes
from a device and receives two. It checks that the other two bytes
and adjacent guards are intact, then returns 42.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_usb_control",
    "arguments": [1],
    "usb_control": [
      {"op": "msg", "device": "0x45000000", "pipe": "0x80018280",
       "request": 133, "request_type": 193, "value": "0xabcd",
       "index": "0xfedc", "length": 4, "timeout_ms": 3001, "bytes_hex": "802a"}
    ]
  }
}
```

Supply 1 to 4096 ordered records for a standalone module without
`kernel_id`. Each matches the device pointer, an 8-bit request and
request type, the 16-bit value, index and requested length, and a
nonnegative timeout in milliseconds. Bit 7 of `request_type` marks
input to the guest. `bytes_hex` follows transfer order.

| `op` | Additional inputs | Result |
|---|---|---|
| `msg` | A [Linux control pipe](https://github.com/torvalds/linux/blob/v6.12/include/linux/usb.h#L1840-L1880) | [`usb_control_msg`](https://github.com/torvalds/linux/blob/v6.12/drivers/usb/core/message.c#L128-L153) returns the transferred byte count. Short input modifies only the returned prefix. |
| `send` | `endpoint` from 0 to 15 and 32-bit `memflags` | [`usb_control_msg_send`](https://github.com/torvalds/linux/blob/v6.12/drivers/usb/core/message.c#L188-L210) checks the outgoing bytes and returns zero on success. |
| `recv` | `endpoint` from 0 to 15 and 32-bit `memflags` | [`usb_control_msg_recv`](https://github.com/torvalds/linux/blob/v6.12/drivers/usb/core/message.c#L251-L282) copies a complete reply and returns zero. A short reply returns `-EREMOTEIO` without changing the destination. |

To compare the two short-read paths, change the argument to 10, set
`op` to `recv`, replace `pipe` with `"endpoint":3,"memflags":"0x1800"`
and keep the same two bytes. With this observation stream, a null
destination or zero size passed to `recv` returns `-EINVAL` before
consuming a transfer.

For output, supply the entire requested payload even on an error, using
`""` for no data. A successful output `msg` can set `transferred` to
a smaller count. For input, supply at most the requested number of
bytes. On failure use a positive `errno` (1 to 4095) and omit input
bytes. Matched device errors advance `usb_control.consumed`. A mismatch
or inaccessible buffer needed for the transfer leaves the current
observation pending. The model checks the guest API only. It has no
USB controller, asynchronous completions, quirk delays or host USB access.

### Replay I2C message transfers

Load `I386-i2c-O2.ko`, `X64-i2c-O2.ko` or `AArch64-i2c-O2.ko` as `demo`.
Here the adapter completes the first of two reads. After `run`, both
`return_value` and `i2c.consumed` are `0x1`. The first two bytes of
`i2c_result` are `4a 51`. The second read leaves its destination untouched.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_i2c_pair",
    "arguments": ["0x80001000", 0],
    "i2c": [
      {"op": "transfer", "adapter": "0x80001000", "completed": 1,
       "messages": [
         {"address": 32, "flags": 1, "length": 2, "bytes_hex": "4a51"},
         {"address": 33, "flags": 1, "length": 2}
       ]}
    ]
  }
}
```

Set `i2c` to 1–4096 ordered calls in a module environment without `kernel_id`.
For [`i2c_transfer` and `__i2c_transfer`](https://github.com/torvalds/linux/blob/v6.12/drivers/i2c/i2c-core-base.c#L2059-L2196),
use `op` of `transfer` or `transfer_unlocked`, an opaque `adapter` pointer and
1–64 [messages](https://github.com/torvalds/linux/blob/v6.12/include/uapi/linux/i2c.h#L41-L83).
For `i2c_transfer_buffer_flags`, use `op` of `buffer_flags` with an opaque
`client`, `flags`, `length` and any `bytes_hex` directly on the call. The
wrapper checks its argument flags before the client adds any address bits.
Its single successful message returns the requested byte count. Match each
pointer at guest width, excluding null and error pointers.

- In an array, give the unshifted 7-bit `address`, or a 10-bit address with
  flag `0x10`. Bit 0 selects a read. Match all flag bits. Use the initial
  `length` (0–65535) and the exact `bytes_hex` for writes and completed
  reads, including `""` for zero bytes. For a read with `0x400`, the initial
  length is 1 or 2 with the optional error code. Supply a count byte of 1–32,
  that many data bytes and the optional code. The array length field is updated.
- `completed` counts consecutive messages starting at the first and defaults to
  all messages. Use a positive `errno` of 1–4095 instead for a device error.
  Omit data for uncompleted reads. A matching device error consumes the call.
- The supervisor validates the entire call before publishing any reads.
  A write followed by a read can share a buffer. Overlapping destinations,
  reads into the descriptor array, a write depending on an earlier read,
  inaccessible memory and mismatches stop execution without consuming the
  call. No host bus or driver callback runs.

### Replay SMBus transfers

To exercise a standalone sensor driver, give `smbus` the sequence of
[Linux SMBus wrapper calls](https://github.com/torvalds/linux/blob/v6.12/drivers/i2c/i2c-core-smbus.c).
For example, load `I386-smbus-O2.ko`, `X64-smbus-O2.ko` or
`AArch64-smbus-O2.ko` from
`NeverDLinuxKernelFixtures` as `demo`. The driver swaps the bytes of the
word returned by `i2c_smbus_read_word_data`. After `run`, the environment
report shows `return_value` of `0x2A` and `smbus.consumed` of `0x1`.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_sensor",
    "arguments": ["0x80001000", 2],
    "smbus": [
      {"op": "read_word_data", "client": "0x80001000", "command": 2, "value": "0x2a00"}
    ]
  }
}
```

Each record gives the exact `op` after the `i2c_smbus_` prefix and an
opaque, non-null guest `client` handle outside the error-pointer range.
On i386 the largest allowed handle is `0xfffff000`.
Add `read_` or `write_` to one of the following suffixes.

| Suffix | Required data for a successful call |
|---|---|
| `byte` | An unsigned 8-bit `value` with no command |
| `byte_data` or `word_data` | An 8-bit `command` and an unsigned 8- or 16-bit `value` in CPU order |
| `block_data` | An 8-bit `command` and `bytes_hex` in transfer order |
| `i2c_block_data` | The block fields above, plus the requested `length` for a read |

The wrappers clamp block lengths at
[32 bytes](https://github.com/torvalds/linux/blob/v6.12/include/uapi/linux/i2c.h).
Use the clamped length in the record. For writes, the byte count comes
from `bytes_hex`. For an I²C block read, a short response touches only
the returned bytes and the return value reports their count.

To replay an error supply `errno` from 1 to 4095. Omit result data on a
failed read, retaining the requested length for `read_i2c_block_data`.
A failed write still checks the outgoing payload. Each matched call,
including an adapter error, consumes one observation. A mismatched call
or invalid guest buffer leaves the cursor in place. The report shows
`smbus.transactions` and `smbus.consumed`. The list holds 1 to 4096
records and has its own cursor independent of `regmap`. A bound kernel
supplies its own implementations, so omit `smbus` with `kernel_id`.
No physical bus or adapter is opened.

### Fixed clocks and jiffies

A standalone module can read the 64-bit
[Linux jiffies counter](https://github.com/torvalds/linux/blob/v6.12/include/linux/jiffies.h)
through `jiffies_64` or `get_jiffies_64()`. The `jiffies` symbol at the
same address reads the low 32 bits on i386 and all 64 on x86-64 and
arm64. This read-only page costs 4 KiB and cannot be combined with
`kernel_id`. The initial counter is independent of uptime.

Register `I386-time-O2.ko`, `X64-time-O2.ko` or `AArch64-time-O2.ko` as
`demo`. The following request checks the counter and all five clocks.
Expect a return value of zero.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_clocks",
    "jiffies": "0xFFFFFFFFFFFFFFFE",
    "tick_hz": 300,
    "monotonic_ns": 0,
    "realtime_ns": 2000000037,
    "boottime_ns": 42,
    "tai_ns": 301,
    "raw_ns": 3222222222
  }
}
```

Each nanosecond sample is in the nonnegative signed ktime range. Use a
hex string for large integers. `ktime_get` and `ktime_get_ns` read
`monotonic_ns`. The `real`, `boottime`, `clocktai` and `raw` variants use
their respective samples. The matching `_ns`, `_ts64` and fast
nanosecond forms use the same snapshot. For
[`ktime_get_with_offset`](https://github.com/torvalds/linux/blob/v6.12/include/linux/timekeeping.h)
the selectors 0, 1 and 2 read realtime, boottime and TAI respectively.
The samples stay fixed between [observed waits](#replay-driver-delays).
Each clock requires its own starting value. The monotonic, realtime,
boottime and TAI `_seconds` forms discard the fractional part.
`__ktime_get_real_seconds` uses the same sample as `ktime_get_real_seconds`.

On i386, 64-bit values return in EDX:EAX. A [timespec64](https://github.com/torvalds/linux/blob/v6.12/include/linux/time64.h)
occupies 12 bytes on i386 and 16 on x86-64 and arm64. In an i386
`ns_to_timespec64` call EAX points to the result and ECX:EDX holds the
signed nanosecond argument. This example writes six structures on i386
and three on LP64, where the other three results return in registers.

A standalone module can import the calendar helpers without a clock
sample or `tick_hz`. `mktime64` takes six unsigned fields starting with the
full year and a one-based month. `time64_to_tm` takes signed seconds, a
signed offset in seconds and an output pointer. Linux
[`struct tm`](https://github.com/torvalds/linux/blob/v6.12/include/linux/time.h)
is 32 bytes on i386 and 40 bytes on LP64. Its year is a guest `long`
counted from 1900. The month and day of year start at zero. The LP64
padding before the year stays intact.

The [RTC helpers](https://github.com/torvalds/linux/blob/v6.12/drivers/rtc/lib.c)
use nine 32-bit fields in `rtc_time`. `rtc_time64_to_tm` counts the day
of year from one and clears the DST field. `rtc_year_days` returns a
zero-based count. Both day-count helpers use a zero-based month and
the full year. `rtc_valid_tm` returns `-EINVAL` for a date before 1970 or
invalid input fields. `rtc_tm_to_time64` performs conversion without
calling the validator. Neither reads weekday, day of year or DST.

The standalone `rtc_time64_to_tm` follows the
[Linux 6.12 stable implementation](https://github.com/gregkh/linux/blob/linux-6.12.y/drivers/rtc/lib.c)
that normalizes a negative remainder and weekday. Older builds can
report different fields before 1970. The arithmetic also differs across
kernel releases for extremely large timestamps. To reproduce one build,
invoke the function in that kernel image.

The [tick conversions](https://github.com/torvalds/linux/blob/v6.12/kernel/time/time.c)
use the kernel's `CONFIG_HZ` value in `tick_hz`, from 12 to 12287.
`__msecs_to_jiffies` and `__usecs_to_jiffies` take the low 32 bits and
use the kernel's [generated factors](https://github.com/torvalds/linux/blob/v6.12/kernel/time/timeconst.bc).
`nsecs_to_jiffies` and `nsecs_to_jiffies64` take a full 64-bit argument.
The unsuffixed result fits a guest word. `jiffies_to_msecs` rounds up
and `jiffies_to_usecs` rounds down. On i386 fractional conversions use
the generated 32-bit multipliers, including at saturation boundaries.
At 300 Hz three ticks give 11 ms on i386 and 10 ms on x86-64 and arm64.
The i386 multiplier is slightly greater than 10/3 before rounding.
`jiffies_to_clock_t` and `clock_t_to_jiffies` use USER_HZ 100. For
example, 300 ticks at 300 Hz give 99 clock units because the rounded
tick is 3,333,333 nanoseconds. The workload stops on a missing input.

### Replay driver delays

Use `delays` to reproduce a driver's wait between register accesses.
A record describes the requested arguments and the observed time until
the call returned. No host thread sleeps. Only a standalone module without
`kernel_id` can use these records.

Bind `I386-delay-O2.ko`, `X64-delay-O2.ko` or `AArch64-delay-O2.ko` as
`demo`. The probe returns `0x2A` after seven calls. The counter wraps from
`0xFFFFFFFFFFFFFFFE` to 2. The monotonic clock ends at 16,124,018 ns.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "cpu": {"backend": "unicorn"},
    "module_id": "demo",
    "symbol": "guest_delays",
    "jiffies": "0xFFFFFFFFFFFFFFFE",
    "tick_hz": 250,
    "monotonic_ns": 11, "realtime_ns": 22, "boottime_ns": 33,
    "tai_ns": 44, "raw_ns": 55,
    "delays": [
      {"op":"msleep","msecs":10,"elapsed_ns":12000000,"ticks":3},
      {"op":"usleep_range","min_us":2000,"max_us":3000,"elapsed_ns":4000000,"ticks":1},
      {"op":"usleep_range_state","min_us":50,"max_us":60,"state":2,"elapsed_ns":50000,"ticks":0},
      {"op":"usleep_range_state","min_us":70,"max_us":90,"state":1026,"elapsed_ns":70000,"ticks":0},
      {"op":"__udelay","usecs":3,"elapsed_ns":3000,"ticks":0},
      {"op":"__ndelay","nsecs":7,"elapsed_ns":7,"ticks":0},
      {"op":"__const_udelay","xloops":4295,"elapsed_ns":1000,"ticks":0}
    ]
  }
}
```

The array accepts 1 to 4096 records. `op` names the exact import.
[Millisecond sleeps](https://github.com/torvalds/linux/blob/v6.12/kernel/time/timer.c)
take `msecs` in the range 0 through 2,147,483,647. Range sleeps take
`min_us` and `max_us` in ascending order, including equal bounds.
For a range sleep, only `usleep_range_state` takes `state`, either 2 (uninterruptible)
or 1026 (idle). The observed `elapsed_ns` must cover the requested
milliseconds for `msleep` or minimum microseconds for a range sleep. It can exceed the range's upper
bound when rescheduling takes longer. For busy waits, record the actual
`usecs`, `nsecs` or `xloops` argument. Both
[x86](https://github.com/torvalds/linux/blob/v6.12/arch/x86/lib/delay.c)
and [arm64](https://github.com/torvalds/linux/blob/v6.12/arch/arm64/lib/delay.c)
can pass a scaled loop count. It does not determine elapsed time.

Each matching call adds `elapsed_ns` to all supplied clocks. This assumes
equal clock rates without suspend or clock adjustments. The model
rejects signed overflow across the whole sequence before execution.
Supply `ticks` on every record exactly when `jiffies` is present. This
unsigned delta updates the read-only guest counter, with 64-bit wrap.
A positive `msleep` needs at least one tick. With `tick_hz` the minimum
uses the guest's millisecond conversion, including its maximum timeout.
The caller supplies the observed delta because the tick phase and
scheduling latency are unknown.

On i386, the [range limits](https://github.com/torvalds/linux/blob/v6.12/include/linux/delay.h)
and busy-wait arguments must fit in 32 bits. `ticks` and `elapsed_ns`
retain their full width. Reading `jiffies` gives the low word of
`jiffies_64`. For x86-64 or arm64 you can also set `"gki":"android16-6.12"`
in this example. Some earlier [GKI versions](android-gki-kernels.md#module-parameters)
require one more tick for `msleep`.

`msleep_interruptible` can return early. Supply `tick_hz`, `jiffies` and
the observed `remaining_ticks` in addition to the elapsed time and ticks.
The return value is the guest's `jiffies_to_msecs(remaining_ticks)`.
Rounding can make this larger than the original request. A pending signal
can prevent the first wait. Use zero remaining ticks for a completed wait.

With `delay-O2.ko`, this example returns 12 milliseconds. At 250 Hz the
request rounds to three ticks. The extra tick gives a four-tick timeout,
of which one has elapsed.

```json
{
  "environment": {
    "symbol": "guest_interruptible",
    "tick_hz": 250, "jiffies": 7, "msleep_extra_tick": true,
    "delays": [
      {"op":"msleep_interruptible","msecs":10,"elapsed_ns":4000000,"ticks":1,"remaining_ticks":3}
    ]
  }
}
```

Set `msleep_extra_tick` for non-GKI builds such as
[Linux 6.1](https://github.com/torvalds/linux/blob/v6.1/kernel/time/timer.c#L1957-L1977)
that add one tick. It defaults to false, as in
[Linux 6.12](https://github.com/torvalds/linux/blob/v6.12/kernel/time/timer.c#L2602-L2622).
When `gki` selects the rule, omit `msleep_extra_tick`. Both helpers use the
same rule. The remaining ticks must fit the initial timeout, and `ticks`
must cover the decrease in the remaining count.

The [timeout wrappers](https://github.com/torvalds/linux/blob/v5.10/kernel/time/timer.c#L1690-L1800)
`schedule_timeout_interruptible`, `schedule_timeout_uninterruptible`,
`schedule_timeout_killable` and `schedule_timeout_idle` take a signed guest
`long` in ticks. Set `jiffies` in the environment and record the requested
`timeout` and the observed advances of both counters. For example, this
record returns two ticks to the driver.

```json
{"op":"schedule_timeout_interruptible","timeout":5,"elapsed_ns":12000000,"ticks":3}
```

The remaining time is `max(timeout - ticks, 0)`, including across a
`jiffies` wrap. Both counts must fit a nonnegative signed guest `long`
for a finite wait. A timeout equal to `LONG_MAX` (31 value bits on i386,
63 on x86-64 and arm64) waits indefinitely and returns the same value
for any observed 64-bit tick delta. These helpers replay the observed
wake-up without delivering a signal or switching tasks.

A direct `schedule_timeout` call also reads the state the driver stored
in its task. A [timed wait loop](#replay-a-timed-wait) uses `wait_event`.
For an unqueued single caller in a standalone module use `schedule_task`. Here the task starts at the first byte of the guest heap and
the driver has stored `TASK_INTERRUPTIBLE` before calling the helper.

```json
{
  "environment": {
    "heap": {"size": 4096, "fill": 0},
    "schedule_task": {"task": "0x60000000", "state_offset": 24, "state_size": 4},
    "jiffies": 42,
    "delays": [
      {"op":"schedule_timeout","state":1,"timeout":5,"elapsed_ns":12000000,"ticks":3}
    ]
  }
}
```

Use the address the driver reads as its current task. On arm64 with a
`current_task` block, use `"task":"current_task"` to follow the configured
`SP_EL0` identity. Any `mutex_owner` must identify the same task. The
example offset is build-specific. `scripts/prepare_linux_kernel.py
--task-state` derives the offset and width from `task_struct` BTF and
checks any supplied values. Add `--module-btf` to use module types.
Without BTF, supply `state_offset` and the width in bytes. The width
defaults to four for `__state` and must match the guest word for a
legacy `long state`.

The observed `state` may be 0 (running), 1, 2, 3, 258 (killable),
1026 (idle), 8193 or 8450 (freezable). A mismatch or a read-only state
field stops the call before the clock advances. On success the state
returns to `TASK_RUNNING` (zero) together with the tick update. The
direct call cannot share `schedule_task` with `wait_event` or `kernel_thread`.

Nested calls share the cursor. Inspect `delays.consumed`, clock samples
and `jiffies` after each call. A mismatch or exhaustion stops the run
without consuming a record or advancing time. Scheduler activity and
asynchronous device completion remain unmodeled.

### Allocate whole pages in the guest heap

Use `I386-memory-O2.ko`, `X64-memory-O2.ko` or `AArch64-memory-O2.ko`
as `demo`. This fixture requests three pages with order 2, checks the
alignment and zero fill, frees the allocation and returns 42. The peak
is 16384 bytes and the live count returns to zero.

```json
{
  "environment": {
    "kind": "linux-kernel", "module_id": "demo", "cpu": {"backend": "unicorn"},
    "symbol": "guest_large_alloc", "arguments": [4096, 0],
    "kernel_page_size": 4096, "heap": {"size": 16384, "fill": 165}
  }
}
```

- [`kmalloc_order` and `kmalloc_order_trace`](https://github.com/torvalds/linux/blob/v5.15/mm/slab_common.c#L892-L919)
  require a positive byte count and an order that agrees with
  [`get_order`](https://github.com/torvalds/linux/blob/v6.12/include/asm-generic/getorder.h#L26-L44).
  Use 4096-byte pages on x86. On arm64 supply `kernel_page_size`
  (4096, 16384 or 65536), pass it as the first fixture argument and
  scale the heap to four pages.
- `kmalloc_large`, `kmalloc_large_node`,
  [`__kmalloc_large_noprof` and `__kmalloc_large_node_noprof`](https://github.com/torvalds/linux/blob/v6.12/mm/slub.c#L3935-L3975)
  compute the order from the request. The node variants accept
  `NUMA_NO_NODE` without `__GFP_THISNODE`.
- Each block reserves at least one guest page, rounded up to a power
  of two pages. Exhaustion returns null. A length passed to
  `kvfree_sensitive` cannot exceed the original byte count, even if the
  block is larger. The model uses the private guest arena.

### Allocate virtual kernel pages

Set `heap.vmalloc_size` to reserve a separate virtual address range.
Use `I386-vmalloc-O2.ko`, `X64-vmalloc-O2.ko` or `AArch64-vmalloc-O2.ko`
as `demo`. The fixture allocates two pages for 4097 bytes, fills the
remaining page, then checks exhaustion, reuse and clearing. It returns
42 with eight allocations and eight releases.

```json
{
  "environment": {
    "kind": "linux-kernel", "module_id": "demo", "cpu": {"backend": "unicorn"},
    "symbol": "guest_virtual", "arguments": [4096, 0],
    "kernel_page_size": 4096,
    "heap": {"size": 4096, "fill": 165, "vmalloc_size": 12288}
  }
}
```

Use a positive multiple of the kernel page size. x86 uses 4096. For
arm64 with 16384 or 65536, also change the first argument and reserve
three corresponding pages. The two arenas together must fit 64 MiB
and the execution memory limit. `heap.size` remains the capacity of the
ordinary heap. The report adds `vmalloc_base` and `vmalloc_size` and
counts both arenas in live blocks, failures, bytes and peak usage.

- [`vmalloc`, `vzalloc` and `__vmalloc`](https://github.com/torvalds/linux/blob/v6.12/mm/vmalloc.c#L3671-L3731)
  allocate whole guest pages in first-fit order. The `_node` forms of
  `vmalloc` and `vzalloc` require `NUMA_NO_NODE`. Use the same names with
  `_noprof` for allocation hooks from newer builds.
- [`vmalloc_array`, `vcalloc` and their double-underscore variants](https://github.com/torvalds/linux/blob/v6.12/mm/util.c#L733-L771)
  accept element count and size. Double-underscore forms also take
  flags. `vzalloc`, `vcalloc` and `__GFP_ZERO` clear the block. Other
  requests use `heap.fill`. Zero bytes, multiplication overflow and
  insufficient contiguous space return NULL. Zone, node-placement and
  no-fail policies stop the call.
- [`is_vmalloc_addr`](https://github.com/torvalds/linux/blob/v6.12/mm/vmalloc.c#L74-L79)
  tests membership in the configured range, including free pages.
  `vfree` accepts a live virtual base or NULL. `kfree` rejects virtual
  blocks. [`kvfree` and `kvfree_sensitive`](https://github.com/torvalds/linux/blob/v6.12/mm/util.c#L654-L678)
  can release either kind of ordinary guest allocation. The sensitive
  variant clears at most the requested length. No physical page lookup,
  reclaim, asynchronous freeing or user mapping is modeled.

### Duplicate a kernel buffer

[`kvmemdup`](https://github.com/torvalds/linux/blob/v6.12/mm/util.c#L148-L166)
accepts the source, byte count and GFP flags on i386, x86-64 and arm64.
It uses the [`kvmalloc` fallback rules](#select-a-node-allocation-abi)
and copies exactly that many bytes. A zero length returns `ZERO_SIZE_PTR`.
If allocation fails, it returns null without reading the source. Once an
allocation succeeds, an unreadable source or an exhausted copy budget
stops execution and releases the temporary allocation. This cleanup also
applies to `kmemdup`, `kmemdup_noprof`, `kmemdup_nul` and `devm_kmemdup`.
Release a successful `kvmemdup` copy with `kvfree`. This works with
`heap.linked_imports` when both calls select the same heap.

For a 4 KiB page, set `heap` to
`{"size":4096,"fill":165,"vmalloc_size":8192}`. Calling
`guest_kvmemdup(1, 4097, 0)` from `memory-O2.ko` should return `0x2A`
after checking and releasing a two-page copy.

### Resize ordinary kernel allocations

On i386, x86-64 and arm64, `ksize` reports the private allocator's
capacity. A 96-byte `kmalloc_caches` slot exposes 96 bytes even if its
backing block spans 128 bytes. Outside the declared caches this model
uses the buddy block size, with a minimum of 16 bytes. Null and
`ZERO_SIZE_PTR` have zero capacity.

[`krealloc` and `krealloc_noprof`](https://github.com/torvalds/linux/blob/v6.12/mm/slab_common.c#L1129-L1206)
keep the pointer if the new request fits, update the tracked length for
`kvfree_sensitive` and copy the old capacity on a move. A zero request
frees the object and returns `ZERO_SIZE_PTR`. If the heap is full the
call returns null and the old object stays live. Only ordinary, live
base pointers are accepted. Managed, virtual and driver-owned allocations
require their own lifetime rules.
[`krealloc_node_align_noprof`](https://github.com/torvalds/linux/blob/v6.18/mm/slub.c#L6506-L6636)
also takes a power-of-two alignment up to `max(16, new_size)` and
`NUMA_NO_NODE`. Zone, no-fail and strict-node requests are unsupported.

With `__GFP_ZERO`, an in-place resize clears the tail between the new
length and capacity. Use zeroing flags consistently from the first
allocation. For a non-GKI kernel following the
[older keep-tail behavior](https://github.com/torvalds/linux/blob/v6.1/mm/slab_common.c#L1251-L1306),
set `heap.krealloc_zero_tail` to `false`. Omit the override with `gki`.
This model excludes debug slab tracking and system-wide zero-on-alloc.
To check a failed growth, a move and the final release, call
`guest_resize(0)` in `memory-O2.ko` with `{"size":4096,"fill":165}` as
`heap`. Expect `0x2A` and no live allocation.

### Allocate kernel bitmaps

The [bitmap allocators](https://github.com/torvalds/linux/blob/v6.12/lib/bitmap.c#L681-L709)
`bitmap_alloc` and `bitmap_zalloc` take an unsigned 32-bit bit count
and flags. `bitmap_alloc_node` and `bitmap_zalloc_node` also require
`NUMA_NO_NODE` and reject `__GFP_THISNODE`. The count rounds up to a guest
`unsigned long`. On i386 the addition of 31 wraps for the top 31 counts.
A zero-word request returns `ZERO_SIZE_PTR`. The zeroing variants set
`__GFP_ZERO`. `bitmap_free` shares `kfree` ownership and accepts null and
`ZERO_SIZE_PTR`. All five names are eligible for `heap.linked_imports`.

### Select a node allocation ABI

`__kmalloc_node`, `kvmalloc_node` and `kvmalloc_node_noprof` take
`size, flags, node`. For [variable prototypes](https://github.com/torvalds/linux/blob/v7.0/mm/slub.c#L6338), check the
target kernel's function definition or BTF. The symbol alone cannot
tell you how many arguments the caller supplied.

| Import | Required fields in `heap` |
|---|---|
| `__kmalloc_node_noprof` | `slab_buckets` |
| `__kvmalloc_node_noprof` | `slab_buckets` and `kvmalloc_align_arg` |

Use a boolean for each field. A true value inserts the bucket pointer or
alignment after `size`, in that order. Use `false` for an absent argument.
Only a null bucket, `NUMA_NO_NODE` (−1) and flags without `__GFP_THISNODE`
are supported. An explicit alignment must be a power of two up to
`max(size, 16)`. The private arena supplies the storage. There is no
NUMA placement.

For `kvmalloc_node` and its supported variants, reserve
[virtual pages](#allocate-virtual-kernel-pages) with `heap.vmalloc_size`
to enable fallback. The ordinary heap gets the first attempt. A failed
request larger than one kernel page can use a contiguous virtual range
with the requested alignment. The heap reports one result per request.
`__kmalloc_node` never falls back.

Choose a [GKI branch](android-gki-kernels.md) or set
`heap.kvmalloc_requires_gfp_kernel` for a custom kernel. True requires
[all `GFP_KERNEL` bits](https://github.com/torvalds/linux/blob/v5.15/mm/util.c#L530-L567).
False requires [`__GFP_DIRECT_RECLAIM`](https://github.com/torvalds/linux/blob/v6.12/mm/util.c#L611-L642).
If these rules disagree and no policy was selected, the call stops with
a diagnostic. Both rules allow `GFP_KERNEL` and reject nonblocking
fallback. For example, run `guest_kvmalloc` in `memory-O2.ko` with
`arguments` set to `[4096, 0]`, `kernel_page_size` 4096 and
`heap` set to `{"size":4096,"fill":165,"vmalloc_size":20480}`.
The 4097-byte request uses `__GFP_ZERO | __GFP_DIRECT_RECLAIM`.
On `android13-5.15` the fixture verifies zero fill, frees the allocation
and returns 42. On `android14-5.15` it observes NULL and returns 17.

With `memory-O2.ko` on i386, x86-64 or arm64, mode 6 supplies all five
arguments, then calls [`kvfree_sensitive`](https://github.com/torvalds/linux/blob/v7.0/mm/slub.c#L6405)
with a seven-byte prefix. The prefix must fit within the original request.
`kvfree` releases a block without clearing it. Expect `0x2A`, one free
and no live allocations.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_heap_nodes",
    "arguments": [6],
    "heap": {"size": 4096, "fill": 165, "slab_buckets": true, "kvmalloc_align_arg": true}
  },
  "run": {"limits": {"instructions": 10000}}
}
```

### Select heap imports for a linked module

A linked kernel normally supplies the allocator. To exercise a module
before the kernel has initialized its slab caches, use `heap.linked_imports`
with `kernel_id`. Each key identifies the primary module or a selected
dependency in the execution catalogue. Each value lists the exact direct
calls to run on the private guest heap. The linker checks the kernel
export and its kind, checks available CRCs and rejects unused names and
stored function pointers. Other modules and kernel-internal calls keep
their original bindings. Keep allocation and release on the same heap.

Save this example as `heap.json`. Register `X64-linked-heap.elf` as
`provider`, `X64-linked-heap-client.ko` as `demo` and
`X64-linked-heap-valid.ko` as `heap_helper`. Replace all three `X64`
prefixes with `I386` or `AArch64` for those architectures.

```json
{
  "environment": {
    "kind": "linux-kernel",
    "cpu": {"backend": "unicorn"},
    "module_id": "demo",
    "symbol": "init_module",
    "resolve_dependencies": true,
    "heap": {
      "size": 4096,
      "fill": 165,
      "linked_imports": {"heap_helper": ["__kmalloc", "kmalloc_trace", "kfree"]},
      "kmalloc_caches": [{"offset": 8, "size": 64}]
    }
  }
}
```

```sh
python3 scripts/prepare_linux_kernel.py --kernel "$fixtures/X64-linked-heap.elf" \
  --kernel-id provider --options heap.json \
  "$fixtures/X64-linked-heap-client.ko" > execution.json
```

The dependency reads the fill byte 165 and a zeroed byte. The primary
module still reads 5 and 3 from the provider. Expect `init_status` 42248
(`0xA508`), two allocations, two frees and no live blocks. Inspect
`declared_imports` on the selected module or its entry in `dependencies`
for `heap_function` and `heap_caches`.

- Supported direct imports are `__kmalloc`, `__kmalloc_noprof`,
  `kmemdup`, `kmemdup_noprof`, `kmemdup_nul`, `kvmemdup`, `kfree`, `kfree_sensitive` and
  the [virtual heap helpers](#allocate-virtual-kernel-pages).
  [Resizing](#resize-ordinary-kernel-allocations) and
  [bitmap allocation](#allocate-kernel-bitmaps) are also available. The
  [node allocation helpers](#select-a-node-allocation-abi) can also be
  selected with their exact argument layout.
- Selecting `kmem_cache_alloc_trace`, `kmalloc_trace` or
  `__kmalloc_cache_noprof` also selects that module's `kmalloc_caches`
  reference. Supply the exact slots as described below. All selected
  cache users share this table. Kernel data and code stay unchanged.

### Fixed-size allocation imports

The Linux [constant-size allocation path](https://github.com/torvalds/linux/blob/v6.12/include/linux/slab.h)
can load a pointer from `kmalloc_caches` before calling an allocator.
A module without `kernel_id` can supply those pointers using a sparse
array in `heap`. Offsets count **bytes** from the start of the array.
This LP64 example declares slot 11, at byte offset 88, for a 2 KiB object.

```json
{"heap":{"size":4096,"fill":165,"kmalloc_caches":[{"offset":88,"size":2048}]}}
```

Select the slots and object sizes for the exact build. Use distinct offsets
from 0 to 4088 in steps of eight on x86-64 and arm64. On i386 use steps of
four from 0 to 4092. For example, slot 11 starts at byte offset 44 there.
Each size is positive and bounded by
the 64 MiB arena limit. The table occupies one read-only guest page and
is shared by the module and its dependencies. Omitted slots read as null.
The pointers identify opaque caches. Reading their internal fields has
no backing mapping. A cache allocator checks the pointer and, for the
three-argument calls, a nonzero request no larger than the declared object.
It reserves the full object in the same heap as `__kmalloc`. Arena exhaustion
returns null. Invalid handles or sizes stop the call. The heap report includes
`kmalloc_caches_base` and `kmalloc_cache_count`.

The report records image identities, base and extent, import and relocation
counts, helper calls and bytes, the returned word and any initialization or
cleanup outcome. Optional `heap` fields report live and peak block usage.
A `printk` array holds individual calls with the supplied level, continuation
and newline markers and either UTF-8 text or hex bytes. For a guest
[`%pe` error pointer](https://docs.kernel.org/core-api/printk-formats.html#error-pointers),
the argument must represent a signed value from −4095 to −1. The formatter
uses the [Linux 6.12 symbolic names](https://github.com/torvalds/linux/blob/v6.12/lib/errname.c)
for the supported architectures and decimal for unknown errors. For example,
`ERR_PTR(-16)` prints `-EBUSY`.

- Bare `%pV` reads a guest [`va_format`](https://github.com/torvalds/linux/blob/v6.12/lib/vsprintf.c#L1584-L1596)
  through a private copy of the guest argument cursor. The supported
  integer and pointer arguments use i386 cdecl, x86-64 SysV or arm64 AAPCS64
  register saves and stack slots. The caller's cursor stays unchanged.
  Nested calls share a limit of 64 argument words across four levels.
- Bare `%p` requires `driver_policy.pointer_ids` set to `"pending"`.
  This models the [early boot placeholder](https://github.com/torvalds/linux/blob/v6.12/lib/vsprintf.c#L763-L786) as
  `(ptrval)` on i386 or `(____ptrval____)` on LP64, with null and error
  pointers printed as full-width hexadecimal. No host pointer is used.
  Other pointer extensions outside the supported grammar stop execution.

There is no host console, ring-buffer loss or implicit log level.
The limits are 128 log records of 512 bytes, 4,096 formatted bytes per call,
4,096 live allocations and a 64 MiB cumulative helper byte budget.

## Verification

```sh
python3 scripts/build.py build --target NeverDNativeBufferTests NeverDLinuxKernelExecutionTests NeverDExecutionCAPITests
ctest --test-dir build -C Release -L '^(NeverDNativeBufferTests|NeverDLinuxKernelExecutionTests|NeverDExecutionCAPITests)$' --output-on-failure
```

The fixtures compile original freestanding C and assembly for both architectures.
The loader tests also cover malformed wrappers, cancellation and ambiguous
export evidence. Local distribution files are optional and stay outside the
source tree.

For a kernel exporting `int_sqrt`, the following check copies each input
to an empty directory, compares the header and export table and writes one
JSON line per file. With `--decompile` it checks that selecting `int_sqrt`
by export name and address produces the same control-flow graph, reports
the block count in `cfg_blocks` and checks normal, LLVM and Fast output.
Each must define `int_sqrt` with one parameter and return a value. The
`decompile_bytes`, `llvm_bytes` and `fast-decompile_bytes` fields give the
output sizes. These source checks do not establish arithmetic equivalence.
With `--backend` it checks that the guest returns 42 for `int_sqrt(1764)`.
Use `--backend unicorn` on i386. Omit `--backend` for static checks.
The command exits unsuccessfully if any input fails.

For arm64 execution the verifier reports `shadow_call_stack`. It supplies
private X18 stacks and checks their balance when the embedded configuration
has `CONFIG_SHADOW_CALL_STACK=y`. Other builds may use X18 as a scratch
register. If the build uses shadow stacks but the setting is missing, add
`--shadow-call-stack` with `--backend`. An explicit disabled setting or a
different architecture rejects this flag.

```sh
python3 scripts/verify_linux_kernel.py --neverd build/bin/neverd --decompile --backend unicorn Image boot.img vmlinuz
```

With `--backend`, add `--edge-cases` to compare 19 more calls to the guest's
`int_sqrt` with Python's `math.isqrt`. The cases cover zero, neighbors of
perfect squares, the sign bit and the largest unsigned word for the
guest (32 bits on i386, 64 bits on x86-64 and arm64). The JSON field
`sqrt_cases` counts these extra calls.

Use `--memory-ops` with `--backend` to exercise the image's `memset`,
`memcpy`, `memmove` and `memcmp`. All four symbols must resolve. The check
covers zero lengths, unaligned ranges, large zero fills, overlap in both
directions and unequal unsigned bytes. It compares the entire guest buffer
including the untouched ends, checks returned pointers and tests only the
sign of the comparison result. `memory_ops` gives the call count by symbol.

Use `--snprintf` with `--backend` on an i386, x86-64 or arm64 image
that exposes both [formatters](https://github.com/torvalds/linux/blob/v6.12/lib/vsprintf.c#L2772-L2823).
The `formatted_output` result counts 28 calls to each function. For
`snprintf` the expected length is the full output length. For `scnprintf`
it is the number of bytes actually stored, excluding the terminator.
The checks include zero capacity, truncation, dynamic width and precision,
promoted integers and 64-bit pairs. They compare the entire destination
and both input buffers after each call. On i386 the verifier selects
`linux_kernel_i386_cdecl`.

```sh
python3 scripts/verify_linux_kernel.py --neverd build/bin/neverd \
  --backend unicorn --snprintf /images/kernel
```

Use `--dma-masks` with `--backend` to call `dma_set_mask` and
`dma_set_coherent_mask` on a zero-initialized guest device with direct DMA.
The check makes 30 calls across ten mask widths from 32 to 64 bits.
It checks both mask destinations and their neighbors, the optional
synchronization flag, and `-EIO` for a null streaming pointer.
The selected kernel must accept these address ranges for direct DMA.

```sh
python3 scripts/verify_linux_kernel.py --neverd build/bin/neverd \
  --backend unicorn --dma-masks /images/kernel
```

By default the script reads `device` and `scatterlist` from BTF. Without
them, pass `--dma-layout` a JSON object with the matching [mask layout](#negotiate-driver-dma-masks).
For example, `'{"dma_mask":348,"coherent_dma_mask":352,"address_bits":64}'`
matches the tested Debian 6.1 i386 PAE build. Check the offsets for
your own kernel. The result records the entry addresses, address width,
source of layout information, optional sync bit and number of calls.

Use `--device-refs` with `--backend` to check `get_device` and `put_device`
in the kernel image. The script checks both helpers with null arguments,
then tests 16 positive reference counts. Each pair must return the original
device pointer on acquisition and restore the complete device buffer on
release. No call drops the last reference.

```sh
python3 scripts/verify_linux_kernel.py --neverd build/bin/neverd \
  --backend unicorn --device-refs /images/kernel
```

The script uses BTF to locate the nested reference count and the
[initialization flag](https://github.com/torvalds/linux/blob/v6.12/lib/kobject.c#L596-L698).
If BTF is unavailable, supply `--device-ref-offsets REFCOUNT INITIALIZED_BIT`.
Both offsets start at `struct device`. The first counts bytes and the second
counts bits. For example, the tested Debian 6.1 i386 PAE image uses
`--device-ref-offsets 28 256`. The result records both offsets, the source
of the layout, the entry addresses and the number of calls.

Use `--device-names` with `--backend` on an i386, x86-64 or arm64
kernel that provides `dev_driver_string`. For each of the driver, bus and
class, the object can be absent, have a null name or supply a name.
The script checks all 27 combinations for the exact guest pointer or
an empty string when all owners are absent. It also compares the guest
buffer after every call.

```sh
python3 scripts/verify_linux_kernel.py --neverd /path/to/neverd \
  --backend unicorn --device-names /images/kernel
```

`device_names` reports the call count, layout source and offsets in
`struct device`. By default the script verifies the four structures
using the image's BTF. On a build without BTF, add
`--device-offsets DRIVER BUS CLASS` with three distinct, pointer-aligned
byte offsets from that build. The fields and sample owners must fit in
64 KiB.

Use `--bitmap-logic` with `--backend` to check the six bitmap edits and
four comparisons described above. The verifier requires all ten symbols.
It exercises empty bitmaps, partial and complete guest words, and a
32,769-bit case. It compares every byte of the inputs, destination and
guards after each call, including exact in-place updates. For predicates
it checks the low byte shared by the older `int` and newer `bool` ABIs.
`bitmap_logic.calls` gives the call count (120) and `bitmap_logic.word_bits`
gives the guest word width (32 or 64).

Use `--byte-search` with `--backend` to check `memchr`, `memchr_inv` and
`memscan` in the image. The script also calls `bcmp` when it can resolve
that symbol. It checks the first matching or differing byte, zero-length
ranges and no-match pointers, including unaligned buffers and bytes past
an embedded NUL. Each call must leave the entire input unchanged.

`byte_search.entries` and `byte_search.calls` give the addresses and call
counts. `byte_search.memscan_low_byte` reports whether `memscan` converts its
second argument to a byte before comparing. The verifier measures this
with a positive value above 255 and checks the result again with negative
32-bit values. This distinguishes the two [GKI conventions](#parse-driver-strings)
even with no version label.

Use `--seq-file` with `--backend` to call the image's
[`seq_file` writers](https://github.com/torvalds/linux/blob/v6.1/fs/seq_file.c).
The image must provide `seq_putc`, `seq_write` and at least one of `seq_puts`
or [`__seq_puts`](https://github.com/torvalds/linux/blob/v6.12/include/linux/seq_file.h#L110-L121).
The verifier checks each available spelling. It compares the entire
structure prefix, destination, source and guard bytes across empty, full,
exact-fit and short buffers. A character can occupy the final byte.
A binary write needs one extra byte of room, or it returns −1 and sets
the overflow marker without copying data. The `seq_file` result lists
the number of calls per writer. The same cases cover
[module imports](#write-a-seq_file-record) on i386, x86-64 and arm64.

```sh
python3 scripts/verify_linux_kernel.py --neverd build/bin/neverd \
  --backend unicorn --seq-file /images/kernel
```

Use `--decimal` with `--backend` to call `num_to_str` by name on i386,
x86-64 or arm64. The verifier passes 24 unsigned 64-bit inputs, including
values around multiples of eight decimal digits and the 32-bit boundary.
For each input it checks six combinations of buffer size and field width.
The comparison covers the return length, leading spaces, digits, untouched
bytes on both sides and the absence of a trailing NUL. A short buffer must
remain unchanged and return zero. `decimal.num_to_str` counts all 144 calls.
An unresolved symbol fails the check.

```sh
python3 scripts/verify_linux_kernel.py --neverd build/bin/neverd \
  --backend unicorn --decimal /images/kernel
```

Use `--tty-baud` with `--backend` to call the image's
[`tty_termios_encode_baud_rate`](https://github.com/torvalds/linux/blob/v6.12/drivers/tty/tty_baudrate.c).
The image must provide this symbol. The `tty_baud` result counts 31 standard
rates from B0 through B4000000 and 15 edge cases. The checks cover separate
input and output rates, zero output speed, rounding, exact speeds with BOTHER
and unsigned 32-bit values. Each call compares the control flags and both
numeric speeds in the [44-byte `ktermios`](https://github.com/torvalds/linux/blob/v6.12/include/uapi/asm-generic/termbits.h),
and checks that all other bytes and both guards stay intact.

```sh
python3 scripts/verify_linux_kernel.py --neverd build/bin/neverd \
  --backend unicorn --tty-baud /images/kernel
```

Use `--calendar` with `--backend` to call the kernel's
[`mktime64`](https://github.com/torvalds/linux/blob/v6.12/kernel/time/time.c)
and [`time64_to_tm`](https://github.com/torvalds/linux/blob/v6.12/kernel/time/timeconv.c).
Both symbols must resolve. The 16 timestamps include dates before 1970,
leap years, and the signed and unsigned 32-bit boundaries in 2038 and
2106. Each timestamp runs with three offsets. The script compares the
[fields](https://github.com/torvalds/linux/blob/v6.12/include/linux/time.h)
and the bytes on both sides of the guest record. An i386 `struct tm` has
a 32-bit year. On x86-64 and arm64 the year is 64 bits.

The `calendar` object lists the call count for each tested symbol. The
script also checks any available [RTC helpers](https://github.com/torvalds/linux/blob/v6.12/drivers/rtc/lib.c)
on dates from 1970 onwards. It checks the one-based day of year in
`rtc_time` and seven invalid records when `rtc_valid_tm` is present.
These checks use fixed inputs and independent calendar arithmetic.

```sh
python3 scripts/verify_linux_kernel.py --neverd build/bin/neverd \
  --backend unicorn --calendar /images/kernel
```

Add `--bit-counts` with `--backend` to check the guest's `__sw_hweight32`
and each available 8-, 16- and 64-bit variant. Each width covers zero,
every individual bit and several dense inputs. On i386 the low and high
halves of a 64-bit input occupy `eax` and `edx`. The `bit_counts` object
reports the number of cases for each resolved function. With `--decompile`
the script also checks that ordinary, LLVM and Fast output define
`__sw_hweight32` with a single parameter and a return value.

Add `--parameters` with `--backend` to check the kernel's own
`kstrtoull`, `kstrtoint` and `kstrtobool` functions. This requires all
three to be available by name. Each call checks the status and all 16
bytes of an output buffer, including untouched bytes. The
`parameters.boolean_inputs` result reports acceptance of `true`, `false`,
`enable` and `disable` independently. The arm64 probe supplies a zeroed
16 KiB current-task block.

With `--mount-options --backend unicorn` the script builds a private guest
table and calls the image's own `match_token` and `match_int`. Both symbols
must be available. The checks cover three substring captures, a partial
match, the default token and a digit just past the end of the input range.
`mount_options.match_int` records signed return codes. Compare `bytes_23`
and `bytes_24` to see whether the extra digit triggers `-ERANGE` (`-34`).
Five `-ENOMEM` (`-12`) results indicate that the isolated calls could not
allocate. In this case the script checks that the output stayed untouched.
The result says nothing about available memory on a booted device.

With `--ticks --backend unicorn` the same script calls
`clock_t_to_jiffies(100)` to measure ticks per second. When that name is
unavailable, it adds the rounded tick counts for 499999 and 500001
microseconds and subtracts one. `ticks.source` names the measurement
function. The script checks the result
against `CONFIG_HZ` if present, then calls `__msecs_to_jiffies` and
`__usecs_to_jiffies` on boundary inputs. Rates above 1000 Hz also use
`jiffies_to_msecs` for the saturation threshold. Required functions must
be available by name. The result includes `ticks.tick_hz` even on kernels
without an embedded configuration. For a standalone module built for
that kernel, use the measured value as `environment.tick_hz`.
When [`jiffies64_to_nsecs`](https://github.com/torvalds/linux/blob/v6.12/kernel/time/time.c)
is available, `ticks.nsec_cases` counts seven conversions including inputs
above 32 bits. The last case checks unsigned wraparound for whole nanoseconds
per tick. For fractional rates it keeps the product in range before division.

Use `--interruptible-sleep` with `--backend` to include `--ticks` and
measure the image's `msleep_interruptible`. The check compares 21 requests
from zero to `INT_MAX` against the guest's conversions. It determines whether
the kernel adds a tick from the zero request, then checks the same rule on
all other inputs. A missing `jiffies_to_msecs` is allowed only when each
tick is a whole number of milliseconds. Use the reported
`interruptible_sleep.msleep_extra_tick` for a standalone module without
a `gki` selection.

```sh
python3 scripts/verify_linux_kernel.py --neverd build/bin/neverd \
  --backend unicorn --interruptible-sleep /images/kernel
```

The verifier temporarily sets one pending bit in the guest's
`thread_info.flags` to return immediately. It restores the original byte
before resuming `int_sqrt`. This requires `thread_info` at the start of
the task. On arm64 the verifier supplies a task through `SP_EL0`. On x86
it requires `current_task` or the first word of `pcpu_hot` to point to
`init_task` in the image. The result records the source in `task_source`.
This checks rounding for an immediate interruption. It does not advance
a scheduler or send a host signal.

Use `--backend unicorn --rcu-read` to check a kernel built with
preemptible RCU. The verifier calls the image's `__rcu_read_lock` and
`__rcu_read_unlock` at depths 1, 2, 3 and 6, using the same current task
lookup as the sleep check. It starts with an idle reader and checks the
nesting count and zero `rcu_read_unlock_special` after every call. The
`rcu_read` result includes both entry addresses, the 24 calls, task source,
layout source and byte offsets. This exercises the fast path on one task.

The default layout comes from `task_struct` BTF in the selected kernel.
For an image without BTF, pass `--rcu-read --rcu-offsets NESTING SPECIAL`
with the byte offsets of `rcu_read_lock_nesting` and
`rcu_read_unlock_special` from the matching build. Explicit offsets bypass
the BTF query. The supplied pair applies to every image on that command line.

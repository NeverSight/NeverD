**Languages**: [English](process-emulation.md) | [简体中文](zh-CN/process-emulation.md) | [繁體中文](zh-TW/process-emulation.md) | [日本語](ja/process-emulation.md) | [한국어](ko/process-emulation.md) | [Français](fr/process-emulation.md) | [Deutsch](de/process-emulation.md) | [Español](es/process-emulation.md) | [Italiano](it/process-emulation.md) | [Русский](ru/process-emulation.md) | [العربية](ar/process-emulation.md)

# Guest process emulation

`neverd emulate` executes an image under an explicit guest OS profile. CPU
transport, image parsing, process entry and OS services have separate owners.
Build with `NEVERD_ENABLE_CPU_EMULATION=ON`; driver emulation also includes it.

The first profile, `linux-elf64-v1`, runs bounded little-endian x64 and AArch64
ELF `ET_EXEC` and self-relocating static `ET_DYN` programs at CPL3 or EL0.
It loads real ELF segments, constructs
the initial stack, resumes instruction quanta and handles explicit Linux
system-call requests. It is a freestanding process model, not a full Linux
distribution or a promise to run arbitrary libc binaries. Dynamic linking,
unsupported signal delivery, Linux process threads, general file systems and unsupported services fail
explicitly. The [Android native profiles](android-native-emulation.md),
`android-aarch64-api28-v1` and `android-x86_64-api28-v1`, support bounded
API 28 shared-library function calls and Bionic models. The Windows PE64 process profile is described
below. The [Darwin profiles](darwin-emulation.md) add bounded macOS, iOS device
and iOS Simulator Mach-O processes. For a linked kernel or a `.ko` workload,
use the separate [Linux supervisor environment](linux-kernel.md).

<!-- i18n-section: cli-sdk -->

## CLI and SDK

```bash
neverd emulate guest.elf --profile=linux-elf64-v1 \
  --options='{"backend":"auto","arguments":["guest","argument"],"environment":["MODE=test"],"instruction_limit":100000}'
neverd emulate guest.elf --profile=linux-elf64-v1 --options-file request.json -o report.json
```

Use `--options-file` instead of `--options` to read one JSON request from a file. With `-o` the report goes to that file instead of stdout, including on guest failure or an incomplete stop. A request or write error returns 1.

With `auto`, matching Linux hosts prefer KVM, matching Windows hosts WHP and
matching macOS hosts HVF. Other host/guest ISA combinations use Unicorn. A host
that cannot provide its hypervisor (no device access, an older API, a missing
capability or a build without it) runs the same request on Unicorn, and
`backend_selection_reason` names the hypervisor and why it was unavailable. A
backend named explicitly is never replaced: if it is unavailable, that is the
error. An ELF guest still uses the Linux process model
when executed on Windows. See [CPU execution](cpu-execution.md) for the checked
instruction inventory, native availability and cancellation limitations.
Instruction support follows the selected checked CPU contract; vector register
storage does not imply unrestricted SIMD execution.
The Linux profile runs the checked user contract of the image's instruction
set; an `execution_contract` naming another contract is rejected before any
guest code runs. Guest `CPUID`, `RDTSC` and `RDSSP` read the
[checked user processor](cpu-execution.md), so a C library selects its
baseline SSE2 paths on every backend.

The CLI emits one JSON report. Its exit code is 0 for a guest return or a guest
exit status of zero, 2 for another guest exit status, 3 for incomplete execution (including
faults and limits), and 1 for invalid setup/API failure. The actual guest status
is in `exit_status`; it is not substituted for the CLI exit code.

The additive C entry point is
[`neverd_emulate_process_json`](../include/neverd/sdk/NeverDCAPIProcess.h).
Pass a session, nonempty input path, explicit profile and optional options JSON.
Free its result with `neverd_free_string`. A null result is a setup failure;
read `neverd_last_error`. A guest fault or resource stop returns a report. The
session's loaded analysis image is neither required nor changed.

[`neverd_elf_dependencies_json`](../include/neverd/sdk/NeverDCAPIProcess.h)
reports what Linux dynamic linking of an ELF file asks for, without loading or
running it: its architecture, its `PT_INTERP` path or null, and its `DT_NEEDED`
names in file order. A caller resolves those names on its own terms and supplies
the files through `linux_files`; the engine reads no other file. Names that are
not valid UTF-8 fail, since the interpreter opens them byte for byte. Python
exposes it as `Session.elf_dependencies`.

Python exposes the same native validation:

```python
report = session.emulate_process(
    "guest.elf", "linux-elf64-v1",
    '{"backend":"unicorn","arguments":["guest"],"environment":[]}',
)
output = bytes.fromhex(report["stdout_hex"])
```

<!-- i18n-section: options-results -->

## Options and results

Options are a JSON object with at most 64 KiB of metadata. This excludes two
hexadecimal characters per validated payload byte in `android.dex_images`,
Android event and text log writes, `linux_files.files[].bytes_hex`,
`linux_files.stdin_hex`, extended attribute values and [offline TCP/UDP data](linux-network-contracts.md).
For queries and lists the UTF-8 bytes of extended attribute names are also excluded.
The entire request must fit in 34880 KiB. The decoded limits of 1 MiB for
DEX and 1 MiB for TCP and UDP combined do not increase this ceiling. Paths,
directories, links, devices and write reservations still count toward the
16 MiB Linux file budget, so regular-file content cannot use all of it.
Paths, peers, other binary fields, whitespace and JSON escape
overhead remain metadata. These transport allowances do not enlarge any
decoded field budget or grant access to host files.
Unknown fields, null field values,
invalid types, embedded NULs in strings and nonpositive limits are rejected.

| Option | Default | Contract |
|--------|---------|----------|
| `backend` | `auto` | `auto`, `unicorn`, `kvm`, `whp` or `hvf` |
| `arguments` | Input filename | Complete argv, including argv[0]; empty selects the default |
| `environment` | `[]` | Explicit guest strings; never inherits the host environment |
| `instruction_limit` | 100000 | Shared admitted instruction attempts |
| `event_limit` | 10000 | System-call events; charged before OS service handling |
| `timeout_microseconds` | 5000000 | One monotonic deadline starting after process setup |
| `memory_limit` | 67108864 | Physical/mapped memory budget |
| `stack_size` | 1048576 | Page-aligned stack within the memory budget |
| `output_limit` | 1048576 | Combined captured stdout/stderr bytes |
| `instruction_quantum` | 1024 | Admission interval before yielding to the runtime |
| `linux_network` | Absent | Explicit offline TCP attempts and byte streams; requires `linux_files`; see [contracts](linux-network-contracts.md) |
| `linux_time` | Absent | Explicit clock observations and optional idle advancement for Linux ELF64 and Android native workloads |
| `linux_files` | Absent | Explicit guest file catalogue, bounded write grants and optional live FD links |
| `linux_signals` | Absent | Explicit dispositions, initial thread mask and disabled alternate-stack state; bounded AArch64 handlers |
| `linux_priority` | Absent | Explicit per-task nice values and caller authority for raw Linux priority services |
| `linux_kernel` | Absent | Guest page size, CPU and system observations, released GKI branch, fixed task catalogue, uname identity or observed absent kernel interfaces |

`schema_version` is 1. Results include profile, architecture, selected backend
and its selection reason, `stop_reason`, nullable `exit_status`, diagnostic,
entry/current PC, instruction/event counters, service records and the last
typed CPU exit. Addresses, syscall numbers, argument registers and raw return
bits are hexadecimal strings **without** a `0x` prefix; they never lose bits
through a JSON floating-point consumer. `stdout_hex` and `stderr_hex` are
lowercase byte encodings, preserving NUL and invalid UTF-8. A null syscall
result denotes no modeled return, including process exit or an unsupported
request; it is distinct from a successful zero return.

<!-- i18n-section: linux-semantics -->

## Linux profile semantics

`readv` (x86-64 number 19, arm64 number 65) scatters bytes into a validated
LP64 vector. It uses the same file positions, proc records, input streams,
pipe queues, event counters, timer descriptors and offline socket connections
as `read`. A zero total returns without consuming a record. A short regular
file read advances a shared offset by the delivered prefix. A packet pipe
discards the tail only after a complete transfer of the requested prefix.
Overwriting the vector table during the call cannot redirect later segments.

On a declared regular file, `pread64` and `pwrite64` transfer a single
buffer. `preadv` and `pwritev` use the same vector importer as `readv` and
`writev`. The explicit byte offset leaves the shared cursor unchanged,
even after a partial copy. Linux `O_APPEND` still directs a positioned
write to EOF. Writes require a `write_limit`. A negative offset returns
`EINVAL` before descriptor lookup. Pipes return `ESPIPE`.

For [`preadv2` and `pwritev2`](https://github.com/torvalds/linux/blob/v6.12/fs/read_write.c#L1060-L1156),
offset `-1` selects the shared cursor. On both LP64 targets the fourth
syscall argument holds the full offset. The fifth is ignored and the sixth
supplies the low 32 flag bits. Zero flags keep ordinary vector semantics.

On regular files, [`RWF_APPEND` and `RWF_NOAPPEND`](https://github.com/torvalds/linux/blob/v6.12/include/linux/fs.h)
override `O_APPEND` for one write. `RWF_APPEND` (`0x10`) writes at EOF.
`RWF_NOAPPEND` (`0x20`) uses the requested position even for an append
descriptor. Only offset `-1` updates the cursor shared through `dup`.
Reads accept the same flags without changing the read position they select.
For nonempty transfers `RWF_NOAPPEND` needs a selected GKI profile.
Branches through 6.6 return `EOPNOTSUPP`. Versions 6.12 and 6.18 support
it and reject both append flags together with `EINVAL`.

Regular files also accept the [per-call sync flags](https://github.com/torvalds/linux/blob/v6.12/include/uapi/linux/fs.h#L292-L305)
`RWF_DSYNC` (`0x02`) and `RWF_SYNC` (`0x04`), alone, together or combined
with an allowed append flag. Writes reach the guest file immediately.
These flags leave `F_GETFL` unchanged and do not flush host storage.
Other flag bits stop as `unsupported_service`.

[API 28 Bionic](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r1/libc/SYSCALLS.TXT)
provides `pread`, `pwrite`, `preadv` and `pwritev` with or without the
`64` suffix. Use a direct trap or `syscall` for the v2 variants.

Offline TCP and connected UDP support guest-backed `readv` and `writev`.
One vector consumes one bounded stream transfer or one datagram. Only the
transferred prefix requires mapped pages. A payload fault stops the offline
transport before publication. Partially accessible declared stdin, multiple
blocking legacy timerfd records and model-owned socket writes are outside
this contract. See [GKI vector ordering](android-gki-kernels.md#vectored-reads-and-writes).

`writev` shares those sinks on x64/ARM64 and through Android Bionic. It imports up to 1024 guest `iovec` entries before output, rejects negative lengths with `EINVAL`, validates user ranges, and applies Linux’s page-aligned transfer cap. An invalid descriptor returns `EBADF` before vector access; inaccessible metadata returns `EFAULT` without output. A later payload fault preserves the copied prefix. The output budget covers the whole vector before publication, across both streams. `write` and `writev` use the low 32 descriptor bits; vector count also follows Linux’s 32-bit import. Bionic alone converts raw negative errors to `-1` and `errno`. `LinuxOutputNativeTests` runs ten original cases on host Linux with regular-file redirects; modeled x64/ARM64 cases also check budgets. Explicit GKI selection retains its released version's metadata and transfer-cap order; see [released GKI contracts](android-gki-kernels.md). See the [Linux vector import contract](https://github.com/torvalds/linux/blob/v6.12/lib/iov_iter.c).

The existing ELF loader supplies decoded program headers. OS policy validates
ABI tags, segment alignment, mapped program-header tables and user-address
bounds before execution. A generic mapping plan checks extents, permissions,
overlap and budget before allocation; the model publishes only a fully prepared
private address space. Linux mappings preserve file-page prefix/tail bytes,
zero BSS, honor segment permissions and reserve stack guard gaps. Page-overlap
layouts and contradictory headers are rejected rather than guessed.

Static PIE uses a deterministic load bias of at least `0x40000000`, increased
to honor larger `PT_LOAD` alignment. Every mapped segment, entry PC and
`AT_PHDR`/`AT_ENTRY` uses that same bias; the file's program-header values stay
unmodified. `AT_BASE` remains zero because no interpreter is loaded. This is a
reproducible placement policy, not Linux ASLR. Startup follows the direct-entry
path of the [Linux ELF loader](https://github.com/torvalds/linux/blob/v6.8/fs/binfmt_elf.c).

The mapping source is explicitly the original file, so analysis-time pointer
fixups cannot leak into guest execution. Guest startup must perform its own
relocations and initialization. The loader decodes `PT_DYNAMIC` from bounded
original file records, independently of optional sections; the process model
requires a readable, terminated table of at most 4096 entries when present. A program
with `PT_INTERP` is entered through that interpreter, which must be a
`linux_files` catalogue file at exactly the named path; the model never reads
a host path or provides a dynamic linker of its own. The interpreter must be
an `ET_DYN` image of the program's architecture without its own `PT_INTERP`.
It is mapped at the first mmap address, `0x100000000` aligned for its
segments, and entered with that bias as `AT_BASE`, as Linux's
[`load_elf_binary`](https://github.com/torvalds/linux/blob/v6.12/fs/binfmt_elf.c) enters it; the program's own `AT_PHDR` and
`AT_ENTRY` stay in the auxiliary vector, and its program break follows the
program. The interpreter loads the dependencies through the catalogue. Without
`PT_INTERP`, external dependency, filter and audit tags are rejected, since
nothing would load them.

The initial stack contains aligned argc/argv/envp/auxv, mapped PHDR/PHENT/PHNUM,
entry/page-size values and identity entries. Model PID/TID/UID/GID are 1000.
`AT_RANDOM` contains the first 16 bytes of the input's SHA-256 for reproducible
execution; this is explicitly a deterministic model policy, not cryptographic
entropy. On x64, `AT_HWCAP` is the checked user processor's CPUID leaf 1 EDX,
as Linux reports it; `AT_HWCAP2` and the AArch64 values are zero. There is no
vDSO. Startup conventions follow the
[Linux ELF loader](https://github.com/torvalds/linux/blob/master/fs/binfmt_elf.c).

Implemented calls include `write`, `writev`, `readv`, `pread64`, `pwrite64`,
`preadv`, `pwritev`, `preadv2` and `pwritev2`, `exit`, `exit_group`, `getpid`, `gettid`,
`getuid`, `geteuid`, `getgid`, `getegid`, `getresuid`, `getresgid`, `getgroups`,
`getpgid`, `getsid`, x64 `getpgrp`,
`mmap`, `mremap`, `mprotect`, `munmap`, `madvise`, `brk`, `gettimeofday`, `clock_gettime`, `clock_getres`,
`set_tid_address`, `set_robust_list`, `get_robust_list`, `getrlimit`, `prlimit64`, `getrandom` and
bounded `rt_sigaction`, with
separate [x64](https://github.com/torvalds/linux/blob/master/arch/x86/entry/syscalls/syscall_64.tbl)
and [asm-generic ARM64](https://github.com/torvalds/linux/blob/master/include/uapi/asm-generic/unistd.h)
numbers. Returning x64 SYSCALL applies its RCX/R11 clobbers as well as RAX and
the next PC. ARM64 uses x8 for the number and x0 for the result. Unknown calls
stop as `unsupported_service`; they never execute host syscalls.
Real and effective IDs agree with auxv. [`getresuid` and `getresgid`](https://github.com/torvalds/linux/blob/v6.12/kernel/sys.c)
write the real, effective and saved IDs in order as three 32-bit words.
All three values are 1000. A fault preserves earlier writes. Credential changes
such as `setuid` remain unsupported.

The optional [live proc observations](linux-live-proc.md#groups-and-job-control)
`groups`, `process_group_id` and `session_id` supply `getgroups`,
`getpgid`/`getpgrp` and `getsid`. Each missing observation stops the
corresponding local query. Linux arm64 uses `getpgid(0)` for `getpgrp()`.
Android supports the same named Bionic calls on both architectures.

`set_tid_address` records the word and returns the caller's TID;
`set_robust_list` accepts only the 24-byte LP64 head and otherwise returns
`EINVAL`. When one task of a multithreaded workload exits, its
`clear_child_tid` word is zeroed, ignoring a fault as Linux does; a robust list
that still holds a futex or a pending lock stops the workload, because the
owner-died walk is unmodeled.

`getppid` reads `linux_files.dynamic_proc.parent_pid`. Thread names use
`prctl(PR_SET_NAME)` and `prctl(PR_GET_NAME)`. The
[live proc contract](linux-live-proc.md#parent-and-thread-names) explains
name inheritance and the matching `comm` and `status` files.

[`get_robust_list`](https://github.com/torvalds/linux/blob/v6.12/kernel/futex/syscalls.c#L43-L75)
takes a TID, an output pointer for the head and an output pointer for its
size. TID 0 selects the caller. For a live local task, the query stores
the 64-bit size (24) before the 64-bit pointer (initially null). A fault
on the second store preserves the first. An unknown TID returns `ESRCH`.
An explicitly listed foreign process stops as unsupported. No list is
traversed by this query.

`getrlimit` queries the caller. `prlimit64` looks up the local task by ID
(`ESRCH` if absent). Both check the low 32 bits of the resource number
(`EINVAL` at 16 or above). Each returns two little-endian 64-bit words,
the current and maximum limits, with the same value in both.
`RLIMIT_STACK` uses the fixed `stack_size` mapping. `RLIMIT_NOFILE` uses
`linux_files.descriptor_limit`. A null output pointer for a modeled limit
returns `EFAULT` with `getrlimit`. A `prlimit64` query may omit that output.
Reading other limit values or setting limits stops as unsupported.

`getrandom` validates its flags as Linux does,
clamps the count to the transfer cap and checks the whole range before copying;
a fault after copied bytes returns that prefix. Its bytes come from a
deterministic model stream: block N is the SHA-256 of the input's SHA-256
followed by N as a little-endian 64-bit integer. Like `AT_RANDOM`, this is
explicitly reproducible model entropy, not cryptographic randomness, and no
request blocks. See the Linux
[getrandom](https://github.com/torvalds/linux/blob/v6.12/drivers/char/random.c),
[prlimit64](https://github.com/torvalds/linux/blob/v6.12/kernel/sys.c) and
[robust list](https://github.com/torvalds/linux/blob/v6.12/kernel/futex/core.c)
implementations.

For Linux LP64 and Android native processes, the optional
`linux_kernel.page_size` selects the guest page size in bytes. The default
is 4096. AArch64 also accepts 16384 and 65536. For example,

```json
{"linux_kernel":{"page_size":16384}}
```

The executable and interpreter need compatible `PT_LOAD` offsets and
virtual addresses modulo this size. The initial Linux `AT_PAGESZ`,
memory mappings, protection changes, `mincore`, pipe buffers and device
mapping offsets all use the selected size. Android native queries, thread
guard pages and Binder receive arenas share it. An explicit
`android.auxiliary_vector` remains a closed list. An entry for `AT_PAGESZ`
must agree with an explicit `page_size`. KGSL requires 4096.
[prepare_linux_process.py](../scripts/prepare_linux_process.py) can read
the layout from a matching arm64 [kernel image](linux-kernel.md).

[`sched_yield`](https://github.com/torvalds/linux/blob/v6.12/kernel/sched/syscalls.c)
returns zero. The sole Linux task resumes immediately. On Android API 28
the raw service, `syscall` and Bionic's `sched_yield` commit the return
value before the next runnable guest thread takes its turn. The caller
continues if no peer is ready. Yielding does not advance an idle clock
or reset the process instruction budget.

`sched_get_priority_min` and `sched_get_priority_max` query a policy
independently of the caller's nice value and CPU mask. The range is 1–99
for `SCHED_FIFO` and `SCHED_RR`. Both bounds are zero for normal, batch,
idle and deadline policies. Check the [GKI contract](android-gki-kernels.md)
for policy 7 (`SCHED_EXT`). Without a selected branch this query stops
because support differs across kernels. Unknown policies return `EINVAL`.

Two independent `linux_kernel` objects describe a sampled machine.
The example supplies all required fields for a task that starts on
CPU 3 and can run on CPUs 2 and 3. The optional `allowed_cpus` list
also permits a later move to CPU 5.

```json
{"linux_kernel":{
  "cpu":{"current":3,"node":0,"nr_cpu_ids":8,"mask_bytes":8,
         "configured":8,"online":6,"affinity":[2,3],
         "allowed_cpus":[{"cpu":2,"node":0},{"cpu":3,"node":0},
                         {"cpu":5,"node":1}]},
  "sysinfo":{"uptime":2700,"loads":[32768,65536,98304],
             "totalram":8589934592,"freeram":1073741824,
             "sharedram":4194304,"bufferram":67108864,
             "totalswap":2147483648,"freeswap":1073741824,
             "procs":143,"totalhigh":0,"freehigh":0,"mem_unit":1}
}}
```

- `cpu` supplies the initial CPU ID and NUMA node for `getcpu` and the
  initial `sched_getaffinity` mask. Each guest thread inherits its
  creator's current placement and mask at creation.
  Either `getcpu` pointer may be null. With both null it needs no sample.
  `nr_cpu_ids` is the exclusive bound on IDs (at most 8192). The kernel's
  `mask_bytes` is an observed multiple of eight, large enough to cover
  those IDs and at most 1024. `affinity` contains unique IDs including
  `current`. The number of entries cannot exceed `online`, which cannot
  exceed `configured` or the ID bound. Configured CPUs also fit that bound.
  The [raw call](https://github.com/torvalds/linux/blob/v6.12/kernel/sched/syscalls.c)
  returns the number of bytes written and leaves a longer buffer's tail
  intact. An invalid length returns `-EINVAL`. An absent task in a closed
  catalogue returns `-ESRCH`. A foreign task's mask remains unsupported.
- To enable `sched_setaffinity`, supply `allowed_cpus`. Each entry maps a
  unique active CPU in the task's cpuset to a NUMA node. The list covers
  `affinity`, agrees with the node of `current` and has at most `online`
  entries. Without it, reads still work and a local set request stops as
  `unsupported_service`. All local threads use this same stable cpuset.
  A zero TID selects the caller. A positive local TID selects just that
  thread. The [kernel import](https://github.com/torvalds/linux/blob/v6.12/kernel/sched/syscalls.c#L1216-L1248)
  reads at most `mask_bytes` before task lookup and zero-extends a short
  input. An inaccessible source returns `-EFAULT`. Only CPUs in the
  intersection with `allowed_cpus` survive. An empty intersection returns
  `-EINVAL` and keeps the old mask. Success returns zero. The guest keeps
  the current CPU when possible and otherwise moves deterministically to
  the lowest permitted ID in the new mask. A later call can widen the
  mask again. This model assumes ordinary same-process permissions and
  no concurrent cpuset changes. Admission for an observed `SCHED_DEADLINE`
  task remains unsupported.
- `sysinfo` supplies the returned [Linux LP64 structure](https://github.com/torvalds/linux/blob/v6.12/include/uapi/linux/sysinfo.h).
  It occupies 112 bytes, including zero padding. `uptime` is in whole
  seconds, `loads` holds the three unsigned fixed-point averages scaled
  by 65536 and `procs` is a 16-bit count. Memory fields count units of
  `mem_unit` bytes, a power of two up to the guest page size. Provide
  the values as [reported by the syscall](https://github.com/torvalds/linux/blob/v6.12/kernel/sys.c)
  after any kernel unit conversion.

Virtual time alone does not change these values. A required missing
observation stops the call as `unsupported_service`. No host CPU, clock,
sysfs or memory statistics supply defaults. The [Android native profile](android-native-emulation.md)
also exposes Bionic wrappers and `sysconf` selectors for these observations.

**Restartable sequences.** A process can register a per-thread `rseq`
area with syscall 334 on x86-64 or 293 on arm64. To model an enabled
kernel, supply the observed CPU placement, ABI and registration behavior
together. This example assumes two eligible CPUs and an idle registration
area.

```json
{"linux_kernel":{
  "cpu":{"current":2,"node":0,"nr_cpu_ids":8,"mask_bytes":8,
         "configured":8,"online":6,"affinity":[2,3],
         "allowed_cpus":[{"cpu":2,"node":0},{"cpu":3,"node":0}]},
  "rseq":{"abi":"extended","clear_on_register":true,
          "mm_cids":[{"cpu":2,"mm_cid":1},{"cpu":3,"mm_cid":0}]}
}}
```

| `abi` | Accepted registration | Kernel fields updated | `AT_RSEQ_FEATURE_SIZE` / `AT_RSEQ_ALIGN` |
|---|---|---|---|
| [`cpu_id`](https://github.com/torvalds/linux/blob/v5.10/kernel/rseq.c) | 32 bytes, aligned to 32 | `cpu_id_start`, `cpu_id` | Absent |
| [`extended`](https://github.com/torvalds/linux/blob/v6.12/kernel/rseq.c) | At least 32 bytes, aligned to 32 | Also `node_id`, `mm_cid` | 28 / 32 |
| [`v2`](https://github.com/gregkh/linux/blob/linux-7.0.y/kernel/rseq.c) | Original 32-byte registration or at least 33 bytes aligned to 64 | Same CPU, node and concurrency fields as `extended` | 33 / 64 |

- `clear_on_register` selects the backport that clears a stale `rseq_cs`
  on registration. It is independent of the ABI on older kernels.
  `v2` requires `true` and models the stable layout with
  `CONFIG_RSEQ_SLICE_EXTENSION=n`. It clears flags on registration and
  accepts the default-on flag without enabling time-slice extensions.
- Omit `mm_cids` for `cpu_id`. The other layouts require one observed
  memory-context concurrency ID per allowed CPU, or just `current`
  when `allowed_cpus` is absent. Each value must be below `nr_cpu_ids`.
  IDs remain fixed for this replay. An explicit `CONFIG_SCHED_MM_CID=n`
  in the image requires the CPU ID itself.
- The Linux initial stack publishes the indicated auxiliary vector
  entries. Android `getauxval` supplies them when no complete vector was
  provided. An explicit list controls presence and must agree on values.
- Each thread registers separately. The model checks the address, size
  and signature on unregister, resets the CPU ID to `UINT32_MAX` and
  refreshes a registered area when the thread resumes after migration.
  It stops with `unsupported_service` if a critical section needs
  instruction-pointer recovery or a delivery fault requires a signal.
  Debug validation, asynchronous preemption and slice extension are
  outside this model.

The [image preparation script](linux-kernel.md#prepare-process-options-from-the-image)
records `rseq` as unavailable when `CONFIG_RSEQ=n`. An enabled or
unspecified build setting alone supplies no placement or ABI. Without
observations a call stops with `unsupported_service`. An explicit absence
and an enabled observation cannot be combined.

The optional `linux_kernel` input records explicitly observed absent kernel
interfaces. For example, a fixture with no `pidfd_open` implementation uses:

```json
{"linux_kernel":{"unavailable_syscalls":["pidfd_open"]}}
```

The selected raw call returns -ENOSYS before argument validation, as a missing
kernel entry does, and creates no descriptor or guest-memory effect. Bionic's
`syscall` wrapper retains its normal -1/errno translation. The list accepts
`pidfd_open`, `rseq`, `close_range`, `epoll_pwait2`, `statx`, `faccessat2`
and `fchmodat2`. Unknown names,
duplicates, wrong types and conflicts with a selected GKI branch are
rejected. Omitting a name leaves its normal handling in place. A C library
registers rseq during startup and continues without it after ENOSYS, as on a
kernel built without `CONFIG_RSEQ`. This
input does not infer a kernel version, host availability or a working pidfd
implementation. See the [kernel missing-call implementation](https://github.com/torvalds/linux/blob/master/kernel/sys_ni.c).

The [image preparation script](linux-kernel.md#prepare-process-options-from-the-image)
checks an ELF against a local kernel, combines the initial UTS fields and
available tick rate with an options file, and optionally selects a GKI
label or adds five static UTS file observations. The optional `--proc-version`
and `--proc-config` flags supply the initial `/proc/version` and the original
gzip bytes for `/proc/config.gz` with matching kernel evidence. Use
`--options=- < options.json` with `emulate` to pass a large catalogue through
standard input. The CLI rejects empty input, embedded NULs and oversized JSON.

An optional `linux_kernel.uname` object declares the identity `uname` reports.
Use the [initial identity from a matching image](linux-kernel.md#kernel-identity)
or supply the four fields directly. The object contains
exactly `nodename`, `release`, `version` and `domainname`, each at most 64 bytes
without NUL, the kernel's `__NEW_UTS_LEN`. The system name is `Linux` and the
machine follows the guest architecture, `x86_64` or `aarch64`. `uname` copies
the whole NUL-padded utsname; an unwritable buffer returns `EFAULT` and a partly
writable one stops. Without the declaration the call stops, since no host
identity is ever read. A C library compares the release with the oldest kernel
it supports. See
[newuname](https://github.com/torvalds/linux/blob/v6.12/kernel/sys.c).

An explicit `linux_kernel.gki` selects a released Android common kernel branch
from 5.10 through 6.18. Its current implemented subset includes `pidfd_open`,
local `pidfd_getfd` and `pidfd_send_signal`, versioned
vector import, observed process and thread CPU clocks and extended-attribute name/target
errors, with the same descriptor table used by
`linux_files`; Bionic and raw traps share ownership and error ordering.
Selecting GKI together with an absent `pidfd_open` observation is rejected.
An optional `linux_kernel.tasks` array supplies a closed, fixed catalogue of
additional live tasks as `{ "id": 2000, "group_leader": true }` entries.
An omitted array leaves foreign target lookup unsupported; an empty array
observes no foreign tasks. A PID outside both the declared catalogue and the
local task owner returns ESRCH.
Entries and priority observations must be consistent. With cooperative Android
threads the fixed catalogue describes foreign tasks; it must not occupy any
identity reserved for child creation. Live local children come from the shared
thread owner. On the 6.12 and 6.18 profiles, `PIDFD_THREAD` opens a local
child. Its descriptor becomes readable with hangup when the child exits,
even before the user-mode thread handle is joined. A fresh open sees
`ESRCH`. Static foreign observations establish no exit time.
Android API levels do not select a kernel. See the
[released GKI contracts](android-gki-kernels.md) for all eight source pins,
descriptor behavior, tests and the remaining kernel coverage.
`poll`/`ppoll` and the supported level-triggered epoll subset use the shared
`linux_files` descriptor owner without requiring GKI selection. They preserve
ordered `revents` output, duplicate identities and explicitly scheduled TCP/UDP
readiness; finite waits use virtual idle time. Observed live pidfds remain
unready, with no invented exit notification, and a closed descriptor reports
`POLLNVAL`. See [poll/epoll](linux-network-contracts.md#poll-and-epoll-waits)
for timeout, signal-mask, one-shot and unsupported-mode boundaries.

Linux ELF64 and Android API 28 share two optional sets of task
observations. The example supplies process and child counters plus the
initial thread's scheduling parameters. NeverD reads these values from
the scenario. They stay fixed across guest calls.

```json
{"linux_priority":{"tasks":[{"id":1000,"nice":2}]},
 "linux_kernel":{
   "resource_usage":{
     "elapsed_ticks":9001,
     "self":{"user_ns":22999000,"system_ns":4000000,"maxrss_kib":8192,
             "minflt":42,"majflt":0,"inblock":2,"oublock":0,"nvcsw":6,"nivcsw":1},
     "children":{"user_ns":0,"system_ns":0,"maxrss_kib":0,
                 "minflt":0,"majflt":0,"inblock":0,"oublock":0,"nvcsw":0,"nivcsw":0}},
   "scheduling":[{"id":1000,"policy":0,"priority":0,"reset_on_fork":false,
     "rr_interval_ns":0,
     "attributes":{"runtime_ns":4000000,"deadline_ns":0,"period_ns":0,
                   "util_min":0,"util_max":1024,"deadline_flags":0}}]}}
```

- [`getrusage`](https://github.com/torvalds/linux/blob/v6.12/kernel/sys.c#L1694-L1788) reads `linux_kernel.resource_usage.self`,
  `children` or a row in `threads` with the calling thread's additional
  `id`. Supply all nine counters per row. CPU times truncate to microseconds
  in the 144-byte result. `maxrss_kib` counts whole guest pages in KiB and
  matches the process value for its threads. Unused fields are zero.
- [`times`](https://github.com/torvalds/linux/blob/v6.12/kernel/sys.c#L970-L992) returns `elapsed_ticks`. A non-null pointer also
  requires `self` and `children`. The 32-byte result counts user and system
  time for each in 100 Hz ticks, independent of `linux_time.tick_hz`.
  The example gives `[2,0,0,0]`.
- [`sched_getscheduler`, `sched_getparam` and `sched_getattr`](https://github.com/torvalds/linux/blob/v6.12/kernel/sched/syscalls.c#L958-L1091)
  look up `linux_kernel.scheduling` by task ID. Zero selects the caller.
  Other IDs must be live local threads or entries in `linux_kernel.tasks`.
  A configured sample alone never creates a thread. FIFO and RR use
  priorities 1–99. Other policies use zero. `reset_on_fork` sets bit
  `0x40000000` in the policy result and bit 0 of the attribute flags.
- `sched_getattr` requires the six fields in `attributes`. Normal,
  batch, idle and supported extended policies read the task's current nice
  value from `linux_priority`, including changes made by `setpriority`.
  Utilization limits satisfy `0 ≤ util_min ≤ util_max ≤ 1024`.
  Only the deadline policy uses `deadline_ns`, `period_ns` and
  `deadline_flags` (mask `0x6`). Pass zero call flags and a size from
  48 bytes through one guest page. The call fills at most 56 bytes,
  records the number written in `size` and preserves any remaining bytes.

Missing observations stop the corresponding service. For a closed task
catalogue, a missing ID returns `ESRCH`. Android also provides the
[Bionic wrappers](https://android.googlesource.com/platform/bionic/+/android-9.0.0_r1/libc/SYSCALLS.TXT) for the first four calls. Use a raw system call
or `syscall` for `sched_getattr`.

[`sched_rr_get_interval`](https://github.com/torvalds/linux/blob/v6.12/kernel/sched/syscalls.c#L1475-L1526) reads `rr_interval_ns` from the selected row of `linux_kernel.scheduling`. A value of zero is valid. Omitting it leaves this query unsupported. The call writes seconds and remaining nanoseconds to an LP64 `timespec`. Android also accepts the named Bionic function.

The optional `linux_priority` input declares nice state for fixture-owned tasks
with the caller's UID. Raw `setpriority` and `getpriority` share this state across
Linux ELF64 and Android native workloads; they never change host priorities.

```json
{"linux_priority":{"tasks":[{"id":1000,"nice":0}],
                   "cap_sys_nice":false,"rlimit_nice":0}}
```

Task IDs are distinct positive signed 32-bit values, initial nice values are
-20 through 19, and `rlimit_nice` is 0 through 40. `cap_sys_nice` and
`rlimit_nice` default to false and zero. A new Android thread copies its
creator's current nice value. Later changes stay local to the affected task.
Querying an exited thread returns `ESRCH`. Unknown nice values and
PRIO_PGRP/PRIO_USER selection stop with an unsupported service. PRIO_PROCESS
with who zero selects the current guest task, otherwise the named task.
Invalid selectors return raw -EINVAL. Set requests clamp their signed 32-bit
nice argument to -20..19. Lowering nice requires CAP_SYS_NICE or a sufficient
RLIMIT_NICE limit; denial returns raw -EACCES without changing state.
Raw get requests return `20 - nice`, preserving the kernel's 40..1 encoding;
this is not libc's translated `getpriority` result. See the
[Linux priority interface](https://man7.org/linux/man-pages/man2/setpriority.2.html).

`linux_signals` supplies process-wide initial kernel actions. A missing entry
is unknown; it does not imply `SIG_DFL`. An explicit empty action list enables
installing actions without observing an unknown predecessor. For example:

```json
{"linux_signals":{"actions":[
  {"signal":11,"handler":0,"flags":0,"restorer":0,"mask":0}
]}}
```

Signal numbers are 1–64; each entry requires all five fields. The four action
words are unsigned 64-bit values, with decimal strings for values beyond the
exact JSON integer range. Duplicate entries, unknown fields, blocked
SIGKILL/SIGSTOP bits, and nonzero actions for those two signals are rejected.
Inputs describe the kernel layout: handler, flags, restorer and eight-byte mask.
They are not read from the host or inferred from a selected native function.

`rt_sigaction` requires `sigsetsize == 8`, copies the new 32-byte LP64 record
before validating the signal, then observes/replaces the shared disposition.
It removes SIGKILL/SIGSTOP from new masks. Common Linux action flags are retained,
including Bionic's sign-extended 32-bit flags; unknown flag extensions stop.
An invalid old-output pointer returns EFAULT after a successful installation.
Mixed-access kernel copies stop before unmodeled partial bytes are written.
These ordered effects follow the [Linux signal implementation](https://android.googlesource.com/kernel/common/+/16a2d602244f/kernel/signal.c).

`kill` shares signed 32-bit PID/signal decoding across x64 and AArch64 raw
syscalls, Android imports and Bionic `syscall`. Invalid signal numbers return
EINVAL before target lookup. `kill(getpid(), 0)` succeeds without a disposition
snapshot; `kill(getpid(), SIGKILL)` terminates the whole guest workload with
`stop_reason: "signaled"` and `termination_signal: 9`. `exit_status` remains null
and the terminating call has no result. Bionic alone converts raw errno to
`-1`/thread-local errno; successful queries preserve errno. No host process is
looked up or signaled. Other PIDs and process-group selectors stop as unsupported.
Unknown targets are not reported as ESRCH. See the
[Linux kill contract](https://man7.org/linux/man-pages/man2/kill.2.html).

Standard self-process signals use one coalesced pending set and per-thread
blocked sets. Supply `initial_mask` explicitly (an unsigned 64-bit integer or
decimal string); an omitted mask remains unknown. New Android threads inherit
their creator's mask. Runnable threads receive eligible signals at guest
execution boundaries, with lower signal numbers selected first. Bionic `abort`
also uses a separate calling-thread pending set; Linux dequeues eligible private
signals before process-wide ones, and the sets coalesce independently.
`rt_sigprocmask`
uses an eight-byte set, captures input before output, filters SIGKILL/SIGSTOP,
and commits a valid mask change before a failed old-mask copy. `rt_sigpending`
copies the blocked pending subset, accepting output lengths from zero to eight.
Installing SIG_IGN, or SIG_DFL for SIGCHLD/SIGURG/SIGWINCH, discards pending
instances. Default terminating actions produce the same typed `signaled`
outcome as SIGKILL. SIGABRT is included with signal 6; the model does not generate
a core file. Other core-dumping default actions remain unsupported.

AArch64 handlers additionally require `alternate_stack_disabled: true`, meaning
the alternate stack is explicitly cleared and disabled. They execute original
guest instructions with a Linux `rt_sigframe` containing mutable `siginfo`,
`ucontext`, integer registers, NZCV and FPSIMD state. SA_SIGINFO, SA_NODEFER,
SA_RESETHAND and a supplied SA_RESTORER are supported. Otherwise a workload-local
RX mapping executes the real `rt_sigreturn` syscall. Return restores guest
frame bytes, including supported handler changes to PC, registers and mask;
there is no host callback that bypasses the handler. Frame padding is preserved.
Malformed frames and unsupported context extensions stop explicitly.
Nesting is bounded to 32 live frames.

Android API 28 adapters include `sigprocmask[64]`, `sigpending[64]`, `signal`,
and `sigemptyset`, `sigfillset`, `sigaddset`, `sigdelset`, `sigismember` (also their
64 variants). They share the Linux state while preserving Bionic's reserved
signals, wrapper copy ordering and errno. `signal` installs SA_RESTART.
`abort` establishes its own mask, sends private SIGABRT with SI_TKILL, and after
an ignored signal or a returning handler installs SIG_DFL/SA_RESTART and sends
again. It shares the existing handler, mutable-frame and whole-process
termination owners. This does not add general `tgkill` or `raise` imports.

An eligible pending signal also makes an Android cooperative waiter schedulable.
Ignored signals leave its operation pending; default termination ends the
process without completing that operation. A caught signal interrupts a
relative `nanosleep` or `usleep` before its deadline, even with SA_RESTART.
The shared sleep owner copies remaining time before entering the handler and
supplies raw `-EINTR` (or `-EFAULT` for an inaccessible remainder). An already
expired sleep completes normally. Partially accessible output stops explicitly.
Bionic wrappers defer errno conversion until `rt_sigreturn`, so a handler sees
the previous errno. Nested interrupted wrappers retain separate continuations.
The resumed x0 is authoritative: handler edits affect the eventual wrapper
result. Redirecting ucontext PC past the synthetic import's post-trap return
boundary bypasses its adapter; the model preserves that redirect and leaves
the native-call event incomplete instead of inventing a normal return.

Caught signals also interrupt cooperative `poll/ppoll`, `epoll_wait/epoll_pwait`
and raw `pselect6`; SA_RESTART does not retry these operations. Poll copies zero
revents before returning EINTR, while pselect6 leaves the input sets unchanged.
Raw ppoll/pselect6 update their remaining timeout; Bionic ppoll preserves the
caller's const timespec. Epoll leaves event storage, rotation and one-shot state
unchanged. A wholly inaccessible poll output returns EFAULT before EINTR;
inaccessible timeout output is ignored, and partial-field access stops explicitly.
These rules follow [Linux poll/select](https://github.com/torvalds/linux/blob/v6.12/fs/select.c),
[epoll](https://github.com/torvalds/linux/blob/v6.12/fs/eventpoll.c) and
[API 28 wrappers](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r1/libc/bionic/poll.cpp).

Direct socket read/recv/recvfrom waits have made no transfer before suspension.
Without SA_RESTART they return EINTR without consuming input or touching the
buffer/peer output. With SA_RESTART and no receive timeout captured on entry,
the wait is released and the original trap is restored in the signal frame.
After the handler, the guest re-executes that trap using its restored registers,
so changed arguments, descriptor reuse and PC redirection remain observable.
The interrupted attempt has no completed result; re-entry records a new attempt.
Modeled imports restart at their synthetic trap and expose their import argument
ABI, including the leading number for `syscall`. They do not manufacture the
internal registers/stack of a real libc implementation.
An entry-time SO_RCVTIMEO disables restart even if changed while suspended.
An already ready transfer completes before handler delivery, including short
reads. See [socket interruption](https://github.com/torvalds/linux/blob/v6.12/include/net/sock.h)
and [ARM64 restart](https://github.com/torvalds/linux/blob/v6.12/arch/arm64/kernel/signal.c).
An indefinite cooperative descriptor wait can be woken by another guest thread;
without a runnable owner, eligible signal or scheduled event it still stops
explicitly instead of consulting a host clock or transport.

Real-time queues, thread-directed sends, alternate stacks, job control,
synchronous fault delivery, core dumps, x64 handler frames and interruption
of synchronization/stdio waits remain unsupported. Temporary wait masks and
TCP WAITALL partial-progress restart are also outside this contract. A caught signal directed
to such a waiter stops explicitly. No host signals, devices or
network services participate. ABI references:
[Linux signal semantics](https://man7.org/linux/man-pages/man7/signal.7.html),
[AArch64 signal frames](https://github.com/torvalds/linux/blob/v6.1/arch/arm64/kernel/signal.c),
[AArch64 context layout](https://github.com/torvalds/linux/blob/v6.1/arch/arm64/include/uapi/asm/sigcontext.h),
[Bionic masks](https://android.googlesource.com/platform/bionic/+/android-9.0.0_r1/libc/bionic/sigprocmask.cpp)
and [Bionic signal helpers](https://android.googlesource.com/platform/bionic/+/android-9.0.0_r1/libc/bionic/signal.cpp).

`mincore` validates alignment, query range and numerical vector range in that
order (EINVAL, ENOMEM, EFAULT). The vector has one byte per rounded-up page.
Zero-length queries succeed; an unmapped first query page returns ENOMEM before
checking output mappings. These paths leave the vector and observations alone.

An optional `linux_kernel.residency_observations` array supplies ordered
`{ "address": "4294967296", "pages": [0, 1, 0] }` records. Addresses use the
shared unsigned decimal integer wire contract. Records describe query-time page
states, not initial RAM contents: the start and entire rounded query length must
match exactly. The LP64 contract uses guest pages and admits 1,024
records, 65,536 pages per record and 1,048,576 observation bytes in total. Shared
JSON metadata limits still apply. Missing, exhausted or mismatched input stops
explicitly; neither host residency nor allocated NeverD RAM supplies a default.

Only live anonymous allocations made by the shared Linux `mmap`/`brk` owner
qualify, including PROT_NONE pages. Names alone never establish backing
provenance. Unmapping retires provenance, so an unrelated mapping at a reused
address cannot inherit it. Query output advances by complete live VMA chunks,
limited to one page of vector bytes. A later hole returns ENOMEM with completed
prefixes intact. An inaccessible first output byte returns EFAULT; an incomplete
chunk with a writable prefix remains unsupported because exact partial-copy
progress is architecture-specific. Device query backing and device output are
unsupported. Unrelated device mappings are not accessed. Observations are
consumed once a query reaches known backing, before output validation, including
EFAULT. Unknown first backing does not consume a record.

Raw Linux syscalls, Bionic `mincore`, Bionic `syscall` and dynamic imports use the
same state; Bionic alone translates kernel errors to errno. Temporary kernel
allocation failure (EAGAIN), host paging and unknown backing types are outside
this model. The ordering and chunking contract follows Android common kernel
4.4.115 `aa856bd83c43969dc3e8f8c0e97e6105e91aef76`,
[`mm/mincore.c`](https://android.googlesource.com/kernel/common/+/aa856bd83c43969dc3e8f8c0e97e6105e91aef76/mm/mincore.c).
This selects a bounded semantic contract, not a device kernel image.

Static ELF TLS templates (`PT_TLS`) are validated as loader-owned facts, with
one template, bounded file/memory extents, alignment congruence and readable
initialized bytes. Guest startup allocates and initializes each TLS block and
installs its thread pointer; the Linux model does not invent a libc-specific
TCB or DTV. This permits compiler-generated local-exec TLS in freestanding
programs. A loaded interpreter sets up dynamic TLS itself; OS thread creation
remains separate work.

On x64, `arch_prctl` supports `ARCH_SET_FS`, `ARCH_GET_FS`, `ARCH_SET_GS` and
`ARCH_GET_GS`. Set accepts an unmapped user-range base; a later dereference still
checks user permissions. Kernel-range bases return guest `EPERM`; invalid get
destinations return guest `EFAULT` without faulting the CPU. Other operations
stop as unsupported, never as a success stub. The behavior follows the
[Linux arch_prctl implementation](https://github.com/torvalds/linux/blob/master/arch/x86/kernel/process_64.c).
ARM64 startup installs `TPIDR_EL0` with the architecturally unprivileged `MSR`
instruction. The corresponding `MRS`, x64 FS/GS memory accesses, and CPU context
restoration preserve each thread pointer across execution quanta and backend
entries. This does not itself implement a thread scheduler.

Descriptors 1 and 2 are virtual byte sinks. `write` validates readable user
pages, returns a readable prefix when a later page is inaccessible, and returns
guest `EFAULT` when no bytes are readable. A bad descriptor returns `EBADF`;
a zero-count write still validates the user address range, but does not
require a mapped page or read any payload.
These sinks do not model Linux pipe atomicity or file objects. Native fixture
comparison agrees on ordinary output and on partial writes to regular files;
Linux pipes can reject that same small cross-page write completely. Output
limits stop before publishing an over-budget write.

Anonymous memory services use the same process address space and physical
memory budget as the loaded image and stack. `mmap` accepts
`MAP_PRIVATE | MAP_ANONYMOUS`, optionally with `MAP_FIXED` and the
`MAP_DENYWRITE` and `MAP_NORESERVE` flags Linux ignores for private mappings,
with ordinary `PROT_NONE`, `PROT_READ`,
`PROT_READ | PROT_WRITE`, `PROT_READ | PROT_EXEC` and readable RWX permissions.
Free, page-aligned hints are honored; otherwise placement searches gaps from
`0x100000000`, then from the minimum user address, reserving the stack guards.
This deterministic policy does not emulate Linux ASLR. New anonymous pages
are zero-filled and independently owned, so partial unmapping can reclaim
unpinned page allocations. A CPU projection or retained backing view may keep
a retired allocation alive until its own lifetime ends.

Lengths round to pages. `munmap` tolerates holes and repeated removal;
`mprotect` changes the mapped prefix before returning `ENOMEM` at a hole.
`PROT_NONE` preserves the allocation and bytes while denying guest access.
The raw `brk` call returns the requested byte boundary on success and the old
boundary on failure; it is not the libc wrapper's zero/minus-one convention.
The initial break is the page-aligned image end. Growth respects other mappings
and the memory budget; shrinking preserves bytes in its remaining partial page.
Rules and error precedence for the supported subset follow the Linux
[mapping](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c) and
[protection](https://github.com/torvalds/linux/blob/v6.8/mm/mprotect.c) services.

The [Linux `mremap` service](https://github.com/torvalds/linux/blob/v6.12/mm/mremap.c)
resizes a range of owned private anonymous pages. Lengths round to the guest
page size. Growth in place preserves the bytes and zeroes the added pages.
If the next pages are occupied, growth needs `MREMAP_MAYMOVE` or fails with
`ENOMEM`. `MREMAP_FIXED` requires `MREMAP_MAYMOVE` and a disjoint, page-aligned
destination. It can replace private anonymous pages. `MREMAP_DONTUNMAP`
also requires `MREMAP_MAYMOVE` and equal lengths. The original address
then reads as fresh zeroed memory, subject to the same permissions.

A move retains the physical pages, protection, anonymous name and KSM
eligibility. The model reserves growth or replacement zero pages before
retiring mappings. It can return `ENOMEM` if that reservation would exceed
the process budget. It does not duplicate shared mappings, move the
program break, replace device or image pages, or combine differently
named or advised regions. These requests stop as unsupported. The
[API 28 Bionic wrapper](https://android.googlesource.com/platform/bionic/+/android-9.0.0_r1/libc/bionic/mremap.cpp)
checks the allocation size before calling the shared service and reads
the optional destination only for `MREMAP_FIXED`.

`MAP_FIXED` refuses a range past the user limit with `ENOMEM`, then an
unaligned address with `EINVAL` and one below `0x10000` with `EPERM`, and
replaces what is mapped there only once every other check passes. The
replaced pages count as released against the memory budget; a replacement
that would still exceed it returns `ENOMEM` and keeps them, as Linux keeps
them when its address-space limit refuses. If allocating the new pages then
fails, the range is left unmapped. Replacing the stack, its guards, a device
or a GPU object stops. A private mapping of a catalogue file copies
its bytes when it is made: the contents up to the end of the file, zeros to
the end of the last page, and no access to pages wholly past the end, which
stay inaccessible whatever protection they are later given, where Linux raises
SIGBUS. `MAP_FIXED` and `munmap` replace such pages, as a dynamic linker does
when it maps a library's whole extent and then each segment over it. An
unaligned offset is `EINVAL` before the descriptor is looked up. After
placement, a last page past the largest file offset is `EOVERFLOW`; then the
file must be open for reading, so an output stream declared as a pipe is
`EACCES`, and an input stream declared as a pipe, a directory, an epoll or a
process descriptor has no mapping (`ENODEV`). Mapping a writable memory file,
a device, a proc file, a socket or an undeclared standard stream stops, as
does `madvise(MADV_DONTNEED)` on file pages. `pread64` reads at its offset
without moving the cursor: a negative offset is `EINVAL`, a pipe `ESPIPE` and
a directory `EISDIR`. `ptrace(PTRACE_TRACEME)` makes the parent the task's
tracer once and returns `EPERM` after, as for a program not started under a
debugger; a traced task's later signal stop waits for its tracer, which is
unmodeled, so delivering it a signal other than SIGKILL stops. Other ptrace
requests stop. See the Linux [mmap](https://github.com/torvalds/linux/blob/v6.12/mm/mmap.c) and [ptrace](https://github.com/torvalds/linux/blob/v6.12/kernel/ptrace.c)
implementations.

<a id="futex-and-descriptor-waits"></a>

**Futex and descriptor waits**

The [classic futex ABI](https://github.com/torvalds/linux/tree/v6.12/kernel/futex)
supports `FUTEX_WAIT`, `FUTEX_WAKE` and their `_BITSET` forms. The model
checks the timeout, operation, bitset, alignment and user range, then compares
the guest word for waits. A mismatch returns `EAGAIN`. A private wake needs
no backing page. A shared wake needs a readable mapping. A single task can
time out under explicit idle advancement. An unbounded wait with no other
task or readiness source stops the run.

Android cooperative threads can wait on private, address-keyed words. Bit
masks must intersect. Each wait completes once through wake, expiry, signal
interruption or thread teardown. A plain wait takes a relative interval.
`WAIT_BITSET` takes an absolute monotonic deadline or a realtime deadline
with `FUTEX_CLOCK_REALTIME`. Supply the relevant clock and enable
`linux_time.advance_on_idle` for future timeouts.

`FUTEX_REQUEUE` and `FUTEX_CMP_REQUEUE` wake up to the first count and
move up to the second count to the destination address. A failed comparison
leaves both queues intact. A moved entry retains its deadline, mask and
original vector index. `FUTEX_WAKE_OP` updates the second word and compares
its old signed value before waking a second queue. The operation and both
wakes run without an intervening guest instruction. A bad comparison code
returns `ENOSYS` after the store. A bad update code leaves the word intact.

The [GKI release table](android-gki-kernels.md#counter-sizes-descriptor-identity-and-private-waits)
selects the newer syscall entries. `futex_waitv` copies 1–128 LP64 records
of 24 bytes apiece. All records and keys are validated before comparing
the words. A successful wait returns a zero-based index in the original
array. The separate `futex_wait` and `futex_wake` calls require a nonzero
32-bit mask. `futex_requeue` compares the first of two records. Timed waits
on these new interfaces use an absolute realtime or monotonic deadline.
Without a selected GKI the common 32-bit operations are available, but a
wide `futex_waitv` comparison needs a release to resolve the import rule.
Shared keys across multiple tasks, priority inheritance and NUMA placement
remain outside the model. Bionic mutex internals have their own queues.

The following services require `linux_files`, which may contain an empty
`files` array. The descriptor limit includes the three initial streams.

| Service | Guest behavior |
|---|---|
| `fcntl` | Descriptor-local close-on-exec, `F_DUPFD`, `F_DUPFD_CLOEXEC`, shared status flags and GKI-specific `F_DUPFD_QUERY` and `F_CREATED_QUERY` |
| `eventfd2` and x64 `eventfd` | Shared 64-bit counters, semaphore reads, saturation waits, nonblocking errors and versioned write sizes |
| `timerfd_create/gettime/settime` | Relative or absolute realtime, monotonic and boottime timers, disarm, periodic expiry counts and virtual wakeups |
| `close_range` | Inclusive range over existing descriptors. Supports `CLOSE_RANGE_CLOEXEC` and single-threaded `CLOSE_RANGE_UNSHARE`. |
| `epoll_pwait2` | LP64 relative timespec with nanosecond precision. See [descriptor waits](linux-network-contracts.md#poll-and-epoll-waits). |
| `pipe2` and x64 `pipe` | A pair of guest descriptors, 16 slots of one guest page each, page merging, optional packet mode, `FIONREAD` and `F_GETPIPE_SZ` |

`close_range` accepts `UINT_MAX` as its upper bound and skips holes. Marking
close-on-exec affects only the open numbers in the range. A close checks all
aliases before retiring a device's last reference. Pending device work that
prevents release stops the call without closing any descriptor. Unsharing a
descriptor table across live threads remains unsupported.

Linux counter and pipe operations use the same open descriptions as `dup`,
`poll`, `pselect6` and `epoll`. A blocked read or write retains its original
open description across a close and reuse of the number. An eventfd write
copies its 64-bit value before suspending. A blocked pipe write retains the
vector metadata and reads guest payload bytes when space becomes available.
A final pipe writer close yields hangup and EOF after the remaining data.
A final reader close makes subsequent nonempty writes queue `SIGPIPE` for
the guest writer. Supply a signal disposition and initial mask to distinguish
termination, blocked delivery and `EPIPE`. The model stops explicitly for
watch-queue pipes, blocking writes requiring multiple fills, unsupported
partial faults and alarm-clock timers. It does not observe host time,
signals, descriptors, quotas or network traffic.

See [released GKI differences](android-gki-kernels.md) for oversized counter
writes, query availability and pinned kernel sources.

**Memory advice**

`madvise` admits `MADV_MERGEABLE` and `MADV_UNMERGEABLE`. It records KSM
eligibility over guest RAM, including read-only and `PROT_NONE` pages. The
deterministic profile keeps the background scanner stopped: advice does not
deduplicate backing allocations or change bytes or access permissions. Partial
revocation splits the eligible range; `munmap` and heap shrink retire the
removed policy, and new allocations start ineligible. Alignment and rounding
overflow return `EINVAL`; an aligned empty range succeeds. Holes return
`ENOMEM` while still applying advice to mapped portions on either side. The
behavior argument uses its low 32 bits, matching the Linux `int` ABI. These
rules follow Linux's [advice dispatch](https://github.com/torvalds/linux/blob/v6.8/mm/madvise.c)
and [KSM policy](https://github.com/torvalds/linux/blob/v6.8/mm/ksm.c).
`MADV_DONTNEED` additionally admits owned private anonymous mappings, with the
page-discard contract below. Other advice, including `MADV_FREE`, remains
unsupported; discarding content is not modeled as a content-preserving hint.

**Private anonymous page discard.**

`madvise(MADV_DONTNEED)` shares the LinuxMemory implementation across raw LP64
syscalls and Android Bionic direct, syscall and dynamic-import routes. It admits
only private anonymous mmap and brk ranges allocated by that owner. Ownership
is recorded when pages are mapped, independently of optional VMA-name and
residency observations. Initial image/input RAM, file mappings, devices, locked
or huge pages and unmodeled advice values are not inferred from generic RAM.

The low 32 bits select the advice. Alignment, rounded length and unsigned end
overflow are checked before mapping lookup; a valid zero length returns zero.
Every covered page receives fresh zero backing with its previous permissions.
Virtual addresses, VMA names, program break and KSM eligibility are retained.
Previously pinned views and other physical aliases retain the original bytes;
this operation does not memset shared backing. AddressSpace remains the mapping
and generation authority, so CPU projections refresh before execution resumes.

Mapped pages on both sides of a hole are discarded before ENOMEM is returned.
Unknown backing stops explicitly at that range, preserving earlier completed
page effects. A temporary replacement allocation is prepared before removing
each old mapping. Exhausting the model's backing budget stops without claiming
a kernel allocation result or removing the current page; previous page effects
remain. Unexpected mapping failures are terminal. OS mutation ownership must
remain exclusive throughout the stopped operation.

This is the byte-visible contract for the restricted anonymous domain, based on
Android common 4.4.115 `mm/madvise.c` at
`aa856bd83c43969dc3e8f8c0e97e6105e91aef76`. It does not model lazy page faults,
RSS, swap or host reclamation. Mincore still requires its separate explicit
query-time observations; no residency bit is inferred from this host storage.

Explicit `linux_files.devices[].read_only_mappings` additionally admit
read-only shared device RAM snapshots, with shared backing across opens,
mapping lifetime independent of descriptor close and bounded permission
changes. See [device contracts](linux-device-contracts.md) for the supplied
page format and supported operations.

Shared ordinary file and anonymous mappings, grow-down, huge pages, memory locking, protection
keys, execute-only/write-only policy and other flags remain explicit unsupported
service contracts. They stop before publishing effects or inventing a syscall
return. Ordinary range/length/alignment errors within the admitted subset return
guest errors and allow execution to continue. No memory service forwards a
guest pointer or mapping request to the host OS.

<a id="windows-pe64-profile"></a>

**Private anonymous page discard.**

`madvise(MADV_DONTNEED)` shares the LinuxMemory implementation across raw LP64
syscalls and Android Bionic direct, syscall and dynamic-import routes. It admits
only private anonymous mmap and brk ranges allocated by that owner. Ownership
is recorded when pages are mapped, independently of optional VMA-name and
residency observations. Initial image/input RAM, file mappings, devices, locked
or huge pages and unmodeled advice values are not inferred from generic RAM.

The low 32 bits select the advice. Alignment, rounded length and unsigned end
overflow are checked before mapping lookup; a valid zero length returns zero.
Every covered page receives fresh zero backing with its previous permissions.
Virtual addresses, VMA names, program break and KSM eligibility are retained.
Previously pinned views and other physical aliases retain the original bytes;
this operation does not memset shared backing. AddressSpace remains the mapping
and generation authority, so CPU projections refresh before execution resumes.

Mapped pages on both sides of a hole are discarded before ENOMEM is returned.
Unknown backing stops explicitly at that range, preserving earlier completed
page effects. A temporary replacement allocation is prepared before removing
each old mapping. Exhausting the model's backing budget stops without claiming
a kernel allocation result or removing the current page; previous page effects
remain. Unexpected mapping failures are terminal. OS mutation ownership must
remain exclusive throughout the stopped operation.

This is the byte-visible contract for the restricted anonymous domain, based on
Android common 4.4.115 `mm/madvise.c` at
`aa856bd83c43969dc3e8f8c0e97e6105e91aef76`. It does not model lazy page faults,
RSS, swap or host reclamation. Mincore still requires its separate explicit
query-time observations; no residency bit is inferred from this host storage.

<!-- i18n-section: linux-clocks -->

## Explicit guest clocks

The optional `linux_time` input supplies observations, fixed by default, shared by raw
Linux services and Android Bionic. It never reads the host clock or supplies a
default epoch. Instruction time is frozen unless explicitly configured. For example:

```json
{"linux_time":{"clocks":[
  {"id":0,"seconds":"4294967297","nanoseconds":987654321},
  {"id":1,"seconds":123,"nanoseconds":456789}],
  "timezone":{"minutes_west":-60,"dst_time":0}}}
```

Clock IDs include Linux's static IDs 0–9 and 11: realtime, monotonic, process CPU,
thread CPU, monotonic raw, realtime coarse, monotonic coarse, boottime,
realtime alarm, boottime alarm and TAI. Each is independent; absent clocks are
unknown, including coarse variants. A selected released GKI contract or an
explicit `linux_kernel.tasks` catalogue also admits negative encoded CPU
clock IDs for local threads and observed process groups.
See [released GKI clocks](android-gki-kernels.md#implemented-process-cpu-clock-subset).
PROF, VIRT and SCHED retain independent observations; aliases of the current
process share one observation. Duplicate identities,
unknown input IDs and more than 16384 clock observations are errors.
Seconds are signed 64-bit and must be nonnegative for CPU clocks;
nanoseconds must be in `[0, 1000000000)`. Integer
JSON numbers are accepted within `±9007199254740991`; decimal strings preserve
the full signed range. Timezone fields are signed 32-bit integers. C++ callers
use `ProcessOptions::LinuxTime`, with the same value validation. Other process
profiles reject this option.

`"advance_on_idle": true` explicitly enables relative `nanosleep` on x64 and
ARM64, including Android's named and variadic wrappers and scalar `usleep`.
Clock IDs 0, 1, 4 and 7 advance from their independent initial values by elapsed
virtual time. Monotonic raw (4) never borrows the epoch of monotonic (1).
Both process and thread CPU samples may coexist with this policy. They remain
fixed during idle and instruction advancement.
Other clock inputs remain excluded from this policy.
A sleeping Android thread retains its original pending service;
other runnable threads execute first. When all threads are blocked, time advances
to the earliest sleep deadline. A single-threaded workload advances directly.
Without an instruction-time input, a busy runnable thread can leave a sleeper
pending until the workload budget expires.

`"nanoseconds_per_instruction":100` optionally assigns a deterministic virtual
wall-time rate to admitted guest instructions. Zero (the default) disables it.
The unsigned 64-bit rate may also be a decimal string. A workload-wide cumulative
instruction count is accounted exactly once at successful service and quantum
boundaries, across all Android threads. Realtime, monotonic, monotonic raw and
boottime share that elapsed time with idle advancement; supplied process CPU samples stay fixed.
Unsupported clock kinds are rejected just as for idle advancement. Multiplication,
elapsed-time and epoch overflow stop before changing any clock.

This rate is a declared analysis input, not measured hardware timing or CPU-time
accounting. It lets busy guest polling loops observe scheduled device-page changes
and lets sleepers wake while another guest thread runs. Updates remain quantized
by actual execution boundaries and `instruction_quantum`; reports should retain
the rate, quantum and producer trace. No host clock or sample PC participates.

The request is copied before checking nonnegative seconds and normalized
nanoseconds. Bad input addresses return `EFAULT`; invalid values return `EINVAL`.
Normal completion leaves the remaining-time pointer and Bionic errno untouched.
Zero duration returns without advancing. Saturated or overflowing deadlines and
clock overflow stop explicitly; no partial clock advancement is committed.
Relative sleep interruption in cooperative Android threads follows the signal
contract above; no SA_RESTART retry is applied. This deterministic policy excludes
absolute sleeps,
timer slack, CPU-time accounting and host scheduling. Disabled policy retains
an explicit unsupported-service stop for sleep.
The copy/validation/completion boundary follows Linux's
[relative nanosleep implementation](https://github.com/torvalds/linux/blob/v6.12/kernel/time/hrtimer.c);
Android's error conversion follows the API 28
[AArch64 Bionic wrapper](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r1/libc/arch-arm64/syscalls/nanosleep.S).

Raw `clock_nanosleep`, x64 230 and ARM64 115, selects its clock before it reads
the request, as Linux's
[posix-timers](https://github.com/torvalds/linux/blob/v6.12/kernel/time/posix-timers.c)
do: an unknown clock returns `EINVAL`, and thread CPU time, monotonic raw and
the coarse clocks, which cannot sleep, return `EOPNOTSUPP`. A relative sleep on
realtime, monotonic, boottime or TAI then follows the relative `nanosleep`
policy above, with the remaining-time pointer in its fourth argument. Process
CPU time, the alarm clocks, encoded CPU and dynamic clocks stop, and so does a
valid `TIMER_ABSTIME` request.

The workload has one `ITIMER_REAL`, shared by x64 `alarm` (37) and x64/ARM64
`getitimer` (36/102) and `setitimer` (38/103), after Linux's
[itimer.c](https://github.com/torvalds/linux/blob/v6.12/kernel/time/itimer.c).
It counts elapsed virtual time, which stands still unless the idle policy or an
instruction rate advances it. `getitimer` and `setitimer` report the interval
and the time left truncated to microseconds; `alarm` reports whole seconds,
rounding up half a second or more, and any time left under a second.
`setitimer` copies and validates both timevals before it selects the timer,
disarms it for a null new value, and writes the old value after the change, so
a failed write still returns `EFAULT` with the new timer set. Disarming clears
the interval. Advancement that would reach an armed deadline stops before any
clock moves, since SIGALRM delivery is unmodeled. `ITIMER_VIRTUAL` and
`ITIMER_PROF` count CPU time and stop, and so does a deadline past the modeled
range, where Linux saturates.

`clock_getres` (x64 229, ARM64 114) accepts a null output for a validity
probe. Writing a timespec needs the target's resolution, independently of
any timestamp. For example, the following guest has a 300 Hz tick, a 1 ns
runtime high-resolution timer granularity and no alarm RTC.

```json
{"linux_time":{"tick_hz":300,"hrtimer_resolution_ns":1,"alarm_rtc":false}}
```

| Clock | Resolution in nanoseconds |
| --- | --- |
| Realtime, monotonic, monotonic raw, boottime, TAI and available alarms | `hrtimer_resolution_ns`, an integer from 1 through 999999999 |
| Coarse realtime or monotonic | Nearest integer to 1,000,000,000 divided by `tick_hz` |
| PROF and VIRT | 1,000,000,000 divided by `tick_hz`, rounded up |
| SCHED, including named process and thread CPU clocks | 1 |

`tick_hz` accepts the Linux `SHIFT_HZ` range 12 through 12287.
Both alarm clocks require an RTC. A supplied alarm sample establishes
availability. Setting `alarm_rtc` to false conflicts with those samples and
makes both alarm queries return `EINVAL`, including a null resolution probe.
Missing required inputs stop the operation without filling the buffer.

`clock_gettime` and `clock_getres` consume the low signed 32 bits of the ID.
They validate clock kind and target before accessing the destination.
FD-backed clocks stop explicitly. A known clock without input stops as
`unsupported_service`. `gettimeofday` writes seconds and truncated microseconds
as two ordered 64-bit fields, followed by the optional pair of 32-bit timezone
fields. `gettimeofday(NULL, NULL)` needs no input. Missing timezone input stops
after any completed timeval writes. The x64 `time` syscall returns realtime
seconds and optionally stores one 64-bit value; ARM64 has no such syscall.
These follow the Linux [time service](https://github.com/torvalds/linux/blob/v6.12/kernel/time/time.c)
and [clock dispatch](https://github.com/torvalds/linux/blob/v6.12/kernel/time/posix-timers.c)
contracts for the modeled subset.

Fully writable outputs, including unaligned ones, are supported. A wholly
inaccessible output returns `EFAULT`; earlier completed gettimeofday fields
remain written. Mixed accessibility within a single 8-byte store or 16-byte
timespec copy stops before that operation because architecture-specific partial
fault writes are not modeled. Adjustment, resolution queries, scheduling,
sleep and real device clocks remain unsupported.

<!-- i18n-section: linux-files -->

## Explicit memory files

A regular file may include `extended_attributes`. Supply [lookup results and the ordered name list](android-gki-kernels.md) separately.

`linux_files` supplies initial file bytes to Linux ELF64 and Android native
workloads. C++ uses `ProcessOptions::LinuxFiles`; C, Python and CLI share this
strict JSON contract:

Optional `devices` entries add [explicit descriptor-owned ioctl transactions and read-only mapping snapshots](linux-device-contracts.md)
in the same namespace. Device responses are declared inputs; regular file
bytes remain immutable unless granted a `write_limit`; device mappings are not implied.


Optional `symbolic_links` entries use the same canonical absolute namespace:
`{"path":"/links/item","target_hex":"2e2e2f746172676574"}`. Targets are
nonempty NUL-free bytes and share the catalogue's count and byte limits with
regular files. A link cannot also name a file or an ancestor directory.
Raw x64 `readlink`, x64/AArch64 `readlinkat`, Android imports and `dlsym` bindings
copy the observed target prefix without adding NUL. Absolute queries ignore
`dirfd`; the kernel's signed low-32-bit size check precedes pathname access.
Link queries preserve file cursors and do not resolve the target, including
relative or dangling targets. Traversal through links, link metadata,
relative queries with no declared starting point and unknown
descriptor-backed links stop explicitly. Other file operations cannot
silently treat these links as missing regular files.
Mixed-permission output copies remain unsupported before any bytes are written.
The error ordering follows the [Linux readlink contract](https://github.com/torvalds/linux/blob/v6.12/fs/stat.c#L491-L540).

```json
{"linux_files":{"files":[
  {"path":"/fixture/data","bytes_hex":"00ff410a805a"}],
  "descriptor_limit":256}}
```

`stdin_hex` declares the bytes a pipe on descriptor 0 holds; once they are
read, the pipe reports end of file. A read checks the whole user range first,
returns zero for an empty request and transfers at most 16 guest pages
(64 KiB with the default page size). A wholly inaccessible buffer returns `EFAULT`; a buffer
accessible only in part stops, because Linux counts such a copy per pipe
buffer, which the declared input does not fix. Descriptor 0 then seeks with `ESPIPE`, like the output streams.
Without `stdin_hex`, reading descriptor 0 stops instead of inventing data or
end of file. Optional `stream_metadata` observations for `stdin`, `stdout` and
`stderr` use the `metadata` object form and must describe a pipefs FIFO: mode
`S_IFIFO` with permission bits, zero size and blocks, and a block size
equal to the guest page size. `fstat` and empty-path `newfstatat` report them; an undeclared stream
still stops. A declared pipe answers `TCGETS`, `TIOCGPGRP` and `TIOCGWINSZ`
with `ENOTTY`, as Linux's pipe ioctl does; other stream ioctls stop. Input
bytes count against the catalogue byte budget. See the
[Linux pipe implementation](https://github.com/torvalds/linux/blob/v6.12/fs/pipe.c).

```json
{"linux_files":{"files":[],"stdin_hex":"666c61670a",
  "stream_metadata":{"stdin":{"device":13,"inode":41,"mode":4480,
    "link_count":1,"uid":1000,"gid":1000,"size":0,"block_size":4096,
    "blocks":0,"access_time":{"seconds":0,"nanoseconds":0},
    "modification_time":{"seconds":0,"nanoseconds":0},
    "change_time":{"seconds":0,"nanoseconds":0}}}}}
```

`files` is required and may be empty. Every entry requires `path` and
`bytes_hex`, with optional `metadata` and `write_limit`; empty bytes describe an empty file. Paths must be distinct,
absolute and canonical, with no NUL, empty, `.` or `..` components or trailing
slash. Paths have fewer than 4096 bytes and components at most 255 bytes.
A file cannot be another file's parent directory. The catalogue holds at most
256 files and 16 MiB total content and NUL-terminated path bytes. The existing
64 KiB JSON metadata ceiling also applies. `descriptor_limit` defaults to 256,
accepts 3–4096, and is the exclusive descriptor ceiling, including 0, 1 and 2.
Other process profiles reject these options before loading an image.

The catalogue is closed: absent paths return `ENOENT`. No host file, process
command line, environment or implicit `/proc` content is consulted. Without
`linux_files`, file services remain unsupported. Supplied bytes are explicit
workload facts; naming a proc path does not model procfs or its dynamic content.

Raw x64 `open`, x64/ARM64 `openat`, `read`, `close` and `lseek` share one
process-owned descriptor table. Android `open`, `open64`, `openat`, `openat64`,
`read`, `close`, `lseek`, `lseek64`, `fstat`, `fstat64` and `syscall` use that same state, including
across guest threads. Bionic alone maps kernel errors to `-1` and thread-local
`errno`; success preserves errno. Absolute paths ignore `dirfd`; mode is unused
without creation. Ordinary file opens admit `O_RDONLY`, optional `O_CLOEXEC`
and the architecture's `O_LARGEFILE`. `O_DIRECTORY` also admits known pathname
failures and requires the final object to be a directory. `O_DIRECT` admits
pathname and descriptor-exhaustion failures before reaching an opened file;
the catalogue does not infer its backing filesystem's direct-I/O support.
ARM64's directory/direct bits are `0x4000`/`0x10000`, while x64 uses
`0x10000`/`0x4000`. These stable source-pinned rules do not require GKI selection.
Unlisted flags, symlink traversal and unsupported descriptor-control operations
stop explicitly. Absolute names ignore the directory FD. Relative names
start at a live directory descriptor or, for `AT_FDCWD`, at the explicitly
declared `working_directory`. A missing cwd observation stops execution.
An invalid descriptor returns `EBADF` and a non-directory returns `ENOTDIR`.
Repeated separators and interior `.` components preserve the same namespace.
File creation needs the separate policy below. Exec is unmodeled, so
close-on-exec flags have no observable transition in this subset.

**Anonymous memory files**

Set `"memfd":{"device":7,"write_limit":131072,"count":3}` inside
`linux_files` and supply a `CLOCK_REALTIME` reading in `linux_time.clocks`.
Each successful `memfd_create` consumes one reservation for the run. Closing
the last descriptor does not replenish it. The positive `count` defaults
to one. Together with `file_creations` it may reserve at most 64 objects,
within the existing 256-file limit. Each object charges its positive
`write_limit` plus 257 bytes against the 16 MiB catalogue budget.

The label may be empty or contain slashes. It takes at most 249 bytes
before the NUL. Each call creates a separate unlinked file. With
`dynamic_proc_fds` a label of `a/b` appears as `/memfd:a/b (deleted)`.
The label never becomes a path for `openat`. Duplicates share bytes, the
cursor and seals. `MFD_CLOEXEC` affects only the new descriptor. Allocation,
`st_blocks` and data or hole queries follow the guest page size.

Use `MFD_ALLOW_SEALING` to start with no seals. By default the file has
`F_SEAL_SEAL`. Read the bit mask with `fcntl(F_GET_SEALS)` and add bits
with `F_ADD_SEALS`. Shrink and grow seals protect size changes. A grow seal
can cause a short write at a page boundary. Write and future-write seals
block data writes and hole punching. A nonempty write reaching the page
seal check updates modification and change times even on `EPERM`. A zero-length
write or a rejected truncate leaves them unchanged. A seal on further changes blocks
even an empty addition. See [GKI flag availability](android-gki-kernels.md)
for `MFD_NOEXEC_SEAL`, `MFD_EXEC` and `F_SEAL_EXEC`.

This models anonymous data with no access-time updates. It does not
provide huge pages, shared mappings, execution or host files. Exhausting
the observation budget stops execution. Exhausting the descriptor table
returns `EMFILE`. Rebuild C++ clients using `LinuxFileOptions`.

**Open a path with an explicit lookup policy**

On x86-64 and arm64, `openat2` (syscall 437) takes a directory FD, a
pathname pointer, a pointer to [`struct open_how`](https://github.com/torvalds/linux/blob/v6.12/include/uapi/linux/openat2.h)
and its byte size. The guest supplies three consecutive little-endian
64-bit fields for `flags`, `mode` and `resolve`. The size must be at least
24 and at most the guest page size. Extensions must be zero. The service
checks the size, structure and flags before reading the path.

With a directory FD for `/files`, `resolve = RESOLVE_IN_ROOT` treats both
`"/data"` and `"../data"` as `/files/data`. `RESOLVE_BENEATH` instead
rejects those two lookups with `EXDEV`. The two scopes cannot be combined.

- Components and declared `symbolic_links` resolve only within the guest
  catalogue. Each lookup follows at most 40 links. `RESOLVE_NO_SYMLINKS`
  prevents traversal but still permits a final `O_PATH | O_NOFOLLOW` link.
  For `/proc/self` and `/proc/thread-self` in the live process view, use
  `readlinkat(fd, "", buf, size)` on the resulting link descriptor.
- `RESOLVE_NO_MAGICLINKS` rejects traversal of live descriptor links.
  Following such links without a restriction remains unmodeled.
  `RESOLVE_NO_XDEV` treats the catalogue as one mount with the optional
  live `/proc` as a separate mount. It does not infer bind mounts.
- `RESOLVE_CACHED` treats supplied entries as cached. The model has no
  negative dentry cache and returns `EAGAIN` for a missing entry or a
  request requiring creation or truncation.

The supported data operations use the same descriptions as ordinary opens.
Valid options beyond the replay contract, such as creation with `O_TMPFILE`,
stop the run. See [GKI flag differences](android-gki-kernels.md).

**Ordinary opens**

For a final symbolic link, `O_NOFOLLOW` returns `ELOOP`.
`O_DIRECTORY | O_NOFOLLOW` returns `ENOTDIR` and
`O_CREAT | O_EXCL | O_NOFOLLOW` returns `EEXIST`. An intermediate link
or a slash after the link still requires traversal and stops explicitly
for `open` and `openat`.

Memory files and directories accept `O_NONBLOCK` and `O_NOCTTY`. The
[open file description](https://github.com/torvalds/linux/blob/v6.12/fs/open.c#L918)
keeps `O_NOFOLLOW` and `O_NONBLOCK` in `F_GETFL` and drops `O_NOCTTY`.
[`F_SETFL`](https://github.com/torvalds/linux/blob/v6.12/fs/fcntl.c#L34-L77)
can toggle `O_NONBLOCK` for all duplicates. `FD_CLOEXEC` remains local to
each descriptor. Nonblocking device opens still require a Binder device.

Memory files and directories also accept `O_DSYNC` and `O_SYNC`. A raw
`__O_SYNC` bit [also sets `O_DSYNC`](https://github.com/torvalds/linux/blob/v6.12/fs/open.c#L1210-L1216).
The status returned by `F_GETFL` and live `fdinfo` retains the sync mode
across `dup` and `F_SETFL`. Device and live proc opens with these flags
remain outside the model.

**Path-only descriptors**

On x86-64 and arm64, use `openat(AT_FDCWD, "/files", O_PATH | O_DIRECTORY)`
to obtain a directory descriptor. For example, `openat(dir, "data", O_RDONLY)`
then opens the catalogue file `/files/data`. Lookup still checks each
directory component. The path descriptor itself cannot read directory entries.

For [legacy open and openat](https://github.com/torvalds/linux/blob/v6.12/fs/open.c#L1127-L1142),
`O_PATH` (`0x200000`) retains only `O_DIRECTORY`, `O_NOFOLLOW` and
`O_CLOEXEC` alongside itself. This happens before checking other flags.
A request with `O_CREAT` cannot create a missing path, and `O_TRUNC`
cannot change an existing file. Device paths skip device open actions.

- `O_PATH | O_NOFOLLOW` can hold a final link in `symbolic_links`.
  `readlinkat(fd, "", buf, size)` copies its target prefix. Following links
  and synthesizing link metadata remain unsupported.
- Duplicates retain the same object. `F_GETFL` exposes the retained flags
  without `O_CLOEXEC` or an implicit `O_LARGEFILE`. Use `F_GETFD` and
  `F_SETFD` for the descriptor's close-on-exec bit. `F_SETFL` returns `EBADF`.
- `fstat`, `newfstatat` and `statx` still require the corresponding metadata.
  An open regular-file reference follows its original identity through
  renames and unlink. A path-only reference cannot perform data I/O,
  `mmap`, `ioctl` or `getdents64`. These operations return `EBADF`.
- `poll` and `ppoll` return `POLLNVAL`. As in
  [Linux 6.12](https://github.com/torvalds/linux/blob/v6.12/fs/select.c#L430-L435)
  and the [pinned GKI sources](android-gki-kernels.md#architecture-specific-open-flags-and-known-path-errors),
  `pselect6` marks each requested set for this open descriptor.
  This does not model older kernels without that behavior.

Guest queries accept canonical absolute names followed by one or more `/`
characters. Trailing separators require the final object to be a directory:
queries of a regular file with a trailing slash return `ENOTDIR`, and missing
names still return `ENOENT`. Paths consisting only of slashes name the root.
Directory opens are modeled; directory stat metadata needs the explicit
directory provider. This parsing does
not relax the canonical keys required by the catalogue configuration. The
directory requirement follows Linux
[pathname lookup](https://www.kernel.org/doc/html/latest/filesystems/path-lookup.html).

Existence queries use the same pathname import and closed catalogue. Raw x64
`access` (21), x64/ARM64 `faccessat` (269/48), and Android `access`/`faccessat`
support `F_OK`: files, their ancestor directories and `/` exist; missing paths
return `ENOENT`, and a file used as an ancestor returns `ENOTDIR`. Search starts
at the root for absolute names and at the working directory or a supported
directory FD for relative names. Ancestors above that starting point are
not checked again. For each directory traversed with known metadata, the
first applicable class supplies the search bit (owner, primary or observed
supplementary group, then other). A missing search bit returns `EACCES`
even when the next name is absent. The catalogue admits traversal of
prefixes without metadata. This follows the [Linux directory search
order](https://man7.org/linux/man-pages/man7/path_resolution.7.html).

Queries allocate no descriptor and preserve all
cursors, including when the descriptor table is full. Invalid low 32-bit mode
bits return `EINVAL` before pathname access. For a tracked tmpfs file or directory, any
combination of `R_OK`, `W_OK` and `X_OK` requires all requested bits in the
first matching permission class, with the same IDs and groups as directory
search. Only objects with mutable tmpfs metadata participate. A static
`stat` snapshot gives no ACL or mount policy. Requests for permission bits
on such entries remain unsupported. Raw `faccessat` consumes three arguments.
The [API 28 Bionic wrapper](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r1/libc/bionic/faccessat.cpp)
rejects nonzero flags with `EINVAL` before entering the kernel. The kernel
validation order follows [Linux access](https://github.com/torvalds/linux/blob/v4.9/fs/open.c).

Each open starts an independent cursor and chooses the lowest unused
nonnegative descriptor. Exhaustion returns `EMFILE` after pathname import;
close releases the descriptor. Slots 0–2 initially reserve unknown stdin and
the existing captured stdout/stderr streams. Closing those slots enables
ordinary file reuse; writes through a closed slot or read-only file return
`EBADF`. Reading stdin remains unsupported; it is never assumed to be empty.
Descriptors, open flags and seek modes consume their low 32 bits.

**Directories and live FD links**

Catalogue parents and `/` are enumerable directories. `directories` optionally
adds canonical empty directory paths. They share the 256-entry catalogue limit.
`getdents64` (x64 217, AArch64 61) emits LP64 records with 8-byte alignment,
opaque continuation cookies, type, inode, name and NUL; padding remains
unchanged. `.` and `..` precede byte-sorted catalogue children. Supplied file
inodes are retained; other inodes are deterministic workload-local identities,
not captured host values. At most 8,448 such identities are admitted. A device
whose char/block type is unknown has `DT_UNKNOWN`. `dup` shares the directory
cursor; independent opens do not. Small buffers, EOF, invalid descriptors,
non-directories and wholly inaccessible outputs have explicit errno behavior;
mixed-permission record writes stop as unsupported. Directory reads return
`EISDIR`. Directory `SEEK_SET`/`SEEK_CUR` accepts nonnegative cookies.

`dynamic_proc_fds: true` reserves `/proc/self/fd` for live links and enumeration.
Opening, duplicating, replacing, closing and reusing an FD immediately changes
that namespace; no stale static link overrides it. Known file, directory and
device paths come from their actual open description. Standard captured streams
have no inferred tty/pipe pathname, so their readlink query stops explicitly.
`/proc/self` reports the modeled process ID. Conflicting catalogue entries are
rejected. The virtual FD table preallocates `descriptor_limit` rounded up to
64 slots: proc cookies include closed slots and reach that table boundary at
EOF. Rewind is required to revisit reused slots below the cursor. These rules
follow the kernel [record ABI](https://github.com/torvalds/linux/blob/v5.10/fs/readdir.c)
and [FD iteration](https://github.com/torvalds/linux/blob/v5.10/fs/proc/fd.c).
This option does not supply dynamic maps, task, status or fdinfo files, nor
PID aliases, proc mount metadata or general proc symlink traversal. The separate
[`dynamic_proc` contract](linux-live-proc.md) supplies maps, live tasks, supported
status fields and fdinfo, including process/thread-self aliases.

**Bounded writes to existing files**

An entry's `write_limit` grants mutable content with that maximum extent.
The full reservation counts against the 16 MiB file budget. The grant does
not assert real DAC/SELinux permissions or disk capacity. `O_WRONLY`, `O_RDWR`,
`O_TRUNC` and `O_APPEND` use one mutable object per file identity, shared by
all opens; cursor and flags remain per open description. `dup` shares both.
`write` overwrites, zero-fills holes, preserves readable-page prefixes on a
partial input fault, and chooses the current object end for append. Kernel
validation checks the original signed cursor and count before append selects
EOF, following the [VFS write contract](https://github.com/torvalds/linux/blob/v5.10/fs/read_write.c).
Reads and newly opened descriptors observe the resulting bytes. Missing write
grants and exhausted reservations stop explicitly; they are not fabricated
EACCES/ENOSPC results. `O_CREAT` can open an existing entry; `O_EXCL` returns
EEXIST before truncation. Creating absent objects requires the separate grant
below. Without `O_PATH`, `O_CREAT | O_DIRECTORY` stops explicitly because
its behavior depends on the Linux release.

Use [`truncate` and `ftruncate`](https://github.com/torvalds/linux/blob/v6.12/fs/open.c#L66-L196)
to set the byte length of a regular guest file by path or writable descriptor.
The raw numbers are 76 and 77 on x86-64, 45 and 46 on arm64. Both
[API 28 Bionic profiles](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r1/libc/SYSCALLS.TXT)
also accept the names with and without the `64` suffix. The signed length
must be nonnegative and fit the file's `write_limit`. Growth reads as zeroes.
Shrinking discards bytes, including when the file is extended again. All open
descriptions retain their offsets, even beyond the new end. A negative length
returns `EINVAL` before looking up the path or descriptor. A read-only
descriptor returns `EINVAL`, a closed descriptor returns `EBADF`, and a
directory path returns `EISDIR`. Exceeding the reserved extent stops with
`unsupported_service` before changing bytes or metadata.

Linux and Android LP64 guests with `linux_files` can also call the
[descriptor synchronization services](https://github.com/torvalds/linux/blob/v6.12/fs/sync.c#L140-L293)
through raw system calls, Bionic `syscall` or named API 28 imports.
Numbers below are x86-64 / arm64.

| Operation | Numbers | Guest result |
| --- | --- | --- |
| `fsync` | 74 / 82 | Success on regular files, memfds and ordinary directories, including read-only opens |
| `fdatasync` | 75 / 83 | Same result as `fsync` |
| `syncfs` | 306 / 267 | Success on supported descriptors, including pipes and event descriptors |
| `sync_file_range` | 277 / 84 | Success on regular files, memfds, directories and live proc files for valid ranges |

Closed, invalid and `O_PATH` descriptors return `EBADF` first.
`sync_file_range(fd, offset, count, flags)` accepts the low three flag
bits. The start and exclusive end must fit nonnegative signed 64-bit
offsets. A zero count extends through EOF. Invalid flags or ranges
return `EINVAL` before the descriptor type check. Pipes, sockets,
eventfd, timerfd and epoll return `ESPIPE` for a valid range and `EINVAL`
for `fsync` or `fdatasync`. These two calls also return `EINVAL` on live
proc files and directories. Standard streams, modeled devices and pidfds
stop with `unsupported_service`.

Guest writes have already updated the snapshot. Synchronization preserves
the cursors, data, allocation and timestamps. There is no host writeback,
durability guarantee or delayed storage error simulation.

LP64 [`fallocate`](https://github.com/torvalds/linux/blob/v6.12/fs/open.c#L231-L324)
works on writable memory files with `track_write_metadata` or on files
created during the workload. It uses the same `write_limit`, virtual clock
and 4 KiB allocation units as tracked writes. It leaves every cursor in
place, even when the file grows. API 28 Bionic guests can also import
`fallocate` or `fallocate64`.

- Mode `0` reserves pages and extends the file as needed.
  `FALLOC_FL_KEEP_SIZE` (`1`) reserves pages without changing the length.
  A fresh reservation contributes to `st_blocks` and remains a hole for
  `SEEK_DATA`. Writing to it or [reserving it again](https://github.com/torvalds/linux/blob/v6.12/mm/shmem.c#L2214-L2231)
  initializes the page. A truncate to the same or a shorter length drops
  complete pages beyond EOF.
- `FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE` (`3`) zeroes the covered
  bytes and releases only fully covered pages, including reservations
  beyond EOF. The length stays unchanged.
- A closed descriptor returns `EBADF`. A negative offset or nonpositive
  length returns `EINVAL`. Signed range overflow returns `EFBIG`. Other
  modes return `EOPNOTSUPP` on tracked writable files. A reservation
  exceeding the explicit limit or a writable file without tracked allocation
  stops with `unsupported_service` before mutation.

The LP64 [file transfer calls](https://github.com/torvalds/linux/blob/v6.12/fs/read_write.c#L1240-L1636)
copy between open regular guest files. Declare a `write_limit` on the output.
Both calls stop before a write beyond that reservation. Successful copies
use the usual sparse allocation and metadata rules. They never open host
paths or move data to a host socket.

- `sendfile(out, in, offset, count)` uses the output cursor and either the
  input cursor or a pointer to a signed 64-bit input offset. An append-only
  output returns `EINVAL`. Overlapping ranges in one file are unsupported.
- `copy_file_range(in, in_offset, out, out_offset, count, 0)` accepts two
  independent offset pointers. Each null pointer selects that description's
  shared cursor. A nonzero flag or overlapping source and destination range
  in the same file returns `EINVAL`. An append-only output returns `EBADF`.
  Different observed device numbers return `EXDEV`.
- A short copy advances the selected positions by the bytes transferred.
  A failed offset store can return `EFAULT` after the data is already visible.
  `copy_file_range` still attempts the other update. `sendfile` also stores
  its explicit input offset on EOF and on errors following a successful fetch.

Without an explicit `track_write_metadata` provider, any write or truncation
invalidates captured stat observations. A later stat
stops rather than returning stale size, block counts or timestamps. The known
filesystem block size remains usable for stdio buffer selection. Mappings
of mutable files remain unmodeled. An explicit
[metadata provider](linux-live-proc.md#metadata-after-regular-file-writes) can
maintain complete size, sparse allocation and virtual timestamps after writes.
Captured stdout/stderr keep their existing bounded output semantics.

**Explicit file lifecycle**

With `linux_kernel.gki` set to `android16-6.12` or `android17-6.18`,
[`fcntl(fd, F_CREATED_QUERY)`](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/fs/fcntl.c)
returns 1 when that open created a regular file under `file_creations`.
Duplicates keep the result, including after an unlink. Opening the same
name again returns 0 even with `O_CREAT`. A path-only handle returns 0.
The command number is 1028 on both LP64 guests. An inherited standard
stream lacks an observed creation history and stops explicitly. See the
[GKI version table](android-gki-kernels.md) for older releases.

Three independent `linux_files` grants enable bounded namespace changes:

| Field | Input and admitted operation |
| --- | --- |
| `file_creations` | Array of `{ "path": "/work/data", "write_limit": 8192, "count": 2 }`. `count` defaults to one; all counts together admit at most 64 future regular-file objects. |
| `file_renames` | `{ "parents": ["/work"], "limit": 2, "replace_existing": true }`. Up to 64 parents and 64 same-directory moves of tracked, single-link files. Omit `replace_existing` to allow moves only to absent names. |
| `file_unlinks` | `{ "parents": ["/work"], "limit": 2 }`. Up to 64 parents and 64 successful removals of names of single-link tracked regular files. |

Each parent needs the [explicit noatime tmpfs directory provider](android-directory-creation.md)
and a realtime clock. Creation and unlink also require a persistent entry in
`directories`. Creation applies the provider's umask and parent setgid group;
it reserves every future object's name and maximum bytes against the common
file budget. A failed operation consumes no grant. A successful creation does
not regain its reservation after unlink or rename, and the original file's
write grant never becomes a grant for a replacement.

Set `linux_files.directory_creation.umask` to the initial creation mask.
With this provider the [Linux `umask` call](https://github.com/torvalds/linux/blob/v6.12/kernel/sys.c#L1803-L1807)
(95 on x86-64, 166 on arm64) returns the previous mask and keeps the low
nine bits of its argument. Android also accepts the
[Bionic API 28 import](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r1/libc/SYSCALLS.TXT#L274)
and `syscall`. All guest threads in one process share the new value.
For example, `umask(0027)` turns a later `0666` file creation into `0640`
and a `0777` directory creation into `0750`. Existing objects keep their
modes. Starting a new process restores the supplied initial mask.
Calling `umask` without the provider stops with `unsupported_service`.

Use [`chmod`, `fchmod` or `fchmodat`](https://github.com/torvalds/linux/blob/v6.12/fs/open.c#L599-L685)
to change the permissions of a tracked tmpfs object. This covers files with
`track_write_metadata`, newly created files, memfds, explicit
`directory_creation` parents and their new subdirectories. The owner can
set the read, write, execute and sticky bits. A different owner gets `EPERM`.
The model uses its fixed user ID and group list without a privilege override.
It clears setgid for a group the user does not belong to. Set-ID modes
on regular files remain unsupported. Executable mode bits on a memfd
with [`F_SEAL_EXEC`](https://github.com/torvalds/linux/blob/v6.12/mm/shmem.c#L1118-L1121)
cannot change.

A successful call updates the object's mode and realtime ctime. Other
timestamps, data, file type and existing open access modes are preserved.
For example, after `fchmod(fd, 0400)` the owner can keep writing through a
previously writable descriptor. A new write open fails with `EACCES`. A
path-based truncate also checks the updated mode. Directory opens check
read permission and descent checks search permission. All file and
directory changes are guest-local. Static observations without the metadata
provider and symlink traversal remain unsupported.

Raw `fchmod` on `O_PATH` returns `EBADF`. Android API 28
[`fchmod`](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r1/libc/bionic/fchmod.cpp#L37-L66)
can retry via a live proc FD link. Enable `dynamic_proc_fds` or `dynamic_proc`
for that path. The [Bionic `fchmodat` wrapper](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r1/libc/bionic/fchmodat.cpp#L36-L62)
with `AT_SYMLINK_NOFOLLOW` uses a temporary path descriptor and returns
`ENOTSUP` for a final symbolic link. Other nonzero wrapper flags fail
with `EINVAL`. The raw three-argument syscall ignores a fourth register.

On kernels with [`fchmodat2`](https://github.com/torvalds/linux/blob/v6.12/fs/open.c#L645-L674),
raw call 452 on x86-64 and arm64 accepts `AT_EMPTY_PATH` and
`AT_SYMLINK_NOFOLLOW`. For example, `fchmodat2(fd, "", 0600, AT_EMPTY_PATH)`
changes the tracked object held by an `O_PATH` descriptor, even after
unlink. This needs no proc FD link. A null pathname pointer gives `EFAULT`.
With no-follow, a final symbolic link gives `EOPNOTSUPP`. Other flag bits
give `EINVAL` before the pathname is read. Bionic `syscall` uses the same
kernel operation. See [GKI availability](android-gki-kernels.md#file-mode-changes).

Tracked files and directories also accept [`utimensat`](https://github.com/torvalds/linux/blob/v6.12/fs/utimes.c#L11-L158)
(x86-64 280, arm64 88). Pass two LP64 timespecs for access and modification
time. `UTIME_OMIT` preserves a field. Two omissions succeed before path,
descriptor or flag checks and leave change time alone. `UTIME_NOW` and a
null time array use clock 0 from `linux_time`. A successful update sets change
time from that same clock. Only the owner can set explicit or mixed times.
Setting both to now also accepts a caller with write permission. At the
[signed 64-bit limits](https://github.com/torvalds/linux/blob/v6.12/fs/inode.c#L2455-L2472)
for seconds, tmpfs clears the nanoseconds.

Android API 28 exposes `utimensat` and [`futimens`](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r1/libc/bionic/futimens.cpp#L30-L32).
The latter uses a null path and zero flags on a regular file or directory
descriptor. For `O_PATH`, use `utimensat(fd, "", times, AT_EMPTY_PATH)`.
Open descriptors keep the original object after rename or unlink. The
`AT_SYMLINK_NOFOLLOW` flag is accepted on ordinary paths. Updating a link's
own timestamps and changes to untracked metadata remain unsupported.

Names bind to stable objects. Rename retains open descriptions, bytes, cursors,
write limits and inode identity. Recreating a retired name assigns a fresh
object and inode. Status, directory enumeration, proc FD links and fdinfo use
the same live namespace. Successful operations update the file and parent
metadata using the supplied clock. Creation of regular files, rename and
unlink require all open descriptions of the parent to have offset zero.
Reading entries advances a shared cursor, and `lseek(fd, 0, SEEK_SET)`
through any duplicate rewinds it. An independent open has its own cursor.
This avoids reassigning directory cookies partway through a listing.
A captured mapping of either file, a cross-directory move, a hard link or
an exhausted grant stops the operation before mutation.

With `file_renames.replace_existing` set to `true`, `rename`, `renameat` and
`renameat2` with zero flags may replace a second tracked file. The
[replaced file](https://github.com/torvalds/linux/blob/v6.12/mm/shmem.c#L3516-L3545)
loses its link but stays accessible on existing descriptors, just as for
unlink. Its write grant stays with it. Replacing a file consumes one
rename and does not require `file_unlinks`. With the same opt-in,
`RENAME_EXCHANGE` (`2`) swaps both names with no loss of links. Either
change updates the parent and both files' change times. Moving a file
onto itself succeeds without using the quota.

For [`renameat2`](https://github.com/torvalds/linux/blob/v6.12/fs/namei.c#L4772-L4849),
`RENAME_NOREPLACE` (`1`) returns `EEXIST` for an existing regular target,
including the source itself. Exchange with an absent target returns
`ENOENT`. Unknown flags and incompatible combinations return `EINVAL`.
Whiteouts remain unsupported. The [Bionic `renameat2` symbol](https://github.com/aosp-mirror/platform_bionic/blob/master/libc/include/stdio.h#L176-L184)
requires API 30. In the API 28 profiles, use a raw call or `syscall`
(x64 number 316, AArch64 number 276) to pass flags.

An [unlink](https://github.com/torvalds/linux/blob/v6.12/mm/shmem.c#L3448-L3464)
removes the directory entry even while the file is open. The old file's link
count becomes zero. Its descriptors and duplicates retain their access modes,
offsets, data, write reservation, inode and declared extended attributes.
A new file at the same name needs a separate creation grant. It cannot see
the old bytes. The [live descriptor links](linux-live-proc.md) display the
last linked name followed by ` (deleted)`. Closing the last descriptor
makes that object unreachable. Its reservation stays charged for the
lifetime of the workload.

Raw x64/AArch64 calls, Bionic `rename`/`renameat` and `unlink`/`unlinkat`, and
variadic `syscall` share this owner. Bionic alone translates negative Linux
results into `-1` and thread errno. Unlink with zero flags also models
missing and non-directory components and shared pathname-import errors
without a mutation grant. Symlink traversal and other unlink flags remain
unsupported.

Open, access, file and filesystem status, readlink, extended attributes,
mkdir, rename and unlink share a component walk. Where the syscall takes a
directory FD, the walk starts there without rechecking ancestors. It visits
each component before applying `.` or `..`, including a final dot, and `..`
at the root stays at the root. For example, `missing/../data` returns
`ENOENT` even when `data` exists, and `file/..` returns `ENOTDIR` for a
regular file. A known search denial returns `EACCES` before inspecting the
next name. For `renameat` and `renameat2` the old parent is checked before the new parent.
See the Linux [pathname walk](https://github.com/torvalds/linux/blob/v6.12/fs/namei.c#L2291)
and [rename lookup](https://github.com/torvalds/linux/blob/v6.12/fs/namei.c#L4784-L4794).

Without its explicit provider, directory creation supports failures already
determined by pathname lookup. Raw x64 `mkdir` (83), x64/ARM64 `mkdirat` (258/34), and Android
`mkdir`/`mkdirat` share the catalogue: a missing parent returns `ENOENT`, a file
ancestor returns `ENOTDIR`, and an existing file or directory returns `EEXIST`.
The final name's `EEXIST` result also applies to a regular file followed by
trailing slashes; directory creation checks the parent separately.
They preserve the catalogue, descriptors and cursors. An absent final name
under an existing directory remains unsupported; mode, umask, write permission
and successful creation have no invented defaults. The boundary follows
[Linux parent and final-component lookup](https://github.com/torvalds/linux/blob/v4.9/fs/namei.c)
and the [API 28 Bionic wrapper](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r1/libc/bionic/mkdir.cpp).

Reads validate the original user range before the page-aligned Linux transfer
cap or EOF, copy only available bytes, and advance by exactly the copied
prefix. A later inaccessible page preserves that prefix; a fault before any
byte returns `EFAULT`. Empty reads and EOF do not probe payload mappings.
A zero-length user range may start exactly at the user limit. After validating
that range, a file position plus the original count above `INT64_MAX` returns
`EINVAL`, including at EOF; neither failure advances the cursor.
Ordinary `SEEK_SET`, `SEEK_CUR` and `SEEK_END` keep a signed 64-bit nonnegative
cursor, permit seeking beyond EOF, and reject negative/overflowing positions
without changing it.

Files using `track_write_metadata` and files created during the workload
also support `SEEK_DATA` and `SEEK_HOLE` through raw `lseek` or Bionic
`lseek` and `lseek64`. They use the same 4 KiB allocation units as
[tracked block counts](linux-live-proc.md#metadata-after-regular-file-writes).
A page containing only zeroes still counts as data if it was written.
Growing a file leaves unallocated pages as holes.
The search includes the requested byte. A data run ending at EOF has an
implicit hole there. A negative start, a start at or past EOF, or no data
remaining for `SEEK_DATA` returns `ENXIO` without moving the shared cursor.
Files without a tracked allocation still stop with `unsupported_service`.
This follows the [Linux shmem seek rules](https://github.com/torvalds/linux/blob/v6.12/mm/shmem.c#L3144-L3162)
and [page-cache search](https://github.com/torvalds/linux/blob/v6.12/mm/filemap.c#L2840-L2898).

Other memory-file semantics follow Linux's [open lifecycle](https://github.com/torvalds/linux/blob/v6.6/fs/open.c),
[read/seek contracts](https://github.com/torvalds/linux/blob/v6.6/fs/read_write.c)
and [AArch64 flags](https://github.com/torvalds/linux/blob/v6.6/arch/arm64/include/uapi/asm/fcntl.h).

File status requires explicit observations. The optional `metadata` object has
exactly these fields; all are required when the object is present:

| Fields | Admitted values |
| --- | --- |
| `device` | Linux encoded unsigned 32-bit device number |
| `inode` | Unsigned 64-bit integer |
| `mode` | `S_IFREG` (32768) plus permission/special bits (0–4095) |
| `link_count`, `uid`, `gid` | Unsigned 32-bit integers |
| `size`, `blocks` | 0–`INT64_MAX`; blocks are 512-byte units |
| `block_size` | 0–`INT32_MAX` |
| `access_time`, `modification_time`, `change_time` | Objects with signed 64-bit `seconds` and `nanoseconds` from 0 to 999999999 |

All observation integers accept decimal strings for their full width. Numeric
JSON values must be integral and within ±(2^53−1), as for `linux_time`. Unknown
fields, missing members and invalid ranges fail before execution. C++ stores
these observations in `LinuxFileOptions::Metadata`, keyed by a path already in
`Files`; a key without file bytes is rejected. For example, this is an explicit
virtual-file observation with nonempty bytes and a reported size of zero:

```json
{"linux_files":{"files":[{"path":"/fixture/virtual","bytes_hex":"616263",
  "metadata":{"device":1,"inode":"18446744073709551615","mode":33060,
    "link_count":1,"uid":1000,"gid":1000,"size":0,"block_size":4096,"blocks":0,
    "access_time":{"seconds":0,"nanoseconds":0},
    "modification_time":{"seconds":0,"nanoseconds":0},
    "change_time":{"seconds":0,"nanoseconds":0}}}]}}
```

These immutable observations do not change access policy or byte-vector read
and seek behavior, and are never inferred from host metadata. Raw `fstat`
(x64 5, AArch64 80), Bionic `fstat`/`fstat64` and variadic `syscall` use the same
descriptor state without advancing its cursor. The ABI structures are 144 bytes
on x64 and 128 bytes on AArch64, with zero `rdev` and padding for regular files.
An invalid descriptor returns `EBADF` before accessing the output. A file
without metadata or a standard stream with unknown identity stops explicitly.
With known metadata, a wholly inaccessible or out-of-range output returns
`EFAULT`. Mixed writable/inaccessible output stops without changing bytes;
architecture-specific partial `copy_to_user` effects are not modeled. This is
the same fixed-copy policy used by Linux clock services. See the Linux
[status conversion](https://github.com/torvalds/linux/blob/v6.6/fs/stat.c),
[AArch64 layout](https://github.com/torvalds/linux/blob/v6.6/include/uapi/asm-generic/stat.h)
and [x64 layout](https://github.com/torvalds/linux/blob/v6.6/arch/x86/include/uapi/asm/stat.h).

`newfstatat` (x64 262, AArch64 79), Bionic `fstatat`/`fstatat64` and variadic
`syscall` query those same observations. Absolute paths in the supported form ignore dirfd;
missing entries return `ENOENT`, and traversal through a regular file returns
`ENOTDIR`. `AT_SYMLINK_NOFOLLOW` and `AT_NO_AUTOMOUNT` are accepted for supported
regular-file queries; link metadata, link traversal and automount behavior
remain unmodeled. A non-NULL empty pathname
with `AT_EMPTY_PATH` queries an existing descriptor without changing its cursor;
without that flag it returns `ENOENT`. Closed descriptors return `EBADF`.
The directory and flags arguments use their low 32 bits. Invalid flag bits
return `EINVAL` before path errors; the complete pathname is imported before
status output, so input and output may overlap.

The raw x86-64 `stat` (4) and `lstat` (6) entries share the same pathname
and metadata checks. `statx` (332 on x86-64, 291 on arm64) and Bionic's
variadic `syscall` can query them in the [256-byte statx layout](https://github.com/torvalds/linux/blob/v6.12/include/uapi/linux/stat.h).
Both guests receive `STATX_BASIC_STATS` with separate device major and
minor numbers. An empty request mask still returns these fields. The
attribute mask, birth time, mount identity, alignment fields and padding
stay zero. Requesting an extra field does not create an observation.
`STATX__RESERVED` and conflicting synchronization modes give `EINVAL`.
`AT_STATX_DONT_SYNC` uses the captured values. A forced refresh stops as
unsupported. See [GKI descriptor status](android-gki-kernels.md#descriptor-status-and-presence)
for the release-specific handling of a null path.

`faccessat2` (439 on both guests) uses the same existence and permission checks.
It accepts `AT_EACCESS`, `AT_SYMLINK_NOFOLLOW` and `AT_EMPTY_PATH` on
supported targets. Real and effective IDs coincide. An empty string with
`AT_EMPTY_PATH` checks the object held by the descriptor, including
`O_PATH`, even after a rename or unlink. With `AT_FDCWD` it checks the
working directory. Both interfaces use the process's declared file namespace.

Directory queries require explicit directory metadata. A directory that is
known only as a path prefix has no observed attributes. With `AT_EMPTY_PATH`
and an empty string, `AT_FDCWD` selects the declared working directory and
requires its metadata. A live descriptor selects its object. `newfstatat`
stops on synchronization flags. A NULL pointer uses the selected GKI
release's [status rules](https://github.com/torvalds/linux/blob/v6.12/fs/stat.c#L491-L524).
Path queries use the same fixed-copy policy and explicit metadata requirement
as descriptor queries. Contracts were checked against Linux
[v4.9](https://github.com/torvalds/linux/blob/v4.9/fs/stat.c) and
[v6.12](https://github.com/torvalds/linux/blob/v6.12/fs/stat.c), and the LP64
[Bionic service aliases](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r1/libc/SYSCALLS.TXT).

`statfs` (x64 137, AArch64 43) and `fstatfs` (x64 138, AArch64 44)
resolve names and descriptors in that same explicit catalogue. Path imports
preserve `EFAULT` and `ENAMETOOLONG`; missing names return `ENOENT`, and a regular
file used as a directory returns `ENOTDIR`. Closed or unknown descriptors return
`EBADF`, using the low 32 bits of the descriptor argument. These errors precede
output access and leave every output byte unchanged. Queries of existing files,
implicit directories, root or live standard streams remain unsupported because
file metadata does not provide filesystem observations. No successful filesystem
status or mount information is inferred. Bionic `statfs`/`statfs64`,
`fstatfs`/`fstatfs64` and variadic `syscall` share these error paths and the usual
errno conversion. See Linux's [filesystem query order](https://github.com/torvalds/linux/blob/v4.9/fs/statfs.c)
and the [API 28 LP64 wrappers](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r61/libc/bionic/statvfs.cpp).

<!-- i18n-section: windows-pe64 -->

## Windows PE64 profile

`windows-pe64-v1` supports bounded Windows x64/ARM64 console processes with PEB/TEB, static and dynamic TLS, `DllMain`, named Win32 APIs and explicit acyclic DLL graphs. Guest modules support named/ordinal code and data imports, DIR64 rebasing, forwarded exports and actual loader-list identities. `LoadLibraryA` / `LoadLibraryW`, `FreeLibrary` and `GetProcAddress` use the configured module catalogue. CRT/GUI, ARM64 frame-based user SEH, threads and general Windows application compatibility remain unfinished; native ARM64 KVM/WHP evidence is still pending.

`WindowsProcessTime.cpp` owns host-backed `GetSystemTimeAsFileTime`, `GetTickCount`, `QueryPerformanceCounter`, `QueryPerformanceFrequency` and `ZwDelayExecution`. FILETIME uses 100 ns units from 1601; the performance counter uses a monotonic clock and its reported 10 MHz frequency, while tick count wraps at 32 bits in milliseconds. Nonalertable relative delays up to 500 ms and a zero interval complete; alertable, positive absolute and longer delays stop explicitly without shortened waits or a successful result. These services preserve LastError and use the same model across CPU backends. `ZwDelayExecution` reads only the low 8 bits of `BOOLEAN`; unused argument-register bits do not change the wait policy.

[Windows x64 ABI](https://learn.microsoft.com/cpp/build/x64-calling-convention), [QueryPerformanceFrequency](https://learn.microsoft.com/windows/win32/api/profileapi/nf-profileapi-queryperformancefrequency), [FILETIME](https://learn.microsoft.com/windows/win32/api/minwinbase/ns-minwinbase-filetime).

Windows virtual memory adds `VirtualAlloc`, `VirtualFree`, `VirtualProtect`, `VirtualQuery` and current-process `FlushInstructionCache`. The OS layer owns reservations; `AddressSpace` remains the authority for committed pages, permissions and backing. Tests cover dynamic code rewriting, access faults and memory-budget reuse.

`WriteProcessMemory` follows the observed x64/ARM64 committed-page contract for current-process writes up to 4 KiB. It preserves each region's protection, copied prefixes, byte counts and LastError, including `ERROR_NOACCESS`, `ERROR_PARTIAL_COPY` and RX-prefix success. `WindowsMemoryWriteTests.cpp` checks all 25 protection pairs; `check_windows_memory_write.py` verifies the same original executable on native Windows CI. Uncommitted destinations remain explicitly unsupported.

Private allocations support `MEM_RESERVE`, `MEM_COMMIT`, `MEM_DECOMMIT`, `MEM_RELEASE` and `MEM_TOP_DOWN`, with 64 KiB reservation alignment and 4 KiB pages. Reserve-only regions consume no guest RAM. Recommit preserves bytes and updates protection; decommit returns individual page backing. Whole-range validation and staged allocation prevent partial changes on ordinary allocation/protection failures. Query returns the 48-byte x64/ARM64 memory-information layout and coalesces forward within one allocation. The initial image, environment, heap arena, API gates and stack margins participate in placement. Stack allocation identity agrees with TEB. If a successful `VirtualProtect` makes its old-protection output read-only, the new protection remains installed, the output bytes stay unchanged, and the call still succeeds. An uncommitted-range protection failure returns `ERROR_INVALID_ADDRESS`, writes `PAGE_NOACCESS` to the old-protection output and leaves page permissions unchanged.

Supported protections are `PAGE_NOACCESS`, `PAGE_READONLY`, `PAGE_READWRITE`, `PAGE_EXECUTE_READ` and `PAGE_EXECUTE_READWRITE`. Guard pages, execute-only and copy-on-write policies, cache modifiers, large pages, reset/write-watch/placeholders and modification of model-owned runtime mappings remain explicit unsupported operations. Only private virtual allocations can be decommitted or released.

[VirtualAlloc](https://learn.microsoft.com/windows/win32/api/memoryapi/nf-memoryapi-virtualalloc), [VirtualFree](https://learn.microsoft.com/windows/win32/api/memoryapi/nf-memoryapi-virtualfree), [VirtualProtect](https://learn.microsoft.com/windows/win32/api/memoryapi/nf-memoryapi-virtualprotect), [VirtualQuery](https://learn.microsoft.com/windows/win32/api/memoryapi/nf-memoryapi-virtualquery), [MEMORY_BASIC_INFORMATION](https://learn.microsoft.com/windows/win32/api/winnt/ns-winnt-memory_basic_information).

```bash
neverd emulate guest.exe --profile=windows-pe64-v1 \
  --options='{"backend":"auto","arguments":["guest.exe","argument"],"environment":["MODE=test"]}'
```

The single-thread profile keeps the PE32+ EXE at its preferred base and admits explicitly supplied DLLs with optional entry points and static TLS. `WindowsProcessOptions::Modules`, or JSON `windows.modules`, supplies up to 64 guest basenames and host input paths through `name` and `path`; there is no host DLL search or execution. ASCII names compare without case; duplicate names and overrides of modeled system providers fail. Only reachable files are read. Named/ordinal function and data imports bind to actual mapped exports; holes, missing symbols, cycles, bound/delay imports and unsupported load configuration/CFG fail explicitly. DIR64 records rebase colliding movable DLLs; fixed collisions and relocation writes into linker metadata fail before publishing the affected image.

`readPEProgramExports` owns original export identities and bounded metadata footprints. `WindowsProcessModules` owns the guest graph and one exact provider/name API gate per process. `VirtualMemory` reserves every image before mapping; `AddressSpace` owns pages and permissions. PEB/LDR lists contain real images, with loader registration order in the initialization list. Registration and dependency-based attach order are tracked separately. `GetModuleHandleW` accepts NULL or ASCII basenames, compares without case, and appends `.dll` when no extension is supplied; paths, non-ASCII lookup and trailing-dot rules remain unsupported. Missing names return error 126; success preserves LastError. API models are not installed system DLLs.

Input-file bytes and aggregate image extents each share `memory_limit`; runtime mappings also consume the image budget. Preparation shares a 65,536-record and 64 MiB metadata-read allowance, bounded names and the workload deadline. Blocking host I/O has no hard time guarantee. The original EXE→DLL→DLL fixture checks rebased pointers, ordinal calls, shared data, API pointer identity, `MEM_IMAGE`, loader lists and executable TLS attach/detach. `NeverDWindowsProcessTests` owns these checks and the direct native Windows oracle; `NeverDPEProgramExportsTests` checks malformed metadata and work accounting, and `NeverDProcessPublicTests` checks C ABI/CLI catalogue parity. Unavailable transports are explicit skips.

`WindowsProcessLifetime` runs dependency DLL TLS callbacks then `DllMain`, followed by EXE TLS and entry, on one CPU under the same execution budget. Each module gets an independent TLS index and aligned block copied from the relocated, linked image within a shared 64 KiB arena. TLS reserved arguments are zero; startup/process-detach `DllMain` receives an opaque non-null value. Explicit process exit detaches successfully initialized DLLs in reverse loader-list order, then EXE TLS, even if EXE initialization had not run. Startup `DllMain(FALSE)` exits with `0xc0000142` without detach notifications. Faults and exhausted budgets do not invent cleanup. Returning from the PE entry with guest DLLs requires unsupported thread termination and stops explicitly. Nonzero `SizeOfZeroFill` remains unsupported; zero-initialized bytes in the actual TLS template are supported. DLLs without entry points receive TLS attach but no process-detach notifications.

`WindowsProcessExports` resolves static imports and `GetProcAddress` through the same named/ordinal identities, including code, data, aliases and chained forwarders. Only demanded startup forwarders add catalogue modules and initialization dependencies; unused forwarders do not load files. Export names are case sensitive; a missing name returns NULL/error 127, a direct missing ordinal (including a hole) returns NULL/error 182, and a null query argument returns error 87, while success preserves LastError. Unknown module handles remain unsupported. Exact provider/name API gates are reserved once from the bounded registry. Resolution checks every queried image’s live PE headers and export metadata, rejects changes or unreadable bytes, limits chains to 64 entries, and shares remaining preparation metadata credits and the workload deadline. A forwarder targeting a hole returns the target image base and preserves LastError; forwarding to ordinal zero returns error 87. The returned base is a data address, not permission to execute image headers. Runtime forwarders can load configured catalogue modules and complete initialization before returning a lookup result. Live export-table rewriting remains unsupported.

`WindowsProcessLoader` loads ASCII DLL basenames from `windows.modules` and owns explicit references, shared dependencies and startup retention. Repeated forwarded queries do not acquire extra references. Catalogue slots carry a new resident generation on reload. TLS and `DllMain` execute on the same CPU below suspended API frames; restoring registers preserves guest writes and uses the live return slot. Dynamic attach/detach reserved pointers are zero. Failed attach during explicit loading returns error 1114 after cleanup, retaining successful independent nested loads. Unload releases image mappings and TLS; reload restores original image contents. Loader-list or TLS-pointer changes outside the model fail explicitly. File, image and metadata work credits remain cumulative across failures and reloads. System providers use their mapped PE bases as module handles. Filesystem search, non-ASCII paths, `LoadLibraryEx` flags, cyclic imports and reentrant transitions of an already initializing or unloading module remain unsupported.

A DLL supplied as the process input uses `WindowsLibraryHost.cpp`: a modeled PE EXE executes `LoadLibraryA` → `FreeLibrary` → `ExitProcess` on the same guest CPU. The input consumes one of the 64 catalogue slots, retains its basename, and shares preparation and execution budgets with the host and dependencies. `GetModuleHandle(NULL)` identifies the host; `GetModuleFileNameA` accepts resident module handles. Self-file opens still access only the explicit input file. Failed attach follows ordinary error 1114 and cleanup; no export signature is guessed.

`GetEnvironmentVariableW`, `SetEnvironmentVariableW`, `GetEnvironmentStringsW`, `FreeEnvironmentStringsW`, `ExpandEnvironmentStringsW` share the live guest environment block in PEB process parameters. Names are ASCII and case insensitive; values are UTF-16. Updates validate inputs, capacity and writable memory before publication. Snapshots remain independent after changes and release their guest backing on free. The block has a 64 KiB model limit; strings and expansions are bounded and check the workload deadline. Unknown pointer ownership, malformed blocks, ANSI code pages and overlapping expansion buffers remain unsupported. `WindowsEnvironmentTests.cpp` compares original x64/ARM64 fixtures across available backends and requires an independent native Windows oracle in CI.

`WindowsProcessHeap` now owns allocation, [`HeapReAlloc`](https://learn.microsoft.com/en-us/windows/win32/api/heapapi/nf-heapapi-heaprealloc), free and size queries in one process heap. Resizing preserves the retained bytes; `HEAP_ZERO_MEMORY` clears newly exposed bytes, and `HEAP_REALLOC_IN_PLACE_ONLY` forbids movement. Failed resizing preserves the old block and returns NULL with `ERROR_NOT_ENOUGH_MEMORY` (8), matching the native observations. Separate page backing lets shrink/free return capacity, while staged growth and bounded copies observe the workload deadline. Custom heaps, exception-generating flags, unknown ownership and inaccessible copy/zero spans stop explicitly. `WindowsHeapTests.cpp` covers both ISAs, forced movement, budget reuse and failure atomicity; CI also runs the original EXE against native Windows.

`windows.peb_version` explicitly supplies the PEB `major`, `minor`, `build` and `platform` fields. All four unsigned integer fields are required; `build` is 16 bits and the other fields are 32 bits. Omission preserves the profile’s zero-filled version fields. `WindowsProcessEnvironment` owns their initialization on x64 and ARM64. This input does not choose native service numbers or certify compatibility with that Windows release. Capture and native replay must agree on any environment bytes on which retained code depends.

`WindowsSystemModules` builds bounded PE64 model images for `ntdll.dll`, `kernelbase.dll` and `kernel32.dll` on both ISAs. Their mapped bases are shared by ASCII `GetModuleHandleA` / [`GetModuleHandleW`](https://learn.microsoft.com/en-us/windows/win32/api/libloaderapi/nf-libloaderapi-getmodulehandlew), `LoadLibraryA` / `LoadLibraryW` and [`GetProcAddress`](https://learn.microsoft.com/en-us/windows/win32/api/libloaderapi/nf-libloaderapi-getprocaddress); PEB/LDR and `MEM_IMAGE` describe those same images. Static imports, named queries and guest forwarders use the same API gates and export resolver. Providers stay pinned, have no guest initialization callbacks and do not prevent entry return after ordinary guest DLLs unload. Changed headers or export metadata stop lookup. Unknown system export names and nonzero system ordinal queries stop explicitly; case-only mismatches of modeled names and empty names return error 127, while a null query returns 87. Generated bytes and addresses are model policy; Windows DLL version layouts, native ordinals and cross-provider aliases are not reconstructed. `WindowsSystemTests.cpp` compares original x64/ARM64 executables with native Windows, including eight independent initial-thread returns.

`WindowsProcessExceptions` implements `AddVectoredExceptionHandler`, `RemoveVectoredExceptionHandler` and `RaiseException` on one CPU with the process budget. Ordered handlers may register or remove handlers, raise nested exceptions, call modeled APIs, load DLLs and exit the process. x64/ARM64 data-access violations and x64 integer divide faults can resume after validated guest edits to `CONTEXT`; general registers, SIMD and supported FP state are preserved. Software exceptions resume through a real return instruction in the modeled provider. The model bounds registrations to 128 retained entries and nesting to 16 frames. Invalid dispositions, changed exception pointers, unsupported context fields and exhausted bounds fail explicitly. ARM64 frame-based SEH/unwinding, debugger delivery and execute/guard faults remain unsupported. `WindowsExceptionTests.cpp` compares original EXE/DLL scenarios against native Windows; native ARM64 KVM/WHP evidence remains pending. [AddVectoredExceptionHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-addvectoredexceptionhandler), [RemoveVectoredExceptionHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-removevectoredexceptionhandler), [RaiseException](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-raiseexception), [CONTEXT x64](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-context), [ARM64_NT_CONTEXT](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-arm64_nt_context). Software exception records carry `EXCEPTION_SOFTWARE_ORIGINATE` (`0x80`), independently of the caller’s noncontinuable flag; the original Windows executable checks the exact software and hardware flag values. [EXCEPTION_RECORD](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-exception_record).

`WindowsProcessContext` retains each dispatch frame’s origin. Admitted x64 data-access and divide faults expose RF (`0x10000`) in `CONTEXT.EFlags`; `RaiseException`, including software access-violation codes, retains the current context. The origin survives VEH/VCH and SEH search/unwind. Valid continuation restores logical CPU flags without RF; guest edits to RF are rejected before state publication. This bounded profile does not model instruction breakpoints or guest-controlled RF. `WindowsExceptionTests.cpp` checks saved records, restoration and unchanged CPU/RAM on rejection.

Windows ring3 maps checked x64 `operand_alignment` faults to `STATUS_ACCESS_VIOLATION` with parameters `[read, UINT64_MAX]`, including stores, following independent native observations. The CPU layer supplies the cause; Windows does not guess it from vector 13 or decode the instruction again. `WindowsAlignmentProcessTests.cpp` runs original PE instructions across 72 fault scenarios and 9 address-repair retries (`72 + 9`), checking PC, RF, XMM state and RAM. Unclassified or inconsistent faults remain rejected. Process and driver fault reports preserve nullable `cause` and hexadecimal `error_code`; absence stays distinct from zero. This delivery applies to the checked x64 user profile.

`AddVectoredContinueHandler` and `RemoveVectoredContinueHandler` maintain a separate ordered list, sharing the 128 retained registration limit with exception handlers. Continue callbacks run after a vectored exception handler accepts continuation; they see the same mutable exception record and `CONTEXT`. Final context validation happens after these callbacks, including nested exceptions and DLL notifications. Handles cannot be removed through the other handler family. `WindowsContinuationTests.cpp` compares original executables for ordering, short-circuiting, mutation, context repair, nested dispatch, loader callbacks and process exit against native Windows. The tested Windows x64 vectored path permits continuation with `EXCEPTION_NONCONTINUABLE` set; this does not establish frame-based SEH behavior. Native ARM64 execution remains unverified. [AddVectoredContinueHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-addvectoredcontinuehandler), [RemoveVectoredContinueHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-removevectoredcontinuehandler).

`RtlCaptureContext` is available through `kernel32.dll` and `ntdll.dll` for x64 and ARM64. Shared `WindowsProcessContext` and `IntegerABI` record the caller’s PC/SP without changing CPU state or LastError. Native Windows observations establish x64 flags `0x10000f`, preservation of untouched home/debug/vector storage, and the legacy 32-bit x87 address fields; ARM64 records PC from LR and clears the saved X0/LR. Register values, SIMD and FP controls come from the guest; x64 selectors and the MXCSR capability mask follow the configured guest CPU. Invalid, unaligned or partly inaccessible destination records fail before publication. `WindowsContextTests.cpp` covers direct imports, provider lookup, VEH callbacks, cross-page output and failure atomicity. `scripts/check_windows_context.py` runs the original executable on Windows x64 and ARM64, with a separate native nonempty-x87 oracle. These ARM64 API observations do not establish native KVM/WHP execution. Context restore, stack walking and dynamic function tables remain separate work. `WindowsProcessServices.def` declares exact module restrictions: the modeled `kernelbase.dll` lookup returns `ERROR_PROC_NOT_FOUND` (127), matching native observations rather than creating an extra export. [RtlCaptureContext](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtlcapturecontext).

`WindowsProcessSEH` uses shared `X64SEH` in `os/windows/exception/` (`NeverDEmulationWindowsException`, available without drivers) for x64 `__C_specific_handler` and UNWIND_INFO V1. After VEH search it supports filters, finally callbacks, nonlocal handler transfer, nested/collided dispatch and rebased EXE/DLL frames, preserving nonvolatile GPR/XMM state. Filter continuation runs VCH with the same `CONTEXT`. `WindowsSEHTests.cpp` compares 23 original scenarios with native Windows; KVM/WHP/Unicorn share these semantics. Dispatch rechecks image generations, headers, unwind/scope bytes, personality code regions and IAT bindings under the process budget. Changed metadata or unloaded retained images fail explicitly. ARM64 frame SEH, C++ EH, dynamic function tables, general RtlUnwind/NtContinue, and unwinding across loader/VEH/VCH callback boundaries remain unsupported.

For `EXCEPTION_NONCONTINUABLE`, an x64 filter returning `EXCEPTION_CONTINUE_EXECUTION` dispatches `STATUS_NONCONTINUABLE_EXCEPTION` (`0xc0000025`, flags `0x81`, null linked record) with a fresh context. VEH runs again before search restarts on the retained logical stack, preserving finally order and EXE/DLL frame identity under the same depth and execution budgets. The 23 native scenarios include 21 successful executions and two terminations: accepting this secondary exception in VEH/VCH remains unhandled even after restoring the original `CONTEXT`. The model reports that outcome as a runtime failure. Software exception addresses equal their saved PC; internal dispatcher addresses and register layout are model policy. [Windows x64 CI](https://github.com/NeverSight/NeverD/actions/runs/37141166235).

Before dynamic detach callbacks, the module leaves the initialization list while its mapping, name lookup and load/memory list membership remain available. Entry-return oracles observe the initial thread independently of system worker threads.

`WindowsDynamicTests.cpp` compares original x64/ARM64 DLLs and EXEs with independent native Windows observations: reference counts, shared dependencies, nested loading, failed attach cleanup, forwarded lookup, process exit, no-entry DLLs and fresh TLS on reload. Additional regressions reject modified loader metadata and stale code pointers, preserve cumulative preparation budgets and keep interrupted API results incomplete. Windows CI requires the native oracle and WHP cases; cross-compilation and Unicorn ARM64 do not establish native ARM64 execution.

A missing library anywhere in a `GetProcAddress` forwarder chain returns error 127; an explicit `LoadLibrary` of a missing catalogue module returns 126. The native oracle and each available backend assert all 41 declared loader scenarios; return after unloading every DLL is observed 16 times per DLL variant on Windows. Failed initialization in a `GetProcAddress` forwarder also returns 127 after cleanup. Process-detach callbacks preserve the exiting caller’s stack contents.

`WindowsExportTests.cpp` uses original x64/ARM64 DLLs and an EXE to check forwarded code/data/ordinal calls, aliases, initializer queries, rebasing, case-sensitive misses, LastError, cyclic and nonresident targets, invalid pointers and metadata changes after successful queries. The same EXE has an independent native Windows oracle; WHP cases are mandatory in native CI. C ABI/CLI tests compare complete reports. Native ARM64 hardware evidence remains pending. Variants with and without EXE exports cover both dependency graphs, PEB-list order, detach order and name/ordinal/null error codes.

`WindowsLifetimeTests.cpp` compares frozen traces with independent native Windows processes and KVM/WHP/Unicorn execution: normal exit, entry return, both DLL initialization failures, four early exits and DLLs without entry points. It separately checks callback faults, shared budgets, relocated TLS fields and aggregate TLS capacity. The native entry-return probe retains the initial thread handle and checks its exit code and exact thread/process notification sequence in 64 repetitions. Remaining child threads are terminated after observation; their process exit is not treated as the entry return value.

```json
{"windows":{"modules":[{"name":"middle.dll","path":"inputs/middle.dll"},{"name":"leaf.dll","path":"inputs/leaf.dll"}]}}
```

GS on x64 and x18 on ARM64 point to TEB. Supported state includes stack bounds, self pointer, PID/TID, PEB, process parameters, LastError and TLS. Inputs are strict UTF-8 converted to UTF-16; argv is quoted for Microsoft CRT parsing. Environment names are ASCII, case-insensitive duplicates are rejected, values may be Unicode, and the sorted environment is double-NUL terminated. No host environment or filesystem is inherited. Static TLS copies its template, zeroes BSS and writes a 32-bit index; dynamic TLS uses separate TEB slots. Attach and detach read live callback arrays in order, with all instructions and named calls sharing one deadline and resource account. Normal process exit runs detach callbacks. Entry return is supported only with no resident guest DLLs; a second `ExitProcess` during process-exit cleanup remains unsupported.

The exact API inventory is `WindowsProcessServices.def`: `ExitProcess`, `RtlExitUserProcess`, standard-output handles and synchronous `WriteFile`, LastError, process/thread identifiers and pseudo-handles, `GetCommandLineW` / `HeapReAlloc`, process heap allocation/free/size, dynamic TLS and `LoadLibraryA` / `LoadLibraryW` / `FreeLibrary` / `GetModuleHandleA` / `GetModuleHandleW` / `GetProcAddress`. Provider names are restricted to `kernel32.dll`, `kernelbase.dll` and `ntdll.dll` with exact export identity. Direct syscalls and forged callback gates cannot select API models. Heap backing is owned by the process and reclaimed on free. Writes capture binary bytes; Win32 argument errors remain distinct from unsupported asynchronous I/O or user exception dispatch. Pointer aliasing observes the initial completion-count write and the live call-return slot.

The `windows.native_calls` report preserves module/function names, declared scalar arguments and nullable result bits. It does not invent native NT syscall numbers. `NeverDWindowsProcessTests` covers real x64/ARM64 PE startup, compiler TLS, live callback changes, heap/LastError, aliasing, invalid metadata, privilege faults and limits across available backends. `NeverDProcessPublicTests` checks the same PE through CLI/C ABI. Native Windows CI runs the original EXE as an independent behavioral oracle and requires WHP cases; native ARM64 runtime evidence still requires a suitable machine.

`WriteFile` with a nonempty unreadable input buffer returns `ERROR_INVALID_USER_BUFFER` (1784), zeros the completion count and publishes no bytes.

`windows.defer_unmodeled` loads an image whose loader facts the model does not implement and stops only if execution depends on one. Exports outside the API inventory and modules outside the catalogue bind to opaque entries: each identity resolves to one address, and executing it stops as `unsupported_service` naming `module!export`. Directories the model does not interpret stay uninterpreted, metadata the file does not back is not read at load, and frame-based exception dispatch through such an image stops. `observeProcess` adds a `ProcessObserver` that reads the stopped process at its start and at each execution watch; it cannot change guest state, and ending the run reports `observer`. [Unpacking](unpack.md) is built on both.

[PE/COFF](https://learn.microsoft.com/windows/win32/debug/pe-format), [ARM64 ABI](https://learn.microsoft.com/cpp/build/arm64-windows-abi-conventions), [WriteFile](https://learn.microsoft.com/windows/win32/api/fileapi/nf-fileapi-writefile), [TLS](https://learn.microsoft.com/windows/win32/api/processthreadsapi/nf-processthreadsapi-tlsgetvalue), [Wine 10.0 loader](https://github.com/wine-mirror/wine/blob/wine-10.0/dlls/ntdll/loader.c). [GetProcAddress](https://learn.microsoft.com/windows/win32/api/libloaderapi/nf-libloaderapi-getprocaddress).

<!-- i18n-section: verification -->

## Verification

```bash
cmake --build build-cpu --target NeverDLinuxProcessTests NeverDExecutionSessionTests NeverDX64MemoryUpdateTests NeverDThreadPointerTests --parallel 4
ctest --test-dir build-cpu -L '^NeverD(LinuxProcess|ExecutionSession|X64MemoryUpdate|ThreadPointer)Tests$' --output-on-failure
# In a shared-library/CLI build:
cmake --build build-cpu --target NeverDProcessPublicTests --parallel 4
ctest --test-dir build-cpu -L '^NeverDProcessPublicTests$' --output-on-failure
```

Tests compile original freestanding ELF entry assembly and C for both ISAs.
They exercise data/BSS, actual startup metadata, syscall errors, binary output,
permission faults, partial writes, unsupported services and budget preservation
across quanta. Local-exec TLS fixtures initialize independent aligned blocks,
zero TLS BSS, install thread pointers and check preserved values across switches.
On x64 they also verify `arch_prctl` errors without losing the previous base.
Backend cells report unavailable transports as skips. The public
suite traverses the shared C ABI and CLI and checks report/exit-code agreement.
The static PIE fixtures check relocated auxiliary values and raw zero RELA
slots before performing their own data/function-pointer relocations. Mapping
tests separately retain analysis fixups when that byte source is selected;
dynamic-table tests cover sections being absent and malformed/dependent input.
Anonymous-memory fixtures execute allocation, protection, holes, remapping,
heap growth/shrink and handled syscall errors on both ISAs. Separate actual
guest stores fault after ordinary and partial protection changes. The x64
fixture also rewrites code between RW and RX transitions and calls both
versions at the same address. The same x64 ELF runs natively on Linux as an
independent result/fault oracle. Pure memory tests cover budget exhaustion,
reclamation and authoritative mapping snapshots without retaining RAM.
Cross-compilation and Unicorn ARM64 results are not native ARM64 KVM/WHP evidence.

Android `atoi`, `atol` and `atoll` accept bounded C-locale decimal prefixes,
including leading whitespace and one sign. The first nondigit ends the scan;
representable 32-bit/64-bit results preserve errno. Out-of-range results stop
explicitly without choosing libc-specific wrapping or saturation. This subset
follows [C11 section 7.22.1.2](https://www.open-std.org/jtc1/sc22/wg14/www/docs/n1570.pdf);
it does not add general `strtol` bases, end pointers or locale mutation.

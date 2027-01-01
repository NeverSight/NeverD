# Android native emulation

`android-aarch64-api28-v1` and `android-x86_64-api28-v1` run one native
function in a matching Android 9 / API 28 shared library. They share the
execution session, address space, Bionic models and Linux syscall owner.
The arm64 profile uses AAPCS64. The x86-64 profile uses System V AMD64.
JNI, Java library calls and DEX images require the arm64 profile. This is a bounded native analysis
environment, with explicit inputs and observable failures. It does not boot an
Android system or supply arbitrary system-service peers, a general filesystem,
or a host network. Managed execution, JNI, Binder and standard signal delivery
have explicit bounded models described below. It never calls host functions
to satisfy a guest import.

Build with `NEVERD_ENABLE_CPU_EMULATION=ON`. The host transport is selected
independently of the guest profile; `unicorn` works without an Android device.

```sh
neverd emulate example.so --profile=android-aarch64-api28-v1 --options='{
  "backend": "unicorn",
  "instruction_limit": 100000,
  "event_limit": 10000,
  "android": {
    "entry_symbol": "inspect_buffer",
    "arguments": ["0x20000000", 4],
    "properties": {"test.device": "sample"},
    "memory": [{"address": "0x20000000", "size": 4096,
                "bytes_hex": "01020304"}],
    "read_memory": [{"address": "0x20000000", "size": 16}],
    "trace_limit": 4096
  }
}'
```

The same request works with `neverd_emulate_process_json` and the Python
`emulate_process` wrapper. C++ callers use `ProcessOptions::Android` and
`emulateProcess` with `ProcessProfile::AndroidNativeAArch64` or
`ProcessProfile::AndroidNativeX64`. When decoding a request in C++, pass
the selected profile to `processOptionsFromJSON` so the register names
and instruction alignment match the library. The one-argument decoder
retains arm64 Android defaults.

## Native input contract

Choose exactly one `entry_symbol` (a defined dynamic function symbol) or
`entry_address` (a **link-time virtual address**, before `load_bias`). The
load bias defaults to `0x40000000`; it must satisfy the ELF load alignment.
Addresses and scalar arguments accept unsigned JSON integers or decimal/`0x`
strings. Results use hexadecimal strings without a prefix, like Linux reports.

Entry arguments are non-variadic 64-bit scalar values. `IntegerABI` places
arguments beyond x0–x7 on arm64 or rdi, rsi, rdx, rcx, r8 and r9 on x86-64
on the guest stack. A System V call keeps its return PC at `[rsp]` and
the seventh argument at `[rsp+8]`. Bionic LP64 TLS uses `TPIDR_EL0` or
`FS.base` with errno at offset 16 and the stack guard at offset 40. Floating-point arguments,
aggregates, and variadic classification are not inferred. Callers explicitly
supply extension of narrow values. Top-level Linux `arguments` and
`environment` are invalid for this profile.

Memory regions are explicit page-aligned address/size pairs. Initial
`bytes_hex` are followed by zeros. They are readable/writable; `executable`
defaults to false. Overlaps and reserved runtime addresses are rejected.
`read_memory` snapshots must fit the output budget and, by default, initially
readable memory. Each read can explicitly set `require_mapped_at_entry: false`
to observe memory allocated during the workload. The setting only defers the
mapping check; it does not create memory, retain freed mappings, or change guest
allocation and execution. Size, overflow and output-budget checks still apply
before execution, and the complete range must be readable at the final stop.
A snapshot that is unmapped or unreadable then fails explicitly. Terminal CPU
or model faults do not trigger snapshots. No host addresses are exposed as guest
memory.
If a final read fails after earlier reads completed, those earlier snapshots
remain in the report alongside the failure.

```json
{"address":"0x24000000","size":64,"require_mapped_at_entry":false}
```

For input larger than the 64 KiB options JSON limit, supply `path` instead of
`bytes_hex` in a `memory` region. C++ callers set `NativeMemoryRegion::File`.
The path names an explicit regular file on the caller's host; relative paths
use the caller's working directory and JSON paths are UTF-8. The complete file
must fit the region. Preparation copies its bytes into already budgeted guest
memory and leaves the remaining bytes zero. Guest writes never modify the
file, and another workload reads its current contents again.

```json
{"address":"0x20000000","size":131072,"path":"input.bin"}
```

`path` and `bytes_hex` are mutually exclusive, including empty `bytes_hex`.
Missing files, non-regular files, oversized files and detected size changes
during copying fail before CPU execution. Keep the input stable while it is
read; copying is not an atomic filesystem snapshot. The region shares the
image/stack memory limit, and bounded reads check the preparation deadline.
Blocking host filesystem I/O itself has no hard deadline guarantee. This
explicit preparation input does not expose host files through guest APIs.

By default, DT_INIT and DT_INIT_ARRAY constructors execute in order before the
selected function, with an explicit empty argc/argv/envp. All calls share the
same instruction, event and deadline budget. `initialize: false` explicitly
requests analysis of an **uninitialized** library; the report records this
choice. A normal function return has `stop_reason: "returned"`, a
`return_value`, and CLI status 0 regardless of its integer return value.
In the default single-thread mode, raw Linux `exit`/`exit_group` retain
process-exit semantics. With guest threads enabled, `exit` ends the current
thread and `exit_group` ends the workload. Destructors are not run when the
observation ends at the selected function's return. The libc
`exit` import and automatic FINI-array execution remain unsupported.

### Execution observations

The process probe writes trace records directly to its JSON output file.
C++ callers can use `writeProcessResultJSON` with an LLVM output stream or
`processResultJSON` to obtain the same bytes as a string.

`android.observe_cpu_state: true` adds `android.cpu_state` to the final report.
It contains the current guest `thread_id` and all modeled ARM64 registers:
`X0`–`X30`, `SP`, `PC`, `NZCV`, the three modeled `TPIDR` registers, `FPCR`,
`FPSR`, and `V0`–`V31`. Each named value is a pair of hexadecimal strings
`[low_64_bits, high_64_bits]`, including scalars whose upper word is zero.
Capture also runs at terminal CPU/model failures. A read failure produces
`registers: null` with its own `diagnostic`; the workload's stop reason and
diagnostic remain intact. The option is false by default and reserves 1,144 raw
report bytes from `output_limit` before execution. It does not observe suspended
threads, guest memory, or backend-private state and is not a resumable
checkpoint. The captured `PC` is the actual CPU register; a service report may
separately identify a call site or continuation.

`android.observe_memory_on_failure: true` also captures the requested
`read_memory` ranges after CPU or runtime failures. It reads stopped RAM backing
without executing guest instructions, switching threads, changing permissions
or invoking devices. This forensic read ignores guest read permissions; it does
not make an unmapped or device-backed range readable. A failed region has empty
`bytes_hex` and its own `diagnostic`; later regions are still attempted and the
original stop and diagnostic remain intact. The default is false. Every requested
range reserves an additional diagnostic allowance from `output_limit`, owned by
`kAndroidFailureMemoryDiagnosticBytes` in `emulation/Limits.h`; long diagnostics
end with an explicit truncation marker. Entry-time mapping requirements still
apply. This is selected RAM evidence, not a resumable process checkpoint.

`android.read_register_memory` captures memory pointed to by the current
thread at the final stop, including a pending service or CPU fault. It uses
the same register, signed offset and positive size as the instruction
observations below. For example, `[{"register":"x1","size":16}]` captures
16 bytes at the address in X1. Each entry reserves its size and one diagnostic
allowance from `output_limit`. These reads use stopped RAM backing and follow
the fixed reads in `android.memory`. An unreadable range retains its resolved
address. A failed register read or an overflowing offset reports `address: null`.
Both failures report empty `bytes_hex` and a diagnostic for that entry. Later
ranges are still captured and the workload keeps its original stop.

`android.observe_execution` records state immediately before explicit absolute
guest PCs, without patching code or supplying call results:

```json
{"pcs":["0x40001000","0x40001004"],"limit":32,
 "read_memory":[{"address":"0x20000000","size":64}]}
```

The object requires 1–64 unique `pcs` and a positive `limit`. Instruction
addresses require four-byte alignment on arm64 and byte alignment on x86-64.
Each record contains `pc`, `thread_id`, the prior admitted instruction count,
`registers`, `sp` and requested memory bytes. Arm64 reports x0–x30 and
`nzcv`. X86-64 reports rax, rcx, rdx, rbx, rsp, rbp, rsi, rdi, r8 through
r15 in order and `rflags`. These are scalar observations, not complete CPU/OS checkpoints.
Addresses and register bits use hexadecimal strings in reports. Fixed
`read_memory` ranges are copied at every point. `require_mapped_at_entry: false`
allows a range created during execution; it must be readable at every captured
point. An unreadable range fails before executing that watched instruction.

`read_register_memory` adds bounded reads from pointers that change during
execution, for example `[{"register":"x1","offset":-8,"size":32}]`.
Use `x0`–`x30`, `sp` or `tpidr_el0` on arm64. X86-64 accepts the
lowercase register names above plus `fs_base` and `gs_base`.
Use `tpidr_el0` or `fs_base` to read thread-local storage relative to the current guest
thread pointer at that instruction or at the final stop. `offset` is an optional
signed 64-bit JSON integer that defaults to zero. `size` is a positive byte count.
Each address is resolved from that record's stopped register state, with
checked addition/subtraction and range bounds. The complete range must be
readable then; no entry mapping, null-pointer fallback or partial read is
inferred. These snapshots follow fixed `read_memory` snapshots in input order
and report the resolved address. They share the same reservation and truncation
rules. They do not decode strings, dereference further pointers or supply JNI
objects. `require_mapped_at_entry` applies only to fixed reads.

A register read can select one of the configured `pcs` with an optional `pc`.
For example, `{"register":"x0","size":8,"pc":"0x40001004"}` copies eight
bytes only at that instruction. An omitted `pc` selects every watched
instruction. Each record contains the matching reads in their declared order
after the fixed reads. Terminal `android.read_register_memory` accepts only
unqualified reads.

The complete retained capacity shares `output_limit` with ordinary snapshots,
thread records and PC tracing. The reservation uses the largest complete
record at any one configured PC multiplied by `limit`.
`execution_observations_truncated` becomes true
only when another point matches after the retained limit; execution continues
with observation disabled. Unreached addresses produce no records. Observations
consume no guest instruction or service event and preserve cooperative quantum
boundaries. Their host work still counts against the existing wall-time limit.
They neither prove coverage beyond supplied inputs nor implement an unknown
provider's memory, IPC or external effects.

## Linking and Android contracts

The loader reads original PT_LOAD/PT_DYNAMIC file bytes, independently of
section tables and analysis patches. It decodes ordinary RELA, Android APS2
RELA and RELR records, including dynamic symbols bounded by SysV or GNU hash
tables. The Android model handles AArch64 RELATIVE, ABS64, GLOB_DAT and JUMP_SLOT
and x86-64 RELATIVE, 64, GLOB_DAT and JUMP_SLOT, then applies segment permissions and GNU RELRO. Unsupported relocations,
IFUNC/TLS symbols, ELF TLS templates, text relocations, interpreters, malformed
tables and unmodeled data imports are errors. Sectionless shared libraries are
supported.

Dependencies are **not loaded transitively**. Undefined function imports are
bound to identified trap slots. Calling an unmodeled import produces
`unsupported_service` with its name and arguments; it never returns invented
success. This is selective native analysis, not a complete dynamic linker:
all such function imports have non-null trap addresses, including weak imports.
Code that tests availability of an optional provider requires a fuller linker
model. Symbol versions are not used to select alternate implementations.

The supported Bionic subset is:

- `memcpy`, `memmove`, `memset`, `memcmp`, `strlen`, `strnlen`, `strcmp`, `strncmp`.
- `__strlen_chk` uses the same NUL scan as `strlen`, then requires the returned
  length to be strictly smaller than the full LP64 object extent. The NUL must
  fit inside that extent; an empty string therefore needs at least one byte.
  Even a zero extent does not skip the scan. Inaccessible memory, the scan
  limit or an expired deadline can stop the call before the fortify check.
  Large extents, including `SIZE_MAX`, do not require a whole-object read and
  do not relax the process scan limit. Success preserves guest bytes and errno.
  A failed extent check enters the shared [FORTIFY diagnostic and abort
  sequence](android-log-reader.md), without inventing a returned value. This
  independently implemented ordering follows the
  pinned [API 28 implementation](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r1/libc/bionic/fortify.cpp).
- `strncpy` copies at most the requested count through the first NUL, then pads
  the destination to exactly that count with zeros. Truncated copies need not
  terminate. It returns the original destination and retains errno; zero count
  accesses neither pointer. The full LP64 count is bounded by the process memory
  limit. Source reads stop at NUL or count, including page-end strings. The
  model stages all bytes and refuses overlapping accessed ranges, inaccessible
  memory or an expired budget before committing guest writes. This atomic
  refusal is a model diagnostic, not native fault/undefined-behavior emulation.
  The valid-call contract follows the pinned API 28
  [Bionic implementation](https://android.googlesource.com/platform/bionic/+/refs/tags/android-9.0.0_r1/libc/upstream-openbsd/lib/libc/string/strncpy.c).
- `strlcpy` returns the full source length, including when the destination size
  is zero. A nonzero size writes at most size minus one bytes and a terminating
  NUL, without padding. It scans the entire source before changing memory and
  validates only the bytes actually written. Overlap, inaccessible memory and
  scan limits stop explicitly; success preserves errno. Static and dynamic
  imports use the same string owner and provider-lifetime checks.
- `__strncpy_chk` and `__strncpy_chk2` share that copy owner. Both require the
  requested count to fit the full LP64 destination extent before any memory
  access or copy limit check. `__strncpy_chk2` additionally checks the actual
  source bytes read after the scan, including a consumed NUL but excluding
  destination padding. An inaccessible source byte can therefore fail before
  the source-extent check, even when that extent is zero. A truncated copy needs
  only its count of source bytes, without a terminator. Zero count touches
  neither pointer; large object extents do not relax the process memory limit.
  Fortify violations use the shared [fatal sequence](android-log-reader.md).
  A destination-extent failure precedes copying; a source-extent failure in
  `__strncpy_chk2` retains all copied and padded bytes before diagnostics and
  abort. The checks follow the
  pinned [API 28 implementation](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r1/libc/bionic/fortify.cpp).
- `__FD_SET_chk`, `__FD_CLR_chk`, `__FD_ISSET_chk`, using the Bionic LP64
  1024-bit descriptor bitmap. The signed low 32-bit descriptor must be 0..1023,
  then the full-width object extent must be at least 128 bytes. Invalid values
  enter the shared FORTIFY diagnostic/abort sequence before touching the bitmap.
  Valid calls access only the selected eight-byte
  word, preserve other bits and errno, and do not require an open descriptor.
  Queries return 0 or 1 and accept read-only memory; mutations require read/write
  access. Guest-pointer and wrapping-address failures remain explicit. These
  rules follow the pinned API 28 [checks](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r1/libc/private/bionic_fortify.h)
  and [bitmap ABI](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r1/libc/include/sys/select.h).
  Raw `pselect6` and its variadic `syscall` route use the shared Linux readiness
  subset below; Bionic `select`/`pselect` wrappers are not yet modeled.
- LP64 raw `pselect6`, within the initial 64-descriptor
  word. It captures all input sets before ordered output, counts ready bits
  across sets, checks unopened descriptors, and preserves the raw errno/libc
  errno boundary. Regular files and declared live pidfds share the existing
  descriptor owner. Connected offline sockets can be readable from supplied
  data, queued empty UDP datagrams or explicit TCP EOF; remaining declared sends
  can establish immediate write readiness. Queries never consume a packet,
  completion error or stream byte. Missing input, gated input, exceptional data
  and exhausted send contracts retain an unsupported observation boundary.
  Zero timeouts do not change time. A nonzero timeout requires the explicit
  virtual idle-time policy. Explicit [arrival and quiet intervals](linux-network-contracts.md#timed-readiness)
  allow blocking waits without host polling. The scheduler runs other runnable
  threads first and advances idle time only to the earliest wait event. Inputs
  are retained across suspension, output access is checked on wake, and the
  original raw or libc event is completed once. Readiness wins over a timeout
  at the same instant. The remaining-time copy follows bitmap output, including
  aliases and ordinary errors; wholly read-only timeout output is ignored.
  Closing or replacing a watched description during a wait stops explicitly.
  Partial output faults, larger descriptor-table history and temporary signal
  masks remain unsupported. Admission and copy ordering follow [Linux v4.14](https://github.com/torvalds/linux/blob/v4.14/fs/select.c).
- `strchr`, `strrchr`, `__strchr_chk`, `__strrchr_chk`, with byte-width character
  conversion, NUL matches, full-width object extents and unchanged errno. The
  first search can return before reaching a terminator; reverse search must
  reach NUL. Fortified calls check the remaining extent before each read.
  Exhaustion enters the shared FORTIFY diagnostic/abort sequence.
  Invalid pointers and memory/deadline limits remain distinct failures. Only
  visited guest bytes are read, including a match at a readable page's last byte.
  These rules follow the pinned [API 28 implementation](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r1/libc/bionic/fortify.cpp).
- `strspn`, returning the length of the initial byte prefix belonging to the
  caller's NUL-terminated accept set. Duplicate and high-bit bytes, empty strings,
  overlapping strings and read-only input are supported; NUL is never accepted.
  The model reads the complete accept set, then only the source prefix through
  the first rejected byte or NUL. Even an empty set requires a readable first
  source byte. Both scans are bounded by the memory limit and shared deadline;
  inaccessible, wrapping or unterminated required input stops explicitly instead
  of returning a guessed count. No guest bytes or errno are changed. This
  independently implemented model follows the byte-set contract of the pinned
  [API 28 Bionic source](https://github.com/aosp-mirror/platform_bionic/blob/196632fb3c59ebbf1184d791a3e7124dd0c3f22b/libc/upstream-openbsd/lib/libc/string/strspn.c).
- `strcspn`, sharing that bounded byte-set owner and returning the prefix length
  before the first member of a NUL-terminated reject set. A source NUL always
  stops the scan, including when the reject set is empty. The model reads the
  full reject set and only the required source prefix, supports read-only and
  overlapping strings, preserves errno and keeps the same explicit pointer,
  scan-limit and deadline failures. Its independent implementation follows the
  pinned [API 28 byte contract](https://github.com/aosp-mirror/platform_bionic/blob/196632fb3c59ebbf1184d791a3e7124dd0c3f22b/libc/upstream-openbsd/lib/libc/string/strcspn.c).
- `strtok_r`, scanning guest byte strings and updating the caller's eight-byte,
  aligned save pointer. Delimiters may change between calls; separate contexts
  remain independent. API 28 clears the saved pointer at the final token or an
  empty remainder. A null saved cursor returns NULL without reading delimiters
  or writing memory. Only a terminating delimiter is overwritten; a final
  token with no separator can reside in read-only memory. Both write spans are
  checked before either effect, and errno is preserved. Invalid pointers and
  exhausted scan/deadline bounds stop explicitly. No host tokenizer or hidden
  process cursor supplies state; `strtok` remains unsupported.
- `snprintf`, `vsnprintf`, `sprintf`, `vsprintf` and their four `__*_chk`
  fortify forms, for bounded integer, fixed-decimal and byte-string formatting
  described below.
- `sscanf`, `vsscanf`, for bounded integer and narrow byte scanning as described below.

- `kill`, sharing the [Linux signal contract](process-emulation.md) with raw
  SVC and variadic `syscall`: self signal-zero probes, process-wide SIGKILL and
  bounded ordinary self-process signals,
  signed argument narrowing, invalid-signal errno and dynamic provider lifetime.
  Other targets remain unsupported. No host signal is sent.
- `sigaction`, `sigaction64`, sharing process-wide dispositions with raw
  `rt_sigaction` and the variadic `syscall` wrapper. Initial actions come from
  the explicit [`linux_signals` input](process-emulation.md). API 28 LP64 has
  four-byte flags, four untouched padding bytes, then eight-byte handler, mask
  and restorer fields. New masks omit Bionic's reserved signals 32–35; kernel
  normalization separately removes SIGKILL/SIGSTOP. Input is captured before
  output, including overlapping objects. Successful calls preserve errno.
  Output fields are written in order, preserving padding and completed stores
  if a later user-space access fails. A failed kernel operation with a non-null
  old-action pointer stops explicitly: API 28 copies an uninitialized temporary
  on this path, so the model cannot invent its bytes. See the pinned
  [wrapper](https://android.googlesource.com/platform/bionic/+/android-9.0.0_r61/libc/bionic/sigaction.cpp)
  and [reserved mask](https://android.googlesource.com/platform/bionic/+/android-9.0.0_r61/libc/private/sigrtmin.h).
  Delivery additionally requires a known thread mask and, for guest handlers,
  an explicitly cleared disabled alternate stack. AArch64 handlers execute
  guest code and return through mutable Linux signal frames.
- `sigprocmask`, `sigpending` and their 64 variants, plus `signal` and the
  `sigemptyset`, `sigfillset`, `sigaddset`, `sigdelset`, `sigismember` families
  (including 64 variants). The shared Linux owner retains masks, coalesced
  standard process-pending signals and handler frames; child threads inherit
  masks independently. See the [supported signal boundaries](process-emulation.md)
  for copy ordering, context restoration and explicit unsupported cases.
- `mincore`, for the shared Linux validation, empty-range and unmapped-first-page
  subset. Direct imports, variadic `syscall` and raw SVC share the same error
  priority and leave the output vector untouched. Only Bionic converts negative
  kernel errors to `-1` and errno; success preserves errno. Mapped-page residency
  remains an explicit unsupported observation; guest backing memory does not
  justify inventing residency bits. See the [Linux contract](process-emulation.md).
- `malloc`, `calloc`, `realloc`, `free`, with live allocation tracking and
  bounded anonymous guest memory. Zero-size allocations may return a unique
  pointer; allocation failure returns NULL and sets ENOMEM.
  `android.malloc_fill_byte` (0..255, default 0) selects concrete contents for
  the requested bytes of `malloc` and the growth tail of `realloc`. Use
  different values to check whether an analysis depends on initial heap bytes.
  `calloc`, internal model allocations and anonymous `mmap` remain zeroed;
  page padding is excluded. This input neither models a real allocator history
  nor establishes the validity of uninitialized reads.
- `__errno`, `getpid`, `getppid`, `gettid`, `getuid`, `geteuid`, `getgid`, `getegid`.
  PID, initial TID and real/effective UID/GID are 1000. Each new guest
  thread receives its own TID. `getppid` requires the parent supplied in
  `linux_files.dynamic_proc`. Successful calls preserve errno.
- `getresuid` and `getresgid` write the real, effective and saved 32-bit
  identities in that order. `getgroups`, `getpgid`, `getpgrp` and `getsid` use
  the optional [group and session observations](linux-live-proc.md#groups-and-job-control).
  A missing observation stops the query. The [Bionic calls](https://github.com/aosp-mirror/platform_bionic/blob/android-16.0.0_r1/libc/SYSCALLS.TXT)
  and raw Linux traps share the guest values and memory writes. Bionic maps
  failures to `-1` and thread-local errno.
- `prctl(PR_GET_NAME, buffer)` and `prctl(PR_SET_NAME, name)` share the
  [thread name](linux-live-proc.md#parent-and-thread-names) with procfs.
  A child inherits its creator's name and can change it independently.
  Use raw traps or Bionic `syscall` for `get_robust_list`. Each new
  thread starts with its own empty robust-list head. The model keeps
  identities local to the workload. Credential changes such as `setuid`
  remain unsupported.
- `android_get_device_api_level`, reading the explicitly supplied
  `android.properties["ro.build.version.sdk"]`. Missing, empty, nonnumeric or
  nonpositive values return signed `int` -1; positive decimal prefixes use the
  same bounded parser as `atoi`, including whitespace and a leading sign.
  Out-of-range conversion stops explicitly. The query preserves errno and
  observes immutable guest input, never host properties. Direct imports and
  declared dynamic providers share this behavior. The reported device version
  does not change the profile's pinned API 28 Bionic structures, supported
  services or selected kernel contract. See the
  [Bionic query](https://android.googlesource.com/platform/bionic/+/android-13.0.0_r1/libc/include/bits/get_device_api_level_inlines.h).
- `getpagesize`, returning the configured [guest page size](process-emulation.md)
  (4096 by default, also 16384 and 65536 on AArch64)
  without changing errno. It uses the same layout as guest mappings,
  independently of the host page size. Direct imports and explicit dynamic
  catalogue entries share this behavior; provider lifetime rules still apply.
  See the pinned Android 9
  [Bionic implementation](https://android.googlesource.com/platform/bionic/+/android-9.0.0_r61/libc/bionic/getpagesize.cpp).
- `ioctl`, for [explicit Linux device transactions](linux-device-contracts.md).
  Imported, dynamic and raw calls use the shared descriptor owner. Inputs must
  declare the ordered request, scalar/byte expectations, result and outputs;
  missing transactions stop. This does not provide a driver or device mapping.
- `localtime`, `localtime_r`, `gmtime` and `gmtime_r`, converting signed 64-bit
  timestamps to API 28's 56-byte LP64 `struct tm` for civil years 1..9999.
  Local conversion requires `android.fixed_time_zone`, for example
  `{"name":"FIX+08","offset_seconds":28800}`. This is a complete fixed zone
  with no transitions or leap-second corrections: the offset is seconds east
  of UTC, within ±86400, and the abbreviation is 1..32 printable non-space
  ASCII bytes. It is not a tzdb name or a host-zone lookup. GMT conversion uses
  zero offset and the `GMT` abbreviation without requiring that input.
  The non-reentrant APIs share one process-owned guest object across threads;
  `_r` writes caller storage, preserves ABI padding, and leaves that static
  object alone. Zone strings have stable, read-only guest storage. Supported
  conversions preserve errno and read the timestamp before writing output,
  including overlapping input/output. Missing local-zone input and dates
  outside the admitted range stop explicitly; wider-year overflow effects,
  tzdata transitions, leap seconds, `tzset` and calendar formatting remain
  unsupported. No host clock, locale or environment is consulted. The ABI and
  storage contract follow [API 28 Bionic's calendar implementation](https://raw.githubusercontent.com/aosp-mirror/platform_bionic/android-9.0.0_r1/libc/tzcode/localtime.c).
- `mktime`, the inverse conversion with the same explicit complete fixed zone.
  Signed seconds, minutes, hours, days and months normalize across date and
  century boundaries before the local civil year is checked against 1..9999.
  Input weekday, year-day, offset and zone pointer are ignored. The complete
  output fields are recomputed in caller storage, including `tm_isdst = 0`,
  `tm_gmtoff` and the shared immutable zone pointer; ABI padding is preserved.
  It leaves the static forward-conversion object alone unless the caller
  passes that object. UTC seconds may lie outside the forward UTC range when
  an endpoint local date has a nonzero offset. As in API 28, any result of
  `-1` sets `EOVERFLOW` (75), including the valid epoch second `-1` and null
  input; other successful results preserve errno. A positive `tm_isdst`
  cannot be satisfied by a complete zone without DST: it returns `-1`, clamps
  values greater than one to one, and retains all other caller bytes. Missing
  zone input, excluded civil years and intermediate signed-int normalization
  overflow stop explicitly. Full output admission precedes field writes; no
  guest clock advances and no host calendar function is called. The inverse
  and errno contract uses the same pinned API 28 source linked above.
- `getenv`, reading the live LP64 pointer vector at
  `android.environment_vector`. This unsigned 64-bit guest address accepts
  numeric strings. Omission leaves the environment unknown and stops the
  query; zero explicitly supplies a null environment. A nonzero address must
  point to caller-supplied guest memory containing string pointers followed
  by a null pointer. Each call rereads the vector and the necessary entry
  prefixes, returns the first matching entry's original value pointer, and
  preserves errno. Duplicate names and guest changes to pointers or string
  bytes remain visible across calls, constructors and threads. As in
  [API 28 Bionic](https://android.googlesource.com/platform/bionic/+/android-9.0.0_r1/libc/upstream-openbsd/lib/libc/stdlib/getenv.c),
  the query name ends at either NUL or `=`, and an empty name can match an
  entry beginning with `=`. The name is read even for a null environment;
  the returned value and later entries are not read. Invalid necessary reads
  fail visibly. Aggregate pointer and byte reads are bounded by the workload
  memory limit and execution deadline; exhaustion never becomes a missing
  key. The input fixes the vector address, not its contents. Environment
  mutators and an imported `environ` data symbol remain unsupported. Neither
  the host environment nor Linux ELF process startup inputs are consulted.
- `getauxval`, reading the complete immutable `android.auxiliary_vector`
  input. Each entry has unsigned 64-bit `type` and `value` fields; numeric
  strings, including hexadecimal values, are accepted. At most 128 unique,
  nonzero types are admitted; the `AT_NULL` terminator is implicit. For example,
  `[{"type":16,"value":0},{"type":26,"value":0}]` explicitly advertises zero
  HWCAP/HWCAP2 for this workload. With no vector, an explicit
  `linux_kernel.page_size` enables `AT_PAGESZ` (type 6). An
  [extended or v2 `linux_kernel.rseq` layout](process-emulation.md)
  enables `AT_RSEQ_FEATURE_SIZE` (27) and `AT_RSEQ_ALIGN` (28).
  Other queries without a vector stop as unsupported. An explicit `[]` is
  empty. Supplied entries must agree with the declared page size, rseq
  layout or explicit absence of rseq.
  A missing key returns zero and sets the calling thread's errno to `ENOENT`;
  a present zero leaves errno unchanged, matching
  [API 28 Bionic](https://raw.githubusercontent.com/aosp-mirror/platform_bionic/android-9.0.0_r1/libc/bionic/getauxval.cpp).
  Constructors, finalizers and named dynamic calls use the same input.
  Pointer-valued entries are guest values; callers must provide their backing
  memory separately. No host auxv is consulted, no Linux process startup stack
  is changed, and advertised features never relax checked CPU admission.
- `sysconf`, for Android's `_SC_PAGESIZE` (`0x27`) and `_SC_PAGE_SIZE` (`0x28`)
  selectors. Both return the same guest page size as `getpagesize`, mappings
  and allocation rounding, without changing errno. The selector uses its
  declared 32-bit `int` width. Android 9's [`_SC_CLK_TCK`](https://android.googlesource.com/platform/bionic/+/android-9.0.0_r1/libc/bionic/sysconf.cpp)
  (`6`) queries `AT_CLKTCK` (17) through `getauxval`. The
  [processor and page selectors](https://android.googlesource.com/platform/bionic/+/android-9.0.0_r1/libc/include/bits/sysconf.h)
  below use the same observations as their named functions.
  Other selectors stop as unsupported. Direct and dynamic calls share
  provider lifetime checks.
- The [LP64 Bionic calls](https://android.googlesource.com/platform/bionic/+/android-9.0.0_r1/libc/SYSCALLS.TXT)
  `getrlimit` and `getrlimit64` share the same output layout. `prlimit`
  and `prlimit64` support read-only queries. `sched_get_priority_min`
  and `sched_get_priority_max` use the [selected kernel's policy rules](android-gki-kernels.md).
  Named calls and `syscall` return -1 and set the calling thread's errno
  on kernel errors. Successful queries preserve errno.
- `sysinfo` and `sched_getaffinity` use the [Linux kernel observations](process-emulation.md).
  On success [Bionic](https://android.googlesource.com/platform/bionic/+/android-9.0.0_r1/libc/bionic/sched_getaffinity.cpp)
  zeroes the unused mask tail and returns zero. `syscall` retains the
  kernel byte count and leaves the tail unchanged. `sched_getcpu` reads the
  calling thread's current CPU. `get_nprocs_conf` and `get_nprocs` (also
  `sysconf` `0x60` and `0x61`) read `configured` and `online`, independently
  of how many CPUs are in the task mask.
- [Bionic `sched_setaffinity`](https://android.googlesource.com/platform/bionic/+/android-9.0.0_r1/libc/SYSCALLS.TXT)
  and `syscall` use the same per-thread mask and placement as raw traps.
  Supply `linux_kernel.cpu.allowed_cpus` to allow changes. `pthread_create`
  inherits the creator's mask. A later change by either thread leaves
  the other thread's mask intact unless explicitly targeted.
- `get_phys_pages` and `get_avphys_pages` (also `sysconf` `0x62` and `0x63`)
  use `totalram` and `freeram + bufferram` respectively, following
  [Android 9](https://android.googlesource.com/platform/bionic/+/android-9.0.0_r1/libc/bionic/sysinfo.cpp).
  Each count is multiplied by `mem_unit` and divided by the configured
  guest page size. Missing observations or byte counts outside the signed
  64-bit range stop as unsupported.
- `__system_property_get`, `__system_property_find`,
  `__system_property_find_nth`, `__system_property_read`,
  `__system_property_serial`, `__system_property_read_callback` and
  `__system_property_foreach` share the explicit immutable property dictionary.
  Missing get values return zero and write NUL; missing find/nth entries return
  NULL. Empty values retain a valid handle. Values fit 91 bytes plus NUL.
  Legacy read accepts a NULL name and truncates names to 31 bytes plus NUL;
  the read callback receives the complete name. Value output precedes name
  output, including overlapping buffers.
  [The API 28 implementation](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r61/libc/system_properties/system_properties.cpp)
  defines these read and callback contracts.
  Stable, read-only guest records use the
  [short `prop_info` layout](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r61/libc/system_properties/include/system_properties/prop_info.h).
  The snapshot starts at generation zero: serial is value length shifted by 24.
  This is a newly constructed model state, not a captured device serial.
  Enumeration is deterministic name order; Android's property-area traversal
  order is not inferred. The reserved property arena starts at `0x7010000000`,
  is bounded by 256 MiB and the workload memory limit, and charges mapped bytes
  to that same memory budget. Invalid handles, missing mappings and changed
  record bytes fail clearly instead of reading cached original values.
  Both callbacks execute guest code with full-width cookies on the suspended
  stack. Nested enumeration, once callbacks and cooperative threads retain
  independent continuations and share execution budgets. Callback strings are
  const snapshot storage. No host property or callback is used. Property
  mutation/waits, long values, SELinux property contexts and property-service
  IPC remain unsupported.
- `time`, `gettimeofday`, `clock_gettime` and `clock_getres` use the shared explicit
  [`linux_time` inputs](process-emulation.md#explicit-guest-clocks). Imports,
  named dynamic calls and raw x64 and ARM64 services share the same observations.
  A closed task catalogue can admit encoded process and local thread clocks
  independently of GKI. Each thread has its own fixed CPU samples. Explicit monotonic-raw observations share
  virtual idle/instruction advancement while retaining their own epoch.
  Successful calls preserve errno; kernel errors become `-1` and errno in
  Bionic alone. API 28's `time` fallback stores through the caller's `time_t*`
  in user space, so a bad destination is a runtime failure rather than a
  returning kernel `EFAULT`. Signed timestamps retain all 64 bits, including
  negative values; they are not mistaken for raw errno bits. No guest vDSO or
  host clock is invoked. See the pinned Android 9
  [Bionic wrappers](https://github.com/aosp-mirror/platform_bionic/blob/196632fb3c59ebbf1184d791a3e7124dd0c3f22b/libc/bionic/vdso.cpp).
- `pthread_once`, executing the guest initializer on the current guest stack.
  An API 28 four-byte control transitions from 0 to 1 before the callback and
  to 2 only after normal return. A completed control returns zero without
  invoking its initializer. Nested initialization of different controls and
  modeled imports inside callbacks share the caller's execution budget.
  With cooperative threads enabled, a caller waits when another live guest
  thread owns the initializer. All waiters become runnable only after that
  callback returns and its completion word is written. Resumption restores
  the original CPU/TLS/stack and rechecks the control before completing the
  original import. Recursive initialization and running controls without a
  known owner stop as unsupported. Resetting an active control also stops. Callback
  faults and exhausted budgets leave the call result incomplete. Unwinding,
  cancellation and fork recovery are unsupported.
- `__cxa_atexit` stores the guest callback, opaque argument and DSO token;
  registration does not execute the callback or dereference those values.
  `__cxa_finalize(dso)` invokes matching registrations in reverse order;
  a NULL DSO selects all. Each registration is retired before invocation,
  including during recursive finalization. Registrations made by a callback
  are considered before older remaining entries. NULL callbacks are skipped.
  Guest callbacks share the suspended caller's CPU, stack and budgets, including
  nested `pthread_once`. A failed callback leaves the finalize event incomplete.
  The registry has a model limit of 4096 pending slots, including NULL entries;
  exceeding it stops explicitly. Finalizing all entries releases unused slots.
  Callback alignment and execute permission are checked at invocation. A DSO
  token is an opaque identity, independent of the catalogue's `dlopen` handles.
  Catalogue `dlclose` does not unload guest code or automatically finalize it.
  FILE cleanup, atfork handlers, exception unwinding and concurrent destruction
  remain outside this model. No host callback is invoked.
- `dlopen`, `dlsym`, `dlclose`, `dlerror`, using an explicit local catalogue
  described below. Function availability and implementation are separate:
  an available symbol whose call is unmodeled still stops explicitly.
- `uname`, [`gethostname`](https://android.googlesource.com/platform/bionic/+/android-9.0.0_r1/libc/bionic/gethostname.cpp)
  and [`getdomainname`](https://android.googlesource.com/platform/bionic/+/android-9.0.0_r1/libc/bionic/getdomainname.cpp)
  use the declared `linux_kernel.uname`. A [kernel image](linux-kernel.md#kernel-identity)
  can supply the initial values. All three stop when this input is absent.
  A short hostname buffer returns `ENAMETOOLONG`. A short domain buffer
  returns `EINVAL`. Both leave the destination unchanged. A successful
  copy writes through the NUL, with padding to capacity only for the domain.
- [`getxattr`, `lgetxattr`, `fgetxattr`, `listxattr`, `llistxattr` and `flistxattr`](https://android.googlesource.com/platform/bionic/+/main/libc/include/sys/xattr.h)
  share [regular file observations](android-gki-kernels.md#read-and-list-extended-attributes)
  with `syscall` and raw traps. A failed lookup returns -1 with the calling
  thread's errno. A successful size query preserves errno.
- [`fallocate` and `fallocate64`](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r61/libc/SYSCALLS.TXT#L164-L166)
  reserve pages or punch holes in [tracked memory files](process-emulation.md#explicit-memory-files).
  Both use 64-bit offsets and lengths and preserve the shared cursor.
- [`sendfile` and `sendfile64`](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r1/libc/SYSCALLS.TXT#L157)
  copy between [regular guest files](process-emulation.md#explicit-memory-files).
  API 28 guests can use `syscall` for `copy_file_range`. Its
  [named Bionic entry](https://android.googlesource.com/platform/bionic/+/refs/heads/main/libc/include/unistd.h#449)
  requires API 34.
- `pread`, `pwrite`, `preadv`, `pwritev` and their `64` aliases operate at an
  explicit offset on declared memory files. The shared cursor stays in
  place on short transfers too. The [Linux model](process-emulation.md)
  also handles `syscall` for `preadv2` and `pwritev2` with zero flags.
- `readv`, `write`, `writev`, `mmap`/`mmap64`, `mprotect`, `munmap`, `madvise`, delegated to the shared Linux
  service implementation. Bionic wrappers translate negative kernel error
  values to -1 and thread-local errno. Raw `svc #0` and x86-64 `syscall`
  preserve negative errno bits and leave TLS errno unchanged.
  Blocked [vectored reads](android-gki-kernels.md#vectored-reads-and-writes)
  keep the original descriptor and a private copy of the argument table.
  `madvise` supports the shared [KSM eligibility contract](process-emulation.md#linux-profile-semantics)
  for `MADV_MERGEABLE` and `MADV_UNMERGEABLE`; other advice stops explicitly.
- `open`/`open64`, `openat`/`openat64`, `read`, `close`, `lseek`/`lseek64`,
  `fstat`/`fstat64`, `fstatat`/`fstatat64`, `stat`/`stat64` and `lstat`/`lstat64`
  use the explicit [`linux_files` catalogue](process-emulation.md#explicit-memory-files).
  Raw traps, imported calls and guest threads share descriptors and cursors;
  only Bionic converts negative errors into `-1` and TLS errno. No host files or
  implicit proc data are visible. Explicit write grants allow bounded writes;
  known directory opens, canonical relative `openat` and opt-in live FD links
  follow the same Linux catalogue contract. The API 28 wrappers and
  `syscall` also accept [path-only descriptors](process-emulation.md#explicit-memory-files).
  Use `O_PATH | O_NOFOLLOW` to inspect the target of a declared link
  through `readlinkat` with an empty name. Other path forms and flags stop explicitly.
  For `openat2`, issue raw syscall 437 or Bionic `syscall` with a guest
  [`open_how` structure](process-emulation.md#explicit-memory-files).
  Both routes apply the same directory scope, link limits and guest page size.
  For [anonymous memory files](process-emulation.md#explicit-memory-files)
  supply `linux_files.memfd` and a realtime clock. Use a raw trap or
  Bionic `syscall` for `memfd_create` on API 28. The named
  [Bionic entry](https://android.googlesource.com/platform/bionic/+/main/libc/include/sys/mman.h)
  is newer than this profile. Seals and descriptor copies share the
  same state as Linux calls.
  Ordinary opens report `ELOOP` for a final link with `O_NOFOLLOW`.
  On files and directories `F_GETFL` reflects `O_NONBLOCK` and omits `O_NOCTTY`.
  Bionic `fcntl` forwards `F_CREATED_QUERY` (1028) to the selected
  [GKI release](android-gki-kernels.md). Only the open that created the file
  and its duplicates report 1.
  File status requires complete explicit `metadata`; it writes the 128-byte
  AArch64 layout and preserves the open cursor. Missing observations and mixed
  writable/inaccessible outputs stop without invented values or partial bytes.
  The pathname-only status aliases adapt to `fstatat` with `AT_FDCWD`; `lstat`
  aliases additionally select `AT_SYMLINK_NOFOLLOW`. They share its pathname
  resolution, metadata requirements, output layout and unsupported boundaries.
- `__read_chk` checks the signed byte-count limit and destination extent before
  invoking the shared Linux read owner. Valid requests preserve descriptor
  cursors, scheduled waits and Bionic errno conversion. Fortify failures stop
  without changing memory or errno; they do not simulate a guest abort handler.
- `syscall(number, ...)` uses the same Linux service table and effects. The
  AArch64 wrapper takes the number from x0 and six arguments from x1–x6;
  x7 is unused. The x86-64 wrapper takes the low 32 bits of rdi as the
  number, then uses rsi, rdx, rcx, r8, r9 and the first stack argument.
  Both preserve full-width results and apply Bionic's -1/errno
  conversion only to kernel errors. Successful calls preserve errno, and
  exit services terminate the workload without returning to the caller.
  Unknown numbers and unsupported memory or networking services stop explicitly.
  Static and dynamic calls retain their native import event. A raw guest
  `svc #0` or `syscall` instruction produces a kernel service event.
- `pipe`, `pipe2`, `fcntl`, `eventfd`, `eventfd_read`, `eventfd_write` and
  the three `timerfd_*` calls use [shared guest descriptors](process-emulation.md#futex-and-descriptor-waits).
  The eventfd convenience functions return zero after a complete transfer.
  Errors set the calling thread's errno. Raw and Bionic `syscall` callers
  share private futex queues, masked wakes, requeue and atomic wake operations.
  The [GKI release](android-gki-kernels.md#counter-sizes-descriptor-identity-and-private-waits)
  determines which vector and separate futex calls are available.
- `nanosleep` shares the explicit
  [idle clock advancement policy](process-emulation.md#explicit-guest-clocks)
  with raw and variadic calls. It retains the thread's original continuation
  while other guest threads run, and preserves remaining-time storage and errno
  on success. Caught ordinary signals interrupt sleeping cooperative threads,
  copy remaining time and return EINTR regardless of SA_RESTART. Bionic errno
  conversion occurs after the guest handler returns; raw SVC keeps kernel
  results. See the [signal continuation contract](process-emulation.md).
  The policy is disabled by default; absolute sleeps remain unmodeled.
- `poll/ppoll`, `epoll_wait/epoll_pwait`, raw `pselect6` and direct socket
  `read/recv/recvfrom` share the [signal interruption/restart contract](process-emulation.md).
  Ready operations finish first. Caught handlers interrupt readiness waits;
  zero-progress receives restart only with SA_RESTART and no entry-time timeout.
  Restart re-enters the original trap, rechecks the FD and preserves guest
  context edits. Infinite cooperative waits need no invented future event when
  another guest thread can wake them; an idle unresolved wait still stops.
- `usleep` uses the same policy and thread wait ownership. The argument is
  unsigned 32-bit microseconds, including values of one second or more;
  successful calls preserve errno. Direct imports and dynamic lookups share
  provider lifetime checks. The scalar conversion follows Android 9's
  [Bionic contract](https://github.com/aosp-mirror/platform_bionic/blob/196632fb3c59ebbf1184d791a3e7124dd0c3f22b/libc/upstream-freebsd/lib/libc/gen/usleep.c)
  and [32-bit type](https://github.com/aosp-mirror/platform_bionic/blob/196632fb3c59ebbf1184d791a3e7124dd0c3f22b/libc/include/sys/types.h).
- `sleep` shares the same duration admission, clock and cooperative wait. Its
  unsigned 32-bit seconds argument follows the
  [API 28 wrapper](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r1/libc/upstream-freebsd/lib/libc/gen/sleep.c):
  a request above `INT_MAX` waits for `INT_MAX` seconds and returns the excess.
  An interrupted wait returns the remaining seconds rounded up, plus that
  excess. Other nanosleep errors return the original requested seconds.
  Success preserves errno; interrupted errno conversion occurs after the guest
  handler returns. Nested handlers retain separate remainder values and mutable
  signal contexts still control return or bypass of the wrapper. Missing clock
  policy, clock overflow and inactive dynamic providers stop explicitly.

TLS uses the API 28 Bionic layout: TPIDR_EL0 points to a guest TLS block,
`__errno` addresses slot 2, and the stack guard occupies slot 5. The guard is a
deterministic analysis value, not host randomness. `__stack_chk_guard` aliases
that value; `__stack_chk_fail` and `abort` fail explicitly. The known `__sF`
stdio data symbol has an opaque, inaccessible guest address: field reads fail
instead of receiving fabricated FILE contents. FILE I/O operations remain
unmodeled; string formatting does not expose a FILE object.

These ABI choices are based on the pinned AOSP Android 9 definitions:
[Bionic TLS slots](https://android.googlesource.com/platform/bionic/+/refs/tags/android-9.0.0_r1/libc/private/bionic_tls.h),
[`__errno`](https://android.googlesource.com/platform/bionic/+/refs/tags/android-9.0.0_r1/libc/bionic/__errno.cpp),
[system property declarations](https://android.googlesource.com/platform/bionic/+/refs/tags/android-9.0.0_r1/libc/include/sys/system_properties.h),
[`pthread_once`](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r1/libc/bionic/pthread_once.cpp),
[`__cxa_atexit` and `__cxa_finalize`](https://github.com/aosp-mirror/platform_bionic/blob/196632fb3c59ebbf1184d791a3e7124dd0c3f22b/libc/stdlib/atexit.c),
and the [AArch64 syscall wrapper](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r1/libc/arch-arm64/bionic/syscall.S).
The model is independently implemented; these sources specify the ABI.

### String formatting

The eight string formatting imports share one Android implementation. It reads
ordinary arguments from the selected guest's registers and overflow stack.
The `v` forms consume the caller's 32-byte AAPCS64 `va_list` or the 24-byte
System V AMD64 structure with its GP/FP offsets, register save area and
overflow argument pointer. Direct x86-64 variadic calls use the vector count
in AL for the XMM argument bank. The caller's list is
not modified. Narrow integer arguments undergo the guest's integer promotions;
`long`, `long long`, `intmax_t`, `size_t`, pointers and `ptrdiff_t` have LP64 widths.

Supported conversions are `d i u o x X p s c f F %`, with `hh h l ll j z t` integer
lengths, signs, alternate form, left/zero padding, and fixed or `*` width and
precision. Android's `q D O U` integer aliases and ignored grouping flag are
accepted. `%s` operates on bytes; precision bounds its memory reads. NULL strings
use `(null)`. Pointer output includes `0x`, including NULL; API 28's zero-value
`%#.0o` emits no digits. Embedded NUL from `%c` counts toward the result.

`%f` and `%F` accept a binary64 argument with or without the `l` modifier.
The FP and GP banks advance independently, then share the overflow stack.
The formatter uses a decimal point, six fractional digits by default and
round-to-nearest with ties to even. It preserves signed zero and handles
infinities and NaNs. At most 1074 fractional digits are converted. Further
zeros count toward the required length and are retained only when they fit.
Guest rounding-mode changes and locale-specific output are outside this model.

Successful calls preserve errno, write a terminating NUL when capacity is
nonzero, and return the complete required length excluding that terminator.
`snprintf(NULL, 0, ...)` still validates and counts its input. Truncation needs
only the actual destination prefix to be writable. Padding is counted without
materializing discarded bytes; input scans and retained output share the
process's existing memory and deadline limits.

`__snprintf_chk` and `__vsnprintf_chk` check the requested capacity against the
compiler-supplied object size before reading the format or variadic arguments.
An admitted request retains ordinary `snprintf` truncation and counting rules,
including a zero-capacity call with a null destination. The object size remains
64-bit and may be SIZE_MAX when the requested capacity is within the supported
range. `__sprintf_chk` and `__vsprintf_chk` use the object size as their capacity
and require the complete result plus its final NUL to fit. Even an empty result
requires one byte. API 28 ignores the flags argument in all four forms.

Fortify violations enter the shared [diagnostic and abort sequence](android-log-reader.md).
The checked `sprintf` forms retain the formatted prefix and NUL before the
post-format check. A failed `snprintf` capacity guard precedes every input read
and output write. Neither failure invents a normal call result.
An exact `INT_MAX` result in checked `sprintf` stops explicitly after output:
the following signed terminator-count addition is outside the modeled range.
The checked `sprintf` forms retain the existing INT_MAX capacity admission
boundary, including explicit refusal of an unknown SIZE_MAX object size. API 28
maps that unknown size to SSIZE_MAX, whose version-specific formatting behavior
is outside this model. No smaller capacity or successful result is guessed.

Other floating conversions, long double, wide text, positional arguments, `%n`, unknown conversions,
`snprintf` capacities above INT_MAX, and lengths exceeding INT_MAX stop as
`unsupported_service` before publishing output. This boundary does not simulate
Bionic's version-specific arithmetic-overflow side effects. Invalid guest
memory or malformed argument state needed by a conversion fails explicitly. Guest strings are never
passed to host printf functions. Resolving these names with `dlsym` uses the
same implementation and provider lifetime checks as direct imports.

The independently authored implementation and compiled O0/O2 callers follow
[AAPCS64's variadic layout](https://github.com/ARM-software/abi-aa/blob/2025Q1/aapcs64/aapcs64.rst#the-va_list-type),
Android 9's [formatting entrypoints](https://github.com/aosp-mirror/platform_bionic/blob/196632fb3c59ebbf1184d791a3e7124dd0c3f22b/libc/stdio/stdio.cpp),
[conversion behavior](https://github.com/aosp-mirror/platform_bionic/blob/196632fb3c59ebbf1184d791a3e7124dd0c3f22b/libc/stdio/vfprintf.cpp)
and [fortify wrappers](https://android.googlesource.com/platform/bionic/+/android-9.0.0_r1/libc/bionic/fortify.cpp).

### Byte streams

`fopen`/`fopen64` and `fdopen` admit byte read, write and update modes.
Writing regular files requires an explicit `linux_files.files[].write_limit`. `fread`, `fgets`,
`fgetc`/`getc`, their unlocked forms, `fileno`, `feof`, `ferror`, `clearerr`,
`fclose`, `fseek`/`fseeko`/`fseeko64`, `ftell`/`ftello`/`ftello64`,
`fgetpos`/`fgetpos64`, `fsetpos`/`fsetpos64`, `rewind`, `setvbuf`, `setbuf`,
`setbuffer` and `setlinebuf` share one workload's stream state. Direct imports
and explicit dynamic providers use the same owner. FILE tokens are opaque:
field access, forged tokens, retired tokens and detected changes to their
mapping fail; a returned token is not a materialized Bionic FILE structure.

Supply regular bytes and metadata in `linux_files`. Default buffer capacity
comes from that live descriptor's explicit `metadata.block_size`; zero selects
API 28's 1024-byte BUFSIZ. Missing metadata remains unknown, not a fabricated
failed fstat or default block size. `setvbuf(..., _IONBF, ...)` needs no metadata
and uses a one-byte buffer. Model-owned allocations count against the guest
memory limit; buffer allocation failure falls back to one-byte reads and
retains ENOMEM. A non-null caller buffer with a nonzero size also avoids a
default-size dependency, while known descriptor errors still set errno. Its
bytes are actual guest memory; filesystem-size seek optimizations are not
performed by this model. Rebuffering
discards unread bytes at the underlying FD position without rewinding it.

Refills advance the kernel's shared open-description cursor; `ftell` subtracts
unread bytes. A read larger than the stream buffer bypasses that buffer.
`fread` returns complete element counts while retaining any final partial
object's bytes. Exact-length reads do not infer EOF. In this API 28 contract,
EOF remains set until cleared, but later reads still retry the descriptor.
`fseek` clears EOF on success and preserves the error indicator; `rewind`
clears both. `fflush`/`fflush_unlocked` on a read-only FILE return EOF/EBADF
without discarding buffered input. A null argument flushes all output streams
and retains a failure while continuing with the remaining streams.

`fdopen` adopts the existing FD without duplicating or resetting it. `dup`
aliases and raw syscalls see the same kernel cursor. Closing the FD does not
erase already buffered bytes; a later refill reports EBADF. `fclose` retires the
stream even when closing its FD fails. Buffered and direct `fread`, `fgets`,
`fgetc`/`getc` and unlocked aliases can suspend on a scheduled kernel read.
The libc continuation retains the original arguments, partial element/line
progress and refill phase, and completes the original import exactly once.
`__fread_chk` and `__fgets_chk` apply their compiler-supplied bounds before
entering the same continuation. Violations use the shared FORTIFY diagnostic
and abort sequence; fread multiplication overflow keeps its normal error
path, following [Bionic fortify](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r1/libc/bionic/fortify.cpp).
Every nested read keeps its own entry-time socket timeout; errno is set in the
resumed thread. Other guest threads run before idle time advances. A missing
input leaves the original import incomplete, including any bytes already copied.

An active read reserves that FILE until completion. Concurrent access by another
thread stops explicitly; FILE lock contention, explicit `flockfile` and racing
unlocked access are not modeled. Other FILE objects remain usable. Buffered
writes/flushes retain their existing immediate-transfer contract; this does not
add blocking output or sockets' missing default fstat metadata.

Transfers above the API 28 callback's signed-int extent, fdopen's close-on-exec
or append-flag mutation, `ungetc`, wide streams, `freopen`, custom callbacks
and standard FILE objects remain unsupported. Buffered copies validate consumed guest memory;
invalid pointers stop the workload. Direct reads preserve the kernel model's
partial-transfer/EFAULT behavior. This is a bounded byte-stream model, not
an implementation of the entire Bionic stdio ABI.

These independently authored models and synthetic callers follow the pinned
Android 9 [stdio entrypoints](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r61/libc/stdio/stdio.cpp),
[refill contract](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r61/libc/stdio/refill.c),
[buffer selection](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r61/libc/upstream-openbsd/lib/libc/stdio/makebuf.c),
[mode parsing](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r61/libc/upstream-openbsd/lib/libc/stdio/flags.c)
and [setvbuf behavior](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r61/libc/upstream-openbsd/lib/libc/stdio/setvbuf.c).
Host stdio and host filesystem calls do not satisfy guest reads.

`fwrite`, `fputs` and their unlocked aliases share these FILE objects. Full,
line and unbuffered modes retain actual guest bytes and flush through kernel
`write`; `fclose` flushes before closing, even when the flush fails. A failed
flush discards its pending count and sets the error indicator. Direct writes
preserve partial transfer/EFAULT semantics; invalid buffered memcpy inputs stop
instead of inventing a kernel errno. Read/write transitions follow API 28:
refilling flushes pending output, while switching to writing discards read-ahead
at the current FD offset. Use a seek when the logical read position must be
preserved. `ftell` flushes output before querying the cursor, including append
streams; it does not report a stale pre-append position. Refilling a line or
unbuffered stream flushes other line-buffered writers. Large `fread` requests
use the API 28 direct FD reader, bypassing these refill transitions. `fdopen` also works for
captured output FDs with explicit unbuffered mode; it does not materialize
`stdin`, `stdout` or `stderr` FILE objects.

The output transition contracts are pinned to AOSP's
[write setup](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r61/libc/upstream-openbsd/lib/libc/stdio/wsetup.c)
and [byte writer](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r61/libc/upstream-openbsd/lib/libc/stdio/fvwrite.c),
with independent model code and synthetic tests.

### Live process observations

The optional [live proc and file metadata contract](linux-live-proc.md) supplies
maps, task/status, fdinfo and FD links from the shared Linux owners. Bionic
FILE/DIR buffering observes the same records as raw calls. Explicit tracked
memory files maintain complete stat metadata using the virtual realtime clock.
Unknown status fields, proc inode metadata and broader filesystem policies
remain explicit boundaries; a live view does not imply complete Android procfs.

### Directory streams

`opendir`, `fdopendir`, `readdir`/`readdir64`, `closedir`, `dirfd`, `telldir`,
`seekdir` and `rewinddir` use the shared Linux directory descriptions described
in [the file contract](process-emulation.md#directories-and-live-fd-links).
DIR tokens are opaque, and their guest record buffer holds 15 LP64 `dirent`
slots, matching the pinned [API 28 entrypoints](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r61/libc/bionic/dirent.cpp).
The kernel cursor advances on buffer refill; `telldir` returns the last
consumed record's cookie. `fdopendir` adopts the FD without resetting it.
Seek/rewind discard the Bionic cache at their specified success boundaries;
EOF preserves errno. Closing the underlying FD does not erase buffered records.
Raw `getdents64`/`__getdents64` and `syscall` use the same kernel owner.
Scandir, reentrant directory APIs, general symlink traversal and a public DIR
layout remain unmodeled. Enumeration order and unspecified inode identities
belong to the virtual workload, not to the host filesystem.

### Integer and byte scanning

`sscanf` and `vsscanf` share the formatting model's GP argument reader and
Android LP64 `va_list` rules. The scanner accepts `d i o u x X p n c s`, literal
characters, `%%`, ASCII whitespace, assignment suppression, decimal field
widths, and `hh h l ll j z t q` integer lengths. Android's `D` and `O` aliases
use `long`. `%n` records consumed input bytes without increasing the assignment
count. Suppression and widths on `%n`, and lengths on `%p`, `%c` or `%s`, are
unsupported.

Narrow `%c` consumes bytes without skipping whitespace or adding a NUL, with
default width one. A nonempty field shorter than its width still assigns the
available bytes. Narrow `%s` skips ASCII whitespace, consumes non-whitespace
bytes up to its optional width and adds a terminating NUL. Suppressed character
and string fields consume input without reading a destination argument. Their
pending output storage is charged to the same memory budget as integer fields.

The input is a bounded NUL-terminated guest byte string. A numeric field consumes
at most 512 bytes, including its sign and radix prefix. An incomplete `0x`
prefix consumes only the zero (and optional sign). Matching failures return the
assignment count; input exhaustion returns EOF when no assignment has occurred.
Earlier assignments survive either normal failure. Destination widths and
truncation follow Android LP64, and successful conversions preserve thread errno.

Floating-point, wide-character/string and scanset conversions, allocation, positional
arguments, malformed formats, and 64-bit conversion overflow stop explicitly.
Output that aliases input, format, or consumed argument storage also stops;
destinations may alias each other and are written in conversion order. All
formats, consumed pointers, and supported conversions are checked before
publishing writes. Invalid memory and unsupported calls do not publish partial
assignments or a successful return. This does not model libc's fault or overflow
side effects. Direct imports and dynamic symbols share implementation and
provider lifetime checks. Host scanf functions are never called.

The independently authored scanner follows Android 9's
[integer scanning behavior](https://android.googlesource.com/platform/bionic/+/android-9.0.0_r61/libc/stdio/vfscanf.cpp)
and [string input setup](https://android.googlesource.com/platform/bionic/+/android-9.0.0_r61/libc/upstream-openbsd/lib/libc/stdio/vsscanf.c).

### Explicit dynamic symbol catalogue

Supply exact library names and their available function symbols in the native
options. The same object works through C, CLI and Python:

```json
{"android": {
  "entry_symbol": "inspect_buffer",
  "libraries": {"libc.so": ["strlen", "memcmp"]}
}}
```

`dlopen("libc.so", RTLD_NOW)` now obtains an opaque guest handle. A subsequent
`dlsym(handle, "strlen")` returns a named guest trap that dispatches to the
existing bounded Bionic model. `android.native_calls` records the requested
`library` and `symbol` on the lookup, its returned address, and the same address
and provider on the later named call. Two providers have distinct traps even
when their function names agree. These addresses and handles are local model
identities, not host addresses or recovered original device addresses.

The catalogue defaults to empty. Library names match exactly, with no filesystem
search, dependency loading, aliases, constructors or host `dlopen`/`dlsym`.
There are at most 256 libraries and 4096 total function entries, with nonempty,
NUL-free names no longer than 1024 bytes and no duplicate functions per library.
Only functions are represented; data symbols and symbol versions need a fuller
linker model.

Supported flags are any combination of LP64 `RTLD_LAZY` (1), `RTLD_NOW` (2)
and `RTLD_NOLOAD` (4), including zero and NOLOAD alone, as accepted by API 28.
Unknown bits return a linker error; recognized GLOBAL/NODELETE requests stop
as unsupported. Repeated opens share a live handle and increment its reference
count. The last close invalidates that handle; a later open receives a new one.
Calls through a provider's trap while that provider is closed stop explicitly.
Missing libraries/symbols, closed or invalid handles, and a null symbol name
return a lookup error. `dlerror()` consumes the pending guest error pointer in
API 28 TLS slot 6 once; successful lookups do not clear an earlier error, and
`errno` is independent. Error message wording belongs to the model.

An optional `dladdr_observations` array supplies successful LP64 `dladdr`
queries. Each record requires `address`, `image_base`, `image_name`,
`symbol_name` and `symbol_address`. Addresses accept unsigned integers or hex
strings; a missing symbol is expressed by `symbol_name: null` and
`symbol_address: 0`. Query addresses must be unique and match exactly.

```json
{"android":{"entry_symbol":"inspect_buffer","dladdr_observations":[
  {"address":"0x40001004","image_base":"0x40000000",
   "image_name":"/guest/fixture.so","symbol_name":"symbol",
   "symbol_address":"0x40001000"}
]}}
```

A matching query writes the four LP64 fields and returns 1 while preserving
`errno` and pending `dlerror` state. Names are borrowed, stable, read-only guest
strings. Invalid output spans publish no partial `Dl_info`; changing or
unmapping retained strings makes subsequent queries fail explicitly. Missing,
empty and unmatched observations remain unsupported. These records neither
populate the library catalogue nor infer negative results, symbol membership
or host files. Record, string and aggregate byte limits have one authority in
`include/neverd/emulation/Limits.h`.

An optional `default_scope` supplies the complete ordered provider list for
`dlsym(RTLD_DEFAULT, name)` (handle 0 on LP64):

```json
{"android": {
  "entry_symbol": "inspect_buffer",
  "libraries": {"libfirst.so": ["strlen"], "libsecond.so": ["strlen", "memcmp"]},
  "default_scope": ["libsecond.so", "libfirst.so"]
}}
```

The first provider containing the requested function wins; reports retain its
library identity. Entries must be distinct exact names in `libraries`. An
omitted scope is unknown and stops explicitly; `[]` asserts an empty scope and
produces ordinary lookup errors. Merely listing a library in the catalogue or
opening it with `RTLD_LOCAL` does not add it to this search.

Scope providers are explicitly resident for the whole workload. Their functions
can be called before `dlopen`; `RTLD_NOLOAD` succeeds, and balanced opens/closes
preserve their handles and callable traps. A close without an outstanding open
returns a modeled error. Other providers retain the ordinary unload behavior
above. Each workload starts with fresh handles and linker errors.

This is a caller-supplied, fixed search snapshot. It must already incorporate
the applicable namespace, global/local group visibility and search order for
the workload; the model does not derive them from the input ELF, target SDK,
dependencies or caller PC. It supplies neither actual provider binaries nor
new function implementations. ELF import binding is unchanged by this scope.

`dlopen(NULL)`, `RTLD_NEXT`, `RTLD_GLOBAL`, `RTLD_NODELETE`,
Android linker namespaces and `android_dlopen_ext` remain unsupported. They
stop with a diagnostic rather than selecting a guessed process-wide scope.
`RTLD_NEXT` additionally requires an authenticated caller position.

ABI references: Android 9 [`dlfcn.h`](https://android.googlesource.com/platform/bionic/+/refs/tags/android-9.0.0_r1/libc/include/dlfcn.h),
[`dlsym`/`dlclose`](https://android.googlesource.com/platform/bionic/+/refs/tags/android-9.0.0_r1/linker/linker.cpp),
and [`dlerror`](https://android.googlesource.com/platform/bionic/+/refs/tags/android-9.0.0_r1/linker/dlfcn.cpp).

## API 28 pseudo-random sequences

`rand`/`random` share one guest process sequence; `srand`/`srandom` reset it
using the low 32 bits of the seed. The default 31-word additive generator,
signed seed expansion and 310 warm-up steps follow the pinned
[Android 9 random implementation](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r1/libc/upstream-netbsd/common/lib/libc/stdlib/random.c)
and [Bionic aliases](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r1/libc/bionic/rand.cpp).
An unseeded process starts with seed 1; seed 0 has its own sequence. Calls are
atomic within the guest scheduler and never use host entropy or host libc state.

`rand_r` updates exactly four guest bytes using the separate
[Android 9 recurrence](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r1/libc/upstream-netbsd/lib/libc/stdlib/rand_r.c),
retains the high bit in the stored seed and returns the low 31 bits. Invalid or
read-only seed memory stops explicitly; successful calls preserve errno.
`initstate` and `setstate` remain unsupported.
These deterministic sequences reproduce the pinned ABI; they are not entropy.

## API 28 mutexes

The Bionic model implements `pthread_mutexattr_init`, `destroy`, `gettype`,
`settype`, `getpshared`, `setpshared`, `getprotocol`, and `setprotocol`, plus
`pthread_mutex_init`, `destroy`, `lock`, `trylock`, and `unlock`. LP64 attributes
occupy eight bytes. Mutex objects occupy 40 bytes with four-byte alignment;
their guest bytes are authoritative, including static initializers. Ordinary
operations retain padding and reserved storage. Initialization clears all
40 bytes before interpreting an overlapping attribute, including when an
invalid type returns EINVAL.

Normal, recursive and error-checking mutexes retain their distinct behavior.
Error-checking self-lock returns EDEADLK; busy try-lock returns EBUSY;
recursive depth exhaustion returns EAGAIN; a non-owner unlock of a recursive
or error-checking mutex returns EPERM. These are direct pthread return values
and do not change errno. Ownership uses the same guest TID as `gettid`.
Destroyed-object use stops explicitly, following the API 28 target behavior;
older app-target compatibility is not modeled.

With guest scheduling enabled, contended locks suspend the original import
and mark the guest object contended. Unlock wakes one matching waiter in
round-robin order; a wake permits another acquisition attempt. The waiter
reloads guest state and permissions after restoring its CPU context, and
returns through its original event only after acquiring the lock. A competing
acquirer can make it wait again. Resumed acquisitions retain the contended
bit, so subsequent releases do not strand other sleepers. Recursive unlock
wakes only when its final level is released. Normal locks never use the
owner field. State snapshots are confined to a single modeled operation.

Without guest scheduling, blocking and wake transitions stop explicitly.
The process-shared bit is retained within the workload's single address
space; it does not introduce an external process. Priority inheritance, timed
operations and nonzero futex padding that would require an EAGAIN retry loop
remain unsupported. Invalid state, changed mutex attributes while suspended,
and denied memory fail without completing the pending lock. Complete write
spans are checked before changing state or ownership. No host mutex or
futex supplies guest behavior.

ABI references: Android 9 [`pthread_mutex.cpp`](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r1/libc/bionic/pthread_mutex.cpp)
and [`pthread_types.h`](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r1/libc/include/bits/pthread_types.h).
These declarations and state rules inform an independent implementation.

## API 28 unnamed semaphores

`sem_init`, `sem_destroy`, `sem_getvalue`, `sem_post`, `sem_trywait` and
`sem_wait` share the guest count word. The LP64 object occupies 16 bytes;
these operations access only its first aligned 32-bit word and preserve the
reserved bytes. The low bit records process sharing. The signed upper 31 bits
hold the count or the contended state. Initialization rejects values above
`0x3fffffff` before accessing the object; posting at that limit returns
`-1/EOVERFLOW`. An empty try-wait returns `-1/EAGAIN`. Success preserves TLS
errno. API 28 destroy returns zero without accessing the supplied object.

A blocking wait requires enabled guest-thread scheduling. Posting to a
contended word wakes all modeled waiters; each reloads shared RAM before
competing for a token. A runnable caller may consume a token first, leaving
a woken waiter asleep again with its original import still pending. Invalid
state, changed sharing or inaccessible storage on resumption fail explicitly.
A wait with no possible producer reports the existing guest-thread deadlock.
Shared semaphores support participants in this modeled process; this does not
create external process participants. Timed waits, named semaphores, signal
interruption and raw futex interoperability remain unsupported.

This independently authored model follows Android 9
[`semaphore.cpp`](https://android.googlesource.com/platform/bionic/+/android-9.0.0_r1/libc/bionic/semaphore.cpp)
and [`semaphore.h`](https://android.googlesource.com/platform/bionic/+/android-9.0.0_r1/libc/include/semaphore.h).

## API 28 thread attributes

`pthread_attr_init`, `destroy`, and the get/set pairs for `detachstate`,
`inheritsched`, `schedpolicy`, `schedparam`, `stack`, `stacksize`, `guardsize`
and `scope` operate on guest LP64 storage. The 56-byte, eight-byte-aligned
object keeps its padding and reserved bytes during initialization: only its
six fields are assigned. Defaults include a 1 MiB minus 16 KiB stack and a
guard of one guest page. Destruction fills all 56 bytes with `0x42`.

Getters write four-byte integers or eight-byte pointers/sizes as declared.
Inheritance flags take precedence over API 28's historical scheduling-policy
fallback. Stack-size-only assignment accepts any size at least 16 KiB;
assignment of a stack address and size additionally requires page alignment.
Stack addresses are opaque guest values. Guard sizes and scheduling policies
retain the supplied values without inventing validation absent from Bionic.
Invalid enums and sizes return EINVAL before accessing the attribute. Scope
operations ignore the attribute: system scope succeeds and process scope
returns ENOTSUP. These direct pthread error returns preserve errno.

The model checks all affected spans before publishing writes, and preserves
ordered reads/writes when `getstack` outputs overlap the attribute. Invalid
memory or alignment stops explicitly. Attribute assignment does not create a
thread or authorize a scheduling policy. The shared symbol catalogue also supplies
named dynamic calls through `dlsym` and enforces provider lifetime.

This independently implemented model follows pinned AOSP
[`pthread_attr.cpp`](https://github.com/aosp-mirror/platform_bionic/blob/196632fb3c59ebbf1184d791a3e7124dd0c3f22b/libc/bionic/pthread_attr.cpp),
[`pthread_types.h`](https://github.com/aosp-mirror/platform_bionic/blob/196632fb3c59ebbf1184d791a3e7124dd0c3f22b/libc/include/bits/pthread_types.h),
[`pthread.h`](https://github.com/aosp-mirror/platform_bionic/blob/196632fb3c59ebbf1184d791a3e7124dd0c3f22b/libc/include/pthread.h)
and [`pthread_internal.h`](https://github.com/aosp-mirror/platform_bionic/blob/196632fb3c59ebbf1184d791a3e7124dd0c3f22b/libc/bionic/pthread_internal.h).
`AndroidThreadAttributes.def` owns layout constants; the existing Android
symbol and diagnostic tables retain their respective vocabularies.

## Cooperative guest threads

The default `android.thread_limit: 1` preserves the single-thread contract.
Values 2 through 256 enable a deterministic guest scheduler and bound the
total identities created, including the entry thread. Retired identities are
not reused. `pthread_create`, `pthread_join`, `pthread_detach`, `pthread_self`,
`pthread_equal`, `pthread_exit`, `pthread_getattr_np`, and `pthread_gettid_np`
share the imported and dynamically resolved call paths.

Threads have separate saved CPU contexts, stacks, TPIDR_EL0, errno, linker
errors and callback continuations. They share guest memory, allocations,
library handles and the process destructor registry. Scheduling rotates at
`instruction_quantum`, a blocking join, thread completion or an explicit
[`sched_yield`](https://android.googlesource.com/platform/bionic/+/android-9.0.0_r1/libc/SYSCALLS.TXT).
A raw trap, `syscall` and the named import each return zero before the next
runnable guest thread runs. If no peer is ready, execution continues in
the caller. Other native calls consume the current quantum. The shared execution
budget is never replenished. This is cooperative single-core execution, not
SMP or a host pthread implementation. Normal, raw and variadic `gettid` and
mutex ownership use the same current identity; `getpid` remains process-wide.

The [Linux process options](process-emulation.md#linux-profile-semantics)
supply fixed `linux_kernel.resource_usage` counters and per-task
`linux_kernel.scheduling` observations. The API 28 Bionic entry points
`getrusage`, `times`, `sched_getscheduler`, `sched_getparam` and
[`sched_rr_get_interval`](https://android.googlesource.com/platform/bionic/+/main/libc/include/sched.h) use the same
observations as raw calls and `syscall`. Use the latter two paths for
`sched_getattr`. A thread ID in the observations becomes local only while
that thread is alive. For normal scheduling its nice value follows
`linux_priority`. A new thread copies its creator's current value, then
the two can change independently.

Creation admits normal scheduling and a model-allocated stack. Inherited and
historical API 28 flags retain their policy interpretation. Explicit stacks,
unknown flags and scheduling policies requiring unmodeled behavior stop.
Identity or memory capacity exhaustion returns EAGAIN without changing errno
or publishing a handle. Pointer faults remain failures. Stack and guard sizes
round to 4 KiB; each identity reserves a model address slot below a 64 MiB
ceiling. A PROT_NONE guard precedes writable stack bytes, and a separate TLS
page follows. `pthread_getattr_np` reports that actual model span, including
the guard, and preserves copied reserved attribute bytes. Handles are opaque
unmapped identities, distinct from TIDs; this does not reconstruct Bionic's
private TCB or its allocator-dependent placement. Changed TLS identity slots
or TPIDR_EL0 stop Bionic calls explicitly.

A join retains its original service continuation until the target finishes,
then publishes the full pointer result and releases its storage. Detached
threads release storage on completion. Invalid non-null or retired handles
fail at the API 28 target boundary; NULL lookup returns ESRCH, self-join
returns EDEADLK, and detached or already claimed targets return EINVAL.
If no thread is runnable, an admitted sleep can advance virtual time to its
deadline. With no such deadline, outstanding join, once, mutex or semaphore
waits produce an explicit unsupported stop.
Returning from a child start routine uses the same completion path as
`pthread_exit`, including its pointer result, JNI cleanup and join/detach
retirement. It does not require the initial SP: no guest caller resumes on
that terminal stack. With scheduling enabled, the selected entry still
requires its prepared return SP; native callbacks always require their saved
caller SP. This terminal behavior does not relax ordinary guest-call ABI
requirements or reconstruct Bionic's private startup frame.
`pthread_exit` returns its pointer to a joiner; raw `SYS_exit` terminates only
the current thread and leaves its pthread result zero. When the last thread
exits without an entry return, its low eight status bits become the workload
exit status. `exit_group` terminates
the workload. Guest cleanup handlers, TLS keys/destructors, exit during a
once/finalize callback, timers, cancellation,
interruption of synchronization/stdio waits, and clone remain
unsupported. No cleanup or completion is invented.

By default the selected entry's return stops observation, even with live
children. `android.drain_threads: true` continues those children under the
same limits. The entry's `return_value` remains visible if a later child stops
with an error. `android.threads` records identity, placement, waiting,
completion and retirement; completion of its initial row means the selected
invocation ended, not that the process exited. Named calls and raw services
include `thread_id`. Process-wide SIGKILL adds `termination_signal` to each
still-live thread, clears its waiting status and does not invent a return,
join completion, destructor or retirement. Previously completed thread history
and any completed entry return are retained. `android.trace_threads` partitions the existing PC trace
using zero-based `trace_index` and `thread_id`. Each new run consumes 16 bytes
of the remaining report allowance; insufficient allowance truncates trace
retention, not execution. Thread metadata reserves 128 bytes per allowed
identity in addition to the trace and memory snapshots.

These independently implemented API rules use AOSP Bionic revision
`196632fb3c59ebbf1184d791a3e7124dd0c3f22b`:
[`pthread_create.cpp`](https://github.com/aosp-mirror/platform_bionic/blob/196632fb3c59ebbf1184d791a3e7124dd0c3f22b/libc/bionic/pthread_create.cpp),
[`pthread_join.cpp`](https://github.com/aosp-mirror/platform_bionic/blob/196632fb3c59ebbf1184d791a3e7124dd0c3f22b/libc/bionic/pthread_join.cpp),
[`pthread_detach.cpp`](https://github.com/aosp-mirror/platform_bionic/blob/196632fb3c59ebbf1184d791a3e7124dd0c3f22b/libc/bionic/pthread_detach.cpp),
and [`pthread_exit.cpp`](https://github.com/aosp-mirror/platform_bionic/blob/196632fb3c59ebbf1184d791a3e7124dd0c3f22b/libc/bionic/pthread_exit.cpp).
They establish a bounded model contract, not native Android equivalence.

## Evidence and limits

`android.native_calls` records import arguments and nullable results.
`android.trace` records **admitted instruction attempts**, including service
instructions; it does not claim every attempt retired. `trace_limit` bounds
retention, and `trace_truncated` distinguishes an incomplete trace. Trace
storage plus requested memory snapshots must fit `output_limit`. Output streams
also obey the existing process output limit.

A trace demonstrates behavior for its explicit inputs. It is not proof of
unvisited branches or arbitrary input equivalence. Unknown services and CPU
instructions, invalid pointers, stack-check failures, and exhausted budgets
remain visible stops. No unsupported instruction is replaced by NOP.

## JNI native values and thread attachment

Set `"android":{"jni":true,...}` to enable the JNI 1.6 LP64 interface. The
strict Boolean defaults to false. `JNI_GetCreatedJavaVMs` exposes one guest VM;
`GetEnv`, attachment and detachment use the cooperative native thread ID.
Threads initially have no JNIEnv. A successful attachment creates a distinct
identity; an environment from another thread or a previous attachment fails.
The function tables are immutable guest storage, checked before each call.
Internal JNI entry names are not accepted as arbitrary ELF imports; calls must
enter a thunk owned by the prepared interface table.

This native value model supports intrinsic class identity, local/global
references, local frames, pending exceptions, UTF-16 and modified UTF-8 strings,
primitive arrays of all eight widths, and Object/String object arrays. Array
region copies preserve complete element bits; borrowed element copies obey
release, commit and abort modes. Borrowed strings require matching releases.
Pending-exception cleanup preserves both exception identity and borrowed values.
Slots not implemented stop with their standard JNI table index in the diagnostic.

The supported class set comprises Object, Class, String, Throwable, Exception,
Error, RuntimeException, NullPointerException, IllegalArgumentException, IndexOutOfBoundsException,
ArrayIndexOutOfBoundsException, StringIndexOutOfBoundsException,
NegativeArraySizeException, ArrayStoreException and OutOfMemoryError, plus the
primitive and Object/String array classes and the scalar Build.VERSION
projection described below. Unknown classes stop rather than
inventing an application class or assuming ClassNotFoundException. `ThrowNew`
admits only a null message for these intrinsic throwable classes.

Java execution includes the intrinsic methods and explicit integral DEX bodies
below. There is no general class loader, native-method registration, monitor, weak-reference,
critical/direct-buffer, GC or JIT model.
Attachment names/groups and VM destruction also remain unsupported. The model
retains at most 4096 objects and 4096 live references/borrows, with object storage
bounded by half the memory limit and 512 unique attachment identities per
workload. Exhaustion fails explicitly; it is not a claim about ART heap pressure.
Native child-thread exit requires detachment and all borrowed copies released.
Stopping observation at the selected main function's return is not a thread exit.

Invocation ordering and return statuses follow the pinned
[API 28 ART implementation](https://android.googlesource.com/platform/art/+/android-9.0.0_r1/runtime/java_vm_ext.cc).
In particular, zero-capacity VM enumeration copies no VM and reports zero, and
unsupported GetEnv versions leave its output untouched. Native values follow
[JNI functions](https://docs.oracle.com/en/java/javase/17/docs/specs/jni/functions.html)
and the [invocation interface](https://docs.oracle.com/en/java/javase/17/docs/specs/jni/invocation.html).
These are bounded protocol models implemented independently of ART, not a booted
Android runtime. See [device contracts](linux-device-contracts.md) for Binder and
GPU ownership shared with raw Linux syscalls.

ART-specific JNI value boundaries follow the pinned [API 28 JNI owner](https://android.googlesource.com/platform/art/+/refs/tags/android-9.0.0_r1/runtime/jni_internal.cc)
and [UTF conversion contract](https://android.googlesource.com/platform/art/+/refs/tags/android-9.0.0_r1/libdexfile/dex/utf.cc).
`NewStringUTF` accepts null and valid four-byte Unicode sequences; a complete
surrogate pair encodes as four bytes, while an isolated UTF-16 surrogate unit
encodes as three. `GetStringUTFChars` on null leaves `isCopy` untouched. Malformed
encodings still fail explicitly. Negative array construction and an incompatible
object-array initializer are JNI abort boundaries, represented by `runtime_failure`,
not recoverable Java exceptions. Array-region bounds and `SetObjectArrayElement`
type mismatches produce pending Java exceptions. Negative local-frame capacity
returns `JNI_ERR` without pushing a frame. These distinctions are tested separately.


### Intrinsic Java method execution

GetMethodID/GetStaticMethodID resolve opaque, VM-owned method IDs. Ordinary,
`V` and `A` calls share the same descriptor, receiver, invocation-kind and
return-type checks. GP varargs reuse the Bionic AAPCS64 reader, including stack
arguments; `A` calls read eight-byte jvalue carriers and consume only declared
primitive bits. Method IDs survive deletion of the lookup reference. A zero-arg
method does not read its argument pointer. Unknown method bodies stop with the
class, method and signature; they are not evidence for NoSuchMethodError.

The independently implemented, value-based subset is:

- Object.getClass/equals, including String's virtual equals override and explicit
  nonvirtual Object identity; Class.getName/isArray, with cached name identity.
- String.length/isEmpty/charAt/hashCode/equals/toString, concat, substring with
  one or two integer indices, compareTo(String), startsWith with optional offset,
  endsWith, indexOf(String) with optional starting index, getChars and toCharArray.
- String constructors for empty, String and char[] (whole array or offset/count),
  plus static valueOf for int, long, boolean, char and char[].

The operations compute UTF-16 values from the actual arguments and preserve
copy/alias behavior, 32-bit hash overflow, bounds and null exception ordering.
Boolean and minimum-integer literal identities, and Android's cached int strings
for -99 through 99, are retained separately from newly allocated value strings.
getChars validates its destination before writing and preserves it on exception.
Allocation shares the JNI object budget. String search also has a finite work
budget. This intrinsic catalogue does not infer application methods or arbitrary
class initializers. Explicit supplied DEX bodies use the separate executor below.

Semantic references are the pinned Android 9
[String](https://android.googlesource.com/platform/libcore/+/android-9.0.0_r1/ojluni/src/main/java/java/lang/String.java),
[Class](https://android.googlesource.com/platform/libcore/+/android-9.0.0_r1/ojluni/src/main/java/java/lang/Class.java),
[Integer](https://android.googlesource.com/platform/libcore/+/android-9.0.0_r1/ojluni/src/main/java/java/lang/Integer.java),
[Long](https://android.googlesource.com/platform/libcore/+/android-9.0.0_r1/ojluni/src/main/java/java/lang/Long.java)
and JNI invocation contracts linked above. No host Java runtime is invoked.


### Android version fields

With `android.jni`, the bounded `android/os/Build$VERSION` scalar projection
reads the same explicit `android.properties` snapshot as Bionic. It admits
`INCREMENTAL`, `RELEASE`, `BASE_OS`, `SECURITY_PATCH`, `SDK`, `SDK_INT`,
`FIRST_SDK_INT`, `PREVIEW_SDK_INT`, `CODENAME` and
`MIN_SUPPORTED_TARGET_SDK_INT`. String defaults and signed 32-bit parsing follow
[API 28 Build](https://android.googlesource.com/platform/frameworks/base/+/android-9.0.0_r1/core/java/android/os/Build.java),
[SystemProperties JNI](https://android.googlesource.com/platform/frameworks/base/+/android-9.0.0_r1/core/jni/android_os_SystemProperties.cpp)
and [ParseInt](https://android.googlesource.com/platform/system/core/+/android-9.0.0_r1/base/include/android-base/parseint.h).
Missing/empty values use the field's platform default; an invalid/overflowing
integer becomes zero. Decimal leading zeroes are not octal, and hexadecimal
requires `0x`/`0X` at the original start of the property.

JNI and supplied DEX instructions use the same Runtime field and heap identity.
Nonempty property Strings are separate from interned literals; a default keeps
its literal identity. Repeated reads and detach/reattach retain the field value.
Final writes, wrong accessors, forged identities, unknown fields, malformed
property encodings and exhausted budgets fail explicitly.

This is a read-only scalar view of platform state, not execution of the full
framework class initializer, enclosing `Build` class, array/resource-version
fields or a host boot classpath. Changing property values does not change the
API 28 execution profile. Supplied DEX still cannot replace platform classes.
No application context, registration, service reply or SDK-private cache is
created by this projection.

### Android system clocks

JNI and DEX share the API 28 `SystemClock.uptimeMillis()`,
`elapsedRealtime()` and `elapsedRealtimeNanos()` methods. Uptime reads explicit
Linux `CLOCK_MONOTONIC` input (ID 1); elapsed realtime reads `CLOCK_BOOTTIME`
(ID 7), including its independent epoch. The shared Linux clock owner accounts
native and Java instruction work and optional idle advancement once. These
methods require no application snapshot or host clock.

Both elapsed methods read the same nanosecond service; the millisecond method
truncates after reading it. As in API 28's
[native SystemClock implementation](https://android.googlesource.com/platform/system/core/+/android-9.0.0_r1/libutils/SystemClock.cpp),
all three conversions pass through signed nanoseconds. Missing clock input,
negative time and values beyond the nonnegative signed-nanosecond range stop
explicitly. No clock substitutes for another. Handler posting and MessageQueue
reads reuse the same uptime service and validation. Other `SystemClock` methods
remain unmodeled.

### ServiceManager lookup results and duration statistics

The API 28 [ServiceManager](https://android.googlesource.com/platform/frameworks/base/+/android-9.0.0_r1/core/java/android/os/ServiceManager.java)
model shares cache, Binder identities and initialization across JNI and DEX.
`android.application_snapshot.service_manager` admits `cache` entries with
nullable `name` and `binder`, and `binder_proxies` with positive unique `key`
and optional `warn_on_blocking`. An optional `native_binding` explicitly supplies
`fd`, `handle` and `alive` for synchronous BinderProxy transport;
see [native binding and reply ownership](android-application-runtime.md#servicemanager-cache-and-binder-state).
Java `Binder()` construction and owned `Parcel.writeStrongBinder` use the same
Linux memory and Binder owners. Local objects round-trip to their original Java
identity; bound proxies, null and handle zero retain their native wire rules.
Opaque holders do not expose a guest C++ object layout. Borrowed reply growth
copies live bytes and retains local/remote objects before queuing the original
buffer free. Native-only remote references retire through the same Linux driver
commands; Java proxy materialization reuses them. Capacity queries and explicit
reservation share the Dalvik heap budget. In-capacity writes retain the original
mapping permissions, including read-only memory failure. In-capacity strong
writes pass the original borrowed offset-table pointer to the shared Bionic
realloc owner; its allocation-ownership failure precedes buffer access, including
for an empty table. Data-capacity growth permits subsequent owned object writes.
Incoming Java transaction dispatch remains an explicit boundary.
Missing cache state is unknown; an explicit
empty array is a known empty cache. Non-null cache hits return their retained
identity without timing or changing the blocking flag. `initServiceCache`
copies entries through the shared HashMap model.

`manager_proxy` and `context_object` independently describe an existing
ServiceManagerProxy and the BinderInternal context result. Each is an optional
nullable Binder key. A known-null manager uses the explicit context Binder to
construct and retain a proxy. Unknown state stops at the boundary that needs it.

Cache misses may consume `lookup_results`, an array of at most 256 exact,
stable, successful semantic replies. Each entry requires all four fields:

```json
{"operation":"get","manager":7,"name":"alpha","binder":8}
```

`operation` is `get` or `check`; `manager` names the declared Binder behind the
proxy, and `name` is a Java String value or null. `binder` is a declared Binder
key or explicit null. Names are limited to 4096 encoded bytes. Duplicate
manager/method/name tuples, undeclared keys and malformed encodings are rejected
by shared admission. Unlisted queries remain unsupported; they never establish
service absence. These replies do not execute native Parcel/Binder transport,
simulate latency, or insert values into the Java cache. Successful non-null
results reuse the same Binder identities and apply `Binder.allowBlocking`.

`getService` measures duration with the shared boot clock and updates the
retained StatLogger arrays. It obtains UID through the shared Linux identity
owner, applies API 28 core/app thresholds and Java integer wrapping, and reads
uptime from the independent monotonic clock. `checkService` does not perform
these statistics updates. Slow/statistics EventLog records and all five
`EventLog.writeEvent` overloads use the explicit ordered
[event-write transcript](android-log-reader.md#event-write-contract), shared
with native `__android_log_bwrite`. Encoding, byte truncation and signed results
are modeled; missing writes and RemoteException handling remain unsupported.

BinderProxy's FAILED_TRANSACTION JNI path uses the separate explicit
[text-write transcript](android-log-reader.md#text-write-contract), shared
with native `__android_log_write`, `__android_log_buf_write` and the shared
print/vprint/buf_print formatting entries. It logs before
creating the checked exception and message, preserves proxy liveness, and
retains earlier reply-Parcel state when log input is missing.

[StatLogger](https://android.googlesource.com/platform/frameworks/base/+/android-9.0.0_r1/core/java/com/android/internal/util/StatLogger.java)
`logDurationStat(int,long)` updates counts, total/max duration, and per-second
statistics in the retained Java arrays. It preserves signed comparisons,
wrapping arithmetic, the strict next-tick comparison, and partial effects before
array/clock failures. Invalid event IDs stop at the unmodeled diagnostic-logging
boundary. Dump/reporting methods and arbitrary platform logging remain unmodeled.

### Class lookup and native registration

API 28 `FindClass` resolves a class without executing `<clinit>`. Native
registration also does not initialize it. These boundaries follow
[ART JNI](https://android.googlesource.com/platform/art/+/android-9.0.0_r1/runtime/jni_internal.cc)
and [ClassLinker](https://android.googlesource.com/platform/art/+/android-9.0.0_r1/runtime/class_linker.cc).

The shared Android hierarchy includes the public final `android.os.ServiceManager`
class with `java.lang.Object` as its superclass. Class identity, assignability
and reference-array queries do not initialize it. Active uses, including JNI
method/field ID lookup and `AllocObject`, run its modeled API 28 initialization
once through the shared Dalvik owner. Initialization reads property thresholds,
constructs the shared HashMap and StatLogger, and retains class and field state.
It requires explicit boot-clock input and does not infer a service registry.
This type metadata does not admit other unknown Android classes.

Unknown classes remain explicit stops. A workload may supply
`android.jni_class_lookup_failures`, mapping exact slash-separated, non-array
class names to `java/lang/ClassNotFoundException` or
`java/lang/NoClassDefFoundError`. Each matched lookup returns null and leaves
that fresh pending exception, with no message/cause payload. This is an explicit
negative result supplied by the external loader contract; missing DEX alone
never declares absence. At most 4096 entries with names of at most 1024 bytes
are admitted. Known intrinsic or supplied DEX classes cannot be shadowed, and
JNI must be enabled. Unlisted names, arbitrary loader objects, custom delegation,
multiple defining loaders and dynamic classpath mutation remain unmodeled.

`RegisterNatives` binds names and full signatures to native declarations in the
supplied class/superclass chain. It retains the original declaring owner,
replaces previous bindings, and preserves earlier entries if a later missing or
non-native method raises `NoSuchMethodError` with its API 28 detail message.
API 28's deprecated `!` signature
prefix is accepted. Zero-count registration is a no-op; null members, malformed
tables, negative counts and exhausted bounds fail explicitly. Each table and
retained inventory is limited to 4096 bindings. `UnregisterNatives` removes only
the specified class's declarations. Local-reference deletion and detach do not
retire bindings.

The process report's optional `android.jni_registrations` lists retained
`class`, `name`, `signature` and `address`, sorted by method identity, including
partial state at terminal failures. These are registered targets, not evidence
of method execution or of a deployed application's identity. This increment
admits registration only: native Java method invocation, special native ABIs,
implicit symbol lookup and registration against unmodeled platform declarations
remain explicit unsupported boundaries. Neither registration nor reporting
executes or rewrites the target.

## Explicit DEX methods and object state

With JNI enabled, `android.dex_images` accepts an array of complete hex-encoded
DEX images. This is an explicit classpath for this workload; the model never
searches the host, phone, APK store or network. The Android API 28 profile admits
versions 035, 037, 038 and 039, at most 16 images, 4096 supplied classes across
all images and 1 MiB of input, further
limited by the process memory allowance. The process JSON contract counts
up to 2 MiB of DEX hex outside its 64 KiB metadata budget. Escape overhead
still counts as metadata, and the total wire limit is shared with all other
payloads. The shared DEX reader checks container
checksums, metadata, instruction boundaries and code flow before native guest
constructors run. Duplicate definitions and platform class replacements fail.
The reader's existing annotation and format restrictions also apply.

`FindClass`, method lookup and field lookup bind supplied declarations and exact descriptors,
including inherited members.
Ordinary, V and A calls share the same JNI descriptor/argument owner as the
intrinsics. Method identities belong to this VM and survive local frame or
thread teardown. The execution contract supports static/instance methods,
constructors and nonvolatile integral/reference fields on finite supplied
class hierarchies, including public abstract interface declarations. Supported bodies include integer/wide constants and moves,
32/64-bit arithmetic and shifts, narrowing/sign extension, signed comparisons,
branches, packed/sparse switches, loops, recursion and static calls to supplied
methods. Integral arguments/results include boolean, byte, char, short, int and
long. All arithmetic uses Java wrapping and masked shift distances; minimum
integer divided by -1 wraps, and division by zero raises a pending
ArithmeticException for JNI to observe and clear.

Each workload retains its own class state across JNI calls, local-reference
deletion, detach/reattach and sequential calls from different guest threads.
DEX encoded field values (or zero defaults) are installed before `<clinit>`.
Method/field lookup, allocation, static invocation and static field instructions
initialize the declaring class once. `FindClass` only resolves the class, including
a previously resolved class whose initializer failed. Recursive initialization on the executing
thread can observe prepared or partially written values; it does not rerun the
initializer. `sget`/`sput` integral variants check the declared field width;
stores narrow byte/char/short values, and final stores are restricted to the
declaring initializer. Cross-class nonpublic members remain unsupported.

A modeled Java exception escaping `<clinit>` produces a pending
ExceptionInInitializerError; subsequent use of that erroneous class produces
NoClassDefFoundError. Nested initialization Errors propagate. Effects already
performed by Java code remain observable. An unsupported instruction, invalid
execution or exhausted resource budget terminates the workload rather than
being converted into a Java exception or silently restarting initialization.
Modeled throwables retain heap identity and explicit constructor messages,
without a complete ART cause/stack-trace object graph. Initialization follows the synchronous subset of
[Java class initialization](https://docs.oracle.com/javase/specs/jls/se25/html/jls-12.html#jls-12.4.2)
and [JNI initialization triggers](https://docs.oracle.com/en/java/javase/25/docs/specs/jni/functions.html#findclass).

Every DEX instruction consumes the existing native workload instruction budget
and deadline. Calls do not reset either budget. Recursion is bounded to 64
frames and a conservative frame-storage share of the stack/memory allowance;
resource exhaustion stops explicitly. Uninitialized registers, torn wide
values and incompatible results fail. Wide moves read both halves before an
overlapping write. Diagnostics name the method and DEX code-unit address.
DEX bodies execute synchronously inside their JNI call; this contract does not
preempt Java threads or equate bytecode steps with physical CPU/GPU timing.
Native scheduling and explicitly configured virtual clocks retain their owners.

DEX and JNI share a bounded heap, object identities, field values and array
storage. `new-instance`, direct/private calls, virtual/interface dispatch,
`invoke-super`, `iget`/`iput` and reference static fields execute supplied bodies.
Objects include inherited fields and methods resolve from declared and actual
types. Superclasses initialize before subclasses; static members retain the
state of their declaring class. JNI ordinary calls select the actual override,
while nonvirtual calls validate and execute the named class's resolved method.
Direct `this`/super constructor chains keep one object identity, with initialization
completed only after the outer constructor returns. Uninitialized objects can
be moved but cannot escape through calls, fields or returns; arbitrary
constructor self-escape remains outside the profile. JNI `AllocObject` explicitly creates
zeroed storage without running the constructor; `NewObject` ordinary/V/A runs it.

Reference registers remain distinct from integers (only literal zero can also
serve as null). `new-array`, `filled-new-array`, `fill-array-data`, array length,
all integral/reference `aget`/`aput` variants, casts, instance tests and reference
equality share the same type rules. Arrays may contain supplied instances or
other arrays; primitive arrays are not coerced across component types. Null,
bounds, negative DEX lengths, array-store and cast failures produce their Java
exceptions. JNI negative-length allocation retains its existing fatal contract.
JNI array borrows still copy back only under their requested release mode.

JNI GetFieldID/GetStaticFieldID and integral/reference accessor families resolve
opaque, workload-owned IDs against supplied declarations. They validate the
receiver, storage kind and accessor type; field lookup initializes the class.
JNI changes are visible to DEX and vice versa, including after detaching a native
thread. Final-field mutation through JNI is deliberately rejected. Object storage
is retained until workload teardown with finite byte/object limits; reaching a
model limit stops explicitly, without claiming that a real Java VM would throw
OutOfMemoryError. There is no garbage-collection or ART layout claim.

DEX string constants (including encoded static String values), reference class literals,
and the same bounded String/Object/Class value methods available through JNI
now execute in the shared runtime. UTF-16 preserves embedded NUL, supplementary
characters and isolated surrogates. Literal strings and `String.intern` share a
workload pool; class objects share identity with FindClass/GetObjectClass.
Supported throwable constructors accept no argument or a String message;
`Throwable.getMessage` returns that actual message identity.

Ordered typed catches, catch-all handlers, `move-exception`, explicit throws,
rethrows and compiled finally paths execute decoded control flow. Exceptions
from modeled arithmetic, arrays and library operations follow the same handler
selection. The original throwable survives JNI ExceptionOccurred/Throw and
catch/rethrow. Non-Java failures and budget stops cannot be swallowed by a catch.

This is a bounded interpreter, not complete ART. Float/double execution,
other encoded reference constants, default/static interface bodies, interface
fields, synchronization, volatile fields, cross-class nonpublic member access,
and external/native Java methods remain unsupported. The finite library catalogue
is explicit; an unknown method never supplies a guessed Java result.
Binder system-service implementations and GPU shaders are independent inputs
and are not supplied by admitting DEX.

The instruction contract follows the Android
[Dalvik bytecode specification](https://source.android.com/docs/core/runtime/dalvik-bytecode)
and [DEX format](https://source.android.com/docs/core/runtime/dex-format).
`test_android_dex_runtime.py` compiles original Java fixtures with javac and D8,
then compares the JVM's class-file results with JNI calls into those DEX bodies.
`test_android_dex_state.py` compares every value and exception type in repeated
calls, reversed cyclic initialization, retained state after failure, reattachment
and sequential guest-thread execution against independently run Java class files.
`test_android_dex_objects.py` compares JVM values with constructors, instance
calls, typed field access, reference identity, primitive/object/nested arrays,
copy-back, global references across reattachment and recoverable Java exceptions.
It also tests invalid field IDs/accessor types, final writes and heap limits.
`test_android_dex_language.py` adds independent JVM checks for UTF-16 operations,
interning, thrown-object identity, ordered handlers, finally effects, repeated
unwinding, inherited fields and class/interface/super/JNI nonvirtual dispatch.
The JVM and D8 prepare/check fixtures only; NeverD execution uses neither.

## Offline address resolution and TCP

Explicit `android.resolver_queries` and `linux_network` inputs allow bounded
`getaddrinfo`/`freeaddrinfo`, `inet_ntop`/`inet_pton`, socket creation, timeout
options, connect and scalar
stream I/O. See [offline network contracts](linux-network-contracts.md) for the
API 28 layout, ownership checks, errno, descriptor aliases and unsupported
boundaries. No host DNS or sockets are used.

### Error text storage

`strerror` interprets the low 32 argument bits as a signed error number and
preserves errno. Known errors borrow process-owned, initially read-only strings;
unknown values use `Unknown error N` in reusable per-thread storage. Another
unknown call on that thread replaces its buffer; known calls and other threads
leave it unchanged. The buffer is separate from `dlerror` and ABI TLS slots.
Known calls return a pointer without reading the pointed-to bytes, so a guest
unmapping the text faults only if it later dereferences that pointer.

The text catalog is pinned to Android NDK 26.2.11394342's ARM64 `strerror.o`,
including codes 0 through 133 except 41 and 58. This is an explicit catalog
choice within the bounded native profile; its exact equivalence to every API 28
device has not been established. The original sysroot notices are retained in
[third-party notices](../THIRD_PARTY_NOTICES.md). Model addresses are placement
policy. Reentrant and locale variants remain unsupported. No host libc, locale,
errno or network supplies the result.

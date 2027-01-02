# Released Android GKI kernel contracts

NeverD prioritizes the released Android GKI 5.10–6.18 branches before broader
Linux kernel variants. Select a branch explicitly in a process request:

```json
{"linux_kernel":{"gki":"android17-6.18"},"linux_files":{"files":[],"descriptor_limit":16}}
```

The Android native profile's API 28 contract describes Bionic imports and does
not select a Linux kernel version. GKI selection controls the implemented
process-descriptor, vectored I/O, encoded CPU clock, extended-attribute
query, eventfd write, timerfd read, futex, `epoll_pwait2`, `F_DUPFD_QUERY` and `F_CREATED_QUERY` contracts. Descriptor polling uses
the shared Linux owner. The profile supplies no device, namespace, credentials
or process inventory. See [kernel images and modules](linux-kernel.md) for
the separate guest supervisor entry point.
Existing unsupported services still stop explicitly. See the official
[GKI release policy](https://source.android.com/docs/core/architecture/kernel/gki-releases).

## Source pins

The catalogue in `LinuxGKIKernels.def` follows these formal `r1` release tags,
checked on 2026-10-07. Each linked immutable commit supplies `kernel/pid.c`,
`include/uapi/linux/pidfd.h`, `arch/arm64/configs/gki_defconfig`,
`kernel/fork.c`, `lib/iov_iter.c`, `fs/read_write.c` and the CPU clock sources
linked below. Extended-attribute ordering uses each pin’s `fs/xattr.c` and
`include/uapi/linux/limits.h`; syscall numbers use the generic UAPI and x64
syscall table. Flag values come from the UAPI and the syscall's validation,
rather than an Android API level or the host kernel.

| Request branch | Formal release tag | Pinned source commit | Admitted flags | Iovec import |
| --- | --- | --- | --- | --- |
| `android12-5.10` | `android12-5.10-2026-07_r1` | [b14525331e0d](https://android.googlesource.com/kernel/common/+/b14525331e0d5d335b037d6ed17d40424ed47b0a/kernel/pid.c) | `PIDFD_NONBLOCK` (`0x800`) | [Copy all metadata first](https://android.googlesource.com/kernel/common/+/b14525331e0d5d335b037d6ed17d40424ed47b0a/lib/iov_iter.c) |
| `android13-5.10` | `android13-5.10-2026-07_r1` | [b9c8cb19d426](https://android.googlesource.com/kernel/common/+/b9c8cb19d426ec591e0a34dcc2d8638147e4ebc1/kernel/pid.c) | `PIDFD_NONBLOCK` | [Copy all metadata first](https://android.googlesource.com/kernel/common/+/b9c8cb19d426ec591e0a34dcc2d8638147e4ebc1/lib/iov_iter.c) |
| `android13-5.15` | `android13-5.15-2026-09_r1` | [0b6028f1f30d](https://android.googlesource.com/kernel/common/+/0b6028f1f30da3c2143bb40eee912c4974108e5c/kernel/pid.c) | `PIDFD_NONBLOCK` | [Copy all metadata first](https://android.googlesource.com/kernel/common/+/0b6028f1f30da3c2143bb40eee912c4974108e5c/lib/iov_iter.c) |
| `android14-5.15` | `android14-5.15-2026-07_r1` | [9938d39e2fe9](https://android.googlesource.com/kernel/common/+/9938d39e2fe99593abe347df3b82ea2f85c83d1d/kernel/pid.c) | `PIDFD_NONBLOCK` | [Copy all metadata first](https://android.googlesource.com/kernel/common/+/9938d39e2fe99593abe347df3b82ea2f85c83d1d/lib/iov_iter.c) |
| `android14-6.1` | `android14-6.1-2026-09_r1` | [79480508eb1e](https://android.googlesource.com/kernel/common/+/79480508eb1eed09620f1cd5484dbfa4a677d0a9/kernel/pid.c) | `PIDFD_NONBLOCK` | [Copy all metadata first](https://android.googlesource.com/kernel/common/+/79480508eb1eed09620f1cd5484dbfa4a677d0a9/lib/iov_iter.c) |
| `android15-6.6` | `android15-6.6-2026-07_r1` | [5556e039c32f](https://android.googlesource.com/kernel/common/+/5556e039c32fa02b239611dc8e5ebb958a7f12e1/kernel/pid.c) | `PIDFD_NONBLOCK` | [Single-buffer path](https://android.googlesource.com/kernel/common/+/5556e039c32fa02b239611dc8e5ebb958a7f12e1/lib/iov_iter.c) |
| `android16-6.12` | `android16-6.12-2026-09_r1` | [894a317b5382](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/kernel/pid.c) | `PIDFD_NONBLOCK` and `PIDFD_THREAD` (`0x80`) | [Single-buffer path](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/lib/iov_iter.c) |
| `android17-6.18` | `android17-6.18-2026-09_r1` | [bab5f6aca819](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/kernel/pid.c) | `PIDFD_NONBLOCK` and `PIDFD_THREAD` | [Single-buffer path](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/lib/iov_iter.c) |

These pins define the current contract. A later release or backport needs source
verification and regression coverage before changing it. A selected released
GKI branch and an explicit absent `pidfd_open` observation contradict each
other and are rejected before image loading.

## CPU placement, system statistics and lock ownership

All eight pinned syscall tables agree on these LP64 numbers. Each row
uses the same [guest observations](process-emulation.md) for Linux traps
and Android's raw `syscall` entry.

| Call | x86-64 | arm64 | Result on success |
| --- | --- | --- | --- |
| `sysinfo` | 99 | 179 | Zero and a 112-byte structure, including padding |
| `getcpu` | 309 | 168 | Zero and up to two 32-bit stores |
| `sched_setaffinity` | 203 | 122 | Zero after applying the allowed mask to the selected thread |
| `rseq` | 334 | 293 | Register or unregister a per-thread area if explicitly enabled |
| `sched_getaffinity` | 204 | 123 | Number of mask bytes copied |
| `sched_yield` | 24 | 124 | Zero, with a handoff if another guest thread is ready |
| `getrlimit` | 97 | 163 | Zero and two LP64 resource limits |
| `prlimit64` | 302 | 261 | Zero for a supported query, with optional output |
| `sched_get_priority_max` | 146 | 125 | 99 for FIFO and RR, zero for other supported policies |
| `sched_get_priority_min` | 147 | 126 | 1 for FIFO and RR, zero for other supported policies |

The resource numbers and the two native words follow
[resource.h](https://github.com/torvalds/linux/blob/v6.12/include/uapi/asm-generic/resource.h)
and [kernel/sys.c](https://github.com/torvalds/linux/blob/v6.12/kernel/sys.c).
arm64 enables the older call through
[`__ARCH_WANT_SET_GET_RLIMIT`](https://github.com/torvalds/linux/blob/v6.6/arch/arm64/include/uapi/asm/unistd.h)
on the earlier branches, then the
[`rlimit` ABI](https://github.com/torvalds/linux/blob/v6.12/arch/arm64/kernel/Makefile.syscalls).
The modeled resource values are the fixed guest stack and file descriptor
limits. Limit changes are unsupported.

For policy 7, the [6.6 priority queries](https://github.com/torvalds/linux/blob/v6.6/kernel/sched/core.c)
return `EINVAL`, as do the 5.10, 5.15 and 6.1 pins.
[6.12](https://github.com/torvalds/linux/blob/v6.12/kernel/sched/syscalls.c)
and 6.18 recognize `SCHED_EXT` and return zero for both bounds.
Only this policy needs a selected GKI branch. The queries do not set
scheduling policy or run a scheduler extension.

At each pin, `include/uapi/linux/sysinfo.h` gives the field order and
`kernel/sys.c` clears the structure before populating it. The same source
attempts both requested `getcpu` stores even when the first faults.
`sched_getaffinity` validates the unsigned length before task lookup and
copies at most `cpumask_size()` bytes. See `kernel/sched/core.c` through
6.6 and `kernel/sched/syscalls.c` starting at 6.12. The [Bionic wrapper](android-native-emulation.md)
clears the remaining buffer on success and returns zero.
`sched_setaffinity` first reads a bounded, byte-sized mask, then checks
the task. See [per-thread CPU placement](process-emulation.md) for
`linux_kernel.cpu.allowed_cpus`, inheritance and migration.

Check `CONFIG_RSEQ` before selecting a registration layout. When
enabled, GKI branches through 6.1 use `cpu_id`, and 6.6, 6.12 and 6.18
use `extended`. A backport may independently change how `kernel/rseq.c`
clears a stale pointer on registration. Specify `clear_on_register`
from the matching source. The [process model](process-emulation.md)
also describes placement, concurrency IDs and the disabled case.

The [standalone module model](linux-kernel.md) uses the ordinary non-RT
mutex owner word at offset zero. Check `include/linux/mutex.h` and
`kernel/locking/mutex.c` through 6.6, then `include/linux/mutex_types.h`
and `kernel/locking/mutex.h` in 6.12 and 6.18. All reserve the low three
bits for waiters, handoff and pickup. `mutex_is_locked` masks them
when checking for an owner. A mutation stops on any of these flags
because it would need scheduler or wait-list state.

The [CPU file preparation](linux-kernel.md#prepare-process-options-from-the-image)
follows `drivers/base/cpu.c` in all eight releases. The possible, present
and online sets are distinct. The offline formatter subtracts online from
possible and appends any architecture-supplied range above `nr_cpu_ids - 1`.
The kernel maximum comes from `NR_CPUS - 1`, independent of the task mask.

## Wait queue helpers

The [standalone module](linux-kernel.md#manage-a-wait-queue) uses the
selected branch's `include/linux/wait.h` and `kernel/sched/wait.c` for
priority insertion and empty wakes. The lock layout is a separate input.
The table describes changes to `WQ_FLAG_EXCLUSIVE` by `add_wait_queue_priority`.
An empty `__wake_up` returns zero only when the function returns a count.

| Android branch | Priority bit | Ordinary priority insertion | Separate exclusive helper | `__wake_up` |
|---|---|---|---|---|
| 12 and 13 on 5.10 | none | unavailable | no | void |
| 13 and 14 on 5.15 | `0x20` | set exclusive | no | void |
| [14 on 6.1](https://android.googlesource.com/kernel/common/+/79480508eb1eed09620f1cd5484dbfa4a677d0a9/kernel/sched/wait.c) and 15 on 6.6 | `0x20` | set exclusive | no | count |
| 16 on 6.12 | `0x10` | set exclusive | no | count |
| [17 on 6.18](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/kernel/sched/wait.c) | `0x10` | preserve exclusive | yes | count |

## Completion helpers

[Immediate waits](linux-kernel.md#signal-and-consume-a-completion) use
the same LP64 counter and simple wait queue on all eight branches with
the supported lock layout. `wait_for_completion_state` is absent through
[Android 14 on 5.15](https://android.googlesource.com/kernel/common/+/9938d39e2fe99593abe347df3b82ea2f85c83d1d/kernel/sched/completion.c)
and available from
[Android 14 on 6.1](https://android.googlesource.com/kernel/common/+/79480508eb1eed09620f1cd5484dbfa4a677d0a9/kernel/sched/completion.c).
The module must still declare the qspinlock layout.

## Driver output buffers

The first four fields of `struct seq_file` in `include/linux/seq_file.h`
have the same order on all eight branches. In `fs/seq_file.c` a single
`seq_putc` can consume the last byte while `seq_write` treats an exact
fit as overflow. Through 6.6 a module can import `seq_puts` directly.
In 6.12 and 6.18 the inline wrapper selects `__seq_puts`, `seq_putc` or
`seq_write`. The [driver example](linux-kernel.md#write-a-seq_file-record)
checks the leaf functions directly.

## Device tree cells

Across the eight branches, `drivers/of/property.c` and `drivers/base/property.c`
read the same big-endian cells for 8, 16, 32 and 64-bit values. A successful
fixed-size device or firmware-node read returns zero. The variable-size
OF helpers return the number copied. A null output on the device or
firmware-node array helpers queries the count. The
[device tree example](linux-kernel.md#read-device-tree-cells) keeps the
original bytes so the caller can choose the appropriate width. For the
file view, check `drivers/of/fdt.c` for synthesized names and
`drivers/of/kobj.c` for restricted properties.

A flattened zero-byte flag has a value pointer. On the pinned 5.10 and
5.15 releases `of_property_read_string` checks that pointer, then fails
to find a terminator and returns `-EILSEQ`. The pinned 6.1 and later
releases check the length and return `-ENODATA`. The default follows the
latter behavior. The array helper and the device and firmware-node
string calls return `-ENODATA` for an empty flag on all eight releases.
A one-byte value of `00` is a valid empty string on every release.

For the [OF driver match](linux-kernel.md#match-a-device-tree-node-to-driver-modules),
the modalias builder is in `drivers/of/device.c` or `drivers/of/module.c`.
Across these releases `lib/vsprintf.c` formats the node name without a
unit address. `scripts/mod/file2alias.c` emits both the base alias and
a variant ending in `C*` to match compatible fallback lists.

## Module parameters

The [supervisor model](linux-kernel.md#standalone-module-helpers) uses
`environment.gki` to select the `kstrtobool` prefixes in `lib/kstrtox.c`
at the pins above. This setting is separate from the process model's
`linux_kernel.gki`. A resolved export runs in the guest.

The [`memscan` import](linux-kernel.md#parse-driver-strings) follows
`lib/string.c` at these pins. Both 5.10 branches compare the complete
`int` to each unsigned byte. Starting with 5.15 the search uses the
low byte of the argument. For example, searching for `0x161` in
`"ab"` over two bytes returns the end on 5.10 and the start on 5.15.

The [virtual heap](linux-kernel.md#allocate-virtual-kernel-pages) also
uses the branch for `kvmalloc` requests larger than one page. When the
ordinary arena has no block, both 5.10 branches and
[Android 14 on 5.15](https://android.googlesource.com/kernel/common/+/9938d39e2fe99593abe347df3b82ea2f85c83d1d/mm/util.c#598)
require all `GFP_KERNEL` bits for fallback.
[Android 13 on 5.15](https://android.googlesource.com/kernel/common/+/0b6028f1f30da3c2143bb40eee912c4974108e5c/mm/util.c#595)
and the 6.1 through 6.18 pins require `__GFP_DIRECT_RECLAIM`.
Omit `heap.kvmalloc_requires_gfp_kernel` when selecting a GKI.

When `driver_policy.debugfs` is `"off"`, both 5.10 branches return a dentry
from [`debugfs_create_bool`](https://android.googlesource.com/kernel/common/+/b14525331e0d5d335b037d6ed17d40424ed47b0a/fs/debugfs/file.c#888)
and [`debugfs_create_ulong`](https://android.googlesource.com/kernel/common/+/b9c8cb19d426ec591e0a34dcc2d8638147e4ebc1/fs/debugfs/file.c#623).
Disabled creation returns an error pointer. From 5.15 both
[functions return void](https://android.googlesource.com/kernel/common/+/0b6028f1f30da3c2143bb40eee912c4974108e5c/fs/debugfs/file.c#614).
Omit `driver_policy.debugfs_bool_ulong_dentry` when selecting a GKI.

The same selection sets the initial timeout for [recorded `msleep` and
`msleep_interruptible` calls](linux-kernel.md#replay-driver-delays).
Omit `msleep_extra_tick` when selecting a GKI. Through 6.6 the timeout
is `msecs_to_jiffies(msecs) + 1`. In 6.12 and 6.18 it is the converted
value alone. Check `kernel/time/timer.c` through 6.12 and
`kernel/time/sleep_timeout.c` in 6.18. The range helpers use the states
in `include/linux/sched.h` and the wrappers in `include/linux/delay.h`.

| GKI series | Accepted prefixes, case-insensitive |
|---|---|
| 5.10, 5.15 | `y/n`, `1/0`, `on/of` |
| 6.1, 6.6, 6.12 | The above plus `t/f` |
| 6.18 | The above plus `e/d` |

The helper looks at the second byte only for an initial `o`. No branch
selection is needed for a prefix that has the same result on every
supported branch. A version-dependent input without a selection stops
with a diagnostic. An independently observed
[`kstrtobool` mode](linux-kernel.md#standalone-module-helpers) can describe
a kernel whose prefix handling differs from the release pins. A workload
can select either that mode or the release contract.

## Counter sizes, descriptor identity and private waits

Both x86-64 and arm64 process profiles use the same released-branch table.
The kernel source for these differences is `fs/eventfd.c` and `fs/fcntl.c`
at each commit above.

| Selected GKI release | eventfd write larger than 8 bytes | `F_DUPFD_QUERY` |
|---|---|---|
| Android 12/13 on 5.10, Android 13/14 on 5.15, Android 14 on 6.1, Android 15 on 6.6 | Consume 8 bytes and return 8 | `EINVAL` |
| Android 16 on 6.12, Android 17 on 6.18 | `EINVAL` before reading the value | Return 1 for the same open description, 0 for a different one, `EBADF` for an invalid descriptor |

The pinned releases introduce [`F_CREATED_QUERY`](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/fs/fcntl.c)
(1028) alongside `F_DUPFD_QUERY`. On Android 16 with 6.12 and Android 17 with
6.18, the creation query tests the open description's `FMODE_CREATED` bit.
A duplicate and its original agree. A fresh open of the same file returns 0.
On the older pins, both queries return `EINVAL` on ordinary descriptors
and `EBADF` on `O_PATH` handles. A closed descriptor returns `EBADF` on
every pin. Both queries require explicit GKI selection for a live descriptor.

A short eventfd write is invalid across the matrix. Outside the table an
oversized write needs `linux_kernel.eventfd_exact_write` set to a Boolean.
Combining that observation with `gki` is an input error. Descriptor identity
queries require a selected branch. A read consumes the counter before the
user copy, including a failing copy. Semaphore mode consumes one unit.

The same release pins supply `fs/pipe.c`, `fs/file.c`, `fs/timerfd.c`,
`fs/eventpoll.c`, `fs/read_write.c` and the classic futex implementation
in `kernel/futex/`. A classic private wake tests its signed count after
selecting a matching waiter, so a zero count can still wake one. This
behavior belongs to the classic syscall. The separate `futex_wake` honors a
zero count after validating the key.

| Selected GKI release | `futex_waitv` (449) | `futex_wake`, `futex_wait`, `futex_requeue` (454–456) |
|---|---|---|
| Android 12/13 on 5.10, Android 13/14 on 5.15 | `ENOSYS` | `ENOSYS` |
| Android 14 on 6.1, Android 15 on 6.6 | Compare low 32 bits of each value | `ENOSYS` |
| Android 16 on 6.12, Android 17 on 6.18 | Reject values above `UINT32_MAX` | 32-bit words with explicit masks or paired requeue descriptors |

The x86-64 tables and arm64 syscall lists at the pins above determine
availability. See the [6.1 wait queue](https://github.com/torvalds/linux/blob/v6.1/kernel/futex/waitwake.c),
[6.12 argument import](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/kernel/futex/syscalls.c)
and [6.18 flags](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/kernel/futex/futex.h).
NUMA placement requests stop as unsupported when a kernel recognizes the
flags. Earlier branches reject them. See [descriptor and futex waits](process-emulation.md#futex-and-descriptor-waits)
for the clock, signal and task boundaries.

## Implemented process-descriptor subset

Raw x64/AArch64 traps and Android Bionic's `syscall` share `LinuxServices` and
one workload-owned descriptor table. The model consumes the low 32 PID/flag
bits and rejects unknown flag bits or nonpositive signed PIDs with `EINVAL`
before reserving a descriptor. The current process and its cooperative threads
come from the guest thread owner. Other positive PIDs require an explicit
guest task observation. An omitted catalogue leaves foreign lookup unsupported.

The optional `tasks` array is a closed, fixed catalogue of additional live tasks
in this workload's guest PID namespace:

```json
{"linux_kernel":{"gki":"android17-6.18","tasks":[{"id":2000,"group_leader":true},{"id":3000,"group_leader":false}]},"linux_files":{"files":[],"descriptor_limit":16}}
```

The running process (PID 1000, group leader) is implicit, including for an empty
array. A valid positive PID outside a declared catalogue returns `ESRCH` before
descriptor allocation. A live nonleader without `PIDFD_THREAD` returns `EINVAL`
on the pinned 5.10–6.12 releases, and `ENOENT` on
[the pinned 6.18 release's `pidfd_prepare`](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/kernel/fork.c).
With the accepted thread flag, the 6.12 and 6.18 releases can open the declared
live nonleader. Flag validation still precedes all target lookup.

Every entry requires an integer `id` in 1..2147483647 and a Boolean
`group_leader`. At most 4096 entries are admitted. Duplicate IDs, extra fields,
an observed nonleader PID 1000 and identities reserved for future Android
children are rejected. Explicit priority observations must name tasks present
in this catalogue or the running process. The fixed catalogue can coexist
with cooperative threads (`thread_limit > 1`). Selecting a GKI release
enables pidfd operations.

A request must declare `linux_files` so the same descriptor limit and ownership
apply to regular files and process descriptors. Allocation uses the lowest
free number; exhaustion returns `EMFILE`, `close` releases it, and a second
close returns `EBADF`. Closing a standard stream permits that number to be
reused. No host pidfd, filesystem or process lookup runs.

On a valid pidfd, scalar `read` and `write` return `EINVAL` before payload
access, and `lseek` returns `ESPIPE` after validating the seek origin.

### Copy between regular files

For LP64 guests, `fallocate` uses syscall 285 on x86-64 and 47 on arm64.
Use `fallocate` or `fallocate64` in API 28 native profiles to reserve or
release ranges in [tracked memory files](process-emulation.md#explicit-memory-files).

For LP64 guests, `sendfile` uses syscall 40 on x86-64 and 71 on arm64.
`copy_file_range` uses 326 and 285 respectively. Both share the
[Linux file offsets and write reservations](process-emulation.md#explicit-memory-files).
The API 28 native profiles also accept `sendfile` and `sendfile64` by name.
Use `syscall` or a raw trap for `copy_file_range`.

### Vectored reads and writes

The [positioned calls](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/fs/read_write.c)
use these LP64 syscall numbers across all eight pins.

| Calls | x86-64 | arm64 |
|---|---:|---:|
| `pread64` / `pwrite64` | 17 / 18 | 67 / 68 |
| `preadv` / `pwritev` | 295 / 296 | 69 / 70 |
| `preadv2` / `pwritev2` | 327 / 328 | 286 / 287 |

With a valid regular file and offset, positioned vectors apply the same
mode and import order below. All listed branches admit `RWF_APPEND` on regular
files. For a nonempty transfer [`RWF_NOAPPEND`](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/include/linux/fs.h)
requires 6.12 or 6.18. Earlier branches return `EOPNOTSUPP`. Offset
`-1` on v2 selects the shared cursor. Other negative offsets return
`EINVAL` before looking up the descriptor.

Descriptor lookup precedes guest memory access. For an open descriptor the
order then depends on the pinned [VFS implementation](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/fs/read_write.c).

| Release | `readv` and `writev` with invalid array and no supported operation | `timerfd` with two 4-byte destinations |
|---|---|---|
| 5.10, 5.15, 6.1, 6.6 | Import first. A bad table address can precede a mode error. | The first destination is too small. `EINVAL` preserves pending ticks. |
| 6.12, 6.18 | Mode first. A pidfd returns `EINVAL` and a wrong-direction pipe returns `EBADF`. | One 8-byte count spans both destinations. |

All pins use the iterator interface for eventfd reads. A copy fault consumes
the count and returns `EFAULT` even after a successful prefix. The newer
[timerfd read iterator](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/fs/timerfd.c)
can instead return the nonempty prefix. Multiple blocking records in a
legacy timerfd vector stop explicitly. Unversioned reads use iterator
delivery and import vector metadata before checking the descriptor mode.

The pinned 5.10, 5.15 and 6.1 branches copy the entire iovec array before
rejecting negative lengths. An earlier negative length followed by inaccessible
metadata returns `EFAULT`. They validate original buffer extents before the
transfer cap, including for a single vector. The pinned 6.6, 6.12 and 6.18
branches read and validate descriptors sequentially, so that combination
returns `EINVAL`. Their single-buffer path caps the length before checking the
user extent; their multi-vector path still validates every original extent.
These are `copy_iovec_from_user`, `__import_iovec` and `import_ubuf` observations
from the linked immutable source pins. Missing GKI selection keeps the existing
single-buffer policy; it does not infer a kernel release.

### Descriptor results and lifetime

Bionic translates raw negative errors to `-1` and thread-local `errno`; a
successful call preserves `errno`. Descriptor flags and duplicates use the
same `fcntl` implementation as other files. `fstat` needs additional file
metadata. Pidfs ioctls and the lifetimes of foreign tasks remain unmodeled.

With a live local task, [`pidfd_getfd`](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/kernel/pid.c)
uses the guest's shared file table. Flags must be zero. The new descriptor
has `FD_CLOEXEC` and shares the original open description. An invalid
source returns `EBADF` even when the table is full. No host descriptor
lookup or cross-process access is available.

[`pidfd_send_signal`](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/kernel/signal.c)
accepts a null siginfo pointer. A signal number of zero checks the local
target. Ordinary signals enter the shared guest signal queues. A real pidfd
uses its thread or thread-group scope by default. A modeled process directory
from dynamic procfs selects the current group. The last two branches also
support an explicit thread or thread-group override and these special values.

| Release | Current thread | Current thread group |
|---|---|---|
| 5.10 through 6.6 | unavailable | unavailable |
| [6.12](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/include/uapi/linux/pidfd.h) | `-10000` | `-20000` |
| [6.18](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/include/uapi/linux/fcntl.h) | `-10000` | `-10001` |

Process-group targeting, supplied siginfo, access to foreign tasks and
thread-specific operations on an exited leader stop explicitly.

## Descriptor ranges and nanosecond epoll waits

Each pinned branch provides `close_range` (436) on x86-64 and arm64,
including [close-on-exec marking on 5.10](https://android.googlesource.com/kernel/common/+/b14525331e0d5d335b037d6ed17d40424ed47b0a/fs/file.c).
The [5.10 syscall table](https://android.googlesource.com/kernel/common/+/b14525331e0d5d335b037d6ed17d40424ed47b0a/arch/x86/entry/syscalls/syscall_64.tbl)
lacks `epoll_pwait2` (441). Both 5.10 profiles return `ENOSYS` before
examining the timeout. The pinned [5.15 implementation](https://android.googlesource.com/kernel/common/+/0b6028f1f30da3c2143bb40eee912c4974108e5c/fs/eventpoll.c)
and all later profiles support the [relative timespec](linux-network-contracts.md#poll-and-epoll-waits).
An explicit absent-call observation that contradicts the selected release
fails process preparation. These are raw calls, also available through
the API 28 `syscall` import.

## Descriptor status and presence

All eight pins provide `statx` (332 on x86-64, 291 on arm64) and
`faccessat2` (439 on both). Declaring either unavailable alongside a GKI
selection is a configuration error. The process owner uses the same
metadata for the raw calls and Bionic's `syscall`.

With `AT_EMPTY_PATH` and an open descriptor, an empty string works on
every pin. A null path gives `EFAULT` for `statx` and `newfstatat` through 6.6.
[Android 16 on 6.12](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/fs/stat.c)
accepts a null path for a nonnegative descriptor and `AT_EMPTY_PATH` alone.
`statx` first masks out the automount and synchronization bits. For
`newfstatat`, adding `AT_NO_AUTOMOUNT` gives `EFAULT`. Adding
`AT_SYMLINK_NOFOLLOW` bypasses the fast path in both calls.
[Android 17 on 6.18](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/fs/stat.c)
uses `getname_maybe_null` and accepts both combinations. Without a selected
release the null-path case stays unsupported. `faccessat2` reads the
pathname even with `AT_EMPTY_PATH` and a null pointer gives `EFAULT`.

## File mode changes

Use [`fchmodat2`](https://github.com/torvalds/linux/blob/v6.6/fs/open.c#L636-L665)
on Android 15 with 6.6, Android 16 with 6.12 or Android 17 with 6.18.
The 5.10, 5.15 and 6.1 profiles return `ENOSYS` before argument checks.
Outside the GKI profiles you can declare `fchmodat2` in
`linux_kernel.unavailable_syscalls`. An absence declaration conflicts
with a profile that provides the call. This selection does not affect
the older three-argument `fchmodat` or Bionic's named wrapper.

## Process-descriptor polling

Raw x64/AArch64 `ppoll`, x64 `poll` and Bionic named/variadic wrappers use
one descriptor owner. Polling does not require GKI selection; creating pidfds
still follows the selected kernel's contract. `linux_files.descriptor_limit`
supplies the guest RLIMIT_NOFILE bound. The low unsigned 32-bit `nfds` count
may not exceed it. Observed live pidfds have no readiness, negative descriptors
are ignored, and closed descriptors report `POLLNVAL` (`0x20`). Every nonzero
entry is counted separately, including repeated descriptors.

On 6.12 and 6.18 a cooperative nonleader opened with `PIDFD_THREAD` becomes
readable when its kernel task exits. Poll returns the requested `POLLIN` and
`POLLRDNORM` plus `POLLHUP`, even before the guest calls `pthread_join`.
An empty event mask receives the hangup. Epoll and `pselect6` use the same
lifetime. A fresh open, signal or descriptor transfer targeting the reaped
thread returns `ESRCH`. The leader remains poll-inactive while other threads
can still run. The cooperative scheduler never reuses a thread ID.

Regular-file readiness, scheduled TCP/UDP input, finite waits, raw ppoll timeout
copyback and Bionic timeout preservation are documented with the
[shared poll/epoll contract](linux-network-contracts.md#poll-and-epoll-waits).
Missing observations and unsupported descriptor kinds remain explicit stops.

The timeout is copied and validated before the mask and descriptor arguments.
A nonnull mask has its full-width size and readable extent checked before the
unsupported temporary-mask boundary. Null masks ignore the size argument.
All descriptor metadata is imported before readiness selection or output.
Only each 16-bit `revents` field is written, in entry order; a later fault
retains earlier stores. Mixed access within one field retains the shared
unsupported partial-copy boundary. The final user-range check also applies to
an empty array. A zero timeout is never written back, so a readable, read-only
zero timespec can succeed. The call does not read or advance any wall clock.

These rules were checked at all eight immutable release pins in `fs/select.c`:
`ppoll`, `do_sys_poll`, `do_pollfd`, `poll_select_set_timeout` and
`poll_select_finish`. See the pinned
[5.10 poll implementation](https://android.googlesource.com/kernel/common/+/b14525331e0d5d335b037d6ed17d40424ed47b0a/fs/select.c)
and [6.18 poll implementation](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/fs/select.c).
Live pidfd readiness follows `pidfd_poll` in the first six releases'
[fork implementation](https://android.googlesource.com/kernel/common/+/5556e039c32fa02b239611dc8e5ebb958a7f12e1/kernel/fork.c)
and the last two releases' pidfs implementation:
[6.12](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/fs/pidfs.c),
[6.18](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/fs/pidfs.c).
Exit and reaping notifications differ across those versions and are outside
the fixed-live-task subset. Temporary masks and signal delivery still require
further contracts. Finite waits can expire using the shared virtual clock;
this does not invent task exit or reaping events.

## Architecture-specific open flags and known path errors

The closed `linux_files` catalogue also admits `O_DIRECTORY` and `O_DIRECT`
when their result is determined before opening an observed file. ARM64 uses
`0x4000` for directories and `0x10000` for direct I/O; x64's generic ABI uses
the opposite values. All eight pinned ARM64 and generic UAPI headers agree:
see the [5.10 ARM64 header](https://android.googlesource.com/kernel/common/+/b14525331e0d5d335b037d6ed17d40424ed47b0a/arch/arm64/include/uapi/asm/fcntl.h),
[6.18 ARM64 header](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/arch/arm64/include/uapi/asm/fcntl.h)
and [6.18 generic header](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/include/uapi/asm-generic/fcntl.h).

For [anonymous memory files](process-emulation.md#explicit-memory-files)
all eight releases accept `MFD_CLOEXEC` and `MFD_ALLOW_SEALING`.
Select a GKI for `MFD_EXEC`, `MFD_NOEXEC_SEAL` or `F_SEAL_EXEC`.
Through [6.1](https://android.googlesource.com/kernel/common/+/79480508eb1eed09620f1cd5484dbfa4a677d0a9/mm/memfd.c)
these flags return `EINVAL`. From
[6.6](https://android.googlesource.com/kernel/common/+/5556e039c32fa02b239611dc8e5ebb958a7f12e1/mm/memfd.c)
through [6.18](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/mm/memfd.c)
the model uses `vm.memfd_noexec=0`. Mode defaults to `0777`.
`MFD_NOEXEC_SEAL` selects `0666` and starts with just `F_SEAL_EXEC`.
Combining it with `MFD_EXEC` returns `EINVAL`. Adding `F_SEAL_EXEC` to
a file with execute bits also seals shrink, grow, write and future write.
These bits affect metadata and data operations only.

For ordinary opens `O_NOFOLLOW` on a final symbolic link reports `ELOOP`.
Combining it with `O_DIRECTORY` gives `ENOTDIR`. Exclusive creation
returns `EEXIST`. Memory files and directories preserve `O_NONBLOCK`
across duplicates and discard `O_NOCTTY` on open.

For [`openat2`](process-emulation.md#explicit-memory-files), all eight
profiles accept `RESOLVE_CACHED`, including the
[5.10 backport](https://android.googlesource.com/kernel/common/+/b14525331e0d5d335b037d6ed17d40424ed47b0a/fs/open.c).
Starting with [6.1](https://android.googlesource.com/kernel/common/+/79480508eb1eed09620f1cd5484dbfa4a677d0a9/fs/open.c)
the service rejects `O_CREAT | O_DIRECTORY` with `EINVAL`. Older profiles
leave this creation mode unmodeled. Through
[6.12](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/fs/open.c)
the flag check clears internal bit 26.
[6.18](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/fs/open.c)
rejects it as an unknown flag.

With `O_PATH` (`0x200000`), `open` and `openat` retain only the path,
directory, no-follow and close-on-exec flags. `O_NOFOLLOW` is `0x8000` on
arm64 and `0x20000` on x86-64. The [path descriptor](process-emulation.md#explicit-memory-files)
can serve as a directory base or hold a declared final link. Polling it
produces `POLLNVAL`. All eight released versions include that bit in each
`pselect6` result mask, including the
[5.10 backport](https://android.googlesource.com/kernel/common/+/b14525331e0d5d335b037d6ed17d40424ed47b0a/fs/select.c)
and [6.18](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/fs/select.c).

The shared descriptor owner imports the pathname, checks descriptor capacity,
and then resolves the catalogue and any directory requirement. Known absent
paths return ENOENT; a regular file used as a directory returns ENOTDIR.
An opened file's direct-I/O support follows pathname resolution in the pinned
[5.10 open implementation](https://android.googlesource.com/kernel/common/+/b14525331e0d5d335b037d6ed17d40424ed47b0a/fs/open.c)
and [6.18 implementation](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/fs/open.c).
The catalogue does not declare a backing filesystem's direct-I/O capability,
so existing regular files with that flag retain an explicit unsupported
boundary. Directory opens with `O_DIRECT` also remain unsupported. These rules
also apply without a GKI selection; they do not infer procfs content or mounts.

## Extended-attribute query import and target errors

With explicit query import order and `linux_files` selection, raw x64/AArch64 `getxattr`,
`lgetxattr` and `fgetxattr` share the file owner with their three named Bionic
imports. The model admits errors determined by importing the attribute name
or resolving a declared target. Empty names and names with no terminator in
256 bytes return ERANGE; a valid name can contain at most 255 bytes. Import
stops at the first NUL. An unreadable name returns EFAULT.

The first seven released pins resolve the pathname or descriptor before
importing the name. The 6.18 pin imports the name first. Thus a closed FD and
empty name return EBADF on 5.10–6.12 and ERANGE on 6.18; a known missing path
and unreadable name return ENOENT and EFAULT respectively. The order is
source-pinned in [5.10 `path_getxattr` and `fgetxattr`](https://android.googlesource.com/kernel/common/+/b14525331e0d5d335b037d6ed17d40424ed47b0a/fs/xattr.c),
[6.12](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/fs/xattr.c)
and [6.18 `path_getxattrat`](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/fs/xattr.c).

GKI selection supplies this order from the release table. To declare only the
observed order without selecting the other GKI contracts, use:

```json
{"linux_kernel":{"xattr_query_import":"target-before-name"},"linux_files":{"files":[]}}
```

The other accepted value is `"name-before-target"`. The values are exact and
case sensitive. Supplying `gki` together with `xattr_query_import` is rejected,
even when they agree. Without either input, these queries remain unsupported.
This declaration
does not supply attribute values, permission or namespace policy, link
traversal, task observations or any other syscall's semantics. Explicit absence
observations such as `unavailable_syscalls:["pidfd_open"]` remain independent.
The name limit comes from each pin's
[UAPI limits](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/include/uapi/linux/limits.h).

Known absent paths return ENOENT and a regular file used as a directory returns
ENOTDIR in the selected order. Closed descriptors return EBADF after consuming
their low 32 bits. These failures do not access the value buffer or change file
cursors. Bionic alone converts raw negative errors to `-1` and `errno`.

### Read and list extended attributes

Use `linux_kernel.gki` or `linux_kernel.xattr_query_import` for `getxattr`, `lgetxattr` and `fgetxattr`. The path, link and descriptor forms of `listxattr`, `llistxattr` and `flistxattr` take no name and need no import order. Both families support raw x86-64 and arm64 calls, Bionic `syscall` and the six named Bionic functions.

Add `extended_attributes` to a regular file in `linux_files.files`. Each `queries` entry supplies either `bytes_hex` or a positive `errno` (1–4095). `list` gives visible names in exact order, each followed by NUL. Use `list_errno` instead for a failed listing. In the example, reading `user.kind` returns three bytes. Listing returns 22 bytes. A read of `user.hidden` stops because no result was supplied.

```json
{
  "linux_kernel":{"xattr_query_import":"target-before-name"},
  "linux_files":{"files":[{"path":"/fixture/attrs","bytes_hex":"616263",
    "extended_attributes":{
      "queries":[{"name":"user.kind","bytes_hex":"4100ff"},
                 {"name":"user.empty","bytes_hex":""},
                 {"name":"user.missing","errno":61}],
      "list":["user.kind","user.hidden"]}}]}
}
```

Size zero returns the required length. A short buffer returns `ERANGE` without changing guest bytes. An observed empty value or empty list returns zero. Renaming a file preserves its observations and readers keep their offsets. Other objects, link traversal, `getxattrat` and mutations remain unsupported.

Names have 1 to 255 bytes and contain no NUL. Each query set and list
has unique names and a 65,536-byte limit including terminators. Each value
is at most 65,536 bytes. Names and values count against the 16 MiB file
budget. These limits use the [Linux UAPI](https://github.com/torvalds/linux/blob/v6.12/include/uapi/linux/limits.h).
See the [kernel list operation](https://github.com/torvalds/linux/blob/v6.12/fs/xattr.c#L777-L840)
for size queries and copies.

## Implemented process CPU clock subset

With explicit GKI selection or an explicit `linux_kernel.tasks` catalogue,
`clock_gettime` and `clock_getres` accept negative process and thread clock
IDs for PROF, VIRT and SCHED. The low signed 32 bits select a target and
kind. Only `clock_gettime` needs an explicit timestamp in `linux_time`.
The current process is implicit. Other processes must be declared live group
leaders in the closed task catalogue before a clock sample can be supplied:

```json
{"linux_kernel":{"gki":"android17-6.18","tasks":[{"id":2000,"group_leader":true}]},"linux_time":{"advance_on_idle":true,"clocks":[{"id":1,"seconds":10,"nanoseconds":0},{"id":2,"seconds":3,"nanoseconds":4},{"id":-16006,"seconds":7,"nanoseconds":9}]}}
```

Omit `gki` when only the task catalogue and process CPU clock subset are
observed. An explicitly empty `tasks` array admits the current process and
observes foreign absence. This does not enable pidfd release semantics or
supply any clock samples.

Here `-16006` is PID 2000's SCHED clock. PROF and VIRT are independent
observations. For the current process, SCHED IDs 2, -6 (encoded PID zero) and
-8006 (PID 1000) share one sample. The corresponding PROF aliases are -8 and
-8008, and VIRT aliases are -7 and -8007. Duplicate aliases are rejected even
when their values agree. CPU seconds must be nonnegative and nanoseconds
normalized. Idle advancement leaves every CPU sample fixed while
advancing only declared wall clock IDs 0, 1, 4 and 7 from their own epochs. Instruction execution does not infer
CPU usage.

A process `clock_gettime` call can use the current nonleader TID to locate
its group. A process `clock_getres` call requires a leader or target zero. For foreign
targets, a closed catalogue's missing PID or live nonleader returns `EINVAL`
before destination access. An omitted catalogue leaves the lookup unsupported.
A known group without an explicit clock sample also stops unsupported before
accessing the destination. Invalid CPU clock kinds return `EINVAL`; valid
samples reach the shared user copy and can return `EFAULT`. Raw traps retain
negative errors, and Bionic alone updates errno and returns -1 on those errors.

These target and clock-kind rules follow `pid_for_clock`,
`posix_cpu_clock_get`, the clock dispatcher and clock-ID definitions at every
immutable release pin:

| Request branch | Process CPU clock source |
| --- | --- |
| `android12-5.10` | [b14525331e0d](https://android.googlesource.com/kernel/common/+/b14525331e0d5d335b037d6ed17d40424ed47b0a/kernel/time/posix-cpu-timers.c) |
| `android13-5.10` | [b9c8cb19d426](https://android.googlesource.com/kernel/common/+/b9c8cb19d426ec591e0a34dcc2d8638147e4ebc1/kernel/time/posix-cpu-timers.c) |
| `android13-5.15` | [0b6028f1f30d](https://android.googlesource.com/kernel/common/+/0b6028f1f30da3c2143bb40eee912c4974108e5c/kernel/time/posix-cpu-timers.c) |
| `android14-5.15` | [9938d39e2fe9](https://android.googlesource.com/kernel/common/+/9938d39e2fe99593abe347df3b82ea2f85c83d1d/kernel/time/posix-cpu-timers.c) |
| `android14-6.1` | [79480508eb1e](https://android.googlesource.com/kernel/common/+/79480508eb1eed09620f1cd5484dbfa4a677d0a9/kernel/time/posix-cpu-timers.c) |
| `android15-6.6` | [5556e039c32f](https://android.googlesource.com/kernel/common/+/5556e039c32fa02b239611dc8e5ebb958a7f12e1/kernel/time/posix-cpu-timers.c) |
| `android16-6.12` | [894a317b5382](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/kernel/time/posix-cpu-timers.c) |
| `android17-6.18` | [bab5f6aca819](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/kernel/time/posix-cpu-timers.c) |

The FD-clock discriminator and CPU clock routing also follow the pinned
[6.18 dispatcher](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/kernel/time/posix-timers.c)
and [clock-ID definitions](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/include/linux/posix-timers_types.h).
The pins' `init/Kconfig` enables POSIX timers by default, and their GKI
defconfigs do not disable it; see the pinned
[6.18 configuration default](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/init/Kconfig).
### Thread clocks and resolution

Thread SCHED input IDs 3, -2 and -8002 share the initial thread's sample.
Its PROF aliases are -4 and -8004. VIRT uses -3 and -8003. On a guest
query, ID 3 and encoded target zero always select the calling thread. A
second Android thread (TID 1001) uses -8010, -8011 and -8012 for SCHED,
VIRT and PROF. Reserve its slot with `android.thread_limit`. A slot alone
does not create a thread or copy the initial sample. A target outside the
local thread group, a future TID or a reaped TID fails with `EINVAL`.
The exited leader retains its identity while the thread group exists.

A valid `clock_getres` probe with a null output needs no timestamp.
The [resolution inputs](process-emulation.md#explicit-guest-clocks)
follow [coarse clocks](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/include/vdso/ktime.h),
[tick rounding](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/include/vdso/jiffies.h)
and [alarm RTC availability](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/kernel/time/alarmtimer.c).
FD-backed clocks, foreign thread observations and automatic CPU-time
accounting remain unsupported.

## Validation and next coverage

`LinuxPIDFDTests.cpp` also covers independent counter, timer and pipe
workloads, compare-before-sleep behavior, the futex syscall matrix, duplicate descriptor lifetime
and branch-specific write lengths. `AndroidPollTests.cpp` runs the two
LP64 calling conventions at O0/O2 with ordinary RELA, APS2 and RELR
fixtures. It checks direct and wrapper calls, TLS, stack arguments,
callbacks, suspended reads and writes, private futex masks, timeouts
and readiness after the last peer closes.

`LinuxPIDFDTests.cpp` executes independent x64/AArch64 ELF fixtures at O0/O2
across the available transports, for all eight branches. It checks versioned
flags, descriptor reuse/limits, regular-file coexistence, scalar/vector error
ordering, inaccessible later metadata versus earlier negative lengths,
single-vector cap versus original-extent checks, closed and omitted catalogues,
live nonleaders, absent targets before FD exhaustion, and retained unsupported
boundaries.
Its CPU clock cases check identity and output ordering, independent clock kinds,
explicit observation validation and separation from wall-clock idle advancement.
`AndroidSyscallTests.cpp` repeats ownership and raw/Bionic error encoding over
O0/O2 Android fixtures with ordinary, Android-packed and RELR relocations,
including the versioned vector import, task lookup and errno differences.
`AndroidTimeTests.cpp` checks named/raw process CPU clock output and canaries,
and the cooperative syscall fixture verifies the current nonleader TID alias.
Zero-timeout poll fixtures check live group and admitted nonleader pidfds,
negative/closed descriptors, low-32-bit counts, timeout and mask error ordering,
read-only timespecs, complete metadata import, ordered fault prefixes and
unchanged wall clocks. Android repeats readiness and raw/Bionic errno behavior
over all six relocation profiles.
Open-flag fixtures check architecture-specific directory/direct bits, combined
flags, narrow arguments, pathname faults, descriptor exhaustion and unchanged
cursors on all eight branches. Android repeats raw and all four named open
imports with independent errno checks, and retains existing-file boundaries.
Extended-attribute fixtures check all eight import orders, empty and overlong
names, name and pathname faults, page-edge terminators, low descriptor bits,
unchanged cursors and value-buffer canaries. The shared `linux_xattrs.c` fixture covers
binary values, zero-length queries, list order, reported errors and
unobserved names across both architectures and the Android packing profiles.

Source pins and these model executions are evidence for the specified syscall
subset. Native tests booting every pinned GKI image are not yet available.
Extend the released GKI matrix service by service, retaining version and
configuration differences and explicit workload observations, before treating
normal Linux distributions as an additional compatibility target.

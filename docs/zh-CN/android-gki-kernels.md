# 已发布 Android GKI 内核契约

NeverD 优先支持已发布的 Android GKI 5.10–6.18 分支，再扩展其他 Linux 内核变体。进程请求须显式选择分支：

```json
{"linux_kernel":{"gki":"android17-6.18"},"linux_files":{"files":[],"descriptor_limit":16}}
```

Android 原生配置的 API 28 契约描述 Bionic 导入，不决定内核版本。选择 GKI 会影响进程描述符、向量导入、编码的进程 CPU 时钟、扩展属性查询、事件计数器写入长度、`F_DUPFD_QUERY` 和 `F_CREATED_QUERY`。该选择不会加载镜像或推断设备、凭据及任务清单。需要读取镜像或调用内核函数时，参见[内核镜像与模块](linux-kernel.md)。发布背景见官方 [GKI 发布策略](https://source.android.com/docs/core/architecture/kernel/gki-releases)。

## 固定源码版本

`LinuxGKIKernels.def` 采用下列正式 `r1` 标签，核对日期为 2026-10-07。固定提交提供 `kernel/pid.c`、`include/uapi/linux/pidfd.h`、`arch/arm64/configs/gki_defconfig`、`kernel/fork.c`、`lib/iov_iter.c` 与 `fs/read_write.c`；标志值取自 UAPI 和系统调用校验，不来自 Android API 级别或宿主内核。 CPU 时钟的固定源码另见下表。

| 请求分支 | 正式发布标签 | 固定源码提交 | 允许的标志 | Iovec 导入 |
| --- | --- | --- | --- | --- |
| `android12-5.10` | `android12-5.10-2026-07_r1` | [b14525331e0d](https://android.googlesource.com/kernel/common/+/b14525331e0d5d335b037d6ed17d40424ed47b0a/kernel/pid.c) | `PIDFD_NONBLOCK` (`0x800`) | [先复制全部元数据](https://android.googlesource.com/kernel/common/+/b14525331e0d5d335b037d6ed17d40424ed47b0a/lib/iov_iter.c) |
| `android13-5.10` | `android13-5.10-2026-07_r1` | [b9c8cb19d426](https://android.googlesource.com/kernel/common/+/b9c8cb19d426ec591e0a34dcc2d8638147e4ebc1/kernel/pid.c) | `PIDFD_NONBLOCK` | [先复制全部元数据](https://android.googlesource.com/kernel/common/+/b9c8cb19d426ec591e0a34dcc2d8638147e4ebc1/lib/iov_iter.c) |
| `android13-5.15` | `android13-5.15-2026-09_r1` | [0b6028f1f30d](https://android.googlesource.com/kernel/common/+/0b6028f1f30da3c2143bb40eee912c4974108e5c/kernel/pid.c) | `PIDFD_NONBLOCK` | [先复制全部元数据](https://android.googlesource.com/kernel/common/+/0b6028f1f30da3c2143bb40eee912c4974108e5c/lib/iov_iter.c) |
| `android14-5.15` | `android14-5.15-2026-07_r1` | [9938d39e2fe9](https://android.googlesource.com/kernel/common/+/9938d39e2fe99593abe347df3b82ea2f85c83d1d/kernel/pid.c) | `PIDFD_NONBLOCK` | [先复制全部元数据](https://android.googlesource.com/kernel/common/+/9938d39e2fe99593abe347df3b82ea2f85c83d1d/lib/iov_iter.c) |
| `android14-6.1` | `android14-6.1-2026-09_r1` | [79480508eb1e](https://android.googlesource.com/kernel/common/+/79480508eb1eed09620f1cd5484dbfa4a677d0a9/kernel/pid.c) | `PIDFD_NONBLOCK` | [先复制全部元数据](https://android.googlesource.com/kernel/common/+/79480508eb1eed09620f1cd5484dbfa4a677d0a9/lib/iov_iter.c) |
| `android15-6.6` | `android15-6.6-2026-07_r1` | [5556e039c32f](https://android.googlesource.com/kernel/common/+/5556e039c32fa02b239611dc8e5ebb958a7f12e1/kernel/pid.c) | `PIDFD_NONBLOCK` | [单缓冲区路径](https://android.googlesource.com/kernel/common/+/5556e039c32fa02b239611dc8e5ebb958a7f12e1/lib/iov_iter.c) |
| `android16-6.12` | `android16-6.12-2026-09_r1` | [894a317b5382](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/kernel/pid.c) | `PIDFD_NONBLOCK` 和 `PIDFD_THREAD` (`0x80`) | [单缓冲区路径](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/lib/iov_iter.c) |
| `android17-6.18` | `android17-6.18-2026-09_r1` | [bab5f6aca819](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/kernel/pid.c) | `PIDFD_NONBLOCK` 和 `PIDFD_THREAD` | [单缓冲区路径](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/lib/iov_iter.c) |

这些固定版本定义当前契约；后续发布或回移必须先核对源码并补充回归。选择 GKI 却同时声明 `pidfd_open` 缺失属于矛盾配置，在加载映像前拒绝。

## CPU 位置、系统统计和互斥锁所有者

八个固定版本的 LP64 系统调用号一致。Linux 原始调用和 Android 的
`syscall` 入口共用[客户机观测值](process-emulation.md)。

| 调用 | x86-64 | arm64 | 成功结果 |
| --- | --- | --- | --- |
| `sysinfo` | 99 | 179 | 返回零，写入含填充的 112 字节结构 |
| `getcpu` | 309 | 168 | 返回零，按请求最多写入两个 32 位值 |
| `sched_setaffinity` | 203 | 122 | 设置目标线程掩码，成功返回零 |
| `rseq` | 334 | 293 | 启用后按线程注册或注销可重启序列区域 |
| `sched_getaffinity` | 204 | 123 | 返回实际复制的掩码字节数 |
| `sched_yield` | 24 | 124 | 返回零，有其他就绪的来宾线程时交出执行权 |
| `getrlimit` | 97 | 163 | 返回零，写入两个 64 位资源上限 |
| `prlimit64` | 302 | 261 | 成功查询时返回零，输出可省略 |
| `sched_get_priority_max` | 146 | 125 | FIFO 和 RR 返回 99，其他受支持策略返回零 |
| `sched_get_priority_min` | 147 | 126 | FIFO 和 RR 返回 1，其他受支持策略返回零 |

资源查询遵循 `kernel/sys.c` 和 `include/uapi/asm-generic/resource.h`。arm64 在早期分支通过 `__ARCH_WANT_SET_GET_RLIMIT` 启用 `getrlimit`，较新分支通过 `arch/arm64/kernel/Makefile.syscalls` 的 `rlimit` 项启用。支持读取固定的栈大小和文件描述符上限，不支持修改。

策略编号 7 在 5.10 到 6.6 的分支返回 `EINVAL`。6.12 和 6.18 识别 `SCHED_EXT`，上下限均为零。只有查询这一策略时需要选择 GKI 分支。这些查询不会修改调度策略或运行调度扩展。

各版本的 `include/uapi/linux/sysinfo.h` 定义字段次序，`kernel/sys.c`
先将结构清零再填值。同一文件中的 `getcpu` 即使第一次写入失败也会尝试第二次。
`sched_getaffinity` 先检查无符号长度再查找任务，最多复制 `cpumask_size()` 字节。
到 6.6 为止实现位于 `kernel/sched/core.c`，6.12 和 6.18 位于
`kernel/sched/syscalls.c`。[Bionic 封装](../android-native-emulation.md)成功时将缓冲区余下的字节清零并返回零。
`sched_setaffinity` 按字节读取有上限的掩码后再查找线程。`linux_kernel.cpu.allowed_cpus`、新线程继承和迁移规则见[进程模型](process-emulation.md)。

先核实 `CONFIG_RSEQ`。明确启用后，6.1 及更早的 GKI 分支使用 `cpu_id`，6.6、6.12 和 6.18 使用 `extended`。注册时是否清理旧指针可以单独回移，需按同一构建的 `kernel/rseq.c` 设置 `clear_on_register`。CPU、并发编号和关闭调用时的行为见[进程模型](process-emulation.md)。

[独立模块模型](linux-kernel.md)使用普通非 RT 互斥锁在偏移零处的所有者字。
到 6.6 为止可查阅 `include/linux/mutex.h` 和 `kernel/locking/mutex.c`，
6.12 和 6.18 对应 `include/linux/mutex_types.h` 和 `kernel/locking/mutex.h`。
各版本都以低三位表示等待者、交接和接收。`mutex_is_locked` 查询所有者时会屏蔽这三位。
修改锁时若发现这些标志，模型会停止，因为这需要额外的调度或等待队列状态。

[CPU 文件准备](linux-kernel.md)遵循八个分支的 `drivers/base/cpu.c`。可能、存在和在线集合各自独立。离线列表会从可能集合中减去在线集合，再追加体系结构报告的额外编号范围。内核上限取 `NR_CPUS - 1`，与任务亲和性无关。

## 等待队列助手

[独立模块](linux-kernel.md#管理等待队列)按所选分支的 `include/linux/wait.h` 和 `kernel/sched/wait.c` 处理优先入队和空队列唤醒。锁布局另行指定。下表列出 `add_wait_queue_priority` 对独占位的影响。仅当 `__wake_up` 的返回类型为计数时，空队列才返回零。

| Android 分支 | 优先位 | 普通优先入队 | 单设优先独占入口 | `__wake_up` |
|---|---|---|---|---|
| 12 和 13 的 5.10 | 无 | 不支持 | 否 | void |
| 13 和 14 的 5.15 | `0x20` | 设置独占位 | 否 | void |
| [14 的 6.1](https://android.googlesource.com/kernel/common/+/79480508eb1eed09620f1cd5484dbfa4a677d0a9/kernel/sched/wait.c) 和 15 的 6.6 | `0x20` | 设置独占位 | 否 | 计数 |
| 16 的 6.12 | `0x10` | 设置独占位 | 否 | 计数 |
| [17 的 6.18](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/kernel/sched/wait.c) | `0x10` | 保留独占位 | 是 | 计数 |

## 完成量助手

采用支持的锁布局时，8 个分支的[完成通知和立即等待](linux-kernel.md#发送和领取完成通知)具有相同的 LP64 计数器和简单等待队列布局。5.10 和 [5.15](https://android.googlesource.com/kernel/common/+/9938d39e2fe99593abe347df3b82ea2f85c83d1d/kernel/sched/completion.c) 没有 `wait_for_completion_state`，从 [Android 14 的 6.1](https://android.googlesource.com/kernel/common/+/79480508eb1eed09620f1cd5484dbfa4a677d0a9/kernel/sched/completion.c) 开始可以使用。独立模块仍须声明 qspinlock 布局。

## 驱动输出缓冲区

8 个分支中 `include/linux/seq_file.h` 定义的 `struct seq_file` 前四个字段顺序相同。`fs/seq_file.c` 中 `seq_putc` 可用完最后一个字节，`seq_write` 则把恰好填满视为溢出。到 6.6 为止模块可以直接导入 `seq_puts`。6.12 和 6.18 的内联包装按参数选择 `__seq_puts`、`seq_putc` 或 `seq_write`。[驱动示例](linux-kernel.md#写入-seq_file-记录) 直接检验各入口。

## 设备树数值

8 个分支中的 `drivers/of/property.c` 和 `drivers/base/property.c` 都按大端读取 8、16、32 和 64 位数值。
设备和固件节点接口固定长度读取成功时返回零，输出指针为空时查询元素个数。OF 变长接口返回复制的元素数。
[设备树示例](linux-kernel.md#读取设备树数值)保留原始字节，让调用者选择宽度。文件视图中自动生成的节点名称和属性访问限制分别见 `drivers/of/fdt.c` 和 `drivers/of/kobj.c`。

展开设备树后，零字节标志仍有值指针。固定的 5.10 和 5.15 分支中，`of_property_read_string` 检查指针后找不到终止符，返回 `-EILSEQ`。6.1 及后续分支会先检查长度，返回 `-ENODATA`，也是默认行为。数组辅助函数、设备和固件节点字符串接口在八个分支上都对零字节标志返回 `-ENODATA`。单字节 `00` 在八个分支上都是有效的空字符串。

[设备树驱动匹配](linux-kernel.md#按设备树节点查找驱动模块) 使用的别名生成逻辑见 `drivers/of/device.c` 或 `drivers/of/module.c`。这些版本的 `lib/vsprintf.c` 在格式化节点名时都去掉单元地址，`scripts/mod/file2alias.c` 同时生成基本别名和以 `C*` 结尾的变体，后者用于匹配还有后续条目的兼容字符串列表。

## 模块参数

独立模块可以在 `environment.gki` 中明确选择上表的固定发布版。这个字段只影响模拟的内核辅助函数，与进程模型的 `linux_kernel.gki` 分开。已绑定的导出执行来宾代码。

[`memscan` 导入](linux-kernel.md#解析驱动字符串)依据各固定版本的 `lib/string.c`。在 `"ab"` 的前两个字节中查找 `0x161` 时，两个 5.10 分支比较整个 `int`，返回末尾之后的地址。5.15 及以上分支比较低字节，返回起始地址。

[内核虚拟页](linux-kernel.md#分配内核虚拟页)也按分支决定 `kvmalloc` 能否回退。请求超过一页且普通堆没有足够大的块时，两个 5.10 分支和 [Android 14 的 5.15](https://android.googlesource.com/kernel/common/+/9938d39e2fe99593abe347df3b82ea2f85c83d1d/mm/util.c#598) 要求具备完整的 `GFP_KERNEL` 位。[Android 13 的 5.15](https://android.googlesource.com/kernel/common/+/0b6028f1f30da3c2143bb40eee912c4974108e5c/mm/util.c#595) 和 6.1 至 6.18 的固定版本只检查 `__GFP_DIRECT_RECLAIM`。指定 GKI 时省略 `heap.kvmalloc_requires_gfp_kernel`。

设置 `driver_policy.debugfs` 为 `"off"` 时，两个 5.10 分支中的 [`debugfs_create_bool`](https://android.googlesource.com/kernel/common/+/b14525331e0d5d335b037d6ed17d40424ed47b0a/fs/debugfs/file.c#888) 和 [`debugfs_create_ulong`](https://android.googlesource.com/kernel/common/+/b9c8cb19d426ec591e0a34dcc2d8638147e4ebc1/fs/debugfs/file.c#623) 返回目录项错误指针。从 5.15 起[两者均无返回值](https://android.googlesource.com/kernel/common/+/0b6028f1f30da3c2143bb40eee912c4974108e5c/fs/debugfs/file.c#614)。选择 GKI 时请省略 `driver_policy.debugfs_bool_ulong_dentry`。

此选择还决定[等待回放](linux-kernel.md#回放驱动等待)中 `msleep` 和 `msleep_interruptible` 的初始超时节拍数。选择 GKI 时需省略 `msleep_extra_tick`。到 6.6 为止，超时值为 `msecs_to_jiffies(msecs) + 1`。6.12 和 6.18 直接使用转换结果。到 6.12 为止实现在 `kernel/time/timer.c`，6.18 则在 `kernel/time/sleep_timeout.c`。范围等待使用 `include/linux/sched.h` 中的状态和 `include/linux/delay.h` 中的封装。

各版本 `lib/kstrtox.c` 中的 `kstrtobool` 都按前缀识别 `y/n`、`1/0` 和 `on/of`，忽略大小写。6.1、6.6 和 6.12 还识别 `t/f`。6.18 在此基础上增加 `e/d`。本地修改版可以按[实测输入](linux-kernel.md#模块参数转换)选择对应的 `kstrtobool` 模式。

## 打开文件时的创建记录

Android 16 的 6.12 内核和 Android 17 的 6.18 内核支持 [`F_CREATED_QUERY`](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/fs/fcntl.c)（1028）和 `F_DUPFD_QUERY`（1027）。前者检查这次打开是否创建了文件，后者比较两个描述符是否共用同一打开对象。较早的固定版本对普通描述符返回 `EINVAL`，对 `O_PATH` 返回 `EBADF`。失效的描述符始终返回 `EBADF`。对有效描述符发起这些查询时，必须显式选择 GKI。

## 路径描述符

在[匿名内存文件](process-emulation.md#explicit-memory-files)上，8 个版本都支持 `MFD_CLOEXEC` 与 `MFD_ALLOW_SEALING`。使用 `MFD_EXEC`、`MFD_NOEXEC_SEAL` 或 `F_SEAL_EXEC` 需要选定 GKI。截至 [6.1](https://android.googlesource.com/kernel/common/+/79480508eb1eed09620f1cd5484dbfa4a677d0a9/mm/memfd.c)，这些标志返回 `EINVAL`。[6.6](https://android.googlesource.com/kernel/common/+/5556e039c32fa02b239611dc8e5ebb958a7f12e1/mm/memfd.c) 至 [6.18](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/mm/memfd.c) 按 `vm.memfd_noexec=0` 建模，默认权限 `0777`。`MFD_NOEXEC_SEAL` 选择 `0666`，初始仅有 `F_SEAL_EXEC`，与 `MFD_EXEC` 同时使用返回 `EINVAL`。给带执行位的文件添加 `F_SEAL_EXEC` 也会禁止缩小、增长、写入和未来写入。这里仅模拟元数据和数据操作。

普通打开末级符号链接时，`O_NOFOLLOW` 返回 `ELOOP`，再加 `O_DIRECTORY` 返回 `ENOTDIR`，独占创建返回 `EEXIST`。内存文件和目录会在描述符副本之间共享 `O_NONBLOCK`，打开后去掉 `O_NOCTTY`。

[`openat2`](process-emulation.md#explicit-memory-files) 在八个版本上都接受 `RESOLVE_CACHED`，包括[回移该功能的 5.10](https://android.googlesource.com/kernel/common/+/b14525331e0d5d335b037d6ed17d40424ed47b0a/fs/open.c)。从 [6.1](https://android.googlesource.com/kernel/common/+/79480508eb1eed09620f1cd5484dbfa4a677d0a9/fs/open.c) 起，`O_CREAT | O_DIRECTORY` 返回 `EINVAL`。旧版不模拟这种创建方式。至 [6.12](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/fs/open.c) 为止，标志检查会清除内部第 26 位。[6.18](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/fs/open.c) 将它作为未知标志拒绝。

`open` 和 `openat` 收到 `O_PATH`（`0x200000`）时只保留路径、目录、不跟随链接和执行时关闭这四个标志。`O_NOFOLLOW` 在 arm64 上为 `0x8000`，在 x86-64 上为 `0x20000`。可以用[路径描述符](process-emulation.md#显式内存文件)进行相对目录查找，或引用已声明的末级符号链接。`poll` 返回 `POLLNVAL`。八个固定版本的 `pselect6` 在三个结果集合中都包含此位，见 [5.10 的回移实现](https://android.googlesource.com/kernel/common/+/b14525331e0d5d335b037d6ed17d40424ed47b0a/fs/select.c)和 [6.18 的实现](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/fs/select.c)。

## 复制普通文件

LP64 客户程序在 x86-64 和 arm64 上调用 `fallocate` 的系统调用号分别为 285 和 47。API 28 支持按名称导入 `fallocate` 和 `fallocate64`，可在[跟踪分配的内存文件](process-emulation.md#显式内存文件)中预留或释放指定区间。

LP64 客户程序在 x86-64 和 arm64 上调用 `sendfile` 的系统调用号分别为 40 和 71，`copy_file_range` 分别为 326 和 285。两者共用 [Linux 的文件游标和写入额度](process-emulation.md#显式内存文件)。API 28 的 Bionic 可以按名称导入 `sendfile` 和 `sendfile64`。调用 `copy_file_range` 时使用 `syscall` 或原始系统调用。

## 按偏移读写文件

8 个分支的[定点读写](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/fs/read_write.c)使用下列 LP64 调用号。

| 调用 | x86-64 | arm64 |
|---|---:|---:|
| `pread64` / `pwrite64` | 17 / 18 | 67 / 68 |
| `preadv` / `pwritev` | 295 / 296 | 69 / 70 |
| `preadv2` / `pwritev2` | 327 / 328 | 286 / 287 |

对有效的普通文件描述符和偏移，5.10 到 6.6 先读取向量，6.12 和 6.18 先检查读写权限。v2 的偏移 `-1` 选择共享游标。普通文件在各分支均支持 `RWF_APPEND`。非空传输使用 [`RWF_NOAPPEND`](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/include/linux/fs.h) 需要 6.12 或 6.18，较早分支返回 `EOPNOTSUPP`。其他负偏移在描述符查询前返回 `EINVAL`。详见[进程模型](process-emulation.md#显式内存文件)。

## 已实现的进程描述符子集

x86-64 和 arm64 上的原始系统调用与 Bionic 的 `syscall` 共用 `LinuxServices` 和来宾描述符表。PID 和标志只取低 32 位。未知标志或非正的有符号 PID 在分配描述符前返回 `EINVAL`。进程自身和协作式线程由来宾线程模型提供。外部任务可通过 `tasks` 声明为来宾 PID 命名空间内固定且封闭的存活任务清单。

```json
{"linux_kernel":{"gki":"android17-6.18","tasks":[{"id":2000,"group_leader":true},{"id":3000,"group_leader":false}]},"linux_files":{"files":[],"descriptor_limit":16}}
```

当前进程 PID 1000 隐式存在，空数组也包含它。未提供清单时，外部目标查找仍不支持；显式清单之外的有效正 PID 在分配描述符前返回 `ESRCH`。未带 `PIDFD_THREAD` 的存活非首领，在固定的 5.10–6.12 版本返回 `EINVAL`，在 [6.18 的 `pidfd_prepare`](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/kernel/fork.c) 返回 `ENOENT`。6.12／6.18 接受线程标志时可打开已声明的非首领；标志校验始终先于目标查找。

每项须含 1 到 2147483647 的整数 `id` 和布尔值 `group_leader`，最多 4096 项。重复 ID、额外字段、把 PID 1000 声明为非组首领等情况都会被拒绝。优先级观察值只能引用清单中的任务或当前进程。清单可以与 Android 协作式线程（`thread_limit > 1`）共存，但不能占用为子线程预留的 ID。

请求须声明 `linux_files`，使普通文件和进程描述符共用限额及所有权。分配最低空闲编号；耗尽返回 `EMFILE`，`close` 释放编号，再次关闭返回 `EBADF`。关闭标准流后其编号可复用。不会调用宿主 pidfd、文件系统或进程查询。

有效 pidfd 的标量 `read`／`write` 在访问载荷前返回 `EINVAL`；`lseek` 校验起点后返回 `ESPIPE`。`writev` 先导入并校验向量，非法元数据或用户范围可能先返回 `EFAULT`，再到缺失写操作的 `EINVAL`；它不读取载荷映射，也不采集 pidfd 输出。pidfd 与 stdout／stderr 共用版本化导入器，遵循固定源码及 [VFS 读写顺序](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/fs/read_write.c)。

固定 5.10／5.15／6.1 先复制整个 iovec 数组，再检查负长度；较早的负长度遇到后续不可访问元数据返回 `EFAULT`，且单向量也在截断长度前校验原始范围。6.6／6.12／6.18 逐项读取和校验，此组合返回 `EINVAL`；单缓冲区先限长再验用户范围，多向量仍检查全部原始范围。这些规则来自固定源码的 `copy_iovec_from_user`、`__import_iovec`、`import_ubuf`。未选择 GKI 时保留现有单缓冲区策略，不推断内核版本。

Bionic 将原始负错误转换为 `-1` 和线程局部 `errno`，成功时保留原值。描述符标志和复制由共享的 `fcntl` 实现处理。`fstat` 所需的额外文件元数据、pidfs ioctl 和外部任务生命周期仍不在支持范围内。

`pidfd_getfd` 只访问同一来宾进程内存活任务的共享描述符表。标志须为零。复制得到的描述符带有 `FD_CLOEXEC`，并与原描述符共享打开文件对象。来源无效时，即使表已满也返回 `EBADF`。

`pidfd_send_signal` 支持空的 siginfo 指针。信号编号为零时检查目标，普通信号进入来宾进程或线程的待处理队列。6.12 和 6.18 支持显式选择线程或线程组，两者都用 `-10000` 表示当前线程。当前线程组的值在 [6.12](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/include/uapi/linux/pidfd.h) 为 `-20000`，在 [6.18](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/include/uapi/linux/fcntl.h) 为 `-10001`。这些特殊值只用于信号调用。指定进程组、传入自定义 siginfo 或请求外部任务的信号与描述符都会明确停止。

## 文件权限修改

Android 15 的 6.6、Android 16 的 6.12 和 Android 17 的 6.18 支持 [`fchmodat2`](https://github.com/torvalds/linux/blob/v6.6/fs/open.c#L636-L665)。5.10、5.15 和 6.1 在检查参数前返回 `ENOSYS`。未选择 GKI 时，可以在 `linux_kernel.unavailable_syscalls` 中列出 `fchmodat2`。若所选版本提供该调用，声明缺失会导致配置冲突。此选择不影响旧的三参数 `fchmodat` 或 Bionic 同名包装器。

## 进程描述符轮询

原始 x64／AArch64 `ppoll`、x64 `poll` 与 Bionic 命名/variadic 包装共用描述符所有者，轮询本身不要求选择 GKI；pidfd 的创建仍遵循所选内核契约。`linux_files.descriptor_limit` 提供来宾 RLIMIT_NOFILE 上限，`nfds` 的低 32 位无符号值不能超过它。存活 pidfd 无就绪状态，负描述符被忽略，已关闭描述符返回 `POLLNVAL`（`0x20`）；重复条目分别计数。

6.12 和 6.18 允许用 `PIDFD_THREAD` 打开协作式子线程。非组首领线程退出后，即使尚未 `pthread_join`，轮询也会返回请求的 `POLLIN` 和 `POLLRDNORM` 以及 `POLLHUP`。事件掩码为空时也会收到挂断事件。`epoll` 和 `pselect6` 读取相同的生命周期状态。再次打开该线程、向它发信号或从它复制描述符均返回 `ESRCH`。

普通文件、定时 TCP/UDP 输入、有限等待、raw ppoll 剩余时间回写与 Bionic 超时保留，见[共享 poll/epoll 契约](../linux-network-contracts.md#poll-and-epoll-waits)。缺少输入及未支持的描述符类型仍明确停止。

先复制并校验超时，再处理掩码和描述符。非空掩码先校验完整宽度的大小及可读范围，再到达未支持的临时掩码边界；空掩码忽略大小参数。全部描述符元数据在就绪选择和输出之前导入。只按条目顺序写每个 16 位 `revents`，后续故障保留较早写入；单个字段内的混合访问仍遵守共享复制层不支持部分复制的边界。空数组也校验最终用户范围。零超时不回写，因此可读但只读的零 timespec 可以成功，调用不读取或推进墙钟。

规则核对了八个固定发布版本的 `fs/select.c`：`ppoll`、`do_sys_poll`、`do_pollfd`、`poll_select_set_timeout` 和 `poll_select_finish`。存活 pidfd 的就绪状态来自 `pidfd_poll`，前六个版本位于 `kernel/fork.c`，后两个位于 pidfs：

[5.10 fs/select.c](https://android.googlesource.com/kernel/common/+/b14525331e0d5d335b037d6ed17d40424ed47b0a/fs/select.c) · [6.18 fs/select.c](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/fs/select.c) · [6.6 kernel/fork.c](https://android.googlesource.com/kernel/common/+/5556e039c32fa02b239611dc8e5ebb958a7f12e1/kernel/fork.c) · [6.12 fs/pidfs.c](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/fs/pidfs.c) · [6.18 fs/pidfs.c](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/fs/pidfs.c)

版本间退出与回收通知不同，均不属于固定存活任务子集。临时掩码和信号投递仍需独立契约。有限等待可以通过共享虚拟时钟超时，不据此推断进程退出。

## 读取和列举扩展属性

`getxattr`、`lgetxattr`、`fgetxattr` 使用 `linux_kernel.gki` 或 `linux_kernel.xattr_query_import` 确定检查顺序。5.10 至 6.12 的固定版本先检查路径或描述符，6.18 先读属性名。`listxattr`、`llistxattr`、`flistxattr` 无需这个顺序。x86-64 与 arm64 支持原始系统调用、Bionic `syscall` 和六个同名函数。

在 `linux_files.files` 的普通文件里加入 `extended_attributes`。`queries` 每项给出 `bytes_hex` 或正数 `errno`（1 至 4095）。`list` 按指定顺序列出可见名称，每个名称后附一个 NUL。列举失败时改用 `list_errno`。示例中读取 `user.kind` 返回 3 字节，列举返回 22 字节。`user.hidden` 虽然可见，但没有声明读取结果，读取时会停止。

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

大小为零时返回所需长度。缓冲区不足时返回 `ERANGE`，保留原字节。空值或空列表返回零。属性名长度为 1 至 255 字节，同一组中不可重名或内含 NUL。单值和含终止符的列表各自上限为 65536 字节。改名保留观测，读取不会移动文件游标。其他对象、符号链接遍历、`getxattrat` 和修改操作仍不支持。

## 已实现的进程 CPU 时钟子集

显式选择 GKI 或提供封闭任务清单后，`clock_gettime` 与 `clock_getres` 接受 PROF、VIRT、SCHED 的负数编码进程与本地线程 CPU 时钟 ID，取参数的低 32 位有符号值。编码 PID 与时钟类别标识 `linux_time` 中的显式样本。当前进程隐式存在；提供其他进程的样本前，必须在封闭任务清单中将其声明为存活线程组首领：

```json
{"linux_kernel":{"gki":"android17-6.18","tasks":[{"id":2000,"group_leader":true}]},"linux_time":{"advance_on_idle":true,"clocks":[{"id":1,"seconds":10,"nanoseconds":0},{"id":2,"seconds":3,"nanoseconds":4},{"id":-16006,"seconds":7,"nanoseconds":9}]}}
```

`-16006` 表示 PID 2000 的 SCHED 时钟；PROF 与 VIRT 是独立观察值。当前进程的 SCHED ID 2、-6（编码 PID 零）与 -8006（PID 1000）共用一个样本，对应 PROF 别名为 -8／-8008，VIRT 别名为 -7／-8007。重复别名即使数值相同也拒绝。CPU 秒数须非负，纳秒须规范化。空闲推进仅改变墙钟 ID 0、1、4、7，所有 CPU 样本保持固定。指令执行不推断 CPU 用量。

`clock_gettime` 允许非首领线程用自己的 TID 查询本进程样本。`clock_getres` 的进程时钟只接受组首领或零目标。外部目标在封闭清单中缺失或为存活非首领时，在访问目标缓冲区前返回 `EINVAL`；省略清单仍不支持此查找。已知组缺少显式样本时也在访问目标前停止为不支持。非法 CPU 时钟类别返回 `EINVAL`；有效样本进入共享用户复制，可以返回 `EFAULT`。原始陷阱保留负错误，只有 Bionic 更新 errno 并返回 -1。

目标与类别规则依据各固定发布版本的 `pid_for_clock`、`posix_cpu_clock_get`、时钟分派器及 ID 定义：

| 请求分支 | 进程 CPU 时钟源码 |
| --- | --- |
| `android12-5.10` | [b14525331e0d](https://android.googlesource.com/kernel/common/+/b14525331e0d5d335b037d6ed17d40424ed47b0a/kernel/time/posix-cpu-timers.c) |
| `android13-5.10` | [b9c8cb19d426](https://android.googlesource.com/kernel/common/+/b9c8cb19d426ec591e0a34dcc2d8638147e4ebc1/kernel/time/posix-cpu-timers.c) |
| `android13-5.15` | [0b6028f1f30d](https://android.googlesource.com/kernel/common/+/0b6028f1f30da3c2143bb40eee912c4974108e5c/kernel/time/posix-cpu-timers.c) |
| `android14-5.15` | [9938d39e2fe9](https://android.googlesource.com/kernel/common/+/9938d39e2fe99593abe347df3b82ea2f85c83d1d/kernel/time/posix-cpu-timers.c) |
| `android14-6.1` | [79480508eb1e](https://android.googlesource.com/kernel/common/+/79480508eb1eed09620f1cd5484dbfa4a677d0a9/kernel/time/posix-cpu-timers.c) |
| `android15-6.6` | [5556e039c32f](https://android.googlesource.com/kernel/common/+/5556e039c32fa02b239611dc8e5ebb958a7f12e1/kernel/time/posix-cpu-timers.c) |
| `android16-6.12` | [894a317b5382](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/kernel/time/posix-cpu-timers.c) |
| `android17-6.18` | [bab5f6aca819](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/kernel/time/posix-cpu-timers.c) |

固定版本的 `init/Kconfig` 默认启用 POSIX 定时器，其 GKI defconfig 未禁用；参见 [6.18 init/Kconfig](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/init/Kconfig).

FD 时钟判别与 CPU 路由还依据固定的 [6.18 分派器](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/kernel/time/posix-timers.c)和[时钟 ID 定义](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/include/linux/posix-timers_types.h)。基于 FD 的时钟仍不支持。

### 线程时钟与分辨率

在输入中，主线程 SCHED 的三个别名为 3、-2 和 -8002，VIRT 为 -3 和 -8003，PROF 为 -4 和 -8004。调用时 ID 3 和编码目标零总是指向调用线程。Android 的第二个线程 TID 为 1001，对应 SCHED、VIRT、PROF 的样本为 -8010、-8011、-8012。`android.thread_limit` 预留线程名额，实际查询还要检查任务的生命周期。未创建、已回收或跨进程的线程查询均返回 `EINVAL`，不会借用主线程样本。线程组仍存在时，已退出的组首领保留身份。

`clock_getres` 无需提供时间戳。以 300 Hz 为例，粗粒度墙钟的分辨率为 3333333 纳秒，PROF 和 VIRT 为 3333334 纳秒，SCHED 为 1 纳秒。普通墙钟与闹钟的[分辨率输入](process-emulation.md)由调用方提供。

## 验证与后续覆盖

`LinuxPIDFDTests.cpp` 使用独立的 x64／AArch64 O0／O2 ELF 样例，覆盖八个分支及可用后端，检查标志、共享文件表、限额／复用、标量／向量错误顺序、元数据故障、限长与原始范围、清单省略／封闭、非首领和描述符耗尽前的目标查找。`AndroidSyscallTests.cpp` 在普通、Android packed 和 RELR 的 O0／O2 六种配置中复验 raw／Bionic 所有权、查找和 errno。源码及模型执行只证明此系统调用子集，尚无逐个启动全部固定 GKI 映像的原生测试；扩展其他 Linux 发行版前须逐服务保留版本、配置和观察值证据。

CPU 时钟用例还验证身份及输出顺序、独立类别、显式观察值校验，以及 CPU 样本与空闲墙钟推进的分离。`AndroidTimeTests.cpp` 检查命名／原始调用的进程 CPU 输出和边界哨兵；协作式 syscall 样例检查当前非首领 TID 的别名。

`ZeroTimeoutPollRetainsReadinessAndOrderedCopies` 覆盖八个 GKI 分支的 O0／O2 原始调用，检查存活／负数／已关闭描述符、重复计数、参数收窄、超时／掩码顺序、只读零 timespec、全部元数据先于就绪，以及后续故障保留较早 `revents`。`ZeroTimeoutPollKeepsUnobservedBoundaries` 核对无 GKI 的零超时调用、限额、掩码及缺少定时条件的等待边界。Android 的 `ReleasedGKIZeroTimeoutPollSharesRawAndBionicResults` 在六种打包配置中复验共享表和 errno 所有权。

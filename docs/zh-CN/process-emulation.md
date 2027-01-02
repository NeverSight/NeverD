**语言**：[English](../process-emulation.md) | [简体中文](process-emulation.md) | [繁體中文](../zh-TW/process-emulation.md) | [日本語](../ja/process-emulation.md) | [한국어](../ko/process-emulation.md) | [Français](../fr/process-emulation.md) | [Deutsch](../de/process-emulation.md) | [Español](../es/process-emulation.md) | [Italiano](../it/process-emulation.md) | [Русский](../ru/process-emulation.md) | [العربية](../ar/process-emulation.md)

[← 文档索引](README.md)

# 来宾进程模拟

`neverd emulate` 在明确指定的来宾 OS 配置下执行映像。CPU 传输、映像解析、进程入口和 OS 服务分别由不同层负责。启用 `NEVERD_ENABLE_CPU_EMULATION=ON`；驱动模拟也会启用它。

macOS 和 iOS 也提供明确的 Mach-O profile，覆盖 macOS、iOS 设备与 iOS Simulator。
启动、Darwin ABI、匿名内存和支持范围见 [macOS/iOS 进程环境](darwin-emulation.md)。
macOS 宿主的同架构硬件加速使用 [HVF](macos-hvf.md)。

首个配置 `linux-elf64-v1` 在 CPL3 或 EL0 运行 x64/AArch64 ELF `ET_EXEC` 与可自重定位的静态 PIE `ET_DYN`。它加载真实 ELF 分段，构造初始栈，按指令量恢复执行，并处理显式 Linux 系统调用请求。这是独立进程模型，不是完整 Linux 发行版，也不承诺运行任意 libc 二进制。动态链接、信号、线程、文件系统和不支持的服务都会明确失败。

<!-- i18n-section: cli-sdk -->

## CLI 与 SDK

```bash
neverd emulate guest.elf --profile=linux-elf64-v1 \
  --options='{"backend":"auto","arguments":["guest","argument"],"environment":["MODE=test"],"instruction_limit":100000}'
neverd emulate guest.elf --profile=linux-elf64-v1 --options-file request.json -o report.json
```

用 `--options-file` 代替 `--options` 从文件读取一份 JSON 请求。指定 `-o` 时，报告写入该文件而非标准输出；来宾失败或未完整执行时也会输出报告。请求或写入错误返回 1。

匹配的 Linux 主机选择 KVM，匹配的 Windows 主机选择 WHP；其他主机／来宾 ISA 组合使用 Unicorn。使用 `auto` 时优先使用主机的硬件虚拟化；主机无法提供时（无设备访问权限、API 版本过旧、缺少能力或构建未包含），同一请求改由 Unicorn 执行，`backend_selection_reason` 写明哪个虚拟化后端不可用及原因。显式指定的后端不会被替换：它不可用时即报错。即使在 Windows 上运行，ELF 仍使用 Linux 进程模型。CPU 指令范围与限制见[CPU 执行](cpu-execution.md)。

Linux 配置运行与映像指令集对应的受检用户契约；`execution_contract` 指定其他契约时，会在任何客体代码运行前被拒绝。客体的 `CPUID`、`RDTSC` 和 `RDSSP` 读取[受检用户处理器](cpu-execution.md)，因此 C 库在每个后端上都选择基线 SSE2 路径。

CLI 输出一份 JSON 报告。来宾函数正常返回或来宾进程以状态 0 退出时，CLI 返回 0；进程以非零状态退出时返回 2，执行不完整（包括故障和资源限制）返回 3，设置/API 错误返回 1。实际来宾状态位于 `exit_status`。新增 C 入口 [`neverd_emulate_process_json`](../../include/neverd/sdk/NeverDCAPIProcess.h) 接收 session、非空输入路径、明确配置和可选 options JSON。使用 `neverd_free_string` 释放结果；NULL 表示设置失败，可通过 `neverd_last_error` 查询。来宾故障或资源停止会返回报告。session 中已加载的分析映像既非必需，也不会被修改。

[`neverd_elf_dependencies_json`](../../include/neverd/sdk/NeverDCAPIProcess.h) 在不加载、不运行的情况下报告 ELF 文件的 Linux 动态链接需要什么：架构、`PT_INTERP` 路径（没有则为 null）以及按文件顺序排列的 `DT_NEEDED` 名称。调用方按自己的规则解析这些名称，再通过 `linux_files` 提供文件；引擎不读取其他任何文件。名称不是合法 UTF-8 时会失败，因为 interpreter 会逐字节打开它们。Python 中对应 `Session.elf_dependencies`。

```python
report = session.emulate_process(
    "guest.elf", "linux-elf64-v1",
    '{"backend":"unicorn","arguments":["guest"],"environment":[]}',
)
output = bytes.fromhex(report["stdout_hex"])
```

<!-- i18n-section: options-results -->

## 选项与结果

选项是 JSON 对象，元数据上限为 64 KiB，总大小上限为 34880 KiB。已验证的 Android DEX、日志写入数据、Linux 普通文件、标准输入和离线 TCP/UDP 数据，每字节的两个十六进制字符不计入元数据。TCP 和 UDP 共用 1 MiB 的解码数据额度。对端地址和 JSON 转义开销仍计入元数据。未知或 null 字段、类型无效、字符串内含 NUL、非正数限制都会被拒绝。

| 选项 | 默认值 | 约定 |
|---|---|---|
| `backend` | `auto` | `auto`、`unicorn`、`kvm` 或 `whp` |
| `arguments` | 输入文件名 | 完整 argv，包含 argv[0]；空值使用默认值 |
| `environment` | `[]` | 显式来宾字符串；不继承宿主环境 |
| `instruction_limit` | 100000 | 共享的已接纳指令尝试次数 |
| `event_limit` | 10000 | system-call 事件数，在 OS 服务处理前计费 |
| `timeout_microseconds` | 5000000 | 进程设置后开始的单调 deadline |
| `memory_limit` | 67108864 | 物理／映射内存预算 |
| `stack_size` | 1048576 | 预算内按页对齐的栈 |
| `output_limit` | 1048576 | 捕获的 stdout/stderr 总字节数 |
| `instruction_quantum` | 1024 | 让出给 runtime 前的接纳间隔 |
| `linux_kernel` | 缺省 | 来宾页大小、CPU 和系统观测、显式 GKI 分支、固定来宾任务清单、uname 身份或内核接口缺失观测 |
| `linux_priority` | 缺省 | 显式任务 nice 值及原始 Linux 优先级服务所需的调用者权限 |

`schema_version` 为 1。结果含 profile、架构、所选后端与原因、`stop_reason`、可空的 `exit_status`、诊断、入口／当前 PC、计数器、服务记录和最后一个类型化 CPU 退出。地址、syscall 编号、参数寄存器及原始返回位均为**不带** `0x` 的十六进制字符串；`stdout_hex`／`stderr_hex` 保留 NUL 和无效 UTF-8。syscall 结果为 null 表示没有建模返回值（例如退出或不支持的请求），不表示成功返回 0。

<!-- i18n-section: linux-semantics -->

## Linux 配置语义

`writev` 在 x64/ARM64 及 Android Bionic 中共用上述输出对象。它先导入最多 1024 个来宾 `iovec`，负长度返回 `EINVAL`，校验用户地址范围，再应用 Linux 按页对齐的传输上限。无效描述符先于向量访问返回 `EBADF`；不可读的描述符表返回 `EFAULT`，不产生输出。后续数据页故障保留已复制的前缀。输出预算在发布前覆盖整个向量及两个输出流。`write` 和 `writev` 使用描述符的低 32 位；向量数量也遵循 Linux 的 32 位导入规则。仅 Bionic 将原始负错误码转换成 `-1` 和 `errno`。`LinuxOutputNativeTests` 在本机 Linux 上以普通文件重定向运行十个原创用例；模拟的 x64/ARM64 用例还验证预算。参见 [Linux 向量导入契约](https://github.com/torvalds/linux/blob/v6.12/lib/iov_iter.c)。

OS 策略复用现有 ELF 加载器解析出的 program headers。它验证 ABI 标签、segment 对齐、已映射的 program-header 表及用户地址边界。通用映射计划会在分配前检查范围、权限、重叠和预算，只发布完全准备好的私有地址空间。保留文件页前缀／尾部字节，将 BSS 清零，遵循 segment 权限并为栈保留 guard gaps。页重叠布局和矛盾 header 会被拒绝，不会猜测。

静态 PIE 使用不低于 `0x40000000` 的确定性 load bias，并按较大的 `PT_LOAD` 对齐要求递增。所有映射段、入口 PC、`AT_PHDR`/`AT_ENTRY` 共用该 bias；原始 program header 值不变，没有 interpreter 时 `AT_BASE` 为零。映射来源明确为原始文件字节，不使用分析阶段的 pointer fixup；来宾启动代码必须自行完成 relocation 和初始化。Loader 从有界的原始文件记录中解码 `PT_DYNAMIC`，不依赖 section header。若存在，该表必须可读、正确终止且最多 4096 项。带 `PT_INTERP` 的程序经由该 interpreter 进入：它必须是 `linux_files` 中路径完全一致的文件，模型从不读取主机路径，也不自带 dynamic linker。interpreter 必须是同一架构、自身不带 `PT_INTERP` 的 `ET_DYN` 映像；它按其段对齐映射在首个 mmap 地址 `0x100000000`，并像 Linux [`load_elf_binary`](https://github.com/torvalds/linux/blob/v6.12/fs/binfmt_elf.c) 那样以该 bias 作为 `AT_BASE` 进入。程序自己的 `AT_PHDR`、`AT_ENTRY` 保留在辅助向量中，program break 跟随程序。依赖由 interpreter 从 `linux_files` 加载；没有 `PT_INTERP` 时仍拒绝外部 dependency/filter/audit 标签，因为没有谁会加载它们。

初始栈含对齐的 argc/argv/envp/auxv、PHDR/PHENT/PHNUM、entry、页大小和身份值。模型 PID/TID/UID/GID 均为 1000。为保证可复现，`AT_RANDOM` 是输入 SHA-256 的前 16 字节；这是确定性的模型策略，不是加密熵。x64 上 `AT_HWCAP` 是受检用户处理器的 CPUID 叶 1 EDX，与 Linux 的报告方式一致；`AT_HWCAP2` 及 AArch64 的值为 0。没有 vDSO。

已实现的调用为 `write`、`exit`、`exit_group`、`getpid`、`gettid`, `mmap`, `mremap`, `mprotect`, `munmap`, `brk`，其编号分别遵循 [x64](https://github.com/torvalds/linux/blob/master/arch/x86/entry/syscalls/syscall_64.tbl) 与 [ARM64](https://github.com/torvalds/linux/blob/master/include/uapi/asm-generic/unistd.h)。x64 SYSCALL 返回时会应用 RCX/R11 clobber，同时设置 RAX 与下一 PC；ARM64 使用 x8 作为编号、x0 作为结果。未知调用会以 `unsupported_service` 停止，不会执行宿主 syscall。

另外实现了 `set_tid_address`、`set_robust_list`、`getrlimit`、`prlimit64` 和 `getrandom`。`set_tid_address` 记录该字并返回调用者的 TID；`set_robust_list` 只接受 24 字节的 LP64 链表头，否则返回 `EINVAL`。多线程工作负载中某个任务退出时，其 `clear_child_tid` 字被清零，并像 Linux 一样忽略故障；若鲁棒链表仍持有 futex 或待处理的锁，工作负载会停止，因为 owner-died 遍历未建模。

在 Linux 和 Android 上，`getppid` 返回 `linux_files.dynamic_proc.parent_pid`。`prctl` 的 `PR_SET_NAME` 会复制当前线程名称，最多 15 字节。`PR_GET_NAME` 写出 16 字节，尾部补零。初始名称来自 `dynamic_proc.name`，新线程继承创建者当时的名称。`/proc/thread-self/comm` 显示调用线程名称，`/proc/self/comm` 显示主线程名称。未提供父进程号或未确定初始名称时，相应查询会明确停止。`get_robust_list` 按本地 TID 查询，传 0 表示当前线程。先写入长度 24，再写入链表头指针。两个输出都是 64 位，第二次写入失败时第一次仍然生效。

`getresuid` 和 `getresgid` 按实际、有效、保存的顺序写入 3 个 32 位 ID，值均为 1000。后续写入失败时保留已经写入的数据。`linux_files.dynamic_proc` 可分别提供 `groups`、`process_group_id` 和 `session_id`，供 `getgroups`、`getpgid`/`getpgrp` 和 `getsid` 查询。`[]` 表示没有补充组。缺少相应观测值时，本地查询会停止。arm64 通过 `getpgid(0)` 查询调用方的进程组。两种架构的 Bionic 都支持 `getpgrp()`。

查找路径时，从根目录、当前工作目录或支持的目录描述符开始。对路径经过且有元数据的每个目录，依次选择所有者、匹配的主组或补充组、其他用户的权限位。所选类别没有搜索权限时返回 `EACCES`，即使下一项不存在。相对路径不会重新检查起点以上的目录。

`getrlimit` 查询当前任务。`prlimit64` 先按 ID 查找本地任务，找不到时返回 `ESRCH`。两者都检查资源编号的低 32 位，编号大于等于 16 时返回 `EINVAL`。`RLIMIT_STACK` 使用固定的 `stack_size`，`RLIMIT_NOFILE` 使用 `linux_files.descriptor_limit`。当前上限和最大上限分别占一个小端 64 位字，两者相同。对已建模的资源，`getrlimit` 的输出指针为空会返回 `EFAULT`，`prlimit64` 查询允许省略输出。读取其他资源的值或尝试写入上限会以服务不支持停止。Bionic 还支持 `getrlimit64` 和 `prlimit` 这两个 LP64 别名。

`getrandom` 按 Linux 的方式校验标志，把长度限制在传输上限内，并在复制前检查整个范围；已复制部分之后的故障返回该前缀。其字节来自确定性的模型流：第 N 块是对输入的 SHA-256 加上以 64 位小端整数表示的 N 计算出的 SHA-256。与 `AT_RANDOM` 一样，这是明确可复现的模型熵，不是加密随机数，请求也从不阻塞。参见 Linux 的 [getrandom](https://github.com/torvalds/linux/blob/v6.12/drivers/char/random.c)、[prlimit64](https://github.com/torvalds/linux/blob/v6.12/kernel/sys.c) 和[鲁棒链表](https://github.com/torvalds/linux/blob/v6.12/kernel/futex/core.c)实现。

静态 `PT_TLS` 模板作为 loader 提供的事实进行验证：仅一个模板，文件／内存范围有界、对齐一致且初始字节可读。来宾启动时分配并初始化 TLS 块，安装 thread pointer；Linux 模型不会虚构 libc 专用 TCB/DTV。这样支持 freestanding 程序中的编译器生成 local-exec TLS。Dynamic TLS 由加载的 interpreter 自行设置；OS 线程仍属独立工作。

x64 的 `arch_prctl` 支持 `ARCH_SET_FS`、`ARCH_GET_FS`、`ARCH_SET_GS` 和 `ARCH_GET_GS`。Set 可接受尚未映射的 user-range 基址，后续解引用仍检查权限。kernel-range 基址返回来宾 `EPERM`；无效 Get 目标返回来宾 `EFAULT`，不会触发 CPU fault。其他操作明确失败。ARM64 启动用 `MSR` 安装 `TPIDR_EL0`；`MRS`、FS/GS 内存访问和上下文恢复会跨执行量与后端入口保留 thread pointer。这本身不实现线程调度器。

文件描述符 1 和 2 是虚拟字节 sink。`write` 验证可读 user pages；后续页不可读时返回已读前缀，没有任何字节可读时返回来宾 `EFAULT`。无效描述符返回 `EBADF`；零字节写入仍检查用户地址范围，但不要求页面已映射，也不读取数据。这不模拟 Linux pipe 原子性或文件对象。若输出超过限制，会在发布写入前停止。

匿名内存服务与映像、栈共用进程地址空间和物理内存预算。`mmap` 接受 `MAP_PRIVATE | MAP_ANONYMOUS`，可附加 `MAP_FIXED` 以及 Linux 对私有映射忽略的 `MAP_DENYWRITE`、`MAP_NORESERVE`，权限为普通 `PROT_NONE`、`PROT_READ`、`PROT_READ | PROT_WRITE`、`PROT_READ | PROT_EXEC` 或可读的 RWX。空闲且页对齐的提示地址会被采用；否则从 `0x100000000` 起、再从最低用户地址起查找空隙，并保留栈保护区。这是确定性布局，不模拟 Linux ASLR。新页独立分配并清零；部分解除映射能回收未被固定的页。CPU 投影或仍持有的 backing view 可以将已退役分配的生命周期延长到自身释放时。

长度向上取整到页。`munmap` 允许空洞和重复移除；`mprotect` 遇到空洞前会修改已映射前缀，然后返回 `ENOMEM`。`PROT_NONE` 保留分配和字节，但禁止来宾访问。原始 `brk` 成功时返回请求的字节边界，失败时返回旧边界，不采用 libc 包装器的零／负一约定。初始 break 是页对齐的映像末尾。增长受其他映射与内存预算限制；收缩保留剩余部分页中的字节。受支持子集的规则与错误优先级遵循 Linux 的[映射](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c)和[保护](https://github.com/torvalds/linux/blob/v6.8/mm/mprotect.c)服务。

[Linux 的 `mremap`](https://github.com/torvalds/linux/blob/v6.12/mm/mremap.c) 可以调整进程自己分配的私有匿名页，长度按来宾页大小向上取整。原地增长时保留已有字节，新增页为零。后方已有映射时，增长需要 `MREMAP_MAYMOVE`，否则返回 `ENOMEM`。使用 `MREMAP_FIXED` 或 `MREMAP_DONTUNMAP` 都必须同时设置 `MREMAP_MAYMOVE`。前者要求目标按页对齐且与源区不重叠，可替换已有私有匿名页。后者要求新旧长度一致，旧地址保留原权限并映射到新的零页。

移动保留物理页、权限、匿名名称和 KSM 合并资格。模型先为增长部分或旧地址的零页预留内存，再移除原映射。若预留会超出进程预算，调用会返回 `ENOMEM`。复制共享映射、移动程序堆边界、覆盖设备或映像页、跨越不同名称或合并策略的区间都超出当前支持范围。[API 28 的 Bionic 包装函数](https://android.googlesource.com/platform/bionic/+/android-9.0.0_r1/libc/bionic/mremap.cpp) 会先检查申请大小，只在设置 `MREMAP_FIXED` 时读取可选目标地址。

`MAP_FIXED` 先对超出用户范围的区间返回 `ENOMEM`，再对未对齐地址返回 `EINVAL`、对低于 `0x10000` 的地址返回 `EPERM`，所有其他检查通过后才替换该处原有映射。被替换的页在内存预算中按已释放计算；替换后仍超出预算时返回 `ENOMEM` 并保留这些页，与 Linux 地址空间限额拒绝时一样。若随后分配新页失败，该范围将保持未映射。替换栈、栈保护区、设备或 GPU 对象会停止。`linux_files` 中文件的私有映射在建立时复制其字节：文件末尾之前是文件内容，最后一页其余部分为零，完全越过文件末尾的页不可访问，之后无论设置何种保护都保持不可访问（Linux 在访问时发出 SIGBUS）；`MAP_FIXED` 和 `munmap` 会替换这些页，dynamic linker 先映射库的整个范围再逐段覆盖时正是如此。未对齐的偏移在查找描述符之前就返回 `EINVAL`。放置之后，最后一页越过最大文件偏移时返回 `EOVERFLOW`；随后文件必须可读，因此声明为管道的输出流返回 `EACCES`，声明为管道的输入流、目录、epoll 和进程描述符没有映射操作（`ENODEV`）。映射可写的内存文件、设备、proc 文件、套接字或未声明的标准流会停止，对文件页执行 `madvise(MADV_DONTNEED)` 也会停止。`pread64` 按偏移读取而不移动游标：负偏移返回 `EINVAL`，管道返回 `ESPIPE`，目录返回 `EISDIR`。`ptrace(PTRACE_TRACEME)` 使父进程成为该任务的跟踪者，只成功一次，之后返回 `EPERM`，与未在调试器下启动的程序相同；被跟踪任务之后的信号停止要等待跟踪者，而跟踪者未建模，因此向它投递 SIGKILL 以外的信号会停止。其他 ptrace 请求会停止。参见 Linux 的 [mmap](https://github.com/torvalds/linux/blob/v6.12/mm/mmap.c) 和 [ptrace](https://github.com/torvalds/linux/blob/v6.12/kernel/ptrace.c) 实现。

调用者是进程唯一的任务时（这里的每个原始 Linux 进程都是如此）会应答 `futex`，遵循 [`kernel/futex`](https://github.com/torvalds/linux/tree/v6.12/kernel/futex)。对带超时的命令先复制并校验超时（`EFAULT`、`EINVAL`）；对不按实时时钟计时的命令使用 `FUTEX_CLOCK_REALTIME`，或使用未知命令，返回 `ENOSYS`；空位集或未对齐的字返回 `EINVAL`，越过用户范围的字返回 `EFAULT`。唤醒随后找不到等待者，返回 0；共享唤醒先要求其页存在（`EFAULT`），私有唤醒则不要求。等待会读取该字（`EFAULT`），值不同时返回 `EAGAIN`；值相同时调用者会进入睡眠且没有其他任务能唤醒它，因此运行停止，带超时的等待同样停止。作用于其他任务的重新排队、唤醒操作和优先级继承命令会停止；Android 客体有多个任务时，任何 futex 也会停止。

普通文件与匿名内存的共享映射，向下增长、大页、内存锁定、保护键、仅执行／仅写策略及其他标志都属于明确不支持的服务：在发布效果或构造返回值前停止。已支持子集内的一般范围、长度和对齐错误会返回来宾错误，并允许继续执行。任何内存服务都不会向宿主 OS 转发来宾指针或映射请求。

Linux LP64 和 Android 原生进程默认使用 4096 字节的来宾页。AArch64 也接受 16384 和 65536。以下示例使用 16 KiB 页。

```json
{"linux_kernel":{"page_size":16384}}
```

`sched_yield` 返回 0。Linux 只有一个来宾任务时会立即继续。Android API 28 的原始系统调用、`syscall` 和同名 Bionic 函数都会先写回结果，再把执行权交给下一个可运行的来宾线程。没有其他线程就绪时，调用者立即继续。总指令预算不会重置。

`sched_get_priority_min` 和 `sched_get_priority_max` 按策略查询优先级范围，无需提供任务的 nice 值和 CPU 掩码。`SCHED_FIFO` 和 `SCHED_RR` 的范围为 1 到 99，普通、批处理、空闲和截止时间策略的上下限均为 0。策略 7（`SCHED_EXT`）在不同[内核分支](android-gki-kernels.md)的结果不同，未选分支时该查询会停止。未知策略返回 `EINVAL`。

可执行文件和解释器每个 `PT_LOAD` 的文件偏移与虚拟地址对页大小取余应相等。Linux 初始栈的 `AT_PAGESZ`、内存映射与保护、`mincore`、管道缓冲区、设备映射、Android 原生页查询、线程保护页和 Binder 接收区都使用该值。显式 `android.auxiliary_vector` 仍是完整列表。其中的 `AT_PAGESZ` 若与显式 `page_size` 冲突，进程准备失败。KGSL 仅接受 4096。也可[从内核镜像生成进程参数](linux-kernel.md)。

`linux_kernel.cpu` 和 `linux_kernel.sysinfo` 可以分别提供。下面配置了 8 个 CPU，其中 6 个在线。任务最初可在 CPU 2、3 上运行，当前位于 CPU 3。可选的 `allowed_cpus` 还允许后续迁移到 CPU 5。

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

- `getcpu` 分别写入当前 CPU 编号和 NUMA 节点。两个输出指针都为空时无需观测。`sched_getaffinity` 返回目标线程的当前掩码。新线程继承创建者当时的掩码和 CPU，之后各自独立。编号小于 `nr_cpu_ids`，上限为 8192 个编号。`mask_bytes` 是内核掩码的观测字节数，必须为 8 的倍数，能容纳所有编号，最多 1024 字节。`affinity` 不能重复，须含 `current`。掩码中的 CPU 数量、在线数、配置数和编号上限依次不减。原始调用返回写入的字节数，保留缓冲区尾部。长度无效返回 `-EINVAL`，封闭任务清单中不存在的任务返回 `-ESRCH`。不推测外部任务的掩码。
- `sched_setaffinity` 需要 `allowed_cpus`，逐项声明任务可使用的在线 CPU 与 NUMA 节点。编号唯一，数量不超过 `online`，覆盖初始 `affinity`，且 `current` 对应的节点必须与 `node` 相同。省略时仍能读取，设置本地掩码会停在 `unsupported_service`。线程 ID 为零表示调用者，正数可指定本进程的其他活动线程。[内核](https://github.com/torvalds/linux/blob/v6.12/kernel/sched/syscalls.c#L1216-L1248)先读取最多 `mask_bytes` 字节再查找线程，短输入高位补零，地址不可读返回 `-EFAULT`。与允许集合的交集为空时返回 `-EINVAL` 并保留原状态。成功返回零，目标线程保留仍可用的当前 CPU，否则确定性地迁移到新掩码中编号最小的 CPU。后续可再次扩大范围。模型假设同进程内有普通设置权限，各线程共享固定的允许集合，未模拟 `SCHED_DEADLINE` 的准入检查。
- `sysinfo` 写入 112 字节的小端 LP64 结构，填充区清零。`uptime` 以整秒计，`loads` 是放大 65536 倍的三项负载值，`procs` 是 16 位计数。内存字段取系统调用返回的值，单位是 `mem_unit` 字节，须为不超过来宾页大小的 2 的幂。
- Android API 28 的 `sched_getaffinity` 成功时返回 0，清零多出的缓冲区。`sched_getcpu` 返回调用线程迁移后的当前 CPU。`get_nprocs_conf`、`get_nprocs` 和 `sysconf` 的 `0x60`、`0x61` 使用 CPU 观测。`get_phys_pages`、`get_avphys_pages` 和 `sysconf` 的 `0x62`、`0x63` 分别使用总内存、空闲加缓冲内存，按来宾页大小换算。`sysconf(6)` 使用辅助向量里的 `AT_CLKTCK`，独立于内核 `CONFIG_HZ`。

这些观测不随虚拟时间变化。依赖的观测缺失时明确停止，不读取宿主机状态。

**可重启序列（rseq）**。x86-64 和 arm64 分别使用系统调用号 334 和 293。若目标启用了这项功能，可同时声明来宾 CPU、注册区布局和注册时清理指针的行为。下面的例子允许线程在两个 CPU 上运行，注册区未处于临界区。

```json
{"linux_kernel":{
  "cpu":{"current":2,"node":0,"nr_cpu_ids":8,"mask_bytes":8,
         "configured":8,"online":6,"affinity":[2,3],
         "allowed_cpus":[{"cpu":2,"node":0},{"cpu":3,"node":0}]},
  "rseq":{"abi":"extended","clear_on_register":true,
          "mm_cids":[{"cpu":2,"mm_cid":1},{"cpu":3,"mm_cid":0}]}
}}
```

| `abi` | 注册长度与对齐 | 内核更新的字段 | `AT_RSEQ_FEATURE_SIZE` / `AT_RSEQ_ALIGN` |
|---|---|---|---|
| [`cpu_id`](https://github.com/torvalds/linux/blob/v5.10/kernel/rseq.c) | 32 字节，按 32 对齐 | `cpu_id_start`、`cpu_id` | 不提供 |
| [`extended`](https://github.com/torvalds/linux/blob/v6.12/kernel/rseq.c) | 至少 32 字节，按 32 对齐 | 另写入 `node_id` 和 `mm_cid` | 28 / 32 |
| [`v2`](https://github.com/gregkh/linux/blob/linux-7.0.y/kernel/rseq.c) | 原始 32 字节注册，或至少 33 字节且按 64 对齐 | 同 `extended` | 33 / 64 |

- `clear_on_register` 表明内核注册时是否清除旧的 `rseq_cs` 指针。老内核可能单独回移这项修复。`v2` 要求此值为 `true`，对应关闭 `CONFIG_RSEQ_SLICE_EXTENSION` 的稳定版布局。它会清零注册标志，接受请求默认开启扩展的标志位，但不延长时间片。
- `cpu_id` 省略 `mm_cids`。另外两种布局要为 `allowed_cpus` 中每个 CPU 提供一个小于 `nr_cpu_ids` 的地址空间并发编号。没有 `allowed_cpus` 时只提供 `current` 的编号。回放期间映射固定。若镜像明确给出 `CONFIG_SCHED_MM_CID=n`，编号必须等于 CPU 号。
- Linux 初始栈携带表中的辅助向量。Android 没有提供完整向量时，`getauxval` 可直接查询这些值。显式列表决定条目是否存在，已有值必须一致。
- 各线程独立注册，注销时核对地址、长度和签名，将 CPU 号重置为 `UINT32_MAX`。线程迁移后再次运行时刷新其注册区。若中断临界区需要修正指令指针，或回写故障需要投递信号，则以 `unsupported_service` 停止。当前不模拟调试检查、异步抢占和时间片扩展。

[镜像准备脚本](linux-kernel.md)遇到 `CONFIG_RSEQ=n` 时会自动将 `rseq` 列为不可用。配置开启或缺失时，脚本不会补造 CPU 或 ABI。此时没有相应观测的调用仍以 `unsupported_service` 停止。显式缺失与启用观测不能并存。

可选的 `linux_kernel` 输入记录明确观测到的内核接口缺失。例如，没有 `pidfd_open` 实现的夹具使用：

```json
{"linux_kernel":{"unavailable_syscalls":["pidfd_open"]}}
```

选中的原始调用在参数检查前返回 -ENOSYS，与内核入口缺失一致，不创建描述符，也不修改客户内存。Bionic 的 `syscall` 包装器保持通常的 -1/errno 转换。省略某个接口时，保留其原有行为。支持 `pidfd_open`、`rseq`、`close_range`、`epoll_pwait2`、`statx`、`faccessat2` 和 `fchmodat2`，会拒绝未知名称、重复项、类型错误或与所选 GKI 分支矛盾的声明。C 库在启动时注册 rseq，收到 ENOSYS 后不使用它继续运行，与未启用 `CONFIG_RSEQ` 的内核上一样。输入不推断内核版本、宿主可用性或可工作的 pidfd 实现。参见[内核缺失调用实现](https://github.com/torvalds/linux/blob/master/kernel/sys_ni.c)。

`close_range` 处理含首尾的描述符区间，允许上界为 `UINT_MAX`，跳过未使用的号码。`CLOSE_RANGE_CLOEXEC` 只标记现有号码。单线程进程也支持 `CLOSE_RANGE_UNSHARE`。若设备仍有待处理事务，关闭范围内所有别名前先检查能否释放最后一个引用。`epoll_pwait2` 使用纳秒精度的相对超时，不回写剩余时间。GKI 5.10 在参数校验前返回 `ENOSYS`。两个调用都可以通过 Bionic 的 `syscall` 使用。

可选的 `linux_kernel.uname` 对象声明 `uname` 报告的身份：恰好包含 `nodename`、`release`、`version` 和 `domainname`，每项最多 64 字节（内核的 `__NEW_UTS_LEN`）且不含 NUL。系统名为 `Linux`，机器名取决于客体架构（`x86_64` 或 `aarch64`）。`uname` 复制整个以 NUL 填充的 utsname；不可写的缓冲区返回 `EFAULT`，部分可写的会停止。没有该声明时调用会停止，因为从不读取主机身份。C 库会将 release 与其支持的最旧内核比较。参见 [newuname](https://github.com/torvalds/linux/blob/v6.12/kernel/sys.c)。

显式指定 `linux_kernel.gki` 可选择 5.10 到 6.18 的已发布 Android common 内核分支。进程描述符和向量导入与 `linux_files` 共用描述符表，Bionic 与原始系统调用采用相同的错误顺序。GKI 不能与 `pidfd_open` 缺失观察值同时指定。可选的 `linux_kernel.tasks` 数组声明其他存活任务，例如 `{ "id": 2000, "group_leader": true }`。省略数组时外部查询仍不支持，空数组表示没有外部任务。任务清单与优先级观察值必须一致，也不能占用 Android 子线程预留的 ID。Android API 级别不决定内核分支。参见[已发布 GKI 契约](android-gki-kernels.md)。

Linux ELF64 和 Android API 28 共用两组可选的任务观测值。下面的配置给出了本进程、子进程的资源计数，以及主线程的调度参数。观测值来自场景，重复查询时保持不变。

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

- [`getrusage`](https://github.com/torvalds/linux/blob/v6.12/kernel/sys.c#L1694-L1788) 根据选择器读取 `linux_kernel.resource_usage.self`、`children` 或 `threads` 中对应调用线程的记录。每条记录包含示例中的九个计数，线程还要填写 `id`。144 字节的结果中，CPU 时间截断至微秒，未使用的字段为零。`maxrss_kib` 按来宾整页计量，单位为 KiB，线程与所属进程的值相同。
- [`times`](https://github.com/torvalds/linux/blob/v6.12/kernel/sys.c#L970-L992) 返回 `elapsed_ticks`。若指针非空，还需提供 `self` 和 `children`。此时将两组用户态和内核态时间写入 32 字节的缓冲区，按 100 Hz 计数，与 `linux_time.tick_hz` 无关。示例的结果为 `[2,0,0,0]`。
- [`sched_getscheduler`、`sched_getparam` 和 `sched_getattr`](https://github.com/torvalds/linux/blob/v6.12/kernel/sched/syscalls.c#L958-L1091) 按任务 ID 查询 `linux_kernel.scheduling`。0 表示当前调用线程。其他 ID 须对应存活的本地线程或 `linux_kernel.tasks` 中的外部任务。提前填入观测值不会创建线程。FIFO 和 RR 的优先级为 1 到 99，其他策略为 0。`reset_on_fork` 会设置策略结果的 `0x40000000` 位和属性标志的第 0 位。
- `sched_getattr` 需要完整的 `attributes` 六个字段。普通、批处理、空闲及受支持的扩展策略从 `linux_priority` 读取当前 nice 值，会反映 `setpriority` 的修改。利用率范围满足 `0 ≤ util_min ≤ util_max ≤ 1024`。只有截止时间策略使用 `deadline_ns`、`period_ns` 和 `deadline_flags`（掩码 `0x6`）。调用标志须为 0，长度从 48 字节到一个来宾页。最多写入 56 字节，`size` 为实际写入长度，尾部保持不变。

缺少相应观测值时，该服务停止。启用封闭任务目录后，查询不存在的任务返回 `ESRCH`。Android 的前四个调用还可使用 [Bionic 同名函数](https://android.googlesource.com/platform/bionic/+/android-9.0.0_r1/libc/SYSCALLS.TXT)。`sched_getattr` 使用原始系统调用或 `syscall`。

[`sched_rr_get_interval`](https://github.com/torvalds/linux/blob/v6.12/kernel/sched/syscalls.c#L1475-L1526) 从 `linux_kernel.scheduling` 中读取目标任务的 `rr_interval_ns`。零是有效值，省略该字段时这项查询会停止。返回的 LP64 `timespec` 依次写入整秒和剩余纳秒。Android 还支持 Bionic 同名函数。

可选的 `linux_priority` 声明与调用者 UID 相同的测试任务的 nice 状态。Linux ELF64 与 Android 的原始 `setpriority` / `getpriority` 共用此状态，不改变宿主优先级。

```json
{"linux_priority":{"tasks":[{"id":1000,"nice":0}],
                   "cap_sys_nice":false,"rlimit_nice":0}}
```

任务 ID 是互不重复的正有符号 32 位值；初始 nice 为 -20..19，`rlimit_nice` 为 0..40。`cap_sys_nice` 和 `rlimit_nice` 默认分别为 false 和 0。Android 新线程会复制创建者当前的 nice 值，之后各自修改，互不影响。查询已退出的线程返回 `ESRCH`。nice 未知或选择 PRIO_PGRP / PRIO_USER 时按不支持的服务停止。PRIO_PROCESS 的 who=0 选择当前来宾任务，否则选择指定任务。无效选择器返回原始 -EINVAL；设置请求将有符号 32 位 nice 限制到 -20..19。降低 nice 值需要 CAP_SYS_NICE 或足够的 RLIMIT_NICE；拒绝返回原始 -EACCES 且不修改状态。原始查询返回 `20 - nice`，保留内核 40..1 编码，不是 libc 转换后的结果。

[Linux setpriority/getpriority](https://man7.org/linux/man-pages/man2/setpriority.2.html).

`linux_signals` 显式提供进程级初始信号处置。缺失项表示未知，不代表 `SIG_DFL`；显式空列表允许在不查询旧值的情况下安装新处置。五个字段均必填，四个动作字段为无符号 64 位值，超出 JSON 精确整数范围时使用十进制字符串。

```json
{"linux_signals":{"actions":[
  {"signal":11,"handler":0,"flags":0,"restorer":0,"mask":0}
]}}
```

信号编号为 1–64。`rt_sigaction` 与 Bionic 共用状态，结构布局和错误顺序按各自接口处理。不实现待处理信号、投递、处理函数调用或线程信号掩码，也不使用宿主处理函数。参见[完整契约](../process-emulation.md#linux-profile-semantics)。

<a id="windows-pe64-profile"></a>

`pidfd_getfd` 和 `pidfd_send_signal` 仅处理本地来宾目标。6.12 和 6.18 支持用 `PIDFD_THREAD` 打开子线程。子线程退出时，即使尚未执行 `pthread_join`，轮询也能观察到可读和挂断事件。事件计数器、定时器和管道沿用相同的描述符表，私有 futex 等待与唤醒由协作式调度器处理。参见[完整契约与限制](android-gki-kernels.md)。

该 GKI 子集支持已观察的进程与本地线程 CPU 时钟。`poll/ppoll` 和受支持的 level-triggered epoll 由共享描述符所有者处理，轮询不再要求选择 GKI；它们按序写 `revents`、保留描述符身份与显式定时接收条件，有限等待使用虚拟时钟。存活 pidfd 不产生虚构的退出通知，已关闭描述符返回 `POLLNVAL`。完整边界见[共享 poll/epoll 契约](../linux-network-contracts.md#poll-and-epoll-waits)。

<!-- i18n-section: linux-clocks -->

## 显式客户机时钟

可选的 `linux_time` 为 Linux 系统调用与 Android Bionic 提供固定时钟输入。模型不读取宿主时钟，不随指令执行推进时间，也不猜测默认时间。

```json
{"linux_time":{"clocks":[
  {"id":0,"seconds":"4294967297","nanoseconds":987654321},
  {"id":1,"seconds":123,"nanoseconds":456789}],
  "timezone":{"minutes_west":-60,"dst_time":0}}}
```

时钟输入包括静态 ID 0–9、11，以及通过 GKI 或封闭任务清单启用的负数编码进程和本地线程 CPU 时钟。PROF、VIRT、SCHED 独立，当前进程别名共用样本；重复身份、未知 ID 或超过 16384 个观察值均拒绝。外部进程须在固定清单中声明为存活组首领。秒数为有符号 64 位，CPU 时钟须非负，纳秒范围为 `[0, 1000000000)`；JSON 整数限于 `±9007199254740991`，十进制字符串保留完整范围，时区为有符号 32 位。C++ 使用 `ProcessOptions::LinuxTime`；其他 OS 配置拒绝此选项。

`advance_on_idle: true` 显式启用 x64／ARM64 的相对 `nanosleep`，包括 Android 命名及 variadic 包装。墙钟 ID 0、1、4、7 随虚拟空闲时间推进。进程与线程 CPU 样本可同时存在且保持固定。其他时钟不接受此策略。已阻塞线程保留原服务，其他可运行线程先执行；全部阻塞时推进至最早期限，单线程直接推进。`nanoseconds_per_instruction` 可指定每条指令增加的虚拟墙钟时间，CPU 用量仍取自观察值。

原始 `clock_nanosleep`（x64 230、ARM64 115）先检查时钟：未知时钟返回 `EINVAL`，线程 CPU 时间、monotonic raw 与 coarse 时钟返回 `EOPNOTSUPP`。realtime、monotonic、boottime 或 TAI 上的相对睡眠遵循 `nanosleep` 策略；其他时钟及有效的 `TIMER_ABSTIME` 请求明确停止。x64 `alarm` 与 x64／ARM64 `getitimer`／`setitimer` 共用一个按已流逝虚拟时间计时的 `ITIMER_REAL`；报告值截断到微秒，`alarm` 按 Linux 规则向上取整。会到达已设定期限的时间推进在任何时钟变化前停止，因为 SIGALRM 投递尚未建模；`ITIMER_VIRTUAL` 与 `ITIMER_PROF` 停止。

`clock_getres`（x64 229、ARM64 114）先检查时钟和目标身份。输出地址为空时只探测有效性，无需时间样本。写入分辨率时，普通墙钟、TAI 和可用的闹钟采用 `hrtimer_resolution_ns`（1 至 999999999）。粗粒度墙钟把每秒 10 亿纳秒除以 `tick_hz`（12 至 12287）后四舍五入。PROF 和 VIRT 向上取整。SCHED 固定为 1 纳秒。闹钟要求已知的 `alarm_rtc` 状态，提供任一闹钟样本即可证明 RTC 可用。明确设为 false 时闹钟查询返回 `EINVAL`，同时提供闹钟样本会导致配置被拒绝。

```json
{"linux_time":{"tick_hz":300,"hrtimer_resolution_ns":1,"alarm_rtc":false}}
```

`clock_gettime` 取 ID 的低 32 位有符号值，在目标复制前检查类别、任务及观察值；非法类别／外部目标可返回 `EINVAL`，有效样本的目标复制可返回 `EFAULT`。缺少观察值或遇到基于文件描述符的动态时钟时明确停止。原始陷阱保留负错误，Bionic 单独转换 errno。已有 `gettimeofday` 与 `time` 的有序写入及部分故障规则仍适用；参见[已发布 GKI 时钟契约](android-gki-kernels.md)与[完整时钟规则](../process-emulation.md#explicit-guest-clocks)。

<a id="explicit-memory-files"></a>

<!-- i18n-section: linux-files -->

## 显式内存文件

**匿名内存文件**

在 `linux_files` 内设置 `"memfd":{"device":7,"write_limit":131072,"count":3}`，并在 `linux_time.clocks` 中提供 `CLOCK_REALTIME`。每次成功创建会消耗一个名额，关闭后名额不恢复。正整数 `count` 默认为 1，与 `file_creations` 合计最多预留 64 个对象，仍受 256 个文件的总数限制。每个对象从 16 MiB 总预算中预留正整数 `write_limit` 加 257 字节。

`memfd_create` 接受空名称、带斜杠的名称以及最多 249 字节的名称，长度不含末尾的 NUL。同名创建得到独立的未链接文件。启用 `dynamic_proc_fds` 后，`a/b` 显示为 `/memfd:a/b (deleted)`，不能按此名称打开。复制描述符共享数据、游标和封印，`MFD_CLOEXEC` 只作用于新建的描述符。分配、`st_blocks` 和数据空洞查询使用来宾页大小。

`MFD_ALLOW_SEALING` 允许从空封印集开始，默认带 `F_SEAL_SEAL`。通过 `fcntl` 的 `F_GET_SEALS` 和 `F_ADD_SEALS` 读取或增加封印。禁止缩小和禁止增长分别限制长度变化，禁止增长时可能在页边界发生短写。`F_SEAL_WRITE` 和 `F_SEAL_FUTURE_WRITE` 禁止写入和打洞。非空写入到达页面封印检查时，即使返回 `EPERM` 也会更新修改时间和状态变更时间。零长度写入和被拒绝的截断保留原时间。禁止增加封印后，即使追加零也会失败。`MFD_NOEXEC_SEAL`、`MFD_EXEC` 与 `F_SEAL_EXEC` 的支持范围见 [GKI 版本说明](android-gki-kernels.md)。

该模型不更新访问时间，不支持大页、共享映射或执行，不访问宿主文件。预留耗尽时明确停止，描述符表满则返回 `EMFILE`。使用 `LinuxFileOptions` 的 C++ 客户端需要重新编译。

**指定打开时的查找规则**

x86-64 和 arm64 的 `openat2`（系统调用号 437）依次接收目录描述符、路径指针、[`struct open_how`](https://github.com/torvalds/linux/blob/v6.12/include/uapi/linux/openat2.h) 指针和字节数。来宾按顺序写入 `flags`、`mode`、`resolve` 三个小端 64 位字段。大小至少 24 字节，最多一页，扩展部分必须全为零。服务在读取路径前检查大小、结构和标志。

以 `/files` 的目录描述符为起点，`RESOLVE_IN_ROOT` 把 `"/data"` 和 `"../data"` 都解释为 `/files/data`。`RESOLVE_BENEATH` 对这两个路径都返回 `EXDEV`。二者不能同时指定。

- 路径分量和声明的 `symbolic_links` 只在来宾目录中解析，每次查找最多跟随 40 个链接。`RESOLVE_NO_SYMLINKS` 禁止跟随链接，仍允许用 `O_PATH | O_NOFOLLOW` 持有末级链接。启用进程视图后，可用 `readlinkat(fd, "", buf, size)` 读取这样打开的 `/proc/self` 和 `/proc/thread-self`。
- `RESOLVE_NO_MAGICLINKS` 拒绝跟随动态描述符链接。未指定限制时也不模拟实际跟随这类链接。`RESOLVE_NO_XDEV` 将目录视为一个挂载点，将可选的动态 `/proc` 视为另一个挂载点，不推断绑定挂载。
- `RESOLVE_CACHED` 把已提供的项视为已缓存。模型没有负目录项缓存。遇到缺失项或需要创建、截断时返回 `EAGAIN`。

支持的数据操作沿用普通打开的文件描述。合法但超出回放范围的选项（如 `O_TMPFILE`）会停止执行。各版本标志差异见 [GKI 说明](android-gki-kernels.md)。

使用 `open` 或 `openat` 普通打开时，末级符号链接遇到 `O_NOFOLLOW` 返回 `ELOOP`。同时指定 `O_DIRECTORY` 返回 `ENOTDIR`，同时指定 `O_CREAT | O_EXCL` 返回 `EEXIST`。链接后还有路径分量或斜杠时仍需要跟随链接，执行会明确停止。

内存文件和目录接受 `O_NONBLOCK` 和 `O_NOCTTY`。[打开文件描述](https://github.com/torvalds/linux/blob/v6.12/fs/open.c#L918)在 `F_GETFL` 中保留 `O_NOFOLLOW` 和 `O_NONBLOCK`，去掉 `O_NOCTTY`。[`F_SETFL`](https://github.com/torvalds/linux/blob/v6.12/fs/fcntl.c#L34-L77) 改动的非阻塞位由所有副本共享。`FD_CLOEXEC` 仍按描述符分别保存。设备非阻塞打开仍限于 Binder。

`linux_files.directory_creation.umask` 指定初始创建掩码。配置该提供方后，[Linux 的 `umask`](https://github.com/torvalds/linux/blob/v6.12/kernel/sys.c#L1803-L1807)（x86-64 为 95，arm64 为 166）返回旧值，并将参数低 9 位设为同一来宾进程所有线程共享的新值。Android 也支持 [Bionic API 28 的 `umask`](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r1/libc/SYSCALLS.TXT#L274) 和 `syscall`。例如，`umask(0027)` 会将后续新文件请求的 `0666` 权限收窄为 `0640`，新目录请求的 `0777` 收窄为 `0750`。已有对象保留原权限。创建新进程时恢复初始掩码。启用动态 `/proc` 后，存活任务的 `status` 会在重新读取记录时显示当前掩码。缺少目录创建配置时，调用 `umask` 会以 `unsupported_service` 停止。

[`chmod`、`fchmod` 和 `fchmodat`](https://github.com/torvalds/linux/blob/v6.12/fs/open.c#L599-L685) 可以修改已跟踪的 tmpfs 对象，包括启用 `track_write_metadata` 的文件、新建文件、内存文件、`directory_creation` 指定的父目录和新建子目录。所有者可修改读、写、执行和粘滞位，其他用户得到 `EPERM`。模型使用固定的用户 ID 和组列表，不提供特权覆盖。用户不属于对象所属组时会清除 setgid 位。普通文件的 set-ID 模式仍不支持。带 [`F_SEAL_EXEC`](https://github.com/torvalds/linux/blob/v6.12/mm/shmem.c#L1118-L1121) 的内存文件不允许修改执行位。

成功后更新对象权限并用来宾实时时钟写入 ctime。数据、文件类型、其他时间戳及已有打开描述的访问模式保持不变。例如 `fchmod(fd, 0400)` 之后，所有者仍可通过此前可写的描述符写入，再次申请写打开则得到 `EACCES`。按路径截断也检查修改后的权限。打开目录时检查读权限，进入目录查找下级路径时检查搜索权限。所有修改仅影响来宾。静态元数据记录和需要遍历符号链接的请求仍不支持。

原始 `fchmod` 遇到 `O_PATH` 返回 `EBADF`。Android API 28 的 [`fchmod`](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r1/libc/bionic/fchmod.cpp#L37-L66) 可以通过动态 proc 文件描述符链接重试，需启用 `dynamic_proc_fds` 或 `dynamic_proc`。[Bionic `fchmodat` 包装器](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r1/libc/bionic/fchmodat.cpp#L36-L62) 对 `AT_SYMLINK_NOFOLLOW` 使用临时路径描述符，末级为符号链接时返回 `ENOTSUP`。其他非零标志返回 `EINVAL`。原始三参数系统调用忽略第四个寄存器。

在提供 [`fchmodat2`](https://github.com/torvalds/linux/blob/v6.12/fs/open.c#L645-L674) 的内核上，x86-64 和 arm64 的原始调用号均为 452，接受 `AT_EMPTY_PATH` 和 `AT_SYMLINK_NOFOLLOW`。例如 `fchmodat2(fd, "", 0600, AT_EMPTY_PATH)` 可以修改 `O_PATH` 描述符持有的已跟踪对象，即使已删除文件名，也无需 proc 文件描述符链接。空路径指针返回 `EFAULT`，禁止跟随时末级符号链接返回 `EOPNOTSUPP`。其他标志位在读取路径前返回 `EINVAL`。Bionic 的 `syscall` 使用相同的内核操作。可用版本见 [GKI 文件权限](android-gki-kernels.md#文件权限修改)。

已跟踪的文件和目录支持 [`utimensat`](https://github.com/torvalds/linux/blob/v6.12/fs/utimes.c#L11-L158)，x86-64 调用号为 280，arm64 为 88。两个 LP64 时间值依次设置访问和修改时间。`UTIME_OMIT` 保留对应字段。如果两项均省略，调用在检查路径、描述符或标志之前成功返回，状态变更时间也保持原值。`UTIME_NOW` 和空时间数组指针使用 `linux_time` 中的时钟 0。成功更新时，状态变更时间取自同一次读钟。指定具体时间或混合设置仅限所有者。两项都设置为当前时间时，有写权限的调用者也可以操作。秒数取[有符号 64 位的两个极值](https://github.com/torvalds/linux/blob/v6.12/fs/inode.c#L2455-L2472)时，tmpfs 将纳秒清零。

Android API 28 提供 `utimensat` 和 [`futimens`](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r1/libc/bionic/futimens.cpp#L30-L32)。后者对普通文件或目录描述符传入空路径指针和零标志。对于 `O_PATH`，可以调用 `utimensat(fd, "", times, AT_EMPTY_PATH)`。重命名或删除后，已打开的描述符仍指向原对象。普通路径接受 `AT_SYMLINK_NOFOLLOW`。暂不支持更新符号链接自身的时间戳或未跟踪的元数据。

内存文件和目录也接受 `O_DSYNC` 和 `O_SYNC`。原始调用只传 `__O_SYNC` 位时，[内核会补上 `O_DSYNC`](https://github.com/torvalds/linux/blob/v6.12/fs/open.c#L1210-L1216)。`dup` 和 `F_SETFL` 不改变 `F_GETFL` 与动态 `fdinfo` 反映的同步模式。设备和动态 proc 文件仍不支持带同步标志打开。

在 x86-64 和 arm64 上，可以用 `openat(AT_FDCWD, "/files", O_PATH | O_DIRECTORY)` 获取目录描述符，再用 `openat(dir, "data", O_RDONLY)` 打开目录下的 `data`。路径查找仍检查各级目录的搜索权限。

[传统的 open 和 openat](https://github.com/torvalds/linux/blob/v6.12/fs/open.c#L1127-L1142) 遇到 `O_PATH`（`0x200000`）时只保留该标志以及 `O_DIRECTORY`、`O_NOFOLLOW` 和 `O_CLOEXEC`。即使传入 `O_CREAT` 或 `O_TRUNC` 也不会创建或截断文件。引用设备路径不会触发设备打开操作。

- 对 `symbolic_links` 中的末级链接可使用 `O_PATH | O_NOFOLLOW`，再通过 `readlinkat(fd, "", buf, size)` 读取目标。仍不跟随链接，也不推断链接元数据。
- 复制描述符保留原对象。`F_GETFL` 返回保留的标志，去掉 `O_CLOEXEC`，不额外添加 `O_LARGEFILE`。用 `F_GETFD` 和 `F_SETFD` 查询和修改每个描述符自己的关闭标志。`F_SETFL` 返回 `EBADF`。
- 普通文件在改名或删除后仍可通过描述符查询原对象。`fstat`、`newfstatat` 和 `statx` 仍要求提供对应元数据。读写、`mmap`、`ioctl` 和 `getdents64` 返回 `EBADF`。
- `poll` 和 `ppoll` 返回 `POLLNVAL`。[固定的 GKI 版本](android-gki-kernels.md#路径描述符)与 [Linux 6.12](https://github.com/torvalds/linux/blob/v6.12/fs/select.c#L430-L435) 的 `pselect6` 都会将这个已打开的描述符放入调用者指定的每个集合。未模拟缺少这项行为的旧版内核。

普通文件可配置 `extended_attributes`，分别声明[按名称读取的结果与有序名称列表](android-gki-kernels.md)。

属性值每个字节对应的两位十六进制字符，以及查询和列表中名称的 UTF-8 字节，计入 Linux 文件数据预算。引号、转义开销和空白仍计入 64 KiB 的元数据限额。

[`truncate` 和 `ftruncate`](https://github.com/torvalds/linux/blob/v6.12/fs/open.c#L66-L196) 可按路径或可写描述符设置普通来宾文件的字节长度。调用号在 x86-64 上为 76 和 77，在 arm64 上为 45 和 46。两种架构的 [API 28 Bionic](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r1/libc/SYSCALLS.TXT) 也支持 `truncate64` 和 `ftruncate64`。缩短会丢弃尾部数据，再次扩展时读到零。所有已打开的文件都保留原游标，即使游标已经越过文件尾。

负长度先于路径或描述符检查返回 `EINVAL`。只读描述符返回 `EINVAL`，已关闭的描述符返回 `EBADF`，目录路径返回 `EISDIR`。缺少 `write_limit` 或新长度超过额度时，程序以 `unsupported_service` 停止，内容和元数据保持原样。启用 `track_write_metadata` 后，扩展形成的空洞不占块，缩短会释放完全移除的 4 KiB 页。修改时间和状态变更时间使用来宾实时时钟。

启用 `linux_files` 后，Linux 和 Android LP64 来宾可通过原始系统调用、Bionic `syscall` 或 API 28 同名导入使用[描述符同步接口](https://github.com/torvalds/linux/blob/v6.12/fs/sync.c#L140-L293)。下表的调用号按 x86-64 / arm64 排列。

| 接口 | 调用号 | 来宾结果 |
| --- | --- | --- |
| `fsync` | 74 / 82 | 普通文件、memfd 和普通目录成功，也支持只读打开 |
| `fdatasync` | 75 / 83 | 与 `fsync` 相同 |
| `syncfs` | 306 / 267 | 对支持的描述符成功，包括管道和事件描述符 |
| `sync_file_range` | 277 / 84 | 普通文件、memfd、目录和动态 proc 文件在范围有效时成功 |

已关闭、无效或 `O_PATH` 描述符先返回 `EBADF`。`sync_file_range(fd, offset, count, flags)` 只接受低三位标志，起点和右开区间的终点都要能用非负的有符号 64 位偏移表示。长度为零表示直到文件末尾。标志或范围无效时先于类型检查返回 `EINVAL`。管道、套接字、eventfd、timerfd 和 epoll 的合法范围返回 `ESPIPE`，对它们调用 `fsync`、`fdatasync` 会返回 `EINVAL`。这两个调用对动态 proc 文件和目录也返回 `EINVAL`。标准流、建模设备和 pidfd 以 `unsupported_service` 停止。

来宾写入时已经更新快照。同步不改变文件游标、内容、已分配区间或时间戳，不向宿主文件系统回写，也不提供持久化保证或模拟延迟存储错误。

LP64 [`fallocate`](https://github.com/torvalds/linux/blob/v6.12/fs/open.c#L231-L324) 支持已开启 `track_write_metadata` 的可写内存文件和工作负载中新建的文件。它沿用写入额度 `write_limit`、虚拟时钟和 4 KiB 分配页，即使扩展文件也不移动任何游标。API 28 的 Bionic 客户程序可按名称导入 `fallocate` 和 `fallocate64`。

- 模式 `0` 预留页面，必要时扩展文件。`FALLOC_FL_KEEP_SIZE`（`1`）只预留页面。首次预留会增加 `st_blocks`，但 `SEEK_DATA` 仍视该页为空洞。写入或[再次预留](https://github.com/torvalds/linux/blob/v6.12/mm/shmem.c#L2214-L2231)时会初始化该页。截断到相同或更短的长度会释放文件末尾之外的整页。
- `FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE`（`3`）将指定范围清零，仅释放完整覆盖的页，包括文件末尾之外的预留页。文件长度不变。
- 关闭的描述符返回 `EBADF`。偏移为负或长度非正时返回 `EINVAL`，有符号区间溢出返回 `EFBIG`。已跟踪的可写文件对其他模式返回 `EOPNOTSUPP`。预留范围超出额度或可写文件缺少分配跟踪时，程序会在修改文件前以 `unsupported_service` 停止。

[文件复制](https://github.com/torvalds/linux/blob/v6.12/fs/read_write.c#L1240-L1636)只在两个已打开的来宾普通文件之间进行。目标文件需要 `write_limit`，超出额度会在写入前停止。成功写入按现有规则更新稀疏页和元数据。

- `sendfile(out, in, offset, count)` 总是使用目标游标。`offset` 为空时使用源游标，也可以传入有符号 64 位源偏移地址。以 `O_APPEND` 打开的目标返回 `EINVAL`。同一文件内的重叠传输暂不支持。
- `copy_file_range(in, in_offset, out, out_offset, count, 0)` 允许两端独立选择偏移地址或共享游标。标志非零或同一文件内的复制区间重叠返回 `EINVAL`。追加模式的目标返回 `EBADF`。两端元数据记录了不同设备号时返回 `EXDEV`。
- 短复制按实际字节数推进选中的偏移。数据已经写入后，回写偏移仍可能返回 `EFAULT`。`copy_file_range` 会继续尝试更新另一端。`sendfile` 成功读取显式偏移后，即使遇到文件结尾或调用出错也会回写。

启用 `track_write_metadata` 的普通文件，以及工作负载中新建的文件，支持通过原始 `lseek` 或 Bionic 的 `lseek`、`lseek64` 查询 `SEEK_DATA` 和 `SEEK_HOLE`。查询从指定字节开始，使用与块计数相同的 4 KiB 分配页。写入全零的页仍算数据，扩展时未分配的整页是空洞。连续数据一直延伸到文件末尾时，`SEEK_HOLE` 返回文件长度。

起始偏移为负、达到或越过文件末尾，或 `SEEK_DATA` 找不到后续数据时，调用返回 `ENXIO`，已共享的游标保持原样。没有分配记录的文件仍会以 `unsupported_service` 停止。规则参考 Linux 的 [shmem 定位](https://github.com/torvalds/linux/blob/v6.12/mm/shmem.c#L3144-L3162)和[页缓存查找](https://github.com/torvalds/linux/blob/v6.12/mm/filemap.c#L2840-L2898)。

选择 `android16-6.12` 或 `android17-6.18` 后，可以通过 [`fcntl(fd, F_CREATED_QUERY)`](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/fs/fcntl.c) 查询这次打开是否使用 `file_creations` 配额创建了文件。两种 LP64 架构的命令号都是 1028。创建文件的描述符和副本返回 1，删除目录项后仍保持该结果。重新打开已有文件或使用 `O_PATH` 时返回 0。继承的标准流缺少创建记录，查询会明确停止。旧版内核行为见 [GKI 版本说明](android-gki-kernels.md)。

`file_renames` 可授权在同一父目录内移动已跟踪元数据、链接数为一的普通文件。默认只允许移动到空闲名称。例如，配置 `{"parents":["/work"],"limit":2,"replace_existing":true}` 后，`rename`、`renameat` 和零标志的 `renameat2` 还可以覆盖另一个符合条件的文件。被[覆盖的文件](https://github.com/torvalds/linux/blob/v6.12/mm/shmem.c#L3516-L3545)失去链接，已打开的描述符仍保留其数据、偏移、inode 和写入额度。覆盖消耗一次重命名额度，独立的 `file_unlinks` 授权不受影响。

[`renameat2`](https://github.com/torvalds/linux/blob/v6.12/fs/namei.c#L4772-L4849) 的 `RENAME_NOREPLACE`（1）遇到已有普通文件返回 `EEXIST`。启用覆盖后，`RENAME_EXCHANGE`（2）能交换两个文件的名称，保留各自的链接数，只消耗一次额度。交换时缺少目标会返回 `ENOENT`。未知或冲突的标志返回 `EINVAL`，暂不支持白化文件。Android 的 [Bionic `renameat2` 符号](https://github.com/aosp-mirror/platform_bionic/blob/master/libc/include/stdio.h#L176-L184)从 API 30 起提供。API 28 配置通过原始系统调用或 `syscall` 传递标志，x64 调用号为 316，AArch64 为 276。

`file_unlinks` 可授权删除指定父目录内的单链接普通文件，文件和父目录需要提供可更新的元数据。父目录的所有目录游标必须为零。成功的 [`unlink` 或 `unlinkat`](https://github.com/torvalds/linux/blob/v6.12/mm/shmem.c#L3448-L3464) 会移除目录项并把链接数降为零。已打开的描述符仍能按原权限访问原文件，保留偏移、数据、inode、扩展属性和写入额度。重新创建同名文件需要单独的 `file_creations` 额度。

启用动态进程文件后，`/proc/self/fd/N` 的[链接目标](https://github.com/torvalds/linux/blob/v6.12/fs/d_path.c#L238-L274)会在删除前的路径后加上 ` (deleted)`。即使另有一个真实文件恰好叫这个名字，`/proc/self/fdinfo/N` 仍返回已打开对象的 inode。关闭最后一个描述符后，旧文件不能再访问，工作负载保留已计入预算的空间。

对普通来宾文件，`pread64`、`pwrite64` 使用一个缓冲区，`preadv`、`pwritev` 使用与 `readv`、`writev` 相同的向量导入规则。显式偏移以字节为单位，部分传输也不会移动通过 `dup` 共享的文件游标。以 `O_APPEND` 打开的文件仍从文件尾写入。写入需要 `write_limit`。负偏移会在查询描述符前返回 `EINVAL`，管道返回 `ESPIPE`。

[`preadv2` 和 `pwritev2`](https://github.com/torvalds/linux/blob/v6.12/fs/read_write.c#L1060-L1156) 在零标志下沿用原有向量读写语义。仅当偏移为 `-1` 时，传输后才会更新通过 `dup` 共享的文件游标。两个 LP64 架构的原始调用都从第 4 个参数读取完整偏移，忽略第 5 个参数，取第 6 个参数的低 32 位作为标志。

普通文件支持[单次追加标志](https://github.com/torvalds/linux/blob/v6.12/include/linux/fs.h)。`RWF_APPEND`（`0x10`）从文件尾写入，`RWF_NOAPPEND`（`0x20`）使以 `O_APPEND` 打开的文件也按指定位置写入。两者均仅作用于本次调用，不改变读操作选择的位置。非空传输使用 `RWF_NOAPPEND` 需要选择 GKI 分支。5.10 至 6.6 返回 `EOPNOTSUPP`，6.12 和 6.18 支持此标志，但与 `RWF_APPEND` 同时指定会返回 `EINVAL`。

普通文件也接受[单次同步标志](https://github.com/torvalds/linux/blob/v6.12/include/uapi/linux/fs.h#L292-L305) `RWF_DSYNC`（`0x02`）和 `RWF_SYNC`（`0x04`）。可单独使用、同时使用，或与允许的追加标志组合。写入的字节立即对来宾可见，同步标志不改变 `F_GETFL`，也不刷新宿主机存储。其余标志位会以 `unsupported_service` 停止。

[API 28 Bionic](https://github.com/aosp-mirror/platform_bionic/blob/android-9.0.0_r1/libc/SYSCALLS.TXT) 可直接调用 `pread`、`pwrite`、`preadv`、`pwritev` 及带 `64` 后缀的别名，v2 通过原始调用或 `syscall` 进入。

x86-64 的原始 `stat` 和 `lstat` 与 `newfstatat` 共享路径和元数据检查。两种架构都支持 `statx`，x86-64 的调用号为 332，arm64 为 291。Bionic 可经 `syscall` 调用。结果固定为 256 字节，返回 `STATX_BASIC_STATS`、分开的主次设备号和已声明的时间戳。未提供的出生时间、挂载标识、扩展属性位和填充字节均为零。可指定 `AT_STATX_DONT_SYNC` 读取当前快照。强制刷新会停止，保留掩码位或冲突的同步标志返回 `EINVAL`。

`statx` 和 `newfstatat` 使用空字符串和 `AT_EMPTY_PATH` 时查询现有描述符。若路径指针本身为零，已选 GKI 5.10 至 6.6 时返回 `EFAULT`，6.12 和 6.18 可查询非负描述符，6.18 还接受同时设置的 `AT_SYMLINK_NOFOLLOW`。6.12 的 `statx` 会先忽略 `AT_NO_AUTOMOUNT`，而 `newfstatat` 遇到这个标志和空指针时返回 `EFAULT`。未选版本时不猜测空指针行为。两种架构的 `faccessat2` 调用号均为 439，支持在已声明的路径或描述符上用 `F_OK` 检查存在性。`access`、`faccessat` 和 `faccessat2` 也可检查具有可变元数据的 tmpfs 文件和目录。`R_OK`、`W_OK`、`X_OK` 的组合要求全部命中，按所有者、主组或补充组、其他用户的顺序只取第一组匹配的权限位。该环境的实际身份与有效身份一致。`faccessat2` 搭配空字符串和 `AT_EMPTY_PATH` 时检查描述符持有的对象，含已改名或删除的文件和 `O_PATH` 描述符。`AT_FDCWD` 指向工作目录。仅有静态元数据的条目仍只支持存在性检查，权限模型不覆盖 ACL 和挂载策略。

`linux_files` 为 Linux ELF64 与 Android 提供封闭的只读文件目录；C++ 使用 `ProcessOptions::LinuxFiles`。`files` 必填且可为空，每项必填规范绝对路径 `path` 和二进制 `bytes_hex`。不读取宿主文件，也不推断进程命令行或 `/proc` 内容。缺失目录选项时文件服务仍明确停止；目录中未列出的路径返回 `ENOENT`。

```json
{"linux_files":{"files":[
  {"path":"/fixture/data","bytes_hex":"00ff410a805a"}],
  "descriptor_limit":256}}
```

`stdin_hex` 声明描述符 0 上的管道所含的字节；读完后管道报告文件结束。读取先检查整个用户范围，空请求返回 0，每次最多传输 16 个来宾页，默认共 64 KiB。缓冲区完全不可访问时返回 `EFAULT`；只有部分可访问时会停止，因为 Linux 按管道缓冲区计算这类复制，而声明的输入并不确定管道缓冲区的划分。描述符 0 随后与输出流一样，`lseek` 返回 `ESPIPE`。没有 `stdin_hex` 时，读取描述符 0 会停止，而不是编造数据或文件结束。可选的 `stream_metadata` 为 `stdin`、`stdout` 和 `stderr` 提供观测值，格式与 `metadata` 对象相同，且必须描述 pipefs 的 FIFO：模式为带权限位的 `S_IFIFO`，大小和块数为 0，块大小为 4096 字节。`fstat` 和空路径的 `newfstatat` 报告这些值；未声明的流仍会停止。已声明的管道对 `TCGETS`、`TIOCGPGRP` 和 `TIOCGWINSZ` 返回 `ENOTTY`，与 Linux 管道的 ioctl 一致；其他流 ioctl 会停止。输入字节计入目录的字节预算。参见 [Linux 管道实现](https://github.com/torvalds/linux/blob/v6.12/fs/pipe.c)。

```json
{"linux_files":{"files":[],"stdin_hex":"666c61670a",
  "stream_metadata":{"stdin":{"device":13,"inode":41,"mode":4480,
    "link_count":1,"uid":1000,"gid":1000,"size":0,"block_size":4096,
    "blocks":0,"access_time":{"seconds":0,"nanoseconds":0},
    "modification_time":{"seconds":0,"nanoseconds":0},
    "change_time":{"seconds":0,"nanoseconds":0}}}}}
```

每次打开建立独立游标，所有 guest 线程、Bionic、`syscall` 与原始陷阱共用描述符表；关闭释放最低可用编号。0–2 初始保留 stdin/stdout/stderr，stdin 没有默认内容。支持只读 `open/openat`、`read/close` 和普通 `lseek`，可选 `O_CLOEXEC` 及架构对应的 `O_LARGEFILE`。Bionic 单独处理 errno。读取故障保留已复制前缀，EOF 不探测目标映射。stdin 只含 `stdin_hex` 声明的内容。绝对路径忽略目录描述符。相对路径可以从已打开的目录出发，`AT_FDCWD` 需要显式声明 `working_directory`。打开、访问检查、状态查询、读链接、扩展属性、创建目录、改名和删除会逐段处理 `.` 和 `..`，因此 `missing/../data` 会返回 `ENOENT`。创建普通文件、改名和删除时，父目录的所有打开游标必须位于起点。`dup` 副本共享游标，可用 `lseek(fd, 0, SEEK_SET)` 回到起点。目录、写入和链接需要各自的显式声明，未知形式仍不支持。

`descriptor_limit`: 3–4096 (256). `files`: ≤ 256. `path`: < 4096 bytes; component ≤ 255 bytes. Total bytes + paths + NUL ≤ 16 MiB; JSON 元数据 ≤ 64 KiB. [Complete contract / 完整约定](../process-emulation.md#explicit-memory-files).

零长度读取的地址可以等于用户地址范围的末端。先验证原始地址范围，再检查文件位置加原始长度是否超过 `INT64_MAX`；超过时即使已到 EOF 也返回 `EINVAL`，游标保持不变。

每项还可提供完整的 `metadata`；C++ 用 `LinuxFileOptions::Metadata` 按已有文件路径保存。`fstat`、`fstat64` 和 syscall 共用这些固定观察值，不推断宿主身份或按内容长度生成 size，也不改变游标。元数据必须包含设备、inode、模式、链接数、UID/GID、大小、块大小、块数和三组时间；仅接受普通文件，时间为有符号 64 位秒及规范纳秒。超出 JSON 精确整数范围的值使用十进制字符串。x64/AArch64 分别写入 144/128 字节，rdev 和填充清零；无效描述符为 `EBADF`，完全不可写缓冲区为 `EFAULT`。缺少元数据、未知标准流或部分可写缓冲区明确停止，保留原字节。完整字段与范围见上方约定。

```json
{"linux_files":{"files":[{"path":"/fixture/virtual","bytes_hex":"616263",
  "metadata":{"device":1,"inode":"18446744073709551615","mode":33060,
    "link_count":1,"uid":1000,"gid":1000,"size":0,"block_size":4096,"blocks":0,
    "access_time":{"seconds":0,"nanoseconds":0},
    "modification_time":{"seconds":0,"nanoseconds":0},
    "change_time":{"seconds":0,"nanoseconds":0}}}]}}
```

<!-- i18n-section: windows-pe64 -->

## Windows PE64 配置

`windows-pe64-v1` 支持有界 Windows x64/ARM64 控制台进程，包括 PEB/TEB、静态和动态 TLS、`DllMain`、具名 Win32 API 和显式无环 DLL 图。客户模块支持按名称／序号导入代码及数据、DIR64 重定位、转发导出和真实加载器链表身份。`LoadLibraryA`／`LoadLibraryW`、`FreeLibrary` 和 `GetProcAddress` 使用配置的模块目录。CRT／GUI、ARM64 基于栈帧的用户态 SEH、线程和通用 Windows 应用兼容性仍待完成；原生 ARM64 KVM/WHP 证据仍缺失。

`WindowsProcessTime.cpp` 管理基于主机时钟的 `GetSystemTimeAsFileTime`、`GetTickCount`、`QueryPerformanceCounter`、`QueryPerformanceFrequency` 与 `ZwDelayExecution`。FILETIME 以 1601 年为起点，单位为 100 ns；性能计数器使用单调时钟并报告 10 MHz 频率，毫秒 tick 计数按 32 位回绕。支持不超过 500 ms 的非警觉相对延迟和零间隔；警觉等待、正数绝对时间和更长延迟明确停止，不缩短等待或报告成功。这些服务保持 LastError，各 CPU 后端使用同一模型。 `ZwDelayExecution` 仅读取 `BOOLEAN` 的低 8 位，参数寄存器的未使用高位不会改变等待策略。

[Windows x64 ABI](https://learn.microsoft.com/cpp/build/x64-calling-convention), [QueryPerformanceFrequency](https://learn.microsoft.com/windows/win32/api/profileapi/nf-profileapi-queryperformancefrequency), [FILETIME](https://learn.microsoft.com/windows/win32/api/minwinbase/ns-minwinbase-filetime).

Windows 虚拟内存新增 `VirtualAlloc`、`VirtualFree`、`VirtualProtect`、`VirtualQuery` 及当前进程的 `FlushInstructionCache`。OS 层管理预留区域，`AddressSpace` 统一管理已提交页面、权限和物理存储。测试覆盖动态代码改写、访问故障和内存额度回收。

`WriteProcessMemory` 对不超过 4 KiB 的当前进程写入，遵循 x64/ARM64 原生实测的已提交页面语义。它保留各区域的权限、已复制前缀、字节数和 LastError，包括 `ERROR_NOACCESS`、`ERROR_PARTIAL_COPY` 以及 RX 前缀写入后返回成功的情况。`WindowsMemoryWriteTests.cpp` 检查全部 25 种权限组合；`check_windows_memory_write.py` 在原生 Windows CI 上验证同一份原创可执行文件。未提交的目标区域仍明确不受支持。

私有分配支持 `MEM_RESERVE`、`MEM_COMMIT`、`MEM_DECOMMIT`、`MEM_RELEASE` 和 `MEM_TOP_DOWN`，预留按 64 KiB 对齐，页面大小为 4 KiB。仅预留不消耗来宾 RAM。重复提交保留数据并更新权限，解除提交归还独立页面的存储。完整范围校验和分阶段分配避免普通分配或权限失败留下部分修改。查询返回 48 字节的 x64/ARM64 内存信息结构，并仅在同一次分配内向后合并。初始映像、环境、堆区域、API 入口和栈边界均参与地址分配；栈的分配标识与 TEB 一致。如果成功的 `VirtualProtect` 将旧权限的输出地址改成只读，新权限仍生效，输出内容保持不变，调用仍返回成功。 对未完整提交范围的权限修改失败时，返回 `ERROR_INVALID_ADDRESS`，旧权限输出写为 `PAGE_NOACCESS`，各页权限保持不变。

支持的权限为 `PAGE_NOACCESS`、`PAGE_READONLY`、`PAGE_READWRITE`、`PAGE_EXECUTE_READ` 和 `PAGE_EXECUTE_READWRITE`。保护页、仅执行及写时复制策略、缓存修饰符、大页、reset/write-watch/占位区域及修改模型拥有的运行时映射仍明确拒绝。仅私有虚拟分配可解除提交或释放。

[VirtualAlloc](https://learn.microsoft.com/windows/win32/api/memoryapi/nf-memoryapi-virtualalloc), [VirtualFree](https://learn.microsoft.com/windows/win32/api/memoryapi/nf-memoryapi-virtualfree), [VirtualProtect](https://learn.microsoft.com/windows/win32/api/memoryapi/nf-memoryapi-virtualprotect), [VirtualQuery](https://learn.microsoft.com/windows/win32/api/memoryapi/nf-memoryapi-virtualquery), [MEMORY_BASIC_INFORMATION](https://learn.microsoft.com/windows/win32/api/winnt/ns-winnt-memory_basic_information).

```bash
neverd emulate guest.exe --profile=windows-pe64-v1 \
  --options='{"backend":"auto","arguments":["guest.exe","argument"],"environment":["MODE=test"]}'
```

单线程配置将 PE32+ EXE 保持在首选基址，接收可带入口及静态 TLS 的显式 DLL。`WindowsProcessOptions::Modules` 或 JSON `windows.modules` 通过 `name`、`path` 提供最多 64 个客户模块基本名及主机输入路径，不搜索或执行主机 DLL。ASCII 名称不区分大小写；重复名称和覆盖系统 API 提供方均拒绝，只读取可达文件。按名称／序号导入的函数和数据绑定实际映射导出；导出空洞、缺失符号、循环、绑定／延迟导入和未支持的加载配置／CFG 明确失败。可重定位 DLL 遇到地址冲突时应用 DIR64；固定地址冲突和写入链接元数据的重定位在发布受影响映像前失败。

`readPEProgramExports` 拥有原始导出身份及有界元数据读取范围；`WindowsProcessModules` 拥有客户模块图和进程统一的精确提供方／名称 API 跳板。`VirtualMemory` 在映射前登记所有映像，`AddressSpace` 管理页面及权限。PEB/LDR 仅列出真实映像，初始化链表保留加载器登记顺序，并与按依赖计算的挂接调用顺序分别维护。`GetModuleHandleW` 接受 NULL 或 ASCII 基本名，不区分大小写，无扩展名时补 `.dll`；路径、非 ASCII 查询及末尾点规则仍不支持。名称缺失返回错误 126，成功保持 LastError。API 模型不等同于已安装的系统 DLL。

输入文件总字节数和映像总范围各自受 `memory_limit` 限制，运行时映射也计入映像预算。准备阶段共享 65,536 条记录、64 MiB 元数据读取、名称长度和整个任务的截止时间限制；阻塞式主机 I/O 不保证硬实时。原创 EXE→DLL→DLL 样例检查重定位指针、序号调用、共享数据、API 指针身份、`MEM_IMAGE`、加载器链表及 EXE TLS 挂接／分离。`NeverDWindowsProcessTests` 包含这些检查和直接原生 Windows 对照；`NeverDPEProgramExportsTests` 验证畸形元数据及资源计费，`NeverDProcessPublicTests` 验证 C ABI/CLI 模块目录一致性。不可用后端明确跳过。

`WindowsProcessLifetime` 在同一个 CPU 和执行预算下，按依赖顺序执行 DLL TLS 回调及 `DllMain`，随后执行 EXE TLS 和入口。每个模块都有独立 TLS 索引及对齐的数据块，从完成重定位和导入绑定的映像复制，共享 64 KiB 空间。TLS 保留参数为零，启动／进程退出的 `DllMain` 接收不透明非空值。显式进程退出按加载器链表的逆序分离已完成初始化的 DLL，再执行 EXE TLS 退出回调，即使 EXE 初始化尚未运行。启动 `DllMain(FALSE)` 以 `0xc0000142` 退出，不发送分离通知。故障和预算耗尽不伪造清理。带客户 DLL 的 PE 入口返回涉及尚未支持的线程终止，明确停止。非零 `SizeOfZeroFill` 仍不支持；实际 TLS 模板中的零初始化字节受支持。 无入口 DLL 接收 TLS 挂接通知，但不接收进程分离通知。

`WindowsProcessExports` 为静态导入和 `GetProcAddress` 共用名称／序号解析，覆盖代码、数据、别名及链式转发。 只有实际引用的启动转发才引入目录中的模块和初始化依赖，未使用的转发不加载文件。 导出名称区分大小写；名称缺失返回 NULL／错误 127，直接查询缺失序号（包括空洞）返回 NULL／错误 182，查询参数为空指针返回错误 87，成功保留 LastError。 未知模块句柄仍不支持。 有界 API 清单按精确提供方／名称一次性保留调用入口。 解析检查每个查询映像的实时 PE 头和导出元数据，拒绝修改或不可读字节，转发链最多 64 项，并共享准备阶段剩余的元数据额度及执行截止时间。 转发到空洞时返回目标映像基址并保留 LastError；转发到零序号返回错误 87。 返回基址是数据地址，不授予映像头执行权限。 运行时转发可以加载配置目录中的模块，并在返回查询结果前完成初始化。仍不支持实时改写导出表。

`WindowsProcessLoader` 从 `windows.modules` 加载 ASCII DLL 基名，统一管理显式引用、共享依赖和启动模块保留。重复查询转发导出不会增加额外引用。模块目录槽位在重载时使用新的驻留代次。TLS 和 `DllMain` 在同一 CPU 上、被暂停 API 的栈帧下方执行；恢复寄存器保留客户内存写入，并使用实时返回地址。动态附加／分离的保留指针为零。显式加载期间的附加失败在清理后返回错误 1114，同时保留已成功的独立嵌套加载。卸载释放映像映射和 TLS，重载恢复原始映像内容。模型之外对加载器链表或 TLS 指针的修改会明确失败。失败和重载都不会重置文件、映像与元数据工作额度。系统提供方以已映射 PE 的基址作为模块句柄。文件系统搜索、非 ASCII 路径、`LoadLibraryEx` 标志、循环导入及正在初始化或卸载的同一模块的重入转换仍不支持。

DLL 作为进程输入时，由 `WindowsLibraryHost.cpp` 构造建模 PE EXE，在同一来宾 CPU 上执行 `LoadLibraryA` → `FreeLibrary` → `ExitProcess`。输入占用 64 个目录槽之一，保留自身文件名，与宿主及依赖共享准备和执行预算。`GetModuleHandle(NULL)` 标识宿主；`GetModuleFileNameA` 接受驻留模块句柄。自身文件打开仍仅访问显式输入文件。附加失败复用普通错误 1114 与清理，不猜测导出函数签名。

`GetEnvironmentVariableW`, `SetEnvironmentVariableW`, `GetEnvironmentStringsW`, `FreeEnvironmentStringsW`, `ExpandEnvironmentStringsW` 共用 PEB 进程参数中的实时客户环境块。名称限 ASCII 且忽略大小写，值为 UTF-16。修改前校验输入、容量及可写内存。快照不受后续修改影响，释放时回收客户内存。模型的环境块上限为 64 KiB；字符串与展开操作有明确边界并检查工作负载截止时间。未知指针归属、格式错误的环境块、ANSI 代码页及展开缓冲区重叠仍不支持。`WindowsEnvironmentTests.cpp` 在可用后端比较原创 x64/ARM64 样例，CI 必须执行独立的原生 Windows 对照。

`WindowsProcessHeap` 统一管理进程堆的分配、[`HeapReAlloc`](https://learn.microsoft.com/en-us/windows/win32/api/heapapi/nf-heapapi-heaprealloc)、释放和尺寸查询。调整大小保留原有有效数据；`HEAP_ZERO_MEMORY` 清零新增字节，`HEAP_REALLOC_IN_PLACE_ONLY` 禁止搬迁。重分配失败时保留旧块，返回 NULL 并设置 `ERROR_NOT_ENOUGH_MEMORY`（8），与原生观测一致。独立页内存使收缩和释放能归还容量，分阶段扩容及有界复制检查工作负载截止时间。自定义堆、异常生成标志、未知归属以及不可访问的复制或清零范围均明确停止。`WindowsHeapTests.cpp` 覆盖两种 ISA、强制搬迁、预算复用和失败原子性；CI 也在原生 Windows 上运行同一原创 EXE。

`windows.peb_version` 显式提供 PEB 的 `major`、`minor`、`build` 和 `platform` 字段。四个无符号整数字段必须齐全；`build` 为 16 位，其余为 32 位。省略此选项时保留配置的零填充版本字段。`WindowsProcessEnvironment` 统一负责 x64 与 ARM64 的初始化。此输入不选择原生系统调用编号，也不证明对应 Windows 版本的兼容性。捕获与原生重放必须在保留代码所依赖的环境字节上保持一致。

`WindowsSystemModules` 为两种 ISA 构造有界的 `ntdll.dll`、`kernelbase.dll` 和 `kernel32.dll` PE64 模型映像。ASCII `GetModuleHandleA` / [`GetModuleHandleW`](https://learn.microsoft.com/en-us/windows/win32/api/libloaderapi/nf-libloaderapi-getmodulehandlew)、`LoadLibraryA` / `LoadLibraryW` 与 [`GetProcAddress`](https://learn.microsoft.com/en-us/windows/win32/api/libloaderapi/nf-libloaderapi-getprocaddress) 共用其映射基址；PEB/LDR 和 `MEM_IMAGE` 描述同一批映像。静态导入、按名称查询和客户 DLL 转发使用相同 API 跳板与导出解析器。提供方固定驻留，不执行客户初始化回调，普通客户 DLL 全部卸载后不会阻止入口返回。头部或导出元数据改变会停止查询。未知系统导出名称和非零系统序号查询明确停止；已建模名称的大小写不匹配和空名称返回错误 127，空指针查询返回 87。生成的字节和地址属于模型策略，不复刻特定 Windows DLL 布局、原生序号或跨提供方别名。`WindowsSystemTests.cpp` 对照原始 x64/ARM64 EXE 与原生 Windows，并独立观察八次初始线程返回。

`WindowsProcessExceptions` 在同一 CPU 和进程预算内实现 `AddVectoredExceptionHandler`、`RemoveVectoredExceptionHandler` 和 `RaiseException`。有序处理器可注册或移除处理器、触发嵌套异常、调用已建模 API、加载 DLL 以及退出进程。x64/ARM64 数据访问异常和 x64 整数除法异常可在校验客户对 `CONTEXT` 的修改后恢复；通用寄存器、SIMD 和受支持的浮点状态会保留。软件异常经模型提供方中的真实返回指令继续执行。模型限制为最多保留 128 个注册项、嵌套 16 层。非法处置值、被修改的异常指针、不支持的上下文字段和超限均明确失败。ARM64 基于栈帧的 SEH／展开、调试器派发及执行／保护页异常仍不支持。`WindowsExceptionTests.cpp` 将原创 EXE／DLL 场景与原生 Windows 对照；原生 ARM64 KVM/WHP 证据仍待补齐。 [AddVectoredExceptionHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-addvectoredexceptionhandler), [RemoveVectoredExceptionHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-removevectoredexceptionhandler), [RaiseException](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-raiseexception), [CONTEXT x64](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-context), [ARM64_NT_CONTEXT](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-arm64_nt_context). 软件异常记录带有 `EXCEPTION_SOFTWARE_ORIGINATE`（`0x80`），与调用者传入的不可继续标志分别处理；原始 Windows 可执行文件精确核对软件异常和硬件异常的标志值。 [EXCEPTION_RECORD](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-exception_record).

`WindowsProcessContext` 保留每个派发帧的来源。已支持的 x64 数据访问和除法故障在 `CONTEXT.EFlags` 中呈现 RF（`0x10000`）；`RaiseException`（包括软件抛出的访问违规码）保留当前上下文。来源信息贯穿 VEH/VCH 和 SEH 搜索／展开。合法继续执行时恢复不含 RF 的逻辑 CPU 标志；客户修改 RF 会在发布状态前被拒绝。此受限配置不模拟指令断点或客户控制的 RF。`WindowsExceptionTests.cpp` 检查保存记录、恢复，以及拒绝时 CPU／RAM 不变。

Windows ring3 按独立原生观测，将 checked x64 的 `operand_alignment` 故障映射为 `STATUS_ACCESS_VIOLATION`，参数为 `[read, UINT64_MAX]`，存储指令也相同。原因由 CPU 层提供，Windows 不凭向量 13 猜测或重新解码指令。`WindowsAlignmentProcessTests.cpp` 执行原始 PE 指令，覆盖 72 种故障情境和 9 次地址修复重试（`72 + 9`），检查 PC、RF、XMM 和 RAM。未分类或字段不一致的故障仍会拒绝。进程与驱动故障报告保留可空的 `cause` 和十六进制 `error_code`，区分缺失与零。此派发适用于 checked x64 用户态执行契约。

`AddVectoredContinueHandler` 和 `RemoveVectoredContinueHandler` 管理独立的有序列表，与异常处理器共用最多保留 128 个注册项的限制。向量异常处理器接受继续执行后，继续处理器读取同一份可修改的异常记录和 `CONTEXT`；最终上下文校验在这些回调完成后进行，包含嵌套异常与 DLL 通知。两类处理器的句柄不可交叉移除。`WindowsContinuationTests.cpp` 将顺序、提前结束派发、增删、上下文修复、嵌套派发、加载器回调及进程退出的原创 EXE 场景与原生 Windows 对照。已测 Windows x64 向量处理路径允许在设置 `EXCEPTION_NONCONTINUABLE` 时继续执行；这不代表基于栈帧的 SEH 行为。原生 ARM64 执行仍未验证。 [AddVectoredContinueHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-addvectoredcontinuehandler), [RemoveVectoredContinueHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-removevectoredcontinuehandler).

`RtlCaptureContext` 已通过 `kernel32.dll` 和 `ntdll.dll` 支持 x64、ARM64。共享的 `WindowsProcessContext` 与 `IntegerABI` 保存调用者 PC/SP，不修改 CPU 状态或 LastError。原生 Windows 观察确认 x64 标志为 `0x10000f`，未涉及的 home／调试／向量存储保持原样，x87 地址字段保留传统的低 32 位；ARM64 从 LR 保存 PC，并清零记录中的 X0/LR。寄存器、SIMD 与浮点控制来自客体；x64 选择子和 MXCSR 能力掩码遵循配置的客体 CPU。无效、未对齐或部分不可访问的目标记录在写入前明确失败。`WindowsContextTests.cpp` 覆盖静态导入、提供者查询、VEH 回调、跨页输出及失败原子性。`scripts/check_windows_context.py` 在原生 Windows x64、ARM64 上运行原创程序，并单独验证非空 x87 状态。这些 ARM64 API 观察不代表原生 KVM/WHP 执行验证。上下文恢复、栈回溯和动态函数表仍需继续实现。 `WindowsProcessServices.def` 声明精确的模块限制：模型在 `kernelbase.dll` 中查询此符号时返回 `ERROR_PROC_NOT_FOUND`（127），与原生观察一致，不凭空增加导出。 [RtlCaptureContext](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtlcapturecontext).

`WindowsProcessSEH` 使用 `os/windows/exception/` 中共享的 `X64SEH`（`NeverDEmulationWindowsException`，无需启用驱动环境），处理 x64 `__C_specific_handler` 和 UNWIND_INFO V1。VEH 搜索结束后支持过滤器、finally 回调、非局部处理器跳转、嵌套／冲突展开以及重定位 EXE/DLL 栈帧，保留非易失 GPR/XMM 状态。过滤器选择继续执行时，VCH 使用同一份 `CONTEXT`。`WindowsSEHTests.cpp` 将 23 个原创场景与原生 Windows 对照；KVM/WHP/Unicorn 共用这些语义。派发在进程预算内重新校验映像代次、头部、展开／作用域字节、语言处理器代码区域及 IAT 绑定。元数据被修改或保留的映像被卸载时明确失败。ARM64 栈式 SEH、C++ EH、动态函数表、通用 RtlUnwind/NtContinue、跨加载器／VEH／VCH 回调边界展开仍不支持。

当记录包含 `EXCEPTION_NONCONTINUABLE` 而 x64 过滤器返回 `EXCEPTION_CONTINUE_EXECUTION` 时，系统使用新上下文派发 `STATUS_NONCONTINUABLE_EXCEPTION`（`0xc0000025`，标志 `0x81`，关联记录指针为空）。先重新运行 VEH，再从保留的逻辑栈重新搜索，在相同深度与执行预算内保留 finally 顺序和 EXE/DLL 栈帧身份。23 个原生场景包括 21 个成功执行和两个终止场景：即使恢复原始 `CONTEXT`，VEH/VCH 接受继续这个二次异常后，它仍未处理。模型将此结果报告为运行时失败。软件异常地址等于保存的 PC；内部派发器地址和寄存器布局由模型定义。 [Windows x64 CI](https://github.com/NeverSight/NeverD/actions/runs/37141166235).

动态卸载回调开始前，模块已退出初始化链表；其映射、名称查询及加载／内存链表成员身份在回调期间仍然有效。入口返回的原生对照单独观察初始线程，不将系统工作线程的存活时间当作入口返回时间。

`WindowsDynamicTests.cpp` 使用原始 x64/ARM64 DLL 和 EXE，对照独立原生 Windows 观测，覆盖引用计数、共享依赖、嵌套加载、附加失败清理、转发查询、进程退出、无入口 DLL 以及重载时重新初始化 TLS。额外回归拒绝被修改的加载器元数据和失效代码指针，保持累计准备额度，并确保被中断 API 的结果仍未完成。Windows CI 强制执行原生对照和 WHP 用例；交叉编译与 Unicorn ARM64 不代表原生 ARM64 已执行验证。

`GetProcAddress` 转发链任何位置缺失库均返回错误 127；显式 `LoadLibrary` 加载目录中缺失的模块返回 126。原生对照和各可用后端都断言全部 41 个已声明加载场景；在 Windows 上，每种 DLL 变体都会重复 16 次验证全部卸载后从入口返回。 `GetProcAddress` 转发目标的初始化失败也在清理后返回 127。进程分离回调保留退出调用方的栈内容。

`WindowsExportTests.cpp` 使用原始 x64/ARM64 DLL 和 EXE，验证转发的代码／数据／序号调用、别名、初始化期间查询、重定位、大小写敏感的缺失项、LastError、循环及非驻留目标、无效指针，以及成功查询后的元数据修改。同一 EXE 具有独立原生 Windows 对照；原生 CI 强制执行 WHP 用例。C ABI／CLI 测试对比完整报告。原生 ARM64 硬件证据仍待补齐。 有导出表和无导出表的 EXE 变体覆盖两种依赖图、PEB 链表顺序、退出通知顺序，以及名称／序号／空指针的错误码。

`WindowsLifetimeTests.cpp` 将冻结的通知序列与独立原生 Windows 进程及 KVM/WHP/Unicorn 执行对比，覆盖正常退出、入口返回、两个 DLL 初始化失败、四处提前退出及无入口 DLL。另行验证回调故障、共享预算、重定位 TLS 字段和 TLS 总容量。原生入口返回探针保留初始线程句柄，重复64 次核对线程退出码及精确线程／进程通知序列。观察完成后终止剩余子进程线程，不将其进程退出码当作入口返回值。

```json
{"windows":{"modules":[{"name":"middle.dll","path":"inputs/middle.dll"},{"name":"leaf.dll","path":"inputs/leaf.dll"}]}}
```

x64 的 GS、ARM64 的 x18 指向 TEB。 支持栈边界、自指针、PID/TID、PEB、进程参数、LastError 和 TLS。 输入严格按 UTF-8 解码为 UTF-16，argv 按 Microsoft CRT 规则加引号。 环境变量名限 ASCII，拒绝忽略大小写后的重名；值可为 Unicode，排序后以双 NUL 结束，不继承主机环境或文件系统。 静态 TLS 复制模板、清零 BSS 并写入 32 位索引；动态 TLS 使用独立 TEB 槽位。 启动和退出按顺序读取实时回调表，所有指令与具名调用共享截止时间和资源额度。 正常进程退出运行退出回调。 入口返回只支持当前没有驻留客户 DLL 的情况；进程退出清理期间再次调用 `ExitProcess` 仍不支持。

精确 API 清单由 `WindowsProcessServices.def` 管理：`ExitProcess`、`RtlExitUserProcess`、标准输出句柄及同步 `WriteFile`、LastError、进程／线程标识与伪句柄、`GetCommandLineW` / `HeapReAlloc`、进程堆分配／释放／大小、动态 TLS，以及 `LoadLibraryA` / `LoadLibraryW` / `FreeLibrary` / `GetModuleHandleA` / `GetModuleHandleW` / `GetProcAddress`。提供方限定为 `kernel32.dll`、`kernelbase.dll`、`ntdll.dll` 并精确匹配导出名。直接 syscall 或伪造回调入口不能选择 API 模型。堆由进程拥有并在释放时回收；输出保留二进制字节，Win32 参数错误与不支持的异步 I/O、用户异常分开处理。指针别名会观察到完成计数的初始清零和实际返回地址的变化。

`windows.native_calls` 报告保留 DLL／函数名、声明的标量参数及可空返回位值，不伪造 NT syscall 编号。`NeverDWindowsProcessTests` 覆盖真实 x64/ARM64 PE 启动、编译器 TLS、回调修改、堆／LastError、别名、畸形元数据、权限故障和预算；`NeverDProcessPublicTests` 验证 CLI/C ABI。Windows CI 直接运行相同 EXE 作为独立行为对照，并要求 WHP 用例通过；原生 ARM64 运行证据仍需要对应机器。

`WriteFile` 的非空输入缓冲区不可读时返回 `ERROR_INVALID_USER_BUFFER`（1784），将完成计数清零，并且不输出任何字节。

`windows.defer_unmodeled` 会加载那些含有模型未实现的加载器事实的镜像，只有当执行依赖其中某一项时才停止。API 清单之外的导出和目录之外的模块被绑定到不透明入口：每个标识解析为一个地址，执行它会以 `unsupported_service` 停止并指出 `module!export`。模型不解释的目录保持不解释，文件未提供后备的元数据不在加载时读取，穿过此类镜像的基于帧的异常分发会停止。`observeProcess` 增加一个 `ProcessObserver`，它在进程启动时和每个执行监视处读取已停止的进程；它不能改变来宾状态，由它结束运行时报告 `observer`。[脱壳](unpack.md)建立在这两者之上。

[PE/COFF](https://learn.microsoft.com/windows/win32/debug/pe-format), [ARM64 ABI](https://learn.microsoft.com/cpp/build/arm64-windows-abi-conventions), [WriteFile](https://learn.microsoft.com/windows/win32/api/fileapi/nf-fileapi-writefile), [TLS](https://learn.microsoft.com/windows/win32/api/processthreadsapi/nf-processthreadsapi-tlsgetvalue), [Wine 10.0 loader](https://github.com/wine-mirror/wine/blob/wine-10.0/dlls/ntdll/loader.c). [GetProcAddress](https://learn.microsoft.com/windows/win32/api/libloaderapi/nf-libloaderapi-getprocaddress).

<!-- i18n-section: verification -->

## 验证

```bash
cmake --build build-cpu --target NeverDLinuxProcessTests NeverDExecutionSessionTests NeverDX64MemoryUpdateTests NeverDThreadPointerTests --parallel 4
ctest --test-dir build-cpu -L '^NeverD(LinuxProcess|ExecutionSession|X64MemoryUpdate|ThreadPointer)Tests$' --output-on-failure
# 在构建共享库／CLI 时：
cmake --build build-cpu --target NeverDProcessPublicTests --parallel 4
ctest --test-dir build-cpu -L '^NeverDProcessPublicTests$' --output-on-failure
```

测试为两种 ISA 编译独立 ELF 入口汇编和 C，验证 data/BSS、真实启动元数据、系统调用错误、二进制输出、权限故障、部分写入、不支持的服务和跨执行量预算。TLS 用例初始化独立对齐的块、清零 TLS BSS、安装线程指针并检查切换后保留；x64 还检查 `arch_prctl` 错误不会丢失先前基址。不可用后端明确跳过。公开测试经过共享 C ABI 和 CLI，核对报告与退出码。静态 PIE 用例在自行重定位数据和函数指针前验证 auxv 和原始为零的 RELA 槽。映射测试单独检查选择分析字节源时保留 fixup；动态表测试覆盖缺失 section 及畸形／依赖输入。匿名内存用例覆盖两种 ISA 的分配、保护、空洞、重新映射、堆增长／收缩和可处理的系统调用错误；真实来宾写入验证普通和部分保护更改后的故障。x64 还在 RW/RX 切换之间重写同址代码并调用两版；同一 ELF 在 Linux 原生运行，作为独立结果／故障参照。纯内存测试覆盖预算耗尽、回收和不持有 RAM 的权威映射快照。交叉编译与 Unicorn ARM64 结果不构成原生 ARM64 KVM/WHP 证据。

**语言**：[English](../signature-selection.md) | [简体中文](signature-selection.md) | [繁體中文](../zh-TW/signature-selection.md) | [日本語](../ja/signature-selection.md) | [한국어](../ko/signature-selection.md) | [Français](../fr/signature-selection.md) | [Deutsch](../de/signature-selection.md) | [Español](../es/signature-selection.md) | [Italiano](../it/signature-selection.md) | [Русский](../ru/signature-selection.md) | [العربية](../ar/signature-selection.md)

[← 文档索引](README.md)

# 自动签名选择

> 本页是[英文指南](../signature-selection.md)的精简版，保留选择步骤、依据表、报告字段和测试入口；各个自带库的取舍依据留在英文指南中。

`neverd sigs INPUT --auto --sig-base signatures` 会在打开、解析或映射缓存条目之前选出模式文件。SDK 和 GUI 使用同一套 `SignatureDB` 选择逻辑。显式的 `--sig-file` 和 `--sig-dir` 加载保持调用方所选的内容。目录选择涵盖普通的 `.pat` 和 NeverD 的 `.npat` 模式，二者共用库名主干和编号分卷。`.npat` 文件带有显式的上下文约束，旧版读取器会忽略这些文件，只保留普通签名包。

工作台默认不在打开文件时自动应用签名。启用该选项后，优先使用程序旁的 `signature/` 目录；该处的悬空符号链接视为缺失。若未找到，则依次尝试 `NEVERD_SIGNATURE_DIR`，只有使用证书签名的 macOS 发行版才会继续查找用户数据目录（macOS 为 `~/Library/Application Support/NeverD/signature`，若存在也会使用 `/Library/Application Support/NeverD/signature`）。CLI 的 `--auto` 在 `neverd` 旁的 `signature/` 与旧版 `signatures/` 之后使用同一回退；`--sig-base` 覆盖搜索。回退目录须包含 `pe`、`elf`、`macho` 和 `features`。macOS 发行包不再内置签名树。`neverd sigs --fetch` 查询 NeverSight/NeverD 的 GitHub Releases，下载最新的 `*-signatures.tar.xz`（含每日 nightly 预发布），在该发行提供时核对 `SHA256SUMS`，并安装到程序旁的 `signature/`（macOS 上在 `.app` 旁）。只有使用证书签名的 macOS 发行版才写入用户的 Application Support。工作台在找不到本地树时提供同样的下载。`NEVERD_SIGNATURE_URL` 和 `NEVERD_SIGNATURE_TAG` 可固定某一归档。`NEVERD_SIGNATURE_SUMS_URL`、`NEVERD_SIGNATURE_SHA256` 和 `NEVERD_SIGNATURE_RELEASES_API_URL` 可覆盖测试用的校验列表与发行查询。若无法读取发行列表，则回退到 `v<version>` 发行上的 `neverd-<version>-signatures.tar.xz`。离线用户也可自行解压到该目录。已识别的 Linux 内核使用独立的 `linux-kernel` 签名树；压缩的 x86 启动镜像需要先解包。

## 选择步骤

1. 镜像格式、架构和指针宽度决定现有的 `pe`、`elf` 或 `macho` 树目录。
2. `loader/ImageProfile` 利用加载器已保留的元数据，判定镜像声明的操作系统、执行域和 C 运行时。`sigs/SignatureScopes.def` 描述已审核的自带库。只有当某个已知的镜像维度与文件记录的范围相矛盾时，才会跳过该文件。
3. 校验和有效的 PE Rich 头会选出现有的 `vs<year>` 发行版文件；若该发行版不可用，则保留与平台兼容的候选。同一个库的各分卷共享其选择结果。

| 镜像 | 使用的依据 |
| --- | --- |
| Windows 用户程序 | GUI/控制台子系统，或用户运行时导入 |
| Windows 内核/驱动 | Native 子系统加系统镜像标志，或内核提供方导入 |
| Windows CE / UEFI | 各自独立的 PE 子系统 |
| Android 原生镜像 | Android 标识注记，或确切的 Android 链接器路径 |
| Linux / FreeBSD | 显式 OS ABI、GNU/FreeBSD ABI 注记，或可识别的运行时 |
| glibc / musl | 可识别的解释器；glibc 也可由 `libc.so.6` 指明 |
| Linux 内核模块 | 带模块描述符和以 `vermagic` 记录结尾的 ELF 可重定位目标文件 |
| macOS / iOS / 模拟器 | Mach-O 构建平台，或受支持的旧式最低版本命令 |
| Apple 内核扩展 | Mach-O `MH_KEXT_BUNDLE` 文件类型 |

## 分类的局限

- 仅凭 PE native 子系统无法区分驱动与原生用户进程，仅凭 System V ELF 也无法确定 Linux、glibc 或用户态。因此普通目标文件、无标记的静态镜像或已剥离的内核可能保持未知。元数据相互冲突时，候选全部保留。
- 文件名和地址启发式都不提供平台依据。分类描述的是构建目标，并不证明当前 CPU 特权级，也不授权执行。`user`/`kernel` 对应 x86 上预期的 ring 3/ring 0 区分，不把 ring 术语套用到 ARM。
- WDK 和 Windows SDK 包把平台相关代码与通用辅助函数混在一起，WDK 还包含用户态库，所以它们的聚合文件没有内核/用户排除规则。通用的 MSVC、Intel math、Watcom 和 libgcc 辅助函数不会因为镜像使用其他编译器或属于内核而被丢弃。
- GCC/Clang 的生成器字符串无法标识每个静态链接库的版本，因此绝不会据此选定确切的运行时发行版。未知的库名保持可选；新增范围必须审阅该自带库的实际内容，而不是只看文件名前缀。
- Linux 和 Android 同属一个内核家族。运行时依据用来区分 bionic、glibc 和 musl 包，通用的 libgcc 辅助函数则保持可选。仅凭 Linux ABI 注记，无法判断镜像使用的是哪种用户环境。

选择只是[签名质量与性能约定（英文）](../signature-quality.md)的一部分：新增签名包需要有实测的净覆盖率、最终名称准确率以及运行时间和内存对比，而不只是记录更多。

## 报告

`neverd info INPUT --json` 会报告 `target_profile`，包括依据、冲突和可用的 Visual Studio 年份；文本视图显示系统、域和运行时。自动加载后，会话的头部 JSON 还会报告 `signature_selection`，给出可用、已选和已跳过的文件数；文本 `sigs` 命令同样显示这些数量，其 JSON 匹配数组契约不变。加载失败会保留原有数据库及其选择统计，手动更改成功后则会清除这些统计。

## 测试

`NeverDSignatureTests` 覆盖未知和冲突的输入、混合的 WDK 内容、分卷包、不可用的 MSVC 发行版、自定义名称、Linux 模块元数据，以及真实的 PE/ELF/Mach-O 头读取器。一个故意损坏且被排除的模式用来证明：选择发生在模式 I/O 之前。畸形或重复的 `PT_INTERP` 记录会在 ELF 加载器中失败。`NeverDSessionSignatureProfileTests` 从真实的 PE 头出发，经过自动选择、JSON 报告和手动加载重置，演练公开 SDK。

格式参考：[Microsoft PE 规范](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format)、[Linux 模块读取器](https://github.com/torvalds/linux/blob/master/kernel/module/main.c)和 [Apple Mach-O 声明](https://github.com/apple-oss-distributions/xnu/blob/main/EXTERNAL_HEADERS/mach-o/loader.h)。

**语言**：[English](../memory-safety-scan.md) | [简体中文](memory-safety-scan.md) | [繁體中文](../zh-TW/memory-safety-scan.md) | [日本語](../ja/memory-safety-scan.md) | [한국어](../ko/memory-safety-scan.md) | [Français](../fr/memory-safety-scan.md) | [Deutsch](../de/memory-safety-scan.md) | [Español](../es/memory-safety-scan.md) | [Italiano](../it/memory-safety-scan.md) | [Русский](../ru/memory-safety-scan.md) | [العربية](../ar/memory-safety-scan.md)

[← 文档索引](README.md)

# 原生内存安全扫描

> 本页是[英文指南](../memory-safety-scan.md)的精简版，保留命令、报告字段、退出码、支持的 ELF 目标和限制；Audit 的详细计数器和证明规则见英文指南。

请仅对自己拥有或获授权评估的二进制文件运行静态扫描。默认检查对象生命周期、初始化、边界和格式化字符串。

```sh
neverd scan program -o scan.json
neverd scan program --analyzer=audit
neverd scan program --analyzer=hunt --max-paths=32
```

复制 macOS 构建时，请把 `neverd` 与配套的 `libneverd.dylib` 放在一起。CLI 会在自身所在目录中查找 SDK，所以复制过去的这一对文件可以直接运行。

在桌面工作台中打开二进制文件，选择 **选项 → 分析 → 内存安全扫描**，选好分析器后点击 **扫描**。每个分析器的状态行会显示其覆盖情况。选中某个发现项即可查看它的范围、证据和源码。相同输入和设置下，CLI 与工作台生成的报告相同。

## 数据指针

`neverd scan binary --data-ptr` 会把 `neverd.data-ptr-scan` v1 JSON 报告写到标准输出或 `-o file`。原生加载器会选定 ISA、ABI、指针宽度和字节序。PE/COFF 和 ELF 使用 `.data`，Mach-O 使用 `__data`。

- `code_references` 统计带有已恢复的读取、写入或地址引用并指向 `.data` 的不同指令；既读又写同一对象的指令只算一次。`incomplete_functions` 统计解码不完整或含有未提升指令的已访问函数，它们已恢复的引用仍会计入。
- `data_pointers` 统计 `.data` 中整宽度、由文件支撑、且重定位解析到可读的非可执行数据节内的槽位。不同槽位可以指向同一个对象；剥离重定位会减少这个计数，即使存储的字节完全不变。

代码引用要求在已发现的函数中存在可恢复的地址。经由可变指针表的加载（例如 MIPS 和 PowerPC PIC 代码中基于 GOT 的访问）可能使最终地址未知，被剥离的镜像也可能丢失函数边界。请把 `functions_scanned` 与各项计数一起看。对于 MIPS、RISC-V 和 PowerPC，请扫描已链接的 ELF 镜像。

成功时返回 0。缺少数据节、扫描被取消或内存安全选项不兼容时返回 1。SDK 调用方可使用 `neverd_session_data_ptr_scan_json` 或 Python 的 `Session.scan_data_pointers()`。

## 阅读报告

顶层 `schema` 为 `neverd.memory-safety-scan`，`schema_version` 为 `1`。报告记录镜像格式和架构、汇总判定、两个分析器的摘要以及分组后的发现项列表。参见 [JSON Schema](../memory-safety-scan-v1.schema.json)。

`findings[].observations` 下的每条观察记录都会标明其 `analyzer`，并携带完整的 `finding`，包括符号来源、可达性和证据。各分组标识一个 `property`、加载镜像中的一个 `location` 以及所分析的 `scope`。同一条指令上不同的属性或范围会各自成组。

| 分析器状态 | 含义 |
| --- | --- |
| `completed` | 分析器已完成其清点。个别属性仍可能是 `UNKNOWN`。 |
| `disabled` | 调用方选择了另一个分析器。 |
| `canceled` | 取消检查点使分析器停止。 |
| `unsupported` | 输入或恢复出的提升结果无法支持所请求的分析，摘要会给出原因。 |
| `budget_exhausted` | 提升或分析的某个限制使覆盖提前结束。 |
| `failed` | 请求或分析器失败，摘要附带诊断信息。 |

`coverage_complete` 表示所有 **选定的** 分析器都在预算内完成了清点。`ok` 表示至少有一个分析器完成了其遍历，或在停止前产生了观察记录。只要成立了任何 `UNSAFE` 发现，就返回退出码 **2**，即使另一个分析器已停止。没有这类发现时，若有结论未定的观察记录或选定的分析器未完成，则判定为 `UNKNOWN`，退出码为 **1**。否则在所选静态检查范围内判定为 `SAFE`，退出码为 **0**。参数、文件加载和输出错误同样返回 **1**。

当 Audit 进入内存遍历阶段时，`analyzers.audit.direct_read_initialization` 统计它访问过的直接读取，每个读取恰好计入一行。`outside_or_unresolved` 非零表示 Audit 既无法证明整个读取已被前一次存储初始化，也无法把它当作局部栈槽，例如读取调用方的存储或未解析的地址。它可以与 `SAFE` 和 `coverage_complete: true` 同时出现，并使这些字节的初始化问题保持开放。对于运行时下标读取，`analyzers.audit.indexed_read_output` 报告这些字节是否在读取前已被写入，以及是否到达函数输出。

## MIPS、PowerPC 与 RISC-V ELF

同一个 `neverd scan` 命令会从 ELF 读取架构、字节序和 ABI。CLI、桌面工作进程和 SDK 共用这一选择逻辑。

| ELF 目标 | 已链接的栈读取对照样本 |
| --- | --- |
| MIPS32r2 o32 与 MIPS64r2 n64，大端和小端 | `UNSAFE`：识别出未初始化的读取及其所在函数。 |
| MIPS64r2 n32，大端和小端 | `UNSAFE`：另外检查 64 位栈寄存器上的 32 位有符号字条件。 |
| MIPS III o32，大端和小端 | 需要运行时 MMU 转换的访问判定为 `UNKNOWN`，原因为 `unresolved-memory-translation`。 |
| PowerPC32 与 PowerPC64 ELFv1/ELFv2，大端和小端 | `UNSAFE`：识别出未初始化的读取及其所在函数。 |
| RISC-V ILP32、LP64、ILP32D 与 LP64D，小端 | `UNSAFE`：识别出未初始化的读取及其所在函数。 |

要重建这些已链接的对照样本，请使用 Clang/LLD 22 和 GNU PowerPC64 binutils 2.40 运行 `python3 unittests/safety/fixtures/elf-profiles/build.py --clang clang --lld ld.lld --ppc64-ld powerpc64le-linux-gnu-ld`。ELFv1 函数描述符由 GNU ld 提供。

## 堆所有权与调试配套文件

对 `malloc` 的调用即使在 `void` 函数中，也可能把指针留在 ABI 返回寄存器里。有了匹配的声明，扫描就能区分这种泄漏与把所有权转交给调用方的函数。在 x64 和 ARM64 的 PE 上，扫描会检查 PDB 标识、该过程的代码贡献和 CodeView 返回类型。对于外部的 Mach-O dSYM，镜像与配套文件的架构和构建 UUID 必须一致；仅有映射文件只能提供名称。返回约定无法解析时，扫描对这种模式报告 `UNKNOWN`。

## 限制与证据

一次扫描只使用一个已加载镜像、一次原生提升，以及一组过程间事实和已匹配目录的调用点。每个分析器都沿用各自常规的路径、步数、循环、调用深度、不动点和求解器预算，扫描接受符号、目录和预算选项。在 CLI 中按 Ctrl-C，或在工作台中点击 **取消扫描**，都会请求协作式停止；当前遍历可能先完成再到下一个检查点，已完成工作的证据仍保留在报告中。如果桌面工作进程的回复超过 8 MiB 的传输上限，它会报告错误；要写出更大的报告，请使用 `neverd scan program -o scan.json`。

扫描既不需要运行目标，也不需要安装 Lean。版本 1 的报告只给出静态观察，不签发证明证书，因此未解决的证明义务保持 `UNKNOWN` 判定。参见[共享证据与 M3 试点，#1675](https://github.com/NeverSight/NeverD/issues/1675)。

## SDK

在 C 中，调用 `neverd_session_scan_json(session, NULL)` 即可使用默认值。若只选一个分析器，请将 `neverd_scan_options` 清零初始化，设置 `struct_size`，并在 `analyzers` 中指定 `NEVERD_SCAN_AUDIT` 或 `NEVERD_SCAN_HUNT`。需要覆盖目录或预算时，在 `analysis` 中提供借用的 `neverd_safety_options`。可选的 `cancel` 回调及其 `context` 在返回前保持借用。用 `neverd_free_string` 释放 JSON。在 Python 中，`Session.scan(analyzer="both")` 以映射形式返回同一份报告，包括部分结果。参见[分析限制与证据字段](memory-safety.md)。

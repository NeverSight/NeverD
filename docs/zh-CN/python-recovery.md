**语言**：[English](../python-recovery.md) | [简体中文](python-recovery.md) | [繁體中文](../zh-TW/python-recovery.md) | [日本語](../ja/python-recovery.md) | [한국어](../ko/python-recovery.md) | [Français](../fr/python-recovery.md) | [Deutsch](../de/python-recovery.md) | [Español](../es/python-recovery.md) | [Italiano](../it/python-recovery.md) | [Русский](../ru/python-recovery.md) | [العربية](../ar/python-recovery.md)

[← 文档索引](README.md)

# Python 产物恢复

直接把文件拖进[工作台](gui.md)，就能对照源码和原始指令。

> 本页是[英文指南](../python-recovery.md)的精简版，保留命令、支持的输入、CPython 版本表、报告字段与限制以及验证命令；各测试样本的覆盖细节见英文指南。

使用 **命令面板 → 恢复 Python 源码…** 或 `neverd python` 检查单个文件或 PyInstaller 目录。两者使用同一个离线 C++ 读取器，生成同一份 `language-recovery-v1` 报告。读取器把代码对象当作数据处理，因此恢复过程不需要 Python 解释器或打包器。

```sh
neverd python module.pyc
neverd python module.pyc --json -o report.json
neverd python module.pyc --function=1 -o function.py
neverd python dist/game --json -o components.json
neverd python dist/game --component=7 --json -o module-report.json
neverd python dist/game --component=7 --function=1 -o member-function.py
neverd python dist/game --native=12 -o extension.so
neverd python entry.marshal --profile=cpython-3.10
```

组件 ID 从清单中读取；函数 ID 属于所选组件或入口脚本的报告。默认的包视图显示入口脚本，并选中执行顺序中的最后一个脚本。选择某个模块可请求它自己的函数；选择某条指令，则在有重建行时跳到该行。**证据** 提供与 JSON 相同的诊断和映射。复制与导出源码作用于所选函数，导出报告包含本次请求的完整清单，所有文件导出都要求使用新路径。按 Ctrl+C 或 **取消** 可停止任务。

只要所请求的函数体可用，Python 源码导出就会成功；对于完整的源码、反汇编和清单报告，JSON 导出同样成功。部分完成或失败的任务也会写出诊断 JSON 并返回非零状态。原生命令会在重新核对所选字节的 SHA-256 后导出它们，打开一个常规的原生分析会话，并打印其中发现的函数；**在原生分析中打开…** 会在工作台中打开文件之前执行同样的身份核对。

## 输入

| 文件 | 依据与结果 |
| --- | --- |
| 原始 `.py` | `extracted_source`。导出保留原始字节，包括 BOM 和换行符。UTF-8、ASCII 和 Latin-1 有文本视图；其他编码保留可导出的字节和一条显示诊断。 |
| `.pyc` | 魔数决定代码对象、操作码和行表的布局，时间戳或哈希头保留各自的字段。判断源文件是否仍是最新，需要对应的原始文件。 |
| 原始 marshal 代码 | `.marshal` 文件需要显式指定经过验证的 CPython 配置。打包代码从外层 cookie 或 PYZ 魔数获取版本，证据冲突时给出诊断。 |
| PyInstaller onefile、onedir、CArchive 和 PYZ | 展开 zlib 成员之前，先校验成员名称、范围和重叠。清单涵盖入口脚本、模块、包、数据和原生镜像；外部依赖保留各自的包名和成员名，未解析的条目标为 `missing_member`。 |
| Cython、Nuitka 及其他原生镜像 | 有效的 Mach-O、ELF 和 PE 对象会交给原生后端处理，`PyInit_` 符号标识扩展模块的证据。已剥离符号的镜像可能只保留原生格式。 |
| Ren’Py | `renpy` 配置接受带版本证据的受支持 Python 源码、磁盘字节码和 PyInstaller 成员。Ren’Py 脚本容器（`.rpyc`）不受支持。 |

## CPython 版本对照表

每一行都使用由所记录的 CPython 解释器生成的字节码文件。测试样本包含一个模块、两个嵌套的代码对象、算术运算和一个条件分支；编译器反汇编提供独立的字节偏移和助记符，在同一解释器上执行恢复出的模块，则检查两个分支和函数结果。魔数标识磁盘布局，多个补丁版本可以共用同一个魔数。

| CPython | 测试用生成方 | 魔数字节（按文件中的顺序） |
| --- | --- | --- |
| 0.9.8 | 0.9.8 | 94 94 94 00 |
| 0.9.9 | 0.9.9 | 01 99 99 00 |
| 1.0 | 1.0.1 | 02 99 99 00 |
| 1.1 | 1.1.1 | 03 99 99 00 |
| 1.2 | 1.2 | 03 99 99 00 |
| 1.3 | 1.3 | 89 2e 0d 0a |
| 1.4 | 1.4 | 04 17 0d 0a |
| 1.5 | 1.5.2 | 99 4e 0d 0a |
| 1.6 | 1.6 | fc c4 0d 0a |
| 2.0 | 2.0.1 | 87 c6 0d 0a |
| 2.1 | 2.1.3 | 2a eb 0d 0a |
| 2.2 | 2.2.3 | 2d ed 0d 0a |
| 2.3 | 2.3.7 | 3b f2 0d 0a |
| 2.4 | 2.4.6 | 6d f2 0d 0a |
| 2.5 | 2.5.6 | b3 f2 0d 0a |
| 2.6 | 2.6.9 | d1 f2 0d 0a |
| 2.7 | 2.7.18 | 03 f3 0d 0a |
| 3.0 | 3.0.1 | 3b 0c 0d 0a |
| 3.1 | 3.1.5 | 4f 0c 0d 0a |
| 3.2 | 3.2.6 | 6c 0c 0d 0a |
| 3.3 | 3.3.7 | 9e 0c 0d 0a |
| 3.4 | 3.4.10 | ee 0c 0d 0a |
| 3.5 | 3.5.0, 3.5.10 | 16 0d 0d 0a, 17 0d 0d 0a |
| 3.6 | 3.6.15 | 33 0d 0d 0a |
| 3.7 | 3.7.17 | 42 0d 0d 0a |
| 3.8 | 3.8.20 | 55 0d 0d 0a |
| 3.9 | 3.9.6 | 61 0d 0d 0a |
| 3.10 | 3.10.16 | 6f 0d 0d 0a |
| 3.11 | 3.11.11 | a7 0d 0d 0a |
| 3.12 | 3.12.8 | cb 0d 0d 0a |
| 3.13 | 3.13.3 | f3 0d 0d 0a |
| 3.14 | 3.14.5 | 2b 0e 0d 0a |
| 3.15 | 3.15.0 | 52 0e 0d 0a |

- CPython 1.1 和 1.2 的磁盘签名与指令布局相同：自动检测会同时报告两个候选，显式指定配置则选中所记录的生成方。CPython 0.9.8 省略了代码名称，所以函数名取自已证明的外层赋值。
- 嵌套函数可以单独选择，它们的报告会说明参数默认值来自外层函数绑定，还是只能得到代码对象的参数名。缺失操作数、不支持的指令或未能证明的清理区域，会带上该函数自己的诊断，其他已验证的同级函数仍可访问。
- CPython 3.11 及更高版本保留磁盘缓存范围、位置数据和异常表区域。超出已验证源码规则的函数保留其解码后的指令证据。

## 阅读报告

- `components` 保存逻辑成员名、父级、ID、大小、内容 SHA-256 和后端；压缩成员还记录存储大小和哈希。`stored_offset` 相对于直接容器，已知后备文件中的物理位置时，会给出 `stored_file_offset` 和 `data_file_offset`。onedir 根节点对有序的名称和文件标识求哈希。
- `functions` 给出展开后的组件中代码对象和字节码的偏移；解码完成时，每条指令都有字节 PC、组件偏移、编码长度和经过验证的控制流后继。`original_line` 指编译器的行表，`source_line` 指所显示的函数。对 3.11，`opcode_pc` 标出任何操作数前缀之后的操作码，`cache_units` 统计尾部的两字节单元，`exception_regions` 给出受保护的左闭右开字节区间、处理器目标、展开深度和已保存指令标志。
- 操作数指向代码对象表项的指令带有 `argument`：按 Python 写法给出的常量，名字、局部变量、cell 或自由变量，比较运算，或 `BINARY_OP`、`IS_OP`、`CONTAINS_OP` 的运算符。超过 48 字节的表项以其位置表示，例如 `constants[6]`。每个函数列出其操作数索引的表：`constants`（每项最多显示 1,024 字节并标明截断处；超出整个作业 256 KiB 常量文本后为 `null`，并带 `constants_complete: false`）、`names`、`locals`，3.11 之前还有 `cells` 和 `free`。
- `reconstructed_source` 与 `extracted_source` 发布来源不同的源码，`disassembly_only` 发布解码证据。`available` 标识可选择的已打包模块，`metadata_only` 描述清单或原生路径。部分完成、格式错误、不支持、缺失、已取消、I/O 和预算耗尽等结果都有明确的状态。对于保留字节的提取，`source_base64` 优先于可选的显示文本。
- 单个任务最多接受 256 MiB 输入、每个解压后的成员 32 MiB 和累计 128 MiB 的展开量。其他上限包括 4,096 个组件、深度 64、131,072 个 marshal 对象和槽位、1,024 个代码对象、16,384 个指令字、1 MiB 的源码生成工作预算以及 4 MiB 的序列化报告。预算诊断会指出未能完成的工作。

## 复现验证

- `unittests/python/fixtures` 下的自有源码和清单记录了生成方版本、平台、架构、构建标志、摘要、字节和独立的指令观测。常规 CTest 使用保存的产物，不需要任何生成方；行为对比只适用于这些受控程序。
- 使用 CPython 3.10.16 时，`python unittests/python/qualify.py --neverd /path/to/neverd` 会比较两次重新编译所得的观测：一次来自自有的原始程序，一次来自恢复出的文本，优化级别相同。加上 `--check-producer`（需要 PyInstaller 6.16.0 和 Clang）可重新生成清单输入，加上 `--bundles` 可构建完整的 onefile 和 onedir 发行包。使用 CPython 3.11.11 时，`python unittests/python/qualify311.py` 会复现磁盘布局和展开基准。
- 对 `fixtures/releases.json` 中的每个条目，运行 `python3 unittests/python/qualify_releases.py /path/to/python EXACT_VERSION --cli /path/to/neverd`。它会重新生成自有字节码，比较指令偏移和名称，并且只运行恢复出的测试程序。

字节码、位置、异常和打包的布局都与版本相关。参考资料：[CPython 3.10 反汇编](https://docs.python.org/3.10/library/dis.html)、[CPython 3.11 反汇编](https://docs.python.org/3.11/library/dis.html)、[3.11 位置编码](https://github.com/python/cpython/blob/v3.11.11/Objects/locations.md)、[3.11 异常表](https://github.com/python/cpython/blob/v3.11.11/Objects/exception_handling_notes.txt)、[PEP 552](https://peps.python.org/pep-0552/)、[PEP 626](https://peps.python.org/pep-0626/) 和 [PyInstaller 归档格式](https://pyinstaller.org/en/stable/advanced-topics.html#inspecting-archives)。

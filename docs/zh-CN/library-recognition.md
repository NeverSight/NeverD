**语言**：[English](../library-recognition.md) | [简体中文](library-recognition.md) | [繁體中文](../zh-TW/library-recognition.md) | [日本語](../ja/library-recognition.md) | [한국어](../ko/library-recognition.md) | [Français](../fr/library-recognition.md) | [Deutsch](../de/library-recognition.md) | [Español](../es/library-recognition.md) | [Italiano](../it/library-recognition.md) | [Русский](../ru/library-recognition.md) | [العربية](../ar/library-recognition.md)

[← 文档索引](README.md)

# 库识别与源码视图

> 本页是[英文指南](../library-recognition.md)的精简版；各测试样本的细节和折叠的边界情况留在英文指南中。

库特征包会为已有的函数和指令附加证据，在 HighC 和 LLVMC 中给出可读的标识和可还原的源码折叠。识别不会替换函数体，不会为内联操作引入被调用函数，不会改变调用参数，也不会授权改写二进制文件。

## 支持的配置

固定版本的 `signatures/features` 目录树含有 59 条规则；其覆盖表（`signatures/features/COVERAGE.md`）、清单和归档的编译器输出记录了来源、哈希、工具集和配置。

| 配置 | 操作（规则数） |
| --- | --- |
| libc++ `cc7be199`、Clang 22.1.6、arm64 Mach-O、C++17、O2 | `basic_string<char/wchar_t>` 和 `vector<uint32_t/uint64_t>` 的 size、empty、data、capacity（16 条） |
| MSVC STL 14.44.35207、x64 PE/COFF、`/MT`、C++17、O2 | 相同的字符串和 vector 访问器（16 条） |
| MSVC 配置上的 ATL/MFC 字符串，`StrTraitATL<ChTraitsCRT>` | 构造、复制、赋值、GetBuffer、ReleaseBuffer（10 条整函数字节规则）；length、empty、data（6 条表达式规则） |
| MSVC 配置上的 ATL COM，`CComPtr<IUnknown>` | 构造、复制、赋值、释放、析构（6 条） |
| musl 1.2.5、Clang 22.1.6、x64 ELF | memcpy、memmove、memset、memcmp、strlen（5 条整函数字节规则） |

每条规则都需要独立证据：成员符号或经过认证的接收者类型，加上布局和数据流（STL、ATL/MFC 字符串）；接收者身份，加上虚表槽位、守卫条件、存储指令以及 AddRef/Release 的顺序（COM）；或经过完整校验的字节模式（libc）。CString 和 libc 规则只声明整函数覆盖。

仅凭 C++ 构造函数、析构函数和赋值运算符的名称，并不能确定属于哪个库；源码修订号标明的是规则的来源，而不是构建目标时所用的版本。其他布局、分配器或特征类、`vector<bool>`、调试或加固配置、其他架构、LTO，以及缺少独立接收者身份的、已剥离符号的相似结构，都保持未分类。

## 加载与查看

使用单个特征文件，或从签名目录树中自动选择：

```sh
neverd funcs input.exe --auto --sig-base signatures --json
neverd decompile input.exe --func 0x140001000 \
  --sig-file signatures/features/rules/msvc-14.44.35207-x64-release-stl.json
neverd decompile input.exe --func 0x140001000 --llvm \
  --auto --sig-base signatures --json -o source-view.json
```

`decompile --json` 返回 `schema_version:1` 和一个 C 源码页数组。它要求给出 `--func` 并使用默认的 C 语言（可选 `--llvm`），不能与 `--no-opt` 或去虚拟化组合使用。上限：每页 2 MiB、每个函数 32 MiB、CLI 的 JSON 结果 64 MiB，超出即报错。

在工作台中打开二进制文件，选择 **文件 → 加载文件 → FLIRT 签名文件...**，然后选取 `.json` 特征包或 `.pat` 文件。在 C 和 LLVMC 窗格中，**折叠库代码** 开关会把每个已识别的库操作显示为单行摘要；点击摘要或按小键盘的 + 即可还原其源码。复制和导出始终保留完整源码。加载另一个包会使分析和折叠状态失效，被拒绝的包则保留此前有效的快照。

## 标识与映射约定

会话把原始名称、链接名、显示名和输出的 C 标识符分开保存。优先级依次为用户命名，然后是调试信息、符号、导入/导出和链接器 MAP 数据；仅当不存在权威名称时，唯一的整函数匹配才会成为显示名。识别不会生成 STL 类型库，因此带 PDB 信息的视图即使引用了 `vector` 或 `basic_string` 这类外部记录类型，自身仍然无法单独编译。

`neverd_resolve_addr` 提供可选的 `display_name`、`linkage_name`、名称与显示的来源、`recognition_state` 和 `library_annotations`；函数列表、交叉引用、调用图和源码页共用这一标识。分析之前的查询返回 `pending`，而不是“无匹配”。

`neverd_ir_view_json` 为 C 页面增加 `function_identity` 和 `library_regions`。每个区域带有范围（`whole-function`、`inline-expression`、`inline-region` 或 `call-site`）、原始出现位置、规则/配置/证据的哈希以及 UTF-8 字节区间；调用点区域还带有原始的 `callee` 地址和 `callee_identity`。C ABI 结构没有增长，现有客户端可以忽略这些可选字段。参见[工作进程协议](../../tools/neverd-worker/PROTOCOL.md#ir-and-c-source-mapping)。

识别与可折叠是两个独立的结果。折叠要求每个保留的出现位置都完整映射到实际输出的源码，并且带标记的输出必须与普通 C 逐字节一致，才会发布任何区间；已删除或有歧义的观测保持未知，重叠的区域保持展开，除非已证明的外层操作拥有嵌套折叠。异常处理不在声明范围内：未知的清理目标、不完整的元数据和不受支持的异常路径都不能证明 COM 策略。

## 验证

按[测试指南](testing.md)的说明构建并运行 `NeverDLibraryRecognitionTests` 和 `NeverDSessionCAPITests`。它们使用特征仓库的原始编译器输出，覆盖全部五种配置、近似但不匹配的情形、冲突、命名优先级和可还原的源码映射。[使用方回执](https://github.com/NeverSight/signatures/blob/c64a088bb107abbb3bdcc04fc1b69230badce7a3/features/consumer-tests.md)记录了所测引擎的修订号、确切数量、基线失败和跳过的覆盖；配置矩阵通过，并不意味着整个仓库的测试汇总全部通过，也不意味着支持未经测试的运行时配置。

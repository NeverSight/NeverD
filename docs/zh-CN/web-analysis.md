**语言**：[English](../web-analysis.md) | [简体中文](web-analysis.md) | [繁體中文](../zh-TW/web-analysis.md) | [日本語](../ja/web-analysis.md) | [한국어](../ko/web-analysis.md) | [Français](../fr/web-analysis.md) | [Deutsch](../de/web-analysis.md) | [Español](../es/web-analysis.md) | [Italiano](../it/web-analysis.md) | [Русский](../ru/web-analysis.md) | [العربية](../ar/web-analysis.md)

[← 文档索引](README.md)

# 离线 Web 分析

> 本页是[英文指南](../web-analysis.md)的精简版；完整的命令列表、调用顺序、各配置的规则和上限表留在英文指南中。

`neverd web` 命令和独立的 C API 检查已准入的文件，但从不执行它们。它们提供不可变的制品清点、JavaScript 语法和词法绑定查询、有界的原始值、保守的副作用元数据、重写回执、模块证据、bundle 分区、经审阅的源码视图以及源码映射解码。[Bun](web-bun-profile.md)、[ASAR](web-asar-profile.md) 和 [HTML](web-html-profile.md) 配置把源码、资源、映射和缓存送入同一个分析 API。更广泛的 JavaScript、软件包、桌面和协议方面的工作仍在推进；参见[实现台账](../web-analysis-implementation.md)和[支持矩阵](../web-support-matrix.md)。

```console
neverd web inspect ./input-directory
neverd web source ./bundle.js script
neverd web source ./entry.mjs module
neverd web source ./entry.cjs commonjs
neverd web bindings ./bundle.js script
neverd web semantics ./bundle.js script
neverd web rewrite ./bundle.js script string_recovery
neverd web rewrite ./bundle.js script constant_folding
neverd web rewrite ./bundle.js script scope_renaming
neverd web rewrite ./bundle.js script boolean_branches
neverd web modules ./entry.mjs module
neverd web bundles ./webpack-bundle.js script
neverd web view ./bundle.js script
neverd web navigate ./bundle.js script
neverd web anchor ./bundle.js script 0 16
neverd web map ./bundle.js.map
```

英文指南列出了所有命令形式，包括软件包、归档、桌面、Bun、ASAR、HTML 和原生相关的命令。成功的命令输出以换行分隔的 JSON；遇到语法被拒绝的源码时，命令输出诊断摘要并返回非零退出状态。常规输出包含标识、哈希、大小、语法种类和位置；在 `metadata-only-v1` 下，路径、标识符、字面量、映射 URL 和内嵌的源码文本都会被省略。显式的 `view` 命令输出的是结构化的显示投影，用标签代替名称、值和注释，绝不会输出可执行的转换后 JavaScript。独立的 `bun-export` 命令会把原始源码和名称显式披露到一个新的本地目录（参见[本地 Bun 导出](web-bun-profile.md)）。

`rewrite` 和 `bun-rewrite` 分析一个显式指定的原始值重写或词法重命名步骤，只打印元数据。`rewrite-export` 和 `bun-rewrite-export` 需要这份确切的预览回执和一个新的本地目录，且不会通过工作进程或 MCP 暴露任何原始候选。局部替换检查并不能证明整个程序或源码反射层面的等价。参见[原始值重写配置](web-source-rewrite-profile.md)、[词法重命名配置](../web-scope-rename-profile.md)和[布尔分支配置](../web-boolean-branches-profile.md)。

所有分析和适配器代码都是 C++，JavaScript 解析内嵌了固定版本的 Hermes 解析器/AST 子集。没有 JavaScript 虚拟机，不对目标求值，不安装软件包，不加载插件，没有子进程分析器，也没有自动的网络或文件解析。输入字节只是数据，包括 `eval`、`require`、导入、源码映射引用和可执行的配置文件。

其他配置各有自己的上限，涵盖[流](../web-stream-profile.md)、[接口](../web-interface-profile.md)、[软件包](../web-package-profile.md)、[公告](../web-package-advisory-profile.md)、[评估与审阅](../web-package-assessment-profile.md)、[证明元数据](../web-package-attestation-profile.md)、[归档与完整性](../web-package-archive-profile.md)、[ZIP32](../web-zip-profile.md)、[桌面清单](../web-desktop-manifest-profile.md)、[安装追踪](../web-package-install-profile.md)、[行为对比](../web-package-behavior-diff-profile.md)、[客户端语法特征](../web-client-feature-profile.md)、[配置文件](../web-configuration-file-profile.md)以及 [Web MCP 适配器](../web-mcp-profile.md)。它们都不会安装软件包，也不会启动应用、扩展、运行时或原生辅助程序，更不会给出良性、发布者或安全方面的结论。

## SDK 生命周期

请显式包含 [`NeverDCAPIWeb.h`](../../include/neverd/sdk/NeverDCAPIWeb.h)。不透明的 `neverd_web_session_t` 独立于原生二进制会话，返回的字符串用 `neverd_free_string()` 释放。不声称提供此领域的 Python 绑定。C++ 工作进程以 `web_` 前缀公开相同的操作，并把 Web 与原生项目状态分开保存（参见[工作进程协议](../../tools/neverd-worker/PROTOCOL.md#offline-web-operations)）。

1. 创建会话并检查 `neverd_web_capabilities_json()`。
2. 预览显式选定的文件或目录；非空选项需要 `schema_version: 1`。
3. 提交预览令牌；读取器会在发布前重新捕获输入并比较快照标识。
4. 按确切的十进制字符串修订号查询制品分页，并把制品 ID 与显式的源码类型提交给 `source_analyze`，或把映射制品 ID 提交给 `source_map_analyze`。
5. 对已分析的源码运行 `source_bindings_analyze`、`source_semantics_analyze`、`source_modules_analyze` 或 `source_bundles_analyze`，并以每页 1–512 条分页读取它们的记录。
6. 查看源码时，先预览策略，检查其范围元数据，提交其令牌，再读取有界的文本块。
7. 释放每个拥有的响应，并在所有进行中的调用结束后销毁会话。

会话调用是同步且串行的，没有主动取消操作。解析器的分配钩子限制其 arena 并检查协作式截止时间，但没有整个进程的 RSS 上限。所有缓存都限定在已发布的修订版内，并在导入成功时清空。

## 经审阅的源码视图

`javascript-source-view-v1` 默认只保留固定的语法和 ASCII 空白，把标识符、字面量、注释和 hashbang 都替换掉。`binding_N` 标签是显示用的别名，不是保持语义的重命名，结构、数量、位置和哈希依然可见，因此这并不保证匿名。操作 `source_view_preview`、`source_view_records`、`source_view_commit` 和 `source_view_chunk` 同样是工作进程操作：预览只返回元数据和一个令牌，每次提交尝试都会消耗待定候选，只有正确的令牌才会发布它。

要在本地披露原始区域，请传入带有 `locally_reviewed: true` 和 `reviewed_ranges` 的 schema-1 策略（最多 64 个互不重叠的范围，且须覆盖完整的词法或布局区域）。预览本身不披露任何内容，之后还必须提交。SDK 把本地审阅视为**调用方断言**，既不证明有人批准过，也不证明获得了把该文本发送给模型或网络服务的授权。返回的文本标记为 `untrusted_target_source`，必须保持为惰性数据，CLI 只使用默认的结构化策略。

## 源码导航与存储锚点

`source_navigation_analyze` 构建有界的 `javascript-source-navigation-v1` 索引，`source_navigation_records` 分页返回 `functions`、`calls`、`references`、`features`、`desktop_bridges`、`config_merges` 和 `config_files`。每一行都保留其 AST 标识和原始 UTF-8 字节范围。包含关系描述的是源码语法，而不是运行时激活，记录中明确写有 `runtime_target: not_proven` 和 `runtime_call_graph: not_analyzed`。

`source_anchor` 只返回元数据：从零开始的行号/UTF-16 列号、原始存储位置，以及到已提交视图的可选投影。端点必须落在 UTF-8 标量和 CRLF 边界上，也不会据此推断任何源码映射关联或生产者的真实性。

| 存储映射 | 含义 |
|---|---|
| `byte_identity` | 原始已准入源码、可用的 ASAR 成员，或经 UTF-8 校验的 Bun 客户端成员中的精确字节 |
| `unicode_boundary_conversion` | 使用与 Bun 源码提取相同的 Latin-1/UTF-16LE 解码器得到的精确原始范围 |
| `containing_compressed_frame` | 完整的 Bun 源码映射 Zstd 帧；不存在逐字符的压缩偏移 |
| `encoded_member_not_located` | 已解码的 JSON `sourcesContent` 成员；原始编码偏移为 null |

命令 `bun-navigate`、`bun-view` 和 `bun-anchor` 按显式的从零开始的模块索引和源码类型，在同一个进程内流水线中工作，不需要临时文件或外部提取器。

## Electron 证据

Electron 清单与源码查询（`electron-manifest`、`electron-source`、`asar-electron`、`bun-electron`）是相互独立的、仅含元数据的使用方。源码中的名称并不能认证 API，运行时路由、进程角色和整个应用的覆盖范围仍未得到证明。命令、上限和拒绝情形参见 [Electron 配置](web-electron-profile.md)。

## 显式原生移交

`native_open` 选取一个原始文件出现项、一个已提取的 Bun 资源区域或一个可用的 ASAR 成员。Bun 运行时必须以其完整的原始容器选取，因为原生前缀、JSC 缓存、编码后的源码和映射区域都不是独立的原生映像。所选字节会从不可变的 spool 复制到有界的原生输入缓冲区（上限 256 MiB），并对照已捕获的出现项检查完整的 SHA-256；不会重新打开任何宿主路径。通用 Mach-O 会被拒绝，直到可以显式选取其中的某个切片。

C ABI 返回一个新拥有的 `neverd_session_t`，用 `neverd_session_destroy` 销毁。`native_metadata` 报告来源和计数，不含名称或原始字符串，`native_analyze` 显式运行现有的静态原生流水线，其 `pipeline_status` 与整个应用的覆盖范围彼此独立。由快照支撑的原生会话没有文件路径，因此依赖路径的注解持久化和二进制补丁都会明确失败。`native`、`bun-native` 和 `asar-native` 命令只加载并报告，其 `-analyze` 变体才请求静态分析。原生 SDK 查询可能暴露原始符号和字符串，因此调用方必须应用自己的披露策略。

## 原始字节存储

POSIX 导入会以流的方式写入每个快照一个私有临时 spool，以 `0600` 模式独占创建，并在复制目标字节之前取消链接。不会暴露任何临时路径或描述符，原始字节切片会让其存储保持存活，因此之后的编辑、替换或删除都无法改变证据。默认和最大上限为每个快照 512 MiB、每个原始成员 256 MiB，每个会话最多持有 1 GiB 的原始字节。快照是临时的，不是导出，也不是持久的证据归档。Windows 为本地固定 NTFS 实现了 `windows-ntfs-handle-v1` 读取器，由 [Windows 产品线](../web-windows-product.md)跟踪。

## 词法绑定与副作用

绑定配置通过脚本、模块、CommonJS、函数、块、循环、catch、switch 和类作用域解析声明标识。`lexical_binding` 把标识符出现项关联到某个声明族，不证明任何运行时的值、初始化或可达性，而 `external` 仅表示该名称不在所提供的源码中。`with` 查找和可能的直接 eval 声明会得到动态分类。未知的节点语义或预算失败不会发布部分图，绑定状态 `ok` 也不构成改写源码的授权。

`javascript-primitive-values-v1` 对字面量和原始值操作求值，范围由白名单限定；标识符、属性、调用和对象都不求值，所得的值保持私有。`would_throw` 描述的是该节点的求值，并不证明执行会到达那里。`javascript-conservative-effects-v1` 把即时求值的可能副作用与延迟执行的函数体分开报告，它不是调用图，并且始终声明 `authorizes_source_rewrites: false`。对于这些分析，CLI 在结果完成或部分完成时返回 0，在分析不可用、不受支持或预算耗尽时返回 1。

## 模块、bundle 与源码映射

`javascript-module-evidence-v1` 记录静态 ESM 导入、导出、再导出、动态 import 表达式，以及语法层面的 `require(...)` / `require.resolve(...)` 候选及其原始字节范围，任何请求都不能证明执行或可达性。`admitted-relative-file-v1` 只把字面量静态 ESM 的 `./` 或 `../` 说明符与目录快照中已捕获的、区分大小写的确切名称比较。匹配结果是 `exact_admitted_file_candidate`，并带有 `runtime_target_verified: false`，它不证明加载器配置或成功链接。对于 HTML 内联源码，`html-inline-module-file-candidates-v2` 应用文档和 base 上下文（参见 [HTML 约定](web-html-profile.md)）。

`webpack5-basic-loader-v1` 识别带有表、缓存和加载器前缀的匿名同步顶层 IIFE，并按语法树匹配。拦截、`.call` 分派、拆分的 chunk 和一般的压缩器改写不在此配置范围内。工厂记录是未改动的已解析单元的分区，带有原始字节范围和 SHA-256 摘要，不会虚构文件名或可执行模块。任何 bundle 结果都不能授权改写源码，也不能认证生产者。

源码映射解码器遵循 [ECMA-426](https://tc39.es/ecma426/) 的已准入子集：版本 3 的基本映射和有界的内联索引分段。外部分段 URL 会被拒绝，`sourceRoot`、`file`、`sources` 和名称都不会授权任何 I/O。解码映射只证明其已准入的格式：`source_map_lookup` 接受显式的生成源 ID 和字节位置，其关联仍是带有 `provenance_verified: false` 的 `caller_assertion`。

## 构建与验证

`NEVERD_ENABLE_WEB_ANALYSIS` 控制后端，其子选项 `NEVERD_ENABLE_WEB_JAVASCRIPT` 控制内嵌解析器；禁用时，C API 保留不可用的桩。`NEVERD_ENABLE_WEB_ASAR` 另外需要准备好的 ICU4C 77.1 安装和 Unicode 16.0 数据，并且没有外部工具回退。

```console
cmake --build build-release --target NeverDWebArtifactTests NeverDWebSourceTests NeverDWebSourceMapTests NeverDWebSDKTests --parallel 4
ctest --test-dir build-release/unittests/web --output-on-failure
```

SDK 测试用不可用的 `PATH` 启动 C++ CLI，运行绝不能被执行的目标代码，并检查敏感的金丝雀值没有进入常规输出。它们并不验证每一种宿主、容器、语法特性或资源上限；上限参见[支持矩阵](../web-support-matrix.md)。

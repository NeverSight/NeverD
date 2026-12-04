**语言**：[English](../web-bun-profile.md) | [简体中文](web-bun-profile.md) | [繁體中文](../zh-TW/web-bun-profile.md) | [日本語](../ja/web-bun-profile.md) | [한국어](../ko/web-bun-profile.md) | [Français](../fr/web-bun-profile.md) | [Deutsch](../de/web-bun-profile.md) | [Español](../es/web-bun-profile.md) | [Italiano](../it/web-bun-profile.md) | [Русский](../ru/web-bun-profile.md) | [العربية](../ar/web-bun-profile.md)

[← 文档索引](README.md)

# Bun 独立程序提取配置

> 本页是[英文指南](../web-bun-profile.md)的精简版；固定的布局源码文件、字段级的准入规则和验证哈希留在英文指南中。

C++ 离线读取器支持这些 Bun 1.4.2 容器约定。运行 `neverd web bun FILE`，或对已准入的原始制品调用 `neverd_web_bun_extract_json`。分页使用 `neverd_web_bun_records_json`，类别为 `modules` 或 `regions`，工作进程提供 `web_bun_extract` 和 `web_bun_records`。`bun-71d0d439-prelinked-linux-x64-elf-v1` 另外准入官方 Claude Code 2.1.296 Linux x64 制品中出现的预链接图和运行时选项扩展；是否选用取决于经过验证的图标志，而不是文件名。

| 目标 | 容器 | 基线布局配置 |
|---|---|---|
| Linux x64 | ELF64 小端 | `bun-1.4.2-linux-x64-elf-v1` |
| Linux ARM64 | ELF64 小端 | `bun-1.4.2-linux-arm64-elf-v1` |
| macOS x64 | 单架构 Mach-O 64 小端 | `bun-1.4.2-macos-x64-macho-v1` |
| macOS ARM64 | 单架构 Mach-O 64 小端 | `bun-1.4.2-macos-arm64-macho-v1` |
| Windows x64 | PE32+ | `bun-1.4.2-windows-x64-pe-v1` |
| Windows ARM64 | PE32+ | `bun-1.4.2-windows-arm64-pe-v1` |

六个目标都支持清点、JS 与资源提取，以及原始映射和缓存的保留。映射解码需要单独的原生 Zstd 能力，字节码解码不受支持。同一个图读取器会在 `bun-71d0d439-prelinked-<target>-v1` 配置下识别预链接和运行时扩展，[八个已捕获的 Claude npm 平台包](../web-claude-code-cross-platform-qualification.md)在这六个目标上验证了它们。通用（Universal）Mach-O、32 位和大端容器、ARM64e、FreeBSD/Android 专用约定以及被剥离的 ELF 节区表均未经验证。

这只是选定的布局配置，不是对生产者或其版本的认证，响应始终报告 `producer_version_verified:false`。NeverD 绝不会启动 Bun、运行该可执行文件、加载 JSC 缓存、解析虚拟路径、检查用户的安装，也不会下载缺失的制品。其布局遵循固定的 Bun 修订版 [`744846f844374847c902b5e7fd59b4342a51ef99`](https://github.com/oven-sh/bun/tree/744846f844374847c902b5e7fd59b4342a51ef99)（即 `bun-v1.4.2` 标签所指的提交），扩展部分则遵循 [`71d0d439973bb327e57ff90032bfb72ba30c34ef`](https://github.com/oven-sh/bun/blob/71d0d439973bb327e57ff90032bfb72ba30c34ef/src/standalone_graph/StandaloneModuleGraph.rs)。这是 NeverD 对这些数据格式的 C++ 实现，没有链接任何 Bun 代码、运行时或 JavaScriptCore，上游许可声明保存在 [LICENSES/bun](../../LICENSES/bun/LICENSE.md) 下。

## 准入与证据

每个容器读取器都会限定头部和表的范围，并在读取图记录之前检查每个范围。ELF64 小端的 x86-64 或 AArch64 映像需要在可写、不可执行的 PT_LOAD 中有唯一的 `.bun` PROGBITS 节区。Mach-O 映像需要在读写、不可执行的段中有一个 `__BUN,__bun` 节区，PE 映像则需要一个只读的已初始化数据 `.bun` 节区，且图完整地由文件支撑。分析器既不加载原生库，也不验证代码签名；存在别名的节区、不受支持的机器类型和含糊的映射都会在发布任何图内容之前失败。

节区以八字节的图长度开头，以 32 字节的偏移记录和固定的 16 字节尾部结尾，每条模块记录为 52 字节。该配置要求写入器设置连续源码、源码哈希、内置表和启动计数这些标志，遇到未知标志即失败。载荷不得与元数据或彼此重叠，哈希只在验证之后开始。标志 11 增加不透明的预链接数据块，标志 12 增加不透明的八字节运行时选项记录，二者都绝不会配置宿主。标志 13 的链接字节码布局是另一种不受支持的约定，会以 `bun_unsupported_graph_flags` 失败。本地证据清单会给出 `startup_count`、`flags`、`side_id`、`prelinked_module_files`、`runtime_options_bytes` 和 `compile_exec_argv_file`。

上限为每个原始文件 256 MiB、4096 个模块和内置项，每个会话四份缓存的提取结果，且不保证可取消，也不保证整个进程的内存。模块分页链接到原始内容、名称、源码映射、缓存、模块信息和缓存来源的范围，区域分页包含容器偏移、大小、SHA-256 和出现项标识。名称、源码、编译参数和缓存字节绝不会出现在常规 JSON 输出中。虚拟的 `/$bunfs/` 和 Windows 的 `B:/~BUN/` 键都只是不透明的证据，绝不是宿主路径：即使存储了 `..` 段，也不会引发任何文件系统查找或导出。

## 本地证据导出

`neverd web bun-export FILE NEW_DIRECTORY` 使用 `neverd_web_bun_export_json(session, revision, extraction_id, output_directory)`，并消费已捕获的原始文件和经过验证的提取结果。这是显式的本地原始数据披露，包括名称和任何内嵌的机密，不授予任何网络上传权限；工作进程没有导出操作。`neverd web archive-bun-export ROOT FORMAT ARTIFACT_INDEX MEMBER_INDEX NEW_DIRECTORY` 从显式准入的 `tar`、`tgz` 或 `zip` 归档中选取一个可用成员，把它保存为 `original.bin`，并在 `original_origin` 中保留其归档和成员标识。

写入器创建私有目录，使用生成的序号文件名并以独占、不跟随链接的方式写入，已存在的目标（包括符号链接）会被拒绝。`original.bin` 保留整个原始文件，`rNNNNN.bin` 保留每个精确区域，`mNNNNN.js` 则是严格解码后的 UTF-8 源码。每个输出都会重新读取并校验 SHA-256，`manifest.json` 在验证之后才发布，因此失败的导出可能留下部分目录或 `manifest.pending`。不受支持的投影会保留原始字节并报告失败码，而不是写入一个空的替代文件。

`mNNNNN.readable.js` 只在解析器认定的词法单元边界处插入空白，并按顺序保留每一个原始字节、注释和许可证。NeverD 在发布前会重新解析它，状态 `verified_same_parser_tree` 并不是运行时等价性的证明。解析失败、预算耗尽或不一致都不会产生可读文件，只在清单中保留诊断码。索引不含 JavaScript，并声明 `default-src 'none'`。导出绝不运行目标代码、安装软件包或调用格式化工具，也不会还原已删除的名称、注释、类型、原始 TypeScript 模块或原生/JSC 机器码。真实制品的运行及其实测的恢复边界见 [Claude Code 验证](../web-claude-code-qualification.md)。

## 源码与原生使用方

JavaScript 模块还有独立的 `source_artifact_id`。源码 API 把 Latin-1 或 UTF-16LE 解码为严格的 UTF-8，或校验存储的 UTF-8 客户端代码；孤立的 UTF-16 代理项会使投影被拒绝，原始字节保持不变。源码哈希覆盖解码后的字节，链接的原始区域保留原始哈希和容器偏移，`source_anchor` 则把 UTF-8 选区转换回精确的原始范围。命令 `bun-navigate`、`bun-view` 和 `bun-anchor` 按显式的模块索引和源码类型工作，不需要外部提取器或临时文件。

模块信息、JSC 缓存和共享表仍是不透明的带哈希范围，不声称支持任何 JSC 缓存 ABI 或 V8 字节码解释。原始容器和原生资源成员可以通过[原生移交](web-analysis.md)进入独立的原生会话，但编码后的源码、映射和缓存不能作为独立的原生映像被选中。SEA/pkg/nexe 适配器有各自的[版本化约定](../web-native-javascript-matrix.md)。

## 序列化的源码映射

`bun-1.4.2-serialized-source-map-v1` 在显式请求时解码已提取模块的私有映射：把它的 `source_map_region_id` 传给 `source_map_analyze`，或运行 `neverd web bun-map FILE MODULE_INDEX`（从零开始）。提取本身不需要映射解码，因此格式错误的映射仍可作为原始证据保留，而解码请求会失败。NeverD 会拒绝别名、空隙、重叠、无效的 UTF-8 和尾随字节，校验每个窗口、通道和排序字段，且从不把输入字节强制转换为原生结构体。

Zstd 解压在同一进程内使用 LLVM Support 的原生库；如果 LLVM 不含 Zstd，则可选用确切的 Zstandard 1.5.7 静态 SDK（`zstd::libzstd_static`），其 [BSD 声明](../../LICENSES/zstd/README.md)随二进制文件一同分发。不会下载任何内容，也不会运行任何命令行工具。每个帧都会按累计输出预算做预检，失败会给出固定的诊断，而不是用空源码替代，能力会报告为 `available_on_request` 或 `zstd_unavailable`。缺少解码器时返回 `bun_source_map_zstd_unavailable`。要测试这种缺失，请配置 `-DCMAKE_DISABLE_FIND_PACKAGE_zstd=ON`；要选用已安装的 SDK，请把 `zstd_DIR` 设为它的 CMake 包目录。上限为存储的映射 8 MiB、10000 个源、100000 个锚点，以及每个解码后的源 4 MiB、合计 8 MiB。

生产者会丢弃符号名和只有一个字段的未映射段，也不序列化 `sourceRoot`、`file` 或忽略列表，响应会报告这些缺失。`mapping_coverage` 为 `retained_mapped_anchors_only`，`name_present` 和 `ignored_claim` 为 null，并不表示这些属性不存在；查找会报告 `mapping_scope: anchor_only_intervening_boundaries_unknown`，因为前一个锚点并不能确定其间文本的状态。与模块已解码源码的关联是带有 `provenance_verified:false` 的 `container_assertion`，而把另一份源码传给查找则是 `caller_assertion`。

## 验证

自撰语料的记录和重新生成所需的输入位于 [`unittests/web/fixtures/bun`](../../unittests/web/fixtures/bun/README.md)。五个用固定的官方编译器构建的真实 Linux x64 基线可执行文件在不执行的情况下被读取，[跨容器语料](../../unittests/web/fixtures/bun/cross/README.md)又增加了 20 个完整的编译器映像。默认的 C++ 测试使用明确标为合成的容器包装以及恶意变异。完整容器测试需要另行提供的语料：普通本地运行会跳过缺失的输入，而[必需的生产者验证](../web-producer-corpus-qualification.md)会把缺失的输入变成失败。

```console
cmake --build build-release --target NeverDWebArtifactTests NeverDWebSourceMapTests NeverDWebSDKTests
NEVERD_BUN_142_CORPUS=/path/to/pinned-corpus NEVERD_BUN_142_CROSS_CORPUS=/path/to/cross-images build-release/bin/NeverDWebArtifactTests --gtest_filter='WebBun.*'
build-release/bin/NeverDWebSDKTests --gtest_filter='WebSDK.Bun*'
build-release/bin/NeverDWebSourceMapTests --gtest_filter='WebBunSourceMap.*'
ctest --test-dir build-release/tools/neverd-worker -R NeverDWorkerWeb --output-on-failure
```

语料编译器和记录器从来不是分析、构建或测试的前提，CLI 和工作进程测试使用不可用的外部工具 PATH。完整语料在 macOS arm64 Release 读取器上通过验证，[Windows Server 2025 x64 产品](../web-windows-product.md)则另行验证了原生所有权和选定的 Bun 使用方。在 2026-10-12 的原生静态 SDK 验证中，可选的 Zstandard 1.5.7 SDK 解码了十二个完整的 Bun 1.4.2 映像，`neverd web bun-map <image> 0` 在 `PATH=/neverd-no-external-tools` 下对全部映像都成功。报告哈希留在英文指南中。

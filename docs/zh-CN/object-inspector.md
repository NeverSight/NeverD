**语言**: [English](../object-inspector.md) | [简体中文](object-inspector.md) | [繁體中文](../zh-TW/object-inspector.md) | [日本語](../ja/object-inspector.md) | [한국어](../ko/object-inspector.md) | [Français](../fr/object-inspector.md) | [Deutsch](../de/object-inspector.md) | [Español](../es/object-inspector.md) | [Italiano](../it/object-inspector.md) | [Русский](../ru/object-inspector.md) | [العربية](../ar/object-inspector.md)

[← 文档索引](README.md)

# 对象检查器

> 本指南涵盖日常检查和受控编辑。逐配置能力矩阵、参照规范及完整实测数据见[英文指南](../object-inspector.md)。

对象检查器在程序分析开始前读取本地制品的磁盘结构。CLI、版本 1 C API 和 Qt 工作台使用同一套查询、字段 ID、坐标、诊断和校验规则。 (`neverd_object_inspector_json_v1`)

## Unreal Engine 版本证据

在 **对象检查器 → 头** 中打开资源或 `Build.version`。对 Windows 模块选择 **版本信息**。CLI 和对象检查器 C API 提供同样的行。

```sh
neverd objdump example.uasset --headers --json
neverd objdump Build.version --headers
neverd objdump Example.dll --table=version --json
```

- `summary.unreal_file` 标识[指纹数据库](../../signatures/engines/unreal/fingerprints.json)中的精确 SHA-256 文件匹配。UE1 和 UE2 对照标为 `out_of_scope`。匹配一个文件从不标识其目录中的其他文件。
- `summary.unreal_serialization` 列出小端包版本前缀的候选系列。多个版本共用或源表有争议的值仍保持歧义。仅凭标签不能确立 UDK 身份。该读取器不验证资源的其余部分。
- `summary.unreal_build` 记录清单声明，包括以对象键开头的紧凑 JSON。零变更列表显示为 null。PE 版本页上的 `summary.unreal_module` 把固定文件版本与单个版本资源中的发行分支比较。不一致即为冲突。仅有数字产品字符串不能标识 Unreal。

- 当修饰名以 Unreal 符号表中编目的 MSVC 类/名前缀开头时，PE 导入行可带 `evidence.unreal_symbol`，导出可带 `evidence.unreal_symbols`。`import_prefix` 匹配只证明该模块通过导入表引用该符号。`export_prefix` 匹配只证明该模块发布该名称。二者都不定位已剥离二进制中的实现，不选择 ABI，也不生成机器码模式。

配置 CMake 前先初始化固定的 `signatures` 子模块，以便把表嵌入检查器。缺失子模块初始化后需重新配置。没有这些表时，包和清单报告显示 `unreal_database: false`，并保留已存储字段而不推断系列。这些只读结果从不选择 ABI，也不应用函数名。

## 检查制品

```sh
neverd objdump program.exe --headers --sections --table=directories
neverd objdump universal --slice=1 --table=load_commands --json
neverd objdump library.a --member=0 --headers --json
neverd objdump program.elf --symbols --filter=entry --limit=50 --offset=0 --json
neverd objdump image.bin --raw-arch=x86_64 --raw-map=0x10000:0:0x1000 --segments
neverd objdump contract.json --input-kind=evm --profile=compiler-json --table=regions
neverd objdump weights.gguf --table=tensors --limit=20 --json
neverd objdump --capabilities
```

摘要列出当前输入可用的表。用 `--section` 或 `--segment` 缩小结构范围，用 `--range=KIND:START:SIZE` 匹配存储区间或目标区间，用 `--bytes=START:SIZE` 读取有界的物理字节。JSON 用十六进制字符串表示坐标，以保留完整精度。

选择 **视图 → 审查工具 → 对象检查器**。恢复工作台布局时，检查器会显示当前打开的主程序或脚本。切换文件时内容会刷新，关闭项目后会清空。项目打开期间，不能让检查器单独查看其他文件或文件夹。重新打开隐藏的标签页时，原来的表和筛选条件都还在。恢复布局不会自动打开最近使用的文件。

未打开项目时，可将独立对象文件或文件夹直接拖到标签页，也可在 **命令面板** 中选择 **检查对象文件…** 或 **检查制品文件夹…**。标签页内没有选择文件或文件夹的按钮。

先筛选结构表，再输入字段筛选条件并按回车，或点击列标题排序。按名称排序时若忽略大小写后名称相同，或按数值排序时数值相等，即使主排序为降序，这些行也按字段 ID 的字典序升序排列。**字段十六进制**显示字段编码，**目标十六进制**显示字段引用的文件数据。**反汇编**要求当前位置在工作台打开的输入中唯一映射到一条指令。

普通文件夹只列出当前这一层。按名称筛选后，双击或按 Enter 打开项目。点 **返回文件夹** 可回到刚才的筛选结果。应用包（`.app`）仍作为一个制品打开。

**查找可编辑字段** 会检查当前页和各个可见表的首页。没找到时仍可翻到后续页查看。

右键点击要修改的行，选择 **编辑值**，即可在原位编辑。也可以双击该行，或选中后按 F2 或 Enter。定长文本须保持可打印 ASCII 字符数不变。使用 **以十六进制编辑** 时，每两个十六进制数字表示一个字节，总字节数不变。按 Enter 确认，按 Esc 取消本次输入。已确认的修改可撤销、重做，也可在右键菜单中选择 **恢复原值**。

在 PE 的**数据目录**中，每个 8 字节目录项由两个 4 字节数值组成：地址（通常为 RVA，证书表为文件偏移）和大小。例如，`00 50 00 00 b0 01 00 00` 表示地址 `0x5000`、大小 `0x1b0`（432 字节）。双击地址或大小只改这一项。要修改整条记录，请在可编辑行上右键选择**编辑全部 8 字节**。另存后，打开副本才能查看新的目标范围。

在字段详情中，`−` 标出原始字节，`+` 标出修改后的字节。可单独选中任一行的字节，不必连同符号一起复制。选择 **另存为…**，将校验通过的副本写入新文件，不覆盖原文件。即使标签页已隐藏，退出工作台时也会提示处理未保存的修改。

在结构树上方筛选表时，可以输入界面上的名称、英文原名或表 ID。例如在 Mach-O 文件里，输入“动态库”、`Dynamic Libraries` 或 `dylibs` 都能找到同一张表。

提交字段筛选条件后，检查器会清空原来的结果和字段详情。连续提交多次时，只显示最后一次筛选的结果。详情区显示首个匹配字段的内容，没有匹配项时保持空白。

| 位置 | 含义 |
| --- | --- |
| 文件 | 输入或明确指定的独立存储成员中的物理字节 |
| 切片、成员 | 相对于容器内所选项目的偏移 |
| 解码 | 解码后成员或源表示中的偏移 |
| RVA、VA、VM | PE 相对地址、虚拟地址或特定配置的虚拟地址 |
| PC | 所选字节码区域内的指令坐标 |

ELF 的零填充区间只有虚拟位置。PE 证书目录项的编码和证书本身各有一个文件区间。压缩成员的物理存储区间和解码后字段的偏移属于不同坐标。两个 Mach-O 切片内相同的偏移可能对应不同的文件位置。

## 命令行中的编辑计划与导出

```sh
neverd objedit sample.o --new-plan > changes.json
neverd objedit sample.o --plan changes.json
neverd objedit sample.o --plan changes.json --apply -o sample.edited.o
neverd objdump library.a --member=0 --extract -o member.o --json
```

版本 1 计划绑定原文件的 SHA-256、解析配置和适用的切片、EVM 合约及硬分叉。等宽字段操作包含稳定的 `field`、`old_bytes` 和 `new_bytes`，后两项用十六进制表示。`mapped_bytes` 操作还需提供 `va`，并通过原有字节覆盖层的映射与重定位检查。

工作台在编辑字段时自动生成所需的计划数据，无需单独暂存。CLI 和工作进程仍使用编辑计划协议，工作台不提供计划导入、导出或预览命令。导出器回读临时输出；原文件保持原状。查看 `changes` 获取精确的变化区间，包括需要重算的非零 PE 校验和。空的字节保留计划会完整复制填充和尾随数据。

对于符合编辑条件的未签名 PE，可选头中的 `MajorImageVersion` 和 `MinorImageVersion` 接受 0 到 65535 之间的整数。符合条件的版本资源还可修改固定版本字段 `FileVersion` 和 `ProductVersion`，格式为 `a.b.c.d`，每段的取值范围相同。同名文本字段不会改变。

带有 `copy_edit` 的字段可以等宽修改。整数支持十进制或 0x 开头的十六进制，按文件字节序保存。修改的是记录本身，不是它指向的区域。工作进程按表和字段 ID 重新定位，另存前回读验证。PE 含证书表时，每次另存都需确认副本签名可能失效。原件和证书数据不变。另存后可点 **与原件比较** 查看支持的原生文件对。

原生结构编辑限于已验证的未签名 PE 和 Mach-O 元数据、COFF 可由链接器移除的元数据节及未分配的 ELF 记录。SBF v0 记录导出后会核对旧版 VM、入口、函数和重定位。EVM 编译器 JSON 允许有界的本地注解，创建与运行时字节码及承诺状态保持原样。

独立 GGUF 通过显式 `gguf_reconstruction` 选择 `keep`、`remove` 或 `replace`。布局审计显示修改前后的偏移、填充和未引用区间，导出时校验各张量的元数据与载荷摘要。常规张量清单读取元数据。JavaScript 使用现有离线重写验证，并导出到新目录。

## 能力与边界

`neverd objdump --capabilities` 按输入族、容器、解析配置、架构和文件类型列出检查、提取、预览与写入能力。结构化写入范围以对应配置为准。拆分 GGUF 和 SBF v1–v4 对结构编辑保持只读。

原始输入需要显式映射。归档需选择无歧义的内嵌成员，薄归档显示外部引用。可检查 APK 的 DEX，以及 `.app` 或受支持 IPA 中所选的 Mach-O。封装式 Web 文件需要准确的生产端配置，相关导出使用新目录。特殊展开和调试表、dyld 缓存独立导出、固件外层容器与原生节重布局在能力矩阵中单列。

[发布能力矩阵](../object-inspector.md#release-matrix-v1).

<a id="qualification"></a>

## 验收

Release 验收使用真实 Qt 工作进程，覆盖位置、事务导出及现有加载器回归。macOS ARM64 的 125 项检查全部通过；18 份计划通过 Qt 与 CLI 双向回放和独立回读。Windows、Linux 和 Intel macOS 的原生运行仍待验收。

```sh
python3 scripts/build.py build-release --config Release --parallel 4 \
  --target NeverDObjectInspectorTests neverd-gui-object-inspector-tests \
  neverd-gui-model-scan-tests NeverDBytePatchTests NeverDNativeBufferTests \
  NeverDPEHeaderMappingTests NeverDSBFLoaderTests
ctest --test-dir build-release -C Release --no-tests=error --output-on-failure \
  -L '^(NeverDObjectInspectorTests|ObjectInspector|NeverDBytePatchTests|NeverDNativeBufferTests|NeverDPEHeaderMappingTests|NeverDSBFLoaderTests|Model)$'
```

## Unreal Engine 构建身份识别（Engine Build Identity）

打开 PE、ELF 或 Mach-O 二进制文件（以及 `Build.version` 清单）时，Object Inspector 会在 `summary.engine_build_identity`、CLI 文本摘要和 GUI 概览中输出独立的 Unreal Engine 构建身份，与 MSVC Rich Header 工具链识别、资产序列化版本和模块 `BuildId` 严格分离。

- **四档状态**：`exact`（二进制静态证据命中已核验的 UE4/UE5 或 UDK 官方发行表，或二进制证据与同目录 `Build.version` 清单一致）、`declared_only`（仅清单声明或仅二进制字符串/模式但未命中官方表且无清单交叉印证）、`conflict`（多源证据之间或与官方发行表冲突）、`unknown`（无有效证据；单独的模块 `BuildId` 绝不会当作发行版本）。
- **静态证据级联**：架构无关的 UTF-16LE/ASCII 完整版本串（兼容早期 UE4 `+UE4` 与工作室自定义分支）、分支字符串（UE4、UE5 及未来 UE6+）、UE3/UDK 构建串、PE `VS_VERSION_INFO`（带 Unreal 来源校验的 `VS_FIXEDFILEINFO` + `StringFileInfo`，含 UE3 `1.0.<GEngineVersion>.0`）、`EngineVersionStrings` 三连访问器（x86-64 `lea rax,[rip]; ret` 含 Clang 多字节 NOP、x86-32 `mov eax, imm32; ret`、AArch64 `adrp+add+ret`）、`FEngineVersionBase` 立即数存储（x86-64、x86-32 与 AArch64 `movz/movk + str/strh/str`）以及相邻 `Build.version` 交叉校验。
- **覆盖范围与表维护**：支持 PE（x86-64、x86-32）、ELF（x86-64、AArch64、ARMv7）和 Mach-O（含 Universal/Fat 通用二进制切片），覆盖 UE3/UDK、早期 UE4（4.0+）、UE 4.18–5.9 以及未来的 UE 5.10+/UE6+（尚未入表的新版本会如实报 `declared_only`，不会拒绝或报 `unknown`）。加壳或深度混淆二进制暂不在范围内。官方发行表遵循与 `lib/loader/COFF/RichCompIds.inc` 相同的内置 `.inc` 维护模式，存放于 `lib/object/UnrealReleaseTable.inc`；新增版本只需附带公开来源 URL 注释并追加一行结构体记录即可。

## 测量响应时间

固定语料包含 PE、ELF 和 Mach-O 中各 24,000 个符号。离屏 Qt 通过真实工作进程测量首个可用表页、稳态筛选延迟及峰值 RSS。使用以下命令复现，固定输入的摘要和历史结果见英文基线。 [响应时间基线](../object-inspector.md#responsiveness-baseline).

```sh
python3 tools/neverd-gui/benchmarks/object_inspector_bench.py \
  --neverd build-release/bin/neverd \
  --qt-test build-release/bin/neverd-gui-object-inspector-tests \
  --linker-directory /path/to/lld/bin \
  --corpus build-release/object-inspector-corpus \
  --output build-release/object-inspector-benchmark.json --revision "$(git rev-parse HEAD)"
python3 tools/neverd/tests/object_inspector_reference_test.py \
  --neverd build-release/bin/neverd \
  --qt-test build-release/bin/neverd-gui-object-inspector-tests \
  --llvm-directory /path/to/llvm/bin --corpus build-release/object-inspector-corpus
```

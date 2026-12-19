**语言**: [English](../object-inspector.md) | [简体中文](object-inspector.md) | [繁體中文](../zh-TW/object-inspector.md) | [日本語](../ja/object-inspector.md) | [한국어](../ko/object-inspector.md) | [Français](../fr/object-inspector.md) | [Deutsch](../de/object-inspector.md) | [Español](../es/object-inspector.md) | [Italiano](../it/object-inspector.md) | [Русский](../ru/object-inspector.md) | [العربية](../ar/object-inspector.md)

[← 文档索引](README.md)

# 对象检查器

> 本指南涵盖日常检查和受控编辑。逐配置能力矩阵、参照规范及完整实测数据见[英文指南](../object-inspector.md)。

对象检查器在程序分析开始前读取本地制品的磁盘结构。CLI、版本 1 C API 和 Qt 工作台使用同一套查询、字段 ID、坐标、诊断和编辑计划。 (`neverd_object_inspector_json_v1`)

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

在工作台中选择 **文件 → 检查对象文件…** 或 **视图 → 打开子视图 → 对象检查器**。先筛选结构表，再输入字段筛选条件并按回车，或点击列标题排序。按名称排序时若忽略大小写后名称相同，或按数值排序时数值相等，即使主排序为降序，这些行也按字段 ID 的字典序升序排列。**字段十六进制**显示字段编码，**目标十六进制**显示字段引用的文件数据。**反汇编**要求当前位置在工作台打开的输入中唯一映射到一条指令。

提交字段筛选条件后，检查器会清空原来的结果和字段详情。连续提交多次时，只显示最后一次筛选的结果。详情区显示首个匹配字段的内容，没有匹配项时保持空白。

| 位置 | 含义 |
| --- | --- |
| 文件 | 输入或明确指定的独立存储成员中的物理字节 |
| 切片、成员 | 相对于容器内所选项目的偏移 |
| 解码 | 解码后成员或源表示中的偏移 |
| RVA、VA、VM | PE 相对地址、虚拟地址或特定配置的虚拟地址 |
| PC | 所选字节码区域内的指令坐标 |

ELF 的零填充区间只有虚拟位置。PE 证书目录项的编码和证书本身各有一个文件区间。压缩成员的物理存储区间和解码后字段的偏移属于不同坐标。两个 Mach-O 切片内相同的偏移可能对应不同的文件位置。

## 编辑计划与导出

```sh
neverd objedit sample.o --new-plan > changes.json
neverd objedit sample.o --plan changes.json
neverd objedit sample.o --plan changes.json --apply -o sample.edited.o
neverd objdump library.a --member=0 --extract -o member.o --json
```

版本 1 计划绑定原文件的 SHA-256、解析配置和适用的切片、EVM 合约及硬分叉。等宽字段操作包含稳定的 `field`、`old_bytes` 和 `new_bytes`，后两项用十六进制表示。`mapped_bytes` 操作还需提供 `va`，并通过原有字节覆盖层的映射与重定位检查。

在 Qt 中暂存合格字段，使用撤销或重做更新暂存操作。导入计划后先重新预览，再导出到新路径。导出器回读临时输出；原文件保持原状。查看 `changes` 获取精确的变化区间，包括需要重算的非零 PE 校验和。空的字节保留计划会完整复制填充和尾随数据。

原生结构编辑限于已验证的未签名 PE 和 Mach-O 元数据、COFF 可由链接器移除的元数据节及未分配的 ELF 记录。SBF v0 记录导出后会核对旧版 VM、入口、函数和重定位。EVM 编译器 JSON 允许有界的本地注解，创建与运行时字节码及承诺状态保持原样。

独立 GGUF 通过显式 `gguf_reconstruction` 选择 `keep`、`remove` 或 `replace`。布局审计显示修改前后的偏移、填充和未引用区间，导出时校验各张量的元数据与载荷摘要。常规张量清单读取元数据。JavaScript 使用现有离线重写验证，并导出到新目录。

## 能力与边界

`neverd objdump --capabilities` 按输入族、容器、解析配置、架构和文件类型列出检查、提取、预览与写入能力。结构化写入范围以对应配置为准。已签名的原生制品、拆分 GGUF 和 SBF v1–v4 对结构编辑保持只读。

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

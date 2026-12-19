**语言**：[English](../analysis-sections.md) | [简体中文](analysis-sections.md) | [繁體中文](../zh-TW/analysis-sections.md) | [日本語](../ja/analysis-sections.md) | [한국어](../ko/analysis-sections.md) | [Français](../fr/analysis-sections.md) | [Deutsch](../de/analysis-sections.md) | [Español](../es/analysis-sections.md) | [Italiano](../it/analysis-sections.md) | [Русский](../ru/analysis-sections.md) | [العربية](../ar/analysis-sections.md)

[← 文档索引](README.md)

# 向当前分析映像添加代码或数据

> 本页是[英文指南](../analysis-sections.md)的精简版，保留模型、工作台流程、C ABI 及其示例、限制、工作进程操作、CLI 和验证命令；列表回归的详细记录以及缓存与持久化的细节请见英文指南。

分析节区会把调用方提供的字节映射到已加载的原生映像中。它们复用 `BinaryImage` 的段、节区和符号，再沿用现有的解码器、函数分析和 LowIR → MedIR → HighIR → HighC 流水线，因此原始导入、符号和全局变量仍在同一个映像里。添加这些节区不涉及 LLVM IR 转换，也不需要新的反编译器。

这是一项分析数据库操作：它不会改写 PE/ELF/Mach-O 头、修补原始函数、重定位所提供的机器码，也不会导出可运行的修改后二进制文件。生产方必须按请求的虚拟地址编码字节，包括 PC 相对的引用；`source_address` 只记录声明的来源，并不证明与源函数等价。

## 工作台

打开原生二进制文件，选择 **编辑 → 添加分析段…**。选取一个原始二进制文件，输入未使用的十六进制虚拟地址、节区名称和权限（`r`、`rw`、`rx` 或 `rwx`），还可以声明一个覆盖这些字节的函数。成功后工作台会跳转到该处，常规的函数列表、反汇编、CFG 和 F5 伪代码视图都可正常使用。验证失败时对话框保持打开并显示引擎诊断信息；较旧的引擎会禁用该操作，只读项目则不能添加或移除节区。

**保存** 会把字节和声明写入 `<input>.neverd/analysis-sections.json`，并绑定原始输入的 SHA-256；**文件 → 打包数据库** 会把这个附属文件一并放进 `.nddb`。打开输入文件或项目时会恢复已保存的节区，哈希不符或节区格式错误则会使打开失败，且不会替换当前会话。输入字节保持不变，**重新加载输入文件** 会丢弃未保存的添加。

## 公共 C ABI

声明位于 `include/neverd/sdk/NeverDCAPISession.h`，并由 `NeverDCAPI.h` 包含：

```c
int neverd_analysis_section_add(neverd_session_t session,
                               const char *description_json,
                               const unsigned char *data, size_t data_size);
int neverd_analysis_section_remove(neverd_session_t session, const char *name);
const char *neverd_analysis_sections_json(neverd_session_t session,
                                        int include_data);
int neverd_analysis_sections_import_json(neverd_session_t session,
                                        const char *state_json);
```

添加和移除 **成功时返回 1，失败时返回 0**；失败后请读取 `neverd_last_error()`，并用 `neverd_free_string()` 释放返回的字符串。字节指针只在调用期间借用，对同一会话的调用必须像其他映像编辑一样串行化。一次添加会原子地声明一个节区以及其中任意数量的函数。已加载 x64 会话的示例：

```cpp
const unsigned char Code[] = {
    0xB8, 0x07, 0, 0, 0, 0xC3, // mov eax, 7; ret
    0xB8, 0x1F, 0, 0, 0, 0xC3  // mov eax, 31; ret
};
const char *Description = R"({
  "schema": "neverd.analysis-section.v1",
  "name": ".recovered",
  "address": "0x140100000",
  "permissions": "rx",
  "functions": [
    {"name": "restored_first", "offset": "0x0", "size": 6,
     "source_address": "0x140001000"},
    {"name": "restored_second", "offset": "0x6", "size": 6}
  ]
})";
if (neverd_analysis_section_add(Session, Description, Code, sizeof(Code))) {
  const char *C = neverd_decompile(Session, 0x140100000);
  // Display/use C, then release it. Normal disassembly and CFG APIs also work.
  neverd_free_string(C);
}
```

请选用映像中实际未被占用的地址，数据节区则省略 `functions`。大小是正的字节数，而地址、偏移和来源地址是 **十六进制字符串**，这样 64 位值经过 JSON 也不会丢失。函数范围必须落在所提供的数据之内，且不得与其他声明重叠。

查询返回 `schema: "neverd.analysis-sections.v1"` 和一个 `sections` 数组；每个节区会多出 `size`，非零的 `include_data` 还会加入 `data_hex` 和根部的 `sample_sha256`。把导出的描述传给添加操作之前，请先去掉 `size` 和 `data_hex`，并另行传入解码后的字节。`neverd_analysis_sections_import_json()` 会验证完整的导出及其源 SHA-256，然后原子地替换当前节区；后面某个节区格式错误时，实时映像保持不变。C ABI 从不读写附属文件，因此持久化由调用方或工作进程明确负责。

## 验证与限制

验证涵盖与已映射段和节区的名称及范围冲突、地址溢出和目标位宽、权限字符串、符号冲突、函数范围，以及首条指令能否解码；AArch64 的入口需要 4 字节对齐。支持的架构是 **x86、x64 和 AArch64**，其他架构会明确失败。通过验证的函数仍可能在之后遇到不受支持的语义，常规分析会通过现有的错误报告它们。

每个会话最多允许 128 次添加、64 MiB 已物化字节和 4096 个已声明函数，没有隐式的零填充，也没有原始文件偏移。移除仅限于通过此 API 创建的节区。节区查询会为这些字节单独报告 `materialized_sz`，与 `file_sz: 0` 无关，因此列表使用方能区分添加的代码或数据与未初始化的存储。成功的编辑会使流水线、发现、字符串和搜索缓存失效，验证失败则不会发布任何映像变更。与某个节区冲突的 PDB、DWARF 或 MAP 文件会被拒绝，并保持会话不变。

## 工作进程与 GUI 集成

工作进程提供三个操作：

| 操作 | 载荷 | 结果 |
| --- | --- | --- |
| `analysis_sections` | `{}` | 带版本的节区描述，不含字节 |
| `analysis_section_add` | 描述，外加恰好一个 `path` 或 `data_hex` | 更新后的元数据 |
| `analysis_section_remove` | `{"name":".recovered"}` | 更新后的元数据 |

`path` 是原始字节的 UTF-8 路径，大小可达会话上限且不经过 IPC；内联十六进制仍受现有 8 MiB 帧上限限制。批量函数使用与 C ABI 相同的 `functions` 数组。添加和移除需要写入会话，并发布一个修订；被拒绝的请求不会改变修订。`metadata.analysis_sections_supported` 报告引擎是否支持，因此较旧的引擎仍可使用原有的浏览操作。GUI 端的调用方使用 `Session::addAnalysisSection()` 和 `Session::removeAnalysisSection()`。

后台分析快照会把当前的添加内容（包括未保存的代码）以十六进制形式放在一个工作进程帧里，带入只读的分析工作进程；对帧来说过大的添加内容会在编码任何字节之前，以 `budget_exceeded` 使后台分析失败。

## CLI

独立 CLI 与工作台使用相同的库和附属文件：

```powershell
neverd analysis-sections original.sys --json
neverd analysis-sections original.sys --add section.json --data restored.bin --json

# Each process restores saved sections before resolving names or addresses.
neverd sections original.sys --json
neverd funcs original.sys --json
neverd disasm original.sys --func restored_first --json
neverd decompile original.sys --func restored_first
neverd cfg original.sys --func restored_first --json

neverd analysis-sections original.sys --remove .recovered --json
```

`section.json` 就是上文所示的 `neverd.analysis-section.v1` 描述。不带编辑标志时，命令列出已有的添加；添加需要同时提供描述和原始字节文件，添加和移除互斥。成功的编辑会原子地发布输入文件的附属文件，失败的编辑则保持已保存状态不变。

CLI 会在恢复已保存状态 **之前** 获取项目写入锁，因此当 GUI 或工作进程持有该租约时，它会拒绝编辑；读取命令不需要租约。已有的 `.nddb` 仍是它自己的已保存快照，此命令既不创建也不编辑它。

## 验证命令

`NeverDWorkerAnalysisSections` 直接并通过 IPC 测试真实的共享库，`NeverDGuiAnalysisSections` 针对真实的工作进程驱动正式的添加节区对话框，`NeverDAnalysisSectionsCLI` 则在 PE32、PE64 和 ELF（x64 与 AArch64）上运行真实的添加、列出和移除子进程。

```sh
python scripts/build.py build --target neverd-worker neverd-gui-analysis-section-tests
ctest --test-dir build -R 'NeverD(WorkerAnalysisSections|GuiAnalysisSections|GuiUnits|GuiQueries)$' --output-on-failure

python scripts/build.py build --target neverd neverd-worker
ctest --test-dir build -R '^NeverDAnalysisSectionsCLI$' --output-on-failure
```

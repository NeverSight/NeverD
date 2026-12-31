**语言**: [English](../architecture-plugins.md) | [简体中文](architecture-plugins.md) | [繁體中文](../zh-TW/architecture-plugins.md) | [日本語](../ja/architecture-plugins.md) | [한국어](../ko/architecture-plugins.md) | [Français](../fr/architecture-plugins.md) | [Deutsch](../de/architecture-plugins.md) | [Español](../es/architecture-plugins.md) | [Italiano](../it/architecture-plugins.md) | [Русский](../ru/architecture-plugins.md) | [العربية](../ar/architecture-plugins.md)

[← 文档索引](README.md) · [Python SDK](python-plugins.md)

# 自定义架构插件：从字节到伪代码

插件负责文件格式、寄存器、指令边界、反汇编文本和每条指令的 LowIR 语义。
NeverD 负责验证、可达性分析、控制流图和伪代码生成。新增架构不需要改核心的
`Arch` 枚举，也不依赖 Binary Ninja。注册一次后，直接在工作台打开文件，
用空格键切换控制流图，按 F5 看当前函数的伪代码。

`neverd arch` 只加载 `--plugin` 指定的一个 Python 文件，不扫描其他插件，
也不会先把数据当作原生可执行文件打开。**只加载可信插件**：即使是 `--list`
也会导入 Python 代码，权限与当前用户相同。

<!-- i18n-section: examples -->
## 先跑两个例子

在仓库根目录运行。使用已配置好的 [Release 构建](../../CONTRIBUTING.md#choose-a-build-profile)，
需要 `NEVERD_BUILD_SHARED=ON`、`NEVERD_ENABLE_PYTHON_PLUGINS=ON` 和 CPython 3.10 或更高版本的开发文件。
使用工作台时还需 `NEVERD_BUILD_GUI=ON`。只用命令行可去掉下面的 `neverd-gui` 和 `neverd-worker`。
使用安装版时跳过构建，把 `nd` 和 `sdk` 改成相互匹配的程序与 SDK 路径。示例文件名应尚未被占用。

```sh
python3 scripts/build.py build-release --target neverd neverd-gui neverd-worker --parallel 4
nd=build-release/bin/neverd
sdk=build-release/bin/sdk/python

python3 -c 'open("tiny8.bin", "xb").write(bytes.fromhex("10 29 20 01 ff"))'
"$nd" arch --plugin "$sdk/examples/tiny_arch.py" tiny8.bin

python3 "$sdk/fixtures/architecture_demo.py" zen2-demo.bin
zen="$sdk/examples/zenella.py"
"$nd" arch --plugin "$zen" --list
"$nd" arch --plugin "$zen" --view disasm zen2-demo.bin
"$nd" arch --plugin "$zen" --view lowir zen2-demo.bin
"$nd" arch --plugin "$zen" --view cfg zen2-demo.bin
"$nd" arch --plugin "$zen" zen2-demo.bin
"$nd" arch --plugin "$zen" --view report --json -o report.json zen2-demo.bin
```

[Tiny8](../../pluginsdk/python/examples/tiny_arch.py) 把 41 写入 `acc`，加 1 后返回。
[Zen 2 样本](../../pluginsdk/python/fixtures/architecture_demo.py) 是**合成测试数据，
不是可安装的 CPU 更新**。入口 `uc_1fc0` 的效果是：`rdx = rax - 42`，
`uc_zf` 记录结果是否为零。若为零，`rcx = rax ^ 0x55`；否则 `rcx = rax + 1`。
运算按 64 位回绕。函数返回值是状态接口的完成码，不是 `rcx`。

线性反汇编一共 320 条记录，其中含未使用的槽位。可达的只有 3 个基本块、10 条指令
（含两个序列字），覆盖映射区 2304 字节中的 72 字节。控制流如下：

```text
[0x380, 0x398) -> 0x3a4, 0x398
[0x398, 0x3a4) -> exit
[0x3a4, 0x3c8) -> exit
```

<!-- i18n-section: workbench -->
## 在主工作台打开

1. 启动同一构建的 NeverD，选择 **插件 → 插件管理器… → 注册处理器…**
   （**Plugins → Plugin manager… → Register processor…**）。选中
   `sdk/python/examples/zenella.py`，检查路径后确认信任。这是处理器注册，不是导入
   GUI 进程插件。只需要上面生成的 `zen2-demo.bin`，不需要命令行报告或查看器。
2. **文件 → 打开** 选择 `zen2-demo.bin`。文件头匹配时会选中
   **Zenella — amd_zen2_ucode**。保留默认偏移和入口。函数列表中打开
   `uc_1fc0`，在 `0x380` 看到 `mov.q rcx, rax`。
3. 在反汇编中按 **空格**，从 `0x390` 所在块可到 `0x398` 和 `0x3a4`；
   按 **F5** 查看当前函数。伪代码里的 `state->rcx` 是架构寄存器，分支分别执行
   加一和异或 `0x55`。图和伪代码使用同一份指令语义，不从反汇编文本猜测分支。
   在伪代码中把光标移到异或语句，按 **Tab** 可回到 `0x3a4` 的指令。
4. 也可注册 `examples/tiny_arch.py`。打开 `tiny8.bin` 时手动选择
   **Tiny8 — tiny8**。入口 `0x0` 有效；F5 应得到 `state->acc` 为 `0x2A`。

注册的是本机 Python 源文件的路径。启用的脚本在识别文件时就可能被分析进程导入，
并非沙箱。可在管理器中停用或移除注册；不会删除脚本。项目的 `load.json`
只记录插件名、架构 ID、容器偏移和可选入口。换机器后必须自行注册对应的可信插件；
项目中的路径不会成为插件。更新插件后重新打开文件。文件偏移指向容器开头，
入口是加载后的逻辑 PC，例如从第二包开始用 `0x3a4`，不要加容器偏移。

这里只为插件提供指令列表、可达 CFG、LowIR 和源代码视图，不会借用任何内置 CPU
的调用约定、快速反编译或汇编补丁。只有反汇编的架构不能生成 CFG 或伪代码。
遇到不能确定长度的指令时，列表保留此前解码成功的指令，分析会指出失败位置和原因。

这是 NeverD 自己的处理器接口，不直接运行 Binary Ninja 的 Python 插件。移植时要实现
文件映射、指令解码和语义；这两个示例只依赖 NeverD SDK 和 Python 标准库。

<!-- i18n-section: authoring -->
## 写自己的架构

把 [Tiny8](../../pluginsdk/python/examples/tiny_arch.py) 复制到仓库根目录，命名为 `mine.py`。
将插件名 `Tiny8` 改成 `TinySub`，架构 ID `tiny8` 改成 `tiny_sub`。
先试着加一条减法指令：在 `decode` 的 `if opcode not in` 后面的元组中加入 `0x21`，
再紧接着 `n = data[1]` 插入下面两行，保留四个空格的缩进。

```python
    if opcode == 0x21:
        return Instruction(2, f"sub acc, {n}", (op("INT_SUB", ACC, const(n, 1), out=ACC),))
```

```sh
python3 -c 'open("tiny-sub.bin", "xb").write(bytes.fromhex("10 29 21 01 ff"))'
"$nd" arch --plugin ./mine.py tiny-sub.bin
```

这五个字节表示 `41 - 1`。在工作台注册 `mine.py`，打开 `tiny-sub.bin`，
手动选择 **TinySub — tiny_sub**。命令行和 F5 都应显示 `state->acc` 为 `0x28`。
接下来用自己的文件格式和指令集替换 `load` 和 `decode`，不必重编译或安装 Binary Ninja。

1. 继承 `ArchitecturePlugin`，用 `@Plugin(name=..., version=..., type=PluginType.PROCESSOR)`
   注册。`architectures` 是含一个或多个 `Architecture` 的元组，ID 不能重复。
   只做反汇编时可省略寄存器表。可选的 `probe(data)` 只在内容足以确定格式时
   返回已注册的架构 ID，否则返回 `None`。裸指令无需实现探测，仍能手动选择。
2. 按字节偏移递增声明 `Register(name, offset, size)`，名称使用非关键字的 C 标识符，
   宽度为 1、2、4 或 8 字节。各字段不能重叠，最后一个字段的末尾决定状态区大小。
   用 `reg.view(2, 1)` 读写第 1、2 号字节，不影响其余字节。若架构要求清高位，
   请显式构造扩展操作。
3. `load(data, architecture)` 获得从所选文件偏移开始的字节和可选的架构 ID。
   检查文件头后返回 `ArchitectureImage(isa, code, decode, base=..., labels=..., metadata=...)`。
   `base` 对应 `code[0]` 的逻辑地址，不等于容器偏移。`labels` 的键是逻辑地址。
   如果 `code` 是 `data` 的连续切片，指定 `file_offset=...` 表示相对起点，SDK 会核对原始
   字节；完整输入自动对应偏移 0。转换后的代码省略该参数，不伪造文件地址。
   `metadata` 必须能转成 JSON。可用 `regions=(FileRegion(name, offset, size, kind), ...)`
   描述按偏移排序且不重叠的文件区域。插件使用相对 `data` 的偏移，`info` 加上容器偏移
   得到原文件的绝对位置。无法确定架构时要报告错误。
4. `decode(window, pc)` 最多收到当前范围内 4096 字节，返回
   `Instruction(size, text, (op(...), ...))`。回调顺序不一定是指令顺序。
   遇到依赖相邻编码的指令，应按 PC 查询映射字节，不要使用上次回调的结果。
   指令字段按架构的字节序解读；寄存器状态区固定为小端。
5. `const(value, size)` 是指定宽度的无符号位模式。`temp(byte_offset, size)`
   是指令内部临时量。`COND_BR` 需要八字节常量目标和一字节条件；`RETURN` 结束路径。
   详见 [LowIR 语义约定](../bytecode-profiles.md#semantic-contract)。
   如果知道长度但语义未知，返回 `Instruction(size, text, unsupported=reason)`；
   连长度都不能确定时抛出 `ValueError`。不要用 NOP 代替未知指令。
6. 默认分析从入口到映射末尾的一个函数。多个函数用
   `functions=(FunctionRange(entry, end, name), ...)` 声明不相交的左闭右开区间；
   外部直接调用用 `bindings={pc: name}` 命名。单独分析已声明的一个入口时，
   其他已声明函数会作为有名字的被调用者。

SDK 与[外部字节码配置](../bytecode-profiles.md)使用相同的解码接口。
NeverD 验证操作数宽度、临时量的数据流、分支目标、指令重叠和调用绑定。
先构建原始 LowIR 的可达基本块，再把寄存器访问转换为状态区读写。
输出反映的是插件声明的语义，不代表已证明与硬件完全等价。

<!-- i18n-section: interfaces -->
## 命令和接口

| 选项 | 用途 |
| --- | --- |
| `--list` | 不带输入，列出架构 ID、字节序和能否生成伪代码 |
| `--view info` | 查看文件区域、寄存器、地址映射、标签、已声明函数与文件头 |
| `--view disasm` | 线性反汇编；已知长度但不支持的记录会给出原因 |
| `--view check` | 验证可达指令和控制流并报告覆盖量，不执行输入 |
| `--view lowir` | 查看经验证的可达指令与插件提交的 LowIR 操作 |
| `--view cfg` | 原始基本块及其后继逻辑地址，不含状态接口的辅助块 |
| `--view xrefs` | 可达的直接跳转与调用，按来源指令列出，不把隐式顺序执行当作交叉引用 |
| `--view pseudocode`（默认） | 带寄存器名的 HighC 函数体，供阅读而非编译 |
| `--view report --json` | 一次可达遍历同时得到伪代码、控制流图、交叉引用和反汇编 |
| `--view highc` / `--view llvmc` | 输出使用调用方提供的字节状态区的 C；只有 `llvmc` 可加 `--optimize` |

`--arch ID` 显式选架构。`--offset N` 跳过容器开头的字节；`--entry PC` 选逻辑入口，
接受十进制或 `0x` 十六进制。上例加 `--entry 0x3a4` 可单独看第二个指令包。
`--json` 输出结构化结果，`-o PATH` 只新建文件。可达指令语义不支持时，整次恢复失败，
不输出半份伪代码。输入上限 64 MiB。工具不执行输入，也不执行生成的 C。
若自行使用 C 输出，`LOAD` 和 `STORE` 对应调用方提供的**宿主地址**，不是模拟内存。

Python 直接调用 `plugin.analyze(data, view="report", ...)` 得到字典。
`list`、`probe`、`info`、`disasm` 只需要 SDK。其他视图需要嵌入式宿主，或从
`neverd_plugin.ffi` 导入 `HostAPI`，传入 `api=HostAPI(ctypes.CDLL(path_to_matching_libneverd))`。
[C 接口](../../include/neverd/sdk/NeverDCAPIPlugin.h) 为
`neverd_plugins_architecture_json_v1`，在 `neverd_plugins_load_file` 和
`neverd_plugins_init` 之后调用。请求为 `{"schemaVersion":1,"view":"report"}`，
可加 `architecture`、`entry`、`offset` 和 `optimize`。返回空指针时读取
`neverd_last_error`；否则读 JSON 中的 `ok` 与 `text` 或 `error`，
用 `neverd_free_string` 释放字符串并结束插件生命周期。

要嵌入和工作台相同的**文件会话**，先在该会话加载并初始化插件，再把
`{"loader":"plugin","plugin":"Zenella","processor":"amd_zen2_ucode"}`
传给 `neverd_session_set_load_options`，调用 `neverd_session_load` 打开文件。
接下来使用标准的 `neverd_function_disasm_json`、`neverd_cfg_json` 和
`neverd_decompile`，地址都是逻辑 PC。不要在查询完成前结束插件生命周期。

<!-- i18n-section: zenella -->
## Zenella 的覆盖范围

适配器 [zenella.py](../../pluginsdk/python/examples/zenella.py) 使用随附的 [Kaya Ercihan · Zenella v2.2.0](https://github.com/amd-zenith/zenella/tree/687d821f7670761a7512ee3bbe2d5e51b849a8d5) 解码器（GPL-3.0-only）。保留 Python SDK 中与 `examples` 同级的 [neverd_zenella](../../pluginsdk/python/neverd_zenella/NOTICE) 目录。只注册适配器，无需安装 Binary Ninja。

用**文件 → 打开**载入生成的样本。若更新嵌在其他文件内，在“文件偏移”填入头部所在位置。**插件 → Zenella** 显示当前会话的只读报告。表格按数据映射，切换文件会清空旧报告。

- `amd_zen1_ucode`、`amd_zen2_ucode`：在函数列表任选 64 个包的入口。空格和 F5 都按可达路径分析，包括跳到更早的包。`listing` 列出 ZenUtils 指令和 44 个逻辑匹配寄存器。392 字节状态区包含 32 个寄存器、16 个段基址和两组标志。条件 MOVXY、变量移位和循环移位都生成 LowIR。遇到未知效果、SCL/SCR 或跳出映射的 ROM 目标，会停止恢复，不猜伪代码。
- `amd_prezen_ucode`：K8/K10。比较 `0x40` 的原始三元组与 `0x15000` 的解码镜像。按空格看分支和处理程序路径。数据运算语义未知，不提供 F5。
- `amd_zen5_ucode`：在 `layout` 和 `structure` 看 CPUID、匹配表、掩码表、推测的操作数、NOP 连续区和收尾区。`flow` 和 `flow-detail` 是实验性的序列顺序报告，不是 CFG 或伪代码。加密内容只保留原始结构。

“处理器选项”留空即按加载器选择布局（0x8015：31+31 个字，主体从 0x420 开始；0x8010：搜索等分边界）。要比较其他假设，重新打开时填下方的选项。命令行把同一字符串放在架构 ID 和冒号后。这些合成样本不会安装或执行更新。

`layout=auto|loader|exact|scan|tail|sample-420|zentool|raw` ·
`layout=manual,split=31:31` · `base=auto|none|0x1f00` · `diagnostics=off`

```sh
python3 "$sdk/fixtures/architecture_demo.py" --profile zen1 zen1-demo.bin
python3 "$sdk/fixtures/architecture_demo.py" --profile prezen prezen-demo.bin
python3 "$sdk/fixtures/architecture_demo.py" --profile zen5 zen5-demo.bin
"$nd" arch --plugin "$zen" --view plugin:listing zen1-demo.bin
"$nd" arch --plugin "$zen" --view cfg prezen-demo.bin
"$nd" arch --plugin "$zen" --view plugin:structure --json -o zen5.json zen5-demo.bin
"$nd" arch --plugin "$zen" --view plugin:scan-boundary zen5-demo.bin
"$nd" arch --plugin "$zen" --view plugin:flow zen5-demo.bin
"$nd" arch --plugin "$zen" --arch amd_zen5_ucode:layout=manual,split=31:31,base=none --view plugin:flow-detail zen5-demo.bin
```

编写自己的插件时，`roots` 声明共享同一代码范围的带标签入口，`data_base` 映射文件数据，`reports` 提供命名文本。`graph_only=True` 时填写 `transfers`：省略表示顺序执行，`()` 表示停止，二元组依次给出跳转目标和顺序后继。声明 `configuration` 提示即可启用 `load_configured`。

**语言**：[English](../lua-recovery.md) | [简体中文](lua-recovery.md) | [繁體中文](../zh-TW/lua-recovery.md) | [日本語](../ja/lua-recovery.md) | [한국어](../ko/lua-recovery.md) | [Français](../fr/lua-recovery.md) | [Deutsch](../de/lua-recovery.md) | [Español](../es/lua-recovery.md) | [Italiano](../it/lua-recovery.md) | [Русский](../ru/lua-recovery.md) | [العربية](../ar/lua-recovery.md)

[← 文档索引](README.md)

# Lua 源码恢复

直接把文件拖进[工作台](gui.md)，就能对照源码和原始指令。

> 本页是[英文指南](../lua-recovery.md)的精简版，保留命令、版本与配置表、结果状态、安全限制和验证命令；各版本的字节码布局与源码生成细节见英文指南。

运行 `neverd lua`，或选择 **命令面板 → 恢复 Lua 源码…**。两者使用同一个离线 C++ 读取器，工作台会把请求交给分析工作进程。标准编译器产物请选择 **上游 Luau**；若要求该版本的字节码和类型版本，请选择 **上游 Luau 0.659**。Luau 字节码没有可供识别的签名，仅凭文件名无法确定它的操作码编码。

```sh
neverd lua sample.luac
neverd lua sample.luac --json -o inventory.json
neverd lua sample.luac --prototype=1 -o function.lua
neverd lua game.luauc --profile=luau-0.659
```

默认的源码视图会选中入口函数原型。JSON 报告列出从零开始的函数原型 ID、代码、诊断和导航信息。在工作台中选择函数原型和字节码行，即可跳到对应的源码行；**证据** 显示文件头、调试元数据和输入的 SHA-256。复制与导出源码作用于所选函数原型，导出报告则包含全部函数原型，导出文件总是新建文件。CLI 中按 Ctrl+C、对话框中点击 **取消** 都会请求停止，关闭对话框会释放它的工作进程。

## 版本覆盖

| 输入或所选配置 | 识别依据 | 验证对象 |
| --- | --- | --- |
| UTF-8 `.lua`、`.luau` | 扩展名和文本检查 | 提取、复制/导出以及 CLI 与 GUI 一致性 |
| PUC Lua 1.0、1.1、2.1、2.2 | 源码输入；这些版本发布时还没有外部的二进制编译器 | UTF-8 提取 |
| PUC Lua 2.4 | 签名和磁盘版本 0x23 | 2.4，包括一个原版 32 位生成方 |
| PUC Lua 2.5 和 3.0 | 共用的磁盘版本 0x25 | 2.5 和 3.0 |
| PUC Lua 3.1 和 3.2 | 各自独立的磁盘版本 0x31 和 0x32 | 3.1 和 3.2.2 |
| PUC Lua 4.0 | 签名、版本 0x40 和数值探测 | 4.0.1 |
| PUC Lua 5.0 | 签名、版本 0x50、指令布局和数值探测 | 5.0.3 |
| PUC Lua 5.1 | 签名、版本 0x51、ABI 头 | 5.1.5 |
| PUC Lua 5.2 | 签名、版本 0x52、ABI 头和尾部 | 5.2.4 |
| PUC Lua 5.3 | 签名、版本 0x53 和数值探测 | 5.3.6 |
| PUC Lua 5.4 | 签名、版本 0x54 和数值探测 | 5.4.8 |
| PUC Lua 5.5 | 签名、版本 0x55 和四种数值表示探测 | 5.5.0 |
| LuaJIT 1.0 和 1.1 | 显式运行时配置，共用 Lua 5.1 文件头 | 1.0.3 和 1.1.8 |
| LuaJIT 2.0 | ESC-LJ、转储 v1 | 修订 `d7b8df8edd962bd5acb800c86be5ad88d407bd37` |
| LuaJIT 2.1 | ESC-LJ、转储 v2 和兼容性标志 | 修订 `3bfb8fa4ab970b36d42d108ead04e92341c49998` 的两种转储帧布局 |
| 上游 Luau 0.659 | 显式配置、字节码 6、类型版本 3 | 编译器 `f8a1e0129dce62c8c07ed5828781438e74452671`、`-O0`，含 `-t1` 类型元数据 |
| 上游 Luau | 显式配置、序列化版本 1 到 14，类型版本 1 到 3（存在时） | 每个序列化版本以及全部三种类型编码的自有编译器输出 |
| 其他修订、编码或嵌入形式 | 保留已有的版本和配置证据；不支持的布局在边界处停止 | 未验证 |

- 已知生成方是 LuaJIT 1.0 时，请选择 `luajit-1.0`：它的 Lua 5.1 alpha 文件头与后来的文件签名相同，但函数原型布局不同。`luajit-1.1` 配置用于记录调用方指定的运行时，对应稳定的 5.1 格式。自动检测会报告序列化格式族，并在稳定布局失败时尝试 alpha 的记录顺序；两次尝试共用同一份任务预算。
- PUC 测试样本使用 32 位 C `int`、binary64 数值和小端指令字。读取器遵循文件头中的字节序，以及序列化的 4/8 字节 `size_t`；整数型 `lua_Number`、非标准的块格式编号和其他数值表示会得到“不支持”的结果。
- 仅凭 LuaJIT 转储的字节无法得知生成方修订版本和 GC64 配置。Luau 配置覆盖上游标签直至 0.748 的稳定序列化格式；实验性的 class 字节码 100 和自定义操作码编码器需要各自的布局。

## 阅读结果

- `language-recovery-v1` 记录输入的 SHA-256、所选配置、文件头证据、根函数原型和函数清单。指令偏移是文件字节偏移，PC 按序列化字计数，源码行号从 1 开始。原始的调试名称和行号与生成的寄存器名、upvalue 名相互独立。
- 整个文件和每个函数都有明确的状态：纯文本得到 `extracted_source`，完整表达的函数体得到 `reconstructed_source`。出现未解析的指令、开放结果窗口、捕获生命周期或分支时，得到 `partial_reconstruction`，并给出针对该函数原型的诊断；已完成的同级函数和字节码证据仍可查看。
- 记录格式错误、未知配置、I/O 失败、预算耗尽和取消各有不同的结果。CLI 在恢复不完整时返回非零退出码，仍可用 `--json` 导出证据。
- 解析器只读取不可变的字节，不会调用 Lua 加载器、虚拟机或插件。单次请求最多接受 512 KiB 输入、8,192 个指令字和 32,768 个清单/解码项；文本展开和嵌套深度各有独立限制。不会从已剥离调试信息的数据中推导原始标识符或生成方版本。

## 验证

- `unittests/lua/fixtures` 中的自有源码和编译器清单覆盖带调试信息与已剥离的产物、控制流、可变参数、整数子类型、元方法顺序和终结处理。行为验证脚本会编译这些自有输入，核对记录的字节哈希，并用匹配的解释器分别运行原始和恢复出的**源码文本**。提交的字节码绝不会被执行。
- 发布清单记录编译器、参数、输入哈希和独立的指令观测。用 `python3 unittests/lua/qualify_releases.py ID --cli PATH --compiler PATH --runtime PATH` 可复现其中一项。
- `unittests/lua/LuaRecoveryTests.cpp` 覆盖损坏的操作数、缺失的辅助字、典型块的每个截断前缀以及取消。`tools/neverd-gui/tests/LuaRecoveryDialogTests.cpp` 对比真实的 CLI 和桌面导出结果。

```sh
python3 scripts/build.py build-release --target NeverDLuaRecoveryTests neverd-gui-lua-tests --parallel 4
ctest --test-dir build-release -R 'LuaRecovery' --output-on-failure
python3 unittests/lua/qualify.py --tools /path/to/fixture-toolchains --neverd build-release/bin/neverd
```

序列化格式的参考资料包括 [PUC Lua 发布页](https://www.lua.org/versions.html)、[LuaJIT 转储定义](https://github.com/LuaJIT/LuaJIT/blob/3bfb8fa4ab970b36d42d108ead04e92341c49998/src/lj_bcdump.h)和 [Luau 0.659 字节码定义](https://github.com/luau-lang/luau/blob/f8a1e0129dce62c8c07ed5828781438e74452671/Common/include/Luau/Bytecode.h)。

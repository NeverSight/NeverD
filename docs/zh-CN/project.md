**语言**: [English](../../README.md) | [简体中文](project.md) | [繁體中文](../zh-TW/project.md) | [日本語](../ja/project.md) | [한국어](../ko/project.md) | [Français](../fr/project.md) | [Deutsch](../de/project.md) | [Español](../es/project.md) | [Italiano](../it/project.md) | [Русский](../ru/project.md) | [العربية](../ar/project.md)

<!-- i18n-source: 9337f96721bd3a2a8e7bc9c44574ab553e0012955d84d4e6dbc3e2a824b66302 -->

<div align="center">

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/neverd-logo-dark.svg">
  <img src="../assets/neverd-logo-light.svg" width="72" alt="NeverD">
</picture>

# NeverD

**对 AI 友好的二进制分析与反编译引擎——基于 LLVM 的 1:1 提升**

PE · ELF · Mach-O · EVM · Solana SBF &nbsp;|&nbsp; x86-64 · i386 · AArch64 · ARM32 · EVM256 · SBF &nbsp;|&nbsp; C + Python SDK

[![AGPL-3.0](https://img.shields.io/badge/License-AGPL--3.0-blue.svg)](../../LICENSE)
[![C++20](https://img.shields.io/badge/Standard-C%2B%2B20-brightgreen.svg)](#构建)
![Platform](https://img.shields.io/badge/Platform-macOS%20%7C%20Linux%20%7C%20Windows-informational.svg)
[![SDK](https://img.shields.io/badge/SDK-C%20%2B%20Python-orange.svg)](#sdk-与插件)

[文档](README.md) · [Android](android.md) · [iOS](ios.md) · [路线图](roadmap.md) · [贡献指南](CONTRIBUTING.md)

</div>

---

<!-- i18n-section: acceptable-use -->

## 使用规范

借助 AI 的逆向工程如今已能把客户端防护还原得足够完整，足以公开发布可复现的破解方法，让维护这些客户端的一方更难防御。为保护客户端安全生态，请勿使用 NeverD 公开任何用于破解、禁用或破坏客户端防护的方法、代码或技术文章。

在安全相关工作中，请仅将 NeverD 用于分析恶意软件或 Claude Code。请勿用它入侵系统、中断或破坏服务、窃取数据或凭据，或以其他方式危害网络安全。使用者须遵守适用法律，并自行承担滥用的后果；作者与贡献者不承担这些后果。

NeverD 依据 [GNU AGPL 第 3 版](../../LICENSE)发布。本声明不改变该许可证，包括其中的免责声明和责任限制。

<!-- i18n-section: overview -->

## 概览

NeverD 是面向原生程序与智能合约的分析和反编译引擎，核心是 **1:1 指令级提升**：语义全部手写，因此每条受支持的指令在输出中都能保持可观察行为不变。它可以加载 **PE**、**ELF**、**Mach-O**、传统 **EVM** 字节码和 Solana **SBF** 程序，并生成 **LLVM IR**、**C**、面向 SBF 的 **Rust**、面向 EVM 的 **Solidity**；在原生目标上还能生成**重写后的二进制文件**。原生代码由 [Capstone](https://www.capstone-engine.org/) 解码；EVM 和 SBF 则使用专用的版本感知解码器与分阶段 IR。

- **失败即报错**：默认启用严格模式，没有提升实现的指令会抛出 `UnliftedInstruction`，绝不会被跳过、猜测，也不会被悄悄替换成 `NOP`。
- **一条流水线，多种输出**：`lift` → LLVM IR · `decompile` → C / Solidity / Rust · `patch` → 重写后的 PE / ELF / Mach-O（节区跳板或原地覆盖）。
- **专为 AI 与集成方设计**：CLI、集成方和智能体通过纯 C API 共用同一个引擎 **`libneverd`**，错误行为确定，并提供结构化的 C、LLVM IR 与 JSON 输出。它们都不会直接链接 Capstone、LLVM 或内部 C++ 代码。
- **分析工具集**：调试信息、签名、插件和可选的混淆变换。
- **来宾执行**：受限进程、Android 原生库、[Linux 和 Android 内核函数与模块](linux-kernel.md)和 x64 Windows 驱动运行在 Unicorn（x64/ARM64 软件执行）之上；在匹配的主机上还可使用 KVM（Linux）、WHP（Windows）或 HVF（macOS）。参见 [CPU 执行与来宾环境](emulation.md)。

<!-- i18n-section: supported-targets -->

## 支持的目标

| | **x86-64** | **i386** | **AArch64** | **ARM32** |
|---|:---:|:---:|:---:|:---:|
| **PE**（Windows） | ✓ | ✓ | ✓ | ✓ |
| **ELF**（Linux / Android） | ✓ | ✓ | ✓ | ✓ |
| **Mach-O**（macOS / iOS） | ✓ | ✓ | ✓ | ✓ |

表中每一格都已实现，只是集成深度不同；详见[架构覆盖矩阵](architecture.md#support-and-test-depth)。Mach-O i386 使用单架构（thin）的可重定位对象，因为现代 macOS 已无法链接历史遗留的 i386 可执行文件。静态库（`.a` 或 `.lib`）一次加载一个对象成员，用 `--archive-member` 选择。未加密的 PlayStation Vita 程序和库（SELF 或 ELF）按 ARM32 代码加载，其导入的系统函数使用公开的名称。

其他目标各有独立的指南：

| 目标 | 范围 | 指南 |
|------|------|------|
| **MIPS** ELF | 反汇编、CFG 恢复，输出 C 和 LLVM。通过准入检查的函数可重新编译为可重定位 ELF，`neverd patch --relink` 可重建固定地址可执行文件、PIE 和共享库。PlayStation 2 的 R5900 文件（EABI、n32 与 o32）可反编译其整数核心、Emotion Engine 的乘法以及 128 位加载与存储。 | [MIPS](mips.md) |
| **RISC-V** ELF、UEFI PE、ESP 应用镜像 | 实验性。ELF 支持小端 RV32（ILP32、ILP32D）与 RV64（LP64、LP64D），支持 M、A、C 扩展及部分 Zba、Zbb、Zbs、Zbkb、Zcb、Zicond、Zicntr、Zihpm 和 Zicsr 特性。 已链接的 RV32 和 RV64 EFI 镜像采用整数 ABI，支持 M、A、C 和 Zicsr 扩展。 ESP32-C2、ESP32-C3、ESP32-C6 和 ESP32-H2 应用镜像按 RV32IMC 或 RV32IMAC 在整数 ABI 下加载。 | [RISC-V 与 PowerPC](riscv-powerpc.md) |
| **PowerPC** ELF、Wii U 模块 | 实验性。PPC32 System V 与 PPC64 ELFv1 / ELFv2，大小端均支持：标量整数子集、PPC32 标量浮点、POWER10 前缀指令以及部分 VMX。Wii U 程序和库（RPX、RPL）按 PPC32 加载。 | [RISC-V 与 PowerPC](riscv-powerpc.md) |
| **SPARC** ELF | 实验性。SPARC32（V8、V8+）与 SPARC64（V9），大端：整数子集，支持延迟槽、寄存器窗口、PLT 导入以及 GCC 位置无关代码。 | [SPARC](../sparc.md) |
| **Xtensa** ELF、ESP 应用镜像 | 实验性。窗口 ABI 与 CALL0 ABI 下的小端 ESP32 和 ESP8266 代码，以及 ESP32、ESP32-S2、ESP32-S3 应用镜像：支持寄存器窗口、字面量池、零开销循环、单精度浮点、原子操作以及处理器自身的寄存器。 | [Xtensa](../xtensa.md) |
| **AVR** ELF | 实验性。avr-gcc 与 Clang 链接的 avr2 至 avr6 内核 8 位 AVR 单片机可执行文件：支持寄存器对的 16 位运算、栈帧、标志位、跳过指令与程序存储器。 | [AVR](../avr.md) |
| **Game Boy Advance** 卡带 | 实验性支持：检测卡带头、映射 ROM，并分析可达的 ARM/Thumb 代码。 | [卡带分析](../game-boy-advance.md) |
| **Motorola 68000** ELF 与裸二进制 | 实验性整数指令提升和 C 输出，支持大端目标文件、静态可执行文件和线性映射的 Mega Drive 卡带。裸映像还可选择 68010 或 68020。 | [68000 分析](architecture-details.md#motorola-68000) |
| **Cell SPU** ELF | 实验性支持本地存储中的静态大端 ELF32 映像。C 输出覆盖整数和浮点运算，访问设备时需要外部辅助函数。 | [Cell SPU](architecture-details.md#cell-spu) |
| **EVM** | 截至 Fusaka 的全部 150 个已分配操作码 → LLVM `i256`、C23 `_BitInt(256)` 和 Solidity。 | [EVM](evm.md) |
| **Solana SBF** | v0–v4 ELF 程序 → LLVM、可移植 C11 和安全的 Rust。 | [Solana SBF](sbf.md) |
| **Android / iOS** | 实验性的 `neverd mobile`：APK、DEX 和 smali → Java；IPA、`.app` 和 Mach-O → C、Objective-C 和 Swift；JSON 报告。 | [概览](mobile.md)、[Android](android.md)、[iOS](ios.md) |

RISC-V、PowerPC、SPARC、Xtensa 与 AVR 支持严格提升、CFG 恢复以及结构化 C 和 LLVM 输出，但暂不支持原生重写。

<!-- i18n-section: how-it-works -->

## 工作原理

```text
二进制文件 (PE / ELF / Mach-O)
  → 加载器 + DebugInfo
  → Capstone 解码
  → LowIR     与架构无关的 NdOp · CFG
  → MedIR     类型 · ABI · 调用 · 内存 · SSA
       │
       ├─ lift        MedIR → LLVM IR
       ├─ decompile   MedIR → HighIR → C
       │              MedIR → LLVM IR → opt → C   (--llvm)
       └─ patch       MedIR → LLVM IR → codegen → 二进制文件

EVM（原始字节码 / hex / 编译器产物）
  → 运行时规范化 + 感知硬分叉的解码
  → EVM LowIR → EVM 栈式 SSA MedIR → 恢复后的 EVM HighIR
       ├─ lift        → 经过验证的 LLVM i256/i512
       └─ decompile   → C23 _BitInt(256) 或 Solidity 重建

Solana SBF ELF (v0-v4)
  → 感知版本的 legacy/strict 加载器 + 验证器
  → SBF LowIR → 规范化后的 MedIR → 恢复后的 SBF HighIR
       ├─ lift        → 经过验证的 LLVM i64 运行时 ABI
       └─ decompile   → 可移植 C11 或安全的稳定版 Rust
```

| 阶段 | 作用 |
|------|------|
| **LowIR** | 约 80 个 `NdOp` 操作码 + CFG |
| **MedIR** | 类型、调用约定、内存模型、SSA |
| **HighIR** | 结构化控制流（`if` / `while` / `for`） |
| **LLVM** | 优化、输出 C，或生成机器码 |

<!-- i18n-section: quick-start -->

## 快速开始

```bash
# 构建（首次构建还会编译 LLVM fork，详见“构建”一节）
git submodule update --init --recursive
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build

# 提升、反编译、patch
./build/bin/neverd lift -o out.ll binary
./build/bin/neverd decompile -o out.c binary
./build/bin/neverd patch --hello -o patched binary

# EVM、Solana SBF、Android
./build/bin/neverd decompile --language=solidity contract.evm -o contract.sol
./build/bin/neverd decompile --language=rust program.so -o program.rs
./build/bin/neverd mobile app.apk -o recovered-android

# 查看
./build/bin/neverd info binary
./build/bin/neverd funcs binary
./build/bin/neverd disasm --func 0x401000 binary
```

<!-- i18n-section: cli-install -->

## CLI 安装与更新

在 Linux 或 macOS 上安装或更新独立 CLI：

```bash
curl -fsSL https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.sh | sh
```

在 Windows PowerShell 上安装或更新独立 CLI：

```bash
irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex
```

Windows 的独立 CLI 包和完整桌面包都将 `bin/` 放在 ZIP 根目录。手动安装时，请将整个 ZIP 解压到 NeverD 专用的空文件夹中。更新时会替换整个文件夹。

默认通道是 nightly。可用 `NEVERD_CHANNEL=stable` 或 `NEVERD_VERSION=v3389.0.1` 固定通道或已发布标签。安装后，`neverd update` 会下载适用于此安装的 CLI 归档。

CLI 包还包含 Harness 终端工作区及其所需的运行库。运行 `neverd-harness-tui` 或简短别名 `ndh-tui` 即可打开。

从 nightly `v3389.0.1-nightly.20270101` 开始，macOS 独立 CLI 已使用 Developer ID 签名并经过 Apple 公证。`curl ... | sh` 安装程序使用 `neverd-<version>-cli-macos-arm64.tar.xz`，也可以手动下载 `neverd-<version>-cli-macos-arm64.zip`。通过 `curl ... | sh` 安装后可直接使用。如果通过浏览器手动下载 ZIP，则无需再运行 `xattr`：macOS 会在首次运行时联网验证公证。

所有平台的 CLI 包均不内置签名数据库，需要时会按需下载。

**使用 AI 助手：** 安装成功后，用 `AI skill:` 一行中的路径替换下方的占位符：

> 请阅读 `<path-to-SKILL.md>`，告诉我如何用 NeverD 查看二进制文件的格式和架构。

如果手动解压了安装包，请使用解压目录下的 `bin/skills/neverd-cli/SKILL.md`，并保留同级的 `references/` 目录。安装脚本不会自动注册 Skill，也不会修改 AI 助手的设置。

在交互式终端中，`neverd update` 成功替换便携版后才会将同一路径写入标准错误。用旧版 CLI 升级后，如果更新缓存中仍有对应的 CLI 归档，首次交互式运行文本命令时会补充提示一次。JSON 输出、输入输出重定向、CI 和无人值守更新（`--yes` 或 `--apply`）都不会显示提示，也不会占用这次提醒。

<!-- i18n-section: building -->

## 构建

**环境要求：** CMake ≥ 3.20 · Ninja · 支持 C++20 的编译器 · Git 子模块（包括 LLVM fork 和 Capstone）

首次构建时，NeverD 会一并编译 LLVM 子模块，通常耗时 30–60 分钟，后续构建为增量构建。`CMakePresets.json` 提供 `release`、`relwithdebinfo` 和 `debug` 三个预设。

| 产物 | 说明 |
|------|------|
| `build/bin/neverd` | 统一 CLI |
| `build/bin/libneverd.*` | 引擎共享库 |
| `build/bin/sdk/` | C SDK 的标准 include 根目录；请保持 `neverd/sdk/` 目录层级不变，如 `<neverd/sdk/NeverDCAPI.h>` |
| `build/bin/sdk/python/` | 带类型标注的 Python 插件包及示例 |
| `build/bin/signature/` | 随附的签名库 |
| `build/bin/skills/neverd-cli/SKILL.md` | CLI 离线 Skill 和本地参考资料 |

运行测试：

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build --target check-neverd
```

`check-neverd` 运行全部测试；`check-neverd-semantic` 只运行基于 Unicorn 的语义往返测试。[测试 NeverD](testing.md) 介绍了针对性的测试目标、CTest 标签、测试夹具的前置要求以及跨格式重写矩阵。

| CMake 选项 | 默认值 | 说明 |
|------------|--------|------|
| `NEVERD_BUILD_SHARED` | `ON` | 构建 `libneverd` |
| `NEVERD_ENABLE_PYTHON_PLUGINS` | `ON` | 内嵌 CPython 3.10+ 的插件支持 |
| `NEVERD_BUILD_PLUGINS` | `OFF` | 构建示例插件 |
| `BUILD_TESTING` | `OFF` | 构建单元测试 |
| `NEVERD_ENABLE_SEMANTIC_TESTS` | `ON` | 依赖 Unicorn 的语义测试（需 `BUILD_TESTING=ON`） |

如果自行编译的 macOS 版本因隔离属性而被 Gatekeeper 阻止运行，请在启动前对该版本运行 `xattr -dr com.apple.quarantine <path>`。

<!-- i18n-section: desktop-workbench -->

## 桌面工作台

可选的[桌面工作台](gui.md)沿用经典交互式反汇编器的布局与快捷键，提供反汇编、图形、伪代码、IR、十六进制和列表视图，主题采用 Visual Studio Code 风格，支持 11 种界面语言和 `.nddb` 项目数据库。分析在独立且不依赖 Qt 的工作进程中运行，因此只构建 CLI 时不会引入 Qt 依赖。[验收记录](gui-qualification.md)列出了已支持的工作流，以及发布前仍需完成的平台验证。

![NeverD 桌面工作台（深色主题）：函数列表、AArch64 反汇编、伪代码和输出窗口](../assets/neverd-workbench.jpg)

**桌面版安装。** 可从 [GitHub Releases](https://github.com/NeverSight/NeverD/releases) 下载桌面版安装包。从 nightly `v3389.0.1-nightly.20270101` 开始，macOS 提供两种桌面包：

- **已签名并公证（推荐）：** `neverd-<version>-macos-arm64.pkg` 使用 Developer ID 签名并经过 Apple 公证，可直接安装，不会出现 Gatekeeper 警告，也无需执行 `xattr`。此包不包含体积较大的签名数据库。首次应用签名时，桌面工作台会提示从 GitHub 下载签名数据库并保存到 `~/Library/Application Support/NeverD/signature`，这需要联网。如果将 `NEVERD_SIGNATURE_DIR` 设置为包含现有签名数据库的目录，NeverD 也可以从该目录读取。
- **未签名：** `neverd-<version>-macos-arm64.tar.xz` 未签名，但内置签名数据库，可离线使用。首次启动前，请运行 `xattr -dr com.apple.quarantine <path>`。

Linux 和 Windows 的完整桌面包仍然内置签名数据库。

**Windows 安装。** 请根据电脑选择 `<arch>` 为 `x64` 或 `arm64`。两种桌面包都内置签名数据库。

- **安装程序（推荐）：** 运行 `neverd-<version>-windows-<arch>-setup.exe`。默认会请求管理员权限，并为所有用户安装到 `%ProgramFiles%\NeverD`；也可以选择仅为当前用户安装到 `%LOCALAPPDATA%\Programs\NeverD`。安装程序会为 NeverD 和 NeverD Harness 创建开始菜单快捷方式，并默认创建桌面快捷方式、将命令行工具加入 PATH。内置更新程序会使用新版安装程序自动升级，也可以手动运行新版安装程序进行原地升级。要卸载，请打开 Windows 设置 → 应用；AppData 中的用户数据会保留。
- **便携版 ZIP：** 将整个 `neverd-<version>-windows-<arch>.zip` 解压到一个空文件夹，然后运行 `bin\neverd-gui.exe` 或 `bin\neverd-harness-gui.exe`。ZIP 版不会创建快捷方式。
- **PowerShell CLI：** 使用 `irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex` 仅安装独立的命令行工具，其中包括终端工作区。

Windows 安装包目前尚未签名。首次运行从浏览器下载的安装程序时，Windows SmartScreen 可能会显示未知发布者警告。选择一次 **更多信息 → 仍要运行** 即可。之后打开已安装的应用程序不会再出现此警告。使用 PowerShell 命令安装 CLI 不会触发 SmartScreen。

<!-- i18n-section: cli -->

## CLI

`neverd --version` 显示 NeverD 的版本以及构建时使用的 LLVM 版本。

使用 [对象检查器](object-inspector.md) 通过 `neverd objdump` 查看磁盘字段，或通过 `neverd objedit` 预览修改并导出副本。

```text
neverd <command> [options] <binary>
```

`neverd --help` 列出所有命令，`neverd <command> --help` 列出对应命令的选项。
`neverd --check-update` 报告当前发行身份以及是否有更新版本。`neverd update` 下载并校验适用于此安装的发行包。

<!-- i18n-section: pipeline -->

### 流水线命令

| 命令 | 输出 | 说明 |
|------|------|------|
| `lift` | `.ll` | 提升为 LLVM IR |
| `decompile` | `.c` / `.sol` / `.rs` | 通过 `--language` 选择输出 C、EVM 的 Solidity 或 SBF 的 Rust |
| `decompile --check-all` | 计数 | 默认对每个已加载函数生成 C；每个函数体检查后即丢弃 |
| `decompile --llvm` | `.c` | 经由 LLVM IR 和优化器 |
| `decompile --stack-layout` | `.c` | C 文本默认显示简洁的局部变量；用此选项展开完整栈布局，`--llvm` 也适用 |
| `decompile --func ADDR --stack-offset-names` | `.c` | 按[相对于函数入口处栈指针（SP）的偏移量](../gui-stack-frame.md)为独立局部变量命名，例如 SP − 12 处的变量名为 `local_C` |
| `decompile --devirtualize` | `.c` + 可选 JSON | 实验性的 x64 解释器恢复；需要 `--func`；见[约定与示例](interpreter-recovery.md) |
| `fast-decompile` | `.c` | 供阅读的快速伪代码；不可重新编译 |
| `decompile --inline-asm` | text / JSON | 在函数签名内列出只读原生指令；x86 可用 `--asm-syntax=auto|intel|att`；`--language=c` 强制 C 包装 |
| `wasm` | `.c` / JSON | [WebAssembly 二进制模块](wasm.md) |
| `cil` | `.c` / JSON | [托管 .NET 程序集](cil.md) |
| `bytecode` / `bytecode-observe` | `.c` / JSON | [外部解码配置与有界观察](../bytecode-profiles.md) |
| `web` | JSON | [离线分析 JavaScript、Source Map、归档和软件包](web-analysis.md) |
| `java` | Java / JVM IR / 字节码 / JSON | [Class 文件与多版本 JAR](jvm-recovery.md) |
| `python` | `.py` / JSON / 原生组件 | [CPython 与 PyInstaller 产物恢复](python-recovery.md) |
| `lua` | `.lua` / `.luau` / JSON | [Lua、LuaJIT 与 Luau 源码恢复](lua-recovery.md) |
| `mobile` | `.java` / `.c` / `.m` / `.swift` + JSON | 实验性：[Android](android.md)、[iOS](ios.md) |
| `patch` | 二进制文件 | 重写机器码 |
| `patch-bytes` | 二进制文件 | 预览、应用、还原或导出处内字节补丁 |
| `ne` | 清单 / C | [16 位 NE 模块](ne.md) |
| `unpack` | 二进制文件 | [加壳可执行文件的脱壳](unpack.md) |

如果某条指令无法提升，`decompile --func`（默认 C 输出）以及工作台的 C 和 LLVM 转 C 页面仍会保留可读的部分结果。视图按指令显示伪代码，以内联汇编和地址标出无法提升的位置。若无法确定指令长度，仅停止当前路径，不影响其他已知基本块。这份代码不能作为 C 重新编译。`--check-all`、整个单元的输出和原生提升仍会报告原先的拒绝原因。

```bash
# 以程序自身语言输出伪代码（C++、Rust、Go 或 C）
neverd decompile --language=source -o out.rs rust-binary
neverd decompile --language=cpp -o out.cpp cpp-binary
neverd decompile --language=go --func main.main go-binary

# 针对单个原生函数的可选变换（普通 HighC 不会启用它们）
neverd decompile --func main --symbolic-simplify -o enhanced.c binary
neverd decompile --func main --llvm --llvm-opt=O3 -o optimized.c binary
neverd decompile --func main --llvm --llvm-opt=custom \
  --llvm-passes=instcombine,early-cse,simplifycfg,dce -o cleaned.c binary

# 函数签名内的只读原生指令
neverd decompile --func main --inline-asm --asm-syntax=intel -o main.asm binary

# 解释器恢复
neverd decompile program --func vm_entry --devirtualize --vm-control=r10 \
  --recovery-report recovery.json -o recovered.c
```

```bash
neverd patch --hello -o patched binary
neverd patch --from-ir repl.ll -o patched binary
neverd patch --from-source repl.c --entry replacement --func 0x401000 -o patched binary
neverd patch --mode inplace -o patched binary
neverd patch --subst --flatten --mba -o patched binary
```

源码补丁可以通过[经过验证的源码/对象配置](source-patching.md)使用 Clang、NeverC 普通模式或 GCC。原生对象保留生成方产出的机器码；编译器与运行时的兼容性以及异常传播按配置逐一检查。

如果 32 位 ARM 二进制文件没有给出某个函数的 ARM/Thumb 模式，请在反编译前声明其入口模式。其他入口重复该选项即可，需要时使用 `:arm`：

```bash
neverd decompile --arm-function-mode=0xADDRESS:thumb -o output.c binary
```

与已验证的二进制元数据相冲突的声明会导致加载失败；有效的声明只影响它自己的入口。C API 通过 `neverd_session_set_arm_function_mode()` 提供相同的加载前设置。

<!-- i18n-section: analysis -->

### 分析命令

| 命令 | 用途 |
|------|------|
| `info` / `dashboard` / `headers` | 元数据与概览 |
| `funcs` | 已发现的函数 |
| `identify` | 列出 NeverD 能加载该文件的方式，与加载对话框相同 |
| `disasm` | 用 `--func` 按名称或地址反汇编函数；加上 `--instruction` 和十六进制地址可查看其恢复出的 LowIR |
| `objdump` / `objedit` | [对象检查器](object-inspector.md) |
| `isa` | [用 11 种界面语言解释机器指令](../instruction-reference.md) |
| `ir` | [用 11 种界面语言解释 LowIR 与 MedIR 操作](../ir-reference.md) |
| `sym-explore` | 有界的原生 LowIR 路径探索（`--func`；输出 JSON） |
| `concolic` | 经重放验证的 LowIR 条件分支种子 |
| `simplify` | [化简位向量表达式](solver.md) |
| `optimize-ir` | 以事务方式优化文本 LLVM IR |
| `scan --gguf` | [检查本地模型、比较张量并验证单独重建的 GGUF](model-scan.md) |
| `scan` | [检查对象生命周期、初始化、边界和格式化字符串（JSON）](memory-safety-scan.md) |
| `hex` | 在指定地址输出十六进制转储 |
| `cfg` / `callgraph` | CFG / 调用图（JSON；可选 DOT 或 SVG） |
| `paths` | 经路标查找函数之间的调用路径 |
| `calltree` | 按指定深度列出函数的调用方与被调用方 |
| `xrefs` | 交叉引用 |
| `switches` | 全程序分析得到的 switch 跳转表 |
| `types` | 局部类型、布局与源码呈现 |
| `items` | 定义或列出数据项 |
| `operands` | 按指定进制显示操作数，或列出这些格式 |
| `function-edits` | 创建、删除或列出函数编辑 |
| `analysis-sections` | [列出、添加或移除分析镜像节区](analysis-sections.md) |
| `strings` / `search` | 字符串 / 字节或文本搜索 |
| `imports` / `exports` / `symbols` / `relocs` | 各类表 |
| `segments` / `sections` / `entrypoints` | 布局 |
| `diff` | 比较两个二进制文件（`-a` / `-b`） |
| `lineage` | [在保留的二进制对比之间追踪函数](../binary-diff-lineage.md) |
| `bench` | 基准测试工具（以 JSON 输出耗时） |
| `sigmaker` / `sigmaker --verify` | 从静态库生成 `.pat` 文件 |
| `emulate` | [来宾进程模拟](process-emulation.md) |
| `emulate-driver` | [Windows 驱动模拟](driver-emulation.md) |
| `execution` | [用 JSON 行控制一次持久工作负载](runtime-modules.md) |
| `cpu-capabilities` | [查询 CPU 配置、能力与后端](cpu-execution.md) |
| `x87-capabilities` | [报告限定范围的 x87 语义能力](../x87-semantics.md) |
| `translate-object` | [把有界的 x86-64 子集编译为经审计的 AArch64 对象](architecture-details.md) |
| `debug` | [远程调试](../remote-debugging.md) |
| `sigs` | 签名模式（`--auto`） |
| `modules` | 检查或验证显式运行时模块资源 |
| `rename` / `annotate` / `bookmarks` | 会话标注 |
| `export` | 导出结果 |
| `arch` | [使用 Python 处理器插件查看反汇编、控制流图或伪代码（Tiny8 和 Zenella 示例）](architecture-plugins.md) |
| `plugins` | 列出或运行插件 |
| `setup-git` / `merge-project` | 为 NeverD 项目配置 git 共享与三方合并 |

大多数分析命令都支持 `--json`。`sigs --auto` 会选择与格式、架构和位数相匹配的自带签名集（见[签名选择](signature-selection.md)）。`sigs --fetch` 下载到程序旁的 `signature/`（macOS 上在 `.app` 旁）。只有使用证书签名的 macOS 发行版才写入用户的 Application Support。在终端中，`sigs --fetch` 会显示下载大小并请求确认。传入 `--yes` 可直接下载；标准输入不是终端时，必须提供此选项。解析后的大型库会缓存在用户缓存目录下；`NEVERD_SIGNATURE_CACHE` 可指定其他目录，设为 `off` 则禁用缓存。

<!-- i18n-section: sdk-and-plugins -->

## SDK 与插件

集成方使用 `libneverd` 的**纯 C API**：

| 头文件 | 作用 |
|--------|------|
| `NeverDCAPI.h` | 会话、提升、反编译、patch、IR / CFG、标注 |
| `NeverDPlugin.h` | 动态库插件 ABI |

```c
neverd_session_t s = neverd_session_create();
neverd_session_load(s, "binary.exe");
neverd_session_analyze(s);

const char *c = neverd_decompile(s, 0x401000);
neverd_free_string(c);
neverd_session_destroy(s);
```

对于 EVM，`neverd_decompile_all_ex(..., NEVERD_OUTPUT_SOLIDITY, ...)` 可显式选择 Solidity；旧版 `neverd_decompile_all` 仍输出 C。参见 [EVM C API 示例](evm.md#c-api)。

原生共享库和 Python `.py` 文件共用同一套插件生命周期，会从 `<neverd-dir>/plugins`、`~/.neverd/plugins` 和 `$NEVERD_PLUGIN_PATH` 中自动发现。使用 `-DNEVERD_BUILD_PLUGINS=ON` 构建原生示例；[原生插件指南](plugins.md)介绍了描述符、回调、构建步骤和 ABI 规则。Python 支持默认开启，可通过 `-DNEVERD_ENABLE_PYTHON_PLUGINS=OFF` 关闭；[Python 插件指南](python-plugins.md)介绍了带类型的 SDK 和打包流程。

在 [Harness 工具中心](harness-tools.md) 统一配置本地 stdio MCP 服务器和进程插件，分别为 Harness 和外部客户端授权。每个客户端只需添加一个 MCP 网关入口。

<!-- i18n-section: contributing -->

## 参与贡献

所有开发工作都合入 **`dev`** 分支。[CONTRIBUTING.md](CONTRIBUTING.md) 介绍了环境搭建、Release 与 Debug 构建的区别、代码风格、针对性测试以及拉取请求的要求。[架构](architecture.md)、[架构细节](architecture-details.md)、[实现原则](../development-principles.md)、[测试](testing.md)和[测试细节](testing-details.md)指南把常见改动对应到负责它们的代码和测试套件。

<!-- i18n-section: license -->

## 许可证

NeverD 依据[仅限 GNU AGPL 第 3 版](../../LICENSE)授权。再分发受本许可证约束的代码或其改编版本时（包括借助 AI/LLM 的复用和基于 LLVM 的代码转换），请保留其版权、许可证和免责声明，以及 [NOTICE](../../NOTICE) 中的项目署名和来源。[署名与引用](ATTRIBUTION.md)说明了具体要求、适用范围和示例；为便于追溯，请引用源文件以及准确的版本或提交。[CITATION.cff](../../CITATION.cff) 提供软件引用元数据，但引用并不能取代对许可证的遵守。

LLVM 组件保留其 Apache-2.0 WITH LLVM-exception 许可证；Capstone 和其他[第三方源码](../../third_party/README.md)也保留各自的许可证。

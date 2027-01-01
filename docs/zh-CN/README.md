**语言**: [English](../README.md) | [简体中文](README.md) | [繁體中文](../zh-TW/README.md) | [日本語](../ja/README.md) | [한국어](../ko/README.md) | [Français](../fr/README.md) | [Deutsch](../de/README.md) | [Español](../es/README.md) | [Italiano](../it/README.md) | [Русский](../ru/README.md) | [العربية](../ar/README.md)

<!-- i18n-source: c0788a2ab798f04f35b63c42d39ab22e4bea54ed4c559e3e02df28c57c8ee8b7 -->

[← NeverD 项目](project.md)

# NeverD 文档

项目概览、构建与 CLI 说明见仓库 README。面向贡献者的设计与测试资料统一收录于此。

在 Linux 或 macOS 上用 `curl -fsSL https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.sh | sh` 安装或更新独立 CLI。在 Windows PowerShell 上使用 `irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex`。可用 `NEVERD_CHANNEL=stable` 或 `NEVERD_VERSION=v3389.0.1` 固定版本，然后运行 `neverd update`。从 nightly `v3389.0.1-nightly.20270101` 开始，macOS 独立 CLI 已使用 Developer ID 签名并经过 Apple 公证。`curl ... | sh` 安装程序使用 `neverd-<version>-cli-macos-arm64.tar.xz`，也可以手动下载 `neverd-<version>-cli-macos-arm64.zip`。通过 `curl ... | sh` 安装后可直接使用；通过浏览器手动下载的 ZIP 也无需再运行 `xattr`，因为 macOS 会在首次运行时联网验证公证。所有平台的 CLI 包均不内置签名数据库，需要时会按需下载。

**桌面版安装。** 可从 [GitHub Releases](https://github.com/NeverSight/NeverD/releases) 下载桌面版安装包。从 nightly `v3389.0.1-nightly.20270101` 开始，macOS 提供两种桌面包：

- **已签名并公证（推荐）：** `neverd-<version>-macos-arm64.pkg` 使用 Developer ID 签名并经过 Apple 公证，可直接安装，不会出现 Gatekeeper 警告，也无需执行 `xattr`。此包不包含体积较大的签名数据库。首次应用签名时，桌面工作台会提示从 GitHub 下载签名数据库并保存到 `~/Library/Application Support/NeverD/signature`，这需要联网。如果将 `NEVERD_SIGNATURE_DIR` 设置为包含现有签名数据库的目录，NeverD 也可以从该目录读取。
- **未签名：** `neverd-<version>-macos-arm64.tar.xz` 未签名，但内置签名数据库，可离线使用。首次启动前，请运行 `xattr -dr com.apple.quarantine <path>`。

Linux 和 Windows 的完整桌面包仍然内置签名数据库。

**Windows 安装。** 请根据电脑选择 `<arch>` 为 `x64` 或 `arm64`。两种桌面包都内置签名数据库。

- **安装程序（推荐）：** 运行 `neverd-<version>-windows-<arch>-setup.exe`。默认会请求管理员权限，并为所有用户安装到 `%ProgramFiles%\NeverD`；也可以选择仅为当前用户安装到 `%LOCALAPPDATA%\Programs\NeverD`。安装程序会为 NeverD 和 NeverD Harness 创建开始菜单快捷方式，并默认创建桌面快捷方式、将命令行工具加入 PATH。内置更新程序会使用新版安装程序自动升级，也可以手动运行新版安装程序进行原地升级。要卸载，请打开 Windows 设置 → 应用；AppData 中的用户数据会保留。
- **便携版 ZIP：** 将整个 `neverd-<version>-windows-<arch>.zip` 解压到一个空文件夹，然后运行 `bin\neverd-gui.exe` 或 `bin\neverd-harness-gui.exe`。ZIP 版不会创建快捷方式。
- **PowerShell CLI：** 使用 `irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex` 仅安装独立的命令行工具，其中包括终端工作区。

Windows 安装包目前尚未签名。首次运行从浏览器下载的安装程序时，Windows SmartScreen 可能会显示未知发布者警告。选择一次 **更多信息 → 仍要运行** 即可。之后打开已安装的应用程序不会再出现此警告。使用 PowerShell 命令安装 CLI 不会触发 SmartScreen。

**移动端支持（实验性 CLI）：** `neverd mobile` 支持从 [Android](android.md) APK、DEX、smali 恢复 Java，以及从 [iOS](ios.md) IPA、`.app`、Mach-O 恢复原生 C 和受支持的 Objective-C/Swift 源码。JSON 报告记录恢复结果与覆盖范围。从[移动端总览](mobile.md)开始查看，各平台指南提供命令与限制。

英文指南直接位于 `docs/`。译文按语言分布在 `ar/`、`de/`、`es/`、`fr/`、`it/`、`ja/`、`ko/`、`ru/`、`zh-CN/` 和 `zh-TW/` 目录中。各语言目录包含文档索引 `README.md`、项目概览 `project.md`、专题指南、`CONTRIBUTING.md`、`ATTRIBUTION.md` 和 `roadmap.md`。共享图片保存在 `assets/`。

| 文档 | 说明 |
|------|------|
| [项目说明（简体中文）](project.md) | 概览、快速开始、构建、SDK、CLI |
| [贡献指南](CONTRIBUTING.md) | 开发环境、构建配置、工作流、风格与 PR 要求 |
| [架构](architecture.md) | IR 路径、组件边界、严格提升、支持深度与修改位置 |
| [对象检查器](object-inspector.md) | 通过 CLI、工作台和 SDK 查看磁盘字段、物理范围并导出经校验的副本 |
| [源码与原生对象 patch](source-patching.md) | 编译器选择、原生对象、地址绑定、异常、发布事务与已验证配置 |
| [离线模型安全扫描](model-scan.md) | GGUF、分片 Safetensors、配套模板、ONNX 结构与本地基线比对 |
| [离线 Web 分析](web-analysis.md) | C++ 制品、源码、绑定和映射检查，元数据策略、SDK 与当前验证范围 |
| [JavaScript 基础重写](web-source-rewrite-profile.md) | 显式处理步骤、局部替换检查、精确逆变换与受验证凭据约束的本地导出 |
| [Bun 独立程序配置](web-bun-profile.md) | 限定范围的 x64/ARM64 ELF、单架构 Mach-O 和 PE 提取、原始范围与固定测试样本的来源 |
| [ASAR 提取配置](web-asar-profile.md) | 包内与包外捕获关联、完整性状态、成员使用方及原生 Unicode 依赖 |
| [Electron 证据配置](web-electron-profile.md) | 捕获的入口路径、清单与源码范围、窗口和桥接证据及 IPC 通道候选 |
| [HTML 源码配置](web-html-profile.md) | 有界 C++ 脚本清单、捕获的本地引用与原始内联源码锚点 |
| [MIPS 分析](mips.md) | MIPS32/64 ELF 配置、延迟槽、整数 ABI、验证与 TP-Link 固件示例 |
| [测试](testing.md) | 测试套件、生成 fixture、Unicorn 往返与增量命令 |
| [桌面工作台](gui.md) | 经典反汇编器布局、独立工作进程、项目数据库、本地化和 MCP 连接 |
| [NeverD Harness](../../tools/neverd-harness/README.md) | 项目对话、模型协议、委派分析、可移植记忆与 GUI 聊天插件 |
| [Harness 工具中心与 MCP 网关](harness-tools.md) | 集中配置本地 MCP 服务器和进程插件，分别授权 Harness 与外部客户端 |
| [Harness 与工作台的产品架构](harness-architecture.md) | 跨对象调查、证据定位与当前项目内修改审阅的职责边界 |
| [分析镜像节区](analysis-sections.md) | 通过 C ABI、工作进程、CLI 和工作台添加已物化的代码与数据；原生视图和项目持久化 |
| [库识别](library-recognition.md) | 基于证据的 STL、ATL/MFC、COM 和 libc 身份、配置与可恢复的 C 源码折叠 |
| [桌面验收记录](gui-qualification.md) | 已测量的 GUI 证据、打包边界及尚未完成的平台验收 |
| [解释器源码恢复](interpreter-recovery.md) | 实验性 x64 解释器特化、HighC/LLVMC 输出、执行前提、证据与限制; 嵌套循环证明候选; 显式发现预算和版本化 C API; 精确的原生到 LLVM 证明 API |
| [Windows 异常重建](windows-exception-reconstruction.md) | SEH/C++ 展开支持矩阵、IR 契约、原生 patch 规则与 PE 验证 |
| [CPU 执行与来宾环境](emulation.md) | 后端选择、来宾环境、原生验证与当前限制 |
| [CPU 执行](cpu-execution.md) | 配置、能力查询、后端可用性与类型化结果 |
| [Bitvector 证明后端](solver.md) | 可选 Z3 证明、门控合成、独立检查与查询导出 |
| [Linux 和 Android 内核镜像与模块](linux-kernel.md) | 解析启动镜像、恢复符号、读取内核导出表、链接模块，在 x86-64 和 arm64 上按预算调用函数 |
| [来宾进程模拟](process-emulation.md) | Linux ELF 配置、进程启动、服务、限制与测试 |
| [macOS/iOS 进程环境](darwin-emulation.md) | Mach-O 启动、设备与模拟器平台、Darwin 服务与页规则 |
| [macOS HVF](macos-hvf.md) | 宿主同架构硬件执行、签名权限、打包与验证 |
| [Windows 驱动模拟](driver-emulation.md) | 有界 x64 WDM/KMDF 生命周期、请求、硬件场景、SEH、PnP 子集、后端选择及限制 |
| [内存安全扫描](memory-safety.md) | 堆对象生命周期与拷贝越界分析：各格式身份契约、汇/源目录、判定、预算与 JSON 模式 |
| [进程插件 SDK](process-plugin-sdk.md) | 独立 Python 辅助库、协议和独立示例 |
| [Tools 层](tools-layer.md) | 精确插件调用、冻结的使用方步骤和操作记录 |
| [GUI 进程插件](gui-plugins.md) | 管理器、菜单位置、任务结果和进程提供程序协议 |
| [NPH 进程插件宿主](plugin-host.md) | 共享所有权、任务准入、协议和进程生命周期 |
| [原生插件](plugins.md) | 纯 C 描述符 ABI、回调与事件、构建/链接流程、发现顺序及兼容性规则 |
| [Java 产物恢复](jvm-recovery.md) | JVM class 文件版本、JAR 版本选择、带类型的 IR 与逐方法 Java 恢复 |
| [Python 产物恢复](python-recovery.md) | CPython 版本支持、PyInstaller 组件、原生分析和源码验证 |
| [Python 插件](python-plugins.md) | 插件编写、会话与事件 API、隔离、测试及发布 |
| [自定义架构插件](architecture-plugins.md) | 直接使用随附的 Zenella 或注册 Tiny8，查看反汇编与控制流图，按 F5 生成伪代码 |
| [移动端总览](mobile.md) | Android 与 iOS 支持范围、输入输出格式、快速开始及各平台指南入口 |
| [Android Java 代码恢复](android.md) | 支持 APK（含多 DEX）、DEX、smali → Java；CLI 参数、JSON 报告、验证与恢复限制 |
| [iOS 源码恢复](ios.md) | 支持 IPA/.app/Mach-O → 原生 C 和受支持的 Objective-C/Swift 源码；目标选择、JSON 覆盖报告、验证与恢复限制 |
| [EVM 反编译](evm.md) | EVM 输入、硬分叉、分级 IR、C/LLVM host ABI、Solidity 重建与限制 |
| [Solana SBF 反编译](sbf.md) | SBF v0-v4、LLVM IR、C/Rust 输出、验证与已知限制 |
| [路线图](roadmap.md) | 状态：原生格式、EVM 与 Solana SBF 均已实现 |
| 本地化文档 | 使用上方语言链接打开各语言的文档索引和项目概览 |
| [加壳可执行文件的脱壳](unpack.md) | 通过观察有界来宾进程恢复加壳的 PE32+ 镜像：入口规则、重建的镜像、识别与限制 |

- [显式运行时模块与持久执行](runtime-modules.md)

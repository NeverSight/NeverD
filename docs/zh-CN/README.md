**语言**: [English](../README.md) | [简体中文](README.md) | [繁體中文](../zh-TW/README.md) | [日本語](../ja/README.md) | [한국어](../ko/README.md) | [Français](../fr/README.md) | [Deutsch](../de/README.md) | [Español](../es/README.md) | [Italiano](../it/README.md) | [Русский](../ru/README.md) | [العربية](../ar/README.md)

<!-- i18n-source: fa8b1021d1267ce4066d9077b1f8311648a8824af25d3254295b93b9b1fec348 -->

[← NeverD 项目](project.md)

# NeverD 文档

项目概览、构建与 CLI 说明见仓库 README。面向贡献者的设计与测试资料统一收录于此。

在 Linux 或 macOS 上用 `curl -fsSL https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.sh | sh` 安装或更新独立 CLI。在 Windows PowerShell 上使用 `irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex`。可用 `NEVERD_CHANNEL=stable` 或 `NEVERD_VERSION=v3389.0.1` 固定版本，然后运行 `neverd update`。从 nightly `v3389.0.1-nightly.20270101` 开始，macOS 独立 CLI 已使用 Developer ID 签名并经过 Apple 公证。`curl ... | sh` 安装程序使用 `neverd-<version>-cli-macos-arm64.tar.xz`，也可以手动下载 `neverd-<version>-cli-macos-arm64.zip`。通过 `curl ... | sh` 安装后可直接使用；通过浏览器手动下载的 ZIP 也无需再运行 `xattr`，因为 macOS 会在首次运行时联网验证公证。所有平台的 CLI 包均不内置签名数据库，需要时会按需下载。 CLI 包还包含 Harness 终端工作区及其所需的运行库。运行 `neverd-harness-tui` 或简短别名 `ndh-tui` 即可打开。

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
| [架构细节](architecture-details.md) | 架构指南背后的指令、格式与后端契约 |
| [实现原则](../development-principles.md) | 实现与审阅时的校验、错误归属与推测性防御 |
| [指令参考](../instruction-reference.md) | 11 种界面语言中机器指令的本地无模型说明 |
| [IR 参考](../ir-reference.md) | LowIR 与 MedIR 操作的本地无模型说明 |
| [无 C 原型的宽整数参数](../neverd-highc-unprototyped-arguments.md) | HighC 回退到无原型调用时保留完整整数载体 |
| [共同终止延续](../neverd-highir-common-terminal-continuations.md) | 在可选前缀之后共享等价的 HighIR 终止延续 |
| [受守卫的地址基址](../neverd-highir-guarded-address-bases.md) | 守卫已对解码地址基址做零测试时为其命名 |
| [共享间接调用目标](../neverd-highir-shared-indirect-call-targets.md) | 保留守卫或参数仍在使用的计算间接调用目标 |
| [字面量 XOR 相等](../neverd-mba-literal-xor-equality.md) | 在定宽相等中反演字面量 XOR，包括展平操作数 |
| [已观察的标志消费者](../neverd-mba-observed-flag-consumers.md) | 在共享 MBA 化简器中投影单个已观察标志窗口 |
| [HighC 与 LLVMC 的结构化出口](../neverd-structured-exception-exits.md) | 阅读结构化 C 中的守卫、循环与异常作用域出口 |
| [x87 语义契约](../x87-semantics.md) | 指令识别、表示、数值行为、能力查询与当前限制 |
| [x87 能力清单](../x87-capabilities.md) | 已实现 x87 路径、数值精度与体系结构状态的生成清单 |
| [对象检查器](object-inspector.md) | 通过 CLI、工作台和 SDK 查看磁盘字段、物理范围并导出经校验的副本 |
| [二进制对比](../binary-diff.md) | 对原生函数、基本块和指令做结构化比较，并保存报告 |
| [版本比较图](../binary-diff-lineage.md) | 把已保存的 `.nddiff` 报告组合成版本图，无需原始二进制文件 |
| [离线函数语料](../function-corpus.md) | 已知入口的 ELF 函数对、只读 SDK 视图与独立执行检查 |
| [源码与原生对象 patch](source-patching.md) | 编译器选择、原生对象、地址绑定、异常、发布事务与已验证配置 |
| [源码 patch 契约](../source-patching-details.md) | 源码 patch 指南背后的编译器、绑定与验证记录 |
| [离线模型安全扫描](model-scan.md) | GGUF、分片 Safetensors、配套模板、ONNX 结构与本地基线比对 |
| [离线 Web 分析](web-analysis.md) | C++ 制品、源码、绑定和映射检查，元数据策略、SDK 与当前验证范围 |
| [JavaScript 基础重写](web-source-rewrite-profile.md) | 显式处理步骤、局部替换检查、精确逆变换与受验证凭据约束的本地导出 |
| [Bun 独立程序配置](web-bun-profile.md) | 限定范围的 x64/ARM64 ELF、单架构 Mach-O 和 PE 提取、原始范围与固定测试样本的来源 |
| [ASAR 提取配置](web-asar-profile.md) | 包内与包外捕获关联、完整性状态、成员使用方及原生 Unicode 依赖 |
| [Electron 证据配置](web-electron-profile.md) | 捕获的入口路径、清单与源码范围、窗口和桥接证据及 IPC 通道候选 |
| [HTML 源码配置](web-html-profile.md) | 有界 C++ 脚本清单、捕获的本地引用与原始内联源码锚点 |
| [MIPS 分析](mips.md) | MIPS32/64 ELF 配置、延迟槽、整数 ABI、验证与 TP-Link 固件示例 |
| [RISC-V 与 PowerPC](riscv-powerpc.md) | RISC-V 与 PowerPC 的 ELF、EFI 和模块配置、验证与当前限制 |
| [SPARC](../sparc.md) | SPARC32 与 SPARC64 ELF 整数子集、延迟槽与寄存器窗口 |
| [Xtensa](../xtensa.md) | Xtensa ELF 与 ESP 应用镜像、寄存器窗口、字面量池与当前限制 |
| [AVR](../avr.md) | 8 位 AVR ELF 可执行文件、寄存器对、栈帧与程序存储器 |
| [Game Boy Advance 卡带](../game-boy-advance.md) | 线性卡带与显式多引导识别、保持 GPIO 加载动态的卡带 I/O、ARM/Thumb 入口、头检查与存档库 ID |
| [Motorola 68000](architecture-details.md#motorola-68000) | 大端 68000 ELF 对象、静态可执行文件与线性 Mega Drive 卡带的实验性整数提升与 C 输出。裸映像还可选择 68010 或 68020 |
| [Cell SPU](architecture-details.md#cell-spu) | 本地存储中静态大端 ELF32 映像的实验性支持。C 输出覆盖整数和浮点运算。访问设备时需要外部辅助函数 |
| [16 位 NE 模块](ne.md) | 分段 NE 清单、例程 C 输出与当前限制 |
| [测试](testing.md) | 测试套件、生成 fixture、Unicorn 往返与增量命令 |
| [测试细节](testing-details.md) | 测试指南背后的套件覆盖、夹具与验证记录 |
| [桌面工作台](gui.md) | 经典反汇编器布局、独立工作进程、项目数据库、本地化和 MCP 连接 |
| [栈帧修正](../gui-stack-frame.md) | 简洁与完整栈布局、指针局部变量、对齐与项目栈帧修正 |
| [数组、对齐与枚举操作数](../gui-data-presentation.md) | 工作台中的做成数组、做成对齐与枚举操作数编辑 |
| [指令导航](../gui-instruction-navigation.md) | 立即数与指令序列搜索、单条指令检视与物理寄存器导航 |
| [NeverD Harness](../../tools/neverd-harness/README.md) | 项目对话、模型协议、委派分析、可移植记忆与 GUI 聊天插件 |
| [Harness 工具中心与 MCP 网关](harness-tools.md) | 集中配置本地 MCP 服务器和进程插件，分别授权 Harness 与外部客户端 |
| [Harness 与工作台的产品架构](harness-architecture.md) | 跨对象调查、证据定位与当前项目内修改审阅的职责边界 |
| [分析镜像节区](analysis-sections.md) | 通过 C ABI、工作进程、CLI 和工作台添加已物化的代码与数据；原生视图和项目持久化 |
| [库识别](library-recognition.md) | 基于证据的 STL、ATL/MFC、COM 和 libc 身份、配置与可恢复的 C 源码折叠 |
| [自动签名选择](signature-selection.md) | `sigs --auto`、SDK 与工作台使用的内置 FLIRT 包选择 |
| [Microsoft Windows 类型库](../microsoft-windows-types.md) | 从 SDK/WDK 生成 Windows 用户态与内核类型库，并保留声明优先级 |
| [可复现的类型库日期](../type-generation-reproducibility.md) | 生成类型库声明日期时使用的 `SOURCE_DATE_EPOCH` |
| [桌面验收记录](gui-qualification.md) | 已测量的 GUI 证据、打包边界及尚未完成的平台验收 |
| [解释器源码恢复](interpreter-recovery.md) | 实验性 x64 解释器特化、HighC/LLVMC 输出、执行前提、证据与限制; 嵌套循环证明候选; 显式发现预算和版本化 C API; 精确的原生到 LLVM 证明 API |
| [Windows 异常重建](windows-exception-reconstruction.md) | SEH/C++ 展开支持矩阵、IR 契约、原生 patch 规则与 PE 验证 |
| [CPU 执行与来宾环境](emulation.md) | 后端选择、来宾环境、原生验证与当前限制 |
| [CPU 执行](cpu-execution.md) | 配置、能力查询、后端可用性与类型化结果 |
| [远程调试](../remote-debugging.md) | 通过 gdbserver、lldb-server 或 QEMU 等 GDB 远程桩驱动程序 |
| [离线 QEMU 保存检查](../qemu-save-snapshot.md) | 读取已完成的 libvirt 保存，查看捕获的 CPU/APIC 字段、部分设备状态和有界 RAM 读取 |
| [Bitvector 证明后端](solver.md) | 可选 Z3 证明、门控合成、独立检查与查询导出 |
| [Linux 和 Android 内核镜像与模块](linux-kernel.md) | 解析启动镜像、恢复符号、读取内核导出表、链接模块，在 i386 上按预算调用标量函数，并在 x86-64 和 arm64 上按预算调用函数 |
| [已发布 Android GKI 内核](android-gki-kernels.md) | 已发布 Android GKI 5.10–6.18 的进程、I/O 与模块契约 |
| [来宾进程模拟](process-emulation.md) | Linux ELF 配置、进程启动、服务、限制与测试 |
| [离线 Linux 网络契约](../linux-network-contracts.md) | 来宾进程工作负载的显式解析器、TCP/UDP、poll 与 epoll 输入 |
| [实时 Linux 进程观察](../linux-live-proc.md) | 对建模进程的有界 proc 视图，包括映射、任务与实时描述符链接 |
| [显式 Linux 设备事务](../linux-device-contracts.md) | 作为分析输入提供的描述符所有 ioctl 事务与只读映射快照 |
| [Android 原生模拟](../android-native-emulation.md) | 有界的 API 28 原生库配置、显式输入与可观察失败 |
| [Android 应用快照](../android-application-runtime.md) | 有界 Android 原生工作负载的应用、类加载器与 JNI 运行时输入 |
| [Android 日志读取](../android-log-reader.md) | 显式 liblog 快照、文本与事件写入，以及中止记录 |
| [Android 目录创建](../android-directory-creation.md) | 面向显式父目录快照的有界 noatime tmpfs 目录提供者 |
| [macOS/iOS 进程环境](darwin-emulation.md) | Mach-O 启动、设备与模拟器平台、Darwin 服务与页规则 |
| [macOS HVF](macos-hvf.md) | 宿主同架构硬件执行、签名权限、打包与验证 |
| [Windows 驱动模拟](driver-emulation.md) | 有界 x64 WDM/KMDF 生命周期、请求、硬件场景、SEH、PnP 子集、后端选择及限制 |
| [驱动抢占式调度](driver-scheduling.md) | x64 Windows 驱动的可选确定性抢占与虚拟时间 |
| [内存安全扫描](memory-safety.md) | 堆对象生命周期与拷贝越界分析：各格式身份契约、汇/源目录、判定、预算与 JSON 模式 |
| [原生内存安全扫描](memory-safety-scan.md) | 生命周期、初始化、边界与格式化字符串检查的 CLI 和工作台命令 |
| [进程插件 SDK](process-plugin-sdk.md) | 独立 Python 辅助库、协议和独立示例 |
| [Tools 层](tools-layer.md) | 精确插件调用、冻结的使用方步骤和操作记录 |
| [GUI 进程插件](gui-plugins.md) | 管理器、菜单位置、任务结果和进程提供程序协议 |
| [NPH 进程插件宿主](plugin-host.md) | 共享所有权、任务准入、协议和进程生命周期 |
| [原生插件](plugins.md) | 纯 C 描述符 ABI、回调与事件、构建/链接流程、发现顺序及兼容性规则 |
| [Java 产物恢复](jvm-recovery.md) | JVM class 文件版本、JAR 版本选择、带类型的 IR 与逐方法 Java 恢复 |
| [Python 产物恢复](python-recovery.md) | CPython 版本支持、PyInstaller 组件、原生分析和源码验证 |
| [Lua 源码恢复](lua-recovery.md) | Lua、LuaJIT 与 Luau 源码恢复与当前限制 |
| [WebAssembly](wasm.md) | 把 WebAssembly 二进制模块反编译为 C，以及当前限制 |
| [.NET 程序集](cil.md) | 把 CLI 程序集方法反编译为 C，以及当前限制 |
| [外部字节码配置](../bytecode-profiles.md) | 调用方指定的指令语言、编码配置与有界观察 |
| [Python 插件](python-plugins.md) | 插件编写、会话与事件 API、隔离、测试及发布 |
| [自定义架构插件](architecture-plugins.md) | 直接使用随附的 Zenella 或注册 Tiny8，查看反汇编与控制流图，按 F5 生成伪代码 |
| [移动端总览](mobile.md) | Android 与 iOS 支持范围、输入输出格式、快速开始及各平台指南入口 |
| [Android Java 代码恢复](android.md) | 支持 APK（含多 DEX）、DEX、smali → Java；CLI 参数、JSON 报告、验证与恢复限制 |
| [iOS 源码恢复](ios.md) | 支持 IPA/.app/Mach-O → 原生 C 和受支持的 Objective-C/Swift 源码；目标选择、JSON 覆盖报告、验证与恢复限制 |
| [EVM 反编译](evm.md) | EVM 输入、硬分叉、分级 IR、C/LLVM host ABI、Solidity 重建与限制 |
| [Solana SBF 反编译](sbf.md) | SBF v0-v4、LLVM IR、C/Rust 输出、验证与已知限制 |
| [固定的 Solana SBF 语料验收](../sbf-corpus.md) | 认证程序清单、CALLX 证据账本与资格命令 |
| [路线图](roadmap.md) | 状态：原生格式、EVM 与 Solana SBF 均已实现 |
| 本地化文档 | 使用上方语言链接打开各语言的文档索引和项目概览 |
| [加壳可执行文件的脱壳](unpack.md) | 通过观察有界来宾进程恢复加壳的 PE32+ 镜像：入口规则、重建的镜像、识别与限制 |
| [显式运行时模块与持久执行](runtime-modules.md) | 调用方提供的二进制与调试文件、事务性来宾映射与 JSON 行执行 |
